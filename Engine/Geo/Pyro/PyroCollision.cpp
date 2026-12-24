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

#include "PyroCollision.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <utility>

#include "Engine/Geo/GeoOpenVDB.h"

#pragma push_macro("foreach")
#pragma push_macro("emit")
#undef foreach
#undef emit
#include <openvdb/tools/Interpolation.h>
#pragma pop_macro("emit")
#pragma pop_macro("foreach")

#include "Engine/Geo/GeoSdfCollide.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBConvert.h"

#ifdef NATRON_HAVE_GPU
#include <type_traits>

#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

// The velocities of points, each voxel taking the nearest one's, through a uniform grid of cells
// holding about one point each.
struct PyroPointVelocityLookup {
    std::vector<SparseTileVec3d> positions;
    std::vector<SparseTileVec3d> velocities;
    SparseTileVec3d lo { 0., 0., 0. };
    double cell = 1.;
    std::array<int, 3> dims { 1, 1, 1 };
    // The points of cell c are order[start[c]] to order[start[c + 1] - 1].
    std::vector<std::size_t> start;
    std::vector<std::size_t> order;

    std::size_t cellIndex(int i,
                          int j,
                          int k) const
    {
        return ((std::size_t)k * (std::size_t)dims[1] + (std::size_t)j) * (std::size_t)dims[0] + (std::size_t)i;
    }

    int cellOf(double w,
               std::size_t a) const
    {
        const double c = std::floor((w - lo[a]) / cell);
        if (!(c > 0.)) {
            return 0;
        }

        return (int)std::min(c, (double)(dims[a] - 1));
    }

    void build()
    {
        const std::size_t n = positions.size();
        const double inf = std::numeric_limits<double>::infinity();
        SparseTileVec3d hi { -inf, -inf, -inf };
        lo = { inf, inf, inf };
        for (const SparseTileVec3d& p : positions) {
            for (std::size_t a = 0; a < 3; ++a) {
                lo[a] = std::min(lo[a], p[a]);
                hi[a] = std::max(hi[a], p[a]);
            }
        }
        const double extent = std::max({ hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2] });
        cell = (extent > 0.) ? extent / std::cbrt((double)n) : 1.;
        const std::size_t most = 2 * n + 8;
        for (;;) {
            std::size_t cells = 1;
            for (std::size_t a = 0; a < 3; ++a) {
                dims[a] = std::max(1, (int)std::ceil((hi[a] - lo[a]) / cell));
                cells *= (std::size_t)dims[a];
            }
            if (cells <= most) {
                break;
            }
            cell *= 2.;
        }
        const std::size_t cells = (std::size_t)dims[0] * (std::size_t)dims[1] * (std::size_t)dims[2];
        std::vector<std::size_t> cellOfPoint(n);
        start.assign(cells + 1, 0);
        for (std::size_t p = 0; p < n; ++p) {
            cellOfPoint[p] = cellIndex(cellOf(positions[p][0], 0), cellOf(positions[p][1], 1), cellOf(positions[p][2], 2));
            ++start[cellOfPoint[p] + 1];
        }
        for (std::size_t c = 0; c < cells; ++c) {
            start[c + 1] += start[c];
        }
        std::vector<std::size_t> fill(start.begin(), start.end() - 1);
        order.resize(n);
        for (std::size_t p = 0; p < n; ++p) {
            order[fill[cellOfPoint[p]]++] = p;
        }
    }

    // Searches rings of cells outwards until no cell further out can hold a nearer point.
    SparseTileVec3d nearest(const SparseTileVec3d& world) const
    {
        const int c[3] = { cellOf(world[0], 0), cellOf(world[1], 1), cellOf(world[2], 2) };
        const int reach = std::max({ c[0], dims[0] - 1 - c[0], c[1], dims[1] - 1 - c[1], c[2], dims[2] - 1 - c[2] });
        double best = std::numeric_limits<double>::infinity();
        std::size_t found = 0;
        for (int r = 0; r <= reach; ++r) {
            for (int k = std::max(0, c[2] - r); k <= std::min(dims[2] - 1, c[2] + r); ++k) {
                for (int j = std::max(0, c[1] - r); j <= std::min(dims[1] - 1, c[1] + r); ++j) {
                    for (int i = std::max(0, c[0] - r); i <= std::min(dims[0] - 1, c[0] + r); ++i) {
                        if (std::max({ std::abs(i - c[0]), std::abs(j - c[1]), std::abs(k - c[2]) }) != r) {
                            continue;
                        }
                        const std::size_t cellAt = cellIndex(i, j, k);
                        for (std::size_t s = start[cellAt]; s < start[cellAt + 1]; ++s) {
                            const SparseTileVec3d& p = positions[order[s]];
                            const double dx = p[0] - world[0];
                            const double dy = p[1] - world[1];
                            const double dz = p[2] - world[2];
                            const double d2 = dx * dx + dy * dy + dz * dz;
                            if (d2 < best) {
                                best = d2;
                                found = order[s];
                            }
                        }
                    }
                }
            }
            double bound = std::numeric_limits<double>::infinity();
            for (std::size_t a = 0; a < 3; ++a) {
                if (c[a] - r > 0) {
                    bound = std::min(bound, world[a] - (lo[a] + (double)(c[a] - r) * cell));
                }
                if (c[a] + r + 1 < dims[a]) {
                    bound = std::min(bound, lo[a] + (double)(c[a] + r + 1) * cell - world[a]);
                }
            }
            if ((bound > 0.) && (best <= bound * bound)) {
                break;
            }
        }

        return velocities[found];
    }
};

struct PyroColliderFrame::Impl {
    // One of the two distance sources: a collider built by the particle collision helpers, or a
    // signed grid of its own.
    std::shared_ptr<const GeoSdfField> sdf;
    openvdb::FloatGrid::ConstPtr grid;
    double shell = 0.;
    double voxelSize = 0.;
    bool unsignedDistance = false;
    bool bounded = false;
    SparseTileVec3d lo { 0., 0., 0. };
    SparseTileVec3d hi { 0., 0., 0. };

    // The first of these that is set gives the velocity.
    std::shared_ptr<const GeoSdfVelocity> sdfVelocity;
    openvdb::Vec3SGrid::ConstPtr velocityGrid;
    std::shared_ptr<const PyroPointVelocityLookup> pointVelocity;
    std::shared_ptr<const Impl> volumeOther;
    double secondsToOther = 0.;

    double raw(const SparseTileVec3d& world) const
    {
        if (sdf) {
            return geoSdfFieldDistance(*sdf, world);
        }
        openvdb::FloatGrid::ConstUnsafeAccessor accessor = grid->getConstUnsafeAccessor();
        float value = 0.f;
        openvdb::tools::BoxSampler::sample(accessor, grid->transform().worldToIndex(openvdb::Vec3d(world[0], world[1], world[2])), value);

        return (double)value;
    }

    SparseTileVec3d volumeVelocity(const SparseTileVec3d& world) const
    {
        const double here = raw(world);
        const double there = volumeOther->raw(world);
        const double e = voxelSize;
        SparseTileVec3d gradient;
        double length2 = 0.;
        for (std::size_t a = 0; a < 3; ++a) {
            SparseTileVec3d up = world;
            SparseTileVec3d down = world;
            up[a] += e;
            down[a] -= e;
            gradient[a] = (raw(up) - raw(down)) / (2. * e);
            length2 += gradient[a] * gradient[a];
        }
        // A flat gradient is the constant distance past the band, where the surface is not seen.
        if (!(length2 > 1e-12)) {
            return { 0., 0., 0. };
        }
        const double speed = -(there - here) / secondsToOther / std::sqrt(length2);

        return { speed * gradient[0], speed * gradient[1], speed * gradient[2] };
    }
};

namespace {

// The collision distance outside every collider when the bandwidth is not limited. Finite, so
// that interpolating it against nearby distances stays finite.
constexpr float kFarDistance = 1e30f;

const char* const kAbortedError = "aborted";

typedef std::function<PyroColliderFramePtr()> OtherFrameFunc;

bool
isScalarGrid(const GeoVDBGridBaseConstPtr& grid)
{
    return grid && (grid->isType<openvdb::FloatGrid>() || grid->isType<openvdb::DoubleGrid>());
}

// The grid geoBuildSdfField() would read: the first float or double VDB, the one named surface first.
GeoVDBGridBaseConstPtr
distanceGridOf(const GeoDetail& detail)
{
    GeoVDBGridBaseConstPtr named;
    GeoVDBGridBaseConstPtr first;

    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) != eGeoPrimitiveVDB) {
            return;
        }
        const GeoVDBGridBaseConstPtr& grid = geoVDBGrid(detail, prim);
        if (!isScalarGrid(grid)) {
            return;
        }
        if (!named && (geoVDBName(detail, prim) == "surface")) {
            named = grid;
        }
        if (!first) {
            first = grid;
        }
    });

    return named ? named : first;
}

openvdb::FloatGrid::ConstPtr
floatGridOf(const GeoVDBGridBaseConstPtr& grid,
            std::string* error)
{
    GeoVDBGridBaseConstPtr floats = grid;
    if (!grid->isType<openvdb::FloatGrid>()) {
        floats = geoVDBConvertValues(grid, eGeoVDBValueTypeFloat, eGeoVDBPrecision32, error);
    }

    return std::dynamic_pointer_cast<const openvdb::FloatGrid>(floats);
}

// Null for a non-vector grid: converting a scalar would copy it into every component and read
// as a diagonal velocity.
openvdb::Vec3SGrid::ConstPtr
vectorGridOf(const GeoVDBGridBaseConstPtr& grid)
{
    if (!grid->isType<openvdb::Vec3SGrid>() && !grid->isType<openvdb::Vec3DGrid>() && !grid->isType<openvdb::Vec3IGrid>()) {
        return openvdb::Vec3SGrid::ConstPtr();
    }
    GeoVDBGridBaseConstPtr vectors = grid;
    if (!grid->isType<openvdb::Vec3SGrid>()) {
        std::string ignored;
        vectors = geoVDBConvertValues(grid, eGeoVDBValueTypeVector, eGeoVDBPrecision32, &ignored);
    }

    return std::dynamic_pointer_cast<const openvdb::Vec3SGrid>(vectors);
}

// The box outside which trilinear sampling reads only inactive voxels, which past the band of a
// signed grid hold its background.
void
setGridBounds(PyroColliderFrame::Impl& impl)
{
    impl.bounded = impl.grid->background() > 0.f;
    if (!impl.bounded) {
        return;
    }
    const double inf = std::numeric_limits<double>::infinity();
    impl.lo = { inf, inf, inf };
    impl.hi = { -inf, -inf, -inf };
    const openvdb::CoordBBox box = impl.grid->evalActiveVoxelBoundingBox();
    if (box.empty()) {
        return;
    }
    const openvdb::Vec3d lo(box.min().x() - 1, box.min().y() - 1, box.min().z() - 1);
    const openvdb::Vec3d hi(box.max().x() + 1, box.max().y() + 1, box.max().z() + 1);
    for (int corner = 0; corner < 8; ++corner) {
        const openvdb::Vec3d index((corner & 1) ? hi[0] : lo[0], (corner & 2) ? hi[1] : lo[1], (corner & 4) ? hi[2] : lo[2]);
        const openvdb::Vec3d world = impl.grid->transform().indexToWorld(index);
        for (int c = 0; c < 3; ++c) {
            impl.lo[(std::size_t)c] = std::min(impl.lo[(std::size_t)c], world[c]);
            impl.hi[(std::size_t)c] = std::max(impl.hi[(std::size_t)c], world[c]);
        }
    }
}

// A signed distance grid from @p grid: as it is, or from the 0.5 level of a fog volume when the
// settings allow. False when the fog volume is left out, with a note, or on failure.
bool
signedGridFrom(const GeoVDBGridBaseConstPtr& grid,
               const PyroCollisionSettings& settings,
               PyroColliderFrame::Impl& impl,
               std::vector<std::string>* notes,
               std::string* error)
{
    GeoVDBGridBaseConstPtr distances = grid;
    if (grid->getGridClass() == openvdb::GRID_FOG_VOLUME) {
        if (!settings.collideWithNonSdf) {
            notes->push_back("The collision VDB " + grid->getName() + " is a fog volume and is left out: turn on Collide With Non-SDF to collide with its 0.5 level.");

            return false;
        }
        distances = geoFogToSdf(*grid, 0.5, error);
        if (!distances) {
            return false;
        }
    }
    impl.grid = floatGridOf(distances, error);
    if (!impl.grid) {
        return false;
    }
    impl.voxelSize = impl.grid->voxelSize()[0];
    setGridBounds(impl);

    return true;
}

bool
buildFromSdfField(const GeoDetail& collider,
                  const PyroCollisionSettings& settings,
                  PyroColliderFrame::Impl& impl,
                  std::vector<std::string>* notes,
                  std::string* error)
{
    std::string info;
    impl.sdf = geoBuildSdfField(collider, settings.voxelSize, &info, error);
    if (!impl.sdf) {
        if (!info.empty()) {
            notes->push_back(info);
        }

        return false;
    }
    if (!geoSdfFieldNote(*impl.sdf).empty()) {
        notes->push_back(geoSdfFieldNote(*impl.sdf));
    }
    impl.unsignedDistance = geoSdfFieldIsUnsigned(*impl.sdf);
    if (impl.unsignedDistance) {
        notes->push_back(geoSdfFieldFromGrid(*impl.sdf)
                             ? std::string("The collision VDB is not a level set: it collides as a shell around its surface.")
                             : std::string("The collision geometry is not closed: it collides as a shell around its surface."));
    }
    impl.shell = geoSdfFieldShell(*impl.sdf);
    impl.voxelSize = geoSdfFieldVoxelSize(*impl.sdf);
    impl.bounded = geoSdfFieldBounds(*impl.sdf, &impl.lo, &impl.hi);

    return true;
}

// The distance of @p collider into @p impl. False when there is nothing to collide with or on
// failure, told apart by @p error.
bool
buildDistance(const GeoDetail& collider,
              const PyroCollisionSettings& settings,
              PyroColliderFrame::Impl& impl,
              std::vector<std::string>* notes,
              std::string* error)
{
    if (settings.type == PyroCollisionType::eSdfVolumeVelocity) {
        const GeoVDBGridBaseConstPtr grid = geoFindVDB(collider, settings.sdfName);
        if (!grid) {
            notes->push_back("The collision input has no VDB named " + settings.sdfName + ": nothing to collide with.");

            return false;
        }
        if (!isScalarGrid(grid)) {
            notes->push_back("The collision VDB " + settings.sdfName + " is not a scalar grid: nothing to collide with.");

            return false;
        }

        return signedGridFrom(grid, settings, impl, notes, error);
    }

    const GeoVDBGridBaseConstPtr grid = distanceGridOf(collider);
    if (grid && (grid->getGridClass() == openvdb::GRID_FOG_VOLUME)) {
        return signedGridFrom(grid, settings, impl, notes, error);
    }
    if (!grid && (settings.type == PyroCollisionType::eSource)) {
        notes->push_back("The collision input has no distance VDB: nothing to collide with.");

        return false;
    }

    return buildFromSdfField(collider, settings, impl, notes, error);
}

// The points of @p collider no primitive uses, with their velocities from @p pointVelocities (by
// point offset); null without such points or when all of them are still.
std::shared_ptr<const PyroPointVelocityLookup>
barePointVelocities(const GeoDetail& collider,
                    const std::vector<std::array<double, 3>>& pointVelocities)
{
    if (pointVelocities.empty()) {
        return nullptr;
    }
    std::unordered_set<GeoOffset> used;
    collider.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoVertexRange range = collider.primitiveVertices(prim);
        for (GeoOffset v = 0; v < range.count; ++v) {
            used.insert(collider.vertexPoint(range.start + v));
        }
    });
    std::shared_ptr<PyroPointVelocityLookup> lookup = std::make_shared<PyroPointVelocityLookup>();
    bool moving = false;
    collider.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        if (used.count(point) || ((std::size_t)point >= pointVelocities.size())) {
            return;
        }
        const std::array<double, 3>& v = pointVelocities[(std::size_t)point];
        const std::array<double, 3> p = collider.pointPosition(point);
        lookup->positions.push_back({ p[0], p[1], p[2] });
        lookup->velocities.push_back({ v[0], v[1], v[2] });
        moving = moving || (v[0] != 0.) || (v[1] != 0.) || (v[2] != 0.);
    });
    if (!moving) {
        return nullptr;
    }
    lookup->build();

    return lookup;
}

// The velocity of @p impl. False only when aborted.
bool
buildVelocity(const GeoDetail& collider,
              const GeoDetail* other,
              double secondsToOther,
              const PyroCollisionSettings& settings,
              const OtherFrameFunc& otherFrame,
              PyroColliderFrame::Impl& impl,
              std::vector<std::string>* notes,
              std::string* error,
              const std::function<bool()>& aborted)
{
    if (settings.type == PyroCollisionType::eSdfVolumeVelocity) {
        if (!settings.velocityName.empty()) {
            if (const GeoVDBGridBaseConstPtr grid = geoFindVDB(collider, settings.velocityName)) {
                impl.velocityGrid = vectorGridOf(grid);
            }
            if (!impl.velocityGrid) {
                notes->push_back("The collision input has no vector VDB named " + settings.velocityName + ".");
            }
        }
    } else if (impl.sdf) {
        std::vector<std::array<double, 3>> pointVelocities;
        if (settings.usePointVelocity) {
            pointVelocities = geoColliderPointVelocities(collider, other, secondsToOther);
        }
        impl.sdfVelocity = geoBuildSdfVelocity(collider, *impl.sdf, pointVelocities, aborted);
        if (!impl.sdfVelocity && aborted && aborted()) {
            *error = kAbortedError;

            return false;
        }
        if (!impl.sdfVelocity && (settings.type == PyroCollisionType::eSource)) {
            impl.pointVelocity = barePointVelocities(collider, pointVelocities);
        }
    } else if (const GeoVDBGridBaseConstPtr grid = geoFindVDB(collider, "v")) {
        impl.velocityGrid = vectorGridOf(grid);
    }

    if (impl.sdfVelocity || impl.velocityGrid || impl.pointVelocity || !settings.useVolumeVelocity || !other || !(secondsToOther != 0.) || !std::isfinite(secondsToOther)) {
        return true;
    }
    if (const PyroColliderFramePtr there = otherFrame()) {
        impl.volumeOther = there->impl();
        impl.secondsToOther = secondsToOther;
    }

    return true;
}

PyroColliderFramePtr
buildFrame(const GeoDetail& collider,
           const GeoDetail* other,
           double secondsToOther,
           const PyroCollisionSettings& settings,
           const OtherFrameFunc& otherFrame,
           std::vector<std::string>* notes,
           std::string* error,
           const std::function<bool()>& aborted)
{
    std::vector<std::string> ignoredNotes;
    std::string ignoredError;
    std::vector<std::string>* n = notes ? notes : &ignoredNotes;
    std::string* e = error ? error : &ignoredError;

    try {
        pyroValidateCollisionSettings(settings);
    } catch (const std::invalid_argument& ex) {
        *e = ex.what();

        return PyroColliderFramePtr();
    }
    geoInitializeOpenVDB();

    std::shared_ptr<PyroColliderFrame::Impl> impl = std::make_shared<PyroColliderFrame::Impl>();
    if (!buildDistance(collider, settings, *impl, n, e)) {
        return PyroColliderFramePtr();
    }
    if (!buildVelocity(collider, other, secondsToOther, settings, otherFrame, *impl, n, e, aborted)) {
        return PyroColliderFramePtr();
    }

    return std::make_shared<const PyroColliderFrame>(impl);
}

PyroCollisionSettings
distanceOnly(const PyroCollisionSettings& settings)
{
    PyroCollisionSettings s = settings;
    s.usePointVelocity = false;
    s.useVolumeVelocity = false;

    return s;
}

bool
disjoint(const SparseTileVec3d& lo,
         const SparseTileVec3d& hi,
         const SparseTileVec3d& boxLo,
         const SparseTileVec3d& boxHi)
{
    for (std::size_t c = 0; c < 3; ++c) {
        if ((boxHi[c] < lo[c]) || (boxLo[c] > hi[c])) {
            return true;
        }
    }

    return false;
}

// Velocity voxels a plane leaves less fluid than this fraction of are closed whole, so a plane on
// a face closes that face despite the rounding of its index.
constexpr double kPlaneSliver = 1e-6;

// The scalar tile layers along one axis that velocity voxel layer @p g overlaps, with the
// tolerance the pressure solve's domain uses.
void
velocityLayerTiles(double scale,
                   std::int64_t g,
                   std::int64_t* first,
                   std::int64_t* last)
{
    const double from = (double)g * scale;
    const double to = ((double)g + 1.) * scale;
    const double tol = 1e-12 * std::max(1., std::max(std::abs(from), std::abs(to)));
    const double lo = std::floor(from + tol);
    const double hi = std::max(lo, std::ceil(to - tol) - 1.);
    *first = (std::int64_t)lo >> kSparseTileLog2;
    *last = (std::int64_t)hi >> kSparseTileLog2;
}

// Whether every column of active scalar tiles that velocity voxel layer @p inner overlaps along
// @p axis also overlaps layer @p cut, the next layer towards the plane: the pressure solve then
// holds a voxel of @p cut wherever it holds one of @p inner beside it.
bool
cutLayerHeldBeside(const SparseTileField& field,
                   std::size_t axis,
                   std::int64_t cut,
                   std::int64_t inner)
{
    std::int64_t cutFirst = 0;
    std::int64_t cutLast = 0;
    std::int64_t innerFirst = 0;
    std::int64_t innerLast = 0;
    velocityLayerTiles(field.velocityVoxelScale(), cut, &cutFirst, &cutLast);
    velocityLayerTiles(field.velocityVoxelScale(), inner, &innerFirst, &innerLast);
    if ((innerFirst >= cutFirst) && (innerLast <= cutLast)) {
        return true;
    }
    const std::int64_t nearest = (cut < inner) ? cutLast : cutFirst;
    for (const SparseTileCoord& t : field.topology().coords()) {
        std::array<std::int64_t, 3> c = { t.x, t.y, t.z };
        const std::int64_t layer = c[axis];
        if ((layer < innerFirst) || (layer > innerLast) || ((layer >= cutFirst) && (layer <= cutLast))) {
            continue;
        }
        if (!sparseTileCoordRepresentable(nearest)) {
            return false;
        }
        c[axis] = nearest;
        if (!field.isTileActive({ (std::int32_t)c[0], (std::int32_t)c[1], (std::int32_t)c[2] })) {
            return false;
        }
    }

    return true;
}

} // anonymous namespace

void
pyroValidateCollisionSettings(const PyroCollisionSettings& settings)
{
    if (!(settings.voxelSize > 0.) || !std::isfinite(settings.voxelSize)) {
        throw std::invalid_argument("The collision voxel size must be positive and finite.");
    }
    if (settings.limitBandwidth && (!(settings.bandwidth > 0.) || !std::isfinite(settings.bandwidth))) {
        throw std::invalid_argument("The collision bandwidth must be positive and finite.");
    }
    if (!std::isfinite(settings.offset)) {
        throw std::invalid_argument("The collision offset must be finite.");
    }
    if (!std::isfinite(settings.velocityScale)) {
        throw std::invalid_argument("The collision velocity scale must be finite.");
    }
}

float
pyroCollisionBackground(const SparseTileField& field,
                        const PyroCollisionSettings& settings)
{
    return settings.limitBandwidth ? (float)(settings.bandwidth * field.voxelSize()) : kFarDistance;
}

bool
pyroAddCollisionFields(SparseTileField& field,
                       const PyroCollisionSettings& settings)
{
    bool added = false;
    const float background = pyroCollisionBackground(field, settings);
    const int collision = field.scalarFieldIndex(kPyroCollisionField);

    if (collision < 0) {
        field.addScalarField(kPyroCollisionField, background);
        added = true;
    } else {
        field.setScalarBackground(collision, background);
    }
    if (field.vectorFieldIndex(kPyroCollisionVelocityField) < 0) {
        field.addVectorField(kPyroCollisionVelocityField, { 0.f, 0.f, 0.f });
        added = true;
    }

    return added;
}

PyroColliderFrame::PyroColliderFrame(std::shared_ptr<const Impl> impl)
    : _impl(std::move(impl))
{
}

double
PyroColliderFrame::distance(const SparseTileVec3d& world) const
{
    return _impl->raw(world) - _impl->shell;
}

SparseTileVec3d
PyroColliderFrame::velocity(const SparseTileVec3d& world) const
{
    if (_impl->sdfVelocity) {
        return geoSdfVelocityAt(*_impl->sdfVelocity, world);
    }
    if (_impl->velocityGrid) {
        openvdb::Vec3SGrid::ConstUnsafeAccessor accessor = _impl->velocityGrid->getConstUnsafeAccessor();
        openvdb::Vec3s value(0.f);
        openvdb::tools::BoxSampler::sample(accessor, _impl->velocityGrid->transform().worldToIndex(openvdb::Vec3d(world[0], world[1], world[2])), value);

        return { value[0], value[1], value[2] };
    }
    if (_impl->pointVelocity) {
        return _impl->pointVelocity->nearest(world);
    }
    if (_impl->volumeOther) {
        return _impl->volumeVelocity(world);
    }

    return { 0., 0., 0. };
}

bool
PyroColliderFrame::isShell() const
{
    return _impl->unsignedDistance;
}

double
PyroColliderFrame::shell() const
{
    return _impl->shell;
}

bool
PyroColliderFrame::isMoving() const
{
    return _impl->sdfVelocity || _impl->velocityGrid || _impl->pointVelocity || _impl->volumeOther;
}

bool
PyroColliderFrame::bounds(SparseTileVec3d* lo,
                          SparseTileVec3d* hi) const
{
    if (!_impl->bounded) {
        return false;
    }
    *lo = _impl->lo;
    *hi = _impl->hi;

    return true;
}

PyroColliderFramePtr
pyroBuildColliderFrame(const GeoDetail& collider,
                       const GeoDetail* other,
                       double secondsToOther,
                       const PyroCollisionSettings& settings,
                       const PyroColliderFramePtr& otherFrame,
                       std::vector<std::string>* notes,
                       std::string* error,
                       const std::function<bool()>& aborted)
{
    const OtherFrameFunc there = [&]() {
        if (otherFrame || !other) {
            return otherFrame;
        }

        return buildFrame(*other, nullptr, 0., distanceOnly(settings), OtherFrameFunc(), nullptr, nullptr, aborted);
    };

    return buildFrame(collider, other, secondsToOther, settings, there, notes, error, aborted);
}

void
pyroRasterizeCollision(SparseTileField& field,
                       const std::vector<PyroColliderFramePtr>& colliders,
                       const PyroCollisionSettings& settings)
{
    pyroValidateCollisionSettings(settings);
    pyroAddCollisionFields(field, settings);

    const int collision = field.scalarFieldIndex(kPyroCollisionField);
    const int collisionVelocity = field.vectorFieldIndex(kPyroCollisionVelocityField);
    const float background = pyroCollisionBackground(field, settings);
    const double band = (double)background;
    const double h = field.voxelSize();
    const double scale = settings.velocityScale;

    struct Collider {
        const PyroColliderFrame* frame;
        // A shell thinner than a simulation voxel can fall between voxel centres and leak, so
        // this thickens it to one voxel.
        double extra;
        bool bounded;
        SparseTileVec3d lo;
        SparseTileVec3d hi;
    };
    std::vector<Collider> list;
    for (const PyroColliderFramePtr& c : colliders) {
        if (!c) {
            continue;
        }
        Collider entry;
        entry.frame = c.get();
        entry.extra = c->isShell() ? c->shell() - std::max(c->shell(), h) : 0.;
        entry.bounded = c->bounds(&entry.lo, &entry.hi);
        list.push_back(entry);
    }

    const SparseTileTopology& topology = field.topology();
    field.forEachTile([&](std::int32_t slot) {
        float* d = field.scalarData(collision) + (std::size_t)slot * kSparseTileVoxels;
        float* v = field.vectorData(collisionVelocity) + (std::size_t)slot * kSparseTileVoxels * 3;
        const auto fill = [&]() {
            std::fill(d, d + kSparseTileVoxels, background);
            std::fill(v, v + (std::size_t)kSparseTileVoxels * 3, 0.f);
        };
        if (list.empty()) {
            fill();

            return;
        }
        const SparseTileCoord t = topology.coordOf(slot);
        const int i0 = t.x * kSparseTileDim;
        const int j0 = t.y * kSparseTileDim;
        const int k0 = t.z * kSparseTileDim;
        const SparseTileVec3d boxLo = field.indexToWorld({ (double)i0, (double)j0, (double)k0 });
        const SparseTileVec3d boxHi = field.indexToWorld({ (double)(i0 + kSparseTileDim - 1), (double)(j0 + kSparseTileDim - 1), (double)(k0 + kSparseTileDim - 1) });

        // Past a collider's bounds its distance is one constant, so a tile past every collider's
        // bounds reads what each of its voxels would; it is filled at once when that is past the band.
        if (settings.limitBandwidth) {
            bool skip = true;
            double nearest = std::numeric_limits<double>::infinity();
            for (const Collider& c : list) {
                if (!c.bounded || !disjoint(c.lo, c.hi, boxLo, boxHi)) {
                    skip = false;
                    break;
                }
                nearest = std::min(nearest, c.frame->distance(boxLo) + c.extra);
            }
            if (skip && (nearest - settings.offset > band)) {
                fill();

                return;
            }
        }

        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const SparseTileVec3d p = field.indexToWorld({ (double)(i0 + x), (double)(j0 + y), (double)(k0 + z) });
                    const Collider* nearest = nullptr;
                    double distance = std::numeric_limits<double>::infinity();
                    for (const Collider& c : list) {
                        const double dc = c.frame->distance(p) + c.extra;
                        if (dc < distance) {
                            distance = dc;
                            nearest = &c;
                        }
                    }
                    distance -= settings.offset;
                    const int voxel = sparseTileVoxelOffset(x, y, z);
                    float* vv = v + (std::size_t)voxel * 3;
                    if (settings.limitBandwidth && (std::abs(distance) > band)) {
                        d[voxel] = (distance > 0.) ? background : -background;
                        vv[0] = vv[1] = vv[2] = 0.f;
                        continue;
                    }
                    d[voxel] = (float)std::max(distance, -(double)kFarDistance);
                    const SparseTileVec3d u = nearest ? nearest->frame->velocity(p) : SparseTileVec3d { 0., 0., 0. };
                    for (std::size_t a = 0; a < 3; ++a) {
                        vv[a] = (float)(u[a] * scale);
                    }
                }
            }
        }
    });
} // pyroRasterizeCollision

bool
pyroAnyGroundPlane(const PyroGroundPlanes& planes)
{
    for (const PyroGroundPlane& p : planes) {
        if (p.mode != PyroGroundPlaneMode::eOpen) {
            return true;
        }
    }

    return false;
}

void
pyroValidateGroundPlanes(const PyroGroundPlanes& planes)
{
    for (const PyroGroundPlane& p : planes) {
        if ((p.mode != PyroGroundPlaneMode::eOpen) && !std::isfinite(p.coordinate)) {
            throw std::invalid_argument("A ground plane's coordinate must be finite.");
        }
    }
}

void
pyroApplyGroundPlanes(SparseTileField& field,
                      const PyroGroundPlanes& planes,
                      const PyroCollisionSettings& settings)
{
    pyroValidateGroundPlanes(planes);
    if (!pyroAnyGroundPlane(planes)) {
        return;
    }
    const int collision = field.scalarFieldIndex(kPyroCollisionField);
    const int collisionVelocity = field.vectorFieldIndex(kPyroCollisionVelocityField);
    if ((collision < 0) || (collisionVelocity < 0)) {
        throw std::invalid_argument("The ground planes need the collision fields.");
    }
    const double band = (double)pyroCollisionBackground(field, settings);

    const SparseTileTopology& topology = field.topology();
    field.forEachTile([&](std::int32_t slot) {
        float* d = field.scalarData(collision) + (std::size_t)slot * kSparseTileVoxels;
        float* v = field.vectorData(collisionVelocity) + (std::size_t)slot * kSparseTileVoxels * 3;
        const SparseTileCoord t = topology.coordOf(slot);
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const SparseTileVec3d p = field.indexToWorld({ (double)(t.x * kSparseTileDim + x), (double)(t.y * kSparseTileDim + y),
                                                                   (double)(t.z * kSparseTileDim + z) });
                    double plane = std::numeric_limits<double>::infinity();
                    for (std::size_t a = 0; a < 3; ++a) {
                        if (planes[a].mode == PyroGroundPlaneMode::eClosedBelow) {
                            plane = std::min(plane, p[a] - planes[a].coordinate);
                        } else if (planes[a].mode == PyroGroundPlaneMode::eClosedAbove) {
                            plane = std::min(plane, planes[a].coordinate - p[a]);
                        }
                    }
                    const float clamped = (float)std::clamp(plane, -band, band);
                    const int voxel = sparseTileVoxelOffset(x, y, z);
                    if (clamped < d[voxel]) {
                        d[voxel] = clamped;
                        float* vv = v + (std::size_t)voxel * 3;
                        vv[0] = vv[1] = vv[2] = 0.f;
                    }
                }
            }
        }
    });
} // pyroApplyGroundPlanes

void
pyroGroundPlaneWalls(const SparseTileField& field,
                     const PyroGroundPlanes& planes,
                     PyroMultigridWalls& walls)
{
    pyroValidateGroundPlanes(planes);
    if (!pyroAnyGroundPlane(planes)) {
        return;
    }
    // Far past any representable tile, yet small enough that the multigrid's coarse-level index
    // products stay in 64 bits.
    constexpr int kUnbounded = 1 << 30;
    if (!walls.enabled) {
        walls.enabled = true;
        walls.min.fill(-kUnbounded);
        walls.max.fill(kUnbounded);
        walls.closed.fill(false);
    }
    for (std::size_t a = 0; a < 3; ++a) {
        const PyroGroundPlane& plane = planes[a];
        if (plane.mode == PyroGroundPlaneMode::eOpen) {
            continue;
        }
        const double c = plane.coordinate;
        const double index = std::clamp(field.worldToVelocityIndex({ c, c, c })[a], -(double)kUnbounded, (double)kUnbounded);
        // Only the cells wholly past the plane close; the solid distance cuts the cell the plane
        // crosses, as the walls hold whole cells only. Where the solve holds the cell beside the
        // cut one but not the cut one, the face between them would border vacuum and leak, so the
        // wall then closes at that face, the one nearest the plane.
        if (plane.mode == PyroGroundPlaneMode::eClosedBelow) {
            int lo = (int)std::floor(index + 0.5 + kPlaneSliver);
            const int snapped = (int)std::floor(index) + 1;
            if ((lo < snapped) && !cutLayerHeldBeside(field, a, lo, lo + 1)) {
                lo = snapped;
            }
            if (lo > walls.min[a]) {
                walls.min[a] = lo;
                walls.closed[2 * a] = true;
            }
        } else {
            int hi = (int)std::ceil(index + 0.5 - kPlaneSliver);
            const int snapped = (int)std::ceil(index);
            if ((hi > snapped) && !cutLayerHeldBeside(field, a, hi - 1, hi - 2)) {
                hi = snapped;
            }
            if (hi < walls.max[a]) {
                walls.max[a] = hi;
                walls.closed[2 * a + 1] = true;
            }
        }
    }
} // pyroGroundPlaneWalls

void
pyroCorrectCollisions(SparseTileField& field,
                      const std::vector<std::string>& names)
{
    const int collision = field.scalarFieldIndex(kPyroCollisionField);
    if (collision < 0) {
        return;
    }
    const std::size_t voxels = field.tileCount() * (std::size_t)kSparseTileVoxels;
    const float* d = field.scalarData(collision);
    for (const std::string& name : names) {
        const int scalar = field.scalarFieldIndex(name);
        if ((scalar >= 0) && (scalar != collision)) {
            const float background = field.scalarBackground(scalar);
            float* data = field.scalarData(scalar);
            for (std::size_t i = 0; i < voxels; ++i) {
                if (d[i] < 0.f) {
                    data[i] = background;
                }
            }
        }
        const int vector = field.vectorFieldIndex(name);
        if (vector >= 0) {
            const SparseTileVec3f background = field.vectorBackground(vector);
            float* data = field.vectorData(vector);
            for (std::size_t i = 0; i < voxels; ++i) {
                if (d[i] < 0.f) {
                    std::copy(background.begin(), background.end(), data + i * 3);
                }
            }
        }
    }
}

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kCorrectThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;

// Mirrors PyroCollisionCorrectParams in pyro_collision.slang.
struct PyroCollisionCorrectParams {
    std::uint32_t tiles = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t stride = 1;
    float backgroundX = 0.f;
    float backgroundY = 0.f;
    float backgroundZ = 0.f;
};

static_assert(std::is_trivially_copyable<PyroCollisionCorrectParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroCollisionCorrectParams) == 24, "must match pyro_collision.slang");

} // anonymous namespace

gpu::GpuStatus
pyroCorrectCollisionsGpu(gpu::GpuRecordContext& ctx,
                         const SparseTileField& field,
                         SparseTileFieldGpu& device,
                         const std::vector<std::string>& names)
{
    const int collision = field.scalarFieldIndex(kPyroCollisionField);
    if ((collision < 0) || (device.tileCount() == 0)) {
        return {};
    }
    PyroCollisionCorrectParams p;
    p.tiles = device.tileCount();
    const std::uint64_t groups = std::max<std::uint64_t>(((std::uint64_t)p.tiles * kSparseTileVoxels + kCorrectThreads - 1) / kCorrectThreads, 1);
    const std::uint64_t groupsX = std::min(groups, kMaxGroupsX);
    p.groupsX = (std::uint32_t)groupsX;
    const std::array<std::uint32_t, 3> threads = { (std::uint32_t)groupsX * kCorrectThreads, (std::uint32_t)((groups + groupsX - 1) / groupsX), 1u };

    bool any = false;
    const auto correct = [&](const gpu::GpuBuffer& target, std::uint32_t stride, const SparseTileVec3f& background) {
        p.stride = stride;
        p.backgroundX = background[0];
        p.backgroundY = background[1];
        p.backgroundZ = background[2];
        any = true;

        return ctx.dispatch(gpu::GpuKernelId::pyro_collision_correct, { &device.scalarData(collision), &target }, p, threads);
    };
    for (const std::string& name : names) {
        const int scalar = field.scalarFieldIndex(name);
        if ((scalar >= 0) && (scalar != collision)) {
            const float background = field.scalarBackground(scalar);
            if (gpu::GpuStatus s = correct(device.scalarData(scalar), 1, { background, background, background }); !s) {
                return s;
            }
        }
        const int vector = field.vectorFieldIndex(name);
        if (vector >= 0) {
            if (gpu::GpuStatus s = correct(device.vectorData(vector), 3, field.vectorBackground(vector)); !s) {
                return s;
            }
        }
    }
    if (any) {
        ctx.computeBarrier();
    }

    return {};
} // pyroCorrectCollisionsGpu

#endif // NATRON_HAVE_GPU

PyroColliderCache::PyroColliderCache(std::size_t capacity)
    : _capacity(std::max<std::size_t>(capacity, 1))
{
}

PyroColliderFramePtr
PyroColliderCache::get(const GeoDetail& collider,
                       const GeoDetail* other,
                       double secondsToOther,
                       const PyroCollisionSettings& settings,
                       std::vector<std::string>* notes,
                       std::string* error,
                       const std::function<bool()>& aborted)
{
    const Key key(collider.contentHash(),
                  other ? other->contentHash() : 0,
                  other ? secondsToOther : 0.,
                  (int)settings.type,
                  settings.voxelSize,
                  settings.sdfName,
                  settings.velocityName,
                  settings.usePointVelocity,
                  settings.useVolumeVelocity,
                  settings.collideWithNonSdf);
    {
        std::lock_guard<std::mutex> lock(_mutex);
        const auto found = _entries.find(key);
        if (found != _entries.end()) {
            found->second.lastUse = ++_clock;
            if (notes) {
                notes->insert(notes->end(), found->second.notes.begin(), found->second.notes.end());
            }

            return found->second.frame;
        }
    }

    const OtherFrameFunc there = [&]() {
        return other ? get(*other, nullptr, 0., distanceOnly(settings), nullptr, nullptr, aborted) : PyroColliderFramePtr();
    };
    std::vector<std::string> built;
    std::string failure;
    const PyroColliderFramePtr frame = buildFrame(collider, other, secondsToOther, settings, there, &built, &failure, aborted);
    if (notes) {
        notes->insert(notes->end(), built.begin(), built.end());
    }
    if (!failure.empty()) {
        if (error) {
            *error = failure;
        }

        return frame;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    _entries[key] = Entry { frame, built, ++_clock };
    while (_entries.size() > _capacity) {
        auto oldest = _entries.begin();
        for (auto it = _entries.begin(); it != _entries.end(); ++it) {
            if (it->second.lastUse < oldest->second.lastUse) {
                oldest = it;
            }
        }
        _entries.erase(oldest);
    }

    return frame;
} // PyroColliderCache::get

void
PyroColliderCache::clear()
{
    std::lock_guard<std::mutex> lock(_mutex);
    _entries.clear();
}

NATRON_NAMESPACE_EXIT
