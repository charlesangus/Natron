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

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Tests/Native/NativeGpuParity.h"

#include "Engine/Nodes/Fluid/Fluid2DAdvect.h"
#include "Engine/Nodes/Fluid/Fluid2DForces.h"
#include "Engine/Nodes/Fluid/Fluid2DGrid.h"
#include "Engine/Nodes/Fluid/Fluid2DPressure.h"
#include "Engine/Nodes/Fluid/Fluid2DSolver.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Nodes/Fluid/Fluid2DGpu.h"
#endif

NATRON_NAMESPACE_USING

#ifdef NATRON_HAVE_GPU

namespace {

const int kThreads = 4;
const double kRelativeTolerance = 1e-4;
// What an output buffer holds before a run, so a value the device never writes shows up.
const float kUnwritten = 1e30f;

RenderCancellation&
neverCancel()
{
    static RenderCancellation cancel([]() { return false; });

    return cancel;
}

struct Size {
    int width;
    int height;
};

// A single cell, a single row and column, and sizes that leave partial 8 x 8 workgroups.
const Size kSizes[] = {
    { 1, 1 },
    { 1, 6 },
    { 9, 1 },
    { 7, 5 },
    { 13, 9 },
    { 40, 33 },
};

const Fluid2DBoundaryEnum kBoundaries[] = {
    eFluid2DBoundaryOpen,
    eFluid2DBoundaryClosed,
    eFluid2DBoundaryPadded,
};

const char*
boundaryName(Fluid2DBoundaryEnum boundary)
{
    switch (boundary) {
    case eFluid2DBoundaryOpen:
        return "open";
    case eFluid2DBoundaryClosed:
        return "closed";
    case eFluid2DBoundaryPadded:
        return "padded";
    }

    return "";
}

std::vector<float>
randomField(std::size_t count,
            float lo,
            float hi,
            std::mt19937& rng)
{
    std::uniform_real_distribution<float> dist(lo, hi);
    std::vector<float> out(count);
    for (float& value : out) {
        value = dist(rng);
    }

    return out;
}

// Velocities of a few cells per unit time, so traces cross cells and leave the domain.
Fluid2DGrid
randomGrid(const Size& size,
           unsigned seed)
{
    std::mt19937 rng(seed);
    Fluid2DGrid grid(size.width, size.height);
    grid.density = randomField(grid.cellCount(), 0.f, 1.f, rng);
    grid.temperature = randomField(grid.cellCount(), 0.f, 2.f, rng);
    grid.u = randomField(grid.uCount(), -3.f, 3.f, rng);
    grid.v = randomField(grid.vCount(), -3.f, 3.f, rng);
    grid.fuel = randomField(grid.cellCount(), 0.f, 1.f, rng);
    grid.flame = randomField(grid.cellCount(), 0.f, 2.f, rng);

    return grid;
}

Fluid2DForceParams
forceParams(Fluid2DBoundaryEnum boundary)
{
    Fluid2DForceParams p;
    p.boundary = boundary;
    p.dt = 0.7f;
    p.velocityScale = 1.3f;
    p.buoyancy = 0.9f;
    p.densityWeight = 0.4f;
    p.dissipation = 0.3f;
    p.cooling = 0.8f;
    p.vorticity = 2.5f;
    p.turbulence = 3.f;
    p.turbulenceScale = 6.f;
    p.turbulenceSeed = 77u;
    p.turbulenceTime = 0.25f;

    return p;
}

bool
transfer(gpu::GpuRuntime& runtime,
         gpu::GpuBuffer& buffer,
         std::vector<float>& data,
         bool toDevice)
{
    gpu::TimelineValue done;
    const gpu::HostRange range { data.data(), data.size() * sizeof(float) };
    gpu::GpuStatus s = toDevice ? runtime.upload(range, buffer, 0, done) : runtime.download(buffer, 0, range, done);
    if (s) {
        s = runtime.wait(done);
    }
    EXPECT_TRUE(bool(s)) << s.message;

    return bool(s);
}

// The buffers of one run, each in a slot of its own, and its recording.
class DeviceRun {
public:
    explicit DeviceRun(GpuParityRuntime& runtime)
        : _runtime(runtime)
    {
    }

    // A device buffer holding data; null after a failed expectation.
    gpu::GpuBuffer* upload(const std::vector<float>& data)
    {
        gpu::GpuBuffer* buffer = _runtime.buffer(_nextSlot++, std::max<std::size_t>(data.size(), 1));
        if (!buffer) {
            return nullptr;
        }
        std::vector<float> copy = data;
        if (copy.empty()) {
            copy.push_back(kUnwritten);
        }

        return transfer(_runtime.runtime(), *buffer, copy, true) ? buffer : nullptr;
    }

    bool uploadGrid(const Fluid2DGrid& grid,
                    Fluid2DGpuGrid* out)
    {
        _width = grid.width;
        _height = grid.height;
        _density = upload(grid.density);
        _temperature = upload(grid.temperature);
        _u = upload(grid.u);
        _v = upload(grid.v);
        _fuel = upload(grid.fuel);
        _flame = upload(grid.flame);
        out->width = grid.width;
        out->height = grid.height;
        out->density = _density;
        out->temperature = _temperature;
        out->u = _u;
        out->v = _v;
        out->fuel = _fuel;
        out->flame = _flame;

        return _density && _temperature && _u && _v && _fuel && _flame;
    }

    // Records body into a new context, submits it and waits.
    bool record(const std::function<gpu::GpuStatus(gpu::GpuRecordContext&)>& body)
    {
        std::unique_ptr<gpu::GpuRecordContext> context;
        const gpu::GpuStatus created = _runtime.runtime().newRecordContext(context);
        EXPECT_TRUE(bool(created)) << created.message;
        if (!created) {
            return false;
        }
        const gpu::GpuStatus recorded = body(*context);
        EXPECT_TRUE(bool(recorded)) << recorded.message;
        if (!recorded) {
            return false;
        }
        const gpu::GpuStatus submitted = context->submitAndWait();
        EXPECT_TRUE(bool(submitted)) << submitted.message;

        return bool(submitted);
    }

    bool download(gpu::GpuBuffer* buffer,
                  std::size_t floats,
                  std::vector<float>& out)
    {
        out.assign(floats, 0.f);

        return buffer && transfer(_runtime.runtime(), *buffer, out, false);
    }

    // The grid of the last uploadGrid().
    bool downloadGrid(Fluid2DGrid* out)
    {
        *out = Fluid2DGrid(_width, _height);

        return download(_density, out->cellCount(), out->density) && download(_temperature, out->cellCount(), out->temperature)
            && download(_u, out->uCount(), out->u) && download(_v, out->vCount(), out->v)
            && download(_fuel, out->cellCount(), out->fuel) && download(_flame, out->cellCount(), out->flame);
    }

private:
    GpuParityRuntime& _runtime;
    int _nextSlot = 0;
    int _width = 0;
    int _height = 0;
    gpu::GpuBuffer* _density = nullptr;
    gpu::GpuBuffer* _temperature = nullptr;
    gpu::GpuBuffer* _u = nullptr;
    gpu::GpuBuffer* _v = nullptr;
    gpu::GpuBuffer* _fuel = nullptr;
    gpu::GpuBuffer* _flame = nullptr;
};

// Each field within kRelativeTolerance of its largest CPU magnitude; a NaN anywhere fails.
void
expectField(const std::vector<float>& want,
            const std::vector<float>& got,
            const std::string& what,
            double relativeTolerance = kRelativeTolerance)
{
    ASSERT_EQ(want.size(), got.size()) << what;
    float largest = 0.f;
    for (float value : want) {
        largest = std::max(largest, std::fabs(value));
    }
    // A floor keeps an all-zero field from demanding exact zeros of a device that flushes denormals.
    const double tolerance = relativeTolerance * std::max(1e-6, (double)largest);
    std::size_t mismatches = 0;
    std::size_t worst = 0;
    double worstError = -1.;
    for (std::size_t k = 0; k < want.size(); ++k) {
        const double error = std::fabs((double)want[k] - (double)got[k]);
        if (!(error <= tolerance)) {
            ++mismatches;
            if (!(error <= worstError)) {
                worstError = error;
                worst = k;
            }
        }
    }
    EXPECT_EQ(0u, mismatches) << what << ": " << mismatches << " of " << want.size() << " values differ beyond " << tolerance
                              << ", worst at " << worst << " (want " << want[worst] << ", got " << got[worst] << ")";
}

void
expectGrid(const Fluid2DGrid& want,
           const Fluid2DGrid& got,
           const std::string& what,
           double relativeTolerance = kRelativeTolerance)
{
    expectField(want.density, got.density, what + " density", relativeTolerance);
    expectField(want.temperature, got.temperature, what + " temperature", relativeTolerance);
    expectField(want.u, got.u, what + " u", relativeTolerance);
    expectField(want.v, got.v, what + " v", relativeTolerance);
    expectField(want.fuel, got.fuel, what + " fuel", relativeTolerance);
    expectField(want.flame, got.flame, what + " flame", relativeTolerance);
}

std::string
caseName(const char* kernel,
         const Size& size,
         Fluid2DBoundaryEnum boundary)
{
    std::ostringstream s;
    s << kernel << " " << size.width << "x" << size.height << " " << boundaryName(boundary);

    return s.str();
}

// The cell-centred inputs the forces take, uploaded beside the grid.
struct Inputs {
    std::vector<float> sourceDensity;
    std::vector<float> sourceTemperature;
    std::vector<float> sourceFuel;
    // Above 1 in places, which the source velocity clamps.
    std::vector<float> sourceWeight;
    std::vector<float> velocityX;
    std::vector<float> velocityY;
    std::vector<float> colliderX;
    std::vector<float> colliderY;
    // About a quarter of the cells solid, and some exactly at the threshold, which is solid.
    std::vector<float> collision;
};

Inputs
randomInputs(const Size& size,
             unsigned seed)
{
    std::mt19937 rng(seed);
    const std::size_t cells = (std::size_t)size.width * (std::size_t)size.height;
    Inputs in;
    in.sourceDensity = randomField(cells, 0.f, 1.5f, rng);
    in.sourceTemperature = randomField(cells, 0.f, 3.f, rng);
    in.velocityX = randomField(cells, -2.f, 2.f, rng);
    in.velocityY = randomField(cells, -2.f, 2.f, rng);
    in.sourceFuel = randomField(cells, 0.f, 1.5f, rng);
    in.sourceWeight = randomField(cells, -0.2f, 1.4f, rng);
    in.colliderX = randomField(cells, -2.f, 2.f, rng);
    in.colliderY = randomField(cells, -2.f, 2.f, rng);
    // Every third source cell empty, where Replace keeps the field.
    for (std::size_t k = 0; k < cells; k += 3) {
        in.sourceDensity[k] = 0.f;
        in.sourceTemperature[k] = 0.f;
        in.sourceFuel[k] = 0.f;
    }
    in.collision = randomField(cells, 0.f, 0.67f, rng);
    for (std::size_t k = 0; k < cells; k += 7) {
        in.collision[k] = kFluid2DSolidThreshold;
    }

    return in;
}

struct DeviceInputs {
    const gpu::GpuBuffer* sourceDensity = nullptr;
    const gpu::GpuBuffer* sourceTemperature = nullptr;
    const gpu::GpuBuffer* sourceFuel = nullptr;
    const gpu::GpuBuffer* sourceWeight = nullptr;
    const gpu::GpuBuffer* velocityX = nullptr;
    const gpu::GpuBuffer* velocityY = nullptr;
    const gpu::GpuBuffer* colliderX = nullptr;
    const gpu::GpuBuffer* colliderY = nullptr;
    const gpu::GpuBuffer* collision = nullptr;
};

using CpuForce = std::function<bool(Fluid2DGrid*, const Inputs&)>;
using GpuForce = std::function<gpu::GpuStatus(gpu::GpuRecordContext&, const Fluid2DGpuGrid&, const DeviceInputs&)>;

// Runs a force in place on the CPU and on the device over every size and boundary and compares
// the grids.
void
checkForce(GpuParityRuntime& runtime,
           const char* kernel,
           const std::function<CpuForce(Fluid2DBoundaryEnum)>& cpu,
           const std::function<GpuForce(Fluid2DBoundaryEnum)>& device)
{
    unsigned seed = 1u;
    for (const Size& size : kSizes) {
        for (Fluid2DBoundaryEnum boundary : kBoundaries) {
            const std::string what = caseName(kernel, size, boundary);
            const Fluid2DGrid start = randomGrid(size, seed++);
            const Inputs inputs = randomInputs(size, seed++);

            Fluid2DGrid want = start;
            ASSERT_TRUE(cpu(boundary)(&want, inputs)) << what;

            DeviceRun run(runtime);
            DeviceInputs din;
            din.sourceDensity = run.upload(inputs.sourceDensity);
            din.sourceTemperature = run.upload(inputs.sourceTemperature);
            din.velocityX = run.upload(inputs.velocityX);
            din.velocityY = run.upload(inputs.velocityY);
            din.collision = run.upload(inputs.collision);
            din.sourceFuel = run.upload(inputs.sourceFuel);
            din.sourceWeight = run.upload(inputs.sourceWeight);
            din.colliderX = run.upload(inputs.colliderX);
            din.colliderY = run.upload(inputs.colliderY);
            ASSERT_TRUE(din.sourceDensity && din.sourceTemperature && din.velocityX && din.velocityY && din.collision) << what;
            ASSERT_TRUE(din.sourceFuel && din.sourceWeight && din.colliderX && din.colliderY) << what;
            Fluid2DGpuGrid grid;
            ASSERT_TRUE(run.uploadGrid(start, &grid)) << what;
            const GpuForce record = device(boundary);
            ASSERT_TRUE(run.record([&](gpu::GpuRecordContext& ctx) { return record(ctx, grid, din); })) << what;

            Fluid2DGrid got;
            ASSERT_TRUE(run.downloadGrid(&got)) << what;
            expectGrid(want, got, what);
        }
    }
}

} // anonymous namespace

TEST(Fluid2DKernelsGpu, Advect)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const Fluid2DAdvectionEnum schemes[] = { eFluid2DAdvectionSemiLagrangian, eFluid2DAdvectionMacCormack, eFluid2DAdvectionBfecc };
    const char* const schemeNames[] = { "semi-Lagrangian", "MacCormack", "BFECC" };
    unsigned seed = 100u;
    for (int s = 0; s < 3; ++s) {
        for (const Size& size : kSizes) {
            for (Fluid2DBoundaryEnum boundary : kBoundaries) {
                const std::string what = caseName(schemeNames[s], size, boundary);
                const Fluid2DGrid start = randomGrid(size, seed++);
                Fluid2DAdvectParams params;
                params.scheme = schemes[s];
                params.boundary = boundary;
                params.dt = 0.6f;

                Fluid2DGrid want = start;
                ASSERT_TRUE(fluid2DAdvect(&want, params, neverCancel(), kThreads)) << what;

                DeviceRun run(*runtime);
                Fluid2DGpuGrid src;
                ASSERT_TRUE(run.uploadGrid(start, &src)) << what;
                Fluid2DGpuGrid dst;
                ASSERT_TRUE(run.uploadGrid(Fluid2DGrid(size.width, size.height), &dst)) << what;
                ASSERT_TRUE(run.record([&](gpu::GpuRecordContext& ctx) { return recordFluid2DAdvect(ctx, src, dst, params); })) << what;

                Fluid2DGrid got;
                ASSERT_TRUE(run.downloadGrid(&got)) << what;
                expectGrid(want, got, what);
            }
        }
    }
}

TEST(Fluid2DKernelsGpu, InjectSources)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const char* const names[] = { "inject", "inject temperature only", "inject without solids", "inject temperature only without solids" };
    for (int variant = 0; variant < 4; ++variant) {
        const bool density = (variant & 1) == 0;
        const bool solids = (variant & 2) == 0;
        checkForce(*runtime, names[variant], [&](Fluid2DBoundaryEnum) -> CpuForce { return [=](Fluid2DGrid* grid, const Inputs& in) {
                                                                                        return fluid2DInjectSources(grid, density ? in.sourceDensity.data() : nullptr, in.sourceTemperature.data(), nullptr,
                                                                                                                    solids ? in.collision.data() : nullptr, Fluid2DForceParams(), neverCancel(), kThreads);
                                                                                    }; }, [&](Fluid2DBoundaryEnum) -> GpuForce { return [=](gpu::GpuRecordContext& ctx, const Fluid2DGpuGrid& grid, const DeviceInputs& in) {
                                                                                                                                                                                                                                                                                                                                                                                                    return recordFluid2DInjectSources(ctx, grid, density ? in.sourceDensity : nullptr, in.sourceTemperature, nullptr,
                                                                                                                                                                                                                                                                                                                                                                                                                                      solids ? in.collision : nullptr, Fluid2DForceParams());
                                                                                                                                                                                                                                                                                                                                                                                                }; });
    }
}

TEST(Fluid2DKernelsGpu, VelocityInput)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    for (Fluid2DVelocityInputEnum mode : { eFluid2DVelocityInputAdd, eFluid2DVelocityInputSet }) {
        checkForce(*runtime, mode == eFluid2DVelocityInputSet ? "velocity set" : "velocity add", [&](Fluid2DBoundaryEnum boundary) -> CpuForce {
                Fluid2DForceParams p = forceParams(boundary);
                p.velocityMode = mode;
                return [=](Fluid2DGrid* grid, const Inputs& in) {
                    return fluid2DApplyVelocityInput(grid, in.velocityX.data(), in.velocityY.data(), p, neverCancel(), kThreads);
                }; }, [&](Fluid2DBoundaryEnum boundary) -> GpuForce {
                Fluid2DForceParams p = forceParams(boundary);
                p.velocityMode = mode;
                return [=](gpu::GpuRecordContext& ctx, const Fluid2DGpuGrid& grid, const DeviceInputs& in) {
                    return recordFluid2DApplyVelocityInput(ctx, grid, in.velocityX, in.velocityY, p);
                }; });
    }
}

TEST(Fluid2DKernelsGpu, Collision)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    checkForce(*runtime, "collision", [](Fluid2DBoundaryEnum) -> CpuForce { return [](Fluid2DGrid* grid, const Inputs& in) {
                                                                                return fluid2DApplyCollision(grid, in.collision.data(), nullptr, nullptr, neverCancel(), kThreads);
                                                                            }; }, [](Fluid2DBoundaryEnum) -> GpuForce { return [](gpu::GpuRecordContext& ctx, const Fluid2DGpuGrid& grid, const DeviceInputs& in) {
                                                                                                                                                                                                                                                                                 return recordFluid2DApplyCollision(ctx, grid, in.collision);
                                                                                                                                                                                                                                                                             }; });
}

TEST(Fluid2DKernelsGpu, Buoyancy)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    checkForce(*runtime, "buoyancy", [](Fluid2DBoundaryEnum boundary) -> CpuForce {
            const Fluid2DForceParams p = forceParams(boundary);
            return [=](Fluid2DGrid* grid, const Inputs&) {
                return fluid2DApplyBuoyancy(grid, p, neverCancel(), kThreads);
            }; }, [](Fluid2DBoundaryEnum boundary) -> GpuForce {
            const Fluid2DForceParams p = forceParams(boundary);
            return [=](gpu::GpuRecordContext& ctx, const Fluid2DGpuGrid& grid, const DeviceInputs&) {
                return recordFluid2DApplyBuoyancy(ctx, grid, p);
            }; });
}

TEST(Fluid2DKernelsGpu, Dissipation)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    checkForce(*runtime, "dissipation", [](Fluid2DBoundaryEnum boundary) -> CpuForce {
            const Fluid2DForceParams p = forceParams(boundary);
            return [=](Fluid2DGrid* grid, const Inputs&) {
                return fluid2DApplyDissipation(grid, p, neverCancel(), kThreads);
            }; }, [](Fluid2DBoundaryEnum boundary) -> GpuForce {
            const Fluid2DForceParams p = forceParams(boundary);
            return [=](gpu::GpuRecordContext& ctx, const Fluid2DGpuGrid& grid, const DeviceInputs&) {
                return recordFluid2DApplyDissipation(ctx, grid, p);
            }; });
}

TEST(Fluid2DKernelsGpu, VorticityConfinement)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    checkForce(*runtime, "vorticity confinement", [](Fluid2DBoundaryEnum boundary) -> CpuForce {
            const Fluid2DForceParams p = forceParams(boundary);
            return [=](Fluid2DGrid* grid, const Inputs&) {
                return fluid2DApplyVorticityConfinement(grid, p, neverCancel(), kThreads);
            }; }, [](Fluid2DBoundaryEnum boundary) -> GpuForce {
            const Fluid2DForceParams p = forceParams(boundary);
            return [=](gpu::GpuRecordContext& ctx, const Fluid2DGpuGrid& grid, const DeviceInputs&) {
                return recordFluid2DApplyVorticityConfinement(ctx, grid, p);
            }; });
}

TEST(Fluid2DKernelsGpu, Turbulence)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    // A large feature size, a small one, and one that turns the force off.
    for (float scale : { 6.f, 0.75f, 0.f }) {
        checkForce(*runtime, "turbulence", [=](Fluid2DBoundaryEnum boundary) -> CpuForce {
                Fluid2DForceParams p = forceParams(boundary);
                p.turbulenceScale = scale;
                return [=](Fluid2DGrid* grid, const Inputs&) {
                    return fluid2DApplyTurbulence(grid, p, neverCancel(), kThreads);
                }; }, [=](Fluid2DBoundaryEnum boundary) -> GpuForce {
                Fluid2DForceParams p = forceParams(boundary);
                p.turbulenceScale = scale;
                return [=](gpu::GpuRecordContext& ctx, const Fluid2DGpuGrid& grid, const DeviceInputs&) {
                    return recordFluid2DApplyTurbulence(ctx, grid, p);
                }; });
    }
}

TEST(Fluid2DKernelsGpu, InjectSourceModes)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const Fluid2DSourceModeEnum modes[] = { eFluid2DSourceAdd, eFluid2DSourceMax, eFluid2DSourceReplace };
    const char* const names[] = { "inject add", "inject max", "inject replace" };
    for (int m = 0; m < 3; ++m) {
        // Each field takes another mode, so a field reading its neighbour's mode shows up.
        const auto params = [=](Fluid2DBoundaryEnum boundary) {
            Fluid2DForceParams p = forceParams(boundary);
            p.densitySourceMode = modes[m];
            p.temperatureSourceMode = modes[(m + 1) % 3];
            p.fuelSourceMode = modes[(m + 2) % 3];
            p.densitySourceScale = 1.7f;
            p.temperatureSourceScale = 0.6f;
            p.fuelSourceScale = 2.2f;

            return p;
        };
        checkForce(*runtime, names[m], [=](Fluid2DBoundaryEnum boundary) -> CpuForce {
                const Fluid2DForceParams p = params(boundary);
                return [=](Fluid2DGrid* grid, const Inputs& in) {
                    return fluid2DInjectSources(grid, in.sourceDensity.data(), in.sourceTemperature.data(), in.sourceFuel.data(), in.collision.data(), p, neverCancel(), kThreads);
                }; }, [=](Fluid2DBoundaryEnum boundary) -> GpuForce {
                const Fluid2DForceParams p = params(boundary);
                return [=](gpu::GpuRecordContext& ctx, const Fluid2DGpuGrid& grid, const DeviceInputs& in) {
                    return recordFluid2DInjectSources(ctx, grid, in.sourceDensity, in.sourceTemperature, in.sourceFuel, in.collision, p);
                }; });
    }
}

TEST(Fluid2DKernelsGpu, Combustion)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    struct Variant {
        const char* name;
        float burnRate;
        float flameLifetime;
        float expansion;
    };
    // Burning with expansion, a flame that dies at once, and no burning: the flame only fades.
    const Variant variants[] = {
        { "combustion", 0.9f, 2.5f, 0.6f },
        { "combustion without flame lifetime", 1.4f, 0.f, 0.f },
        { "combustion without burning", 0.f, 1.5f, 0.6f },
    };
    unsigned seed = 300u;
    for (const Variant& variant : variants) {
        for (const Size& size : kSizes) {
            const std::string what = caseName(variant.name, size, eFluid2DBoundaryOpen);
            const Fluid2DGrid start = randomGrid(size, seed++);
            Fluid2DForceParams p = forceParams(eFluid2DBoundaryOpen);
            p.ignitionTemperature = 0.8f;
            p.burnRate = variant.burnRate;
            p.flameLifetime = variant.flameLifetime;
            p.heatOutput = 1.3f;
            p.smokeOutput = 0.4f;
            p.expansion = variant.expansion;

            Fluid2DGrid want = start;
            std::vector<float> wantDivergence;
            ASSERT_TRUE(fluid2DApplyCombustion(&want, p, &wantDivergence, neverCancel(), kThreads)) << what;

            DeviceRun run(*runtime);
            Fluid2DGpuGrid grid;
            ASSERT_TRUE(run.uploadGrid(start, &grid)) << what;
            gpu::GpuBuffer* const divergence = run.upload(std::vector<float>(start.cellCount(), kUnwritten));
            ASSERT_TRUE(divergence != nullptr) << what;
            ASSERT_TRUE(run.record([&](gpu::GpuRecordContext& ctx) { return recordFluid2DApplyCombustion(ctx, grid, p, divergence); })) << what;

            Fluid2DGrid got;
            ASSERT_TRUE(run.downloadGrid(&got)) << what;
            expectGrid(want, got, what);
            if (variant.expansion != 0.f) {
                std::vector<float> gotDivergence;
                ASSERT_TRUE(run.download(divergence, start.cellCount(), gotDivergence)) << what;
                expectField(wantDivergence, gotDivergence, what + " divergence");
            }
        }
    }
}

TEST(Fluid2DKernelsGpu, SourceVelocity)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    checkForce(*runtime, "source velocity", [](Fluid2DBoundaryEnum boundary) -> CpuForce {
            const Fluid2DForceParams p = forceParams(boundary);
            return [=](Fluid2DGrid* grid, const Inputs& in) {
                return fluid2DApplySourceVelocity(grid, in.velocityX.data(), in.velocityY.data(), in.sourceWeight.data(), p, neverCancel(), kThreads);
            }; }, [](Fluid2DBoundaryEnum boundary) -> GpuForce {
            const Fluid2DForceParams p = forceParams(boundary);
            return [=](gpu::GpuRecordContext& ctx, const Fluid2DGpuGrid& grid, const DeviceInputs& in) {
                return recordFluid2DApplySourceVelocity(ctx, grid, in.velocityX, in.velocityY, in.sourceWeight, p);
            }; });
}

TEST(Fluid2DKernelsGpu, Wind)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    for (float strength : { 0.8f, 0.f }) {
        const auto params = [=](Fluid2DBoundaryEnum boundary) {
            Fluid2DForceParams p = forceParams(boundary);
            p.windX = 1.6f;
            p.windY = -0.7f;
            p.windStrength = strength;

            return p;
        };
        checkForce(*runtime, strength > 0.f ? "wind" : "wind without strength", [=](Fluid2DBoundaryEnum boundary) -> CpuForce {
                const Fluid2DForceParams p = params(boundary);
                return [=](Fluid2DGrid* grid, const Inputs&) {
                    return fluid2DApplyWind(grid, p, neverCancel(), kThreads);
                }; }, [=](Fluid2DBoundaryEnum boundary) -> GpuForce {
                const Fluid2DForceParams p = params(boundary);
                return [=](gpu::GpuRecordContext& ctx, const Fluid2DGpuGrid& grid, const DeviceInputs&) {
                    return recordFluid2DApplyWind(ctx, grid, p);
                }; });
    }
}

TEST(Fluid2DKernelsGpu, MovingCollision)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    checkForce(*runtime, "moving collision", [](Fluid2DBoundaryEnum) -> CpuForce { return [](Fluid2DGrid* grid, const Inputs& in) {
                                                                                       return fluid2DApplyCollision(grid, in.collision.data(), in.colliderX.data(), in.colliderY.data(), neverCancel(), kThreads);
                                                                                   }; }, [](Fluid2DBoundaryEnum) -> GpuForce { return [](gpu::GpuRecordContext& ctx, const Fluid2DGpuGrid& grid, const DeviceInputs& in) {
                                                                                                                                                                                                                                                                                                                return recordFluid2DApplyCollision(ctx, grid, in.collision, in.colliderX, in.colliderY);
                                                                                                                                                                                                                                                                                                            }; });
}

namespace {

// A block of solid cells, as Fluid2DPressure_Test.cpp's.
std::vector<float>
blockCollision(const Size& size)
{
    std::vector<float> collision((std::size_t)size.width * size.height, 0.f);
    for (int j = size.height / 3; j < 2 * size.height / 3; ++j) {
        for (int i = size.width / 4; i < size.width / 2; ++i) {
            collision[(std::size_t)j * size.width + i] = 1.f;
        }
    }

    return collision;
}

// A one-cell wall the coarse levels cannot see, and a ring that walls a pocket in: a component
// with no Dirichlet edge whatever the boundary.
std::vector<float>
thinWallCollision(const Size& size)
{
    const int w = size.width;
    const int h = size.height;
    std::vector<float> collision((std::size_t)w * h, 0.f);
    for (int j = 0; j < h; ++j) {
        for (int i = 0; i < w; ++i) {
            const bool wall = (i == w / 2) && (j > h / 8);
            const bool ring = std::max(std::abs(i - w / 4), std::abs(j - h / 2)) == 6;
            collision[(std::size_t)j * w + i] = (wall || ring) ? 1.f : 0.f;
        }
    }

    return collision;
}

// What the projection leaves besides a divergence-free flow: an empty divergence means none.
struct ProjectionSourcesData {
    std::vector<float> divergence;
    bool keepWallFaces = false;
};

struct ProjectionRun {
    Fluid2DGrid grid;
    std::vector<float> pressure;
    Fluid2DPressureResult result;
};

const float*
collisionData(const std::vector<float>& collision)
{
    return collision.empty() ? nullptr : collision.data();
}

bool
projectOnCpu(const Fluid2DGrid& start,
             const std::vector<float>& collision,
             const Fluid2DPressureParams& params,
             ProjectionRun* out,
             const ProjectionSourcesData& data = ProjectionSourcesData())
{
    Fluid2DPressureHierarchy hierarchy;
    fluid2DBuildPressureHierarchy(start.width, start.height, params.boundary, collisionData(collision), &hierarchy);
    out->grid = start;
    Fluid2DProjectionSources sources;
    sources.divergence = data.divergence.empty() ? nullptr : data.divergence.data();
    sources.keepWallFaces = data.keepWallFaces;
    const bool done = fluid2DProjectWithHierarchy(&out->grid, &hierarchy, params, neverCancel(), kThreads, &out->result, sources);
    EXPECT_TRUE(done);
    out->pressure = hierarchy.pressure;

    return done;
}

bool
projectOnGpu(GpuParityRuntime& runtime,
             const Fluid2DGrid& start,
             const std::vector<float>& collision,
             const Fluid2DPressureParams& params,
             ProjectionRun* out,
             const ProjectionSourcesData& data = ProjectionSourcesData())
{
    Fluid2DPressureHierarchy hierarchy;
    fluid2DBuildPressureHierarchy(start.width, start.height, params.boundary, collisionData(collision), &hierarchy);
    Fluid2DGpuPressurePack pack;
    EXPECT_TRUE(fluid2DPackPressureHierarchy(hierarchy, &pack));

    DeviceRun run(runtime);
    Fluid2DGpuGrid grid;
    if (!run.uploadGrid(start, &grid)) {
        return false;
    }
    gpu::GpuBuffer* const pressure = run.upload(std::vector<float>(start.cellCount(), 0.f));
    gpu::GpuBuffer* const state = run.upload(std::vector<float>(kFluid2DGpuPressureStateFloats, kUnwritten));
    if (!pressure || !state) {
        return false;
    }
    Fluid2DGpuProjectionSources sources;
    sources.keepWallFaces = data.keepWallFaces;
    if (!data.divergence.empty()) {
        sources.divergence = run.upload(data.divergence);
        if (!sources.divergence) {
            return false;
        }
    }
    const bool recorded = run.record([&](gpu::GpuRecordContext& ctx) {
        Fluid2DGpuPressureHierarchy device;
        if (gpu::GpuStatus s = recordFluid2DUploadPressureHierarchy(ctx, pack, &device); !s) {
            return s;
        }
        return recordFluid2DProject(ctx, grid, device, *pressure, *state, params, sources);
    });
    std::vector<float> stateFloats;
    if (!recorded || !run.downloadGrid(&out->grid) || !run.download(pressure, start.cellCount(), out->pressure)
        || !run.download(state, kFluid2DGpuPressureStateFloats, stateFloats)) {
        return false;
    }
    out->result = fluid2DGpuPressureResult(stateFloats.data());

    return true;
}

// The GPU projection against the CPU's: pressure and velocity within kRelativeTolerance, the same
// verdict, and the iteration counts at most one apart, since the device sums its dot products in
// float and in another order.
void
checkProjection(GpuParityRuntime& runtime,
                const std::string& what,
                const Fluid2DGrid& start,
                const std::vector<float>& collision,
                const Fluid2DPressureParams& params,
                const ProjectionSourcesData& sources = ProjectionSourcesData())
{
    ProjectionRun onCpu;
    ProjectionRun onGpu;
    if (!projectOnCpu(start, collision, params, &onCpu, sources) || !projectOnGpu(runtime, start, collision, params, &onGpu, sources)) {
        ADD_FAILURE() << what << ": a projection failed";

        return;
    }
    expectField(onCpu.pressure, onGpu.pressure, what + " pressure");
    expectField(onCpu.grid.u, onGpu.grid.u, what + " u");
    expectField(onCpu.grid.v, onGpu.grid.v, what + " v");
    EXPECT_TRUE(onGpu.grid.density == start.density) << what;
    EXPECT_EQ(onCpu.result.converged, onGpu.result.converged) << what;
    EXPECT_LE(std::abs(onCpu.result.vCycles - onGpu.result.vCycles), 1) << what << ": CPU " << onCpu.result.vCycles << ", GPU " << onGpu.result.vCycles;
    if (onCpu.result.converged) {
        EXPECT_LE(onGpu.result.residual, params.tolerance) << what;
    }
    if (onCpu.result.converged && sources.divergence.empty() && !sources.keepWallFaces) {
        EXPECT_LT(fluid2DMaxDivergence(onGpu.grid, params.boundary, collisionData(collision)), params.tolerance) << what;
    }
}

Fluid2DPressureParams
pressureParams(Fluid2DBoundaryEnum boundary)
{
    Fluid2DPressureParams params;
    params.boundary = boundary;
    params.tolerance = 1e-4f;
    params.maxVCycles = 40;

    return params;
}
} // anonymous namespace

TEST(Fluid2DKernelsGpu, ProjectionMatchesTheCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    // A single level, a level count that halves one axis only, and an even and an odd square-ish domain.
    const Size sizes[] = { { 3, 2 }, { 37, 6 }, { 40, 33 }, { 48, 48 } };
    unsigned seed = 900u;
    for (const Size& size : sizes) {
        for (Fluid2DBoundaryEnum boundary : kBoundaries) {
            checkProjection(*runtime, caseName("projection", size, boundary), randomGrid(size, seed++), {}, pressureParams(boundary));
        }
    }
}

TEST(Fluid2DKernelsGpu, ProjectionAroundCollidersMatchesTheCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    unsigned seed = 950u;
    for (Fluid2DBoundaryEnum boundary : kBoundaries) {
        const Size block = { 48, 40 };
        checkProjection(*runtime, caseName("block collider", block, boundary), randomGrid(block, seed++), blockCollision(block), pressureParams(boundary));
        const Size thin = { 64, 56 };
        checkProjection(*runtime, caseName("thin wall", thin, boundary), randomGrid(thin, seed++), thinWallCollision(thin), pressureParams(boundary));
    }
}

TEST(Fluid2DKernelsGpu, ProjectionWithSourcesMatchesTheCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    unsigned seed = 970u;
    for (Fluid2DBoundaryEnum boundary : kBoundaries) {
        const Size size = { 48, 40 };
        std::mt19937 rng(seed++);
        ProjectionSourcesData expanding;
        expanding.divergence = randomField((std::size_t)size.width * size.height, 0.f, 0.5f, rng);
        checkProjection(*runtime, caseName("expansion", size, boundary), randomGrid(size, seed++), blockCollision(size), pressureParams(boundary), expanding);

        ProjectionSourcesData moving;
        moving.keepWallFaces = true;
        checkProjection(*runtime, caseName("moving collider", size, boundary), randomGrid(size, seed++), blockCollision(size), pressureParams(boundary), moving);

        ProjectionSourcesData both = expanding;
        both.keepWallFaces = true;
        checkProjection(*runtime, caseName("expansion and moving collider", size, boundary), randomGrid(size, seed++), blockCollision(size), pressureParams(boundary), both);
    }
}

TEST(Fluid2DKernelsGpu, ProjectionCapReportsNotConverged)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const Size size = { 64, 64 };
    const Fluid2DGrid start = randomGrid(size, 990u);
    Fluid2DPressureParams params = pressureParams(eFluid2DBoundaryOpen);
    params.maxVCycles = 1;
    ProjectionRun onCpu;
    ProjectionRun onGpu;
    ASSERT_TRUE(projectOnCpu(start, {}, params, &onCpu));
    ASSERT_TRUE(projectOnGpu(*runtime, start, {}, params, &onGpu));
    EXPECT_FALSE(onCpu.result.converged);
    EXPECT_FALSE(onGpu.result.converged);
    EXPECT_EQ(1, onCpu.result.vCycles);
    EXPECT_EQ(1, onGpu.result.vCycles);
    EXPECT_NEAR(onCpu.result.residual, onGpu.result.residual, kRelativeTolerance * onCpu.result.residual);
    expectField(onCpu.pressure, onGpu.pressure, "one cycle pressure");
    expectField(onCpu.grid.u, onGpu.grid.u, "one cycle u");
    expectField(onCpu.grid.v, onGpu.grid.v, "one cycle v");
}

TEST(Fluid2DKernelsGpu, SolveMatchesTheCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const Size size = { 40, 33 };
    for (Fluid2DBoundaryEnum boundary : kBoundaries) {
        const std::string what = caseName("solve", size, boundary);
        std::mt19937 rng(1000u + (unsigned)boundary);
        const std::vector<float> rhs = randomField((std::size_t)size.width * size.height, -1.f, 1.f, rng);
        const std::vector<float> collision = blockCollision(size);
        const Fluid2DPressureParams params = pressureParams(boundary);

        Fluid2DPressureHierarchy hierarchy;
        fluid2DBuildPressureHierarchy(size.width, size.height, boundary, collision.data(), &hierarchy);
        Fluid2DPressureResult want;
        ASSERT_TRUE(fluid2DSolvePressure(&hierarchy, rhs.data(), params, neverCancel(), kThreads, &want));

        Fluid2DPressureHierarchy fresh;
        fluid2DBuildPressureHierarchy(size.width, size.height, boundary, collision.data(), &fresh);
        Fluid2DGpuPressurePack pack;
        ASSERT_TRUE(fluid2DPackPressureHierarchy(fresh, &pack));
        DeviceRun run(*runtime);
        gpu::GpuBuffer* const source = run.upload(rhs);
        gpu::GpuBuffer* const pressure = run.upload(std::vector<float>(rhs.size(), 0.f));
        gpu::GpuBuffer* const state = run.upload(std::vector<float>(kFluid2DGpuPressureStateFloats, kUnwritten));
        if (!source || !pressure || !state) {
            ADD_FAILURE() << what << ": an upload failed";
            continue;
        }
        const bool recorded = run.record([&](gpu::GpuRecordContext& ctx) {
            Fluid2DGpuPressureHierarchy device;
            if (gpu::GpuStatus s = recordFluid2DUploadPressureHierarchy(ctx, pack, &device); !s) {
                return s;
            }
            return recordFluid2DSolvePressure(ctx, device, *source, *pressure, *state, params);
        });
        std::vector<float> got;
        std::vector<float> stateFloats;
        if (!recorded || !run.download(pressure, rhs.size(), got) || !run.download(state, kFluid2DGpuPressureStateFloats, stateFloats)) {
            ADD_FAILURE() << what << ": the GPU solve failed";
            continue;
        }
        const Fluid2DPressureResult result = fluid2DGpuPressureResult(stateFloats.data());
        expectField(hierarchy.pressure, got, what + " pressure");
        EXPECT_EQ(want.converged, result.converged) << what;
        EXPECT_LE(std::abs(want.vCycles - result.vCycles), 1) << what;
    }
}

namespace {
const double kStepTolerance = 1e-3;
const int kStepCount = 5;

// A warm blob at the bottom of the grid and nothing moving.
Fluid2DGrid
blobGrid(const Size& size)
{
    Fluid2DGrid grid(size.width, size.height);
    const float cx = size.width * 0.5f;
    const float cy = size.height * 0.25f;
    for (int j = 0; j < size.height; ++j) {
        for (int i = 0; i < size.width; ++i) {
            const float dx = (i + 0.5f - cx) / 5.f;
            const float dy = (j + 0.5f - cy) / 5.f;
            const float bump = std::exp(-(dx * dx + dy * dy));
            grid.density[(std::size_t)j * size.width + i] = bump;
            grid.temperature[(std::size_t)j * size.width + i] = 2.f * bump;
        }
    }

    return grid;
}

Fluid2DParams
stepParams(Fluid2DBoundaryEnum boundary)
{
    Fluid2DParams p;
    p.boundary = boundary;
    p.tolerance = 1e-5f;
    p.maxVCycles = 40;
    p.substeps = 2;
    p.buoyancy = 1.5f;
    p.densityWeight = 0.3f;
    p.vorticity = 0.4f;
    p.dissipation = 0.1f;
    p.cooling = 0.2f;

    return p;
}

// Steps the CPU driver and the device driver side by side and compares the grids after each step.
void
checkSteps(GpuParityRuntime& runtime,
           const std::string& what,
           const Fluid2DGrid& start,
           const Fluid2DInputs& inputs,
           Fluid2DParams params,
           float dt)
{
    Fluid2DSolver cpu;
    Fluid2DGpu device;
    Fluid2DGrid want = start;
    Fluid2DGrid got = start;
    const std::function<bool()> never = []() { return false; };
    for (int step = 0; step < kStepCount; ++step) {
        std::ostringstream label;
        label << what << " step " << step;
        params.turbulenceTime = 0.35f * (float)step;
        ASSERT_TRUE(cpu.step(&want, inputs, params, dt, neverCancel(), kThreads)) << label.str();
        std::string error;
        ASSERT_EQ(eFluid2DGpuDone, device.step(runtime.runtime(), &got, inputs, params, dt, never, &error)) << label.str() << ": " << error;
        expectGrid(want, got, label.str(), kStepTolerance);
        EXPECT_EQ(cpu.lastPressure().converged, device.lastPressure().converged) << label.str();
        EXPECT_LE(std::abs(cpu.lastPressure().vCycles - device.lastPressure().vCycles), 1) << label.str();
    }
}
} // anonymous namespace

TEST(Fluid2DKernelsGpu, StepsMatchTheCpuOnABuoyantBlobWithACollider)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const Size size = { 48, 40 };
    const std::vector<float> collision = blockCollision(size);
    Fluid2DInputs inputs;
    inputs.width = size.width;
    inputs.height = size.height;
    inputs.collision = collision.data();
    checkSteps(*runtime, "closed blob", blobGrid(size), inputs, stepParams(eFluid2DBoundaryClosed), 0.5f);
}

TEST(Fluid2DKernelsGpu, StepsMatchTheCpuOnAnOpenSceneWithTurbulenceAndVelocityInput)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const Size size = { 40, 33 };
    const std::size_t cells = (std::size_t)size.width * size.height;
    std::vector<float> sourceDensity(cells, 0.f);
    std::vector<float> sourceTemperature(cells, 0.f);
    std::vector<float> velocityX(cells, 0.f);
    std::vector<float> velocityY(cells, 0.f);
    for (int j = 2; j < 8; ++j) {
        for (int i = 6; i < 14; ++i) {
            const std::size_t k = (std::size_t)j * size.width + i;
            sourceDensity[k] = 0.8f;
            sourceTemperature[k] = 1.2f;
            velocityX[k] = 3.f;
            velocityY[k] = 1.5f;
        }
    }
    Fluid2DInputs inputs;
    inputs.width = size.width;
    inputs.height = size.height;
    inputs.sourceDensity = sourceDensity.data();
    inputs.sourceTemperature = sourceTemperature.data();
    inputs.velocityX = velocityX.data();
    inputs.velocityY = velocityY.data();
    Fluid2DParams params = stepParams(eFluid2DBoundaryOpen);
    params.turbulence = 2.f;
    params.turbulenceScale = 8.f;
    params.turbulenceSeed = 5u;
    params.velocityScale = 0.8f;
    checkSteps(*runtime, "open turbulence", blobGrid(size), inputs, params, 0.4f);
}

// Negative fuel never burns, but the CPU still carries it with the flow, so the device must too.
TEST(Fluid2DKernelsGpu, StepsCarryNegativeFuelLikeTheCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const Size size = { 40, 36 };
    Fluid2DGrid start = blobGrid(size);
    for (int j = 4; j < 14; ++j) {
        for (int i = 14; i < 26; ++i) {
            start.fuel[(std::size_t)j * size.width + i] = -0.6f;
        }
    }
    Fluid2DInputs inputs;
    inputs.width = size.width;
    inputs.height = size.height;
    checkSteps(*runtime, "negative fuel", start, inputs, stepParams(eFluid2DBoundaryOpen), 0.5f);
}

// Every input and fire control at once, so the device's fire gating, the expansion source of the
// projection and the moving-collider pass must line up with the CPU across substeps.
TEST(Fluid2DKernelsGpu, StepsMatchTheCpuOnABurningSceneWithEveryInput)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const Size size = { 40, 36 };
    const std::size_t cells = (std::size_t)size.width * size.height;
    const std::vector<float> collision = blockCollision(size);
    std::vector<float> colliderX(cells, 0.f);
    std::vector<float> colliderY(cells, 0.f);
    for (std::size_t k = 0; k < cells; ++k) {
        if (collision[k] > 0.f) {
            colliderX[k] = 1.2f;
            colliderY[k] = -0.6f;
        }
    }
    std::vector<float> sourceDensity(cells, 0.f);
    std::vector<float> sourceTemperature(cells, 0.f);
    std::vector<float> sourceFuel(cells, 0.f);
    std::vector<float> sourceVelocityX(cells, 0.f);
    std::vector<float> sourceVelocityY(cells, 0.f);
    std::vector<float> sourceWeight(cells, 0.f);
    std::vector<float> forceX(cells, 0.f);
    std::vector<float> forceY(cells, 0.f);
    for (int j = 2; j < 9; ++j) {
        for (int i = 22; i < 32; ++i) {
            const std::size_t k = (std::size_t)j * size.width + i;
            sourceDensity[k] = 0.4f;
            sourceTemperature[k] = 1.1f;
            sourceFuel[k] = 0.9f;
            sourceVelocityX[k] = -1.5f;
            sourceVelocityY[k] = 2.f;
            sourceWeight[k] = 0.7f;
        }
    }
    for (int j = 14; j < 26; ++j) {
        for (int i = 26; i < 36; ++i) {
            const std::size_t k = (std::size_t)j * size.width + i;
            forceX[k] = -0.8f;
            forceY[k] = 0.5f;
        }
    }
    Fluid2DGrid start = blobGrid(size);
    for (int j = 6; j < 14; ++j) {
        for (int i = 14; i < 26; ++i) {
            start.fuel[(std::size_t)j * size.width + i] = 0.7f;
        }
    }
    Fluid2DInputs inputs;
    inputs.width = size.width;
    inputs.height = size.height;
    inputs.sourceDensity = sourceDensity.data();
    inputs.sourceTemperature = sourceTemperature.data();
    inputs.sourceFuel = sourceFuel.data();
    inputs.sourceVelocityX = sourceVelocityX.data();
    inputs.sourceVelocityY = sourceVelocityY.data();
    inputs.sourceWeight = sourceWeight.data();
    inputs.forceX = forceX.data();
    inputs.forceY = forceY.data();
    inputs.collision = collision.data();
    inputs.colliderX = colliderX.data();
    inputs.colliderY = colliderY.data();
    Fluid2DParams params = stepParams(eFluid2DBoundaryOpen);
    params.substeps = 3;
    params.ignitionTemperature = 0.5f;
    params.burnRate = 0.9f;
    params.flameLifetime = 2.f;
    params.heatOutput = 1.2f;
    params.smokeOutput = 0.3f;
    params.expansion = 0.5f;
    params.windX = 0.9f;
    params.windY = 0.3f;
    params.windStrength = 0.6f;
    params.forceScale = 1.3f;
    params.turbulence = 1.5f;
    params.turbulenceScale = 10.f;
    params.turbulenceMedium = 0.8f;
    params.turbulenceMediumScale = 5.f;
    params.turbulenceSmall = 0.4f;
    params.turbulenceSmallScale = 2.f;
    params.turbulenceSeed = 9u;
    checkSteps(*runtime, "burning scene", start, inputs, params, 0.5f);
}

TEST(Fluid2DKernelsGpu, AnAbortMidChainCancelsAndLeavesTheStateAlone)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const Size size = { 48, 40 };
    const std::vector<float> collision = blockCollision(size);
    Fluid2DInputs inputs;
    inputs.width = size.width;
    inputs.height = size.height;
    inputs.collision = collision.data();
    const Fluid2DGrid start = blobGrid(size);
    Fluid2DGrid state = start;
    Fluid2DGpu device;
    int asked = 0;
    // Passes the entry check and the first dispatches, then stops.
    const std::function<bool()> stopAfterAFew = [&asked]() { return ++asked > 4; };
    std::string error;
    EXPECT_EQ(eFluid2DGpuCancelled, device.step(runtime->runtime(), &state, inputs, stepParams(eFluid2DBoundaryClosed), 0.5f, stopAfterAFew, &error)) << error;
    EXPECT_TRUE(state == start);

    const std::function<bool()> stopAtOnce = []() { return true; };
    EXPECT_EQ(eFluid2DGpuCancelled, device.step(runtime->runtime(), &state, inputs, stepParams(eFluid2DBoundaryClosed), 0.5f, stopAtOnce, &error));
    EXPECT_TRUE(state == start);
}

#else // NATRON_HAVE_GPU

TEST(Fluid2DKernelsGpu, Advect)
{
    reportNoGpu("built without GPU support");
}

#endif // NATRON_HAVE_GPU
