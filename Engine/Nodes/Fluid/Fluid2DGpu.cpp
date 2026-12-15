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

#include "Fluid2DGpu.h"

#ifdef NATRON_HAVE_GPU

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <type_traits>
#include <vector>

#include "Engine/Nodes/Geometry/GeoAttribNoise.h"
#include "Engine/Nodes/Particles/ParticleNoiseField.h"

#define FLUID2D_GPU_TRY(expr)                            \
    do {                                                 \
        if (gpu::GpuStatus status_ = (expr); !status_) { \
            return status_;                              \
        }                                                \
    } while (0)

NATRON_NAMESPACE_ENTER

namespace {
using gpu::GpuBuffer;
using gpu::GpuKernelId;
using gpu::GpuRecordContext;
using gpu::GpuStatus;

// Mirrors Fluid2DPush in Kernels/fluid2d.slang.
struct Fluid2DPush {
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t nx = 0;
    std::int32_t ny = 0;
    float ox = 0.f;
    float oy = 0.f;
    float dt = 0.f;
    std::uint32_t flags = 0;
    float velocityGain = 0.f;
    float buoyancy = 0.f;
    float densityWeight = 0.f;
    float densityKeep = 1.f;
    float temperatureKeep = 1.f;
    float strength = 0.f;
    float noiseTime = 0.f;
};
static_assert(sizeof(Fluid2DPush) == 60, "Fluid2DPush must match the kernel's push-constant block");
static_assert(std::is_trivially_copyable_v<Fluid2DPush>);

constexpr std::uint32_t kPadded = 1u;
constexpr std::uint32_t kClosed = 2u;
constexpr std::uint32_t kHasDensity = 4u;
constexpr std::uint32_t kHasTemperature = 8u;
constexpr std::uint32_t kHasCollision = 16u;
constexpr std::uint32_t kSet = 32u;
constexpr std::uint32_t kWallU = 64u;
constexpr std::uint32_t kWallV = 128u;
constexpr std::uint32_t kBackFromSource = 256u;
constexpr std::uint32_t kResample = 512u;

// The layout of the kernel's turbulenceWords.
constexpr std::size_t kWordFrequency = 14;
constexpr std::size_t kWordStep = 16;
constexpr std::size_t kWordTwoSteps = 18;
constexpr std::size_t kWordNormaliser = 20;
constexpr std::size_t kTurbulenceWords = 22;
static_assert(sizeof(NoiseCore::NoiseParams) == kWordFrequency * sizeof(std::uint32_t));

// Charges per value written, about the samples each reads; the turbulence's four noise samples
// dominate everything else.
constexpr std::uint64_t kAdvectWork = 12u;
constexpr std::uint64_t kForceWork = 2u;
constexpr std::uint64_t kTurbulenceWork = 64u;

// Every entry reflects all eleven bindings, so those a dispatch never touches hold the density buffer.
struct Bindings {
    const GpuBuffer* density;
    const GpuBuffer* temperature;
    const GpuBuffer* u;
    const GpuBuffer* v;
    const GpuBuffer* field;
    const GpuBuffer* aux;
    const GpuBuffer* dst;
    const GpuBuffer* cellsX;
    const GpuBuffer* cellsY;
    const GpuBuffer* collision;
    const GpuBuffer* turbulence;

    explicit Bindings(const Fluid2DGpuGrid& grid)
        : density(grid.density)
        , temperature(grid.temperature)
        , u(grid.u)
        , v(grid.v)
        , field(grid.density)
        , aux(grid.density)
        , dst(grid.density)
        , cellsX(grid.density)
        , cellsY(grid.density)
        , collision(grid.density)
        , turbulence(grid.density)
    {
    }
};

bool
emptyGrid(const Fluid2DGpuGrid& grid)
{
    return (grid.width <= 0) || (grid.height <= 0);
}

GpuStatus
checkGrid(const Fluid2DGpuGrid& grid)
{
    if (!grid.density || !grid.temperature || !grid.u || !grid.v) {
        return { VK_ERROR_INITIALIZATION_FAILED, "Fluid2D GPU: a grid buffer is missing" };
    }

    return {};
}

Fluid2DPush
gridPush(const Fluid2DGpuGrid& grid,
         Fluid2DBoundaryEnum boundary)
{
    Fluid2DPush p;
    p.width = grid.width;
    p.height = grid.height;
    p.nx = grid.width;
    p.ny = grid.height;
    p.flags = (boundary == eFluid2DBoundaryPadded ? kPadded : 0u) | (boundary == eFluid2DBoundaryClosed ? kClosed : 0u);

    return p;
}

GpuStatus
run(GpuRecordContext& ctx,
    GpuKernelId kernel,
    const Bindings& b,
    const Fluid2DPush& push,
    int nx,
    int ny,
    std::uint64_t work)
{
    FLUID2D_GPU_TRY(ctx.dispatch(kernel,
                                 { b.density, b.temperature, b.u, b.v, b.field, b.aux, b.dst, b.cellsX, b.cellsY, b.collision, b.turbulence },
                                 push,
                                 { (std::uint32_t)nx, (std::uint32_t)ny, 1u }));
    ctx.computeBarrier();

    return ctx.chargeWork((std::uint64_t)nx * (std::uint64_t)ny * work);
}

// The fields Fluid2DAdvect.cpp carries, with their sample counts and the position of sample 0.
struct AdvectedField {
    const GpuBuffer* src;
    const GpuBuffer* dst;
    int nx;
    int ny;
    float ox;
    float oy;
    std::uint32_t walls;
};

void
putDouble(std::vector<std::uint32_t>& words,
          std::size_t at,
          double value)
{
    std::uint64_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    words[at] = (std::uint32_t)bits;
    words[at + 1] = (std::uint32_t)(bits >> 32);
}
} // anonymous namespace

GpuStatus
recordFluid2DAdvect(GpuRecordContext& ctx,
                    const Fluid2DGpuGrid& src,
                    const Fluid2DGpuGrid& dst,
                    const Fluid2DAdvectParams& params)
{
    if (emptyGrid(src)) {
        return {};
    }
    FLUID2D_GPU_TRY(checkGrid(src));
    FLUID2D_GPU_TRY(checkGrid(dst));
    const int w = src.width;
    const int h = src.height;
    const std::array<AdvectedField, 4> fields = { {
        { src.density, dst.density, w, h, .5f, .5f, 0u },
        { src.temperature, dst.temperature, w, h, .5f, .5f, 0u },
        { src.u, dst.u, w + 1, h, 0.f, .5f, kWallU },
        { src.v, dst.v, w, h + 1, .5f, 0.f, kWallV },
    } };

    GpuBuffer* first = nullptr;
    GpuBuffer* second = nullptr;
    if (params.scheme != eFluid2DAdvectionSemiLagrangian) {
        const VkDeviceSize bytes = VkDeviceSize(w + 1) * VkDeviceSize(h + 1) * sizeof(float);
        FLUID2D_GPU_TRY(ctx.scratch(bytes, first));
        FLUID2D_GPU_TRY(ctx.scratch(bytes, second));
    }

    for (const AdvectedField& f : fields) {
        Fluid2DPush push = gridPush(src, params.boundary);
        push.nx = f.nx;
        push.ny = f.ny;
        push.ox = f.ox;
        push.oy = f.oy;
        push.dt = params.dt;
        const std::uint32_t boundaryFlags = push.flags;
        Bindings b(src);
        b.field = f.src;

        if (params.scheme == eFluid2DAdvectionSemiLagrangian) {
            push.flags = boundaryFlags | f.walls;
            b.dst = f.dst;
            FLUID2D_GPU_TRY(run(ctx, GpuKernelId::fluid2d_advect_trace, b, push, f.nx, f.ny, kAdvectWork));
            continue;
        }

        const bool bfecc = (params.scheme == eFluid2DAdvectionBfecc);
        push.flags = boundaryFlags;
        b.dst = first;
        FLUID2D_GPU_TRY(run(ctx, GpuKernelId::fluid2d_advect_trace, b, push, f.nx, f.ny, kAdvectWork));

        push.flags = boundaryFlags | (bfecc ? kBackFromSource : 0u);
        b.aux = first;
        b.dst = second;
        FLUID2D_GPU_TRY(run(ctx, GpuKernelId::fluid2d_advect_back, b, push, f.nx, f.ny, kAdvectWork));

        push.flags = boundaryFlags | f.walls | (bfecc ? kResample : 0u);
        b.aux = second;
        b.dst = f.dst;
        FLUID2D_GPU_TRY(run(ctx, GpuKernelId::fluid2d_advect_clamp, b, push, f.nx, f.ny, kAdvectWork));
    }

    return {};
}

GpuStatus
recordFluid2DInjectSources(GpuRecordContext& ctx,
                           const Fluid2DGpuGrid& grid,
                           const GpuBuffer* sourceDensity,
                           const GpuBuffer* sourceTemperature,
                           const GpuBuffer* collision)
{
    if (emptyGrid(grid) || (!sourceDensity && !sourceTemperature)) {
        return {};
    }
    FLUID2D_GPU_TRY(checkGrid(grid));
    Fluid2DPush push = gridPush(grid, eFluid2DBoundaryOpen);
    Bindings b(grid);
    if (sourceDensity) {
        push.flags |= kHasDensity;
        b.cellsX = sourceDensity;
    }
    if (sourceTemperature) {
        push.flags |= kHasTemperature;
        b.cellsY = sourceTemperature;
    }
    if (collision) {
        push.flags |= kHasCollision;
        b.collision = collision;
    }

    return run(ctx, GpuKernelId::fluid2d_inject, b, push, grid.width, grid.height, kForceWork);
}

GpuStatus
recordFluid2DApplyVelocityInput(GpuRecordContext& ctx,
                                const Fluid2DGpuGrid& grid,
                                const GpuBuffer* inputX,
                                const GpuBuffer* inputY,
                                const Fluid2DForceParams& params)
{
    if (emptyGrid(grid) || !inputX || !inputY) {
        return {};
    }
    FLUID2D_GPU_TRY(checkGrid(grid));
    const bool set = (params.velocityMode == eFluid2DVelocityInputSet);
    Fluid2DPush push = gridPush(grid, params.boundary);
    push.flags |= set ? kSet : 0u;
    push.velocityGain = params.velocityScale * (set ? 1.f : params.dt);
    Bindings b(grid);
    b.cellsX = inputX;
    b.cellsY = inputY;

    return run(ctx, GpuKernelId::fluid2d_velocity_input, b, push, grid.width + 1, grid.height + 1, kForceWork);
}

GpuStatus
recordFluid2DApplyCollision(GpuRecordContext& ctx,
                            const Fluid2DGpuGrid& grid,
                            const GpuBuffer* collision)
{
    if (emptyGrid(grid) || !collision) {
        return {};
    }
    FLUID2D_GPU_TRY(checkGrid(grid));
    Fluid2DPush push = gridPush(grid, eFluid2DBoundaryOpen);
    push.flags |= kHasCollision;
    Bindings b(grid);
    b.collision = collision;

    return run(ctx, GpuKernelId::fluid2d_collision, b, push, grid.width + 1, grid.height + 1, kForceWork);
}

GpuStatus
recordFluid2DApplyBuoyancy(GpuRecordContext& ctx,
                           const Fluid2DGpuGrid& grid,
                           const Fluid2DForceParams& params)
{
    if (emptyGrid(grid)) {
        return {};
    }
    FLUID2D_GPU_TRY(checkGrid(grid));
    Fluid2DPush push = gridPush(grid, params.boundary);
    push.dt = params.dt;
    push.buoyancy = params.buoyancy;
    push.densityWeight = params.densityWeight;

    return run(ctx, GpuKernelId::fluid2d_buoyancy, Bindings(grid), push, grid.width, grid.height + 1, kForceWork);
}

GpuStatus
recordFluid2DApplyDissipation(GpuRecordContext& ctx,
                              const Fluid2DGpuGrid& grid,
                              const Fluid2DForceParams& params)
{
    if (emptyGrid(grid)) {
        return {};
    }
    FLUID2D_GPU_TRY(checkGrid(grid));
    Fluid2DPush push = gridPush(grid, params.boundary);
    // The host's exp, so the factors are the CPU's to the bit.
    push.densityKeep = std::exp(-params.dissipation * params.dt);
    push.temperatureKeep = std::exp(-params.cooling * params.dt);

    return run(ctx, GpuKernelId::fluid2d_dissipation, Bindings(grid), push, grid.width, grid.height, kForceWork);
}

GpuStatus
recordFluid2DApplyVorticityConfinement(GpuRecordContext& ctx,
                                       const Fluid2DGpuGrid& grid,
                                       const Fluid2DForceParams& params)
{
    if (emptyGrid(grid)) {
        return {};
    }
    FLUID2D_GPU_TRY(checkGrid(grid));
    const VkDeviceSize bytes = VkDeviceSize(grid.width) * VkDeviceSize(grid.height) * sizeof(float);
    GpuBuffer* omega = nullptr;
    GpuBuffer* forceX = nullptr;
    GpuBuffer* forceY = nullptr;
    FLUID2D_GPU_TRY(ctx.scratch(bytes, omega));
    FLUID2D_GPU_TRY(ctx.scratch(bytes, forceX));
    FLUID2D_GPU_TRY(ctx.scratch(bytes, forceY));

    Fluid2DPush push = gridPush(grid, params.boundary);
    push.strength = params.vorticity * params.dt;
    Bindings b(grid);
    b.dst = omega;
    FLUID2D_GPU_TRY(run(ctx, GpuKernelId::fluid2d_curl, b, push, grid.width, grid.height, kForceWork));

    b.dst = grid.density;
    b.aux = omega;
    b.cellsX = forceX;
    b.cellsY = forceY;
    FLUID2D_GPU_TRY(run(ctx, GpuKernelId::fluid2d_confinement_force, b, push, grid.width, grid.height, kForceWork));

    return run(ctx, GpuKernelId::fluid2d_confinement_apply, b, push, grid.width + 1, grid.height + 1, kForceWork);
}

GpuStatus
recordFluid2DApplyTurbulence(GpuRecordContext& ctx,
                             const Fluid2DGpuGrid& grid,
                             const Fluid2DForceParams& params)
{
    if (emptyGrid(grid) || !(params.turbulenceScale > 0.f) || (params.turbulence == 0.f)) {
        return {};
    }
    FLUID2D_GPU_TRY(checkGrid(grid));

    ParticleNoiseFieldParams noise;
    noise.noise.seed = params.turbulenceSeed;
    noise.field = eParticleNoiseFieldCurl;
    noise.planar = true;
    const double frequency = 1. / (double)params.turbulenceScale;
    noise.frequency = { frequency, frequency, frequency };
    const double normaliser = particleNoiseFieldNormaliser(noise);
    if (!(normaliser > 0.)) {
        return {};
    }

    std::vector<std::uint32_t> words(kTurbulenceWords, 0u);
    std::memcpy(words.data(), &noise.noise, sizeof(noise.noise));
    putDouble(words, kWordFrequency, frequency);
    putDouble(words, kWordStep, kGeoAttribNoiseCurlStep);
    putDouble(words, kWordTwoSteps, 2. * kGeoAttribNoiseCurlStep);
    putDouble(words, kWordNormaliser, normaliser);
    GpuBuffer* block = nullptr;
    FLUID2D_GPU_TRY(ctx.scratch(VkDeviceSize(words.size() * sizeof(std::uint32_t)), block));
    FLUID2D_GPU_TRY(ctx.updateBuffer(*block, 0, std::as_bytes(std::span<const std::uint32_t>(words))));

    Fluid2DPush push = gridPush(grid, params.boundary);
    push.strength = params.turbulence * params.dt;
    push.noiseTime = params.turbulenceTime;
    Bindings b(grid);
    b.turbulence = block;

    return run(ctx, GpuKernelId::fluid2d_turbulence, b, push, grid.width + 1, grid.height + 1, kTurbulenceWork);
}

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU
