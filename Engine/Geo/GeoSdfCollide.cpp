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
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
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
#include "Engine/Geo/NanoVdbUpload.h"

NATRON_NAMESPACE_ENTER

class GeoSdfField {
public:
    openvdb::FloatGrid::ConstPtr grid;
    bool unsignedDistance = false;
    // Whether the grid came from a VDB primitive of the collider rather than its polygons.
    bool fromGrid = false;
    double voxelSize = 0.;
    // The world box outside which the grid gives no distance below zero; unbounded when its
    // background is not outside the collider.
    bool bounded = false;
    openvdb::Vec3d lo { 0. };
    openvdb::Vec3d hi { 0. };
    std::string note;
    mutable std::once_flag nanoOnce;
    mutable std::shared_ptr<const NanoVdbGrid> nano;
    mutable std::string nanoError;
};

class GeoSdfVelocity {
public:
    openvdb::Vec3SGrid::ConstPtr grid;
    mutable std::once_flag nanoOnce;
    mutable std::shared_ptr<const NanoVdbGrid> nano;
    mutable std::string nanoError;
};

namespace {

typedef openvdb::Vec3d Vec3;

// Built narrow bands reach this many voxels out from the surface.
constexpr double kExteriorBandVoxels = 3.;
// Voxels the rasterised surface velocity spreads over, enough to cover the exterior band.
constexpr int kVelocitySpreadVoxels = 4;
// An open surface is a shell this many voxels thick on either side. Where the surface lies
// halfway between voxel centres the interpolated distance never drops below half a voxel, so a
// thinner shell can vanish; this one is two voxels across, which a march in half-voxel steps
// cannot pass between two samples.
constexpr double kUnsignedShellVoxels = 1.;
// How far outside the surface a particle is put back, in voxels, or in units for the ground alone.
constexpr double kSurfaceOffsetVoxels = 0.01;
constexpr double kGroundSurfaceOffset = 1e-4;
// How far from the ground a particle stuck to it still keeps to it.
constexpr double kGroundStickReach = 10. * kGroundSurfaceOffset;
// How far from a distance field's surface, in voxels, a particle stuck to it still keeps to it.
constexpr double kFieldStickReachVoxels = 4.;
constexpr int kBisections = 16;
constexpr int kPushOutIterations = 4;
// A unit normal whose part in the z = 0 plane is shorter than this faces along z: what is left is
// rounding, which the GPU's floats would turn into a direction the CPU does not see.
constexpr double kPlanarNormalTolerance = 1e-4;
// Moving along the in-plane normal changes the distance by only the normal's in-plane length, so
// moves are stretched by its inverse. Past this the surface faces so nearly along z that a single
// move could leave the region the normal describes; push-out's iterations and later steps finish
// the job instead.
constexpr double kMaxPlanarStretch = 16.;
// A particle crossing a large grid in one step at a tiny voxel size would otherwise take millions
// of samples; past this it is sampled more coarsely.
constexpr std::int64_t kMaxMarchSteps = 16384;
// Points one task collides: a page, so that the tasks write distinct pages.
constexpr std::size_t kMinParallelPages = 2;
// Velocity rasterisation checks for an abort once per this many triangles.
constexpr std::size_t kTrianglesPerAbortCheck = 64;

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
        _bounded = first && first->field->bounded && (!second || second->field->bounded);
        if (_bounded) {
            _lo = first->field->lo;
            _hi = first->field->hi;
            if (second) {
                for (int c = 0; c < 3; ++c) {
                    _lo[c] = std::min(_lo[c], second->field->lo[c]);
                    _hi[c] = std::max(_hi[c], second->field->hi[c]);
                }
            }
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

    bool hasGround() const
    {
        return _ground;
    }

    double voxel() const
    {
        return _voxel;
    }

    /**
     * The part [*s0, *s1] of the chord from a to b inside the box where the field can give a
     * distance below zero, grown by pad; false when the chord misses it.
     **/
    bool fieldSpan(const Vec3& a,
                   const Vec3& b,
                   double pad,
                   double* s0,
                   double* s1) const
    {
        *s0 = 0.;
        *s1 = 1.;
        if (!_first) {
            return false;
        }
        if (!_bounded) {
            return true;
        }
        for (int c = 0; c < 3; ++c) {
            const double lo = _lo[c] - pad;
            const double hi = _hi[c] + pad;
            const double d = b[c] - a[c];
            if (d == 0.) {
                if ((a[c] < lo) || (a[c] > hi)) {
                    return false;
                }
                continue;
            }
            double enter = (lo - a[c]) / d;
            double leave = (hi - a[c]) / d;
            if (enter > leave) {
                std::swap(enter, leave);
            }
            *s0 = std::max(*s0, enter);
            *s1 = std::min(*s1, leave);
            if (!(*s0 <= *s1)) {
                return false;
            }
        }

        return true;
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

    // stretch, if given, receives how far to move along the normal per unit of distance gained.
    Vec3 normal(const Vec3& x,
                double s,
                bool onGround,
                const Vec3& fallback,
                double* stretch = nullptr)
    {
        const Vec3 n = spaceNormal(x, s, onGround, fallback);
        if (stretch) {
            *stretch = 1.;
        }
        if (!_step.planar) {
            return n;
        }
        Vec3 projected(n[0], n[1], 0.);
        const double inPlane = projected.length();
        if (!projected.normalize(kPlanarNormalTolerance)) {
            return Vec3(0.);
        }
        if (stretch) {
            *stretch = std::min(1. / inPlane, kMaxPlanarStretch);
        }

        return projected;
    }

    Vec3 velocity(const Vec3& x,
                  double s,
                  bool onGround)
    {
        if (onGround) {
            return Vec3(0.);
        }
        const Vec3 a = _firstVelocity ? _firstVelocity->at(x) : Vec3(0.);
        Vec3 v = a;
        if (_second) {
            const Vec3 b = _secondVelocity ? _secondVelocity->at(x) : Vec3(0.);
            const double w = weight(s);
            v = a * (1. - w) + b * w;
        }
        if (_step.planar) {
            v[2] = 0.;
        }

        return v;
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
    // The collider's normal at x in three dimensions.
    Vec3 spaceNormal(const Vec3& x,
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

    const GeoSdfCollideStep& _step;
    std::optional<FieldReader> _first;
    std::optional<FieldReader> _second;
    std::optional<VelocityReader> _firstVelocity;
    std::optional<VelocityReader> _secondVelocity;
    double _voxel = std::numeric_limits<double>::infinity();
    bool _bounded = false;
    Vec3 _lo { 0. };
    Vec3 _hi { 0. };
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
    // Where the step really starts less P: a PopCollide before this one in the substep moved P so
    // that the integrator lands the particle where that one sent it.
    Vec3 shift { 0. };
    bool stuck = false;
    std::int32_t stuckId = 0;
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

// The particle's path over the step as the integrator moves it, from where the step really
// starts to where it lands.
Vec3
pathAt(const ParticleIn& in,
       GeoParticleIntegratorEnum integrator,
       double dt,
       double s)
{
    const double t = s * dt;
    const Vec3 shift = in.shift * (1. - s);

    switch (integrator) {
    case eGeoParticleIntegratorEuler:
        return in.p + shift + in.v * t;
    case eGeoParticleIntegratorConstantAcceleration:
        return in.p + shift + in.v * t + in.a * (0.5 * t * t);
    case eGeoParticleIntegratorSymplecticEuler:
    default:
        break;
    }

    return in.p + shift + (in.v + in.a * dt) * t;
}

// How far the path strays from the chord between its ends.
double
pathBend(const ParticleIn& in,
         GeoParticleIntegratorEnum integrator,
         double dt)
{
    return (integrator == eGeoParticleIntegratorConstantAcceleration) ? 0.125 * in.a.length() * dt * dt : 0.;
}

// The tangential velocity t slowed by up to amount, never reversed.
Vec3
slowed(const Vec3& t,
       double amount)
{
    const double speed = t.length();

    if (!(amount > 0.) || !(speed > 0.)) {
        return t;
    }

    return (amount >= speed) ? Vec3(0.) : t * ((speed - amount) / speed);
}

// The first s at which the path crosses below the ground plane, or -1. The distance to the plane
// along the path is quadratic in s, so it is monotonic on each side of its turning point.
double
groundCrossing(StepCollider& c,
               const ParticleIn& in,
               GeoParticleIntegratorEnum integrator,
               double dt)
{
    if (!c.hasGround()) {
        return -1.;
    }
    const auto g = [&](double s) { return c.groundDistance(pathAt(in, integrator, dt, s)); };
    const double g0 = g(0.);
    const double gMid = g(0.5);
    const double g1 = g(1.);
    if (g0 < 0.) {
        return -1.;
    }
    const double curve = 2. * (g1 - 2. * gMid + g0);
    const double slope = g1 - g0 - curve;
    std::array<double, 2> ends = { 1., 1. };
    std::size_t count = 1;
    if (curve != 0.) {
        const double turn = -slope / (2. * curve);
        if ((turn > 0.) && (turn < 1.)) {
            ends = { turn, 1. };
            count = 2;
        }
    }
    double previous = 0.;
    for (std::size_t i = 0; i < count; ++i) {
        if (g(ends[i]) < 0.) {
            double lo = previous;
            double hi = ends[i];
            for (int k = 0; k < kBisections; ++k) {
                const double mid = 0.5 * (lo + hi);
                if (g(mid) < 0.) {
                    hi = mid;
                } else {
                    lo = mid;
                }
            }

            return lo;
        }
        previous = ends[i];
    }

    return -1.;
}

// The first s in [s0, s1] at which the path enters the distance field, or -1.
double
fieldCrossing(StepCollider& c,
              const ParticleIn& in,
              GeoParticleIntegratorEnum integrator,
              double dt,
              double s0,
              double s1,
              double reach,
              double motion)
{
    const double h = 0.5 * c.voxel();
    const double steps = std::ceil((s1 - s0) * (reach + motion) / h);
    const std::int64_t n = std::isfinite(steps) ? std::clamp<std::int64_t>((std::int64_t)std::min(steps, (double)kMaxMarchSteps), 1, kMaxMarchSteps) : kMaxMarchSteps;
    const auto d = [&](double s) { return c.fieldDistance(pathAt(in, integrator, dt, s), s); };
    double previous = s0;

    for (std::int64_t k = 1; k <= n; ++k) {
        const double s = s0 + (s1 - s0) * ((double)k / (double)n);
        if (d(s) < 0.) {
            double lo = previous;
            double hi = s;
            for (int i = 0; i < kBisections; ++i) {
                const double mid = 0.5 * (lo + hi);
                if (d(mid) < 0.) {
                    hi = mid;
                } else {
                    lo = mid;
                }
            }

            return lo;
        }
        previous = s;
    }

    return -1.;
}

// Moves x out of the collider along its gradient until it is offset() outside. Deeper than the
// field's interior band the gradient is flat and fallback leads out.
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
        double stretch = 1.;
        const Vec3 n = c.normal(x, s, onGround, fallback, &stretch);
        x += n * ((c.offset() - d) * stretch);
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
    const double reach = onGround ? kGroundStickReach : kFieldStickReachVoxels * c.voxel();

    if (!std::isfinite(d) || (std::fabs(d) > reach)) {
        return x;
    }

    double stretch = 1.;
    const Vec3 n = c.normal(x, 1., onGround, fallback, &stretch);

    return x - n * ((d - c.offset()) * stretch);
}

ParticleOut
collideOne(StepCollider& c,
           const GeoSdfCollideParams& params,
           const GeoSdfCollideStep& step,
           const ParticleIn& in)
{
    ParticleOut out;
    const double dt = step.seconds;

    if (!isFinite(in.p) || !isFinite(in.v) || !isFinite(in.a) || !isFinite(in.shift)) {
        return out;
    }
    const Vec3 start = in.p + in.shift;
    if (in.stuck) {
        if ((in.stuckId != 0) && (in.stuckId != params.colliderId)) {
            return out;
        }
        bool onGround = false;
        (void)c.distance(start, 0., &onGround);
        const Vec3 vc = c.velocity(start, 0., onGround);
        out.moved = true;
        out.stuck = true;
        out.v = vc;
        out.p = followSurface(c, start + vc * dt, -in.v);

        return out;
    }

    const Vec3 end = pathAt(in, step.integrator, dt, 1.);
    const double bend = pathBend(in, step.integrator, dt);
    // No point of the path is further than this from its start.
    const double reach = (end - start).length() + bend;
    bool onGround = false;
    const double startDistance = c.distance(start, 0., &onGround);
    const bool inside = startDistance < 0.;
    double hitS = 0.;

    if (!inside) {
        bool endOnGround = false;
        const double endDistance = c.distance(end, 1., &endOnGround);
        const double motion = std::max(c.motion(start), c.motion(end));
        const double h = c.hasField() ? 0.5 * c.voxel() : 0.;
        if ((endDistance >= 0.) && (std::min(startDistance, endDistance) > reach + motion + h + c.offset())) {
            return out;
        }
        const double ground = groundCrossing(c, in, step.integrator, dt);
        const double limit = (ground >= 0.) ? ground : 1.;
        double s0 = 0.;
        double s1 = 1.;
        double field = -1.;
        if (c.fieldSpan(start, end, bend, &s0, &s1) && (s0 < limit)) {
            field = fieldCrossing(c, in, step.integrator, dt, s0, std::min(s1, limit), reach, motion);
        }
        if (field >= 0.) {
            hitS = field;
        } else if (ground >= 0.) {
            hitS = ground;
        } else {
            return out;
        }
    }

    const Vec3 vh = in.v + in.a * (hitS * dt);
    Vec3 xh = pathAt(in, step.integrator, dt, hitS);
    if (inside) {
        xh = pushOut(c, xh, 0., -vh);
    }
    (void)c.distance(xh, hitS, &onGround);
    double stretch = 1.;
    const Vec3 n = c.normal(xh, hitS, onGround, -vh, &stretch);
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

    // Coulomb friction: the tangential speed drops by friction times the normal speed change, so
    // a particle resting on a surface slows as fast whatever the substeps.
    const double friction = std::max(0., params.friction);
    const Vec3 relative = vh - vc;
    double normalSpeed = relative.dot(n);
    Vec3 tangential = relative - n * normalSpeed;
    if (normalSpeed < 0.) {
        const double restitution = (params.response == eGeoSdfCollideResponseBounce) ? std::max(0., params.restitution) : 0.;
        const double bounced = -restitution * normalSpeed;
        tangential = slowed(tangential, friction * (bounced - normalSpeed));
        normalSpeed = bounced;
    }
    const Vec3 vd = vc + tangential + n * normalSpeed;

    Vec3 p = xh + n * (c.offset() * stretch) + vd * rest + in.a * (0.5 * rest * rest);
    Vec3 v = vd + in.a * rest;
    bool endOnGround = false;
    const double endDistance = c.distance(p, 1., &endOnGround);
    if (endDistance < c.offset()) {
        double endStretch = 1.;
        const Vec3 endNormal = c.normal(p, 1., endOnGround, n, &endStretch);
        p += endNormal * ((c.offset() - endDistance) * endStretch);
        const Vec3 endVelocity = c.velocity(p, 1., endOnGround);
        const Vec3 endRelative = v - endVelocity;
        const double inward = endRelative.dot(endNormal);
        if (inward < 0.) {
            v = endVelocity + slowed(endRelative - endNormal * inward, friction * -inward);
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

void
setBounds(GeoSdfField& field)
{
    const double shell = field.unsignedDistance ? kUnsignedShellVoxels * field.voxelSize : 0.;

    field.bounded = (double)field.grid->background() - shell > 0.;
    if (!field.bounded) {
        return;
    }
    const openvdb::CoordBBox box = field.grid->evalActiveVoxelBoundingBox();
    if (box.empty()) {
        field.lo = Vec3(std::numeric_limits<double>::infinity());
        field.hi = Vec3(-std::numeric_limits<double>::infinity());

        return;
    }
    // A voxel more on every side: trilinear sampling reads the active voxels from up to one away.
    const Vec3 lo(box.min().x() - 1, box.min().y() - 1, box.min().z() - 1);
    const Vec3 hi(box.max().x() + 1, box.max().y() + 1, box.max().z() + 1);
    field.lo = Vec3(std::numeric_limits<double>::infinity());
    field.hi = Vec3(-std::numeric_limits<double>::infinity());
    for (int corner = 0; corner < 8; ++corner) {
        const Vec3 index((corner & 1) ? hi[0] : lo[0], (corner & 2) ? hi[1] : lo[1], (corner & 4) ? hi[2] : lo[2]);
        const Vec3 world = field.grid->transform().indexToWorld(index);
        for (int c = 0; c < 3; ++c) {
            field.lo[c] = std::min(field.lo[c], world[c]);
            field.hi[c] = std::max(field.hi[c], world[c]);
        }
    }
}

} // anonymous namespace

std::shared_ptr<const GeoSdfField>
geoBuildSdfField(const GeoDetail& collider,
                 double voxelSize,
                 std::string* info,
                 std::string* error,
                 const std::function<void(const std::string&)>& estimated)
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
        field->fromGrid = true;
        field->voxelSize = distances->voxelSize()[0];
        setBounds(*field);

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
    // A band rather than a filled inside keeps memory to the surface's area; a particle deeper
    // inside than the band is pushed out along its own path.
    params.interiorBand = kExteriorBandVoxels;
    params.fillInterior = false;
    params.unsignedDistanceField = !closed;
    GeoVDBConvertResult result;
    if (!geoPolygonsToSdf(collider, params, &result, error, estimated)) {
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
        if (!result.notes.empty()) {
            field->note = result.notes.front();
        }
        setBounds(*field);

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
geoSdfFieldFromGrid(const GeoSdfField& field)
{
    return field.fromGrid;
}

const std::string&
geoSdfFieldNote(const GeoSdfField& field)
{
    return field.note;
}

bool
geoSdfFieldIsUnsigned(const GeoSdfField& field)
{
    return field.unsignedDistance;
}

double
geoSdfFieldShell(const GeoSdfField& field)
{
    return field.unsignedDistance ? kUnsignedShellVoxels * field.voxelSize : 0.;
}

bool
geoSdfFieldBounds(const GeoSdfField& field,
                  std::array<double, 3>* lo,
                  std::array<double, 3>* hi)
{
    if (!field.bounded) {
        return false;
    }
    for (int c = 0; c < 3; ++c) {
        (*lo)[c] = field.lo[c];
        (*hi)[c] = field.hi[c];
    }

    return true;
}

double
geoSdfFieldDistance(const GeoSdfField& field,
                    const std::array<double, 3>& position)
{
    FieldReader reader(field);

    return reader.raw(toVec(position));
}

std::array<double, 3>
geoSdfVelocityAt(const GeoSdfVelocity& velocity,
                 const std::array<double, 3>& position)
{
    VelocityReader reader(velocity);
    const Vec3 v = reader.at(toVec(position));

    return { v[0], v[1], v[2] };
}

std::shared_ptr<const NanoVdbGrid>
geoSdfFieldNanoVdb(const GeoSdfField& field,
                   std::string* error)
{
    std::call_once(field.nanoOnce, [&field]() { field.nano = nanoVdbConvert(field.grid, &field.nanoError); });
    if (!field.nano && error) {
        *error = field.nanoError;
    }

    return field.nano;
}

std::shared_ptr<const NanoVdbGrid>
geoSdfVelocityNanoVdb(const GeoSdfVelocity& velocity,
                      std::string* error)
{
    std::call_once(velocity.nanoOnce, [&velocity]() { velocity.nano = nanoVdbConvert(velocity.grid, &velocity.nanoError); });
    if (!velocity.nano && error) {
        *error = velocity.nanoError;
    }

    return velocity.nano;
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
                    const std::vector<std::array<double, 3>>& pointVelocities,
                    const std::function<bool()>& aborted)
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

    for (std::size_t ti = 0; ti < triangles.size(); ++ti) {
        if (aborted && (ti % kTrianglesPerAbortCheck == 0) && aborted()) {
            return std::shared_ptr<const GeoSdfVelocity>();
        }
        const ColliderTriangle& t = triangles[ti];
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
        const int n = std::max(1, (int)std::min(std::ceil(longest / spacing), (double)std::numeric_limits<int>::max() - 1.));
        for (int i = 0; i <= n; ++i) {
            // A large triangle at a small voxel size takes many samples on its own.
            if (aborted && (n > 256) && (i % 256 == 0) && aborted()) {
                return std::shared_ptr<const GeoSdfVelocity>();
            }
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

namespace {

template <typename T>
GeoPageView<T>
readPage(const GeoAttribute& attribute,
         std::size_t page)
{
    const GeoPage& p = *attribute.values().page(page);

    return GeoPageView<T> { page, page << kGeoPageBits, attribute.pageElementCount(page), attribute.tupleSize(), p.isConstant(),
                            reinterpret_cast<const T*>(p.data()) };
}

// One page of an attribute, read in place until the first write detaches it, then read and
// written in the detached page, so pages without a change stay shared.
template <typename T>
class PageAccess {
public:
    PageAccess(GeoAttribute* attribute,
               std::size_t page)
        : _attribute(attribute)
        , _page(page)
    {
        if (attribute) {
            _view = readPage<T>(*attribute, page);
        }
    }

    bool valid() const
    {
        return _attribute != nullptr;
    }

    const T* read(std::size_t i) const
    {
        return _written ? _written + i * (std::size_t)_view.tupleSize : _view.tuple(i);
    }

    T* write(std::size_t i)
    {
        if (!_written) {
            _written = _attribute->template pageForWriting<T>(_page);
        }

        return _written + i * (std::size_t)_view.tupleSize;
    }

private:
    GeoAttribute* _attribute = nullptr;
    std::size_t _page = 0;
    GeoPageView<T> _view {};
    T* _written = nullptr;
};

struct CollideColumns {
    GeoAttribute* position = nullptr;
    GeoAttribute* velocity = nullptr;
    const GeoAttribute* force = nullptr;
    const GeoAttribute* mass = nullptr;
    GeoAttribute* dead = nullptr;
    GeoAttribute* stuck = nullptr;
    GeoAttribute* stuckId = nullptr;
    GeoAttribute* shift = nullptr;
    GeoAttribute* hitNum = nullptr;
    GeoAttribute* hitTime = nullptr;
    GeoAttribute* hitPos = nullptr;
    GeoAttribute* hitN = nullptr;
    GeoAttribute* hitV = nullptr;
};

void
setFloats(float* out,
          const Vec3& v)
{
    out[0] = (float)v[0];
    out[1] = (float)v[1];
    out[2] = (float)v[2];
}

Vec3
floatsOf(const float* in)
{
    return Vec3(in[0], in[1], in[2]);
}

// Collides the particles of every page in parallel, each page's writes in that page. False when
// aborted.
template <typename T>
bool
collidePages(const GeoIndexMap& map,
             const CollideColumns& columns,
             const GeoSdfCollideParams& params,
             const GeoSdfCollideStep& step,
             GeoSdfCollideResult* result,
             const std::function<bool()>& aborted)
{
    const std::size_t pages = (std::size_t)map.pageCount();
    std::vector<GeoSdfCollideResult> counts(pages);
    std::atomic<bool> stopped(false);
    const double dt = step.seconds;

    geoParallelFor(pages, [&](std::size_t page) {
        if (stopped.load(std::memory_order_relaxed)) {
            return;
        }
        if (aborted && aborted()) {
            stopped.store(true, std::memory_order_relaxed);

            return;
        }
        StepCollider collider(params, step);
        PageAccess<T> position(columns.position, page);
        PageAccess<float> velocity(columns.velocity, page);
        const GeoPageView<float> force = columns.force ? readPage<float>(*columns.force, page) : GeoPageView<float> {};
        const GeoPageView<float> mass = columns.mass ? readPage<float>(*columns.mass, page) : GeoPageView<float> {};
        PageAccess<std::int32_t> dead(columns.dead, page);
        PageAccess<std::int32_t> stuck(columns.stuck, page);
        PageAccess<std::int32_t> stuckId(columns.stuckId, page);
        PageAccess<float> shift(columns.shift, page);
        PageAccess<std::int32_t> hitNum(columns.hitNum, page);
        PageAccess<float> hitTime(columns.hitTime, page);
        PageAccess<float> hitPos(columns.hitPos, page);
        PageAccess<float> hitN(columns.hitN, page);
        PageAccess<float> hitV(columns.hitV, page);
        GeoSdfCollideResult& count = counts[page];

        map.forEachLiveRunInPage((GeoOffset)page, [&](GeoIndex /*index*/, GeoOffset offset, GeoOffset runLength) {
            const std::size_t first = (std::size_t)(offset & GeoIndexMap::kPageMask);
            for (std::size_t i = first; i < first + (std::size_t)runLength; ++i) {
                if (dead.valid() && (*dead.read(i) != 0)) {
                    continue;
                }
                ParticleIn in;
                const T* p = position.read(i);
                in.p = Vec3((double)p[0], (double)p[1], (double)p[2]);
                in.v = velocity.valid() ? floatsOf(velocity.read(i)) : Vec3(0.);
                const Vec3 f = columns.force ? floatsOf(force.tuple(i)) : Vec3(0.);
                const float m = columns.mass ? *mass.tuple(i) : 1.f;
                // A massless particle coasts, as the integrator moves it.
                in.a = (m > 0.f) ? f / (double)m : Vec3(0.);
                in.shift = shift.valid() ? floatsOf(shift.read(i)) : Vec3(0.);
                in.stuck = stuck.valid() && (*stuck.read(i) != 0);
                in.stuckId = stuckId.valid() ? *stuckId.read(i) : 0;
                if (step.planar) {
                    in.p[2] = 0.;
                    in.v[2] = 0.;
                    in.a[2] = 0.;
                    in.shift[2] = 0.;
                }

                const ParticleOut o = collideOne(collider, params, step, in);
                if (o.hit) {
                    ++count.hits;
                    *hitNum.write(i) = 1;
                    *hitTime.write(i) = (float)(step.startFrame + o.s * step.frames);
                    setFloats(hitPos.write(i), o.hitPos);
                    setFloats(hitN.write(i), o.hitN);
                    setFloats(hitV.write(i), o.hitV);
                }
                if (o.kill && dead.valid()) {
                    *dead.write(i) = 1;
                    ++count.killed;
                }
                if (o.stuck) {
                    if (*stuck.read(i) == 0) {
                        *stuck.write(i) = 1;
                    }
                    if (*stuckId.read(i) != params.colliderId) {
                        *stuckId.write(i) = params.colliderId;
                    }
                    ++count.stuck;
                }
                if (!o.moved) {
                    continue;
                }
                // The integrator still runs on what this writes: P and v are set so that it ends
                // the step at (o.p, o.v) under the particle's own force, and the shift keeps
                // where the step really starts for the next PopCollide.
                const Vec3 v = o.v - in.a * dt;
                Vec3 start;
                switch (step.integrator) {
                case eGeoParticleIntegratorEuler:
                    start = o.p - v * dt;
                    break;
                case eGeoParticleIntegratorConstantAcceleration:
                    start = o.p - v * dt - in.a * (0.5 * dt * dt);
                    break;
                case eGeoParticleIntegratorSymplecticEuler:
                default:
                    start = o.p - o.v * dt;
                    break;
                }
                T* pw = position.write(i);
                for (int c = 0; c < 3; ++c) {
                    pw[c] = (T)start[c];
                }
                setFloats(velocity.write(i), v);
                setFloats(shift.write(i), in.p + in.shift - Vec3((double)pw[0], (double)pw[1], (double)pw[2]));
            }
        }); }, kMinParallelPages);

    if (stopped.load()) {
        return false;
    }
    for (const GeoSdfCollideResult& count : counts) {
        result->hits += count.hits;
        result->killed += count.killed;
        result->stuck += count.stuck;
    }

    return true;
} // collidePages

GeoAttribute*
writable(GeoDetailBuilder& builder,
         const char* name)
{
    GeoAttribute* attribute = builder.attributeForWriting(eGeoAttribClassPoint, name);

    if (attribute) {
        attribute->makePageTableUnique();
    }

    return attribute;
}

} // anonymous namespace

bool
geoSdfCollide(GeoDetailBuilder& particles,
              const GeoSdfCollideParams& params,
              const GeoSdfCollideStep& step,
              GeoSdfCollideResult* result,
              std::string* error,
              const std::function<bool()>& aborted)
{
    GeoSdfCollideResult local;
    GeoSdfCollideResult& out = result ? *result : local;
    out = GeoSdfCollideResult();

    try {
        GeoParticles::prepare(particles);
        checkPointType(particles.detail(), kGeoParticleAttrStuck, eGeoStorageInt32, 1, "an int");
        checkPointType(particles.detail(), kGeoParticleAttrStuckId, eGeoStorageInt32, 1, "an int");
        checkPointType(particles.detail(), kGeoParticleAttrCollideShift, eGeoStorageFloat32, 3, "a float vector");
        if (!particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrStuck)) {
            particles.addAttribute(eGeoAttribClassPoint, pointDesc(kGeoParticleAttrStuck, eGeoStorageInt32, 1, eGeoTypeInfoNone));
        }
        if (!particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrStuckId)) {
            particles.addAttribute(eGeoAttribClassPoint, pointDesc(kGeoParticleAttrStuckId, eGeoStorageInt32, 1, eGeoTypeInfoNone));
        }
        if ((params.response == eGeoSdfCollideResponseKill) && !particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrDead)) {
            particles.addAttribute(eGeoAttribClassPoint, pointDesc(kGeoParticleAttrDead, eGeoStorageInt32, 1, eGeoTypeInfoNone));
        }
        // The first PopCollide of a substep clears the hits of the last one; the ones after it
        // in the same substep add theirs.
        if (!particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrCollideShift)) {
            (void)zeroed(particles, pointDesc(kGeoParticleAttrHitNum, eGeoStorageInt32, 1, eGeoTypeInfoNone));
            (void)zeroed(particles, pointDesc(kGeoParticleAttrHitTime, eGeoStorageFloat32, 1, eGeoTypeInfoNone));
            (void)zeroed(particles, pointDesc(kGeoParticleAttrHitPos, eGeoStorageFloat32, 3, eGeoTypeInfoPoint));
            (void)zeroed(particles, pointDesc(kGeoParticleAttrHitN, eGeoStorageFloat32, 3, eGeoTypeInfoNormal));
            (void)zeroed(particles, pointDesc(kGeoParticleAttrHitV, eGeoStorageFloat32, 3, eGeoTypeInfoVector));
            (void)zeroed(particles, pointDesc(kGeoParticleAttrCollideShift, eGeoStorageFloat32, 3, eGeoTypeInfoVector));
        } else {
            checkPointType(particles.detail(), kGeoParticleAttrHitNum, eGeoStorageInt32, 1, "an int");
            checkPointType(particles.detail(), kGeoParticleAttrHitTime, eGeoStorageFloat32, 1, "a float");
            checkPointType(particles.detail(), kGeoParticleAttrHitPos, eGeoStorageFloat32, 3, "a float vector");
            checkPointType(particles.detail(), kGeoParticleAttrHitN, eGeoStorageFloat32, 3, "a float vector");
            checkPointType(particles.detail(), kGeoParticleAttrHitV, eGeoStorageFloat32, 3, "a float vector");
            for (const char* name : { kGeoParticleAttrHitNum, kGeoParticleAttrHitTime, kGeoParticleAttrHitPos, kGeoParticleAttrHitN, kGeoParticleAttrHitV }) {
                if (!particles.detail().findAttribute(eGeoAttribClassPoint, name)) {
                    throw std::invalid_argument(std::string("the point attribute '") + name + "' was removed between two collisions of one substep");
                }
            }
        }

        CollideColumns columns;
        GeoAttribute& position = particles.positionForWriting();
        position.makePageTableUnique();
        columns.position = &position;
        columns.velocity = writable(particles, kGeoParticleAttrVelocity);
        columns.dead = writable(particles, kGeoParticleAttrDead);
        columns.stuck = writable(particles, kGeoParticleAttrStuck);
        columns.stuckId = writable(particles, kGeoParticleAttrStuckId);
        columns.shift = writable(particles, kGeoParticleAttrCollideShift);
        columns.hitNum = writable(particles, kGeoParticleAttrHitNum);
        columns.hitTime = writable(particles, kGeoParticleAttrHitTime);
        columns.hitPos = writable(particles, kGeoParticleAttrHitPos);
        columns.hitN = writable(particles, kGeoParticleAttrHitN);
        columns.hitV = writable(particles, kGeoParticleAttrHitV);
        columns.force = particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrForce);
        columns.mass = particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrMass);

        const GeoIndexMap& map = particles.detail().pointMap();
        const bool finished = particles.detail().pointPrecision64() ? collidePages<double>(map, columns, params, step, &out, aborted)
                                                                    : collidePages<float>(map, columns, params, step, &out, aborted);
        if (!finished) {
            if (error) {
                *error = "aborted";
            }

            return false;
        }
    } catch (const std::exception& e) {
        if (error) {
            *error = e.what();
        }

        return false;
    }

    return true;
} // geoSdfCollide

void
geoSdfCollideEndStep(GeoDetailBuilder& particles)
{
    (void)particles.removeAttribute(eGeoAttribClassPoint, kGeoParticleAttrCollideShift);
}

NATRON_NAMESPACE_EXIT
