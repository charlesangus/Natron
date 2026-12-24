/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "ParticleEmit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <vector>

#include <QtCore/QString>
#include <QtCore/QThread>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoParticleBirth.h"
#include "Engine/Geo/GeoParticleCdf.h"
#include "Engine/Geo/GeoParticleVolume.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/Geo/GeoSampler.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/Particles/ParticleGpuBirthTables.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RenderContext.h"

NATRON_NAMESPACE_ENTER

namespace {
// Tries at placing a particle where the density attribute accepts it, before taking the last.
constexpr int kMaxPlacementAttempts = 32;

// Abort is polled once every 4096 births: a mask of the birth number.
constexpr std::size_t kAbortCheckBirths = 4095;

// Random dimensions of a particle: its pick, its life, its velocity, then three per placement attempt.
constexpr std::uint64_t kDimensionPick = 0;
constexpr std::uint64_t kDimensionLife = 1;
constexpr std::uint64_t kDimensionVelocity = 2;
constexpr std::uint64_t kDimensionPlacement = 5;

typedef GeoParticleRandom BirthRandom;

struct SourceAttribute {
    const GeoAttribute* attribute = nullptr;
    GeoAttribClassEnum cls = eGeoAttribClassPoint;
};

// Points read point attributes only. A volume's vertex is no corner of anything, so volumes read
// their primitive's and its point's.
bool
readsClass(ParticleEmitEmissionEnum emission,
           GeoAttribClassEnum cls)
{
    switch (emission) {
    case eParticleEmitEmissionPoints:
        return cls == eGeoAttribClassPoint;
    case eParticleEmitEmissionVolume:
        return cls != eGeoAttribClassVertex;
    case eParticleEmitEmissionSurface:
    case eParticleEmitEmissionCurves:
    default:
        break;
    }

    return true;
}

// The most specific class carrying the name, so per-corner values beat per-point ones and those
// beat per-primitive ones.
SourceAttribute
findSourceAttribute(const GeoDetail& source,
                    std::string_view name,
                    ParticleEmitEmissionEnum emission)
{
    SourceAttribute found;
    const GeoAttribClassEnum order[] = { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive };

    for (GeoAttribClassEnum cls : order) {
        if (!readsClass(emission, cls)) {
            continue;
        }
        if (const GeoAttribute* a = source.findAttribute(cls, name)) {
            found.attribute = a;
            found.cls = cls;

            return found;
        }
    }

    return found;
}

// Where a particle is born: a source point, a point of a segment or a point of a triangle,
// with the corners it is interpolated from.
struct Placement {
    GeoSampleVec3 p { 0., 0., 0. };
    int corners = 1;
    std::array<GeoOffset, 3> points {};
    std::array<GeoOffset, 3> vertices {};
    GeoOffset primitive = GeoIndexMap::kInvalidOffset;
    std::array<double, 3> w { 1., 0., 0. };
};

// The offsets of a's class that placement interpolates from, and their weights.
int
cornersOf(const SourceAttribute& a,
          const Placement& placement,
          std::array<GeoOffset, 3>* offsets,
          std::array<double, 3>* weights)
{
    switch (a.cls) {
    case eGeoAttribClassVertex:
        *offsets = placement.vertices;
        *weights = placement.w;

        return placement.corners;
    case eGeoAttribClassPrimitive:
        (*offsets)[0] = placement.primitive;
        (*weights)[0] = 1.;

        return 1;
    case eGeoAttribClassPoint:
    case eGeoAttribClassDetail:
    default:
        break;
    }
    *offsets = placement.points;
    *weights = placement.w;

    return placement.corners;
}

double
readDensity(const GeoAttribute& a,
            GeoOffset offset)
{
    double values[GeoAttribute::kMaxTupleSize];

    geoReadNumeric(a, (std::size_t)offset, std::span<double>(values, (std::size_t)a.tupleSize()));

    // A NaN clamps to zero as well.
    return (values[0] > 0.) ? values[0] : 0.;
}

std::array<double, 3>
densityCorners(const SourceAttribute& a,
               const Placement& corners)
{
    std::array<GeoOffset, 3> offsets {};
    std::array<double, 3> weights {};
    const int count = cornersOf(a, corners, &offsets, &weights);
    std::array<double, 3> d { 0., 0., 0. };

    for (int c = 0; c < corners.corners; ++c) {
        d[c] = readDensity(*a.attribute, offsets[count == 1 ? 0 : c]);
    }

    return d;
}

double
interpolated(const std::array<double, 3>& d,
             const std::array<double, 3>& w,
             int corners)
{
    double out = 0.;
    for (int c = 0; c < corners; ++c) {
        out += d[c] * w[c];
    }

    return out;
}

double
mean(const std::array<double, 3>& d,
     int corners)
{
    double sum = 0.;
    for (int c = 0; c < corners; ++c) {
        sum += d[c];
    }

    return sum / (double)corners;
}

double
largest(const std::array<double, 3>& d,
        int corners)
{
    return *std::max_element(d.begin(), d.begin() + corners);
}

Placement
trianglePlacement(const GeoSampleTriangle& t)
{
    Placement out;
    out.corners = 3;
    out.points = t.points;
    out.vertices = t.vertices;
    out.primitive = t.primitive;

    return out;
}

Placement
segmentPlacement(const GeoSampleSegment& s)
{
    Placement out;
    out.corners = 2;
    out.points = { s.points[0], s.points[1], s.points[1] };
    out.vertices = { s.vertices[0], s.vertices[1], s.vertices[1] };
    out.primitive = s.primitive;

    return out;
}

bool
checkDensityAttribute(const SourceAttribute& density,
                      const std::string& name,
                      ParticleEmitEmissionEnum emission,
                      std::string* errorMessage)
{
    if (!density.attribute) {
        *errorMessage = (emission == eParticleEmitEmissionPoints)
            ? "ParticleEmit: the source has no point attribute '" + name + "' to weight the density by"
            : "ParticleEmit: the source has no attribute '" + name + "' to weight the density by";

        return false;
    }
    if (!geoIsNumeric(*density.attribute)) {
        *errorMessage = "ParticleEmit: the density attribute '" + name + "' is " + geoKindOf(density.attribute->desc()) + ", not a number";

        return false;
    }

    return true;
}

// What placeParticles() picks from: the selected points, polylines or polygons of the source,
// weighted by the density attribute when there is one. pick has one element per point, segment
// or triangle, weighted by density, length times density or area times density.
struct SourcePlacer {
    bool weighted = false;
    std::vector<GeoOffset> points;
    GeoParticleCdf pick;
    std::unique_ptr<GeoCurveSampler> curves;
    std::unique_ptr<GeoSurfaceSampler> surface;
    std::vector<std::array<double, 3>> corners;
};

// Builds what placeParticles() picks from. Returns false with *info set when the source offers no
// place to put particles.
bool
buildPlacer(const GeoDetail& source,
            const ParticleEmitParams& params,
            const GeoElementMask& selected,
            const SourceAttribute& density,
            SourcePlacer* placer,
            std::string* info)
{
    const bool weighted = density.attribute != nullptr;
    placer->weighted = weighted;
    const std::string weightNote = weighted ? " where the density attribute '" + params.densityAttribute + "' is above zero" : std::string();

    switch (params.emission) {
    case eParticleEmitEmissionPoints: {
        std::vector<double> weights;
        source.pointMap().forEachLive([&](GeoIndex,
                                          GeoOffset point) {
            if (!selected[(std::size_t)point]) {
                return;
            }
            placer->points.push_back(point);
            weights.push_back(weighted ? readDensity(*density.attribute, point) : 1.);
        });
        placer->pick.assign(weights);
        if (placer->pick.empty()) {
            *info = "ParticleEmit: the source has no points to give birth from" + weightNote + ".";

            return false;
        }

        return true;
    }
    case eParticleEmitEmissionCurves: {
        placer->curves = std::make_unique<GeoCurveSampler>(source, &selected);
        const GeoCurveSampler& sampler = *placer->curves;
        std::vector<double> weights = sampler.lengths();
        if (weighted) {
            placer->corners.reserve(sampler.segments().size());
            for (std::size_t i = 0; i < sampler.segments().size(); ++i) {
                placer->corners.push_back(densityCorners(density, segmentPlacement(sampler.segments()[i])));
                weights[i] *= mean(placer->corners.back(), 2);
            }
        }
        placer->pick.assign(weights);
        if (placer->pick.empty()) {
            *info = "ParticleEmit: the source has no polylines to give birth from" + weightNote + ".";

            return false;
        }

        return true;
    }
    case eParticleEmitEmissionSurface:
    default:
        break;
    }

    placer->surface = std::make_unique<GeoSurfaceSampler>(source, &selected);
    const GeoSurfaceSampler& sampler = *placer->surface;
    std::vector<double> weights = sampler.areas();
    if (weighted) {
        placer->corners.reserve(sampler.triangles().size());
        for (std::size_t i = 0; i < sampler.triangles().size(); ++i) {
            placer->corners.push_back(densityCorners(density, trianglePlacement(sampler.triangles()[i])));
            weights[i] *= mean(placer->corners.back(), 3);
        }
    }
    placer->pick.assign(weights);
    if (placer->pick.empty()) {
        *info = "ParticleEmit: the source has no polygons to give birth from" + weightNote + ".";

        return false;
    }

    return true;
} // buildPlacer

// Places count particles over what placer picks from, stratified along the weighted pick so they
// cover it more evenly than independent picks. Stops early, with *stopped set, as soon as aborted
// returns true.
void
placeParticles(const GeoDetail& source,
               const ParticleEmitParams& params,
               const SourcePlacer& placer,
               const BirthRandom& random,
               GeoIndex count,
               const std::function<bool()>& aborted,
               std::vector<Placement>* placements,
               bool* stopped)
{
    const bool weighted = placer.weighted;
    auto pickFor = [&](GeoIndex i) {
        return placer.pick.pick(GeoParticleCdf::stratified((std::uint64_t)i, (std::uint64_t)count, random.bits((std::uint64_t)i, kDimensionPick)));
    };

    const auto stop = [&](GeoIndex i) {
        *stopped = *stopped || (aborted && (((std::size_t)i & kAbortCheckBirths) == 0) && aborted());

        return *stopped;
    };

    placements->clear();
    placements->reserve((std::size_t)count);

    switch (params.emission) {
    case eParticleEmitEmissionPoints: {
        for (GeoIndex i = 0; (i < count) && !stop(i); ++i) {
            Placement placement;
            placement.points[0] = placer.points[pickFor(i)];
            placement.p = source.pointPosition(placement.points[0]);
            placements->push_back(placement);
        }

        return;
    }
    case eParticleEmitEmissionCurves: {
        const GeoCurveSampler& sampler = *placer.curves;
        for (GeoIndex i = 0; (i < count) && !stop(i); ++i) {
            const std::size_t index = pickFor(i);
            const GeoSampleSegment& s = sampler.segments()[index];
            Placement placement = segmentPlacement(s);
            for (int a = 0; a < kMaxPlacementAttempts; ++a) {
                const std::uint64_t dimension = kDimensionPlacement + 3 * (std::uint64_t)a;
                const double t = random((std::uint64_t)i, dimension);
                placement.w = { 1. - t, t, 0. };
                if (!weighted) {
                    break;
                }
                const std::array<double, 3>& d = placer.corners[index];
                if (random((std::uint64_t)i, dimension + 1) * largest(d, 2) < interpolated(d, placement.w, 2)) {
                    break;
                }
            }
            placement.p = GeoCurveSampler::position(s, placement.w[1]);
            placements->push_back(placement);
        }

        return;
    }
    case eParticleEmitEmissionSurface:
    default:
        break;
    }

    const GeoSurfaceSampler& sampler = *placer.surface;
    for (GeoIndex i = 0; (i < count) && !stop(i); ++i) {
        const std::size_t index = pickFor(i);
        const GeoSampleTriangle& t = sampler.triangles()[index];
        Placement placement = trianglePlacement(t);
        for (int a = 0; a < kMaxPlacementAttempts; ++a) {
            const std::uint64_t dimension = kDimensionPlacement + 3 * (std::uint64_t)a;
            placement.w = GeoSurfaceSampler::uniformBarycentric(random((std::uint64_t)i, dimension), random((std::uint64_t)i, dimension + 1));
            if (!weighted) {
                break;
            }
            // Rejection within the triangle makes the density follow the attribute linearly
            // across it, not only from one triangle to the next.
            const std::array<double, 3>& d = placer.corners[index];
            if (random((std::uint64_t)i, dimension + 2) * largest(d, 3) < interpolated(d, placement.w, 3)) {
                break;
            }
        }
        placement.p = GeoSurfaceSampler::position(t, placement.w);
        placements->push_back(placement);
    }
} // placeParticles

struct VolumeSource {
    GeoOffset primitive = GeoIndexMap::kInvalidOffset;
    GeoOffset point = GeoIndexMap::kInvalidOffset;
    GeoParticleVolumeCdf cdf;
    bool sdf = false;
};

std::string
gridLabel(const GeoDetail& source,
          GeoOffset primitive)
{
    const std::string_view name = geoVDBName(source, primitive);

    return name.empty() ? "primitive " + std::to_string((long long)source.primitiveMap().indexFromOffset(primitive)) : "'" + std::string(name) + "'";
}

// The selected float grids the volume mode takes, with their birth distributions. Returns false
// with *stopped set when aborted; *info says why there is nowhere to give birth, *warning names
// the grids passed over for not being float.
bool
gatherVolumes(const GeoDetail& source,
              const ParticleEmitParams& params,
              const GeoElementMask& selected,
              const std::function<bool()>& aborted,
              std::vector<VolumeSource>* volumes,
              std::string* info,
              std::string* warning,
              bool* stopped)
{
    struct Candidate {
        GeoOffset primitive;
        GeoVDBGridConstPtr grid;
        bool sdf;
    };
    std::vector<Candidate> candidates;
    std::vector<std::string> skipped;
    const bool named = !params.volumeGrid.empty();

    source.primitiveMap().forEachLive([&](GeoIndex,
                                          GeoOffset primitive) {
        if (!selected[(std::size_t)primitive] || (source.primitiveType(primitive) != eGeoPrimitiveVDB)) {
            return;
        }
        if (named && !geoNameMatchesPattern(params.volumeGrid, geoVDBName(source, primitive))) {
            return;
        }
        const GeoVDBGridConstPtr& grid = geoVDB(source, primitive);
        if (!grid || !grid->grid()) {
            return;
        }
        if (!grid->grid()->isType<openvdb::FloatGrid>()) {
            skipped.push_back(gridLabel(source, primitive));

            return;
        }
        const bool levelSet = grid->grid()->getGridClass() == openvdb::GRID_LEVEL_SET;
        bool sdf = levelSet;
        if (params.volumeMode != eParticleEmitVolumeAuto) {
            sdf = params.volumeMode == eParticleEmitVolumeInsideSdf;
            // Unnamed, a forced mode takes only the grids of its own kind; named grids it takes as asked.
            if (!named && (sdf != levelSet)) {
                return;
            }
        }
        candidates.push_back(Candidate { primitive, grid, sdf });
    });

    if (!skipped.empty()) {
        std::string list;
        for (const std::string& s : skipped) {
            list += (list.empty() ? "" : ", ") + s;
        }
        *warning = "ParticleEmit: passed over the VDB grids that are not float: " + list + ".";
    }

    const char* kind = (params.volumeMode == eParticleEmitVolumeInsideSdf) ? " level set"
        : (params.volumeMode == eParticleEmitVolumeFogDensity)             ? " fog"
                                                                           : "";
    if (candidates.empty()) {
        *info = std::string("ParticleEmit: the source has no float") + kind + " VDB grid to give birth in" + (named ? " named '" + params.volumeGrid + "'" : std::string()) + ".";

        return true;
    }

    bool anySdf = false;
    bool anyFog = false;
    for (const Candidate& c : candidates) {
        VolumeSource v;
        v.primitive = c.primitive;
        v.sdf = c.sdf;
        const GeoVertexRange range = source.primitiveVertices(c.primitive);
        if (range.count > 0) {
            v.point = source.vertexPoint(range.start);
        }
        if (!GeoParticleVolume::cached(*c.grid, c.sdf ? eGeoParticleVolumeInsideSdf : eGeoParticleVolumeFogDensity, params.densityScale, &v.cdf, aborted)) {
            *stopped = true;

            return false;
        }
        anySdf = anySdf || c.sdf;
        anyFog = anyFog || !c.sdf;
        // A non-finite total counts as no volume, as the split over the grids drops its weight.
        if (!v.cdf.empty() && std::isfinite(v.cdf.totalVolume) && (v.cdf.totalVolume > 0.)) {
            volumes->push_back(v);
        }
    }
    if (volumes->empty()) {
        *info = (anySdf && !anyFog) ? "ParticleEmit: the level set has no interior to give birth in."
            : (anyFog && !anySdf)   ? "ParticleEmit: the fog has zero total density to give birth in."
                                    : "ParticleEmit: the volumes have no interior and no density to give birth in.";
    }

    return true;
} // gatherVolumes

double
summedVolume(const std::vector<VolumeSource>& volumes)
{
    double total = 0.;
    for (const VolumeSource& v : volumes) {
        total += v.cdf.totalVolume;
    }

    return total;
}

// Places count particles in the volumes, stratified along the pick over all of them, so each
// grid takes its share of its volume.
void
placeInVolumes(const std::vector<VolumeSource>& volumes,
               const BirthRandom& random,
               GeoIndex count,
               const std::function<bool()>& aborted,
               std::vector<Placement>* placements,
               bool* stopped)
{
    std::vector<double> weights;
    weights.reserve(volumes.size());
    for (const VolumeSource& v : volumes) {
        weights.push_back(v.cdf.totalVolume);
    }
    GeoParticleCdf split;
    split.assign(weights);
    placements->clear();
    if (split.empty()) {
        return;
    }
    placements->reserve((std::size_t)count);
    for (GeoIndex i = 0; i < count; ++i) {
        if (aborted && (((std::size_t)i & kAbortCheckBirths) == 0) && aborted()) {
            *stopped = true;

            return;
        }
        const std::uint64_t n = (std::uint64_t)i;
        std::uint64_t inGrid = 0;
        const VolumeSource& v = volumes[split.pick(GeoParticleCdf::stratified(n, (std::uint64_t)count, random.bits(n, kDimensionPick)), &inGrid)];
        const std::array<double, 3> jitter { random(n, kDimensionPlacement), random(n, kDimensionPlacement + 1), random(n, kDimensionPlacement + 2) };

        Placement placement;
        placement.p = GeoParticleVolume::position(v.cdf, inGrid, jitter);
        placement.primitive = v.primitive;
        placement.points[0] = v.point;
        placements->push_back(placement);
    }
} // placeInVolumes

bool
isParticleOwnedName(const std::string& name)
{
    static const char* const owned[] = { GeoDetail::kPositionName, kGeoParticleAttrId, kGeoParticleAttrAge, kGeoParticleAttrLife,
                                         kGeoParticleAttrDead, kGeoParticleAttrVelocity, kGeoParticleAttrForce };
    for (const char* n : owned) {
        if (name == n) {
            return true;
        }
    }

    return false;
}

// The particle attributes the solver reads as a float, which an inherited one is converted to.
bool
isFloatScalarParticleName(const std::string& name)
{
    return (name == kGeoParticleAttrMass) || (name == kGeoParticleAttrPscale);
}

GeoAttributeDesc
scalarDesc(const char* name,
           GeoStorageEnum storage)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = storage;

    return desc;
}

void
fillAll(GeoDetailBuilder& particles,
        const char* name,
        float value)
{
    if (GeoAttribute* a = particles.attributeForWriting(eGeoAttribClassPoint, name)) {
        a->fill<float>(0, a->size(), std::span<const float>(&value, 1));
    }
}

// What the births of a substep read of the source, whatever their count: the selection, the
// density attribute, the volumes and the birth rate they give.
struct BirthSource {
    GeoElementMask selected;
    SourceAttribute density;
    std::vector<VolumeSource> volumes;
    double birthRate = 0.;
};

bool
prepareBirthSource(const GeoDetail& source,
                   const ParticleEmitParams& params,
                   const std::function<bool()>& aborted,
                   BirthSource* prepared,
                   ParticleEmitResult* out,
                   std::string* error)
{
    const ParticleEmitEmissionEnum emission = params.emission;
    const bool volume = emission == eParticleEmitEmissionVolume;
    if (!geoSelectElements(source, emission == eParticleEmitEmissionPoints ? eGeoAttribClassPoint : eGeoAttribClassPrimitive, params.group,
                           &prepared->selected, error)) {
        *error = "ParticleEmit: " + *error;

        return false;
    }
    if (!params.densityAttribute.empty() && !volume) {
        prepared->density = findSourceAttribute(source, params.densityAttribute, emission);
        if (!checkDensityAttribute(prepared->density, params.densityAttribute, emission, error)) {
            return false;
        }
    }

    bool stopped = false;
    prepared->birthRate = params.birthRate;
    if (volume) {
        if (!gatherVolumes(source, params, prepared->selected, aborted, &prepared->volumes, &out->info, &out->warning, &stopped)) {
            *error = "ParticleEmit: aborted.";

            return false;
        }
        if (params.rateMode == eParticleEmitRatePerUnitVolume) {
            prepared->birthRate *= summedVolume(prepared->volumes);
        }
    }

    return true;
}

// Whether placeInVolumes() places any particle in volumes.
bool
volumesPlaceable(const std::vector<VolumeSource>& volumes)
{
    return !volumes.empty() && (summedVolume(volumes) > 0.);
}

// Every source attribute the inherit list names, but those the particles own, by name.
std::map<std::string, SourceAttribute>
inheritedAttributes(const GeoDetail& source,
                    const ParticleEmitParams& params)
{
    std::map<std::string, SourceAttribute> byName;
    const GeoAttribClassEnum classes[] = { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive };
    for (GeoAttribClassEnum cls : classes) {
        if (!readsClass(params.emission, cls)) {
            continue;
        }
        for (std::size_t i = 0; i < source.attributeCount(cls); ++i) {
            const GeoAttribute& a = source.attribute(cls, i);
            if (isParticleOwnedName(a.name()) || byName.count(a.name()) || !geoNameMatchesPattern(params.inheritAttributes, a.name())) {
                continue;
            }
            if (isFloatScalarParticleName(a.name()) && !geoIsNumeric(a)) {
                continue;
            }
            SourceAttribute s;
            s.attribute = &a;
            s.cls = cls;
            byName[a.name()] = s;
        }
    }

    return byName;
}

// Places count births, placer null when the source offers no place outside volumes, writes them
// to particles and stores the carry and the next id.
bool
writeBirths(GeoDetailBuilder& particles,
            const GeoDetail& source,
            const ParticleEmitParams& params,
            const ParticleEmitStep& step,
            const BirthSource& prepared,
            const SourcePlacer* placer,
            GeoIndex count,
            double carry,
            const std::function<bool()>& aborted,
            ParticleEmitResult& out,
            std::string& error)
{
    const ParticleEmitEmissionEnum emission = params.emission;
    const bool volume = emission == eParticleEmitEmissionVolume;
    bool stopped = false;
    const BirthRandom random(params.seed, step.frame, step.substep, step.emitter);
    std::vector<Placement> placements;
    if (volume) {
        if (count > 0) {
            placeInVolumes(prepared.volumes, random, count, aborted, &placements, &stopped);
        }
    } else if ((count > 0) && placer) {
        placeParticles(source, params, *placer, random, count, aborted, &placements, &stopped);
    }
    if (stopped) {
        error = "ParticleEmit: aborted.";

        return false;
    }
    const GeoIndex born = (GeoIndex)placements.size();

    std::vector<std::pair<SourceAttribute, std::string>> inherited;
    {
        for (const auto& [name, attribute] : inheritedAttributes(source, params)) {
            const bool created = !particles.detail().findAttribute(eGeoAttribClassPoint, name);
            if (isFloatScalarParticleName(name)) {
                geoConformAttribute(particles, eGeoAttribClassPoint, scalarDesc(name.c_str(), eGeoStorageFloat32));
                if (created && (name == kGeoParticleAttrMass)) {
                    fillAll(particles, kGeoParticleAttrMass, 1.f);
                } else if (created && (name == kGeoParticleAttrPscale)) {
                    fillAll(particles, kGeoParticleAttrPscale, 1.f);
                }
            } else if (created) {
                particles.addAttribute(eGeoAttribClassPoint, attribute.attribute->desc());
            }
            inherited.push_back(std::make_pair(attribute, name));
        }
    }
    const SourceAttribute sourceVelocity = findSourceAttribute(source, kGeoParticleAttrVelocity, emission);
    const bool inheritVelocity = sourceVelocity.attribute && geoIsNumeric(*sourceVelocity.attribute) && (params.inheritVelocity != 0.);
    const bool massInherited = std::any_of(inherited.begin(), inherited.end(), [](const std::pair<SourceAttribute, std::string>& a) {
        return a.second == kGeoParticleAttrMass;
    });
    const bool pscaleInherited = std::any_of(inherited.begin(), inherited.end(), [](const std::pair<SourceAttribute, std::string>& a) {
        return a.second == kGeoParticleAttrPscale;
    });
    if (!pscaleInherited && !particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrPscale)) {
        particles.addAttribute(eGeoAttribClassPoint, scalarDesc(kGeoParticleAttrPscale, eGeoStorageFloat32));
        fillAll(particles, kGeoParticleAttrPscale, 1.f);
    }

    const std::int64_t nextId = GeoParticleBirth::nextId(particles.detail());
    const GeoOffset first = (born > 0) ? particles.appendPoints(born) : 0;

    const GeoParticleBirth::Writer writer(particles, !massInherited);
    GeoAttribute* velocity = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrVelocity);
    GeoAttribute* pscale = pscaleInherited ? nullptr : particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrPscale);
    if (pscale && (!geoIsNumeric(*pscale) || pscale->isArray())) {
        pscale = nullptr;
    }
    std::vector<double> pscaleTuple(pscale ? (std::size_t)pscale->tupleSize() : 0, step.planar ? params.pixelPscale : params.pscale);
    std::vector<GeoAttribute*> destinations;
    destinations.reserve(inherited.size());
    for (const auto& [attribute, name] : inherited) {
        destinations.push_back(particles.attributeForWriting(eGeoAttribClassPoint, name));
    }

    for (GeoIndex i = 0; i < born; ++i) {
        if (aborted && (((std::size_t)i & kAbortCheckBirths) == 0) && aborted()) {
            error = "ParticleEmit: aborted.";

            return false;
        }
        const Placement& placement = placements[(std::size_t)i];
        const GeoOffset point = first + (GeoOffset)i;
        const std::size_t offset = (std::size_t)point;
        const std::uint64_t n = (std::uint64_t)i;

        particles.setPointPosition(point, placement.p[0], placement.p[1], step.planar ? 0. : placement.p[2]);
        writer.write(offset, nextId + i, GeoParticleBirth::lifeOf(params.life, params.lifeVariance, random(n, kDimensionLife)));
        if (velocity) {
            const std::array<double, 3>& initial = step.planar ? params.pixelInitialVelocity : params.initialVelocity;
            const std::array<double, 3>& variance = step.planar ? params.pixelVelocityVariance : params.velocityVariance;
            double v[3];
            for (int c = 0; c < 3; ++c) {
                v[c] = initial[c] + variance[c] * (2. * random(n, kDimensionVelocity + (std::uint64_t)c) - 1.);
            }
            if (inheritVelocity) {
                std::array<GeoOffset, 3> offsets {};
                std::array<double, 3> weights {};
                const int corners = cornersOf(sourceVelocity, placement, &offsets, &weights);
                const GeoAttribute& sv = *sourceVelocity.attribute;
                double value[GeoAttribute::kMaxTupleSize];
                for (int k = 0; (k < corners) && (offsets[0] != GeoIndexMap::kInvalidOffset); ++k) {
                    geoReadNumeric(sv, (std::size_t)offsets[k], std::span<double>(value, (std::size_t)sv.tupleSize()));
                    for (int c = 0; c < std::min(3, sv.tupleSize()); ++c) {
                        v[c] += params.inheritVelocity * weights[k] * value[c];
                    }
                }
            }
            const float vf[3] = { (float)v[0], (float)v[1], step.planar ? 0.f : (float)v[2] };
            velocity->setTuple<float>(offset, std::span<const float>(vf, 3));
        }
        if (pscale) {
            geoWriteNumeric(*pscale, offset, std::span<const double>(pscaleTuple.data(), pscaleTuple.size()));
        }
        for (std::size_t a = 0; a < inherited.size(); ++a) {
            if (!destinations[a]) {
                continue;
            }
            std::array<GeoOffset, 3> offsets {};
            std::array<double, 3> weights {};
            const int corners = cornersOf(inherited[a].first, placement, &offsets, &weights);
            if (offsets[0] == GeoIndexMap::kInvalidOffset) {
                continue;
            }
            geoTransferBlended(*destinations[a], offset, *inherited[a].first.attribute, std::span<const GeoOffset>(offsets.data(), (std::size_t)corners),
                               std::span<const double>(weights.data(), (std::size_t)corners), 1.);
        }
    }

    GeoParticleBirth::finish(particles, step, carry, nextId + born);
    out.born = born;

    return true;
} // writeBirths
} // anonymous namespace

bool
particleEmitBirth(GeoDetailBuilder& particles,
                  const GeoDetail& source,
                  const ParticleEmitParams& params,
                  const ParticleEmitStep& step,
                  ParticleEmitResult* result,
                  std::string* errorMessage,
                  const std::function<bool()>& aborted)
{
    ParticleEmitResult local;
    ParticleEmitResult& out = result ? *result : local;
    std::string localError;
    std::string& error = errorMessage ? *errorMessage : localError;

    out = ParticleEmitResult();
    try {
        GeoParticleBirth::prepare(particles);
    } catch (const std::exception& e) {
        error = std::string("ParticleEmit: ") + e.what();

        return false;
    }

    BirthSource prepared;
    if (!prepareBirthSource(source, params, aborted, &prepared, &out, &error)) {
        return false;
    }
    double carry = 0.;
    const GeoIndex count = GeoParticleBirth::count(particles.detail(), step, prepared.birthRate, params.impulseCount, &carry);
    SourcePlacer placer;
    const bool placeable = (count > 0) && (params.emission != eParticleEmitEmissionVolume)
        && buildPlacer(source, params, prepared.selected, prepared.density, &placer, &out.info);

    return writeBirths(particles, source, params, step, prepared, placeable ? &placer : nullptr, count, carry, aborted, out, error);
} // particleEmitBirth

GeoDetailConstPtr
particleEmitInterpolate(const GeoDetailConstPtr& a,
                        const GeoDetailConstPtr& b,
                        double t)
{
    if (!a || !b || (a == b)) {
        return a ? a : b;
    }
    if (t <= 0.) {
        return a;
    }
    if (t >= 1.) {
        return b;
    }
    const GeoDetailConstPtr nearer = (t < 0.5) ? a : b;
    const GeoDetailConstPtr other = (t < 0.5) ? b : a;
    if ((a->pointCount() != b->pointCount()) || (a->elementOffsetSize(eGeoAttribClassPoint) != b->elementOffsetSize(eGeoAttribClassPoint))) {
        return nearer;
    }
    bool samePoints = true;
    a->pointMap().forEachLive([&](GeoIndex,
                                  GeoOffset point) {
        samePoints = samePoints && b->pointMap().isLive(point);
    });
    if (!samePoints) {
        return nearer;
    }
    // Linear blends would denormalize normals and quaternions: those stay the nearer frame's.
    std::vector<std::pair<std::string, const GeoAttribute*>> blended;
    for (std::size_t i = 0; i < nearer->attributeCount(eGeoAttribClassPoint); ++i) {
        const GeoAttribute& n = nearer->attribute(eGeoAttribClassPoint, i);
        const GeoStorageEnum storage = n.storage();
        const GeoTypeInfoEnum info = n.typeInfo();
        if ((n.name() == GeoDetail::kPositionName) || n.isArray() || ((storage != eGeoStorageFloat32) && (storage != eGeoStorageFloat64)) || (info == eGeoTypeInfoNormal) || (info == eGeoTypeInfoQuaternion)) {
            continue;
        }
        const GeoAttribute* o = other->findAttribute(eGeoAttribClassPoint, n.name());
        if (o && (o->desc() == n.desc())) {
            blended.push_back(std::make_pair(std::string(n.name()), o));
        }
    }

    // The fraction from the nearer frame towards the other.
    const double s = (t < 0.5) ? t : 1. - t;
    GeoDetailBuilder builder(*nearer);
    nearer->pointMap().forEachLive([&](GeoIndex,
                                       GeoOffset point) {
        const std::array<double, 3> pn = nearer->pointPosition(point);
        const std::array<double, 3> po = other->pointPosition(point);
        builder.setPointPosition(point, pn[0] + s * (po[0] - pn[0]), pn[1] + s * (po[1] - pn[1]), pn[2] + s * (po[2] - pn[2]));
    });
    for (const auto& [name, o] : blended) {
        GeoAttribute* out = builder.attributeForWriting(eGeoAttribClassPoint, name);
        const GeoAttribute* n = nearer->findAttribute(eGeoAttribClassPoint, name);
        if (!out || !n) {
            continue;
        }
        const std::size_t tuple = (std::size_t)n->tupleSize();
        nearer->pointMap().forEachLive([&](GeoIndex,
                                           GeoOffset point) {
            double vn[GeoAttribute::kMaxTupleSize];
            double vo[GeoAttribute::kMaxTupleSize];
            geoReadNumeric(*n, (std::size_t)point, std::span<double>(vn, tuple));
            geoReadNumeric(*o, (std::size_t)point, std::span<double>(vo, tuple));
            for (std::size_t c = 0; c < tuple; ++c) {
                vn[c] += s * (vo[c] - vn[c]);
            }
            geoWriteNumeric(*out, (std::size_t)point, std::span<const double>(vn, tuple));
        });
    }

    return std::make_shared<const GeoDetail>(builder.finish());
}

ParticleEmit::ParticleEmit(NodePtr node)
    : NativeEffectBase(node)
{
}

ParticleEmit::~ParticleEmit()
{
}

const NodeSpec*
ParticleEmit::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
ParticleEmit::initializeKnobs()
{
    const ParticleEmitParams defaults;
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobChoicePtr emissionType = createKnob<KnobChoice>(tr("Emission Type").toStdString());
    emissionType->setName(kParticleEmitParamEmissionType);
    emissionType->setHintToolTip(tr("What of the Source geometry particles are born from.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("points", tr("Points").toStdString(),
                                       tr("At the source's points, picked at random.").toStdString()));
        options.push_back(ChoiceOption("surface", tr("Surface").toStdString(),
                                       tr("Anywhere on the source's polygons, more where the surface is larger.").toStdString()));
        options.push_back(ChoiceOption("curves", tr("Curves").toStdString(),
                                       tr("Anywhere along the source's polylines, more where they are longer.").toStdString()));
        options.push_back(ChoiceOption("volume", tr("Volume").toStdString(),
                                       tr("Inside the source's float VDB grids: uniformly inside a level set, more where a "
                                          "fog is denser.")
                                           .toStdString()));
        emissionType->populateChoices(options);
    }
    emissionType->setDefaultValue((int)eParticleEmitEmissionSurface);
    emissionType->setAnimationEnabled(false);
    page->addKnob(emissionType);
    _emissionType = emissionType;

    KnobChoicePtr volumeMode = createKnob<KnobChoice>(tr("Volume Mode").toStdString());
    volumeMode->setName(kParticleEmitParamVolumeMode);
    volumeMode->setHintToolTip(tr("How a grid is read with Emission Type Volume.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("auto", tr("Auto").toStdString(),
                                       tr("Inside SDF for a grid whose class is level set, Fog Density for any other.").toStdString()));
        options.push_back(ChoiceOption("insideSdf", tr("Inside SDF").toStdString(),
                                       tr("Uniformly wherever the signed distance is below zero, the deep interior "
                                          "included. With Volume Grid empty, only level set grids are used.")
                                           .toStdString()));
        options.push_back(ChoiceOption("fogDensity", tr("Fog Density").toStdString(),
                                       tr("In the active voxels, as many more where the density is twice as high; zero "
                                          "and negative densities give no birth. With Volume Grid empty, only grids "
                                          "that are not level sets are used.")
                                           .toStdString()));
        volumeMode->populateChoices(options);
    }
    volumeMode->setDefaultValue((int)defaults.volumeMode);
    volumeMode->setAnimationEnabled(false);
    page->addKnob(volumeMode);
    _volumeMode = volumeMode;

    KnobStringPtr volumeGrid = createKnob<KnobString>(tr("Volume Grid").toStdString());
    volumeGrid->setName(kParticleEmitParamVolumeGrid);
    volumeGrid->setHintToolTip(tr("The VDB grids of the source particles are born in: names or globs separated by "
                                  "spaces, ^ before one to leave it out. Empty uses every float grid Volume Mode "
                                  "reads. Births are split between grids by their volume. Grids that are not float "
                                  "are passed over with a warning.")
                                   .toStdString());
    volumeGrid->setAnimationEnabled(false);
    page->addKnob(volumeGrid);
    _volumeGrid = volumeGrid;

    KnobDoublePtr densityScale = createKnob<KnobDouble>(tr("Density Scale").toStdString());
    densityScale->setName(kParticleEmitParamDensityScale);
    densityScale->setHintToolTip(tr("Multiplies a fog's density. Where births go does not change, but with Rate Mode "
                                    "Per Unit Volume it scales how many there are, and it weights a fog against "
                                    "the other grids.")
                                     .toStdString());
    densityScale->setDefaultValue(defaults.densityScale);
    densityScale->setMinimum(0.);
    densityScale->setDisplayMinimum(0.);
    densityScale->setDisplayMaximum(10.);
    page->addKnob(densityScale);
    _densityScale = densityScale;

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kParticleEmitParamGroup);
    group->setHintToolTip(tr("The part of the source particles are born from: a group pattern over its points with "
                             "Emission Type Points, over its primitives otherwise (group names, globs, element "
                             "numbers, @attr comparisons, ! and ^). Empty uses all of it.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    KnobDoublePtr birthRate = createKnob<KnobDouble>(tr("Birth Rate").toStdString());
    birthRate->setName(kParticleEmitParamBirthRate);
    birthRate->setHintToolTip(tr("Particles born per second. It can be animated; the fraction of a particle each substep "
                                 "leaves over is carried to the next, so the count over a simulation is exact.")
                                  .toStdString());
    birthRate->setDefaultValue(defaults.birthRate);
    birthRate->setMinimum(0.);
    birthRate->setDisplayMinimum(0.);
    birthRate->setDisplayMaximum(10000.);
    page->addKnob(birthRate);
    _birthRate = birthRate;

    KnobChoicePtr rateMode = createKnob<KnobChoice>(tr("Rate Mode").toStdString());
    rateMode->setName(kParticleEmitParamRateMode);
    rateMode->setHintToolTip(tr("What Birth Rate counts with Emission Type Volume.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("total", tr("Total").toStdString(),
                                       tr("Birth Rate particles per second in all the grids together.").toStdString()));
        options.push_back(ChoiceOption("perUnitVolume", tr("Per Unit Volume").toStdString(),
                                       tr("Birth Rate particles per second per scene unit cubed of the grids, a fog's "
                                          "volume weighted by its density times Density Scale. A grid with no volume "
                                          "gives no birth.")
                                           .toStdString()));
        rateMode->populateChoices(options);
    }
    rateMode->setDefaultValue((int)defaults.rateMode);
    rateMode->setAnimationEnabled(false);
    page->addKnob(rateMode);
    _rateMode = rateMode;

    KnobIntPtr impulseCount = createKnob<KnobInt>(tr("Impulse Count").toStdString());
    impulseCount->setName(kParticleEmitParamImpulseCount);
    impulseCount->setHintToolTip(tr("Particles born at once on the first substep of every frame, besides Birth Rate. "
                                    "Animate it to give birth to bursts on chosen frames.")
                                     .toStdString());
    impulseCount->setDefaultValue(0);
    impulseCount->setMinimum(0);
    impulseCount->setDisplayMinimum(0);
    impulseCount->setDisplayMaximum(10000);
    page->addKnob(impulseCount);
    _impulseCount = impulseCount;

    KnobStringPtr densityAttribute = createKnob<KnobString>(tr("Density Attribute").toStdString());
    densityAttribute->setName(kParticleEmitParamDensityAttribute);
    densityAttribute->setHintToolTip(tr("A numeric attribute of the source whose first component weights where particles "
                                        "are born: twice the value, twice the particles. Negative values count as zero. "
                                        "It is read from the points with Emission Type Points, and otherwise from the "
                                        "vertices, points or primitives, the first that has it. Empty weights nothing.")
                                         .toStdString());
    densityAttribute->setAnimationEnabled(false);
    page->addKnob(densityAttribute);
    _densityAttribute = densityAttribute;

    KnobIntPtr seed = createKnob<KnobInt>(tr("Seed").toStdString());
    seed->setName(kParticleEmitParamSeed);
    seed->setHintToolTip(tr("Changes where particles are born and their random variations. The same seed always "
                            "gives the same particles, whatever the number of threads.")
                             .toStdString());
    seed->setDefaultValue(0);
    page->addKnob(seed);
    _seed = seed;

    KnobDoublePtr life = createKnob<KnobDouble>(tr("Life").toStdString());
    life->setName(kParticleEmitParamLife);
    life->setHintToolTip(tr("Seconds each particle lives, written to its life attribute.").toStdString());
    life->setDefaultValue(100.);
    life->setMinimum(0.);
    life->setDisplayMinimum(0.);
    life->setDisplayMaximum(10.);
    page->addKnob(life);
    _life = life;

    KnobDoublePtr lifeVariance = createKnob<KnobDouble>(tr("Life Variance").toStdString());
    lifeVariance->setName(kParticleEmitParamLifeVariance);
    lifeVariance->setHintToolTip(tr("Each particle's life is Life plus or minus up to this many seconds, at random, "
                                    "and never below zero.")
                                     .toStdString());
    lifeVariance->setDefaultValue(0.);
    lifeVariance->setMinimum(0.);
    lifeVariance->setDisplayMinimum(0.);
    lifeVariance->setDisplayMaximum(10.);
    page->addKnob(lifeVariance);
    _lifeVariance = lifeVariance;

    KnobDoublePtr initialVelocity = createKnob<KnobDouble>(tr("Initial Velocity").toStdString(), 3);
    initialVelocity->setName(kParticleEmitParamInitialVelocity);
    initialVelocity->setHintToolTip(tr("The velocity v each particle is born with in a solver whose Space is 3D, in scene "
                                       "units per second.")
                                        .toStdString());
    for (int i = 0; i < 3; ++i) {
        initialVelocity->setDefaultValue(defaults.initialVelocity[i], i);
        initialVelocity->setDisplayMinimum(-10., i);
        initialVelocity->setDisplayMaximum(10., i);
    }
    page->addKnob(initialVelocity);
    _initialVelocity = initialVelocity;

    KnobDoublePtr velocityVariance = createKnob<KnobDouble>(tr("Velocity Variance").toStdString(), 3);
    velocityVariance->setName(kParticleEmitParamVelocityVariance);
    velocityVariance->setHintToolTip(tr("In a solver whose Space is 3D, each component of a particle's initial velocity "
                                        "varies by up to this much either way, at random, in scene units per second.")
                                         .toStdString());
    for (int i = 0; i < 3; ++i) {
        velocityVariance->setDefaultValue(0., i);
        velocityVariance->setMinimum(0., i);
        velocityVariance->setDisplayMinimum(0., i);
        velocityVariance->setDisplayMaximum(10., i);
    }
    page->addKnob(velocityVariance);
    _velocityVariance = velocityVariance;

    KnobDoublePtr pixelInitialVelocity = createKnob<KnobDouble>(tr("Pixel Initial Velocity").toStdString(), 3);
    pixelInitialVelocity->setName(kParticleEmitParamPixelInitialVelocity);
    pixelInitialVelocity->setHintToolTip(tr("The velocity v each particle is born with in a solver whose Space is 2D, in "
                                            "pixels per second.")
                                             .toStdString());
    for (int i = 0; i < 3; ++i) {
        pixelInitialVelocity->setDefaultValue(defaults.pixelInitialVelocity[i], i);
        pixelInitialVelocity->setDisplayMinimum(-500., i);
        pixelInitialVelocity->setDisplayMaximum(500., i);
    }
    page->addKnob(pixelInitialVelocity);
    _pixelInitialVelocity = pixelInitialVelocity;

    KnobDoublePtr pixelVelocityVariance = createKnob<KnobDouble>(tr("Pixel Velocity Variance").toStdString(), 3);
    pixelVelocityVariance->setName(kParticleEmitParamPixelVelocityVariance);
    pixelVelocityVariance->setHintToolTip(tr("In a solver whose Space is 2D, each component of a particle's initial "
                                             "velocity varies by up to this much either way, at random, in pixels per "
                                             "second.")
                                              .toStdString());
    for (int i = 0; i < 3; ++i) {
        pixelVelocityVariance->setDefaultValue(defaults.pixelVelocityVariance[i], i);
        pixelVelocityVariance->setMinimum(0., i);
        pixelVelocityVariance->setDisplayMinimum(0., i);
        pixelVelocityVariance->setDisplayMaximum(500., i);
    }
    page->addKnob(pixelVelocityVariance);
    _pixelVelocityVariance = pixelVelocityVariance;

    KnobDoublePtr inheritVelocity = createKnob<KnobDouble>(tr("Inherit Velocity").toStdString());
    inheritVelocity->setName(kParticleEmitParamInheritVelocity);
    inheritVelocity->setHintToolTip(tr("How much of the source's velocity attribute v, where a particle is born, is "
                                       "added to its initial velocity: 1 all of it, 0 none.")
                                        .toStdString());
    inheritVelocity->setDefaultValue(1.);
    inheritVelocity->setDisplayMinimum(0.);
    inheritVelocity->setDisplayMaximum(2.);
    page->addKnob(inheritVelocity);
    _inheritVelocity = inheritVelocity;

    KnobStringPtr inheritAttributes = createKnob<KnobString>(tr("Inherit Attributes").toStdString());
    inheritAttributes->setName(kParticleEmitParamInheritAttributes);
    inheritAttributes->setHintToolTip(tr("Source attributes each particle takes, interpolated where it is born: names or "
                                         "globs separated by spaces, ^ before one to leave it out. P, v, id, age, life, "
                                         "dead and force belong to the particles and are never taken.")
                                          .toStdString());
    inheritAttributes->setDefaultValue("Cd");
    inheritAttributes->setAnimationEnabled(false);
    page->addKnob(inheritAttributes);
    _inheritAttributes = inheritAttributes;

    KnobDoublePtr pscale = createKnob<KnobDouble>(tr("Pscale").toStdString());
    pscale->setName(kParticleEmitParamPscale);
    pscale->setHintToolTip(tr("The size each particle is born with in a solver whose Space is 3D, in scene units, "
                              "written to its pscale attribute: the viewer draws each particle's point this wide. "
                              "A pscale taken from the source through Inherit Attributes replaces it.")
                               .toStdString());
    pscale->setDefaultValue(defaults.pscale);
    pscale->setMinimum(0.);
    pscale->setDisplayMinimum(0.);
    pscale->setDisplayMaximum(1.);
    page->addKnob(pscale);
    _pscale = pscale;

    KnobDoublePtr pixelPscale = createKnob<KnobDouble>(tr("Pixel Pscale").toStdString());
    pixelPscale->setName(kParticleEmitParamPixelPscale);
    pixelPscale->setHintToolTip(tr("The size each particle is born with in a solver whose Space is 2D, in pixels, "
                                   "written to its pscale attribute: Particle Render draws each particle as a disc "
                                   "of this radius. A pscale taken from the source through Inherit Attributes "
                                   "replaces it.")
                                    .toStdString());
    pixelPscale->setDefaultValue(defaults.pixelPscale);
    pixelPscale->setMinimum(0.);
    pixelPscale->setDisplayMinimum(0.);
    pixelPscale->setDisplayMaximum(20.);
    page->addKnob(pixelPscale);
    _pixelPscale = pixelPscale;

    updateVisibility();
} // ParticleEmit::initializeKnobs

void
ParticleEmit::updateVisibility()
{
    const KnobChoicePtr emissionType = _emissionType.lock();
    const KnobChoicePtr volumeMode = _volumeMode.lock();
    if (!emissionType || !volumeMode) {
        return;
    }
    const bool volume = emissionType->getValue() == (int)eParticleEmitEmissionVolume;
    const bool sdfOnly = volumeMode->getValue() == (int)eParticleEmitVolumeInsideSdf;

    volumeMode->setSecret(!volume);
    if (const KnobStringPtr volumeGrid = _volumeGrid.lock()) {
        volumeGrid->setSecret(!volume);
    }
    if (const KnobDoublePtr densityScale = _densityScale.lock()) {
        densityScale->setSecret(!volume || sdfOnly);
    }
    if (const KnobChoicePtr rateMode = _rateMode.lock()) {
        rateMode->setSecret(!volume);
    }
    if (const KnobStringPtr densityAttribute = _densityAttribute.lock()) {
        densityAttribute->setSecret(volume);
    }
}

void
ParticleEmit::onKnobsLoaded()
{
    updateVisibility();
}

bool
ParticleEmit::knobChanged(KnobI* k,
                          ValueChangedReasonEnum /*reason*/,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr emissionType = _emissionType.lock();
    const KnobChoicePtr volumeMode = _volumeMode.lock();
    if ((emissionType && (k == emissionType.get())) || (volumeMode && (k == volumeMode.get()))) {
        updateVisibility();

        return true;
    }

    return false;
}

ParticleEmitParams
ParticleEmit::readParams(double time,
                         ViewIdx view) const
{
    ParticleEmitParams p;

    if (const KnobChoicePtr emissionType = _emissionType.lock()) {
        const int value = emissionType->getValueAtTime(time, 0, view);
        p.emission = (value == (int)eParticleEmitEmissionPoints) ? eParticleEmitEmissionPoints
            : (value == (int)eParticleEmitEmissionCurves)        ? eParticleEmitEmissionCurves
            : (value == (int)eParticleEmitEmissionVolume)        ? eParticleEmitEmissionVolume
                                                                 : eParticleEmitEmissionSurface;
    }
    if (const KnobChoicePtr volumeMode = _volumeMode.lock()) {
        const int value = volumeMode->getValueAtTime(time, 0, view);
        p.volumeMode = (value == (int)eParticleEmitVolumeInsideSdf) ? eParticleEmitVolumeInsideSdf
            : (value == (int)eParticleEmitVolumeFogDensity)         ? eParticleEmitVolumeFogDensity
                                                                    : eParticleEmitVolumeAuto;
    }
    if (const KnobStringPtr volumeGrid = _volumeGrid.lock()) {
        p.volumeGrid = volumeGrid->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr densityScale = _densityScale.lock()) {
        p.densityScale = densityScale->getValueAtTime(time, 0, view);
    }
    if (const KnobChoicePtr rateMode = _rateMode.lock()) {
        p.rateMode = (rateMode->getValueAtTime(time, 0, view) == (int)eParticleEmitRatePerUnitVolume) ? eParticleEmitRatePerUnitVolume : eParticleEmitRateTotal;
    }
    if (const KnobStringPtr group = _group.lock()) {
        p.group = group->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr birthRate = _birthRate.lock()) {
        p.birthRate = birthRate->getValueAtTime(time, 0, view);
    }
    if (const KnobIntPtr impulseCount = _impulseCount.lock()) {
        p.impulseCount = impulseCount->getValueAtTime(time, 0, view);
    }
    if (const KnobStringPtr densityAttribute = _densityAttribute.lock()) {
        p.densityAttribute = densityAttribute->getValueAtTime(time, 0, view);
    }
    if (const KnobIntPtr seed = _seed.lock()) {
        p.seed = seed->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr life = _life.lock()) {
        p.life = life->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr lifeVariance = _lifeVariance.lock()) {
        p.lifeVariance = lifeVariance->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr initialVelocity = _initialVelocity.lock()) {
        for (int i = 0; i < 3; ++i) {
            p.initialVelocity[i] = initialVelocity->getValueAtTime(time, i, view);
        }
    }
    if (const KnobDoublePtr velocityVariance = _velocityVariance.lock()) {
        for (int i = 0; i < 3; ++i) {
            p.velocityVariance[i] = velocityVariance->getValueAtTime(time, i, view);
        }
    }
    if (const KnobDoublePtr pixelInitialVelocity = _pixelInitialVelocity.lock()) {
        for (int i = 0; i < 3; ++i) {
            p.pixelInitialVelocity[i] = pixelInitialVelocity->getValueAtTime(time, i, view);
        }
    }
    if (const KnobDoublePtr pixelVelocityVariance = _pixelVelocityVariance.lock()) {
        for (int i = 0; i < 3; ++i) {
            p.pixelVelocityVariance[i] = pixelVelocityVariance->getValueAtTime(time, i, view);
        }
    }
    if (const KnobDoublePtr inheritVelocity = _inheritVelocity.lock()) {
        p.inheritVelocity = inheritVelocity->getValueAtTime(time, 0, view);
    }
    if (const KnobStringPtr inheritAttributes = _inheritAttributes.lock()) {
        p.inheritAttributes = inheritAttributes->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr pscale = _pscale.lock()) {
        p.pscale = pscale->getValueAtTime(time, 0, view);
    }
    if (const KnobDoublePtr pixelPscale = _pixelPscale.lock()) {
        p.pixelPscale = pixelPscale->getValueAtTime(time, 0, view);
    }

    return p;
} // ParticleEmit::readParams

FramesNeededMap
ParticleEmit::getFramesNeeded(double time,
                              ViewIdx view)
{
    FramesNeededMap frames = NativeEffectBase::getFramesNeeded(time, view);
    FramesNeededMap::iterator source = frames.find(1);

    // A substep falls between frames: the source is read at the frames on either side.
    if (source != frames.end()) {
        std::vector<RangeD> ranges;
        RangeD before;
        before.min = before.max = std::floor(time);
        ranges.push_back(before);
        if (std::ceil(time) != std::floor(time)) {
            RangeD after;
            after.min = after.max = std::ceil(time);
            ranges.push_back(after);
        }
        source->second.clear();
        source->second[view] = ranges;
    }

    return frames;
}

RenderContextReadSet
ParticleEmit::getExtraContextReads() const
{
    RenderContextReadSet reads;

    GeoParticleBirth::addContextReads(&reads);

    return reads;
}

void
ParticleEmit::appendNodeContentHash(ContentHasher& h) const
{
    // The full name tells emitters apart and names the detail attribute of the birth carry. The
    // enclosing solver's space flattens births; ParticleSolverEnd::appendExtraHashDependents()
    // makes this node hash again when it changes.
    h.appendString(getFullyQualifiedName());
    h.appendBool(ParticleSolverEnd::spaceEnclosing(getNode()) == eGeoParticleSpace2D);
}

void
ParticleEmit::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    if (const NodePtr node = getNode()) {
        node->markHashDirty();
    }
}

namespace {
// A loop built with nothing selected has no Source yet: it must still run and pass its particles
// through, as an emitter whose Source has no points does.
bool
particleEmitNoSource(GeoDetailBuilder& particles,
                     ParticleEmitResult* result,
                     std::string* error)
{
    *result = ParticleEmitResult();
    try {
        GeoParticleBirth::prepare(particles);
    } catch (const std::exception& e) {
        *error = std::string("ParticleEmit: ") + e.what();

        return false;
    }
    result->info = "ParticleEmit: nothing is connected to Source, so no particle is born.";

    return true;
}
} // anonymous namespace

StatusEnum
ParticleEmit::renderGeometry(const GeoRenderActionArgs& args,
                             GeoDetailConstPtr* outputDetail,
                             std::string* errorMessage)
{
    const ParticleEmitParams params = readParams(args.time, args.view);
    const double before = std::floor(args.time);
    const double after = std::ceil(args.time);
    const GeoDetailConstPtr first = args.getInputDetail(1, before);
    const GeoDetailConstPtr second = (after != before) ? args.getInputDetail(1, after) : first;
    const GeoDetailConstPtr source = particleEmitInterpolate(first, second, args.time - before);

    // Outside a particle solver a step is a frame, the frame at the time rendered.
    const RenderContextPtr context = getCurrentRenderContext();
    ParticleEmitStep step = GeoParticleBirth::stepFromContext(getFullyQualifiedName(), args.time, getApp() ? getApp()->getProjectFrameRate() : 0., context.get());
    step.planar = ParticleSolverEnd::spaceEnclosing(getNode()) == eGeoParticleSpace2D;

    // The render's abort info is read too, in case the birth runs off the render thread.
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    const AbortableRenderInfoPtr render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    const QThread* const renderThread = QThread::currentThread();
    const std::function<bool()> isAborted = [this, render, renderThread]() {
        return (render && render->isAborted()) || ((QThread::currentThread() == renderThread) && aborted());
    };

    ParticleEmitResult result;
    const GeoBuildFunc birth = [&](GeoDetailBuilder& particles,
                                   std::string* error) {
        try {
            if (!source) {
                return particleEmitNoSource(particles, &result, error) ? eStatusOK : eStatusFailed;
            }

            return particleEmitBirth(particles, *source, params, step, &result, error, isAborted) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            *error = std::string("ParticleEmit: ") + e.what();

            return eStatusFailed;
        }
    };
    // With nothing on Particles the node starts a stream of its own.
    const StatusEnum status = args.getInputDetail(0) ? renderGeometryFromInput(args, 0, birth, outputDetail, errorMessage)
                                                     : renderGeometryGenerator(birth, outputDetail, errorMessage);
    postMessage(status == eStatusOK, result);

    return status;
} // ParticleEmit::renderGeometry

std::string
ParticleEmit::beginOnSource() const
{
    const std::uint64_t generation = LoopEnd::getGraphGeneration();
    {
        std::lock_guard<std::mutex> lock(_beginWalkMutex);
        if (_beginWalkDone && (_beginWalkGeneration == generation)) {
            const NodePtr begin = _beginOnSource.lock();

            return begin ? begin->getScriptName_mt_safe() : std::string();
        }
    }

    NodePtr found;
    const NodePtr node = getNode();
    std::vector<NodePtr> pending;
    std::set<const Node*> visited;
    if (node) {
        pending.push_back(node->getInput(1));
    }
    while (!pending.empty()) {
        const NodePtr up = pending.back();
        pending.pop_back();
        if (!up || !visited.insert(up.get()).second) {
            continue;
        }
        if (GeoSolverBegin::isGeoSolverBegin(up)) {
            found = up;
            break;
        }
        // A closed solver outputs its own result, not a Begin's previous frame, so its body is no
        // part of the source; what starts it is.
        const GeoSolverEnd* end = GeoSolverEnd::isGeoSolverEnd(up) ? dynamic_cast<const GeoSolverEnd*>(up->getEffectInstance().get()) : nullptr;
        if (end) {
            for (const NodePtr& begin : end->getBegins()) {
                visited.insert(begin.get());
                for (int i = 0; i < begin->getNInputs(); ++i) {
                    pending.push_back(begin->getInput(i));
                }
            }
            continue;
        }
        // getInput() already steps through pass-through Groups and their Inputs; a Group that
        // renders itself is entered at its Output too.
        if (NodeGroup* group = up->isEffectGroup()) {
            pending.push_back(group->getOutputNodeInput(false));
        }
        for (int i = 0; i < up->getNInputs(); ++i) {
            pending.push_back(up->getInput(i));
        }
    }

    std::lock_guard<std::mutex> lock(_beginWalkMutex);
    _beginWalkDone = true;
    _beginWalkGeneration = generation;
    _beginOnSource = found;

    return found ? found->getScriptName_mt_safe() : std::string();
} // ParticleEmit::beginOnSource

void
ParticleEmit::postMessage(bool born,
                          const ParticleEmitResult& result)
{
    // A failed birth keeps only the Source warning: a Begin on Source is the likeliest cause.
    const std::string info = born ? result.info : std::string();
    std::string warning = born ? result.warning : std::string();
    const std::string begin = beginOnSource();
    if (!begin.empty()) {
        const std::string reaches = tr("ParticleEmit: Source reaches %1, which outputs the particles of the frame before, so "
                                       "they become the geometry particles are born from. Connect the emitter geometry "
                                       "directly to Source.")
                                        .arg(QString::fromStdString(begin))
                                        .toStdString();
        warning = warning.empty() ? reaches : reaches + "\n" + warning;
    }
    if (!warning.empty()) {
        if (!info.empty()) {
            warning += "\n" + info;
        }
        setPersistentMessage(eMessageTypeWarning, warning);
    } else if (!info.empty()) {
        if (const NodePtr infoNode = getNode()) {
            infoNode->setQuietInfoMessage(info);
        }
    } else {
        clearPersistentMessage(false);
    }
}

bool
ParticleEmit::evaluateSource(double time,
                             const ParticleGpuEmitArgs& args,
                             GeoDetailConstPtr* detail,
                             std::string* error) const
{
    const EffectInstancePtr input = getInput(1);
    if (!input || !input->producesGeometryData()) {
        return true;
    }
    std::string inputError;
    const RenderRoIRetCode code = input->evaluateGeometry(EvaluateGeometryArgs(time, args.view, args.byPassCache, args.context), detail, &inputError);
    if (code != eRenderRoIRetCodeOk) {
        *error = (code == eRenderRoIRetCodeAborted) ? std::string("aborted") : inputError;

        return false;
    }

    return true;
}

bool
ParticleEmit::gpuEmit(GeoDetailBuilder& particles,
                      const ParticleGpuEmitArgs& args,
                      std::string* error)
{
    const ParticleEmitParams params = readParams(args.time, args.view);
    const double before = std::floor(args.time);
    const double after = std::ceil(args.time);
    GeoDetailConstPtr first;
    GeoDetailConstPtr second;
    if (!evaluateSource(before, args, &first, error)) {
        return false;
    }
    if (after == before) {
        second = first;
    } else if (!evaluateSource(after, args, &second, error)) {
        return false;
    }
    const GeoDetailConstPtr source = particleEmitInterpolate(first, second, args.time - before);
    if (args.aborted && args.aborted()) {
        *error = "aborted";

        return false;
    }
    ParticleEmitResult result;
    if (!source) {
        const bool prepared = particleEmitNoSource(particles, &result, error);
        postMessage(prepared, result);

        return prepared;
    }

    ParticleEmitStep step = GeoParticleBirth::stepFromContext(getFullyQualifiedName(), args.time, getApp() ? getApp()->getProjectFrameRate() : 0., args.context.get());
    step.planar = ParticleSolverEnd::spaceEnclosing(getNode()) == eGeoParticleSpace2D;
    bool born = false;
    try {
        born = particleEmitBirth(particles, *source, params, step, &result, error, args.aborted);
    } catch (const std::exception& e) {
        *error = std::string("ParticleEmit: ") + e.what();
    }
    postMessage(born, result);

    return born;
} // ParticleEmit::gpuEmit

namespace {

constexpr std::uint32_t kNoWord = 0xFFFFFFFFu;

// The words of a birth item's header, as particlebirth.slang reads them.
enum ItemWordEnum : std::uint32_t {
    kItemCount = 0,
    kItemBaseLow,
    kItemBaseHigh,
    kItemNextId,
    kItemOptions,
    kItemBlend,
    kItemLife,
    kItemLifeVariance,
    kItemInitial,
    kItemVariance = kItemInitial + 3,
    kItemInheritVelocity = kItemVariance + 3,
    kItemPscale,
    kItemPscaleTuple,
    kItemColP,
    kItemColId,
    kItemColAge,
    kItemColLife,
    kItemColForce,
    kItemColDead,
    kItemColMass,
    kItemColV,
    kItemColPscale,
    kItemCdf,
    kItemCdfInItems,
    kItemCdfSize,
    kItemElements,
    kItemPositionsNearer,
    kItemPositionsOther,
    kItemVelClass,
    kItemVelTuple,
    kItemVelNearer,
    kItemVelOther,
    kItemVelBlended,
    kItemInheritedCount,
    kItemInheritedList,
    kItemGridCount,
    kItemGridList,
    kItemSplit,
    kItemHeaderWords,
};
static_assert(kItemSplit == 41);

constexpr std::uint32_t kOptionPlanar = 1u;
constexpr std::uint32_t kOptionWriteMass = 2u;
constexpr std::uint32_t kOptionBlended = 4u;

std::uint32_t
floatBits(double value)
{
    const float f = (float)value;
    std::uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof bits);

    return bits;
}

void
push64(std::vector<std::uint32_t>* words,
       std::uint64_t value)
{
    words->push_back((std::uint32_t)(value & 0xFFFFFFFFull));
    words->push_back((std::uint32_t)(value >> 32));
}

void
pushCdf(std::vector<std::uint32_t>* words,
        const GeoParticleCdf& cdf)
{
    for (std::uint64_t c : cdf.cumulative()) {
        push64(words, c);
    }
}

std::uint32_t
classWord(GeoAttribClassEnum cls)
{
    switch (cls) {
    case eGeoAttribClassVertex:
        return 1u;
    case eGeoAttribClassPrimitive:
        return 2u;
    case eGeoAttribClassPoint:
    case eGeoAttribClassDetail:
    default:
        break;
    }

    return 0u;
}

std::uint32_t
offsetWord(GeoOffset offset)
{
    return ((offset < 0) || (offset >= (GeoOffset)kNoWord)) ? kNoWord : (std::uint32_t)offset;
}

// The source attributes a birth kernel reads, as floats: those particleEmitInterpolate() blends
// and geoTransferBlended() sums without normalizing.
bool
deviceReadable(const GeoAttribute& a)
{
    const GeoStorageEnum storage = a.storage();
    const GeoTypeInfoEnum info = a.typeInfo();

    return !a.isArray() && ((storage == eGeoStorageFloat32) || (storage == eGeoStorageFloat64)) && (info != eGeoTypeInfoNormal)
        && (info != eGeoTypeInfoQuaternion);
}

// The words of the elements placeParticles() picks from, in pick order: a point; the points,
// vertices and primitive of a triangle; or those of a segment.
void
elementWords(ParticleEmitEmissionEnum emission,
             const SourcePlacer& placer,
             std::vector<std::uint32_t>* words)
{
    words->clear();
    switch (emission) {
    case eParticleEmitEmissionPoints:
        for (GeoOffset point : placer.points) {
            words->push_back(offsetWord(point));
        }

        return;
    case eParticleEmitEmissionCurves:
        for (const GeoSampleSegment& s : placer.curves->segments()) {
            const GeoOffset e[] = { s.points[0], s.points[1], s.vertices[0], s.vertices[1], s.primitive };
            for (GeoOffset o : e) {
                words->push_back(offsetWord(o));
            }
        }

        return;
    case eParticleEmitEmissionSurface:
        for (const GeoSampleTriangle& t : placer.surface->triangles()) {
            const GeoOffset e[] = { t.points[0], t.points[1], t.points[2], t.vertices[0], t.vertices[1], t.vertices[2], t.primitive };
            for (GeoOffset o : e) {
                words->push_back(offsetWord(o));
            }
        }

        return;
    case eParticleEmitEmissionVolume:
    default:
        break;
    }
}

struct SourceBlock {
    std::string name;
    GeoAttribClassEnum cls = eGeoAttribClassPoint;
    GeoAttributeDesc desc;
    std::uint32_t at = 0;
};

// Where the words of one frame of the source sit in its table.
class SourceLayout
    : public ParticleGpuBirthLayout {
public:
    std::uint32_t positions = 0;
    std::uint32_t elements = kNoWord;
    // The element words again, which an interpolated frame's elements must match.
    std::vector<std::uint32_t> elementWords;
    std::uint32_t cdf = 0;
    std::uint32_t cdfSize = 0;
    std::vector<SourceBlock> blocks;

    const SourceBlock* block(const std::string& name,
                             GeoAttribClassEnum cls) const
    {
        for (const SourceBlock& b : blocks) {
            if ((b.name == name) && (b.cls == cls)) {
                return &b;
            }
        }

        return nullptr;
    }
};

void
appendBlock(const GeoDetail& detail,
            const std::string& name,
            const SourceAttribute& a,
            std::vector<std::uint32_t>* words,
            SourceLayout* layout)
{
    SourceBlock b;
    b.name = name;
    b.cls = a.cls;
    b.desc = a.attribute->desc();
    b.at = (std::uint32_t)words->size();
    const std::size_t tuple = (std::size_t)a.attribute->tupleSize();
    const std::size_t elements = detail.elementOffsetSize(a.cls);
    const std::size_t stored = std::min(elements, a.attribute->size());
    words->resize(words->size() + elements * tuple, 0u);
    double value[GeoAttribute::kMaxTupleSize];
    for (std::size_t e = 0; e < stored; ++e) {
        geoReadNumeric(*a.attribute, e, std::span<double>(value, tuple));
        for (std::size_t c = 0; c < tuple; ++c) {
            (*words)[b.at + e * tuple + c] = floatBits(value[c]);
        }
    }
    layout->blocks.push_back(std::move(b));
}

// The table of one frame of the source: its point positions, the elements births are placed on
// and their pick, and the values of every attribute the births may inherit.
bool
buildSourceTable(const GeoDetail& detail,
                 const ParticleEmitParams& params,
                 std::vector<std::uint32_t>* words,
                 std::shared_ptr<const ParticleGpuBirthLayout>* out)
{
    const ParticleEmitEmissionEnum emission = params.emission;
    auto layout = std::make_shared<SourceLayout>();
    const std::size_t points = detail.elementOffsetSize(eGeoAttribClassPoint);
    words->assign(points * 3, 0u);
    detail.pointMap().forEachLive([&](GeoIndex,
                                      GeoOffset point) {
        const std::array<double, 3> p = detail.pointPosition(point);
        for (std::size_t c = 0; c < 3; ++c) {
            (*words)[(std::size_t)point * 3 + c] = floatBits(p[c]);
        }
    });

    if (emission != eParticleEmitEmissionVolume) {
        GeoElementMask selected;
        std::string error;
        if (!geoSelectElements(detail, emission == eParticleEmitEmissionPoints ? eGeoAttribClassPoint : eGeoAttribClassPrimitive, params.group, &selected, &error)) {
            return false;
        }
        SourceAttribute density;
        if (!params.densityAttribute.empty()) {
            density = findSourceAttribute(detail, params.densityAttribute, emission);
            if (!density.attribute || !geoIsNumeric(*density.attribute)) {
                return false;
            }
        }
        SourcePlacer placer;
        std::string info;
        if (buildPlacer(detail, params, selected, density, &placer, &info)) {
            elementWords(emission, placer, &layout->elementWords);
            layout->elements = (std::uint32_t)words->size();
            words->insert(words->end(), layout->elementWords.begin(), layout->elementWords.end());
            layout->cdf = (std::uint32_t)words->size();
            layout->cdfSize = (std::uint32_t)placer.pick.size();
            pushCdf(words, placer.pick);
        }
    }

    for (const auto& [name, attribute] : inheritedAttributes(detail, params)) {
        if (deviceReadable(*attribute.attribute)) {
            appendBlock(detail, name, attribute, words, layout.get());
        }
    }
    const SourceAttribute velocity = findSourceAttribute(detail, kGeoParticleAttrVelocity, emission);
    if (velocity.attribute && deviceReadable(*velocity.attribute)) {
        appendBlock(detail, kGeoParticleAttrVelocity, velocity, words, layout.get());
    }
    if (words->size() >= (std::size_t)kNoWord) {
        return false;
    }
    *out = std::move(layout);

    return true;
} // buildSourceTable

std::shared_ptr<const ParticleGpuBirthTable>
findSourceTable(ParticleGpuBirthFrame& frame,
                const GeoDetail& detail,
                const ParticleEmitParams& params)
{
    ContentHasher h;
    h.appendString("ParticleEmit source table");
    h.appendU64(detail.contentHash());
    h.appendI64((std::int64_t)params.emission);
    h.appendString(params.group);
    h.appendString(params.densityAttribute);
    h.appendString(params.inheritAttributes);

    std::shared_ptr<const ParticleGpuBirthTable> table = ParticleGpuBirthTables::find(
        frame, h.finalize(), {}, [&](std::vector<std::uint32_t>* words, std::shared_ptr<const ParticleGpuBirthLayout>* layout) {
            return buildSourceTable(detail, params, words, layout);
        });

    return (table && dynamic_cast<const SourceLayout*>(table->layout.get())) ? table : std::shared_ptr<const ParticleGpuBirthTable>();
}

// Where the words of each grid sit in a grids table.
class GridLayout
    : public ParticleGpuBirthLayout {
public:
    struct Grid {
        std::uint32_t boxes = 0;
        std::uint32_t boxPick = 0;
        std::uint32_t boxCount = 0;
        std::uint32_t transform = 0;
    };
    std::vector<Grid> grids;
};

// The boxes, box picks and index-to-world transforms of the grids, which must be affine for the
// kernel to map index space to world space with one matrix.
bool
buildGridTable(const std::vector<VolumeSource>& volumes,
               std::vector<std::uint32_t>* words,
               std::shared_ptr<const ParticleGpuBirthLayout>* out)
{
    auto layout = std::make_shared<GridLayout>();
    words->clear();
    for (const VolumeSource& v : volumes) {
        const GeoParticleVolumeTable* table = v.cdf.table.get();
        if (!table || !table->transform || !table->transform->isLinear() || table->boxes.empty() || (table->cdf.size() != table->boxes.size())) {
            return false;
        }
        GridLayout::Grid g;
        g.boxes = (std::uint32_t)words->size();
        g.boxCount = (std::uint32_t)table->boxes.size();
        for (const GeoParticleVolumeTable::Box& box : table->boxes) {
            for (int c = 0; c < 3; ++c) {
                words->push_back((std::uint32_t)box.min[c]);
            }
            words->push_back((std::uint32_t)box.dim);
        }
        g.boxPick = (std::uint32_t)words->size();
        pushCdf(words, table->cdf);
        g.transform = (std::uint32_t)words->size();
        const openvdb::Vec3d origin = table->transform->indexToWorld(openvdb::Vec3d(0., 0., 0.));
        const openvdb::Vec3d axes[] = { table->transform->indexToWorld(openvdb::Vec3d(1., 0., 0.)) - origin,
                                        table->transform->indexToWorld(openvdb::Vec3d(0., 1., 0.)) - origin,
                                        table->transform->indexToWorld(openvdb::Vec3d(0., 0., 1.)) - origin };
        for (int c = 0; c < 3; ++c) {
            words->push_back(floatBits(origin[c]));
        }
        for (const openvdb::Vec3d& axis : axes) {
            for (int c = 0; c < 3; ++c) {
                words->push_back(floatBits(axis[c]));
            }
        }
        layout->grids.push_back(g);
        if (words->size() >= (std::size_t)kNoWord) {
            return false;
        }
    }
    *out = std::move(layout);

    return true;
} // buildGridTable

std::shared_ptr<const ParticleGpuBirthTable>
findGridTable(ParticleGpuBirthFrame& frame,
              const std::vector<VolumeSource>& volumes)
{
    ContentHasher h;
    h.appendString("ParticleEmit grid table");
    std::vector<std::shared_ptr<const void>> pins;
    for (const VolumeSource& v : volumes) {
        h.appendU64(static_cast<U64>(reinterpret_cast<std::uintptr_t>(v.cdf.table.get())));
        pins.push_back(v.cdf.table);
    }
    std::shared_ptr<const ParticleGpuBirthTable> table = ParticleGpuBirthTables::find(
        frame, h.finalize(), std::move(pins), [&](std::vector<std::uint32_t>* words, std::shared_ptr<const ParticleGpuBirthLayout>* layout) {
            return buildGridTable(volumes, words, layout);
        });
    const GridLayout* layout = table ? dynamic_cast<const GridLayout*>(table->layout.get()) : nullptr;

    return (layout && (layout->grids.size() == volumes.size())) ? table : std::shared_ptr<const ParticleGpuBirthTable>();
}

enum ColumnEnum {
    eColumnAbsent,
    eColumnFound,
    eColumnUnsupported,
};

// The first of the resident columns of the point attribute name, which must hold tuple
// consecutive components of storage, any of the 32-bit numeric storages when zero is all that
// is written. tuple 0 takes the attribute's own.
ColumnEnum
residentColumns(const ParticleGpuState& state,
                const GeoDetail& particles,
                const char* name,
                GeoStorageEnum storage,
                bool zeroOnly,
                int tuple,
                std::uint32_t* column)
{
    *column = kNoWord;
    const GeoAttribute* a = particles.findAttribute(eGeoAttribClassPoint, name);
    if (!a) {
        return eColumnAbsent;
    }
    const int components = (tuple == 0) ? a->tupleSize() : tuple;
    const GeoStorageEnum stored = a->storage();
    const bool storageOk = zeroOnly ? ((stored == eGeoStorageFloat32) || (stored == eGeoStorageInt32)) : (stored == storage);
    if (a->isArray() || (a->tupleSize() != components) || !storageOk) {
        return eColumnUnsupported;
    }
    const int first = state.column(name, 0);
    if (first < 0) {
        return eColumnUnsupported;
    }
    for (int c = 0; c < components; ++c) {
        const int at = state.column(name, c);
        if ((at != first + c) || (state.columns()[(std::size_t)at].storage != stored)) {
            return eColumnUnsupported;
        }
    }
    *column = (std::uint32_t)first;

    return eColumnFound;
}

} // anonymous namespace

class ParticleEmitGpuBirths
    : public ParticleGpuBirths {
public:
    ParticleEmitGpuBirths(ParticleEmit* node,
                          const ParticleEmitParams& params,
                          const GeoDetailConstPtr& first,
                          const GeoDetailConstPtr& second,
                          double fraction,
                          const ParticleEmitStep& step)
        : _node(node)
        , _params(params)
        , _first(first)
        , _second(second)
        , _fraction(fraction)
        , _step(step)
    {
    }

    virtual bool prepare(const std::function<bool()>& aborted,
                         std::string* error) OVERRIDE FINAL
    {
        try {
            _source = particleEmitInterpolate(_first, _second, _fraction);
            if (_frame) {
                // An endpoint as it is reads its own table; a blend reads both and moves
                // between them on the device.
                if ((_source == _first) || (_source == _second)) {
                    _nearer = _source;
                } else {
                    _blended = true;
                    _nearer = (_fraction < 0.5) ? _first : _second;
                    _other = (_fraction < 0.5) ? _second : _first;
                    _blend = (_fraction < 0.5) ? _fraction : 1. - _fraction;
                }
            }
            _first.reset();
            _second.reset();
            if (!prepareBirthSource(*_source, _params, aborted, &_prepared, &_result, error)) {
                return false;
            }
            if (_params.emission == eParticleEmitEmissionVolume) {
                _placeable = volumesPlaceable(_prepared.volumes);
            } else {
                _placeable = buildPlacer(*_source, _params, _prepared.selected, _prepared.density, &_placer, &_emptyInfo);
            }
        } catch (const std::exception& e) {
            *error = std::string("ParticleEmit: ") + e.what();

            return false;
        }

        return true;
    }

    virtual void count(GeoDetailBuilder& particles) OVERRIDE FINAL
    {
        double carry = 0.;
        const GeoIndex count = GeoParticleBirth::count(particles.detail(), _step, _prepared.birthRate, _params.impulseCount, &carry);
        const GeoIndex born = ((count > 0) && _placeable) ? count : 0;
        GeoParticleBirth::finish(particles, _step, carry, GeoParticleBirth::nextId(particles.detail()) + born);
    }

    virtual bool sample(GeoDetailBuilder& particles,
                        const std::function<bool()>& aborted,
                        std::string* error) OVERRIDE FINAL
    {
        try {
            GeoParticleBirth::prepare(particles);
            double carry = 0.;
            const GeoIndex count = GeoParticleBirth::count(particles.detail(), _step, _prepared.birthRate, _params.impulseCount, &carry);
            const bool volume = _params.emission == eParticleEmitEmissionVolume;
            if ((count > 0) && !volume && !_placeable) {
                _result.info = _emptyInfo;
            }
            if (_frame && (count > 0) && _placeable && placeOnDevice(particles, count, carry)) {
                return true;
            }
            const SourcePlacer* const placer = ((count > 0) && !volume && _placeable) ? &_placer : nullptr;

            return writeBirths(particles, *_source, _params, _step, _prepared, placer, count, carry, aborted, _result, *error);
        } catch (const std::exception& e) {
            *error = std::string("ParticleEmit: ") + e.what();

            return false;
        }
    }

    virtual void report(bool born) OVERRIDE FINAL
    {
        _node->postMessage(born, _result);
    }

    virtual void useDevice(ParticleGpuBirthFrame* frame) OVERRIDE FINAL
    {
        _frame = frame;
        _device.reset();
    }

    virtual std::shared_ptr<ParticleGpuBirthItem> deviceBirths() const OVERRIDE FINAL
    {
        return _device;
    }

private:
    // The item that has the device place and write count births, leaving particles with as many
    // points holding their defaults. False, with particles untouched, when the births are to be
    // written on the CPU.
    bool placeOnDevice(GeoDetailBuilder& particles,
                       GeoIndex count,
                       double carry);

    ParticleEmit* const _node;
    const ParticleEmitParams _params;
    GeoDetailConstPtr _first;
    GeoDetailConstPtr _second;
    const double _fraction;
    const ParticleEmitStep _step;
    GeoDetailConstPtr _source;
    BirthSource _prepared;
    SourcePlacer _placer;
    bool _placeable = false;
    std::string _emptyInfo;
    ParticleEmitResult _result;
    ParticleGpuBirthFrame* _frame = nullptr;
    GeoDetailConstPtr _nearer;
    GeoDetailConstPtr _other;
    bool _blended = false;
    double _blend = 0.;
    std::shared_ptr<ParticleGpuBirthItem> _device;
};

bool
ParticleEmitGpuBirths::placeOnDevice(GeoDetailBuilder& particles,
                                     GeoIndex count,
                                     double carry)
{
    const ParticleEmitEmissionEnum emission = _params.emission;
    const bool volume = emission == eParticleEmitEmissionVolume;
    // Rejection against the density compares doubles the device does not reproduce.
    if (((std::uint64_t)count >= kNoWord) || (_placer.weighted && (emission != eParticleEmitEmissionPoints)) || !_nearer || (_blended && !_other)) {
        return false;
    }
    const ParticleGpuState& state = _frame->state();
    const GeoDetail& detail = particles.detail();
    const bool planar = _step.planar;

    const std::map<std::string, SourceAttribute> inherited = inheritedAttributes(*_source, _params);
    const bool writeMass = !inherited.count(kGeoParticleAttrMass);
    const bool pscaleInherited = inherited.count(kGeoParticleAttrPscale) != 0;

    auto item = std::make_shared<ParticleGpuBirthItem>();
    std::vector<std::uint32_t>& w = item->words;
    w.assign(kItemHeaderWords, kNoWord);

    struct Wanted {
        ItemWordEnum word;
        const char* name;
        GeoStorageEnum storage;
        int tuple;
        bool required;
    };
    const Wanted wanted[] = {
        { kItemColP, GeoDetail::kPositionName, eGeoStorageFloat32, 3, true },
        { kItemColId, kGeoParticleAttrId, eGeoStorageInt32, 1, false },
        { kItemColAge, kGeoParticleAttrAge, eGeoStorageFloat32, 1, false },
        { kItemColLife, kGeoParticleAttrLife, eGeoStorageFloat32, 1, false },
        { kItemColForce, kGeoParticleAttrForce, eGeoStorageFloat32, 3, false },
        { kItemColV, kGeoParticleAttrVelocity, eGeoStorageFloat32, 3, false },
    };
    for (const Wanted& c : wanted) {
        std::uint32_t column = kNoWord;
        const ColumnEnum found = residentColumns(state, detail, c.name, c.storage, false, c.tuple, &column);
        if ((found == eColumnUnsupported) || (c.required && (found != eColumnFound))) {
            return false;
        }
        w[c.word] = column;
    }
    // The writer leaves dead and mass alone unless they are numbers.
    const auto numericColumn = [&](const char* name, bool zeroOnly, std::uint32_t* column) {
        const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, name);
        if (!a || !geoIsNumeric(*a)) {
            *column = kNoWord;

            return true;
        }

        return residentColumns(state, detail, name, eGeoStorageFloat32, zeroOnly, 1, column) == eColumnFound;
    };
    if (!numericColumn(kGeoParticleAttrDead, true, &w[kItemColDead])) {
        return false;
    }
    if (writeMass) {
        if (!numericColumn(kGeoParticleAttrMass, false, &w[kItemColMass])) {
            return false;
        }
    }
    std::uint32_t pscaleTuple = 0;
    if (!pscaleInherited) {
        const GeoAttribute* pscale = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrPscale);
        if (!pscale) {
            return false;
        }
        if (geoIsNumeric(*pscale) && !pscale->isArray()) {
            if (residentColumns(state, detail, kGeoParticleAttrPscale, eGeoStorageFloat32, false, 0, &w[kItemColPscale]) != eColumnFound) {
                return false;
            }
            pscaleTuple = (std::uint32_t)pscale->tupleSize();
        }
    }

    const std::shared_ptr<const ParticleGpuBirthTable> nearer = findSourceTable(*_frame, *_nearer, _params);
    const std::shared_ptr<const ParticleGpuBirthTable> other = _blended ? findSourceTable(*_frame, *_other, _params) : nearer;
    if (!nearer || !other) {
        return false;
    }
    const SourceLayout& nl = static_cast<const SourceLayout&>(*nearer->layout);
    const SourceLayout& ol = static_cast<const SourceLayout&>(*other->layout);
    // A point attribute of a blended frame moves towards the other frame's, as particleEmitInterpolate() has it.
    const auto otherBlock = [&](const std::string& name, GeoAttribClassEnum cls, const SourceBlock& near) -> const SourceBlock* {
        if (!_blended || (cls != eGeoAttribClassPoint)) {
            return nullptr;
        }
        const SourceBlock* b = ol.block(name, cls);

        return (b && (b->desc == near.desc)) ? b : nullptr;
    };

    const GeoParticleRandom random(_params.seed, _step.frame, _step.substep, _step.emitter);
    const std::array<double, 3>& initial = planar ? _params.pixelInitialVelocity : _params.initialVelocity;
    const std::array<double, 3>& variance = planar ? _params.pixelVelocityVariance : _params.velocityVariance;
    const std::int64_t nextId = GeoParticleBirth::nextId(detail);
    w[kItemCount] = (std::uint32_t)count;
    w[kItemBaseLow] = (std::uint32_t)(random.base() & 0xFFFFFFFFull);
    w[kItemBaseHigh] = (std::uint32_t)(random.base() >> 32);
    w[kItemNextId] = (std::uint32_t)(std::uint64_t)nextId;
    w[kItemOptions] = (planar ? kOptionPlanar : 0u) | (writeMass ? kOptionWriteMass : 0u) | (_blended ? kOptionBlended : 0u);
    w[kItemBlend] = floatBits(_blend);
    w[kItemLife] = floatBits(_params.life);
    w[kItemLifeVariance] = floatBits(_params.lifeVariance);
    for (std::uint32_t c = 0; c < 3; ++c) {
        w[kItemInitial + c] = floatBits(initial[c]);
        w[kItemVariance + c] = floatBits(variance[c]);
    }
    w[kItemInheritVelocity] = floatBits(_params.inheritVelocity);
    w[kItemPscale] = floatBits(planar ? _params.pixelPscale : _params.pscale);
    w[kItemPscaleTuple] = pscaleTuple;
    w[kItemPositionsNearer] = nl.positions;
    w[kItemPositionsOther] = ol.positions;
    w[kItemCdf] = 0;
    w[kItemCdfInItems] = 0;
    w[kItemCdfSize] = 0;
    w[kItemElements] = 0;
    w[kItemVelTuple] = 0;
    w[kItemVelNearer] = 0;
    w[kItemVelOther] = 0;
    w[kItemVelBlended] = 0;
    w[kItemGridCount] = 0;
    w[kItemGridList] = 0;
    w[kItemSplit] = 0;

    const SourceAttribute sourceVelocity = findSourceAttribute(*_source, kGeoParticleAttrVelocity, emission);
    if ((w[kItemColV] != kNoWord) && sourceVelocity.attribute && geoIsNumeric(*sourceVelocity.attribute) && (_params.inheritVelocity != 0.)) {
        const SourceBlock* b = nl.block(kGeoParticleAttrVelocity, sourceVelocity.cls);
        if (!b || (b->desc != sourceVelocity.attribute->desc())) {
            return false;
        }
        const SourceBlock* o = otherBlock(kGeoParticleAttrVelocity, sourceVelocity.cls, *b);
        w[kItemVelClass] = classWord(sourceVelocity.cls);
        w[kItemVelTuple] = (std::uint32_t)sourceVelocity.attribute->tupleSize();
        w[kItemVelNearer] = b->at;
        w[kItemVelOther] = o ? o->at : b->at;
        w[kItemVelBlended] = o ? 1u : 0u;
    }

    w[kItemInheritedCount] = (std::uint32_t)inherited.size();
    w[kItemInheritedList] = (std::uint32_t)w.size();
    for (const auto& [name, attribute] : inherited) {
        const GeoAttribute* destination = detail.findAttribute(eGeoAttribClassPoint, name);
        if (!destination || !deviceReadable(*attribute.attribute)) {
            return false;
        }
        std::uint32_t column = kNoWord;
        if (residentColumns(state, detail, name.c_str(), eGeoStorageFloat32, false, isFloatScalarParticleName(name) ? 1 : 0, &column) != eColumnFound) {
            return false;
        }
        const SourceBlock* b = nl.block(name, attribute.cls);
        if (!b || (b->desc != attribute.attribute->desc())) {
            return false;
        }
        const SourceBlock* o = otherBlock(name, attribute.cls, *b);
        const std::uint32_t entry[] = { classWord(attribute.cls),
                                        (std::uint32_t)attribute.attribute->tupleSize(),
                                        (std::uint32_t)destination->tupleSize(),
                                        column,
                                        b->at,
                                        o ? o->at : b->at,
                                        o ? 1u : 0u,
                                        0u };
        w.insert(w.end(), std::begin(entry), std::end(entry));
    }

    if (volume) {
        const std::vector<VolumeSource>& volumes = _prepared.volumes;
        const std::shared_ptr<const ParticleGpuBirthTable> grids = findGridTable(*_frame, volumes);
        if (!grids) {
            return false;
        }
        std::vector<double> weights;
        for (const VolumeSource& v : volumes) {
            weights.push_back(v.cdf.totalVolume);
        }
        GeoParticleCdf split;
        split.assign(weights);
        if (split.empty()) {
            return false;
        }
        const GridLayout& gl = static_cast<const GridLayout&>(*grids->layout);
        w[kItemGridCount] = (std::uint32_t)volumes.size();
        w[kItemGridList] = (std::uint32_t)w.size();
        for (std::size_t k = 0; k < volumes.size(); ++k) {
            const GridLayout::Grid& g = gl.grids[k];
            const std::uint32_t entry[] = { g.boxes, g.boxPick, g.boxCount, g.transform, offsetWord(volumes[k].primitive), offsetWord(volumes[k].point), 0u, 0u };
            w.insert(w.end(), std::begin(entry), std::end(entry));
        }
        w[kItemSplit] = (std::uint32_t)w.size();
        pushCdf(&w, split);
        item->grids = grids;
        item->kernel = ParticleGpuBirthItem::eKernelVolume;
    } else {
        if ((nl.elements == kNoWord) || (nl.cdfSize == 0)) {
            return false;
        }
        w[kItemElements] = nl.elements;
        if (_blended) {
            // The pick follows the blended areas or lengths, over the nearer frame's elements.
            std::vector<std::uint32_t> mine;
            elementWords(emission, _placer, &mine);
            if (mine != nl.elementWords) {
                return false;
            }
            w[kItemCdf] = (std::uint32_t)w.size();
            w[kItemCdfInItems] = 1u;
            w[kItemCdfSize] = (std::uint32_t)_placer.pick.size();
            pushCdf(&w, _placer.pick);
        } else {
            if (nl.cdfSize != _placer.pick.size()) {
                return false;
            }
            w[kItemCdf] = nl.cdf;
            w[kItemCdfSize] = nl.cdfSize;
        }
        item->kernel = (emission == eParticleEmitEmissionPoints) ? ParticleGpuBirthItem::eKernelPoints
            : (emission == eParticleEmitEmissionCurves)          ? ParticleGpuBirthItem::eKernelCurves
                                                                 : ParticleGpuBirthItem::eKernelSurface;
    }
    item->nearer = nearer;
    item->other = _blended ? other : std::shared_ptr<const ParticleGpuBirthTable>();
    item->births = (std::uint64_t)count;

    particles.appendPoints(count);
    GeoParticleBirth::finish(particles, _step, carry, nextId + count);
    _result.born = count;
    _device = std::move(item);

    return true;
} // ParticleEmitGpuBirths::placeOnDevice

bool
ParticleEmit::gpuBirths(const ParticleGpuEmitArgs& args,
                        std::unique_ptr<ParticleGpuBirths>* births,
                        std::string* error)
{
    births->reset();
    const ParticleEmitParams params = readParams(args.time, args.view);
    const double before = std::floor(args.time);
    const double after = std::ceil(args.time);
    GeoDetailConstPtr first;
    GeoDetailConstPtr second;
    if (!evaluateSource(before, args, &first, error)) {
        return false;
    }
    if (after == before) {
        second = first;
    } else if (!evaluateSource(after, args, &second, error)) {
        return false;
    }
    if (args.aborted && args.aborted()) {
        *error = "aborted";

        return false;
    }
    // With nothing on Source, gpuEmit() passes the particles through.
    if (!first && !second) {
        return true;
    }
    ParticleEmitStep step = GeoParticleBirth::stepFromContext(getFullyQualifiedName(), args.time, getApp() ? getApp()->getProjectFrameRate() : 0., args.context.get());
    step.planar = ParticleSolverEnd::spaceEnclosing(getNode()) == eGeoParticleSpace2D;
    *births = std::make_unique<ParticleEmitGpuBirths>(this, params, first, second, args.time - before, step);

    return true;
} // ParticleEmit::gpuBirths

NATRON_NAMESPACE_EXIT
