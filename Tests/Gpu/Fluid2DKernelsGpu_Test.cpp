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
        out->width = grid.width;
        out->height = grid.height;
        out->density = _density;
        out->temperature = _temperature;
        out->u = _u;
        out->v = _v;

        return _density && _temperature && _u && _v;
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
            && download(_u, out->uCount(), out->u) && download(_v, out->vCount(), out->v);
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
};

// Each field within kRelativeTolerance of its largest CPU magnitude; a NaN anywhere fails.
void
expectField(const std::vector<float>& want,
            const std::vector<float>& got,
            const std::string& what)
{
    ASSERT_EQ(want.size(), got.size()) << what;
    float largest = 0.f;
    for (float value : want) {
        largest = std::max(largest, std::fabs(value));
    }
    // A floor keeps an all-zero field from demanding exact zeros of a device that flushes denormals.
    const double tolerance = kRelativeTolerance * std::max(1e-6, (double)largest);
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
           const std::string& what)
{
    expectField(want.density, got.density, what + " density");
    expectField(want.temperature, got.temperature, what + " temperature");
    expectField(want.u, got.u, what + " u");
    expectField(want.v, got.v, what + " v");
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
    std::vector<float> velocityX;
    std::vector<float> velocityY;
    // About a quarter of the cells solid.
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
    in.collision = randomField(cells, 0.f, 0.67f, rng);

    return in;
}

struct DeviceInputs {
    const gpu::GpuBuffer* sourceDensity = nullptr;
    const gpu::GpuBuffer* sourceTemperature = nullptr;
    const gpu::GpuBuffer* velocityX = nullptr;
    const gpu::GpuBuffer* velocityY = nullptr;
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
            ASSERT_TRUE(din.sourceDensity && din.sourceTemperature && din.velocityX && din.velocityY && din.collision) << what;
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
                                                                                        return fluid2DInjectSources(grid, density ? in.sourceDensity.data() : nullptr, in.sourceTemperature.data(),
                                                                                                                    solids ? in.collision.data() : nullptr, neverCancel(), kThreads);
                                                                                    }; }, [&](Fluid2DBoundaryEnum) -> GpuForce { return [=](gpu::GpuRecordContext& ctx, const Fluid2DGpuGrid& grid, const DeviceInputs& in) {
                                                                                                                                                                                                                                                                                                                                                                     return recordFluid2DInjectSources(ctx, grid, density ? in.sourceDensity : nullptr, in.sourceTemperature,
                                                                                                                                                                                                                                                                                                                                                                                                       solids ? in.collision : nullptr);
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
                                                                                return fluid2DApplyCollision(grid, in.collision.data(), neverCancel(), kThreads);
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

#else // NATRON_HAVE_GPU

TEST(Fluid2DKernelsGpu, Advect)
{
    reportNoGpu("built without GPU support");
}

#endif // NATRON_HAVE_GPU
