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
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Native/NativeGpuParity.h"

#include "Engine/Geo/Pyro/PyroAdvect.h"
#include "Engine/Geo/Sparse/SparseTileField.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_USING

#ifdef NATRON_HAVE_GPU

namespace {

constexpr double kVoxelSize = 0.5;
const SparseTileVec3d kOrigin { 0.25, -0.5, 1. };
const SparseTileVec3d kBlobCentre { 6.25, 5.75, 4.75 };
const SparseTileVec3d kAxis { 6.25, 5.5, 0. };
// With the velocity bump added, speed times step over the CFL distance stays strictly between the
// same two integers everywhere, so float and double take the same number of CFL steps.
const SparseTileVec3d kVelocity { 0.9, -0.45, 0.3 };
constexpr double kStep = 1.3;
constexpr double kOmega = 0.15;
// Relative to the larger of a value and the peak magnitude of its array.
constexpr double kTolerance = 1e-4;

const PyroAdvectionScheme kSchemes[] = { PyroAdvectionScheme::eSemiLagrangian, PyroAdvectionScheme::eModifiedMacCormack,
                                         PyroAdvectionScheme::eBFECC };

const PyroTraceMethod kTraceMethods[] = { PyroTraceMethod::eTraceForwardEuler, PyroTraceMethod::eTraceAverageOfTwo, PyroTraceMethod::eTraceExplicitMidpoint,
                                          PyroTraceMethod::eTraceRungeKutta3, PyroTraceMethod::eTraceRungeKutta4 };

enum class Flow {
    eConstant,
    eRotation,
};

std::string
schemeName(PyroAdvectionScheme scheme)
{
    switch (scheme) {
    case PyroAdvectionScheme::eSemiLagrangian:
        return "semi-Lagrangian";
    case PyroAdvectionScheme::eModifiedMacCormack:
        return "modified MacCormack";
    case PyroAdvectionScheme::eBFECC:
        return "BFECC";
    }

    return "?";
}

void
forEachLatticeVoxel(const SparseTileTopology& topology,
                    const std::function<void(std::size_t at, int i, int j, int k)>& fn)
{
    for (std::size_t slot = 0; slot < topology.tileCount(); ++slot) {
        const SparseTileCoord& c = topology.coords()[slot];
        for (int off = 0; off < kSparseTileVoxels; ++off) {
            fn(slot * kSparseTileVoxels + static_cast<std::size_t>(off), c.x * kSparseTileDim + (off >> 6), c.y * kSparseTileDim + ((off >> 3) & 7),
               c.z * kSparseTileDim + (off & 7));
        }
    }
}

double
gaussian(const SparseTileVec3d& p,
         double sigma)
{
    double r2 = 0.;
    for (int a = 0; a < 3; ++a) {
        r2 += (p[a] - kBlobCentre[a]) * (p[a] - kBlobCentre[a]);
    }

    return std::exp(-r2 / (2. * sigma * sigma));
}

double
flowVelocity(Flow flow,
             int a,
             const SparseTileVec3d& p)
{
    if (flow == Flow::eConstant) {
        return kVelocity[a];
    }

    return (a == 0) ? -kOmega * (p[1] - kAxis[1]) : (a == 1) ? kOmega * (p[0] - kAxis[0])
                                                             : 0.1 * std::sin(p[0]);
}

// Density and temperature blobs and a vector field over 24 x 24 x 16 voxels, in a constant
// velocity or a rotation. A velocity bump rides on either so that velocity has something to carry.
void
makeField(SparseTileField& field,
          Flow flow)
{
    const int density = field.addScalarField("density", 0.f);
    const int temperature = field.addScalarField("temperature", 0.1f);
    const int colour = field.addVectorField("colour", SparseTileVec3f { 0.f, 0.f, 0.f });
    if (flow == Flow::eConstant) {
        field.setVelocityBackground(SparseTileVec3f { float(kVelocity[0]), float(kVelocity[1]), float(kVelocity[2]) });
    }
    std::vector<SparseTileCoord> coords;
    for (int x = 0; x < 3; ++x) {
        for (int y = 0; y < 3; ++y) {
            for (int z = 0; z < 2; ++z) {
                coords.push_back({ x, y, z });
            }
        }
    }
    field.setActiveTiles(coords);
    forEachLatticeVoxel(field.topology(), [&](std::size_t at, int i, int j, int k) {
        const SparseTileVec3d p = field.indexToWorld({ double(i), double(j), double(k) });
        field.scalarData(density)[at] = static_cast<float>(gaussian(p, 1.4));
        field.scalarData(temperature)[at] = static_cast<float>(0.1 + 2. * gaussian(p, 2.));
        for (int c = 0; c < 3; ++c) {
            field.vectorData(colour)[at * 3 + static_cast<std::size_t>(c)] = static_cast<float>((c + 1) * gaussian(p, 1. + 0.3 * c));
        }
    });
    for (int a = 0; a < 3; ++a) {
        forEachLatticeVoxel(field.velocityTopology(), [&](std::size_t at, int i, int j, int k) {
            const SparseTileVec3d p = field.velocityFaceToWorld(a, i, j, k);
            field.velocityData(a)[at] = static_cast<float>(flowVelocity(flow, a, p) + 0.1 * gaussian(p, 1.5));
        });
    }
}

// Every value the advection writes.
std::vector<std::vector<float>>
arrays(const SparseTileField& field)
{
    const std::size_t voxels = field.tileCount() * kSparseTileVoxels;
    std::vector<std::vector<float>> out;
    for (int f = 0; f < field.scalarFieldCount(); ++f) {
        out.emplace_back(field.scalarData(f), field.scalarData(f) + voxels);
    }
    out.emplace_back(field.vectorData(0), field.vectorData(0) + voxels * 3);
    for (int a = 0; a < 3; ++a) {
        out.emplace_back(field.velocityData(a), field.velocityData(a) + field.velocityTileCount() * kSparseTileVoxels);
    }

    return out;
}

void
expectClose(const SparseTileField& cpu,
            const SparseTileField& gpu,
            const std::string& what)
{
    const std::vector<std::vector<float>> expected = arrays(cpu);
    const std::vector<std::vector<float>> got = arrays(gpu);
    ASSERT_EQ(got.size(), expected.size()) << what;
    for (std::size_t n = 0; n < expected.size(); ++n) {
        ASSERT_EQ(got[n].size(), expected[n].size()) << what;
        double peak = 0.;
        for (float v : expected[n]) {
            peak = std::max(peak, double(std::abs(v)));
        }
        std::size_t bad = 0;
        std::size_t worst = 0;
        double worstError = 0.;
        for (std::size_t i = 0; i < expected[n].size(); ++i) {
            const double error = std::abs(double(got[n][i]) - double(expected[n][i])) / std::max(double(std::abs(expected[n][i])), peak);
            if (!(error <= kTolerance)) {
                ++bad;
            }
            if (!(error <= worstError)) {
                worstError = error;
                worst = i;
            }
        }
        EXPECT_EQ(bad, 0u) << what << ", array " << n << ": worst relative error " << worstError << " at " << worst << ", CPU "
                           << expected[n][worst] << ", GPU " << got[n][worst];
    }
}

// A reversed rotation with a bump of its own, unlike the velocity of either flow.
double
carrierVelocity(int a,
                const SparseTileVec3d& p)
{
    return -0.7 * flowVelocity(Flow::eRotation, a, p) + 0.05 * gaussian(p, 2.);
}

// The three planes of carrierVelocity() on @p field's velocity lattice, one after the other.
std::vector<float>
carrierPlanes(const SparseTileField& field)
{
    const std::size_t faces = field.velocityTileCount() * kSparseTileVoxels;
    std::vector<float> planes(3 * faces, 0.f);
    for (int a = 0; a < 3; ++a) {
        forEachLatticeVoxel(field.velocityTopology(), [&](std::size_t at, int i, int j, int k) {
            planes[static_cast<std::size_t>(a) * faces + at] = static_cast<float>(carrierVelocity(a, field.velocityFaceToWorld(a, i, j, k)));
        });
    }

    return planes;
}

// Advects the fields and then the velocity of one field on the CPU and of an identical one on the
// GPU, by the field's own velocity or by carrierVelocity(), and compares every array.
void
expectGpuMatchesCpu(GpuParityRuntime& runtime,
                    Flow flow,
                    double velocityScale,
                    const PyroAdvectSettings& settings,
                    const std::string& what,
                    bool carried = false,
                    const std::function<void(SparseTileField&)>& edit = {})
{
    SparseTileField cpu(kVoxelSize, kOrigin, velocityScale);
    makeField(cpu, flow);
    SparseTileField gpu(kVoxelSize, kOrigin, velocityScale);
    makeField(gpu, flow);
    if (edit) {
        edit(cpu);
        edit(gpu);
    }
    const std::vector<std::string> names = pyroAdvectFieldNames(settings);
    std::vector<float> planes = carrierPlanes(cpu);
    const std::size_t faces = cpu.velocityTileCount() * kSparseTileVoxels;
    const PyroVelocityArrays carrier = { planes.data(), planes.data() + faces, planes.data() + 2 * faces };
    if (carried) {
        pyroAdvectFields(cpu, kStep, settings, names, carrier);
        pyroAdvectVelocity(cpu, kStep, settings, carrier);
    } else {
        pyroAdvectFields(cpu, kStep, settings, names);
        pyroAdvectVelocity(cpu, kStep, settings);
    }

    gpu::GpuRuntime& vk = runtime.runtime();
    SparseTileFieldGpu device;
    const gpu::GpuStatus uploaded = device.upload(vk, gpu);
    ASSERT_TRUE(bool(uploaded)) << what << ": " << uploaded.message;
    gpu::GpuBufferHandle carrierBuffer;
    if (carried) {
        const std::uint64_t bytes = planes.size() * sizeof(float);
        gpu::GpuStatus s = vk.acquire(bytes, carrierBuffer);
        gpu::TimelineValue done;
        if (s) {
            s = vk.upload(gpu::HostRange { planes.data(), bytes }, carrierBuffer.buffer(), 0, done);
        }
        if (s) {
            s = vk.wait(done);
        }
        ASSERT_TRUE(bool(s)) << what << ": " << s.message;
    }
    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    ASSERT_TRUE(bool(created)) << what << ": " << created.message;
    const gpu::GpuStatus fields = carried ? pyroAdvectFieldsGpu(*context, gpu, device, kStep, settings, names, carrierBuffer.buffer())
                                          : pyroAdvectFieldsGpu(*context, gpu, device, kStep, settings, names);
    ASSERT_TRUE(bool(fields)) << what << ": " << fields.message;
    const gpu::GpuStatus velocity = carried ? pyroAdvectVelocityGpu(*context, gpu, device, kStep, settings, carrierBuffer.buffer())
                                            : pyroAdvectVelocityGpu(*context, gpu, device, kStep, settings);
    ASSERT_TRUE(bool(velocity)) << what << ": " << velocity.message;
    const gpu::GpuStatus submitted = context->submitAndWait();
    ASSERT_TRUE(bool(submitted)) << what << ": " << submitted.message;
    const gpu::GpuStatus downloaded = device.download(vk, gpu);
    ASSERT_TRUE(bool(downloaded)) << what << ": " << downloaded.message;

    expectClose(cpu, gpu, what);
}

// Both limiters with a blend are continuous in the corrected value, so float and double cannot
// land on opposite sides of a revert.
PyroAdvectSettings
settingsFor(PyroAdvectionScheme scheme,
            PyroAdvectClamp clamp,
            PyroTraceMethod method,
            bool useCfl)
{
    PyroAdvectSettings s;
    s.extraFields = { "colour" };
    s.fields.scheme = scheme;
    s.fields.clampValues = clamp;
    s.fields.blend = (clamp == PyroAdvectClamp::eRevert) ? 0.1 : 0.;
    s.fields.traceMethod = method;
    s.fields.useCfl = useCfl;
    s.fields.cflCondition = 0.8;

    return s;
}

} // namespace

// Each scheme and limiter, on both velocity voxel sizes, in a constant velocity with CFL steps.
TEST(PyroAdvectGpu, SchemesMatchCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    for (double velocityScale : { 1., 2. }) {
        for (PyroAdvectionScheme scheme : kSchemes) {
            for (PyroAdvectClamp clamp : { PyroAdvectClamp::eNone, PyroAdvectClamp::eClamp, PyroAdvectClamp::eRevert }) {
                const std::string what = schemeName(scheme) + ", clamp " + std::to_string(static_cast<int>(clamp)) + ", velocity scale "
                    + std::to_string(velocityScale);
                expectGpuMatchesCpu(*runtime, Flow::eConstant, velocityScale, settingsFor(scheme, clamp, PyroTraceMethod::eTraceExplicitMidpoint, true),
                                    what);
            }
        }
    }
}

// Each trace method and scheme through a rotation, without CFL steps.
TEST(PyroAdvectGpu, TraceMethodsMatchCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    for (PyroTraceMethod method : kTraceMethods) {
        for (PyroAdvectionScheme scheme : kSchemes) {
            const std::string what = schemeName(scheme) + ", trace method " + std::to_string(static_cast<int>(method));
            expectGpuMatchesCpu(*runtime, Flow::eRotation, 2., settingsFor(scheme, PyroAdvectClamp::eRevert, method, false), what);
        }
    }
}

// Separate velocity settings, a batch of one field and a step limit that binds.
TEST(PyroAdvectGpu, BatchesAndVelocitySettingsMatchCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    PyroAdvectSettings settings = settingsFor(PyroAdvectionScheme::eBFECC, PyroAdvectClamp::eClamp, PyroTraceMethod::eTraceRungeKutta4, true);
    settings.limitBatchSize = true;
    settings.maxBatchSize = 1;
    settings.maxSteps = 2;
    settings.velocityUsesFieldSettings = false;
    settings.velocity = settingsFor(PyroAdvectionScheme::eModifiedMacCormack, PyroAdvectClamp::eRevert, PyroTraceMethod::eTraceRungeKutta3, true)
                            .fields;
    settings.velocity.cflCondition = 0.3;
    expectGpuMatchesCpu(*runtime, Flow::eConstant, 1., settings, "batch of one");
}

// Each scheme, on both velocity voxel sizes, carrying a rotation's fields and velocity by another
// velocity.
TEST(PyroAdvectGpu, CarrierMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    for (double velocityScale : { 1., 2. }) {
        for (PyroAdvectionScheme scheme : kSchemes) {
            const std::string what = schemeName(scheme) + ", carried, velocity scale " + std::to_string(velocityScale);
            expectGpuMatchesCpu(*runtime, Flow::eRotation, velocityScale, settingsFor(scheme, PyroAdvectClamp::eRevert, PyroTraceMethod::eTraceRungeKutta3, false),
                                what, true);
        }
    }
}

// Without a step limit, a huge but finite velocity sample ends its traces once they could have
// crossed the domain on the device as on the CPU. Its square stays within float range, so the
// device's speed is finite too.
TEST(PyroAdvectGpu, HugeFiniteVelocityMatchesCpu)
{
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const auto addHugeVelocity = [](SparseTileField& field) { field.setVelocityValue(0, 10, 10, 6, 1e15f); };
    for (PyroAdvectionScheme scheme : kSchemes) {
        for (PyroTraceMethod method : { PyroTraceMethod::eTraceForwardEuler, PyroTraceMethod::eTraceRungeKutta4 }) {
            const std::string what = schemeName(scheme) + ", huge velocity, trace method " + std::to_string(static_cast<int>(method));
            PyroAdvectSettings settings = settingsFor(scheme, PyroAdvectClamp::eRevert, method, true);
            settings.limitSteps = false;
            expectGpuMatchesCpu(*runtime, Flow::eConstant, 1., settings, what, false, addHugeVelocity);
        }
    }
}

#else // NATRON_HAVE_GPU

TEST(PyroAdvectGpu, SchemesMatchCpu)
{
    reportNoGpu("built without GPU support");
}

#endif // NATRON_HAVE_GPU
