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

#include "PopSource.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include <QtCore/QString>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/Geo/GeoSampler.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/RenderContext.h"

NATRON_NAMESPACE_ENTER

namespace {
// Tries at placing a particle where the density attribute accepts it, before taking the last.
constexpr int kMaxPlacementAttempts = 32;

// Random dimensions of a particle: its pick, its life, its velocity, then three per placement attempt.
constexpr std::uint64_t kDimensionPick = 0;
constexpr std::uint64_t kDimensionLife = 1;
constexpr std::uint64_t kDimensionVelocity = 2;
constexpr std::uint64_t kDimensionPlacement = 5;

std::uint64_t
mix64(std::uint64_t z)
{
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;

    return z ^ (z >> 31);
}

// Counter-based, so a particle's numbers depend on its place among those born and not on the
// order or the thread they are drawn in.
class BirthRandom {
public:
    BirthRandom(int seed,
                std::int64_t frame,
                int substep,
                std::uint64_t emitter)
        : _base(mix64(mix64(mix64(mix64((std::uint64_t)(std::int64_t)seed) ^ (std::uint64_t)frame) ^ (std::uint64_t)(std::int64_t)substep) ^ emitter))
    {
    }

    // Uniform in [0, 1).
    double operator()(std::uint64_t particle,
                      std::uint64_t dimension) const
    {
        const std::uint64_t h = mix64(mix64(_base ^ mix64(particle)) + dimension);

        return (double)(h >> 11) * (1. / 9007199254740992.);
    }

private:
    std::uint64_t _base;
};

struct SourceAttribute {
    const GeoAttribute* attribute = nullptr;
    GeoAttribClassEnum cls = eGeoAttribClassPoint;
};

// Points read point attributes only; surfaces and curves the most specific class carrying the
// name, so per-corner values beat per-point ones and those beat per-primitive ones.
SourceAttribute
findSourceAttribute(const GeoDetail& source,
                    std::string_view name,
                    PopSourceEmissionEnum emission)
{
    SourceAttribute found;
    const GeoAttribClassEnum order[] = { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive };

    for (GeoAttribClassEnum cls : order) {
        if ((emission == ePopSourceEmissionPoints) && (cls != eGeoAttribClassPoint)) {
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
                      PopSourceEmissionEnum emission,
                      std::string* errorMessage)
{
    if (!density.attribute) {
        *errorMessage = (emission == ePopSourceEmissionPoints)
            ? "PopSource: the source has no point attribute '" + name + "' to weight the density by"
            : "PopSource: the source has no attribute '" + name + "' to weight the density by";

        return false;
    }
    if (!geoIsNumeric(*density.attribute)) {
        *errorMessage = "PopSource: the density attribute '" + name + "' is " + geoKindOf(density.attribute->desc()) + ", not a number";

        return false;
    }

    return true;
}

// Places count particles over the source, stratified along the weighted pick so they cover it
// more evenly than independent picks. Returns false with *info set when the source offers no
// place to put them.
bool
placeParticles(const GeoDetail& source,
               const PopSourceParams& params,
               const GeoElementMask& selected,
               const SourceAttribute& density,
               const BirthRandom& random,
               GeoIndex count,
               std::vector<Placement>* placements,
               std::string* info)
{
    const bool weighted = density.attribute != nullptr;
    const std::string weightNote = weighted ? " where the density attribute '" + params.densityAttribute + "' is above zero" : std::string();
    auto pickFor = [&](GeoIndex i, double total) {
        return ((double)i + random((std::uint64_t)i, kDimensionPick)) / (double)count * total;
    };

    placements->clear();
    placements->reserve((std::size_t)count);

    switch (params.emission) {
    case ePopSourceEmissionPoints: {
        std::vector<GeoOffset> points;
        std::vector<double> weights;
        source.pointMap().forEachLive([&](GeoIndex,
                                          GeoOffset point) {
            if (!selected[(std::size_t)point]) {
                return;
            }
            points.push_back(point);
            weights.push_back(weighted ? readDensity(*density.attribute, point) : 1.);
        });
        GeoWeightedPick pick;
        pick.assign(weights);
        if (pick.empty()) {
            *info = "PopSource: the source has no points to give birth from" + weightNote + ".";

            return false;
        }
        for (GeoIndex i = 0; i < count; ++i) {
            Placement placement;
            placement.points[0] = points[pick.find(pickFor(i, pick.total()))];
            placement.p = source.pointPosition(placement.points[0]);
            placements->push_back(placement);
        }

        return true;
    }
    case ePopSourceEmissionCurves: {
        GeoCurveSampler sampler(source, &selected);
        std::vector<std::array<double, 3>> corners;
        if (weighted) {
            std::vector<double> weights;
            corners.reserve(sampler.segments().size());
            weights.reserve(sampler.segments().size());
            for (const GeoSampleSegment& s : sampler.segments()) {
                corners.push_back(densityCorners(density, segmentPlacement(s)));
                weights.push_back(mean(corners.back(), 2));
            }
            sampler.setWeights(weights);
        }
        if (sampler.empty()) {
            *info = "PopSource: the source has no polylines to give birth from" + weightNote + ".";

            return false;
        }
        for (GeoIndex i = 0; i < count; ++i) {
            const std::size_t index = sampler.segmentAt(pickFor(i, sampler.total()));
            const GeoSampleSegment& s = sampler.segments()[index];
            Placement placement = segmentPlacement(s);
            for (int a = 0; a < kMaxPlacementAttempts; ++a) {
                const std::uint64_t dimension = kDimensionPlacement + 3 * (std::uint64_t)a;
                const double t = random((std::uint64_t)i, dimension);
                placement.w = { 1. - t, t, 0. };
                if (!weighted) {
                    break;
                }
                const std::array<double, 3>& d = corners[index];
                if (random((std::uint64_t)i, dimension + 1) * largest(d, 2) < interpolated(d, placement.w, 2)) {
                    break;
                }
            }
            placement.p = GeoCurveSampler::position(s, placement.w[1]);
            placements->push_back(placement);
        }

        return true;
    }
    case ePopSourceEmissionSurface:
    default:
        break;
    }

    GeoSurfaceSampler sampler(source, &selected);
    std::vector<std::array<double, 3>> corners;
    if (weighted) {
        std::vector<double> weights;
        corners.reserve(sampler.triangles().size());
        weights.reserve(sampler.triangles().size());
        for (const GeoSampleTriangle& t : sampler.triangles()) {
            corners.push_back(densityCorners(density, trianglePlacement(t)));
            weights.push_back(mean(corners.back(), 3));
        }
        sampler.setWeights(weights);
    }
    if (sampler.empty()) {
        *info = "PopSource: the source has no polygons to give birth from" + weightNote + ".";

        return false;
    }
    for (GeoIndex i = 0; i < count; ++i) {
        const std::size_t index = sampler.triangleAt(pickFor(i, sampler.total()));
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
            const std::array<double, 3>& d = corners[index];
            if (random((std::uint64_t)i, dimension + 2) * largest(d, 3) < interpolated(d, placement.w, 3)) {
                break;
            }
        }
        placement.p = GeoSurfaceSampler::position(t, placement.w);
        placements->push_back(placement);
    }

    return true;
} // placeParticles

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

GeoAttribute&
detailAttribute(GeoDetailBuilder& particles,
                const std::string& name,
                GeoStorageEnum storage)
{
    return geoConformAttribute(particles, eGeoAttribClassDetail, scalarDesc(name.c_str(), storage));
}

std::int64_t
nextIdOf(const GeoDetail& particles)
{
    if (const GeoAttribute* next = particles.findAttribute(eGeoAttribClassDetail, kPopSourceDetailNextId)) {
        if (geoIsNumeric(*next)) {
            double value[GeoAttribute::kMaxTupleSize];
            geoReadNumeric(*next, 0, std::span<double>(value, (std::size_t)next->tupleSize()));

            return (std::int64_t)value[0];
        }
    }
    std::int64_t next = 0;
    if (const GeoAttribute* id = particles.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrId)) {
        particles.pointMap().forEachLive([&](GeoIndex,
                                             GeoOffset point) {
            next = std::max(next, (std::int64_t)id->get<std::int32_t>((std::size_t)point) + 1);
        });
    }

    return next;
}
} // anonymous namespace

bool
popSourceBirth(GeoDetailBuilder& particles,
               const GeoDetail& source,
               const PopSourceParams& params,
               const PopSourceStep& step,
               PopSourceResult* result,
               std::string* errorMessage)
{
    PopSourceResult local;
    PopSourceResult& out = result ? *result : local;
    std::string localError;
    std::string& error = errorMessage ? *errorMessage : localError;

    out = PopSourceResult();
    try {
        GeoParticles::prepare(particles);
    } catch (const std::exception& e) {
        error = std::string("PopSource: ") + e.what();

        return false;
    }
    // The particles already in the stream were never given a life: they must not die of age now.
    if (!particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrLife)) {
        particles.addAttribute(eGeoAttribClassPoint, scalarDesc(kGeoParticleAttrLife, eGeoStorageFloat32));
        fillAll(particles, kGeoParticleAttrLife, std::numeric_limits<float>::infinity());
    }

    // The fraction of a particle left over is carried to the next substep, so that the count
    // over the simulation is the rate times its length whatever the substeps.
    double carry = 0.;
    if (const GeoAttribute* c = particles.detail().findAttribute(eGeoAttribClassDetail, step.carryAttribute)) {
        if (geoIsNumeric(*c)) {
            double value[GeoAttribute::kMaxTupleSize];
            geoReadNumeric(*c, 0, std::span<double>(value, (std::size_t)c->tupleSize()));
            carry = std::isfinite(value[0]) ? value[0] : 0.;
        }
    }
    const double expected = carry + std::max(0., params.birthRate) * std::max(0., step.seconds);
    // The tolerance keeps a sum of rounded per-substep fractions that should be whole from
    // falling just short of it.
    const double whole = std::floor(expected + 1e-9 * std::max(1., expected));
    GeoIndex count = (GeoIndex)whole;
    carry = expected - whole;
    if (step.substep == 0) {
        count += (GeoIndex)std::max(0, params.impulseCount);
    }

    const PopSourceEmissionEnum emission = params.emission;
    GeoElementMask selected;
    if (!geoSelectElements(source, emission == ePopSourceEmissionPoints ? eGeoAttribClassPoint : eGeoAttribClassPrimitive, params.group,
                           &selected, &error)) {
        error = "PopSource: " + error;

        return false;
    }
    SourceAttribute density;
    if (!params.densityAttribute.empty()) {
        density = findSourceAttribute(source, params.densityAttribute, emission);
        if (!checkDensityAttribute(density, params.densityAttribute, emission, &error)) {
            return false;
        }
    }

    const BirthRandom random(params.seed, step.frame, step.substep, step.emitter);
    std::vector<Placement> placements;
    if ((count > 0) && !placeParticles(source, params, selected, density, random, count, &placements, &out.info)) {
        placements.clear();
    }
    const GeoIndex born = (GeoIndex)placements.size();

    // Inherited attributes: every source attribute the list names, but those the particles own.
    std::vector<std::pair<SourceAttribute, std::string>> inherited;
    {
        std::map<std::string, SourceAttribute> byName;
        const GeoAttribClassEnum classes[] = { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive };
        for (GeoAttribClassEnum cls : classes) {
            if ((emission == ePopSourceEmissionPoints) && (cls != eGeoAttribClassPoint)) {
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
        for (const auto& [name, attribute] : byName) {
            const bool created = !particles.detail().findAttribute(eGeoAttribClassPoint, name);
            if (isFloatScalarParticleName(name)) {
                geoConformAttribute(particles, eGeoAttribClassPoint, scalarDesc(name.c_str(), eGeoStorageFloat32));
                if (created && (name == kGeoParticleAttrMass)) {
                    fillAll(particles, kGeoParticleAttrMass, 1.f);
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

    const std::int64_t nextId = nextIdOf(particles.detail());
    const GeoOffset first = (born > 0) ? particles.appendPoints(born) : 0;

    GeoAttribute* id = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrId);
    GeoAttribute* age = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrAge);
    GeoAttribute* life = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrLife);
    GeoAttribute* velocity = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrVelocity);
    GeoAttribute* force = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrForce);
    GeoAttribute* dead = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrDead);
    GeoAttribute* mass = massInherited ? nullptr : particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrMass);
    std::vector<GeoAttribute*> destinations;
    destinations.reserve(inherited.size());
    for (const auto& [attribute, name] : inherited) {
        destinations.push_back(particles.attributeForWriting(eGeoAttribClassPoint, name));
    }

    for (GeoIndex i = 0; i < born; ++i) {
        const Placement& placement = placements[(std::size_t)i];
        const GeoOffset point = first + (GeoOffset)i;
        const std::size_t offset = (std::size_t)point;
        const std::uint64_t n = (std::uint64_t)i;

        particles.setPointPosition(point, placement.p[0], placement.p[1], placement.p[2]);
        if (id) {
            id->set<std::int32_t>(offset, (std::int32_t)(nextId + i));
        }
        if (age) {
            age->set<float>(offset, 0.f);
        }
        if (life) {
            const double l = params.life + params.lifeVariance * (2. * random(n, kDimensionLife) - 1.);
            life->set<float>(offset, (float)std::max(0., l));
        }
        if (velocity) {
            double v[3];
            for (int c = 0; c < 3; ++c) {
                v[c] = params.initialVelocity[c] + params.velocityVariance[c] * (2. * random(n, kDimensionVelocity + (std::uint64_t)c) - 1.);
            }
            if (inheritVelocity) {
                std::array<GeoOffset, 3> offsets {};
                std::array<double, 3> weights {};
                const int corners = cornersOf(sourceVelocity, placement, &offsets, &weights);
                const GeoAttribute& sv = *sourceVelocity.attribute;
                double value[GeoAttribute::kMaxTupleSize];
                for (int k = 0; k < corners; ++k) {
                    geoReadNumeric(sv, (std::size_t)offsets[k], std::span<double>(value, (std::size_t)sv.tupleSize()));
                    for (int c = 0; c < std::min(3, sv.tupleSize()); ++c) {
                        v[c] += params.inheritVelocity * weights[k] * value[c];
                    }
                }
            }
            const float vf[3] = { (float)v[0], (float)v[1], (float)v[2] };
            velocity->setTuple<float>(offset, std::span<const float>(vf, 3));
        }
        if (force) {
            const float zero[3] = { 0.f, 0.f, 0.f };
            force->setTuple<float>(offset, std::span<const float>(zero, 3));
        }
        if (dead && geoIsNumeric(*dead)) {
            const double zero[GeoAttribute::kMaxTupleSize] = {};
            geoWriteNumeric(*dead, offset, std::span<const double>(zero, (std::size_t)dead->tupleSize()));
        }
        if (mass && geoIsNumeric(*mass)) {
            double one[GeoAttribute::kMaxTupleSize];
            std::fill(one, one + mass->tupleSize(), 1.);
            geoWriteNumeric(*mass, offset, std::span<const double>(one, (std::size_t)mass->tupleSize()));
        }
        for (std::size_t a = 0; a < inherited.size(); ++a) {
            if (!destinations[a]) {
                continue;
            }
            std::array<GeoOffset, 3> offsets {};
            std::array<double, 3> weights {};
            const int corners = cornersOf(inherited[a].first, placement, &offsets, &weights);
            geoTransferBlended(*destinations[a], offset, *inherited[a].first.attribute, std::span<const GeoOffset>(offsets.data(), (std::size_t)corners),
                               std::span<const double>(weights.data(), (std::size_t)corners), 1.);
        }
    }

    detailAttribute(particles, step.carryAttribute, eGeoStorageFloat64).set<double>(0, carry);
    detailAttribute(particles, kPopSourceDetailNextId, eGeoStorageInt32).set<std::int32_t>(0, (std::int32_t)(nextId + born));
    out.born = born;

    return true;
} // popSourceBirth

GeoDetailConstPtr
popSourceInterpolate(const GeoDetailConstPtr& a,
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

PopSource::PopSource(NodePtr node)
    : NativeEffectBase(node)
{
}

PopSource::~PopSource()
{
}

const NodeSpec*
PopSource::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PopSource::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobChoicePtr emissionType = createKnob<KnobChoice>(tr("Emission Type").toStdString());
    emissionType->setName(kPopSourceParamEmissionType);
    emissionType->setHintToolTip(tr("What of the Source geometry particles are born from.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("points", tr("Points").toStdString(),
                                       tr("At the source's points, picked at random.").toStdString()));
        options.push_back(ChoiceOption("surface", tr("Surface").toStdString(),
                                       tr("Anywhere on the source's polygons, more where the surface is larger.").toStdString()));
        options.push_back(ChoiceOption("curves", tr("Curves").toStdString(),
                                       tr("Anywhere along the source's polylines, more where they are longer.").toStdString()));
        emissionType->populateChoices(options);
    }
    emissionType->setDefaultValue((int)ePopSourceEmissionSurface);
    emissionType->setAnimationEnabled(false);
    page->addKnob(emissionType);
    _emissionType = emissionType;

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kPopSourceParamGroup);
    group->setHintToolTip(tr("The part of the source particles are born from: a group pattern over its points with "
                             "Emission Type Points, over its primitives otherwise (group names, globs, element "
                             "numbers, @attr comparisons, ! and ^). Empty uses all of it.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    KnobDoublePtr birthRate = createKnob<KnobDouble>(tr("Birth Rate").toStdString());
    birthRate->setName(kPopSourceParamBirthRate);
    birthRate->setHintToolTip(tr("Particles born per second. It can be animated; the fraction of a particle each substep "
                                 "leaves over is carried to the next, so the count over a simulation is exact.")
                                  .toStdString());
    birthRate->setDefaultValue(100.);
    birthRate->setMinimum(0.);
    birthRate->setDisplayMinimum(0.);
    birthRate->setDisplayMaximum(10000.);
    page->addKnob(birthRate);
    _birthRate = birthRate;

    KnobIntPtr impulseCount = createKnob<KnobInt>(tr("Impulse Count").toStdString());
    impulseCount->setName(kPopSourceParamImpulseCount);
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
    densityAttribute->setName(kPopSourceParamDensityAttribute);
    densityAttribute->setHintToolTip(tr("A numeric attribute of the source whose first component weights where particles "
                                        "are born: twice the value, twice the particles. Negative values count as zero. "
                                        "It is read from the points with Emission Type Points, and otherwise from the "
                                        "vertices, points or primitives, the first that has it. Empty weights nothing.")
                                         .toStdString());
    densityAttribute->setAnimationEnabled(false);
    page->addKnob(densityAttribute);
    _densityAttribute = densityAttribute;

    KnobIntPtr seed = createKnob<KnobInt>(tr("Seed").toStdString());
    seed->setName(kPopSourceParamSeed);
    seed->setHintToolTip(tr("Changes where particles are born and their random variations. The same seed always "
                            "gives the same particles, whatever the number of threads.")
                             .toStdString());
    seed->setDefaultValue(0);
    page->addKnob(seed);
    _seed = seed;

    KnobDoublePtr life = createKnob<KnobDouble>(tr("Life").toStdString());
    life->setName(kPopSourceParamLife);
    life->setHintToolTip(tr("Seconds each particle lives, written to its life attribute.").toStdString());
    life->setDefaultValue(100.);
    life->setMinimum(0.);
    life->setDisplayMinimum(0.);
    life->setDisplayMaximum(10.);
    page->addKnob(life);
    _life = life;

    KnobDoublePtr lifeVariance = createKnob<KnobDouble>(tr("Life Variance").toStdString());
    lifeVariance->setName(kPopSourceParamLifeVariance);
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
    initialVelocity->setName(kPopSourceParamInitialVelocity);
    initialVelocity->setHintToolTip(tr("The velocity v each particle is born with, in units per second.").toStdString());
    for (int i = 0; i < 3; ++i) {
        initialVelocity->setDefaultValue(0., i);
        initialVelocity->setDisplayMinimum(-10., i);
        initialVelocity->setDisplayMaximum(10., i);
    }
    page->addKnob(initialVelocity);
    _initialVelocity = initialVelocity;

    KnobDoublePtr velocityVariance = createKnob<KnobDouble>(tr("Velocity Variance").toStdString(), 3);
    velocityVariance->setName(kPopSourceParamVelocityVariance);
    velocityVariance->setHintToolTip(tr("Each component of a particle's initial velocity varies by up to this much either "
                                        "way, at random.")
                                         .toStdString());
    for (int i = 0; i < 3; ++i) {
        velocityVariance->setDefaultValue(0., i);
        velocityVariance->setMinimum(0., i);
        velocityVariance->setDisplayMinimum(0., i);
        velocityVariance->setDisplayMaximum(10., i);
    }
    page->addKnob(velocityVariance);
    _velocityVariance = velocityVariance;

    KnobDoublePtr inheritVelocity = createKnob<KnobDouble>(tr("Inherit Velocity").toStdString());
    inheritVelocity->setName(kPopSourceParamInheritVelocity);
    inheritVelocity->setHintToolTip(tr("How much of the source's velocity attribute v, where a particle is born, is "
                                       "added to its initial velocity: 1 all of it, 0 none.")
                                        .toStdString());
    inheritVelocity->setDefaultValue(1.);
    inheritVelocity->setDisplayMinimum(0.);
    inheritVelocity->setDisplayMaximum(2.);
    page->addKnob(inheritVelocity);
    _inheritVelocity = inheritVelocity;

    KnobStringPtr inheritAttributes = createKnob<KnobString>(tr("Inherit Attributes").toStdString());
    inheritAttributes->setName(kPopSourceParamInheritAttributes);
    inheritAttributes->setHintToolTip(tr("Source attributes each particle takes, interpolated where it is born: names or "
                                         "globs separated by spaces, ^ before one to leave it out. P, v, id, age, life, "
                                         "dead and force belong to the particles and are never taken.")
                                          .toStdString());
    inheritAttributes->setDefaultValue("Cd");
    inheritAttributes->setAnimationEnabled(false);
    page->addKnob(inheritAttributes);
    _inheritAttributes = inheritAttributes;
} // PopSource::initializeKnobs

PopSourceParams
PopSource::readParams(double time,
                      ViewIdx view) const
{
    PopSourceParams p;

    if (const KnobChoicePtr emissionType = _emissionType.lock()) {
        const int value = emissionType->getValueAtTime(time, 0, view);
        p.emission = (value == (int)ePopSourceEmissionPoints) ? ePopSourceEmissionPoints
            : (value == (int)ePopSourceEmissionCurves)        ? ePopSourceEmissionCurves
                                                              : ePopSourceEmissionSurface;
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
    if (const KnobDoublePtr inheritVelocity = _inheritVelocity.lock()) {
        p.inheritVelocity = inheritVelocity->getValueAtTime(time, 0, view);
    }
    if (const KnobStringPtr inheritAttributes = _inheritAttributes.lock()) {
        p.inheritAttributes = inheritAttributes->getValueAtTime(time, 0, view);
    }

    return p;
} // PopSource::readParams

FramesNeededMap
PopSource::getFramesNeeded(double time,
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
PopSource::getExtraContextReads() const
{
    RenderContextReadSet reads;

    reads.add(RenderContextName::loop("frame"));
    reads.add(RenderContextName::loop("substep"));
    reads.add(RenderContextName::loop("dt"));

    return reads;
}

void
PopSource::appendNodeContentHash(ContentHasher& h) const
{
    // The full name tells emitters apart and names the detail attribute of the birth carry.
    h.appendString(getFullyQualifiedName());
}

void
PopSource::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    if (const NodePtr node = getNode()) {
        node->markHashDirty();
    }
}

StatusEnum
PopSource::renderGeometry(const GeoRenderActionArgs& args,
                          GeoDetailConstPtr* outputDetail,
                          std::string* errorMessage)
{
    const PopSourceParams params = readParams(args.time, args.view);
    const double before = std::floor(args.time);
    const double after = std::ceil(args.time);
    const GeoDetailConstPtr first = args.getInputDetail(1, before);
    const GeoDetailConstPtr second = (after != before) ? args.getInputDetail(1, after) : first;
    const GeoDetailConstPtr source = popSourceInterpolate(first, second, args.time - before);

    if (!source) {
        if (errorMessage) {
            *errorMessage = tr("PopSource needs geometry on its Source input.").toStdString();
        }

        return eStatusFailed;
    }

    // Outside a particle solver a step is a frame, the frame at the time rendered.
    PopSourceStep step;
    double frames = 1.;
    step.frame = (std::int64_t)before;
    if (const RenderContextPtr context = getCurrentRenderContext()) {
        if (const RenderContextValue* value = context->find(RenderContextName::loop("frame"))) {
            if (const std::int64_t* frame = std::get_if<std::int64_t>(value)) {
                step.frame = *frame;
            }
        }
        if (const RenderContextValue* value = context->find(RenderContextName::loop("substep"))) {
            if (const std::int64_t* substep = std::get_if<std::int64_t>(value)) {
                step.substep = (int)*substep;
            }
        }
        if (const RenderContextValue* value = context->find(RenderContextName::loop("dt"))) {
            if (const double* dt = std::get_if<double>(value)) {
                frames = *dt;
            }
        }
    }
    const double fps = getApp() ? getApp()->getProjectFrameRate() : 0.;
    step.seconds = (fps > 0.) ? frames / fps : 0.;
    const std::string name = getFullyQualifiedName();
    // FNV-1a: stable across runs and standard libraries, unlike std::hash.
    std::uint64_t emitter = 0xcbf29ce484222325ull;
    for (unsigned char c : name) {
        emitter = (emitter ^ c) * 0x100000001b3ull;
    }
    step.emitter = emitter;
    step.carryAttribute = kPopSourceDetailCarryPrefix + geoEncodeAttribName(name);

    PopSourceResult result;
    const GeoBuildFunc birth = [&](GeoDetailBuilder& particles,
                                   std::string* error) {
        try {
            return popSourceBirth(particles, *source, params, step, &result, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            *error = std::string("PopSource: ") + e.what();

            return eStatusFailed;
        }
    };
    // With nothing on Particles the node starts a stream of its own.
    const StatusEnum status = args.getInputDetail(0) ? renderGeometryFromInput(args, 0, birth, outputDetail, errorMessage)
                                                     : renderGeometryGenerator(birth, outputDetail, errorMessage);
    if ((status == eStatusOK) && !result.info.empty()) {
        setPersistentMessage(eMessageTypeInfo, result.info);
    } else {
        clearPersistentMessage(false);
    }

    return status;
} // PopSource::renderGeometry

NATRON_NAMESPACE_EXIT
