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

#include "PyroAdvect.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

#ifdef NATRON_HAVE_GPU
#include <cstring>
#include <span>
#include <type_traits>

#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

typedef SparseTileVec3d Vec3;

constexpr int kTileMask = kSparseTileDim - 1;
// As in SparseTileField.cpp: a cell in a tile further out than this has no representable tile in
// its stencil, so it reads only the background.
constexpr double kStencilTileLimit = 268435456. + 32.;
// The scratch fields only use their scalar lattice; a huge velocity voxel keeps the velocity tiles
// every SparseTileField derives from its scalar tiles down to a handful.
constexpr double kScratchVelocityScale = 1048576.;
// A trace's step count stays below this, the largest float under 2^31, so the device's
// float-to-uint conversion is exact.
constexpr double kStepCountLimit = 2147483520.;

void
checkScheme(const PyroAdvectSchemeSettings& s,
            const char* what)
{
    if (!(s.blend >= 0.) || !std::isfinite(s.blend)) {
        throw std::invalid_argument(std::string("pyro advection: the ") + what + " blend must be finite and at least 0");
    }
    if (s.useCfl && (!(s.cflCondition > 0.) || !std::isfinite(s.cflCondition))) {
        throw std::invalid_argument(std::string("pyro advection: the ") + what + " CFL condition must be finite and above 0");
    }
}

// The diagonal of the bounding box of the scalar and velocity tiles, in scalar voxels.
double
domainDiagonal(const SparseTileField& field)
{
    double lo[3] = { std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() };
    double hi[3] = { -lo[0], -lo[1], -lo[2] };
    const auto extend = [&](const SparseTileTopology& topology, double scale) {
        for (const SparseTileCoord& c : topology.coords()) {
            const double t[3] = { double(c.x), double(c.y), double(c.z) };
            for (int a = 0; a < 3; ++a) {
                lo[a] = std::min(lo[a], t[a] * kSparseTileDim * scale - 0.5);
                hi[a] = std::max(hi[a], (t[a] + 1.) * kSparseTileDim * scale - 0.5);
            }
        }
    };
    extend(field.topology(), 1.);
    extend(field.velocityTopology(), field.velocityVoxelScale());
    if (!(hi[0] >= lo[0])) {
        return 0.;
    }
    const double d[3] = { hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2] };

    return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

// Without Max Steps, the step count still stops at what a trace as long as the domain's diagonal
// needs. A longer trace leaves the active tiles and reads only the background beyond them, while a
// huge finite velocity would otherwise take billions of steps.
int
traceStepLimit(const PyroAdvectSettings& settings,
               const PyroAdvectSchemeSettings& s,
               double diagonal,
               double latticeScale)
{
    if (settings.limitSteps) {
        return settings.maxSteps;
    }
    if (!s.useCfl) {
        return 1;
    }
    const double steps = std::ceil(diagonal / (s.cflCondition * latticeScale)) + 1.;

    return static_cast<int>(std::min(steps, kStepCountLimit));
}

void
checkStep(double dt)
{
    if (!std::isfinite(dt)) {
        throw std::invalid_argument("pyro advection: the time step must be finite");
    }
}

// The fields of a batch share each trace; a vector field counts as one.
struct FieldUnit {
    bool vector;
    int index;
};

std::vector<FieldUnit>
collectUnits(const SparseTileField& field,
             const std::vector<std::string>& names)
{
    std::vector<FieldUnit> units;
    std::unordered_set<std::string> seen;
    for (const std::string& name : names) {
        if (!seen.insert(name).second) {
            continue;
        }
        const int s = field.scalarFieldIndex(name);
        if (s >= 0) {
            units.push_back({ false, s });
        }
        const int v = field.vectorFieldIndex(name);
        if (v >= 0) {
            units.push_back({ true, v });
        }
    }

    return units;
}

std::vector<std::vector<FieldUnit>>
makeBatches(const std::vector<FieldUnit>& units,
            const PyroAdvectSettings& settings)
{
    const std::size_t size = settings.limitBatchSize ? static_cast<std::size_t>(settings.maxBatchSize) : units.size();
    std::vector<std::vector<FieldUnit>> batches;
    for (std::size_t first = 0; first < units.size(); first += size) {
        const std::size_t last = std::min(units.size(), first + size);
        batches.emplace_back(units.begin() + static_cast<std::ptrdiff_t>(first), units.begin() + static_cast<std::ptrdiff_t>(last));
    }

    return batches;
}

// The lattice an advected quantity lives on, in scalar index space (scalar voxel centres on
// integers): the scalar lattice, or the face lattice of one velocity component.
struct Lattice {
    const SparseTileTopology* topology = nullptr;
    // The lattice voxel size in scalar voxels.
    double scale = 1.;
    // The axis of a velocity component, whose samples sit on the lower faces; -1 for cell centres.
    int axis = -1;
};

Vec3
latticeVoxelToIndex(const Lattice& lattice,
                    std::int32_t i,
                    std::int32_t j,
                    std::int32_t k)
{
    Vec3 p { (i + 0.5) * lattice.scale - 0.5, (j + 0.5) * lattice.scale - 0.5, (k + 0.5) * lattice.scale - 0.5 };
    if (lattice.axis >= 0) {
        p[lattice.axis] -= 0.5 * lattice.scale;
    }

    return p;
}

Vec3
indexToLattice(const Lattice& lattice,
               const Vec3& p)
{
    Vec3 q;
    for (int a = 0; a < 3; ++a) {
        q[a] = (p[a] + 0.5) / lattice.scale - 0.5;
    }
    if (lattice.axis >= 0) {
        q[lattice.axis] += 0.5;
    }

    return q;
}

// The velocity in scalar voxels per unit time: the field's own, or a snapshot of its three
// components held as scalar fields 0 to 2 of a field on the velocity lattice.
class VelocitySampler {
public:
    VelocitySampler(const SparseTileField& field,
                    const SparseTileField* snapshot)
        : _field(field)
        , _snapshot(snapshot)
        , _invVoxelSize(1. / field.voxelSize())
        , _velocityScale(field.velocityVoxelScale())
    {
    }

    Vec3 rate(const Vec3& p) const
    {
        Vec3 r;
        if (!_snapshot) {
            const SparseTileVec3f v = _field.sampleVelocity(_field.indexToWorld(p));
            for (int a = 0; a < 3; ++a) {
                r[a] = v[a] * _invVoxelSize;
            }

            return r;
        }
        Vec3 q;
        for (int a = 0; a < 3; ++a) {
            q[a] = (p[a] + 0.5) / _velocityScale - 0.5;
        }
        for (int a = 0; a < 3; ++a) {
            Vec3 face = q;
            face[a] += 0.5;
            r[a] = _snapshot->sampleScalarIndex(a, face) * _invVoxelSize;
        }

        return r;
    }

private:
    const SparseTileField& _field;
    const SparseTileField* _snapshot;
    double _invVoxelSize;
    double _velocityScale;
};

struct TraceRule {
    PyroTraceMethod method = PyroTraceMethod::eTraceForwardEuler;
    bool useCfl = false;
    double cfl = 1.;
    int maxSteps = 1;
    // The advected lattice's voxel in scalar voxels, the unit of the CFL condition.
    double latticeScale = 1.;
};

Vec3
axpy(const Vec3& p,
     double t,
     const Vec3& k)
{
    return { p[0] + t * k[0], p[1] + t * k[1], p[2] + t * k[2] };
}

int
stepCount(const TraceRule& rule,
          const Vec3& rate,
          double dt)
{
    if (!rule.useCfl) {
        return 1;
    }
    const double speed = std::sqrt(rate[0] * rate[0] + rate[1] * rate[1] + rate[2] * rate[2]);
    const double travel = speed * std::fabs(dt) / (rule.cfl * rule.latticeScale);
    if (!(travel > 1.) || !std::isfinite(travel)) {
        return 1;
    }
    return static_cast<int>(std::min(std::ceil(travel), static_cast<double>(rule.maxSteps)));
}

// Integrates dp/dt = rate(p) from @p start over @p dt, which is negative for a back-trace. The
// trace stops at the start of a step that reads a non-finite velocity.
Vec3
trace(const VelocitySampler& velocity,
      const TraceRule& rule,
      const Vec3& start,
      double dt)
{
    Vec3 k1 = velocity.rate(start);
    const int steps = stepCount(rule, k1, dt);
    const double tau = dt / steps;
    Vec3 p = start;
    for (int n = 0; n < steps; ++n) {
        if (n > 0) {
            k1 = velocity.rate(p);
        }
        Vec3 next = p;
        switch (rule.method) {
        case PyroTraceMethod::eTraceForwardEuler:
            next = axpy(p, tau, k1);
            break;
        case PyroTraceMethod::eTraceAverageOfTwo: {
            const Vec3 k2 = velocity.rate(axpy(p, tau, k1));
            for (int a = 0; a < 3; ++a) {
                next[a] += 0.5 * tau * (k1[a] + k2[a]);
            }
            break;
        }
        case PyroTraceMethod::eTraceExplicitMidpoint: {
            const Vec3 k2 = velocity.rate(axpy(p, 0.5 * tau, k1));
            next = axpy(p, tau, k2);
            break;
        }
        case PyroTraceMethod::eTraceRungeKutta3: {
            const Vec3 k2 = velocity.rate(axpy(p, 0.5 * tau, k1));
            const Vec3 k3 = velocity.rate(axpy(p, 0.75 * tau, k2));
            for (int a = 0; a < 3; ++a) {
                next[a] += tau * (2. * k1[a] + 3. * k2[a] + 4. * k3[a]) / 9.;
            }
            break;
        }
        case PyroTraceMethod::eTraceRungeKutta4: {
            const Vec3 k2 = velocity.rate(axpy(p, 0.5 * tau, k1));
            const Vec3 k3 = velocity.rate(axpy(p, 0.5 * tau, k2));
            const Vec3 k4 = velocity.rate(axpy(p, tau, k3));
            for (int a = 0; a < 3; ++a) {
                next[a] += tau * (k1[a] + 2. * k2[a] + 2. * k3[a] + k4[a]) / 6.;
            }
            break;
        }
        }
        if (!std::isfinite(next[0]) || !std::isfinite(next[1]) || !std::isfinite(next[2])) {
            break;
        }
        p = next;
    }

    return p;
}

// The slots of the 2x2x2 trilinear stencil at a lattice position, found once per voxel and shared
// by every channel of a batch.
struct TapStencil {
    bool valid = false;
    int local[3] = { 0, 0, 0 };
    std::int32_t slots[2][2][2];
};

TapStencil
tapStencil(const SparseTileTopology& topology,
           const Vec3& q)
{
    TapStencil s;
    if (topology.empty()) {
        return s;
    }
    std::int32_t baseTile[3];
    for (int a = 0; a < 3; ++a) {
        const double fl = std::floor(q[a]);
        const double tile = std::floor(fl / kSparseTileDim);
        if (!(std::fabs(tile) <= kStencilTileLimit)) {
            return s;
        }
        baseTile[a] = static_cast<std::int32_t>(tile);
        s.local[a] = static_cast<int>(fl - tile * kSparseTileDim);
    }
    const SparseTileCoord base { baseTile[0], baseTile[1], baseTile[2] };
    const std::int32_t baseSlot = topology.slotOf(base);
    for (int dx = 0; dx < 2; ++dx) {
        for (int dy = 0; dy < 2; ++dy) {
            for (int dz = 0; dz < 2; ++dz) {
                if ((dx && s.local[0] < kTileMask) || (dy && s.local[1] < kTileMask) || (dz && s.local[2] < kTileMask)) {
                    s.slots[dx][dy][dz] = -1;
                } else if (baseSlot >= 0) {
                    s.slots[dx][dy][dz] = topology.neighbour(baseSlot, dx, dy, dz);
                } else {
                    s.slots[dx][dy][dz] = topology.slotOf({ base.x + dx, base.y + dy, base.z + dz });
                }
            }
        }
    }
    s.valid = true;

    return s;
}

// The extremes of the source values trilinear interpolation reads at the stencil: the range
// semi-Lagrangian advection can produce there.
void
tapRange(const TapStencil& s,
         const float* data,
         float background,
         double& lo,
         double& hi)
{
    lo = hi = background;
    if (!s.valid) {
        return;
    }
    lo = std::numeric_limits<double>::infinity();
    hi = -lo;
    for (int x = 0; x < 2; ++x) {
        const int i = s.local[0] + x;
        for (int y = 0; y < 2; ++y) {
            const int j = s.local[1] + y;
            for (int z = 0; z < 2; ++z) {
                const int k = s.local[2] + z;
                const std::int32_t slot = s.slots[i >> kSparseTileLog2][j >> kSparseTileLog2][k >> kSparseTileLog2];
                const double v = (slot < 0) ? background
                                            : data[static_cast<std::size_t>(slot) * kSparseTileVoxels
                                                   + sparseTileVoxelOffset(i & kTileMask, j & kTileMask, k & kTileMask)];
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
        }
    }
}

double
limitValue(double c,
           double semiLagrangian,
           double lo,
           double hi,
           PyroAdvectClamp mode,
           double blend)
{
    if (mode == PyroAdvectClamp::eNone) {
        return c;
    }
    // Past half the range the bands below both limits would overlap.
    const double w = std::min(blend, 0.5) * (hi - lo);
    if (mode == PyroAdvectClamp::eClamp) {
        if (!(w > 0.)) {
            return std::min(std::max(c, lo), hi);
        }
        const double upper = hi - w;
        if (c > upper) {
            return upper + w * (1. - std::exp(-(c - upper) / w));
        }
        const double lower = lo + w;
        if (c < lower) {
            return lower - w * (1. - std::exp(-(lower - c) / w));
        }

        return c;
    }
    const double d = std::min(c - lo, hi - c);
    if (!(d >= 0.)) {
        return semiLagrangian;
    }
    if (!(w > 0.) || (d >= w)) {
        return c;
    }
    const double x = d / w;
    const double t = 1. - x * x * (3. - 2. * x);

    return c + (semiLagrangian - c) * t;
}

// One advected channel of a batch: its source and work arrays, scalar fields of the batch's scratch
// field, and where the result goes.
struct ChannelJob {
    const float* source = nullptr;
    int sourceField = -1;
    float* hat = nullptr;
    int hatField = -1;
    float* tilde = nullptr;
    int tildeField = -1;
    float background = 0.f;
    float* out = nullptr;
    int outStride = 1;
    int outComponent = 0;
};

// Advects the jobs, whose arrays live on @p scratch's tiles, the advected lattice.
void
advectBatch(const SparseTileField& scratch,
            const Lattice& lattice,
            const VelocitySampler& velocity,
            const PyroAdvectSchemeSettings& s,
            int maxSteps,
            double dt,
            const std::vector<ChannelJob>& jobs)
{
    TraceRule rule;
    rule.method = s.traceMethod;
    rule.useCfl = s.useCfl;
    rule.cfl = s.cflCondition;
    rule.maxSteps = maxSteps;
    rule.latticeScale = lattice.scale;

    const SparseTileTopology& topology = scratch.topology();
    // `voxel` is the lattice voxel at `at`, `p` its centre in scalar voxels.
    const auto forEachVoxel = [&](const std::function<void(std::size_t at, const Vec3& voxel, const Vec3& p)>& body) {
        scratch.forEachTile([&](std::int32_t slot) {
            const SparseTileCoord& c = topology.coordOf(slot);
            const std::size_t first = static_cast<std::size_t>(slot) * kSparseTileVoxels;
            for (int off = 0; off < kSparseTileVoxels; ++off) {
                const std::int32_t i = c.x * kSparseTileDim + (off >> (2 * kSparseTileLog2));
                const std::int32_t j = c.y * kSparseTileDim + ((off >> kSparseTileLog2) & kTileMask);
                const std::int32_t k = c.z * kSparseTileDim + (off & kTileMask);
                body(first + static_cast<std::size_t>(off), Vec3 { double(i), double(j), double(k) }, latticeVoxelToIndex(lattice, i, j, k));
            }
        });
    };
    const auto write = [](const ChannelJob& job, std::size_t at, double v) {
        job.out[at * static_cast<std::size_t>(job.outStride) + static_cast<std::size_t>(job.outComponent)] = static_cast<float>(v);
    };

    const bool corrected = s.scheme != PyroAdvectionScheme::eSemiLagrangian;
    // The corrections reuse the back-traced point. Kept in float relative to its voxel, it costs 12
    // bytes a voxel and keeps its precision however far the voxel is from the origin.
    std::vector<float> backs(corrected ? 3 * topology.tileCount() * kSparseTileVoxels : 0);
    const auto backOf = [&backs](std::size_t at, const Vec3& voxel) {
        const float* d = backs.data() + 3 * at;

        return Vec3 { voxel[0] + d[0], voxel[1] + d[1], voxel[2] + d[2] };
    };
    forEachVoxel([&](std::size_t at, const Vec3& voxel, const Vec3& p) {
        const Vec3 q = indexToLattice(lattice, trace(velocity, rule, p, -dt));
        if (corrected) {
            for (int a = 0; a < 3; ++a) {
                backs[3 * at + static_cast<std::size_t>(a)] = static_cast<float>(q[a] - voxel[a]);
            }
        }
        for (const ChannelJob& job : jobs) {
            const float v = scratch.sampleScalarIndex(job.sourceField, q);
            if (corrected) {
                job.hat[at] = v;
            } else {
                write(job, at, v);
            }
        }
    });
    if (!corrected) {
        return;
    }

    if (s.scheme == PyroAdvectionScheme::eModifiedMacCormack) {
        forEachVoxel([&](std::size_t at, const Vec3& voxel, const Vec3& p) {
            const Vec3 back = backOf(at, voxel);
            const Vec3 forth = indexToLattice(lattice, trace(velocity, rule, p, dt));
            const TapStencil stencil = tapStencil(topology, back);
            for (const ChannelJob& job : jobs) {
                const double hat = job.hat[at];
                const double returned = scratch.sampleScalarIndex(job.hatField, forth);
                const double c = hat + 0.5 * (job.source[at] - returned);
                double lo, hi;
                tapRange(stencil, job.source, job.background, lo, hi);
                write(job, at, limitValue(c, hat, lo, hi, s.clampValues, s.blend));
            }
        });

        return;
    }

    forEachVoxel([&](std::size_t at, const Vec3&, const Vec3& p) {
        const Vec3 forth = indexToLattice(lattice, trace(velocity, rule, p, dt));
        for (const ChannelJob& job : jobs) {
            const double source = job.source[at];
            const double returned = scratch.sampleScalarIndex(job.hatField, forth);
            job.tilde[at] = static_cast<float>(source + 0.5 * (source - returned));
        }
    });
    forEachVoxel([&](std::size_t at, const Vec3& voxel, const Vec3&) {
        const Vec3 back = backOf(at, voxel);
        const TapStencil stencil = tapStencil(topology, back);
        for (const ChannelJob& job : jobs) {
            const double c = scratch.sampleScalarIndex(job.tildeField, back);
            double lo, hi;
            tapRange(stencil, job.source, job.background, lo, hi);
            write(job, at, limitValue(c, job.hat[at], lo, hi, s.clampValues, s.blend));
        }
    });
}

// Adds the work arrays the scheme needs to @p job, with the source's background, so that sampling
// past the active tiles reads what advecting the background gives.
void
addWorkFields(SparseTileField& scratch,
              PyroAdvectionScheme scheme,
              const std::string& prefix,
              ChannelJob& job)
{
    if (scheme != PyroAdvectionScheme::eSemiLagrangian) {
        job.hatField = scratch.addScalarField(prefix + ".hat", job.background);
    }
    if (scheme == PyroAdvectionScheme::eBFECC) {
        job.tildeField = scratch.addScalarField(prefix + ".tilde", job.background);
    }
}

// Pointers are taken once every field is added, since adding one may move the others' storage.
void
bindJobArrays(SparseTileField& scratch,
              std::vector<ChannelJob>& jobs)
{
    for (ChannelJob& job : jobs) {
        job.source = scratch.scalarData(job.sourceField);
        job.hat = (job.hatField >= 0) ? scratch.scalarData(job.hatField) : nullptr;
        job.tilde = (job.tildeField >= 0) ? scratch.scalarData(job.tildeField) : nullptr;
    }
}

// Adds scalar fields 0 to 2 to @p scratch, active over the field's velocity tiles, with the
// velocity background: where a VelocitySampler with a snapshot reads the velocity.
void
addVelocitySnapshotFields(SparseTileField& scratch,
                          const SparseTileField& field)
{
    scratch.setActiveTiles(field.velocityTopology().coords());
    const SparseTileVec3f background = field.velocityBackground();
    for (int a = 0; a < 3; ++a) {
        scratch.addScalarField(std::to_string(a), background[a]);
    }
}

void
copyVelocitySnapshot(SparseTileField& scratch,
                     const SparseTileField& field,
                     const PyroVelocityArrays& components)
{
    const std::size_t voxels = field.velocityTileCount() * kSparseTileVoxels;
    for (int a = 0; a < 3; ++a) {
        std::copy(components[static_cast<std::size_t>(a)], components[static_cast<std::size_t>(a)] + voxels, scratch.scalarData(a));
    }
}

void
advectFields(SparseTileField& field,
             double dt,
             const PyroAdvectSettings& settings,
             const std::vector<std::string>& names,
             const PyroVelocityArrays* carrier)
{
    pyroValidateAdvectSettings(settings);
    checkStep(dt);
    if ((dt == 0.) || (field.tileCount() == 0)) {
        return;
    }
    const std::vector<FieldUnit> units = collectUnits(field, names);
    const PyroAdvectSchemeSettings& s = settings.fields;
    const int maxSteps = traceStepLimit(settings, s, domainDiagonal(field), 1.);
    SparseTileField snapshot(field.velocityVoxelSize(), field.origin(), kScratchVelocityScale);
    if (carrier) {
        addVelocitySnapshotFields(snapshot, field);
        copyVelocitySnapshot(snapshot, field, *carrier);
    }
    const VelocitySampler velocity(field, carrier ? &snapshot : nullptr);
    const std::size_t voxels = field.tileCount() * kSparseTileVoxels;

    for (const std::vector<FieldUnit>& batch : makeBatches(units, settings)) {
        SparseTileField scratch(field.voxelSize(), field.origin(), kScratchVelocityScale);
        scratch.setActiveTiles(field.topology().coords());

        std::vector<ChannelJob> jobs;
        for (std::size_t u = 0; u < batch.size(); ++u) {
            const FieldUnit& unit = batch[u];
            const int components = unit.vector ? 3 : 1;
            const SparseTileVec3f vectorBackground = unit.vector ? field.vectorBackground(unit.index) : SparseTileVec3f {};
            for (int c = 0; c < components; ++c) {
                const std::string prefix = std::to_string(u) + "." + std::to_string(c);
                ChannelJob job;
                job.background = unit.vector ? vectorBackground[c] : field.scalarBackground(unit.index);
                job.sourceField = scratch.addScalarField(prefix, job.background);
                addWorkFields(scratch, s.scheme, prefix, job);
                job.out = unit.vector ? field.vectorData(unit.index) : field.scalarData(unit.index);
                job.outStride = components;
                job.outComponent = c;
                jobs.push_back(job);
            }
        }
        bindJobArrays(scratch, jobs);
        for (ChannelJob& job : jobs) {
            float* source = scratch.scalarData(job.sourceField);
            for (std::size_t at = 0; at < voxels; ++at) {
                source[at] = job.out[at * static_cast<std::size_t>(job.outStride) + static_cast<std::size_t>(job.outComponent)];
            }
        }

        const Lattice lattice { &scratch.topology(), 1., -1 };
        advectBatch(scratch, lattice, velocity, s, maxSteps, dt, jobs);
    }
}

void
advectVelocity(SparseTileField& field,
               double dt,
               const PyroAdvectSettings& settings,
               const PyroVelocityArrays* carrier)
{
    pyroValidateAdvectSettings(settings);
    checkStep(dt);
    if ((dt == 0.) || (field.velocityTileCount() == 0)) {
        return;
    }
    const PyroAdvectSchemeSettings& s = settings.velocitySettings();
    const int maxSteps = traceStepLimit(settings, s, domainDiagonal(field), field.velocityVoxelScale());
    const SparseTileVec3f background = field.velocityBackground();
    const std::size_t voxels = field.velocityTileCount() * kSparseTileVoxels;

    // Scalar fields 0 to 2 hold the velocity every trace samples: the carrier, or else the velocity
    // before the call, which then is also each component's source.
    SparseTileField scratch(field.velocityVoxelSize(), field.origin(), kScratchVelocityScale);
    addVelocitySnapshotFields(scratch, field);
    std::vector<ChannelJob> jobs(3);
    for (int a = 0; a < 3; ++a) {
        jobs[a].background = background[a];
        jobs[a].sourceField = carrier ? scratch.addScalarField("source." + std::to_string(a), background[a]) : a;
        jobs[a].out = field.velocityData(a);
    }
    for (int a = 0; a < 3; ++a) {
        addWorkFields(scratch, s.scheme, std::to_string(a), jobs[a]);
    }
    bindJobArrays(scratch, jobs);
    const PyroVelocityArrays own = { field.velocityData(0), field.velocityData(1), field.velocityData(2) };
    copyVelocitySnapshot(scratch, field, carrier ? *carrier : own);
    if (carrier) {
        for (int a = 0; a < 3; ++a) {
            std::copy(field.velocityData(a), field.velocityData(a) + voxels, scratch.scalarData(jobs[a].sourceField));
        }
    }

    const VelocitySampler velocity(field, &scratch);
    for (int a = 0; a < 3; ++a) {
        const Lattice lattice { &scratch.topology(), field.velocityVoxelScale(), a };
        advectBatch(scratch, lattice, velocity, s, maxSteps, dt, std::vector<ChannelJob>(1, jobs[a]));
    }
}

} // anonymous namespace

void
pyroValidateAdvectSettings(const PyroAdvectSettings& settings)
{
    checkScheme(settings.fields, "field");
    if (!settings.velocityUsesFieldSettings) {
        checkScheme(settings.velocity, "velocity");
    }
    if (settings.limitSteps && (settings.maxSteps < 1)) {
        throw std::invalid_argument("pyro advection: Max Steps must be at least 1");
    }
    if (settings.limitBatchSize && (settings.maxBatchSize < 1)) {
        throw std::invalid_argument("pyro advection: Max Batch Size must be at least 1");
    }
}

std::vector<std::string>
pyroAdvectFieldNames(const PyroAdvectSettings& settings)
{
    std::vector<std::string> names { "density", "temperature", "flame" };
    for (const std::string& name : settings.extraFields) {
        if (name.empty() || (name == "vel") || (std::find(names.begin(), names.end(), name) != names.end())) {
            continue;
        }
        names.push_back(name);
    }

    return names;
}

void
pyroAdvectFields(SparseTileField& field,
                 double dt,
                 const PyroAdvectSettings& settings,
                 const std::vector<std::string>& names)
{
    advectFields(field, dt, settings, names, nullptr);
}

void
pyroAdvectFields(SparseTileField& field,
                 double dt,
                 const PyroAdvectSettings& settings,
                 const std::vector<std::string>& names,
                 const PyroVelocityArrays& carrier)
{
    advectFields(field, dt, settings, names, &carrier);
}

void
pyroAdvectVelocity(SparseTileField& field,
                   double dt,
                   const PyroAdvectSettings& settings)
{
    advectVelocity(field, dt, settings, nullptr);
}

void
pyroAdvectVelocity(SparseTileField& field,
                   double dt,
                   const PyroAdvectSettings& settings,
                   const PyroVelocityArrays& carrier)
{
    advectVelocity(field, dt, settings, &carrier);
}

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kAdvectThreads = 64;
constexpr std::uint64_t kMaxGroupsX = 65535;
constexpr std::size_t kUpdateChunkBytes = 65536;

// pyro_advect.slang's PyroAdvectParams; scalars only, so the mirror needs no padding.
struct PyroAdvectParams {
    std::uint32_t latticeTileCount;
    std::uint32_t velocityTileCount;
    std::uint32_t velocityPlane;
    std::uint32_t channelCount;
    std::uint32_t groupsX;
    std::uint32_t traceMethod;
    std::uint32_t useCfl;
    std::uint32_t maxSteps;
    std::uint32_t clampMode;
    std::uint32_t writeFinal;
    std::int32_t latticeAxis;
    float dt;
    float invVoxelSize;
    float velocityScale;
    float latticeScale;
    float cfl;
    float blend;
    float velocityBackgroundX;
    float velocityBackgroundY;
    float velocityBackgroundZ;
};

static_assert(std::is_trivially_copyable<PyroAdvectParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroAdvectParams) == 80, "must match pyro_advect.slang");

// pyro_advect.slang's channel table row.
constexpr std::size_t kChannelWords = 5;

struct DeviceChannel {
    std::uint32_t sourceComponent;
    std::uint32_t sourceStride;
    float background;
    std::uint32_t outComponent;
    std::uint32_t outStride;
};

gpu::GpuStatus
failure(const std::string& message)
{
    return { VK_ERROR_INITIALIZATION_FAILED, message };
}

std::uint64_t
ceilDiv(std::uint64_t a,
        std::uint64_t b)
{
    return (a + b - 1) / b;
}

std::array<std::uint32_t, 3>
groupGrid(std::uint64_t groups,
          std::uint32_t* groupsX)
{
    const std::uint64_t x = std::min(groups, kMaxGroupsX);
    *groupsX = static_cast<std::uint32_t>(x);
    const std::uint64_t y = (groups + x - 1) / x;

    return { static_cast<std::uint32_t>(x) * kAdvectThreads, static_cast<std::uint32_t>(y), 1u };
}

gpu::GpuStatus
checkDevice(const SparseTileField& field,
            const SparseTileFieldGpu& device)
{
    if (!device.isUploaded()) {
        return failure("pyro advection: the field is not on the device");
    }
    if ((device.tileCount() != field.tileCount()) || (device.velocityTileCount() != field.velocityTileCount())
        || (device.scalarFieldCount() != field.scalarFieldCount()) || (device.vectorFieldCount() != field.vectorFieldCount())) {
        return failure("pyro advection: the device field does not hold the field's tiles and fields");
    }

    return {};
}

gpu::GpuStatus
checkSettings(const PyroAdvectSettings& settings,
              double dt)
{
    try {
        pyroValidateAdvectSettings(settings);
        checkStep(dt);
    } catch (const std::invalid_argument& e) {
        return failure(e.what());
    }

    return {};
}

gpu::GpuStatus
uploadChannels(gpu::GpuRecordContext& ctx,
               const std::vector<DeviceChannel>& channels,
               gpu::GpuBuffer*& table)
{
    std::vector<std::uint32_t> words;
    words.reserve(channels.size() * kChannelWords);
    for (const DeviceChannel& c : channels) {
        std::uint32_t background;
        std::memcpy(&background, &c.background, sizeof(background));
        words.insert(words.end(), { c.sourceComponent, c.sourceStride, background, c.outComponent, c.outStride });
    }
    const std::size_t bytes = words.size() * sizeof(std::uint32_t);
    if (gpu::GpuStatus s = ctx.scratch(bytes, table); !s) {
        return s;
    }
    const std::span<const std::byte> all = std::as_bytes(std::span<const std::uint32_t>(words));
    for (std::size_t offset = 0; offset < bytes; offset += kUpdateChunkBytes) {
        const std::size_t size = std::min(kUpdateChunkBytes, bytes - offset);
        if (gpu::GpuStatus s = ctx.updateBuffer(*table, offset, all.subspan(offset, size)); !s) {
            return s;
        }
    }

    return {};
}

// The buffers of one batch's dispatches. `out` receives the final values at the source's layout,
// or at each channel's out component and stride.
struct DeviceBatch {
    const gpu::GpuBuffer* latticeCoords = nullptr;
    const gpu::GpuBuffer* latticeNeighbours = nullptr;
    const gpu::GpuBuffer* velocity = nullptr;
    const gpu::GpuBuffer* channels = nullptr;
    const gpu::GpuBuffer* source = nullptr;
    gpu::GpuBuffer* out = nullptr;
};

gpu::GpuStatus
recordBatch(gpu::GpuRecordContext& ctx,
            const SparseTileFieldGpu& device,
            const DeviceBatch& batch,
            PyroAdvectionScheme scheme,
            PyroAdvectParams p)
{
    const std::uint64_t plane = static_cast<std::uint64_t>(p.latticeTileCount) * kSparseTileVoxels;
    const std::uint64_t workBytes = std::max<std::uint64_t>(plane * p.channelCount, 1) * sizeof(float);
    gpu::GpuBuffer* hat = nullptr;
    gpu::GpuBuffer* tilde = nullptr;
    gpu::GpuBuffer* back = nullptr;
    if (scheme != PyroAdvectionScheme::eSemiLagrangian) {
        if (3 * plane > std::numeric_limits<std::uint32_t>::max()) {
            return failure("pyro advection: the lattice holds more than 2^32 / 3 voxels, too many to keep their back-traces");
        }
        if (gpu::GpuStatus s = ctx.scratch(workBytes, hat); !s) {
            return s;
        }
        if (gpu::GpuStatus s = ctx.scratch(std::max<std::uint64_t>(3 * plane, 1) * sizeof(float), back); !s) {
            return s;
        }
    }
    if (scheme == PyroAdvectionScheme::eBFECC) {
        if (gpu::GpuStatus s = ctx.scratch(workBytes, tilde); !s) {
            return s;
        }
    }
    const std::array<std::uint32_t, 3> threads = groupGrid(ceilDiv(plane, kAdvectThreads), &p.groupsX);
    const auto dispatch = [&](gpu::GpuKernelId kernel, const gpu::GpuBuffer* aux0, const gpu::GpuBuffer* aux1, const gpu::GpuBuffer* dst) {
        gpu::GpuStatus s = ctx.dispatch(kernel,
                                        { batch.latticeCoords, batch.latticeNeighbours, &device.velocityCoords(), &device.velocityNeighbours(),
                                          batch.velocity, batch.channels, batch.source, aux0, aux1, dst, back ? back : dst },
                                        p, threads);
        if (s) {
            ctx.computeBarrier();
        }

        return s;
    };

    if (scheme == PyroAdvectionScheme::eSemiLagrangian) {
        p.writeFinal = 1;

        return dispatch(gpu::GpuKernelId::pyro_advect_trace, batch.source, batch.source, batch.out);
    }
    p.writeFinal = 0;
    if (gpu::GpuStatus s = dispatch(gpu::GpuKernelId::pyro_advect_trace, batch.source, batch.source, hat); !s) {
        return s;
    }
    if (scheme == PyroAdvectionScheme::eModifiedMacCormack) {
        return dispatch(gpu::GpuKernelId::pyro_advect_maccormack, hat, hat, batch.out);
    }
    if (gpu::GpuStatus s = dispatch(gpu::GpuKernelId::pyro_advect_bfecc_error, hat, hat, tilde); !s) {
        return s;
    }

    return dispatch(gpu::GpuKernelId::pyro_advect_bfecc_final, tilde, hat, batch.out);
}

PyroAdvectParams
baseParams(const SparseTileField& field,
           const PyroAdvectSchemeSettings& s,
           double dt,
           int maxSteps,
           double latticeScale)
{
    PyroAdvectParams p;
    std::memset(&p, 0, sizeof(p));
    p.velocityTileCount = static_cast<std::uint32_t>(field.velocityTileCount());
    p.velocityPlane = static_cast<std::uint32_t>(field.velocityTileCount() * kSparseTileVoxels);
    p.traceMethod = static_cast<std::uint32_t>(s.traceMethod);
    p.useCfl = s.useCfl ? 1u : 0u;
    p.maxSteps = static_cast<std::uint32_t>(maxSteps);
    p.clampMode = static_cast<std::uint32_t>(s.clampValues);
    p.latticeAxis = -1;
    p.dt = static_cast<float>(dt);
    p.invVoxelSize = static_cast<float>(1. / field.voxelSize());
    p.velocityScale = static_cast<float>(field.velocityVoxelScale());
    p.latticeScale = static_cast<float>(latticeScale);
    p.cfl = static_cast<float>(s.cflCondition);
    p.blend = static_cast<float>(s.blend);
    const SparseTileVec3f background = field.velocityBackground();
    p.velocityBackgroundX = background[0];
    p.velocityBackgroundY = background[1];
    p.velocityBackgroundZ = background[2];

    return p;
}

// Copies the three velocity components into one buffer, x then y then z, the layout the kernels
// read velocity from.
gpu::GpuStatus
packVelocity(gpu::GpuRecordContext& ctx,
             const SparseTileField& field,
             const SparseTileFieldGpu& device,
             gpu::GpuBuffer*& packed)
{
    const std::uint64_t planeBytes = static_cast<std::uint64_t>(field.velocityTileCount()) * kSparseTileVoxels * sizeof(float);
    if (gpu::GpuStatus s = ctx.scratch(std::max<std::uint64_t>(3 * planeBytes, sizeof(float)), packed); !s) {
        return s;
    }
    if (planeBytes == 0) {
        return {};
    }
    for (int a = 0; a < 3; ++a) {
        if (gpu::GpuStatus s = ctx.copyBuffer(device.velocityData(a), 0, *packed, a * planeBytes, planeBytes); !s) {
            return s;
        }
    }

    return {};
}

gpu::GpuStatus
checkCarrier(const SparseTileField& field,
             const gpu::GpuBuffer* carrier)
{
    const std::uint64_t bytes = 3 * static_cast<std::uint64_t>(field.velocityTileCount()) * kSparseTileVoxels * sizeof(float);
    if (carrier && (carrier->size() < bytes)) {
        return failure("pyro advection: the carrier holds fewer floats than three velocity components");
    }

    return {};
}

// The packed velocity every trace samples: the carrier, or else a copy of the field's velocity.
gpu::GpuStatus
tracedVelocity(gpu::GpuRecordContext& ctx,
               const SparseTileField& field,
               const SparseTileFieldGpu& device,
               const gpu::GpuBuffer* carrier,
               const gpu::GpuBuffer*& velocity)
{
    if (carrier) {
        velocity = carrier;

        return {};
    }
    gpu::GpuBuffer* packed = nullptr;
    gpu::GpuStatus s = packVelocity(ctx, field, device, packed);
    velocity = packed;

    return s;
}

gpu::GpuStatus
advectFieldsGpu(gpu::GpuRecordContext& ctx,
                const SparseTileField& field,
                SparseTileFieldGpu& device,
                double dt,
                const PyroAdvectSettings& settings,
                const std::vector<std::string>& names,
                const gpu::GpuBuffer* carrier)
{
    if (gpu::GpuStatus s = checkSettings(settings, dt); !s) {
        return s;
    }
    if (gpu::GpuStatus s = checkDevice(field, device); !s) {
        return s;
    }
    if (gpu::GpuStatus s = checkCarrier(field, carrier); !s) {
        return s;
    }
    const std::vector<FieldUnit> units = collectUnits(field, names);
    if ((dt == 0.) || (field.tileCount() == 0) || units.empty()) {
        return {};
    }
    const PyroAdvectSchemeSettings& s = settings.fields;
    const int maxSteps = traceStepLimit(settings, s, domainDiagonal(field), 1.);
    const std::uint64_t plane = static_cast<std::uint64_t>(field.tileCount()) * kSparseTileVoxels;

    const gpu::GpuBuffer* velocity = nullptr;
    if (gpu::GpuStatus st = tracedVelocity(ctx, field, device, carrier, velocity); !st) {
        return st;
    }

    for (const std::vector<FieldUnit>& batch : makeBatches(units, settings)) {
        // Each field's array sits whole in the source buffer, so a vector channel reads it at the
        // field's offset plus its component, with a stride of 3.
        std::vector<DeviceChannel> channels;
        std::vector<std::uint64_t> offsets;
        std::uint64_t floats = 0;
        for (const FieldUnit& unit : batch) {
            offsets.push_back(floats);
            const std::uint32_t components = unit.vector ? 3u : 1u;
            const SparseTileVec3f vectorBackground = unit.vector ? field.vectorBackground(unit.index) : SparseTileVec3f {};
            for (std::uint32_t c = 0; c < components; ++c) {
                DeviceChannel channel;
                channel.sourceComponent = static_cast<std::uint32_t>(floats + c);
                channel.sourceStride = components;
                channel.background = unit.vector ? vectorBackground[c] : field.scalarBackground(unit.index);
                channel.outComponent = channel.sourceComponent;
                channel.outStride = components;
                channels.push_back(channel);
            }
            floats += plane * components;
        }
        if (floats > std::numeric_limits<std::uint32_t>::max()) {
            return failure("pyro advection: a batch holds more than 2^32 floats; lower Max Batch Size");
        }

        gpu::GpuBuffer* source = nullptr;
        gpu::GpuBuffer* out = nullptr;
        gpu::GpuBuffer* table = nullptr;
        if (gpu::GpuStatus st = ctx.scratch(floats * sizeof(float), source); !st) {
            return st;
        }
        if (gpu::GpuStatus st = ctx.scratch(floats * sizeof(float), out); !st) {
            return st;
        }
        if (gpu::GpuStatus st = uploadChannels(ctx, channels, table); !st) {
            return st;
        }
        for (std::size_t u = 0; u < batch.size(); ++u) {
            const FieldUnit& unit = batch[u];
            const gpu::GpuBuffer& data = unit.vector ? device.vectorData(unit.index) : device.scalarData(unit.index);
            const std::uint64_t bytes = plane * (unit.vector ? 3 : 1) * sizeof(float);
            if (gpu::GpuStatus st = ctx.copyBuffer(data, 0, *source, offsets[u] * sizeof(float), bytes); !st) {
                return st;
            }
        }

        PyroAdvectParams p = baseParams(field, s, dt, maxSteps, 1.);
        p.latticeTileCount = static_cast<std::uint32_t>(field.tileCount());
        p.channelCount = static_cast<std::uint32_t>(channels.size());
        DeviceBatch b;
        b.latticeCoords = &device.coords();
        b.latticeNeighbours = &device.neighbours();
        b.velocity = velocity;
        b.channels = table;
        b.source = source;
        b.out = out;
        if (gpu::GpuStatus st = recordBatch(ctx, device, b, s.scheme, p); !st) {
            return st;
        }

        for (std::size_t u = 0; u < batch.size(); ++u) {
            const FieldUnit& unit = batch[u];
            const gpu::GpuBuffer& data = unit.vector ? device.vectorData(unit.index) : device.scalarData(unit.index);
            const std::uint64_t bytes = plane * (unit.vector ? 3 : 1) * sizeof(float);
            if (gpu::GpuStatus st = ctx.copyBuffer(*out, offsets[u] * sizeof(float), data, 0, bytes); !st) {
                return st;
            }
        }
    }

    return {};
}

gpu::GpuStatus
advectVelocityGpu(gpu::GpuRecordContext& ctx,
                  const SparseTileField& field,
                  SparseTileFieldGpu& device,
                  double dt,
                  const PyroAdvectSettings& settings,
                  const gpu::GpuBuffer* carrier)
{
    if (gpu::GpuStatus s = checkSettings(settings, dt); !s) {
        return s;
    }
    if (gpu::GpuStatus s = checkDevice(field, device); !s) {
        return s;
    }
    if (gpu::GpuStatus s = checkCarrier(field, carrier); !s) {
        return s;
    }
    if ((dt == 0.) || (field.velocityTileCount() == 0)) {
        return {};
    }
    const std::uint64_t plane = static_cast<std::uint64_t>(field.velocityTileCount()) * kSparseTileVoxels;
    if (3 * plane > std::numeric_limits<std::uint32_t>::max()) {
        return failure("pyro advection: the velocity holds more than 2^32 floats");
    }
    const PyroAdvectSchemeSettings& s = settings.velocitySettings();
    const int maxSteps = traceStepLimit(settings, s, domainDiagonal(field), field.velocityVoxelScale());
    const SparseTileVec3f background = field.velocityBackground();

    // The packed copy is the velocity before the call: each component reads its source from it
    // while the result goes straight to the field's array. Without a carrier every trace samples it.
    gpu::GpuBuffer* packed = nullptr;
    if (gpu::GpuStatus st = packVelocity(ctx, field, device, packed); !st) {
        return st;
    }
    const gpu::GpuBuffer* velocity = carrier ? carrier : packed;
    for (int a = 0; a < 3; ++a) {
        DeviceChannel channel;
        channel.sourceComponent = static_cast<std::uint32_t>(a * plane);
        channel.sourceStride = 1;
        channel.background = background[a];
        channel.outComponent = 0;
        channel.outStride = 1;
        gpu::GpuBuffer* table = nullptr;
        if (gpu::GpuStatus st = uploadChannels(ctx, std::vector<DeviceChannel>(1, channel), table); !st) {
            return st;
        }

        PyroAdvectParams p = baseParams(field, s, dt, maxSteps, field.velocityVoxelScale());
        p.latticeTileCount = static_cast<std::uint32_t>(field.velocityTileCount());
        p.channelCount = 1;
        p.latticeAxis = a;
        DeviceBatch b;
        b.latticeCoords = &device.velocityCoords();
        b.latticeNeighbours = &device.velocityNeighbours();
        b.velocity = velocity;
        b.channels = table;
        b.source = packed;
        b.out = &device.velocityData(a);
        if (gpu::GpuStatus st = recordBatch(ctx, device, b, s.scheme, p); !st) {
            return st;
        }
    }

    return {};
}

} // anonymous namespace

gpu::GpuStatus
pyroAdvectFieldsGpu(gpu::GpuRecordContext& ctx,
                    const SparseTileField& field,
                    SparseTileFieldGpu& device,
                    double dt,
                    const PyroAdvectSettings& settings,
                    const std::vector<std::string>& names)
{
    return advectFieldsGpu(ctx, field, device, dt, settings, names, nullptr);
}

gpu::GpuStatus
pyroAdvectFieldsGpu(gpu::GpuRecordContext& ctx,
                    const SparseTileField& field,
                    SparseTileFieldGpu& device,
                    double dt,
                    const PyroAdvectSettings& settings,
                    const std::vector<std::string>& names,
                    const gpu::GpuBuffer& carrier)
{
    return advectFieldsGpu(ctx, field, device, dt, settings, names, &carrier);
}

gpu::GpuStatus
pyroAdvectVelocityGpu(gpu::GpuRecordContext& ctx,
                      const SparseTileField& field,
                      SparseTileFieldGpu& device,
                      double dt,
                      const PyroAdvectSettings& settings)
{
    return advectVelocityGpu(ctx, field, device, dt, settings, nullptr);
}

gpu::GpuStatus
pyroAdvectVelocityGpu(gpu::GpuRecordContext& ctx,
                      const SparseTileField& field,
                      SparseTileFieldGpu& device,
                      double dt,
                      const PyroAdvectSettings& settings,
                      const gpu::GpuBuffer& carrier)
{
    return advectVelocityGpu(ctx, field, device, dt, settings, &carrier);
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
