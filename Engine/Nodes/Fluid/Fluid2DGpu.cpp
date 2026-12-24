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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

#include "Engine/Gpu/GpuRuntime.h"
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
    float solidThreshold = kFluid2DSolidThreshold;
    float ignition = 0.f;
    float burnKeep = 1.f;
    float flameKeep = 0.f;
    float heatOutput = 0.f;
    float smokeOutput = 0.f;
    float expansion = 0.f;
    float invDt = 1.f;
    float windX = 0.f;
    float windY = 0.f;
    float windKeep = 1.f;
    float sourceGain = 1.f;
};
static_assert(sizeof(Fluid2DPush) == 108, "Fluid2DPush must match the kernel's push-constant block");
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
constexpr std::uint32_t kSourceAdd = 1024u;
constexpr std::uint32_t kSourceReplace = 2048u;
constexpr std::uint32_t kBurns = 4096u;
constexpr std::uint32_t kHasDivergence = 8192u;
constexpr std::uint32_t kMovingWalls = 16384u;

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
    std::vector<AdvectedField> fields = {
        { src.density, dst.density, w, h, .5f, .5f, 0u },
        { src.temperature, dst.temperature, w, h, .5f, .5f, 0u },
        { src.u, dst.u, w + 1, h, 0.f, .5f, kWallU },
        { src.v, dst.v, w, h + 1, .5f, 0.f, kWallV },
    };
    if (src.hasFire() && dst.hasFire()) {
        fields.push_back({ src.fuel, dst.fuel, w, h, .5f, .5f, 0u });
        fields.push_back({ src.flame, dst.flame, w, h, .5f, .5f, 0u });
    }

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
                           const GpuBuffer* sourceFuel,
                           const GpuBuffer* collision,
                           const Fluid2DForceParams& params)
{
    if (emptyGrid(grid)) {
        return {};
    }
    FLUID2D_GPU_TRY(checkGrid(grid));
    struct Injected {
        const GpuBuffer* source;
        const GpuBuffer* field;
        Fluid2DSourceModeEnum mode;
        float scale;
    };
    const Injected injected[] = {
        { sourceDensity, grid.density, params.densitySourceMode, params.densitySourceScale },
        { sourceTemperature, grid.temperature, params.temperatureSourceMode, params.temperatureSourceScale },
        { grid.hasFire() ? sourceFuel : nullptr, grid.fuel, params.fuelSourceMode, params.fuelSourceScale },
    };
    for (const Injected& f : injected) {
        if (!f.source) {
            continue;
        }
        Fluid2DPush push = gridPush(grid, eFluid2DBoundaryOpen);
        push.flags |= (f.mode == eFluid2DSourceAdd) ? kSourceAdd : ((f.mode == eFluid2DSourceReplace) ? kSourceReplace : 0u);
        push.sourceGain = f.scale * ((f.mode == eFluid2DSourceAdd) ? params.dt : 1.f);
        Bindings b(grid);
        b.field = f.source;
        b.dst = f.field;
        if (collision) {
            push.flags |= kHasCollision;
            b.collision = collision;
        }
        FLUID2D_GPU_TRY(run(ctx, GpuKernelId::fluid2d_inject, b, push, grid.width, grid.height, kForceWork));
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
    return recordFluid2DInjectSources(ctx, grid, sourceDensity, sourceTemperature, nullptr, collision, Fluid2DForceParams());
}

GpuStatus
recordFluid2DApplyCombustion(GpuRecordContext& ctx,
                             const Fluid2DGpuGrid& grid,
                             const Fluid2DForceParams& params,
                             const GpuBuffer* divergence)
{
    if (emptyGrid(grid) || !grid.hasFire()) {
        return {};
    }
    FLUID2D_GPU_TRY(checkGrid(grid));
    Fluid2DPush push = gridPush(grid, params.boundary);
    // The host's exp and division, so the factors are the CPU's to the bit.
    push.flags |= (params.burnRate > 0.f) ? kBurns : 0u;
    push.ignition = params.ignitionTemperature;
    push.burnKeep = std::exp(-params.burnRate * params.dt);
    push.flameKeep = (params.flameLifetime > 0.f) ? std::exp(-params.dt / params.flameLifetime) : 0.f;
    push.heatOutput = params.heatOutput;
    push.smokeOutput = params.smokeOutput;
    push.expansion = params.expansion;
    push.invDt = 1.f / params.dt;
    Bindings b(grid);
    b.field = grid.fuel;
    b.aux = grid.flame;
    if (divergence && (params.expansion != 0.f)) {
        push.flags |= kHasDivergence;
        b.dst = divergence;
    }

    return run(ctx, GpuKernelId::fluid2d_combustion, b, push, grid.width, grid.height, kForceWork);
}

GpuStatus
recordFluid2DApplySourceVelocity(GpuRecordContext& ctx,
                                 const Fluid2DGpuGrid& grid,
                                 const GpuBuffer* velocityX,
                                 const GpuBuffer* velocityY,
                                 const GpuBuffer* weight,
                                 const Fluid2DForceParams& params)
{
    if (emptyGrid(grid) || !velocityX || !velocityY || !weight) {
        return {};
    }
    FLUID2D_GPU_TRY(checkGrid(grid));
    Fluid2DPush push = gridPush(grid, params.boundary);
    Bindings b(grid);
    b.cellsX = velocityX;
    b.cellsY = velocityY;
    b.aux = weight;

    return run(ctx, GpuKernelId::fluid2d_source_velocity, b, push, grid.width + 1, grid.height + 1, kForceWork);
}

GpuStatus
recordFluid2DApplyWind(GpuRecordContext& ctx,
                       const Fluid2DGpuGrid& grid,
                       const Fluid2DForceParams& params)
{
    if (emptyGrid(grid) || !(params.windStrength > 0.f)) {
        return {};
    }
    FLUID2D_GPU_TRY(checkGrid(grid));
    Fluid2DPush push = gridPush(grid, params.boundary);
    push.windX = params.windX;
    push.windY = params.windY;
    push.windKeep = std::exp(-params.windStrength * params.dt);

    return run(ctx, GpuKernelId::fluid2d_wind, Bindings(grid), push, grid.width + 1, grid.height + 1, kForceWork);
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
                            const GpuBuffer* collision,
                            const GpuBuffer* colliderX,
                            const GpuBuffer* colliderY)
{
    if (emptyGrid(grid) || !collision) {
        return {};
    }
    FLUID2D_GPU_TRY(checkGrid(grid));
    Fluid2DPush push = gridPush(grid, eFluid2DBoundaryOpen);
    push.flags |= kHasCollision;
    Bindings b(grid);
    b.collision = collision;
    if (grid.hasFire()) {
        b.field = grid.fuel;
        b.aux = grid.flame;
    }
    if (colliderX && colliderY) {
        push.flags |= kMovingWalls;
        b.cellsX = colliderX;
        b.cellsY = colliderY;
    }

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

namespace {
// Mirrors PressurePush in Kernels/fluid2d_pressure.slang.
struct PressurePush {
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::uint32_t cells = 0;
    std::uint32_t faceX = 0;
    std::uint32_t faceY = 0;
    std::uint32_t invDiagonal = 0;
    std::uint32_t prolongNorm = 0;
    std::int32_t coarseWidth = 0;
    std::int32_t coarseHeight = 0;
    std::uint32_t coarseCells = 0;
    std::uint32_t coarseInvDiagonal = 0;
    std::uint32_t halved = 0;
    float edgeX0 = 1.f;
    float edgeX1 = 1.f;
    float edgeY0 = 1.f;
    float edgeY1 = 1.f;
    std::uint32_t mode = 0;
    std::uint32_t colour = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t groups = 0;
    std::uint32_t members = 0;
    std::uint32_t chunks = 0;
    std::uint32_t regions = 0;
    std::uint32_t chunkCount = 0;
    std::uint32_t regionCount = 0;
    std::int32_t maxCycles = 0;
    float tolerance = 0.f;
    std::uint32_t options = 0;
};
static_assert(sizeof(PressurePush) == 112, "PressurePush must match the kernel's push-constant block");
static_assert(std::is_trivially_copyable_v<PressurePush>);

constexpr std::uint32_t kNoRegion = 0xffffffffu;
constexpr std::uint32_t kGroup = 256;
constexpr std::uint32_t kRow = 65536;
// The side of a finest-level reduction's workgroup.
constexpr std::uint32_t kReduceSide = 16;
constexpr std::uint32_t kHalvedX = 1u;
constexpr std::uint32_t kHalvedY = 2u;

constexpr std::uint32_t kPrepareRhs = 0;
constexpr std::uint32_t kPrepareDivergence = 1;
constexpr std::uint32_t kOptionAddSource = 1u;
constexpr std::uint32_t kOptionKeepWalls = 2u;
constexpr std::uint32_t kSmoothZero = 0;
constexpr std::uint32_t kSmoothFromZero = 1;
constexpr std::uint32_t kSmoothColour = 2;
constexpr std::uint32_t kTargetRhs = 0;
constexpr std::uint32_t kTargetCorrection = 1;
constexpr std::uint32_t kResidualInitial = 0;
constexpr std::uint32_t kResidualRecompute = 1;
constexpr std::uint32_t kResidualFinal = 2;
constexpr std::uint32_t kScalarsInit = 0;
constexpr std::uint32_t kScalarsRz = 1;
constexpr std::uint32_t kScalarsAlpha = 2;
constexpr std::uint32_t kScalarsCheck = 3;
constexpr std::uint32_t kScalarsRecompute = 4;
constexpr std::uint32_t kScalarsFinal = 5;

// The layout of the kernels' state buffer.
constexpr int kStateResidual = 3;
constexpr int kStateCycles = 5;
constexpr int kStateNotConverged = 9;

// The coarsest solve's sweeps over at most 4 x 4 cells, charged as one pass over them.
constexpr std::uint64_t kCoarsestWork = 16u * 65u * 5u;
constexpr std::uint64_t kPressureWork = 5u;

std::uint32_t
divUp(std::uint32_t n,
      std::uint32_t d)
{
    return (n + d - 1) / d;
}

// The threads of a dispatch over n list items, as the kernels' listItem() and listGroup() index them.
std::array<std::uint32_t, 3>
listThreads(std::uint64_t n)
{
    return { (std::uint32_t)std::clamp<std::uint64_t>(n, 1, kRow), (std::uint32_t)std::max<std::uint64_t>((n + kRow - 1) / kRow, 1), 1 };
}

GpuStatus
invalidPressure(const char* what)
{
    return { VK_ERROR_INITIALIZATION_FAILED, std::string("Fluid2D GPU: ") + what };
}

// A scratch buffer holding bytes, through updates of at most the 64 KiB vkCmdUpdateBuffer takes.
GpuStatus
uploadScratch(GpuRecordContext& ctx,
              std::span<const std::byte> bytes,
              GpuBuffer*& out)
{
    FLUID2D_GPU_TRY(ctx.scratch(std::max<VkDeviceSize>(bytes.size(), sizeof(float)), out));
    const std::size_t chunk = 65536;
    for (std::size_t offset = 0; offset < bytes.size(); offset += chunk) {
        FLUID2D_GPU_TRY(ctx.updateBuffer(*out, offset, bytes.subspan(offset, std::min(chunk, bytes.size() - offset))));
    }

    return {};
}

void
append(std::vector<float>& to,
       const std::vector<float>& from,
       std::size_t count)
{
    if (from.size() == count) {
        to.insert(to.end(), from.begin(), from.end());
    } else {
        to.insert(to.end(), count, 0.f);
    }
}

// The state of a solve with nothing to solve: all zeros reads as converged after no cycles.
GpuStatus
clearState(GpuRecordContext& ctx,
           const GpuBuffer& state)
{
    return ctx.fillBuffer(state, kFluid2DGpuPressureStateFloats * sizeof(float), 0u);
}

// Records one pressure solve, from source or, without one, from the grid's divergence, and
// subtracts the gradient from the grid's velocity when there is a grid.
class PressureRecorder {
public:
    PressureRecorder(GpuRecordContext& ctx,
                     const Fluid2DGpuPressureHierarchy& hierarchy,
                     const GpuBuffer& pressure,
                     const GpuBuffer& state,
                     const Fluid2DPressureParams& params)
        : _ctx(ctx)
        , _pack(*hierarchy.pack)
        , _params(params)
    {
        _b.coefficients = hierarchy.coefficients;
        _b.labels = hierarchy.labels;
        _b.pressure = &pressure;
        _b.state = &state;
        _b.correction = hierarchy.coefficients;
        _b.levelRhs = hierarchy.coefficients;
        _b.levelResidual = hierarchy.coefficients;
        _b.rhs = hierarchy.coefficients;
        _b.direction = hierarchy.coefficients;
        _b.product = hierarchy.coefficients;
        _b.partials = hierarchy.coefficients;
        _b.source = hierarchy.coefficients;
        _b.u = hierarchy.coefficients;
        _b.v = hierarchy.coefficients;
    }

    GpuStatus solve(const GpuBuffer* source,
                    const Fluid2DGpuGrid* grid,
                    const Fluid2DGpuProjectionSources& sources = Fluid2DGpuProjectionSources())
    {
        _options = (sources.divergence ? kOptionAddSource : 0u) | (sources.keepWallFaces ? kOptionKeepWalls : 0u);
        if (sources.divergence) {
            _b.source = sources.divergence;
        }
        const Fluid2DGpuPressureLevel& fine = _pack.levels.front();
        const std::uint32_t n = (std::uint32_t)fine.width * (std::uint32_t)fine.height;
        _groupsX = divUp((std::uint32_t)fine.width, kReduceSide);
        _groups = _groupsX * divUp((std::uint32_t)fine.height, kReduceSide);
        GpuBuffer* buffers[7] = {};
        FLUID2D_GPU_TRY(scratchFloats(_pack.totalCells, buffers[0]));
        FLUID2D_GPU_TRY(scratchFloats(_pack.totalCells, buffers[1]));
        FLUID2D_GPU_TRY(scratchFloats(_pack.totalCells, buffers[2]));
        FLUID2D_GPU_TRY(scratchFloats(n, buffers[3]));
        FLUID2D_GPU_TRY(scratchFloats(n, buffers[4]));
        FLUID2D_GPU_TRY(scratchFloats(n, buffers[5]));
        FLUID2D_GPU_TRY(scratchFloats(std::max<std::uint32_t>(_groups, _pack.chunkCount + _pack.regionCount), buffers[6]));
        _b.correction = buffers[0];
        _b.levelRhs = buffers[1];
        _b.levelResidual = buffers[2];
        _b.rhs = buffers[3];
        _b.direction = buffers[4];
        _b.product = buffers[5];
        _b.partials = buffers[6];
        if (source) {
            _b.source = source;
        }
        if (grid) {
            _b.u = grid->u;
            _b.v = grid->v;
        }
        FLUID2D_GPU_TRY(_ctx.fillBuffer(*_b.direction, (VkDeviceSize)n * sizeof(float), 0u));
        // The right-hand side's mean removal runs before kScalarsInit sets the stop flag, and its
        // kernels return at entry on a stop flag left in the state by an earlier solve.
        FLUID2D_GPU_TRY(clearState(_ctx, *_b.state));

        PressurePush p = levelPush(0);
        p.mode = source ? kPrepareRhs : kPrepareDivergence;
        FLUID2D_GPU_TRY(run(GpuKernelId::fluid2d_pressure_prepare, p, cellThreads(fine), n * kPressureWork));
        FLUID2D_GPU_TRY(removeMeans(kTargetRhs));
        FLUID2D_GPU_TRY(reduce(GpuKernelId::fluid2d_pressure_residual, kResidualInitial));
        FLUID2D_GPU_TRY(scalars(kScalarsInit));
        for (int cycle = 0; cycle < _params.maxVCycles; ++cycle) {
            FLUID2D_GPU_TRY(vCycle(0));
            FLUID2D_GPU_TRY(removeMeans(kTargetCorrection));
            FLUID2D_GPU_TRY(reduce(GpuKernelId::fluid2d_pressure_dot, 0));
            FLUID2D_GPU_TRY(scalars(kScalarsRz));
            FLUID2D_GPU_TRY(run(GpuKernelId::fluid2d_pressure_direction, levelPush(0), cellThreads(fine), n * kPressureWork));
            FLUID2D_GPU_TRY(reduce(GpuKernelId::fluid2d_pressure_apply, 0));
            FLUID2D_GPU_TRY(scalars(kScalarsAlpha));
            FLUID2D_GPU_TRY(reduce(GpuKernelId::fluid2d_pressure_step, 0));
            FLUID2D_GPU_TRY(scalars(kScalarsCheck));
            FLUID2D_GPU_TRY(reduce(GpuKernelId::fluid2d_pressure_residual, kResidualRecompute));
            FLUID2D_GPU_TRY(scalars(kScalarsRecompute));
        }
        FLUID2D_GPU_TRY(reduce(GpuKernelId::fluid2d_pressure_residual, kResidualFinal));
        FLUID2D_GPU_TRY(scalars(kScalarsFinal));
        if (!grid) {
            return {};
        }

        return run(GpuKernelId::fluid2d_pressure_project,
                   levelPush(0),
                   { (std::uint32_t)fine.width + 1, (std::uint32_t)fine.height + 1, 1 },
                   (std::uint64_t)(fine.width + 1) * (std::uint64_t)(fine.height + 1) * kPressureWork);
    }

private:
    struct PressureBindings {
        const GpuBuffer* coefficients;
        const GpuBuffer* labels;
        const GpuBuffer* correction;
        const GpuBuffer* levelRhs;
        const GpuBuffer* levelResidual;
        const GpuBuffer* pressure;
        const GpuBuffer* rhs;
        const GpuBuffer* direction;
        const GpuBuffer* product;
        const GpuBuffer* partials;
        const GpuBuffer* state;
        const GpuBuffer* source;
        const GpuBuffer* u;
        const GpuBuffer* v;
    };

    GpuStatus scratchFloats(std::uint64_t floats,
                            GpuBuffer*& out)
    {
        return _ctx.scratch(std::max<std::uint64_t>(floats, 1) * sizeof(float), out);
    }

    static std::array<std::uint32_t, 3> cellThreads(const Fluid2DGpuPressureLevel& level)
    {
        return { (std::uint32_t)level.width, (std::uint32_t)level.height, 1 };
    }

    PressurePush levelPush(std::size_t l) const
    {
        const Fluid2DGpuPressureLevel& level = _pack.levels[l];
        PressurePush p;
        p.width = level.width;
        p.height = level.height;
        p.cells = level.cells;
        p.faceX = level.faceX;
        p.faceY = level.faceY;
        p.invDiagonal = level.invDiagonal;
        p.prolongNorm = level.prolongNorm;
        if (l + 1 < _pack.levels.size()) {
            const Fluid2DGpuPressureLevel& coarse = _pack.levels[l + 1];
            p.coarseWidth = coarse.width;
            p.coarseHeight = coarse.height;
            p.coarseCells = coarse.cells;
            p.coarseInvDiagonal = coarse.invDiagonal;
            p.halved = (coarse.halvedX ? kHalvedX : 0u) | (coarse.halvedY ? kHalvedY : 0u);
            p.edgeX0 = coarse.edgeTapX[0];
            p.edgeX1 = coarse.edgeTapX[1];
            p.edgeY0 = coarse.edgeTapY[0];
            p.edgeY1 = coarse.edgeTapY[1];
        }
        p.groupsX = _groupsX;
        p.groups = _groups;
        p.members = _pack.members;
        p.chunks = _pack.chunks;
        p.regions = _pack.regions;
        p.chunkCount = _pack.chunkCount;
        p.regionCount = _pack.regionCount;
        p.maxCycles = std::max(0, _params.maxVCycles);
        p.tolerance = _params.tolerance;
        p.options = _options;

        return p;
    }

    GpuStatus run(GpuKernelId kernel,
                  const PressurePush& push,
                  std::array<std::uint32_t, 3> threads,
                  std::uint64_t work)
    {
        FLUID2D_GPU_TRY(_ctx.dispatch(kernel,
                                      { _b.coefficients, _b.labels, _b.correction, _b.levelRhs, _b.levelResidual, _b.pressure, _b.rhs,
                                        _b.direction, _b.product, _b.partials, _b.state, _b.source, _b.u, _b.v },
                                      push,
                                      threads));
        _ctx.computeBarrier();

        return _ctx.chargeWork(std::max<std::uint64_t>(work, 1));
    }

    // A finest-level kernel that leaves one partial per 16 x 16 workgroup.
    GpuStatus reduce(GpuKernelId kernel,
                     std::uint32_t mode)
    {
        const Fluid2DGpuPressureLevel& fine = _pack.levels.front();
        PressurePush p = levelPush(0);
        p.mode = mode;

        return run(kernel, p, cellThreads(fine), (std::uint64_t)fine.width * (std::uint64_t)fine.height * kPressureWork);
    }

    GpuStatus scalars(std::uint32_t mode)
    {
        PressurePush p = levelPush(0);
        p.mode = mode;

        return run(GpuKernelId::fluid2d_pressure_scalars, p, { kGroup, 1, 1 }, _groups);
    }

    GpuStatus removeMeans(std::uint32_t target)
    {
        if (_pack.regionCount == 0) {
            return {};
        }
        const Fluid2DGpuPressureLevel& fine = _pack.levels.front();
        PressurePush p = levelPush(0);
        p.mode = target;
        FLUID2D_GPU_TRY(run(GpuKernelId::fluid2d_pressure_region_sum, p, listThreads((std::uint64_t)_pack.chunkCount * kGroup), (std::uint64_t)_pack.chunkCount * kGroup));
        FLUID2D_GPU_TRY(run(GpuKernelId::fluid2d_pressure_region_mean, p, listThreads((std::uint64_t)_pack.regionCount * kGroup), _pack.chunkCount));

        return run(GpuKernelId::fluid2d_pressure_region_subtract, p, cellThreads(fine), (std::uint64_t)fine.width * (std::uint64_t)fine.height);
    }

    GpuStatus smooth(std::size_t l,
                     std::uint32_t mode,
                     std::uint32_t colour)
    {
        const Fluid2DGpuPressureLevel& level = _pack.levels[l];
        PressurePush p = levelPush(l);
        p.mode = mode;
        p.colour = colour;

        return run(GpuKernelId::fluid2d_pressure_smooth, p, cellThreads(level), (std::uint64_t)level.width * (std::uint64_t)level.height * kPressureWork);
    }

    // As the CPU's vCycle(): pre-smoothing pairs red then black, the first half-sweep starting from
    // zero; the coarser level's correction; post-smoothing pairs black then red.
    GpuStatus vCycle(std::size_t l)
    {
        const Fluid2DGpuPressureLevel& level = _pack.levels[l];
        const std::uint64_t cells = (std::uint64_t)level.width * (std::uint64_t)level.height;
        if (l + 1 == _pack.levels.size()) {
            if (!level.active) {
                return smooth(l, kSmoothZero, 0);
            }

            return run(GpuKernelId::fluid2d_pressure_coarsest, levelPush(l), { 1, 1, 1 }, kCoarsestWork);
        }
        const int pre = std::max(0, _params.preSmoothing);
        FLUID2D_GPU_TRY(smooth(l, (pre > 0) ? kSmoothFromZero : kSmoothZero, 0));
        for (int half = 1; half < 2 * pre; ++half) {
            FLUID2D_GPU_TRY(smooth(l, kSmoothColour, (std::uint32_t)(half & 1)));
        }
        const Fluid2DGpuPressureLevel& coarse = _pack.levels[l + 1];
        FLUID2D_GPU_TRY(run(GpuKernelId::fluid2d_pressure_level_residual, levelPush(l), cellThreads(level), cells * kPressureWork));
        FLUID2D_GPU_TRY(run(GpuKernelId::fluid2d_pressure_restrict,
                            levelPush(l),
                            cellThreads(coarse),
                            (std::uint64_t)coarse.width * (std::uint64_t)coarse.height * 16u));
        FLUID2D_GPU_TRY(vCycle(l + 1));
        FLUID2D_GPU_TRY(run(GpuKernelId::fluid2d_pressure_prolong, levelPush(l), cellThreads(level), cells * kPressureWork));
        const int post = std::max(0, _params.postSmoothing);
        for (int half = 0; half < 2 * post; ++half) {
            FLUID2D_GPU_TRY(smooth(l, kSmoothColour, (std::uint32_t)(1 - (half & 1))));
        }

        return {};
    }

    GpuRecordContext& _ctx;
    const Fluid2DGpuPressurePack& _pack;
    const Fluid2DPressureParams& _params;
    PressureBindings _b {};
    std::uint32_t _groupsX = 0;
    std::uint32_t _groups = 0;
    std::uint32_t _options = 0;
};

GpuStatus
checkHierarchy(const Fluid2DGpuPressureHierarchy& hierarchy)
{
    if (!hierarchy.pack) {
        return invalidPressure("the pressure hierarchy is missing");
    }
    if (!hierarchy.pack->levels.empty() && (!hierarchy.coefficients || !hierarchy.labels)) {
        return invalidPressure("the pressure hierarchy is not uploaded");
    }

    return {};
}

} // anonymous namespace

bool
fluid2DPackPressureHierarchy(const Fluid2DPressureHierarchy& hierarchy,
                             Fluid2DGpuPressurePack* pack)
{
    *pack = Fluid2DGpuPressurePack();
    if (hierarchy.levels.empty()) {
        return true;
    }
    std::uint64_t coefficients = 0;
    std::uint64_t cells = 0;
    for (const Fluid2DPressureLevel& level : hierarchy.levels) {
        const std::uint64_t w = (std::uint64_t)level.width;
        const std::uint64_t h = (std::uint64_t)level.height;
        coefficients += (w + 1) * h + w * (h + 1) + 2 * w * h;
        cells += w * h;
    }
    const std::uint64_t fineCells = (std::uint64_t)hierarchy.levels.front().width * (std::uint64_t)hierarchy.levels.front().height;
    // Each cell is a member and a label at most, and each chunk and region holds at least one.
    if ((coefficients > UINT32_MAX) || (cells > UINT32_MAX / 4) || (fineCells * 8 > UINT32_MAX)) {
        return false;
    }

    pack->coefficients.reserve((std::size_t)coefficients);
    for (const Fluid2DPressureLevel& level : hierarchy.levels) {
        const std::size_t n = (std::size_t)level.width * (std::size_t)level.height;
        Fluid2DGpuPressureLevel out;
        out.width = level.width;
        out.height = level.height;
        out.halvedX = level.halvedX;
        out.halvedY = level.halvedY;
        out.edgeTapX[0] = level.edgeTapX[0];
        out.edgeTapX[1] = level.edgeTapX[1];
        out.edgeTapY[0] = level.edgeTapY[0];
        out.edgeTapY[1] = level.edgeTapY[1];
        out.cells = pack->totalCells;
        out.faceX = (std::uint32_t)pack->coefficients.size();
        append(pack->coefficients, level.faceX, (std::size_t)(level.width + 1) * (std::size_t)level.height);
        out.faceY = (std::uint32_t)pack->coefficients.size();
        append(pack->coefficients, level.faceY, (std::size_t)level.width * (std::size_t)(level.height + 1));
        out.invDiagonal = (std::uint32_t)pack->coefficients.size();
        append(pack->coefficients, level.invDiagonal, n);
        out.prolongNorm = (std::uint32_t)pack->coefficients.size();
        append(pack->coefficients, level.prolongNorm, n);
        out.active = std::any_of(level.invDiagonal.begin(), level.invDiagonal.end(), [](float d) { return d > 0.f; });
        pack->totalCells += (std::uint32_t)n;
        pack->levels.push_back(out);
    }

    const std::size_t n = (std::size_t)fineCells;
    const int regions = (hierarchy.component.size() == n) ? hierarchy.singularComponents : 0;
    std::vector<std::uint32_t>& labels = pack->labels;
    labels.assign(n, kNoRegion);
    if (regions <= 0) {
        return true;
    }
    std::vector<std::uint32_t> first((std::size_t)regions + 1, 0);
    for (int c = 0; c < regions; ++c) {
        first[(std::size_t)c + 1] = first[(std::size_t)c] + (std::uint32_t)hierarchy.componentCells[(std::size_t)c];
    }
    pack->members = (std::uint32_t)n;
    labels.resize(n + first.back(), 0u);
    std::vector<std::uint32_t> next(first.begin(), first.end() - 1);
    for (std::size_t k = 0; k < n; ++k) {
        const int c = hierarchy.component[k];
        if (c >= 0) {
            labels[k] = (std::uint32_t)c;
            labels[pack->members + next[(std::size_t)c]++] = (std::uint32_t)k;
        }
    }
    pack->chunks = (std::uint32_t)labels.size();
    std::vector<std::uint32_t> regionWords;
    for (int c = 0; c < regions; ++c) {
        const std::uint32_t count = first[(std::size_t)c + 1] - first[(std::size_t)c];
        const std::uint32_t chunks = divUp(count, kGroup);
        regionWords.push_back(pack->chunkCount);
        regionWords.push_back(chunks);
        regionWords.push_back(count);
        for (std::uint32_t chunk = 0; chunk < chunks; ++chunk) {
            labels.push_back(first[(std::size_t)c] + chunk * kGroup);
            labels.push_back(std::min(kGroup, count - chunk * kGroup));
        }
        pack->chunkCount += chunks;
    }
    pack->regions = (std::uint32_t)labels.size();
    labels.insert(labels.end(), regionWords.begin(), regionWords.end());
    pack->regionCount = (std::uint32_t)regions;

    return true;
}

GpuStatus
recordFluid2DUploadPressureHierarchy(GpuRecordContext& ctx,
                                     const Fluid2DGpuPressurePack& pack,
                                     Fluid2DGpuPressureHierarchy* out)
{
    *out = Fluid2DGpuPressureHierarchy();
    out->pack = &pack;
    if (pack.levels.empty()) {
        return {};
    }
    GpuBuffer* coefficients = nullptr;
    GpuBuffer* labels = nullptr;
    FLUID2D_GPU_TRY(uploadScratch(ctx, std::as_bytes(std::span<const float>(pack.coefficients)), coefficients));
    FLUID2D_GPU_TRY(uploadScratch(ctx, std::as_bytes(std::span<const std::uint32_t>(pack.labels)), labels));
    out->coefficients = coefficients;
    out->labels = labels;

    return {};
}

GpuStatus
recordFluid2DSolvePressure(GpuRecordContext& ctx,
                           const Fluid2DGpuPressureHierarchy& hierarchy,
                           const GpuBuffer& rhs,
                           const GpuBuffer& pressure,
                           const GpuBuffer& state,
                           const Fluid2DPressureParams& params)
{
    FLUID2D_GPU_TRY(checkHierarchy(hierarchy));
    if (hierarchy.pack->levels.empty()) {
        return clearState(ctx, state);
    }

    return PressureRecorder(ctx, hierarchy, pressure, state, params).solve(&rhs, nullptr);
}

GpuStatus
recordFluid2DProject(GpuRecordContext& ctx,
                     const Fluid2DGpuGrid& grid,
                     const Fluid2DGpuPressureHierarchy& hierarchy,
                     const GpuBuffer& pressure,
                     const GpuBuffer& state,
                     const Fluid2DPressureParams& params,
                     const Fluid2DGpuProjectionSources& sources)
{
    FLUID2D_GPU_TRY(checkHierarchy(hierarchy));
    if (emptyGrid(grid) || hierarchy.pack->levels.empty()) {
        return clearState(ctx, state);
    }
    if (!grid.u || !grid.v) {
        return invalidPressure("a grid buffer is missing");
    }
    const Fluid2DGpuPressureLevel& fine = hierarchy.pack->levels.front();
    if ((fine.width != grid.width) || (fine.height != grid.height)) {
        return invalidPressure("the pressure hierarchy does not match the grid");
    }

    return PressureRecorder(ctx, hierarchy, pressure, state, params).solve(nullptr, &grid, sources);
}

Fluid2DPressureResult
fluid2DGpuPressureResult(const float* state)
{
    Fluid2DPressureResult result;
    result.residual = state[kStateResidual];
    result.vCycles = (int)state[kStateCycles];
    result.converged = (state[kStateNotConverged] == 0.f);

    return result;
}

void
Fluid2DGpu::reset()
{
    _cache = Fluid2DHierarchyCache();
    _pack = Fluid2DGpuPressurePack();
    _pressure.clear();
    _lastPressure = Fluid2DPressureResult();
}

namespace {
Fluid2DGpuStatusEnum
failed(std::string* error,
       const std::string& why)
{
    if (error) {
        *error = why;
    }

    return eFluid2DGpuFailed;
}

// A failed or aborted device call as the step reports it.
Fluid2DGpuStatusEnum
outcome(gpu::GpuRuntime& runtime,
        const GpuStatus& status,
        const char* what,
        std::string* error)
{
    if (status.aborted || (status.result == VK_INCOMPLETE)) {
        return eFluid2DGpuCancelled;
    }
    (void)runtime.note(status);

    return failed(error, std::string("the GPU fluid step failed at ") + what + (status.message.empty() ? std::string() : ": " + status.message));
}

// A host range the device only reads; the transfer API takes a mutable pointer.
gpu::HostRange
readRange(const float* data,
          std::size_t floats)
{
    return gpu::HostRange { const_cast<float*>(data), (VkDeviceSize)(floats * sizeof(float)) };
}
} // anonymous namespace

Fluid2DGpuStatusEnum
Fluid2DGpu::step(gpu::GpuRuntime& runtime,
                 Fluid2DGrid* state,
                 const Fluid2DInputs& inputs,
                 const Fluid2DParams& params,
                 float dt,
                 const std::function<bool()>& abort,
                 std::string* error)
{
    if ((state->width <= 0) || (state->height <= 0)) {
        return eFluid2DGpuDone;
    }
    if (inputs.any() && ((inputs.width != state->width) || (inputs.height != state->height))) {
        return failed(error, "the fluid inputs differ in size from the grid");
    }
    if (abort && abort()) {
        return eFluid2DGpuCancelled;
    }
    if (runtime.isLost()) {
        return failed(error, "the GPU device is lost");
    }

    const int width = state->width;
    const int height = state->height;
    RenderCancellation cancel([&abort]() { return abort && abort(); });
    const Fluid2DHierarchyStatusEnum hierarchyStatus = fluid2DEnsureHierarchy(&_cache, width, height, params.boundary, inputs.collision, cancel);
    if (hierarchyStatus == eFluid2DHierarchyCancelled) {
        return eFluid2DGpuCancelled;
    }
    if (hierarchyStatus == eFluid2DHierarchyRebuilt) {
        _pressure.assign(state->cellCount(), 0.f);
        if (!fluid2DPackPressureHierarchy(_cache.hierarchy, &_pack)) {
            _cache.valid = false;

            return failed(error, "the pressure hierarchy exceeds the GPU kernels' indexing");
        }
    }

    std::vector<gpu::GpuBufferHandle> held;
    GpuStatus status;
    const auto acquire = [&](std::size_t floats) -> GpuBuffer* {
        gpu::GpuBufferHandle handle;
        status = runtime.acquire((VkDeviceSize)(std::max<std::size_t>(floats, 1) * sizeof(float)), handle);
        if (!status || !handle) {
            return nullptr;
        }
        held.push_back(handle);

        return &handle.buffer();
    };
    std::vector<gpu::TimelineValue> uploads;
    const auto upload = [&](const float* data,
                            std::size_t floats) -> GpuBuffer* {
        GpuBuffer* const buffer = acquire(floats);
        if (!buffer) {
            return nullptr;
        }
        gpu::TimelineValue done;
        status = runtime.upload(readRange(data, floats), *buffer, 0, done);
        if (!status) {
            return nullptr;
        }
        uploads.push_back(done);

        return buffer;
    };

    const std::size_t cells = state->cellCount();
    Fluid2DGpuGrid grids[2];
    for (Fluid2DGpuGrid& g : grids) {
        g.width = width;
        g.height = height;
    }
    grids[0].density = upload(state->density.data(), cells);
    grids[0].temperature = grids[0].density ? upload(state->temperature.data(), cells) : nullptr;
    grids[0].u = grids[0].temperature ? upload(state->u.data(), state->uCount()) : nullptr;
    grids[0].v = grids[0].u ? upload(state->v.data(), state->vCount()) : nullptr;
    grids[1].density = grids[0].v ? acquire(cells) : nullptr;
    grids[1].temperature = grids[1].density ? acquire(cells) : nullptr;
    grids[1].u = grids[1].temperature ? acquire(state->uCount()) : nullptr;
    grids[1].v = grids[1].u ? acquire(state->vCount()) : nullptr;
    // Without fuel to burn or flame to fade the fire fields stay zero, so they are neither sent,
    // carried nor read back.
    const auto anyAbove = [](const std::vector<float>& field) {
        return std::any_of(field.begin(), field.end(), [](float x) { return x > 0.f; });
    };
    const bool fire = inputs.sourceFuel || anyAbove(state->fuel) || anyAbove(state->flame);
    bool fireUp = !fire;
    if (fire && grids[1].v) {
        grids[0].fuel = upload(state->fuel.data(), cells);
        grids[0].flame = grids[0].fuel ? upload(state->flame.data(), cells) : nullptr;
        grids[1].fuel = grids[0].flame ? acquire(cells) : nullptr;
        grids[1].flame = grids[1].fuel ? acquire(cells) : nullptr;
        fireUp = grids[1].flame != nullptr;
    }
    const bool moving = inputs.movingColliders();
    const GpuBuffer* sourceDensity = nullptr;
    const GpuBuffer* sourceTemperature = nullptr;
    const GpuBuffer* sourceFuel = nullptr;
    const GpuBuffer* sourceVelocityX = nullptr;
    const GpuBuffer* sourceVelocityY = nullptr;
    const GpuBuffer* sourceWeight = nullptr;
    const GpuBuffer* velocityX = nullptr;
    const GpuBuffer* velocityY = nullptr;
    const GpuBuffer* forceX = nullptr;
    const GpuBuffer* forceY = nullptr;
    const GpuBuffer* collision = nullptr;
    const GpuBuffer* colliderX = nullptr;
    const GpuBuffer* colliderY = nullptr;
    const GpuBuffer* divergence = nullptr;
    GpuBuffer* pressure = nullptr;
    GpuBuffer* pressureState = nullptr;
    if (grids[1].v && fireUp) {
        const bool velocity = inputs.velocityX && inputs.velocityY;
        const bool sourceVelocity = inputs.sourceVelocityX && inputs.sourceVelocityY && inputs.sourceWeight;
        const bool force = inputs.forceX && inputs.forceY;
        const bool expands = fire && (params.expansion != 0.f);
        const bool inputsUp = (!inputs.sourceDensity || (sourceDensity = upload(inputs.sourceDensity, cells)))
            && (!inputs.sourceTemperature || (sourceTemperature = upload(inputs.sourceTemperature, cells)))
            && (!inputs.sourceFuel || (sourceFuel = upload(inputs.sourceFuel, cells)))
            && (!sourceVelocity
                || ((sourceVelocityX = upload(inputs.sourceVelocityX, cells)) && (sourceVelocityY = upload(inputs.sourceVelocityY, cells))
                    && (sourceWeight = upload(inputs.sourceWeight, cells))))
            && (!velocity || ((velocityX = upload(inputs.velocityX, cells)) && (velocityY = upload(inputs.velocityY, cells))))
            && (!force || ((forceX = upload(inputs.forceX, cells)) && (forceY = upload(inputs.forceY, cells))))
            && (!inputs.collision || (collision = upload(inputs.collision, cells)))
            && (!moving || ((colliderX = upload(inputs.colliderX, cells)) && (colliderY = upload(inputs.colliderY, cells))))
            && (!expands || (divergence = acquire(cells)));
        if (inputsUp) {
            pressure = upload(_pressure.data(), cells);
            pressureState = pressure ? acquire(kFluid2DGpuPressureStateFloats) : nullptr;
        }
    }
    // The transfers read host memory the caller owns, so none is left running past a return.
    GpuStatus transferred;
    for (const gpu::TimelineValue& done : uploads) {
        if (const GpuStatus waited = runtime.wait(done); !waited && transferred) {
            transferred = waited;
        }
    }
    if (!pressureState) {
        return outcome(runtime, status, "allocating the grid", error);
    }
    if (!transferred) {
        return outcome(runtime, transferred, "uploading the grid", error);
    }

    std::unique_ptr<GpuRecordContext> ctx;
    if (status = runtime.newRecordContext(ctx); !status || !ctx) {
        return outcome(runtime, status, "creating the recording", error);
    }
    ctx->setAbortCheck(abort);

    const int substeps = std::max(1, params.substeps);
    const float subDt = dt / (float)substeps;
    const Fluid2DPressureParams pressureParams = params.pressureParams();
    const Fluid2DAdvectParams advectParams = params.advectParams(subDt);
    Fluid2DGpuPressureHierarchy hierarchy;
    if (status = recordFluid2DUploadPressureHierarchy(*ctx, _pack, &hierarchy); !status) {
        return outcome(runtime, status, "uploading the pressure hierarchy", error);
    }
    int live = 0;
    for (int s = 0; s < substeps; ++s) {
        const Fluid2DForceParams force = params.forceParams(subDt, params.turbulenceTime + subDt * (float)s);
        const Fluid2DGpuGrid& grid = grids[live];
        const GpuStatus recorded = [&]() {
            FLUID2D_GPU_TRY(recordFluid2DInjectSources(*ctx, grid, sourceDensity, sourceTemperature, sourceFuel, collision, force));
            FLUID2D_GPU_TRY(recordFluid2DApplyCombustion(*ctx, grid, force, divergence));
            FLUID2D_GPU_TRY(recordFluid2DApplySourceVelocity(*ctx, grid, sourceVelocityX, sourceVelocityY, sourceWeight, force));
            FLUID2D_GPU_TRY(recordFluid2DApplyVelocityInput(*ctx, grid, velocityX, velocityY, force));
            FLUID2D_GPU_TRY(recordFluid2DApplyVelocityInput(*ctx, grid, forceX, forceY, params.forceInputParams(force)));
            FLUID2D_GPU_TRY(recordFluid2DApplyCollision(*ctx, grid, collision, colliderX, colliderY));
            FLUID2D_GPU_TRY(recordFluid2DApplyBuoyancy(*ctx, grid, force));
            FLUID2D_GPU_TRY(recordFluid2DApplyVorticityConfinement(*ctx, grid, force));
            for (int band = 0; band < Fluid2DParams::kTurbulenceBands; ++band) {
                FLUID2D_GPU_TRY(recordFluid2DApplyTurbulence(*ctx, grid, params.turbulenceBand(force, band)));
            }
            FLUID2D_GPU_TRY(recordFluid2DApplyWind(*ctx, grid, force));
            FLUID2D_GPU_TRY(recordFluid2DApplyDissipation(*ctx, grid, force));
            if (moving) {
                FLUID2D_GPU_TRY(recordFluid2DApplyCollision(*ctx, grid, collision, colliderX, colliderY));
            }
            Fluid2DGpuProjectionSources sources;
            sources.divergence = divergence;
            sources.keepWallFaces = moving;
            FLUID2D_GPU_TRY(recordFluid2DProject(*ctx, grid, hierarchy, *pressure, *pressureState, pressureParams, sources));
            FLUID2D_GPU_TRY(recordFluid2DAdvect(*ctx, grid, grids[1 - live], advectParams));

            return recordFluid2DApplyCollision(*ctx, grids[1 - live], collision, colliderX, colliderY);
        }();
        if (!recorded) {
            return outcome(runtime, recorded, "recording a substep", error);
        }
        live = 1 - live;
    }
    if (status = ctx->submitAndWait(30'000'000'000ull, abort); !status) {
        return outcome(runtime, status, "running the substeps", error);
    }

    Fluid2DGrid work(width, height);
    std::vector<float> pressureOut(cells, 0.f);
    float stateOut[kFluid2DGpuPressureStateFloats] = {};
    const Fluid2DGpuGrid& result = grids[live];
    struct Readback {
        const GpuBuffer* buffer;
        float* data;
        std::size_t floats;
    };
    std::vector<Readback> readbacks = {
        { result.density, work.density.data(), cells },
        { result.temperature, work.temperature.data(), cells },
        { result.u, work.u.data(), work.uCount() },
        { result.v, work.v.data(), work.vCount() },
        { pressure, pressureOut.data(), cells },
        { pressureState, stateOut, (std::size_t)kFluid2DGpuPressureStateFloats },
    };
    if (result.hasFire()) {
        readbacks.push_back({ result.fuel, work.fuel.data(), cells });
        readbacks.push_back({ result.flame, work.flame.data(), cells });
    }
    std::vector<gpu::TimelineValue> downloads;
    for (const Readback& r : readbacks) {
        gpu::TimelineValue done;
        status = runtime.download(const_cast<GpuBuffer&>(*r.buffer), 0, gpu::HostRange { r.data, (VkDeviceSize)(r.floats * sizeof(float)) }, done);
        if (!status) {
            break;
        }
        downloads.push_back(done);
    }
    for (const gpu::TimelineValue& done : downloads) {
        if (const GpuStatus waited = runtime.wait(done); !waited && status) {
            status = waited;
        }
    }
    if (!status) {
        return outcome(runtime, status, "reading back the grid", error);
    }

    *state = std::move(work);
    _pressure = std::move(pressureOut);
    _lastPressure = fluid2DGpuPressureResult(stateOut);

    return eFluid2DGpuDone;
}

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU
