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

#include "GeoPointsFromVolume.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoBVH.h"
#include "Engine/Geo/GeoGroup.h"
#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBConvert.h"
#include "Engine/Geo/GeoVDBSampler.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoScatter.h"
#include "Engine/ParallelRenderArgs.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;

const char* const kAbortedMessage = "Aborted.";

std::uint64_t
mix64(std::uint64_t x)
{
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;

    return x ^ (x >> 31);
}

std::uint64_t
latticeKey(std::int64_t i,
           std::int64_t j,
           std::int64_t k)
{
    return mix64((std::uint64_t)i ^ mix64((std::uint64_t)j ^ mix64((std::uint64_t)k)));
}

// A uniform number in [0, 1) that depends only on the lattice place, the seed and the stream, so
// a point keeps its jitter and dither when the rest of the volume changes.
double
hashUniform(std::uint64_t key,
            int seed,
            std::uint64_t stream)
{
    const std::uint64_t h = mix64(key ^ mix64(((std::uint64_t)(std::uint32_t)seed << 20) ^ stream));

    return (double)(h >> 11) * (1.0 / 9007199254740992.0);
}

// Signed distance to the surface, negative inside.
class Field {
public:
    virtual ~Field() = default;
    virtual double value(const Vec3& p) = 0;
};

class VolumeField final : public Field {
public:
    explicit VolumeField(const openvdb::GridBase& grid)
        : _reader(geoMakeVDBReader(grid))
    {
    }

    double value(const Vec3& p) override
    {
        double out = 0.;
        _reader->sampleWorld(openvdb::Vec3d(p[0], p[1], p[2]), &out);

        return out;
    }

private:
    std::unique_ptr<GeoVDBReader> _reader;
};

// Inside by the parity of ray crossings, distance to the closest polygon. Without distances the
// value is only its sign, -1 inside and 1 outside.
class MeshField final : public Field {
public:
    MeshField(const GeoDetail& mesh,
              bool distances)
        : _bvh(mesh.bvh())
        , _distances(distances)
    {
    }

    double value(const Vec3& p) override
    {
        // A direction off every axis and diagonal, so rays rarely graze a shared edge or corner.
        static const Vec3 direction = { 0.8506508083520399, 0.4253254041760200, 0.3090169943749474 };
        _hits.clear();
        _bvh->intersectTriangles(p, direction, std::numeric_limits<double>::infinity(), _hits);
        std::sort(_hits.begin(), _hits.end(), [](const GeoBVH::Hit& a, const GeoBVH::Hit& b) {
            return a.primitive < b.primitive || (a.primitive == b.primitive && a.distance < b.distance);
        });
        // A non-planar polygon can be crossed twice, at different distances; two of its triangles
        // met at the edge between them give one crossing at one distance.
        std::size_t crossings = 0;
        for (std::size_t n = 0; n < _hits.size(); ++n) {
            if ((n == 0) || (_hits[n].primitive != _hits[n - 1].primitive)
                || (_hits[n].distance - _hits[n - 1].distance > 1e-9 * std::max(1., _hits[n].distance))) {
                ++crossings;
            }
        }
        const bool inside = (crossings % 2) == 1;
        if (!_distances) {
            return inside ? -1. : 1.;
        }
        const GeoBVH::Hit closest = _bvh->closest(p);
        const double distance = closest.primitive < 0 ? std::numeric_limits<double>::infinity() : closest.distance;

        return inside ? -distance : distance;
    }

private:
    std::shared_ptr<const GeoBVH> _bvh;
    bool _distances;
    std::vector<GeoBVH::Hit> _hits;
};

// Whether a world position lies in an active voxel or tile of a float or double grid.
class ActiveVoxels {
public:
    explicit ActiveVoxels(const openvdb::GridBase& grid)
        : _transform(grid.transform())
    {
        if (const openvdb::FloatGrid* g = dynamic_cast<const openvdb::FloatGrid*>(&grid)) {
            _float.emplace(g->getConstAccessor());
        } else if (const openvdb::DoubleGrid* g = dynamic_cast<const openvdb::DoubleGrid*>(&grid)) {
            _double.emplace(g->getConstAccessor());
        }
    }

    bool contains(const openvdb::Coord& voxel) const
    {
        if (_float) {
            return _float->isValueOn(voxel);
        }

        return _double && _double->isValueOn(voxel);
    }

    const openvdb::math::Transform& transform() const
    {
        return _transform;
    }

private:
    const openvdb::math::Transform& _transform;
    std::optional<openvdb::FloatGrid::ConstAccessor> _float;
    std::optional<openvdb::DoubleGrid::ConstAccessor> _double;
};

// The voxel whose cell holds a world position, voxel centres at whole index coordinates.
openvdb::Coord
voxelOf(const openvdb::math::Transform& transform,
        const Vec3& p)
{
    const openvdb::Vec3d index = transform.worldToIndex(openvdb::Vec3d(p[0], p[1], p[2]));

    return openvdb::Coord((openvdb::Int32)std::floor(index[0] + 0.5), (openvdb::Int32)std::floor(index[1] + 0.5),
                          (openvdb::Int32)std::floor(index[2] + 0.5));
}

bool
hasBoundaryEdges(const GeoDetail& mesh,
                 bool* anyPolygon)
{
    std::unordered_map<std::uint64_t, int> edges;
    *anyPolygon = false;
    mesh.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        if (mesh.primitiveType(prim) != eGeoPrimitivePolygon) {
            return;
        }
        const GeoVertexRange range = mesh.primitiveVertices(prim);
        if (range.count < 3) {
            return;
        }
        *anyPolygon = true;
        for (GeoOffset c = 0; c < range.count; ++c) {
            const std::uint64_t a = (std::uint64_t)mesh.vertexPoint(range.start + c);
            const std::uint64_t b = (std::uint64_t)mesh.vertexPoint(range.start + (c + 1) % range.count);
            ++edges[(std::min(a, b) << 32) | std::max(a, b)];
        }
    });
    for (const auto& edge : edges) {
        if (edge.second != 2) {
            return true;
        }
    }

    return false;
}

bool
onlyVolumes(const GeoDetail& source)
{
    bool any = false;
    bool others = false;
    source.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        if (source.primitiveType(prim) == eGeoPrimitiveVDB) {
            any = true;
        } else {
            others = true;
        }
    });

    return any && !others;
}

GeoVDBGridBaseConstPtr
firstVolume(const GeoDetail& source)
{
    GeoVDBGridBaseConstPtr found;
    source.primitiveMap().forEachLive([&](GeoIndex, GeoOffset prim) {
        if (!found && (source.primitiveType(prim) == eGeoPrimitiveVDB)) {
            found = geoVDBGrid(source, prim);
        }
    });

    return found;
}

// The world box an index box of voxels covers, voxel centres at whole index coordinates.
void
worldBounds(const openvdb::math::Transform& transform,
            const openvdb::CoordBBox& box,
            Vec3& lo,
            Vec3& hi)
{
    lo = { std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() };
    hi = { -lo[0], -lo[1], -lo[2] };
    for (int corner = 0; corner < 8; ++corner) {
        const openvdb::Vec3d index((corner & 1) ? box.max().x() + 0.5 : box.min().x() - 0.5,
                                   (corner & 2) ? box.max().y() + 0.5 : box.min().y() - 0.5,
                                   (corner & 4) ? box.max().z() + 0.5 : box.min().z() - 0.5);
        const openvdb::Vec3d w = transform.indexToWorld(index);
        for (int c = 0; c < 3; ++c) {
            lo[(std::size_t)c] = std::min(lo[(std::size_t)c], w[c]);
            hi[(std::size_t)c] = std::max(hi[(std::size_t)c], w[c]);
        }
    }
}

class Lattice {
public:
    Lattice(const GeoPointsFromVolumeParams& params)
        : _offset(params.gridOffset)
        , _tetrahedral(params.pointConfiguration == eGeoPointsFromVolumeConfigurationTetrahedral)
        , _step(_tetrahedral ? params.pointSeparation / std::sqrt(2.) : params.pointSeparation)
    {
    }

    Vec3 position(std::int64_t i,
                  std::int64_t j,
                  std::int64_t k) const
    {
        return { _offset[0] + (double)i * _step, _offset[1] + (double)j * _step, _offset[2] + (double)k * _step };
    }

    // Calls visit(i, j, k) for every lattice place in the closed world box; false when it asks to stop.
    template <typename F>
    bool forEachIn(const Vec3& lo,
                   const Vec3& hi,
                   F visit) const
    {
        std::int64_t first[3];
        std::int64_t last[3];
        for (int c = 0; c < 3; ++c) {
            first[c] = (std::int64_t)std::ceil((lo[(std::size_t)c] - _offset[(std::size_t)c]) / _step);
            last[c] = (std::int64_t)std::floor((hi[(std::size_t)c] - _offset[(std::size_t)c]) / _step);
        }
        for (std::int64_t k = first[2]; k <= last[2]; ++k) {
            for (std::int64_t j = first[1]; j <= last[1]; ++j) {
                for (std::int64_t i = first[0]; i <= last[0]; ++i) {
                    if (_tetrahedral && (((i + j + k) % 2) != 0)) {
                        continue;
                    }
                    if (!visit(i, j, k)) {
                        return false;
                    }
                }
            }
        }

        return true;
    }

private:
    Vec3 _offset;
    bool _tetrahedral;
    double _step;
};
} // anonymous namespace

bool
geoPointsFromVolume(const GeoDetail& source,
                    const GeoPointsFromVolumeParams& params,
                    GeoDetailBuilder& output,
                    std::string* error,
                    const std::function<bool()>& aborted,
                    std::string* warning)
{
    auto fail = [error](const std::string& message) {
        if (error) {
            *error = message;
        }

        return false;
    };
    auto stop = [&aborted]() {
        return aborted && aborted();
    };
    if (warning) {
        warning->clear();
    }
    const double separation = params.pointSeparation;
    if (!(separation > 0.) || !std::isfinite(separation)) {
        return fail("Point Separation must be above 0.");
    }
    bool anyPrimitive = false;
    source.primitiveMap().forEachLive([&](GeoIndex, GeoOffset) {
        anyPrimitive = true;
    });
    if (!anyPrimitive) {
        return true;
    }

    GeoPointsFromVolumeSourceEnum kind = params.sourceType;
    GeoVDBGridBaseConstPtr volume;
    if (kind == eGeoPointsFromVolumeSourceAuto) {
        if (onlyVolumes(source)) {
            volume = firstVolume(source);
            kind = (volume && (volume->getGridClass() == openvdb::GRID_LEVEL_SET)) ? eGeoPointsFromVolumeSourceSDF : eGeoPointsFromVolumeSourceFog;
        } else {
            kind = eGeoPointsFromVolumeSourceGeometry;
        }
    } else if (kind != eGeoPointsFromVolumeSourceGeometry) {
        volume = firstVolume(source);
    }
    const bool sparse = params.constructionMethod == eGeoPointsFromVolumeConstructionSparseVolume;
    const int extra = std::max(0, params.oversampling - 1);

    // The signed distance the inside test reads, and the grids whose active voxels Sparse Volume visits.
    GeoVDBGridBaseConstPtr sdf;
    std::vector<GeoVDBGridBaseConstPtr> regions;
    std::unique_ptr<Field> field;
    Vec3 boundsLo { 0., 0., 0. };
    Vec3 boundsHi { 0., 0., 0. };
    if (kind == eGeoPointsFromVolumeSourceGeometry) {
        bool anyPolygon = false;
        if (hasBoundaryEdges(source, &anyPolygon)) {
            return fail("The Source polygons are not closed: every edge must be shared by exactly two polygons for the inside to be known.");
        }
        if (!anyPolygon) {
            return fail("The Source has no polygons to fill. Set Source Type to Fog or SDF for a volume.");
        }
        if (sparse || params.convertToFog) {
            GeoPolygonsToSdfParams convert;
            // Half the separation keeps the surface within a quarter separation of the polygons.
            convert.voxelSize = separation * 0.5;
            convert.fillInterior = sparse;
            GeoVDBConvertResult result;
            if (!geoPolygonsToSdf(source, convert, &result, error, GeoVDBEstimateCallback(), aborted)) {
                return false;
            }
            if (result.grids.empty() || !result.grids[0].grid) {
                return fail("The Source polygons gave no volume.");
            }
            sdf = result.grids[0].grid;
            regions.push_back(sdf);
        } else {
            field = std::make_unique<MeshField>(source, params.ditherSurface || (extra > 0));
            bool first = true;
            source.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
                const Vec3 p = source.pointPosition(point);
                for (std::size_t c = 0; c < 3; ++c) {
                    boundsLo[c] = first ? p[c] : std::min(boundsLo[c], p[c]);
                    boundsHi[c] = first ? p[c] : std::max(boundsHi[c], p[c]);
                }
                first = false;
            });
            // Dither keeps places up to half a separation outside the surface, and oversampling
            // scatters up to half a separation from a place, so places that near outside the
            // polygons' bounds can still give points.
            if (params.ditherSurface || (extra > 0)) {
                for (std::size_t c = 0; c < 3; ++c) {
                    boundsLo[c] -= 0.5 * separation;
                    boundsHi[c] += 0.5 * separation;
                }
            }
        }
    } else {
        if (!volume) {
            return fail("The Source has no volume to fill.");
        }
        if (!geoVDBIsFloatScalarGrid(*volume)) {
            return fail("The Source volume must hold float or double values.");
        }
        if (kind == eGeoPointsFromVolumeSourceFog) {
            sdf = geoFogToSdf(*volume, 0.5, error, aborted);
            if (!sdf) {
                return false;
            }
            regions.push_back(volume);
            regions.push_back(sdf);
        } else {
            sdf = volume;
            regions.push_back(sdf);
            if (sparse) {
                std::string fogError;
                if (GeoVDBGridBaseConstPtr fog = geoSdfToFog(*sdf, &fogError)) {
                    regions.push_back(fog);
                }
            }
        }
    }
    if (stop()) {
        return fail(kAbortedMessage);
    }
    if (sdf) {
        field = std::make_unique<VolumeField>(*sdf);
        const GeoBounds b = geoVDBGridBounds(*sdf);
        boundsLo = b.min;
        boundsHi = b.max;
    }

    const double iso = sparse ? params.isovalue : 0.;
    const bool useMin = sparse && params.useMinIsovalue;
    const double minIso = params.minIsovalue;
    const bool invert = params.invertVolume;
    // The signed distance to the filled shape, negative inside: to the Isovalue surface, or with
    // Use Min Isovalue to whichever of the shell's two surfaces is nearer. innerNearer is set when
    // that is the Min Isovalue surface, which faces the other way.
    auto fromSurface = [&](double v, bool* innerNearer) {
        const double outer = v - iso;
        const double inner = minIso - v;
        const bool useInner = useMin && (inner > outer);
        if (innerNearer) {
            *innerNearer = useInner;
        }

        return useInner ? inner : outer;
    };
    auto insideValue = [&](double v) {
        const bool in = fromSurface(v, nullptr) <= 0.;

        return invert ? !in : in;
    };

    Vec3 ditherAxis = params.ditherNormal;
    {
        const double length = std::sqrt(ditherAxis[0] * ditherAxis[0] + ditherAxis[1] * ditherAxis[1] + ditherAxis[2] * ditherAxis[2]);
        if (length > 0.) {
            for (double& c : ditherAxis) {
                c /= length;
            }
        }
    }
    const double ditherCos = std::cos(std::clamp(params.ditherAngle, 0., 180.) * M_PI / 180.);
    auto ditherEligible = [&](const Vec3& p,
                              bool innerNearer) {
        if (params.ditherAngle >= 180.) {
            return true;
        }
        const double h = separation * 0.25;
        Vec3 g;
        for (std::size_t c = 0; c < 3; ++c) {
            Vec3 a = p;
            Vec3 b = p;
            a[c] += h;
            b[c] -= h;
            g[c] = field->value(a) - field->value(b);
        }
        const double length = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
        if (!(length > 0.)) {
            return false;
        }
        const double facing = (g[0] * ditherAxis[0] + g[1] * ditherAxis[1] + g[2] * ditherAxis[2]) / length;

        return (innerNearer ? -facing : facing) >= ditherCos;
    };

    const Lattice lattice(params);
    const double jitter = std::max(0., params.jitterScale) * separation;
    const double band = std::max(0., params.oversamplingBandwidth) * separation;
    std::vector<Vec3> points;
    std::size_t sinceCheck = 0;
    bool stopped = false;

    auto visit = [&](std::int64_t i, std::int64_t j, std::int64_t k, const Vec3& p) {
        const std::uint64_t key = latticeKey(i, j, k);
        const double v = field->value(p);
        bool keep = insideValue(v);
        bool innerNearer = false;
        const double distance = fromSurface(v, &innerNearer);
        if (params.ditherSurface && (std::abs(distance) < 0.5 * separation) && ditherEligible(p, innerNearer)) {
            const double depth = invert ? distance : -distance;
            keep = hashUniform(key, params.jitterSeed, 1) < std::clamp(0.5 + depth / separation, 0., 1.);
        }
        if (keep) {
            Vec3 q = p;
            if (jitter > 0.) {
                for (std::size_t c = 0; c < 3; ++c) {
                    q[c] += (hashUniform(key, params.jitterSeed, 2 + c) - 0.5) * jitter;
                }
            }
            points.push_back(q);
        }
        if ((extra > 0) && (std::abs(distance) <= band)) {
            for (int n = 0; n < extra; ++n) {
                Vec3 r = p;
                for (std::size_t c = 0; c < 3; ++c) {
                    r[c] += (hashUniform(key, params.jitterSeed, 8 + 3 * (std::uint64_t)n + c) - 0.5) * separation;
                }
                if (insideValue(field->value(r))) {
                    points.push_back(r);
                }
            }
        }
    };
    auto polled = [&]() {
        if ((++sinceCheck & 0xfff) == 0 && stop()) {
            stopped = true;
        }

        return !stopped;
    };

    if (sparse) {
        std::vector<ActiveVoxels> earlier;
        for (const GeoVDBGridBaseConstPtr& region : regions) {
            const openvdb::math::Transform& transform = region->transform();
            geoVDBForEachActiveValue(*region, [&](const openvdb::CoordBBox& box, double) {
                Vec3 lo;
                Vec3 hi;
                worldBounds(transform, box, lo, hi);

                return lattice.forEachIn(lo, hi, [&](std::int64_t i, std::int64_t j, std::int64_t k) {
                    if (!polled()) {
                        return false;
                    }
                    // A place is searched from the one voxel whose cell holds it, and only in the
                    // first region that holds it, so boxes sharing a border or regions overlapping
                    // never give it twice.
                    const Vec3 p = lattice.position(i, j, k);
                    if (!box.isInside(voxelOf(transform, p))) {
                        return true;
                    }
                    for (const ActiveVoxels& other : earlier) {
                        if (other.contains(voxelOf(other.transform(), p))) {
                            return true;
                        }
                    }
                    visit(i, j, k, p);

                    return true;
                });
            });
            if (stopped) {
                break;
            }
            earlier.emplace_back(*region);
        }
    } else {
        lattice.forEachIn(boundsLo, boundsHi, [&](std::int64_t i, std::int64_t j, std::int64_t k) {
            if (!polled()) {
                return false;
            }
            visit(i, j, k, lattice.position(i, j, k));

            return true;
        });
    }
    if (stopped) {
        return fail(kAbortedMessage);
    }

    if (params.scatterDensity > 0.) {
        GeoDetailBuilder surface;
        const GeoDetail* scatterOn = &source;
        GeoDetail built;
        // Surface points go on the surface the fill reaches, at Isovalue for every Source Type.
        if ((kind != eGeoPointsFromVolumeSourceGeometry) || (sdf && (iso != 0.))) {
            GeoSdfToPolygonsParams mesh;
            mesh.isovalue = iso;
            if (!geoSdfToPolygons(*sdf, mesh, nullptr, surface, error)) {
                return false;
            }
            built = surface.finish();
            scatterOn = &built;
        }
        if (stop()) {
            return fail(kAbortedMessage);
        }
        GeoScatterParams scatter;
        scatter.forceTotalCount = false;
        scatter.densityScale = params.scatterDensity / (separation * separation);
        scatter.useMaxPointLimit = false;
        scatter.globalSeed = params.jitterSeed;
        scatter.relaxPoints = params.relaxIterations > 0;
        scatter.relaxIterations = std::max(0, params.relaxIterations);
        GeoDetailBuilder scattered;
        if (!scatterGeometry(*scatterOn, scatter, nullptr, scattered, error, warning, aborted)) {
            return false;
        }
        const GeoDetail& s = scattered.detail();
        s.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
            points.push_back(s.pointPosition(point));
        });
    }

    if (points.empty()) {
        return true;
    }
    const GeoOffset first = output.appendPoints((GeoIndex)points.size());
    for (std::size_t n = 0; n < points.size(); ++n) {
        output.setPointPosition(first + (GeoOffset)n, points[n][0], points[n][1], points[n][2]);
    }
    if (params.addScaleAttribute) {
        GeoAttribute& pscale = output.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "pscale", eGeoStorageFloat32, 1, eGeoTypeInfoNone, false });
        const float value = (float)(params.particleRadiusScale * separation);
        for (std::size_t n = 0; n < points.size(); ++n) {
            pscale.set<float>((std::size_t)(first + (GeoOffset)n), value);
        }
    }
    if (params.createOutputGroup && !params.outputGroup.empty()) {
        output.addGroup(eGeoAttribClassPoint, params.outputGroup).addRange(first, first + (GeoOffset)points.size());
    }

    return true;
} // geoPointsFromVolume

GeoPointsFromVolume::GeoPointsFromVolume(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoPointsFromVolume::~GeoPointsFromVolume()
{
}

const NodeSpec*
GeoPointsFromVolume::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoPointsFromVolume::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("auto", tr("Auto").toStdString(),
                                       tr("SDF for a Source of level set volumes only, Fog for other volumes only, Geometry otherwise.").toStdString()));
        options.push_back(ChoiceOption("geometry", tr("Geometry").toStdString(),
                                       tr("Fill closed polygons. Other primitives are left out.").toStdString()));
        options.push_back(ChoiceOption("fog", tr("Fog").toStdString(),
                                       tr("Fill the first volume where its density is above one half.").toStdString()));
        options.push_back(ChoiceOption("sdf", tr("SDF").toStdString(),
                                       tr("Fill the first volume where its signed distance is below Isovalue.").toStdString()));
        _sourceType = geoOpsAddChoiceKnob(this, page, tr("Source Type"), kGeoPointsFromVolumeParamSourceType,
                                          tr("What the Source holds."), options, 0);
    }
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("denseGrid", tr("Dense Grid").toStdString(),
                                       tr("Test every lattice place in the Source's bounding box.").toStdString()));
        options.push_back(ChoiceOption("sparseVolume", tr("Sparse Volume").toStdString(),
                                       tr("Test only the lattice places in the Source volume's active voxels, building one from polygons "
                                          "first. Faster for thin or hollow shapes, and enables the isovalues.")
                                           .toStdString()));
        _constructionMethod = geoOpsAddChoiceKnob(this, page, tr("Construction Method"), kGeoPointsFromVolumeParamConstructionMethod,
                                                  tr("How the inside is searched for points."), options, 1);
    }
    _invertVolume = geoOpsAddBoolKnob(this, page, tr("Invert Volume"), kGeoPointsFromVolumeParamInvertVolume,
                                      tr("Fill the outside instead, within the searched region."), false);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("grid", tr("Grid").toStdString(),
                                       tr("Points on a cubic grid, Point Separation apart along each axis.").toStdString()));
        options.push_back(ChoiceOption("tetrahedral", tr("Tetrahedral").toStdString(),
                                       tr("Points in the densest sphere packing, each Point Separation from its twelve nearest.").toStdString()));
        _pointConfiguration = geoOpsAddChoiceKnob(this, page, tr("Point Configuration"), kGeoPointsFromVolumeParamPointConfiguration,
                                                  tr("The lattice the points sit on."), options, 0);
    }
    _pointSeparation = geoOpsAddDoubleKnob(this, page, tr("Point Separation"), kGeoPointsFromVolumeParamPointSeparation,
                                           tr("The distance between neighbouring points, in scene units."), 1, 0.1, 0.001, 1.);
    if (const KnobDoublePtr knob = _pointSeparation.lock()) {
        knob->setMinimum(0.);
    }
    _isovalue = geoOpsAddDoubleKnob(this, page, tr("Isovalue"), kGeoPointsFromVolumeParamIsovalue,
                                    tr("With Sparse Volume, the signed distance of the surface to fill up to: above 0 grows the shape, "
                                       "below 0 shrinks it."),
                                    1, 0., -1., 1.);
    _useMinIsovalue = geoOpsAddBoolKnob(this, page, tr("Use Min Isovalue"), kGeoPointsFromVolumeParamUseMinIsovalue,
                                        tr("With Sparse Volume, also leave out points deeper than Min Isovalue, filling a shell."), false);
    _minIsovalue = geoOpsAddDoubleKnob(this, page, tr("Min Isovalue"), kGeoPointsFromVolumeParamMinIsovalue,
                                       tr("The signed distance of the inner surface of the shell, below Isovalue."), 1, -1., -1., 0.);
    _jitterSeed = geoOpsAddIntKnob(this, page, tr("Jitter Seed"), kGeoPointsFromVolumeParamJitterSeed,
                                   tr("Picks the random jitter, dither and oversampling."), 0, 0, std::numeric_limits<int>::max(), 100);
    _jitterScale = geoOpsAddDoubleKnob(this, page, tr("Jitter Scale"), kGeoPointsFromVolumeParamJitterScale,
                                       tr("Moves each point randomly by up to half this fraction of Point Separation along each axis. Which "
                                          "points are kept does not change."),
                                       1, 0., 0., 1.);
    _convertToFog = geoOpsAddBoolKnob(this, page, tr("Convert To Fog"), kGeoPointsFromVolumeParamConvertToFog,
                                      tr("With Dense Grid and Geometry, test the inside against a volume built from the polygons at half "
                                         "Point Separation instead of the polygons themselves: faster, but the surface moves by up to a "
                                         "quarter separation."),
                                      false);
    _gridOffset = geoOpsAddDoubleKnob(this, page, tr("Grid Offset"), kGeoPointsFromVolumeParamGridOffset,
                                      tr("Moves the lattice, in scene units. A lattice place sits at the origin plus this offset."), 3, 0., -1., 1.);

    geoOpsAddSeparator(this, page, "attributesSeparator");
    _addScaleAttribute = geoOpsAddBoolKnob(this, page, tr("Add Scale Attribute"), kGeoPointsFromVolumeParamAddScaleAttribute,
                                           tr("Write a pscale point attribute of Particle Radius Scale times Point Separation."), false);
    _particleRadiusScale = geoOpsAddDoubleKnob(this, page, tr("Particle Radius Scale"), kGeoPointsFromVolumeParamParticleRadiusScale,
                                               tr("The pscale written, as a multiple of Point Separation."), 1, 2., 0., 4.);
    _createOutputGroup = geoOpsAddBoolKnob(this, page, tr("Create Output Group"), kGeoPointsFromVolumeParamCreateOutputGroup,
                                           tr("Put the new points in a point group."), false);
    _outputGroup = geoOpsAddStringKnob(this, page, tr("Output Group"), kGeoPointsFromVolumeParamOutputGroup,
                                       tr("The name of the point group."), "pointsfromvolume");

    geoOpsAddSeparator(this, page, "surfaceSeparator");
    _ditherSurface = geoOpsAddBoolKnob(this, page, tr("Dither Surface"), kGeoPointsFromVolumeParamDitherSurface,
                                       tr("Within half a separation of the surface, keep points at random with a chance that falls from "
                                          "one inside to none outside, so the surface is not stepped along the lattice."),
                                       false);
    _ditherNormal = geoOpsAddDoubleKnob(this, page, tr("Dither Normal"), kGeoPointsFromVolumeParamDitherNormal,
                                        tr("The direction the dithered surface faces."), 3, 0., -1., 1.);
    if (const KnobDoublePtr knob = _ditherNormal.lock()) {
        knob->setDefaultValue(1., 1);
    }
    _ditherAngle = geoOpsAddDoubleKnob(this, page, tr("Dither Angle"), kGeoPointsFromVolumeParamDitherAngle,
                                       tr("Only the surface facing within this many degrees of Dither Normal is dithered. 180 dithers all of it."),
                                       1, 180., 0., 180.);
    _scatterDensity = geoOpsAddDoubleKnob(this, page, tr("Scatter Density"), kGeoPointsFromVolumeParamScatterDensity,
                                          tr("Also scatter points on the surface the fill reaches, at Isovalue, this many per Point Separation squared "
                                             "of area. 0 scatters none."),
                                          1, 0., 0., 4.);
    if (const KnobDoublePtr knob = _scatterDensity.lock()) {
        knob->setMinimum(0.);
    }
    _relaxIterations = geoOpsAddIntKnob(this, page, tr("Relax Iterations"), kGeoPointsFromVolumeParamRelaxIterations,
                                        tr("How many times the scattered surface points push apart. 0 leaves them random."), 10, 0,
                                        std::numeric_limits<int>::max(), 50);
    _oversampling = geoOpsAddIntKnob(this, page, tr("Oversampling"), kGeoPointsFromVolumeParamOversampling,
                                     tr("Points tried per lattice place near the surface: above 1, the extra points are placed at random in "
                                        "the place's cell and kept when inside, whether or not the place itself is."),
                                     1, 1, std::numeric_limits<int>::max(), 8);
    _oversamplingBandwidth = geoOpsAddDoubleKnob(this, page, tr("Oversampling Bandwidth"), kGeoPointsFromVolumeParamOversamplingBandwidth,
                                                 tr("How near the surface, in Point Separations, Oversampling applies."), 1, 1., 0., 4.);

    updateEnabled();
} // GeoPointsFromVolume::initializeKnobs

void
GeoPointsFromVolume::updateEnabled()
{
    const KnobChoicePtr method = _constructionMethod.lock();
    const bool sparse = !method || (method->getValue() == (int)eGeoPointsFromVolumeConstructionSparseVolume);
    const KnobChoicePtr type = _sourceType.lock();
    const int typeValue = type ? type->getValue() : 0;
    const bool mayBeGeometry = (typeValue == (int)eGeoPointsFromVolumeSourceAuto) || (typeValue == (int)eGeoPointsFromVolumeSourceGeometry);
    const KnobBoolPtr useMin = _useMinIsovalue.lock();
    if (const KnobDoublePtr knob = _isovalue.lock()) {
        knob->setAllDimensionsEnabled(sparse);
    }
    if (useMin) {
        useMin->setAllDimensionsEnabled(sparse);
    }
    if (const KnobDoublePtr knob = _minIsovalue.lock()) {
        knob->setAllDimensionsEnabled(sparse && useMin && useMin->getValue());
    }
    if (const KnobBoolPtr knob = _convertToFog.lock()) {
        knob->setAllDimensionsEnabled(!sparse && mayBeGeometry);
    }
    const auto enableWhen = [](const KnobBoolWPtr& toggle,
                               const KnobIPtr& field) {
        const KnobBoolPtr on = toggle.lock();
        if (field) {
            field->setAllDimensionsEnabled(on && on->getValue());
        }
    };
    enableWhen(_addScaleAttribute, _particleRadiusScale.lock());
    enableWhen(_createOutputGroup, _outputGroup.lock());
    enableWhen(_ditherSurface, _ditherNormal.lock());
    enableWhen(_ditherSurface, _ditherAngle.lock());
    if (const KnobDoublePtr knob = _oversamplingBandwidth.lock()) {
        const KnobIntPtr oversampling = _oversampling.lock();
        knob->setAllDimensionsEnabled(oversampling && (oversampling->getValue() > 1));
    }
    if (const KnobIntPtr knob = _relaxIterations.lock()) {
        const KnobDoublePtr density = _scatterDensity.lock();
        knob->setAllDimensionsEnabled(density && (density->getValue() > 0.));
    }
} // GeoPointsFromVolume::updateEnabled

void
GeoPointsFromVolume::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoPointsFromVolume::knobChanged(KnobI* k,
                                 ValueChangedReasonEnum /*reason*/,
                                 ViewSpec /*view*/,
                                 double /*time*/,
                                 bool /*originatedFromMainThread*/)
{
    const KnobIPtr watched[] = { _constructionMethod.lock(), _sourceType.lock(), _useMinIsovalue.lock(), _addScaleAttribute.lock(),
                                 _createOutputGroup.lock(), _ditherSurface.lock(), _oversampling.lock(), _scatterDensity.lock() };
    for (const KnobIPtr& knob : watched) {
        if (knob && (k == knob.get())) {
            updateEnabled();

            return true;
        }
    }

    return false;
}

GeoPointsFromVolumeParams
GeoPointsFromVolume::readParams(double time,
                                ViewSpec view) const
{
    using GeoAttribOps::valueAt;

    GeoPointsFromVolumeParams p;
    const int type = valueAt(_sourceType, 0, time, view);
    if ((type >= (int)eGeoPointsFromVolumeSourceAuto) && (type <= (int)eGeoPointsFromVolumeSourceSDF)) {
        p.sourceType = (GeoPointsFromVolumeSourceEnum)type;
    }
    p.constructionMethod = (valueAt(_constructionMethod, 1, time, view) == 0) ? eGeoPointsFromVolumeConstructionDenseGrid : eGeoPointsFromVolumeConstructionSparseVolume;
    p.invertVolume = valueAt(_invertVolume, false, time, view);
    p.pointConfiguration = (valueAt(_pointConfiguration, 0, time, view) == 1) ? eGeoPointsFromVolumeConfigurationTetrahedral : eGeoPointsFromVolumeConfigurationGrid;
    p.pointSeparation = valueAt(_pointSeparation, 0.1, time, view);
    p.isovalue = valueAt(_isovalue, 0., time, view);
    p.useMinIsovalue = valueAt(_useMinIsovalue, false, time, view);
    p.minIsovalue = valueAt(_minIsovalue, -1., time, view);
    p.jitterSeed = valueAt(_jitterSeed, 0, time, view);
    p.jitterScale = valueAt(_jitterScale, 0., time, view);
    p.convertToFog = valueAt(_convertToFog, false, time, view);
    for (int c = 0; c < 3; ++c) {
        p.gridOffset[(std::size_t)c] = valueAt(_gridOffset, 0., time, view, c);
        p.ditherNormal[(std::size_t)c] = valueAt(_ditherNormal, (c == 1) ? 1. : 0., time, view, c);
    }
    p.addScaleAttribute = valueAt(_addScaleAttribute, false, time, view);
    p.particleRadiusScale = valueAt(_particleRadiusScale, 2., time, view);
    p.ditherSurface = valueAt(_ditherSurface, false, time, view);
    p.ditherAngle = valueAt(_ditherAngle, 180., time, view);
    p.scatterDensity = valueAt(_scatterDensity, 0., time, view);
    p.relaxIterations = valueAt(_relaxIterations, 10, time, view);
    p.oversampling = valueAt(_oversampling, 1, time, view);
    p.oversamplingBandwidth = valueAt(_oversamplingBandwidth, 1., time, view);
    p.createOutputGroup = valueAt(_createOutputGroup, false, time, view);
    if (const KnobStringPtr knob = _outputGroup.lock()) {
        p.outputGroup = knob->getValueAtTime(time, 0, view);
    }

    return p;
}

StatusEnum
GeoPointsFromVolume::renderGeometry(const GeoRenderActionArgs& args,
                                    GeoDetailConstPtr* outputDetail,
                                    std::string* errorMessage)
{
    const GeoDetailConstPtr source = args.getInputDetail(0);
    if (!source) {
        if (errorMessage) {
            *errorMessage = tr("GeoPointsFromVolume needs geometry or a volume on its Source input.").toStdString();
        }

        return eStatusFailed;
    }
    const GeoPointsFromVolumeParams params = readParams(args.time, args.view);
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    const AbortableRenderInfoPtr render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    std::function<bool()> aborted;
    if (render) {
        aborted = [render]() {
            return render->isAborted();
        };
    }
    GeoDetailBuilder builder;
    std::string warning;
    if (!geoPointsFromVolume(*source, params, builder, errorMessage, aborted, &warning)) {
        clearPersistentMessage(false);

        return eStatusFailed;
    }
    *outputDetail = std::make_shared<const GeoDetail>(builder.finish());
    if (warning.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warning);
    }

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
