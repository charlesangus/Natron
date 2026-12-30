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

#include "PyroLimit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroStep.h"

#ifdef NATRON_HAVE_GPU
#include <span>

#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

// pyro_limit.slang's PyroLimitParams, read from a storage buffer.
struct PyroLimitParams {
    float maxSpeed = 0.f;
    // Where the soft limit starts easing, and the speed it eases over.
    float knee = 0.f;
    float range = 0.f;
    std::uint32_t soft = 0;
    // The velocity voxel in scalar voxels.
    float latticeScale = 1.f;
    float backgroundX = 0.f;
    float backgroundY = 0.f;
    float backgroundZ = 0.f;
    std::uint32_t useControl = 0;
    std::uint32_t controlStep = 0;
    float controlLow = 0.f;
    float controlInvRange = 1.f;
    // count << 16 into the ramp buffer; count 0 is the linear remap.
    std::uint32_t controlRamp = 0;
    float controlBackground = 0.f;
    std::uint32_t pad0 = 0;
    std::uint32_t pad1 = 0;
};

static_assert(std::is_trivially_copyable<PyroLimitParams>::value, "uploaded to the GPU");
static_assert(sizeof(PyroLimitParams) == 64, "must match pyro_limit.slang");

struct LimitTerms {
    PyroLimitParams params;
    std::vector<float> ramp;
    int control = -1;
};

LimitTerms
limitTerms(const SparseTileField& field,
           const PyroSpeedLimitSettings& s)
{
    pyroValidateSpeedLimit(s);
    LimitTerms t;
    PyroLimitParams& p = t.params;
    p.maxSpeed = static_cast<float>(s.maxSpeed);
    p.knee = 0.5f * p.maxSpeed;
    p.range = p.maxSpeed - p.knee;
    p.soft = (s.mode == PyroSpeedLimitMode::eSoft) ? 1u : 0u;
    p.latticeScale = static_cast<float>(field.velocityVoxelScale());
    const SparseTileVec3f background = field.velocityBackground();
    p.backgroundX = background[0];
    p.backgroundY = background[1];
    p.backgroundZ = background[2];
    t.control = s.control.use ? field.scalarFieldIndex(s.control.field) : -1;
    if (t.control >= 0) {
        const PyroRemap remap(s.control.remap);
        p.useControl = 1u;
        p.controlStep = remap.terms().step ? 1u : 0u;
        p.controlLow = remap.terms().low;
        p.controlInvRange = remap.terms().invRange;
        p.controlBackground = field.scalarBackground(t.control);
        t.ramp = remap.activeRamp();
        p.controlRamp = static_cast<std::uint32_t>(t.ramp.size()) << 16;
    }

    return t;
}

// The factor for a centre whose speed bound has, per axis, the part @p scaled from faces the step
// scales and the part @p fixed from background faces it cannot: the largest f in [0, 1] with
// |f * scaled + fixed| at most the target speed, 0 when the fixed part alone is faster. The twin of
// pyro_limit.slang's limitFactor.
float
limitFactor(const PyroLimitParams& p,
            const std::array<float, 3>& scaled,
            const std::array<float, 3>& fixed)
{
    const std::array<float, 3> c = { scaled[0] + fixed[0], scaled[1] + fixed[1], scaled[2] + fixed[2] };
    float speed2 = c[0] * c[0];
    speed2 = speed2 + c[1] * c[1];
    speed2 = speed2 + c[2] * c[2];
    const float speed = std::sqrt(speed2);
    bool limited = false;
    float target = speed;
    if (p.soft != 0u) {
        if (speed > p.knee) {
            const float over = speed - p.knee;
            target = p.knee + p.range * (over / (p.range + over));
            limited = true;
        }
    } else if (speed > p.maxSpeed) {
        target = p.maxSpeed;
        limited = true;
    }
    float fixed2 = fixed[0] * fixed[0];
    fixed2 = fixed2 + fixed[1] * fixed[1];
    fixed2 = fixed2 + fixed[2] * fixed[2];
    float f = 1.f;
    if (limited) {
        if (fixed2 == 0.f) {
            f = target / speed;
        } else {
            // The larger root of |scaled|^2 f^2 + 2 (scaled . fixed) f + |fixed|^2 - target^2, in
            // the form that does not cancel.
            const float room = target * target - fixed2;
            f = 0.f;
            if (room > 0.f) {
                float cross = scaled[0] * fixed[0];
                cross = cross + scaled[1] * fixed[1];
                cross = cross + scaled[2] * fixed[2];
                float scaled2 = scaled[0] * scaled[0];
                scaled2 = scaled2 + scaled[1] * scaled[1];
                scaled2 = scaled2 + scaled[2] * scaled[2];
                const float root = cross + std::sqrt(cross * cross + scaled2 * room);
                if (root > 0.f) {
                    f = std::min(room / root, 1.f);
                }
            }
        }
    }

    return f;
}

// The flat index of velocity voxel (qi, qj, qk), which lies within one tile of @p tile, the tile in
// velocity slot @p slot; -1 when its tile is inactive.
std::ptrdiff_t
velocityAt(const std::vector<std::int32_t>& neighbours,
           std::int32_t slot,
           const SparseTileCoord& tile,
           int qi,
           int qj,
           int qk)
{
    const int n = sparseTileNeighbourIndex((qi >> kSparseTileLog2) - tile.x, (qj >> kSparseTileLog2) - tile.y, (qk >> kSparseTileLog2) - tile.z);
    const std::int32_t neighbour = neighbours[static_cast<std::size_t>(slot) * kSparseTileNeighbourCount + static_cast<std::size_t>(n)];
    if (neighbour < 0) {
        return -1;
    }

    return static_cast<std::ptrdiff_t>(neighbour) * kSparseTileVoxels + (((qi & 7) << 6) | ((qj & 7) << 3) | (qk & 7));
}

template <typename Body>
void
forEachVelocityVoxel(const SparseTileField& field,
                     const Body& body)
{
    const SparseTileTopology& topology = field.velocityTopology();
    field.forEachVelocityTile([&](std::int32_t slot) {
        const SparseTileCoord c = topology.coordOf(slot);
        for (int off = 0; off < kSparseTileVoxels; ++off) {
            const int i = c.x * kSparseTileDim + (off >> 6);
            const int j = c.y * kSparseTileDim + ((off >> 3) & 7);
            const int k = c.z * kSparseTileDim + (off & 7);
            const std::size_t at = static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(off);
            body(slot, c, i, j, k, at);
        }
    });
}

} // anonymous namespace

void
pyroValidateSpeedLimit(const PyroSpeedLimitSettings& settings)
{
    if (!std::isfinite(settings.maxSpeed) || (settings.maxSpeed < 0.)) {
        throw std::invalid_argument("pyro speed limit: Max Speed must be a finite number of at least 0");
    }
    pyroValidateRemap(settings.control.remap, "speed limit control");
}

void
pyroApplySpeedLimit(SparseTileField& field,
                    const PyroSpeedLimitSettings& settings)
{
    const LimitTerms t = limitTerms(field, settings);
    const PyroLimitParams& p = t.params;
    const std::size_t faces = field.velocityTileCount() * kSparseTileVoxels;
    if (faces == 0) {
        return;
    }
    const PyroRemap remap(settings.control.remap);
    const std::vector<std::int32_t>& neighbours = field.velocityTopology().neighbours();
    const std::array<float*, 3> u = { field.velocityData(0), field.velocityData(1), field.velocityData(2) };
    const std::array<float, 3> background = { p.backgroundX, p.backgroundY, p.backgroundZ };

    std::vector<float> factor(faces, 1.f);
    forEachVelocityVoxel(field, [&](std::int32_t slot, const SparseTileCoord& tile, int i, int j, int k, std::size_t at) {
        std::array<float, 3> scaled;
        std::array<float, 3> fixed;
        for (std::size_t a = 0; a < 3; ++a) {
            const std::ptrdiff_t hi = velocityAt(neighbours, slot, tile, i + (a == 0 ? 1 : 0), j + (a == 1 ? 1 : 0), k + (a == 2 ? 1 : 0));
            const float lower = std::abs(u[a][at]);
            if (hi < 0) {
                scaled[a] = 0.5f * lower;
                fixed[a] = 0.5f * std::abs(background[a]);
            } else {
                scaled[a] = 0.5f * (lower + std::abs(u[a][static_cast<std::size_t>(hi)]));
                fixed[a] = 0.f;
            }
        }
        float f = limitFactor(p, scaled, fixed);
        if (p.useControl != 0u) {
            const float s = p.latticeScale;
            const SparseTileVec3d index = { static_cast<double>((static_cast<float>(i) + 0.5f) * s - 0.5f),
                                            static_cast<double>((static_cast<float>(j) + 0.5f) * s - 0.5f),
                                            static_cast<double>((static_cast<float>(k) + 0.5f) * s - 0.5f) };
            const float w = remap(field.sampleScalarIndex(t.control, index));
            f = 1.f - w * (1.f - f);
        }
        factor[at] = f;
    });

    for (int a = 0; a < 3; ++a) {
        float* data = u[static_cast<std::size_t>(a)];
        const int di = (a == 0) ? 1 : 0;
        const int dj = (a == 1) ? 1 : 0;
        const int dk = (a == 2) ? 1 : 0;
        forEachVelocityVoxel(field, [&](std::int32_t slot, const SparseTileCoord& tile, int i, int j, int k, std::size_t at) {
            float g = factor[at];
            const std::ptrdiff_t below = velocityAt(neighbours, slot, tile, i - di, j - dj, k - dk);
            if (below >= 0) {
                g = std::min(g, factor[static_cast<std::size_t>(below)]);
            }
            if (g < 1.f) {
                data[at] = data[at] * g;
            }
        });
    }
} // pyroApplySpeedLimit

PyroSpeedLimitStep::PyroSpeedLimitStep(const PyroSpeedLimitSettings& settings)
    : _settings(settings)
{
    pyroValidateSpeedLimit(_settings);
}

bool
PyroSpeedLimitStep::writesVelocity() const
{
    return true;
}

bool
PyroSpeedLimitStep::startsMotion() const
{
    return false;
}

bool
PyroSpeedLimitStep::gpuRuns(std::string* /*why*/) const
{
    return true;
}

void
PyroSpeedLimitStep::applyCpu(SparseTileField& field,
                             const PyroSubstep& /*sub*/) const
{
    pyroApplySpeedLimit(field, _settings);
}

std::string
PyroSpeedLimitStep::note(const SparseTileField& field) const
{
    if (_settings.control.use && (field.scalarFieldIndex(_settings.control.field) < 0)) {
        return "Speed limit has no control field named " + _settings.control.field + ", so it is not masked.";
    }

    return std::string();
}

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;
// Vulkan refuses zero-sized buffers.
constexpr std::uint64_t kMinBufferBytes = 16;

// pyro_limit.slang's PyroLimitPush.
struct PyroLimitPush {
    std::uint32_t scalarTiles = 0;
    std::uint32_t velocityTiles = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t axis = 0;
};

static_assert(std::is_trivially_copyable<PyroLimitPush>::value, "pushed to the GPU");
static_assert(sizeof(PyroLimitPush) == 16, "must match pyro_limit.slang");

std::array<std::uint32_t, 3>
groupGrid(std::uint64_t cells,
          std::uint32_t* groupsX)
{
    const std::uint64_t groups = std::max<std::uint64_t>((cells + kThreads - 1) / kThreads, 1);
    const std::uint64_t x = std::min(groups, kMaxGroupsX);
    *groupsX = static_cast<std::uint32_t>(x);
    const std::uint64_t y = (groups + x - 1) / x;

    return { static_cast<std::uint32_t>(x) * kThreads, static_cast<std::uint32_t>(y), 1u };
}

gpu::GpuStatus
initializationFailure(const std::string& message)
{
    gpu::GpuStatus s;
    s.result = VK_ERROR_INITIALIZATION_FAILED;
    s.message = message;

    return s;
}

} // anonymous namespace

gpu::GpuStatus
pyroApplySpeedLimitGpu(gpu::GpuRecordContext& ctx,
                       const SparseTileField& field,
                       SparseTileFieldGpu& device,
                       const PyroSpeedLimitSettings& settings)
{
    LimitTerms t;
    try {
        t = limitTerms(field, settings);
    } catch (const std::invalid_argument& e) {
        return initializationFailure(e.what());
    }
    if (device.velocityTileCount() == 0) {
        return {};
    }
    if ((t.control >= 0) && (t.control >= device.scalarFieldCount())) {
        return initializationFailure("pyro speed limit: no control field named " + settings.control.field + " on the device");
    }

    gpu::GpuBuffer* empty = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(kMinBufferBytes, empty); !s) {
        return s;
    }
    gpu::GpuBuffer* params = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(std::max<std::uint64_t>(sizeof(PyroLimitParams), kMinBufferBytes), params); !s) {
        return s;
    }
    if (gpu::GpuStatus s = ctx.updateBuffer(*params, 0, std::as_bytes(std::span<const PyroLimitParams>(&t.params, 1))); !s) {
        return s;
    }
    gpu::GpuBuffer* ramp = empty;
    if (!t.ramp.empty()) {
        if (gpu::GpuStatus s = ctx.scratch(std::max<std::uint64_t>(t.ramp.size() * sizeof(float), kMinBufferBytes), ramp); !s) {
            return s;
        }
        if (gpu::GpuStatus s = ctx.updateBuffer(*ramp, 0, std::as_bytes(std::span<const float>(t.ramp))); !s) {
            return s;
        }
    }
    const gpu::GpuBuffer* control = (t.control >= 0) ? &device.scalarData(t.control) : empty;
    const std::uint64_t velocityCells = static_cast<std::uint64_t>(device.velocityTileCount()) * kSparseTileVoxels;
    gpu::GpuBuffer* factor = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(velocityCells * sizeof(float), factor); !s) {
        return s;
    }

    PyroLimitPush push;
    push.scalarTiles = device.tileCount();
    push.velocityTiles = device.velocityTileCount();
    const auto dispatch = [&](gpu::GpuKernelId kernel, std::uint32_t axis) {
        push.axis = axis;
        const std::array<std::uint32_t, 3> threads = groupGrid(velocityCells, &push.groupsX);

        return ctx.dispatch(kernel,
                            { &device.velocityCoords(), &device.velocityNeighbours(), &device.coords(), &device.neighbours(), params, ramp, control,
                              &device.velocityData(0), &device.velocityData(1), &device.velocityData(2), factor },
                            push, threads);
    };
    if (gpu::GpuStatus s = dispatch(gpu::GpuKernelId::pyro_limit_factor, 0u); !s) {
        return s;
    }
    // A face reads the factors of both centres it lies between, and every face of a centre feeds its factor.
    ctx.computeBarrier();
    for (std::uint32_t a = 0; a < 3; ++a) {
        if (gpu::GpuStatus s = dispatch(gpu::GpuKernelId::pyro_limit_apply, a); !s) {
            return s;
        }
    }
    ctx.computeBarrier();

    return {};
} // pyroApplySpeedLimitGpu

gpu::GpuStatus
PyroSpeedLimitStep::recordGpu(PyroMicrosolverGpu& recorder,
                              const SparseTileField& field,
                              SparseTileFieldGpu& device,
                              const PyroSubstep& /*sub*/) const
{
    return pyroApplySpeedLimitGpu(recorder.context(), field, device, _settings);
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
