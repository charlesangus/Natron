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

#include "GeoSdfCollide.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoOpenVDB.h"

#pragma push_macro("foreach")
#pragma push_macro("emit")
#undef foreach
#undef emit
#include <openvdb/tools/Interpolation.h>
#pragma pop_macro("emit")
#pragma pop_macro("foreach")

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPage.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBConvert.h"

NATRON_NAMESPACE_ENTER

class GeoSdfField {
public:
    openvdb::FloatGrid::ConstPtr grid;
    bool unsignedDistance = false;
    double voxelSize = 0.;
};

class GeoSdfVelocity {
public:
    openvdb::Vec3SGrid::ConstPtr grid;
};

namespace {

typedef openvdb::Vec3d Vec3;

// Built narrow bands reach this many voxels out from the surface.
constexpr double kExteriorBandVoxels = 3.;
// Voxels the rasterised surface velocity spreads over, enough to cover the exterior band.
constexpr int kVelocitySpreadVoxels = 4;
// An open surface is a shell this many voxels thick on either side, so a march in half-voxel
// steps cannot pass it between two samples.
constexpr double kUnsignedShellVoxels = 0.5;
// How far outside the surface a particle is put back, in voxels, or in units for the ground alone.
constexpr double kSurfaceOffsetVoxels = 0.01;
constexpr double kGroundSurfaceOffset = 1e-4;
constexpr int kBisections = 16;
constexpr int kPushOutIterations = 4;
// Particles one task collides, each task with its own grid accessors.
constexpr std::size_t kParticlesPerTask = 256;

Vec3
toVec(const std::array<double, 3>& a)
{
    return Vec3(a[0], a[1], a[2]);
}

bool
isFinite(const Vec3& v)
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

struct ColliderTriangle {
    std::array<GeoOffset, 3> points;
};

// The live polygons fan-triangulated, and whether every edge is shared by two polygons.
std::vector<ColliderTriangle>
colliderTriangles(const GeoDetail& detail,
                  bool* closed)
{
    std::vector<ColliderTriangle> triangles;
    std::vector<std::pair<GeoOffset, GeoOffset>> edges;

    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) != eGeoPrimitivePolygon) {
            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(prim);
        if (range.count < 3) {
            return;
        }
        for (GeoOffset i = 0; i < range.count; ++i) {
            const GeoOffset a = detail.vertexPoint(range.start + i);
            const GeoOffset b = detail.vertexPoint(range.start + (i + 1) % range.count);
            if (a != b) {
                edges.emplace_back(std::min(a, b), std::max(a, b));
            }
        }
        const GeoOffset p0 = detail.vertexPoint(range.start);
        for (GeoOffset i = 1; i + 1 < range.count; ++i) {
            triangles.push_back(ColliderTriangle { { p0, detail.vertexPoint(range.start + i), detail.vertexPoint(range.start + i + 1) } });
        }
    });
    std::sort(edges.begin(), edges.end());
    *closed = true;
    for (std::size_t i = 0; i < edges.size();) {
        std::size_t j = i + 1;
        while ((j < edges.size()) && (edges[j] == edges[i])) {
            ++j;
        }
        if (j - i == 1) {
            *closed = false;

            break;
        }
        i = j;
    }

    return triangles;
}

// The first float or double VDB primitive's grid, the one named surface first.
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
        if (!grid || !(grid->isType<openvdb::FloatGrid>() || grid->isType<openvdb::DoubleGrid>())) {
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

class FieldReader {
public:
    explicit FieldReader(const GeoSdfField& field)
        : _field(field)
        , _accessor(field.grid->getConstUnsafeAccessor())
    {
    }

    double raw(const Vec3& world)
    {
        float value = 0.f;
        openvdb::tools::BoxSampler::sample(_accessor, _field.grid->transform().worldToIndex(world), value);

        return (double)value;
    }

    // What a particle collides with: the surface, or the shell around an open one.
    double distance(const Vec3& world)
    {
        const double d = raw(world);

        return _field.unsignedDistance ? d - kUnsignedShellVoxels * _field.voxelSize : d;
    }

private:
    const GeoSdfField& _field;
    openvdb::FloatGrid::ConstUnsafeAccessor _accessor;
};

class VelocityReader {
public:
    explicit VelocityReader(const GeoSdfVelocity& velocity)
        : _velocity(velocity)
        , _accessor(velocity.grid->getConstUnsafeAccessor())
    {
    }

    Vec3 at(const Vec3& world)
    {
        openvdb::Vec3s value(0.f);
        openvdb::tools::BoxSampler::sample(_accessor, _velocity.grid->transform().worldToIndex(world), value);

        return Vec3(value[0], value[1], value[2]);
    }

private:
    const GeoSdfVelocity& _velocity;
    openvdb::Vec3SGrid::ConstUnsafeAccessor _accessor;
};

// The collider over one step, read by one thread. s is the fraction of the step.
class StepCollider {
public:
    StepCollider(const GeoSdfCollideParams& params,
                 const GeoSdfCollideStep& step)
        : _step(step)
    {
        const GeoSdfColliderFrame* first = step.before.field ? &step.before : (step.after.field ? &step.after : nullptr);
        const GeoSdfColliderFrame* second = (step.before.field && step.after.field && (step.after.field != step.before.field)) ? &step.after : nullptr;
        if (first) {
            _first.emplace(*first->field);
            if (first->velocity) {
                _firstVelocity.emplace(*first->velocity);
            }
            _voxel = first->field->voxelSize;
        }
        if (second) {
            _second.emplace(*second->field);
            if (second->velocity) {
                _secondVelocity.emplace(*second->velocity);
            }
            _voxel = std::min(_voxel, second->field->voxelSize);
        }
        _ground = params.groundPlane;
        _groundOrigin = toVec(params.groundOrigin);
        _groundNormal = toVec(params.groundNormal);
        if (!_groundNormal.normalize()) {
            _groundNormal = Vec3(0., 1., 0.);
        }
        _offset = hasField() ? kSurfaceOffsetVoxels * _voxel : kGroundSurfaceOffset;
    }

    bool hasField() const
    {
        return _first.has_value();
    }

    double voxel() const
    {
        return _voxel;
    }

    double offset() const
    {
        return _offset;
    }

    double weight(double s) const
    {
        return _step.weightStart + s * (_step.weightEnd - _step.weightStart);
    }

    double fieldDistance(const Vec3& x,
                         double s)
    {
        if (!_first) {
            return std::numeric_limits<double>::infinity();
        }
        const double d = _first->distance(x);
        if (!_second) {
            return d;
        }
        const double w = weight(s);

        return (1. - w) * d + w * _second->distance(x);
    }

    double groundDistance(const Vec3& x) const
    {
        return _ground ? (x - _groundOrigin).dot(_groundNormal) : std::numeric_limits<double>::infinity();
    }

    // The distance to the nearest collider at x, and in *onGround whether it is the ground.
    double distance(const Vec3& x,
                    double s,
                    bool* onGround)
    {
        const double field = fieldDistance(x, s);
        const double ground = groundDistance(x);
        *onGround = ground < field;

        return *onGround ? ground : field;
    }

    Vec3 normal(const Vec3& x,
                double s,
                bool onGround,
                const Vec3& fallback)
    {
        if (onGround || !_first) {
            return _groundNormal;
        }
        const double h = 0.5 * _voxel;
        Vec3 g;
        for (int c = 0; c < 3; ++c) {
            Vec3 e(0.);
            e[c] = h;
            g[c] = fieldDistance(x + e, s) - fieldDistance(x - e, s);
        }
        if (g.normalize()) {
            return g;
        }
        Vec3 f = fallback;

        return f.normalize() ? f : Vec3(0., 1., 0.);
    }

    Vec3 velocity(const Vec3& x,
                  double s,
                  bool onGround)
    {
        if (onGround) {
            return Vec3(0.);
        }
        const Vec3 a = _firstVelocity ? _firstVelocity->at(x) : Vec3(0.);
        if (!_second) {
            return a;
        }
        const Vec3 b = _secondVelocity ? _secondVelocity->at(x) : Vec3(0.);
        const double w = weight(s);

        return a * (1. - w) + b * w;
    }

    // How far the surface can move towards x over the step.
    double motion(const Vec3& x)
    {
        if (!_first || !_second) {
            return 0.;
        }

        return std::fabs(_second->distance(x) - _first->distance(x)) * std::fabs(_step.weightEnd - _step.weightStart);
    }

private:
    const GeoSdfCollideStep& _step;
    std::optional<FieldReader> _first;
    std::optional<FieldReader> _second;
    std::optional<VelocityReader> _firstVelocity;
    std::optional<VelocityReader> _secondVelocity;
    double _voxel = std::numeric_limits<double>::infinity();
    bool _ground = false;
    Vec3 _groundOrigin { 0. };
    Vec3 _groundNormal { 0., 1., 0. };
    double _offset = kGroundSurfaceOffset;
};

struct ParticleIn {
    Vec3 p;
    Vec3 v;
    // force / mass.
    Vec3 a;
    bool stuck = false;
};

struct ParticleOut {
    // Whether the step ends at (p, v) instead of where the integrator alone takes it.
    bool moved = false;
    Vec3 p;
    Vec3 v;
    bool hit = false;
    double s = 0.;
    Vec3 hitPos;
    Vec3 hitN;
    Vec3 hitV;
    bool kill = false;
    bool stuck = false;
};

Vec3
pathAt(const ParticleIn& in,
       GeoParticleIntegratorEnum integrator,
       double dt,
       double s)
{
    const double t = s * dt;

    switch (integrator) {
    case eGeoParticleIntegratorEuler:
        return in.p + in.v * t;
    case eGeoParticleIntegratorConstantAcceleration:
        return in.p + in.v * t + in.a * (0.5 * t * t);
    case eGeoParticleIntegratorSymplecticEuler:
    default:
        break;
    }

    return in.p + (in.v + in.a * dt) * t;
}

// Moves x out of the collider along its gradient until it is offset() outside.
Vec3
pushOut(StepCollider& c,
        Vec3 x,
        double s,
        const Vec3& fallback)
{
    for (int i = 0; i < kPushOutIterations; ++i) {
        bool onGround = false;
        const double d = c.distance(x, s, &onGround);
        if (!(d < c.offset())) {
            break;
        }
        x += c.normal(x, s, onGround, fallback) * (c.offset() - d);
    }

    return x;
}

// A stuck particle keeps to the surface: moved onto it when it is near.
Vec3
followSurface(StepCollider& c,
              const Vec3& x,
              const Vec3& fallback)
{
    bool onGround = false;
    const double d = c.distance(x, 1., &onGround);
    const double reach = c.hasField() ? 4. * c.voxel() : std::numeric_limits<double>::infinity();

    if (!std::isfinite(d) || (std::fabs(d) > reach)) {
        return x;
    }

    return x - c.normal(x, 1., onGround, fallback) * (d - c.offset());
}

ParticleOut
collideOne(StepCollider& c,
           const GeoSdfCollideParams& params,
           const GeoSdfCollideStep& step,
           const ParticleIn& in)
{
    ParticleOut out;
    const double dt = step.seconds;

    if (!isFinite(in.p) || !isFinite(in.v) || !isFinite(in.a)) {
        return out;
    }
    if (in.stuck) {
        bool onGround = false;
        (void)c.distance(in.p, 0., &onGround);
        const Vec3 vc = c.velocity(in.p, 0., onGround);
        out.moved = true;
        out.stuck = true;
        out.v = vc;
        out.p = followSurface(c, in.p + vc * dt, -in.v);

        return out;
    }

    const Vec3 end = pathAt(in, step.integrator, dt, 1.);
    const double reach = in.v.length() * dt + in.a.length() * dt * dt;
    bool onGround = false;
    const double startDistance = c.distance(in.p, 0., &onGround);
    const bool inside = startDistance < 0.;
    double hitS = 0.;

    if (!inside) {
        bool endOnGround = false;
        const double endDistance = c.distance(end, 1., &endOnGround);
        const double motion = std::max(c.motion(in.p), c.motion(end));
        const double h = c.hasField() ? 0.5 * c.voxel() : 0.;
        if ((endDistance >= 0.) && (std::min(startDistance, endDistance) > reach + motion + h + c.offset())) {
            return out;
        }
        const double steps = c.hasField() ? std::ceil((reach + motion) / h) : 1.;
        if (!std::isfinite(steps)) {
            return out;
        }
        const std::int64_t n = std::max<std::int64_t>(1, (std::int64_t)steps);
        bool found = false;
        double previous = 0.;
        for (std::int64_t k = 1; k <= n; ++k) {
            const double s = (double)k / (double)n;
            bool g = false;
            if (c.distance(pathAt(in, step.integrator, dt, s), s, &g) < 0.) {
                double lo = previous;
                double hi = s;
                for (int i = 0; i < kBisections; ++i) {
                    const double mid = 0.5 * (lo + hi);
                    if (c.distance(pathAt(in, step.integrator, dt, mid), mid, &g) < 0.) {
                        hi = mid;
                    } else {
                        lo = mid;
                    }
                }
                hitS = lo;
                found = true;
                break;
            }
            previous = s;
        }
        if (!found) {
            return out;
        }
    }

    const Vec3 vh = in.v + in.a * (hitS * dt);
    Vec3 xh = pathAt(in, step.integrator, dt, hitS);
    if (inside) {
        xh = pushOut(c, xh, 0., -vh);
    }
    (void)c.distance(xh, hitS, &onGround);
    const Vec3 n = c.normal(xh, hitS, onGround, -vh);
    const Vec3 vc = c.velocity(xh, hitS, onGround);

    out.hit = true;
    out.s = hitS;
    out.hitPos = xh;
    out.hitN = n;
    out.hitV = vc;

    const double rest = (1. - hitS) * dt;
    switch (params.response) {
    case eGeoSdfCollideResponseKill:
        out.kill = true;

        return out;
    case eGeoSdfCollideResponseStick:
        out.moved = true;
        out.stuck = true;
        out.v = vc;
        out.p = followSurface(c, xh + vc * rest, -vh);

        return out;
    case eGeoSdfCollideResponseBounce:
    case eGeoSdfCollideResponseSlide:
    default:
        break;
    }

    const Vec3 relative = vh - vc;
    double normalSpeed = relative.dot(n);
    const Vec3 tangential = relative - n * normalSpeed;
    if (normalSpeed < 0.) {
        const double restitution = (params.response == eGeoSdfCollideResponseBounce) ? std::max(0., params.restitution) : 0.;
        normalSpeed = -restitution * normalSpeed;
    }
    const double keep = 1. - std::clamp(params.friction, 0., 1.);
    const Vec3 vd = vc + tangential * keep + n * normalSpeed;

    Vec3 p = xh + n * c.offset() + vd * rest + in.a * (0.5 * rest * rest);
    Vec3 v = vd + in.a * rest;
    bool endOnGround = false;
    const double endDistance = c.distance(p, 1., &endOnGround);
    if (endDistance < c.offset()) {
        const Vec3 endNormal = c.normal(p, 1., endOnGround, n);
        p += endNormal * (c.offset() - endDistance);
        const double inward = (v - c.velocity(p, 1., endOnGround)).dot(endNormal);
        if (inward < 0.) {
            v -= endNormal * inward;
        }
    }
    out.moved = true;
    out.p = p;
    out.v = v;

    return out;
} // collideOne

void
checkPointType(const GeoDetail& detail,
               const char* name,
               GeoStorageEnum storage,
               int tupleSize,
               const char* what)
{
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, name);

    if (a && ((a->storage() != storage) || (a->tupleSize() != tupleSize) || a->isArray())) {
        throw std::invalid_argument(std::string("the point attribute '") + name + "' must be " + what);
    }
}

GeoAttributeDesc
pointDesc(const char* name,
          GeoStorageEnum storage,
          int tupleSize,
          GeoTypeInfoEnum typeInfo)
{
    GeoAttributeDesc desc;

    desc.name = name;
    desc.storage = storage;
    desc.tupleSize = tupleSize;
    desc.typeInfo = typeInfo;

    return desc;
}

GeoAttribute&
zeroed(GeoDetailBuilder& builder,
       const GeoAttributeDesc& desc)
{
    GeoAttribute& a = geoConformAttribute(builder, eGeoAttribClassPoint, desc);

    if (a.size() > 0) {
        if (desc.storage == eGeoStorageInt32) {
            const std::array<std::int32_t, 3> zero = { 0, 0, 0 };
            a.fill<std::int32_t>(0, a.size(), std::span<const std::int32_t>(zero.data(), (std::size_t)desc.tupleSize));
        } else {
            const std::array<float, 3> zero = { 0.f, 0.f, 0.f };
            a.fill<float>(0, a.size(), std::span<const float>(zero.data(), (std::size_t)desc.tupleSize));
        }
    }

    return a;
}

std::array<float, 3>
toFloats(const Vec3& v)
{
    return { (float)v[0], (float)v[1], (float)v[2] };
}

// Spreads the velocities out from the voxels that have one, a voxel ring per pass, each new
// voxel the mean of its neighbours that had one.
void
spreadVelocity(openvdb::Vec3SGrid& grid,
               int passes)
{
    openvdb::Vec3SGrid::Accessor accessor = grid.getAccessor();
    const openvdb::Coord neighbours[6] = { openvdb::Coord(1, 0, 0), openvdb::Coord(-1, 0, 0), openvdb::Coord(0, 1, 0),
                                           openvdb::Coord(0, -1, 0), openvdb::Coord(0, 0, 1), openvdb::Coord(0, 0, -1) };

    for (int pass = 0; pass < passes; ++pass) {
        std::vector<std::array<int, 3>> frontier;
        for (openvdb::Vec3SGrid::ValueOnCIter it = grid.cbeginValueOn(); it; ++it) {
            const openvdb::Coord ijk = it.getCoord();
            for (const openvdb::Coord& d : neighbours) {
                const openvdb::Coord n = ijk + d;
                if (!accessor.isValueOn(n)) {
                    frontier.push_back({ n.x(), n.y(), n.z() });
                }
            }
        }
        std::sort(frontier.begin(), frontier.end());
        frontier.erase(std::unique(frontier.begin(), frontier.end()), frontier.end());
        std::vector<openvdb::Vec3s> values(frontier.size(), openvdb::Vec3s(0.f));
        for (std::size_t i = 0; i < frontier.size(); ++i) {
            const openvdb::Coord ijk(frontier[i][0], frontier[i][1], frontier[i][2]);
            int count = 0;
            for (const openvdb::Coord& d : neighbours) {
                const openvdb::Coord n = ijk + d;
                if (accessor.isValueOn(n)) {
                    values[i] += accessor.getValue(n);
                    ++count;
                }
            }
            if (count > 0) {
                values[i] /= (float)count;
            }
        }
        for (std::size_t i = 0; i < frontier.size(); ++i) {
            accessor.setValueOn(openvdb::Coord(frontier[i][0], frontier[i][1], frontier[i][2]), values[i]);
        }
    }
}

} // anonymous namespace

std::shared_ptr<const GeoSdfField>
geoBuildSdfField(const GeoDetail& collider,
                 double voxelSize,
                 std::string* info,
                 std::string* error)
{
    geoInitializeOpenVDB();

    if (const GeoVDBGridBaseConstPtr grid = distanceGridOf(collider)) {
        if (grid->getGridClass() == openvdb::GRID_FOG_VOLUME) {
            if (error) {
                *error = "The collision VDB " + grid->getName() + " is a fog volume, not a distance field.";
            }

            return std::shared_ptr<const GeoSdfField>();
        }
        GeoVDBGridBaseConstPtr floats = grid;
        if (!grid->isType<openvdb::FloatGrid>()) {
            floats = geoVDBConvertValues(grid, eGeoVDBValueTypeFloat, eGeoVDBPrecision32, error);
        }
        openvdb::FloatGrid::ConstPtr distances = std::dynamic_pointer_cast<const openvdb::FloatGrid>(floats);
        if (!distances) {
            return std::shared_ptr<const GeoSdfField>();
        }
        std::shared_ptr<GeoSdfField> field = std::make_shared<GeoSdfField>();
        field->grid = distances;
        field->unsignedDistance = grid->getGridClass() != openvdb::GRID_LEVEL_SET;
        field->voxelSize = distances->voxelSize()[0];

        return field;
    }

    bool closed = true;
    if (colliderTriangles(collider, &closed).empty()) {
        if (info) {
            *info = "The collision geometry has no polygons and no distance VDB: nothing to collide with.";
        }

        return std::shared_ptr<const GeoSdfField>();
    }
    GeoPolygonsToSdfParams params;
    params.voxelSize = voxelSize;
    params.exteriorBand = kExteriorBandVoxels;
    params.interiorBand = kExteriorBandVoxels;
    params.fillInterior = closed;
    params.unsignedDistanceField = !closed;
    GeoVDBConvertResult result;
    if (!geoPolygonsToSdf(collider, params, &result, error)) {
        return std::shared_ptr<const GeoSdfField>();
    }
    for (const GeoVDBConvertGrid& g : result.grids) {
        if (g.name != params.distanceName) {
            continue;
        }
        openvdb::FloatGrid::ConstPtr distances = std::dynamic_pointer_cast<const openvdb::FloatGrid>(g.grid);
        if (!distances) {
            break;
        }
        std::shared_ptr<GeoSdfField> field = std::make_shared<GeoSdfField>();
        field->grid = distances;
        field->unsignedDistance = !closed;
        field->voxelSize = distances->voxelSize()[0];

        return field;
    }
    if (error) {
        *error = "The collision geometry could not be converted to a distance field.";
    }

    return std::shared_ptr<const GeoSdfField>();
} // geoBuildSdfField

double
geoSdfFieldVoxelSize(const GeoSdfField& field)
{
    return field.voxelSize;
}

bool
geoSdfFieldIsUnsigned(const GeoSdfField& field)
{
    return field.unsignedDistance;
}

double
geoSdfFieldDistance(const GeoSdfField& field,
                    const std::array<double, 3>& position)
{
    FieldReader reader(field);

    return reader.raw(toVec(position));
}

std::vector<std::array<double, 3>>
geoColliderPointVelocities(const GeoDetail& collider,
                           const GeoDetail* other,
                           double secondsToOther)
{
    std::vector<std::array<double, 3>> velocities;
    const std::size_t size = collider.elementOffsetSize(eGeoAttribClassPoint);
    const GeoAttribute* v = collider.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrVelocity);

    if (v && (v->storage() == eGeoStorageFloat32) && (v->tupleSize() == 3) && !v->isArray()) {
        velocities.assign(size, std::array<double, 3> { 0., 0., 0. });
        collider.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
            std::array<float, 3> value;
            v->getTuple<float>((std::size_t)point, std::span<float>(value));
            velocities[(std::size_t)point] = { value[0], value[1], value[2] };
        });

        return velocities;
    }
    if (!other || (other == &collider) || !(secondsToOther != 0.) || !std::isfinite(secondsToOther)) {
        return velocities;
    }
    if ((collider.pointCount() != other->pointCount()) || (size != other->elementOffsetSize(eGeoAttribClassPoint))) {
        return velocities;
    }
    bool samePoints = true;
    collider.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        samePoints = samePoints && other->pointMap().isLive(point);
    });
    if (!samePoints) {
        return velocities;
    }
    velocities.assign(size, std::array<double, 3> { 0., 0., 0. });
    collider.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        const std::array<double, 3> a = collider.pointPosition(point);
        const std::array<double, 3> b = other->pointPosition(point);
        for (int c = 0; c < 3; ++c) {
            velocities[(std::size_t)point][c] = (b[c] - a[c]) / secondsToOther;
        }
    });

    return velocities;
} // geoColliderPointVelocities

std::shared_ptr<const GeoSdfVelocity>
geoBuildSdfVelocity(const GeoDetail& collider,
                    const GeoSdfField& field,
                    const std::vector<std::array<double, 3>>& pointVelocities)
{
    geoInitializeOpenVDB();

    if (const GeoVDBGridBaseConstPtr grid = geoFindVDB(collider, kGeoParticleAttrVelocity)) {
        GeoVDBGridBaseConstPtr vectors = grid;
        if (!grid->isType<openvdb::Vec3SGrid>()) {
            std::string ignored;
            vectors = geoVDBConvertValues(grid, eGeoVDBValueTypeVector, eGeoVDBPrecision32, &ignored);
        }
        if (openvdb::Vec3SGrid::ConstPtr typed = std::dynamic_pointer_cast<const openvdb::Vec3SGrid>(vectors)) {
            std::shared_ptr<GeoSdfVelocity> velocity = std::make_shared<GeoSdfVelocity>();
            velocity->grid = typed;

            return velocity;
        }
    }

    bool moving = false;
    for (const std::array<double, 3>& v : pointVelocities) {
        moving = moving || (v[0] != 0.) || (v[1] != 0.) || (v[2] != 0.);
    }
    if (!moving) {
        return std::shared_ptr<const GeoSdfVelocity>();
    }
    bool closed = true;
    const std::vector<ColliderTriangle> triangles = colliderTriangles(collider, &closed);
    if (triangles.empty()) {
        return std::shared_ptr<const GeoSdfVelocity>();
    }

    const openvdb::math::Transform& xform = field.grid->transform();
    openvdb::Vec3SGrid::Ptr sum = openvdb::Vec3SGrid::create(openvdb::Vec3s(0.f));
    openvdb::FloatGrid::Ptr weight = openvdb::FloatGrid::create(0.f);
    openvdb::Vec3SGrid::Accessor sumAccessor = sum->getAccessor();
    openvdb::FloatGrid::Accessor weightAccessor = weight->getAccessor();
    const double spacing = 0.5 * field.voxelSize;
    const auto velocityOf = [&](GeoOffset point) {
        return ((point >= 0) && ((std::size_t)point < pointVelocities.size())) ? toVec(pointVelocities[(std::size_t)point]) : Vec3(0.);
    };

    for (const ColliderTriangle& t : triangles) {
        const Vec3 p0 = toVec(collider.pointPosition(t.points[0]));
        const Vec3 p1 = toVec(collider.pointPosition(t.points[1]));
        const Vec3 p2 = toVec(collider.pointPosition(t.points[2]));
        const Vec3 v0 = velocityOf(t.points[0]);
        const Vec3 v1 = velocityOf(t.points[1]);
        const Vec3 v2 = velocityOf(t.points[2]);
        const double longest = std::max({ (p1 - p0).length(), (p2 - p0).length(), (p2 - p1).length() });
        if (!std::isfinite(longest)) {
            continue;
        }
        const int n = std::max(1, (int)std::ceil(longest / spacing));
        for (int i = 0; i <= n; ++i) {
            for (int j = 0; i + j <= n; ++j) {
                const double u = (double)i / (double)n;
                const double w = (double)j / (double)n;
                const Vec3 p = p0 + (p1 - p0) * u + (p2 - p0) * w;
                const Vec3 v = v0 * (1. - u - w) + v1 * u + v2 * w;
                const openvdb::Coord ijk = xform.worldToIndexCellCentered(p);
                sumAccessor.setValueOn(ijk, sumAccessor.getValue(ijk) + openvdb::Vec3s((float)v[0], (float)v[1], (float)v[2]));
                weightAccessor.setValueOn(ijk, weightAccessor.getValue(ijk) + 1.f);
            }
        }
    }
    for (openvdb::Vec3SGrid::ValueOnIter it = sum->beginValueOn(); it; ++it) {
        const float w = weightAccessor.getValue(it.getCoord());
        if (w > 0.f) {
            it.setValue(*it / w);
        }
    }
    spreadVelocity(*sum, kVelocitySpreadVoxels);
    sum->setTransform(xform.copy());

    std::shared_ptr<GeoSdfVelocity> velocity = std::make_shared<GeoSdfVelocity>();
    velocity->grid = sum;

    return velocity;
} // geoBuildSdfVelocity

double
geoParticleSpacing(const GeoDetail& particles)
{
    const GeoIndex count = particles.pointCount();

    if (count < 2) {
        return 0.;
    }
    const GeoAttribute* pscale = particles.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrPscale);
    if (pscale && (pscale->storage() == eGeoStorageFloat32) && !pscale->isArray()) {
        double total = 0.;
        particles.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
            total += pscale->get<float>((std::size_t)point);
        });
        const double mean = total / (double)count;
        if (mean > 0.) {
            return 2. * mean;
        }
    }
    Vec3 lo(std::numeric_limits<double>::infinity());
    Vec3 hi(-std::numeric_limits<double>::infinity());
    particles.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        const std::array<double, 3> p = particles.pointPosition(point);
        for (int c = 0; c < 3; ++c) {
            lo[c] = std::min(lo[c], p[c]);
            hi[c] = std::max(hi[c], p[c]);
        }
    });
    const Vec3 extent = hi - lo;
    const double largest = std::max({ extent[0], extent[1], extent[2] });
    if (!(largest > 0.) || !std::isfinite(largest)) {
        return 0.;
    }
    double product = 1.;
    int dimensions = 0;
    for (int c = 0; c < 3; ++c) {
        if (extent[c] > 1e-6 * largest) {
            product *= extent[c];
            ++dimensions;
        }
    }

    return std::pow(product / (double)count, 1. / (double)dimensions);
} // geoParticleSpacing

bool
geoSdfCollide(GeoDetailBuilder& particles,
              const GeoSdfCollideParams& params,
              const GeoSdfCollideStep& step,
              GeoSdfCollideResult* result,
              std::string* error)
{
    GeoSdfCollideResult local;
    GeoSdfCollideResult& out = result ? *result : local;
    out = GeoSdfCollideResult();

    try {
        GeoParticles::prepare(particles);
        checkPointType(particles.detail(), kGeoParticleAttrStuck, eGeoStorageInt32, 1, "an int");
        if (!particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrStuck)) {
            particles.addAttribute(eGeoAttribClassPoint, pointDesc(kGeoParticleAttrStuck, eGeoStorageInt32, 1, eGeoTypeInfoNone));
        }
        if ((params.response == eGeoSdfCollideResponseKill) && !particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrDead)) {
            particles.addAttribute(eGeoAttribClassPoint, pointDesc(kGeoParticleAttrDead, eGeoStorageInt32, 1, eGeoTypeInfoNone));
        }
        GeoAttribute& hitNum = zeroed(particles, pointDesc(kGeoParticleAttrHitNum, eGeoStorageInt32, 1, eGeoTypeInfoNone));
        GeoAttribute& hitTime = zeroed(particles, pointDesc(kGeoParticleAttrHitTime, eGeoStorageFloat32, 1, eGeoTypeInfoNone));
        GeoAttribute& hitPos = zeroed(particles, pointDesc(kGeoParticleAttrHitPos, eGeoStorageFloat32, 3, eGeoTypeInfoPoint));
        GeoAttribute& hitN = zeroed(particles, pointDesc(kGeoParticleAttrHitN, eGeoStorageFloat32, 3, eGeoTypeInfoNormal));
        GeoAttribute& hitV = zeroed(particles, pointDesc(kGeoParticleAttrHitV, eGeoStorageFloat32, 3, eGeoTypeInfoVector));

        const GeoDetail& detail = particles.detail();
        const GeoAttribute* velocity = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrVelocity);
        const GeoAttribute* force = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrForce);
        const GeoAttribute* mass = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrMass);
        const GeoAttribute* dead = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrDead);
        const GeoAttribute* stuck = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrStuck);
        const std::vector<std::size_t> live = geoLiveOffsets(detail.pointMap());

        std::vector<ParticleIn> ins(live.size());
        std::vector<char> skip(live.size(), 0);
        for (std::size_t i = 0; i < live.size(); ++i) {
            const std::size_t point = live[i];
            ParticleIn& in = ins[i];
            in.p = toVec(detail.pointPosition((GeoOffset)point));
            std::array<float, 3> v = { 0.f, 0.f, 0.f };
            std::array<float, 3> f = { 0.f, 0.f, 0.f };
            if (velocity) {
                velocity->getTuple<float>(point, std::span<float>(v));
            }
            if (force) {
                force->getTuple<float>(point, std::span<float>(f));
            }
            const float m = mass ? mass->get<float>(point) : 1.f;
            in.v = Vec3(v[0], v[1], v[2]);
            // A massless particle coasts, as the integrator moves it.
            in.a = (m > 0.f) ? Vec3(f[0] / m, f[1] / m, f[2] / m) : Vec3(0.);
            in.stuck = stuck && (stuck->get<std::int32_t>(point) != 0);
            skip[i] = (dead && (dead->get<std::int32_t>(point) != 0)) ? 1 : 0;
        }

        std::vector<ParticleOut> outs(live.size());
        const std::size_t tasks = (live.size() + kParticlesPerTask - 1) / kParticlesPerTask;
        geoParallelFor(tasks, [&](std::size_t task) {
            StepCollider collider(params, step);
            const std::size_t first = task * kParticlesPerTask;
            const std::size_t last = std::min(live.size(), first + kParticlesPerTask);
            for (std::size_t i = first; i < last; ++i) {
                if (!skip[i]) {
                    outs[i] = collideOne(collider, params, step, ins[i]);
                }
            } }, 2);

        GeoAttribute* velocityOut = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrVelocity);
        GeoAttribute* stuckOut = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrStuck);
        GeoAttribute* deadOut = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrDead);
        const double dt = step.seconds;
        for (std::size_t i = 0; i < live.size(); ++i) {
            const ParticleOut& o = outs[i];
            const std::size_t point = live[i];
            if (o.hit) {
                ++out.hits;
                hitNum.set<std::int32_t>(point, 1);
                hitTime.set<float>(point, (float)(step.startFrame + o.s * step.frames));
                hitPos.setTuple<float>(point, std::span<const float>(toFloats(o.hitPos)));
                hitN.setTuple<float>(point, std::span<const float>(toFloats(o.hitN)));
                hitV.setTuple<float>(point, std::span<const float>(toFloats(o.hitV)));
            }
            if (o.kill && deadOut) {
                deadOut->set<std::int32_t>(point, 1);
                ++out.killed;
            }
            if (o.stuck && stuckOut) {
                stuckOut->set<std::int32_t>(point, 1);
                ++out.stuck;
            }
            if (!o.moved) {
                continue;
            }
            // The integrator still runs on what this writes: P and v are set so that it ends
            // the step at (o.p, o.v) under the particle's own force.
            const ParticleIn& in = ins[i];
            const Vec3 v = o.v - in.a * dt;
            Vec3 p;
            switch (step.integrator) {
            case eGeoParticleIntegratorEuler:
                p = o.p - v * dt;
                break;
            case eGeoParticleIntegratorConstantAcceleration:
                p = o.p - v * dt - in.a * (0.5 * dt * dt);
                break;
            case eGeoParticleIntegratorSymplecticEuler:
            default:
                p = o.p - o.v * dt;
                break;
            }
            particles.setPointPosition((GeoOffset)point, p[0], p[1], p[2]);
            if (velocityOut) {
                velocityOut->setTuple<float>(point, std::span<const float>(toFloats(v)));
            }
        }
    } catch (const std::exception& e) {
        if (error) {
            *error = e.what();
        }

        return false;
    }

    return true;
} // geoSdfCollide

NATRON_NAMESPACE_EXIT
