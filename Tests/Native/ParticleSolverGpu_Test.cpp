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
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <QString>

#include "Tests/BaseTest.h"
#include "Tests/CacheMemoryPressureGuard.h"
#include "Tests/Native/NativeGpuParity.h"
#include "Tests/Scene/ShaderManifestTestUtils.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/Geo/GeoKernelGpuRunner.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/Geo/GeoPointTree.h"
#include "Engine/Geo/GeoSdfCollide.h"
#include "Engine/Geo/NanoVdbUpload.h"
#include "Engine/Geo/ParticleGpuState.h"
#include "Engine/GeoDetail.h"
#include "Engine/Kernel/KernelGpuCodegen.h"
#include "Engine/Kernel/KernelParser.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoKernel.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Geometry/VDBFromPolygons.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Network/Kernel/KernelContextNodes.h"
#include "Engine/Nodes/Network/Kernel/KernelNodeLibrary.h"
#include "Engine/Nodes/Network/Kernel/KernelStructureNodes.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Particles/ParticleAttract.h"
#include "Engine/Nodes/Particles/ParticleAxisForce.h"
#include "Engine/Nodes/Particles/ParticleCollide.h"
#include "Engine/Nodes/Particles/ParticleDrag.h"
#include "Engine/Nodes/Particles/ParticleEmit.h"
#include "Engine/Nodes/Particles/ParticleForce.h"
#include "Engine/Nodes/Particles/ParticleForceCommon.h"
#include "Engine/Nodes/Particles/ParticleGpuBirthTables.h"
#include "Engine/Nodes/Particles/ParticleGpuForm.h"
#include "Engine/Nodes/Particles/ParticleInteract.h"
#include "Engine/Nodes/Particles/ParticleKernel.h"
#include "Engine/Nodes/Particles/ParticleKernelGraph.h"
#include "Engine/Nodes/Particles/ParticleKill.h"
#include "Engine/Nodes/Particles/ParticleNoise.h"
#include "Engine/Nodes/Particles/ParticleSolverBegin.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/Nodes/Particles/ParticleSpeedLimit.h"
#include "Engine/Nodes/Particles/ParticleWind.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#ifdef NATRON_HAVE_GPU
#include "Gpu/GpuTestSelector.h"

#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Gpu/GpuSizeClass.h"
#include "Engine/GpuContext.h"
#endif

NATRON_NAMESPACE_USING

namespace {

const GeoIndex kPoints = 10000;
const int kSteps = 24;
const float kDt = 1.f / 48.f;
const double kRelative = 1e-4;
const double kDriftRelative = 1e-2;

GeoAttribute&
addPointAttribute(GeoDetailBuilder& builder,
                  const char* name,
                  GeoStorageEnum storage,
                  int tupleSize,
                  GeoTypeInfoEnum typeInfo = eGeoTypeInfoNone)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = storage;
    desc.tupleSize = tupleSize;
    desc.typeInfo = typeInfo;

    return builder.addAttribute(eGeoAttribClassPoint, desc);
}

// Particles with every particle attribute, some massless, some immortal, some already dead and
// many dying within kSteps, plus resident and host-only attributes of their own.
GeoDetail
makeParticles(bool precision64 = false)
{
    std::mt19937 random(7);
    std::uniform_real_distribution<float> unit(0.f, 1.f);
    GeoDetailBuilder builder;
    builder.setPointPrecision64(precision64);
    const GeoOffset first = builder.appendPoints(kPoints);
    for (GeoIndex i = 0; i < kPoints; ++i) {
        builder.setPointPosition(first + i, 20. * unit(random) - 10., 20. * unit(random) - 10., 4. * unit(random) - 2.);
    }
    GeoAttribute* v = &addPointAttribute(builder, kGeoParticleAttrVelocity, eGeoStorageFloat32, 3, eGeoTypeInfoVector);
    GeoAttribute* mass = &addPointAttribute(builder, kGeoParticleAttrMass, eGeoStorageFloat32, 1);
    GeoAttribute* life = &addPointAttribute(builder, kGeoParticleAttrLife, eGeoStorageFloat32, 1);
    GeoAttribute* dead = &addPointAttribute(builder, kGeoParticleAttrDead, eGeoStorageInt32, 1);
    GeoAttribute* temperature = &addPointAttribute(builder, "temperature", eGeoStorageFloat32, 1);
    GeoAttribute* flavour = &addPointAttribute(builder, "flavour", eGeoStorageInt32, 1);
    GeoAttribute* colour = &addPointAttribute(builder, "Cd", eGeoStorageFloat32, 3, eGeoTypeInfoColour);
    GeoAttribute* label = &addPointAttribute(builder, "label", eGeoStorageString, 1);
    for (GeoIndex i = 0; i < kPoints; ++i) {
        const std::size_t offset = (std::size_t)(first + i);
        const float velocity[3] = { 4.f * unit(random) - 2.f, 6.f * unit(random), 4.f * unit(random) - 2.f };
        v->setTuple<float>(offset, std::span<const float>(velocity, 3));
        mass->set<float>(offset, (i % 97 == 0) ? 0.f : 0.5f + 1.5f * unit(random));
        life->set<float>(offset, (i % 5 == 0) ? std::numeric_limits<float>::infinity() : 0.05f + 0.6f * unit(random));
        dead->set<std::int32_t>(offset, (i % 113 == 0) ? 1 : 0);
        temperature->set<float>(offset, 300.f * unit(random));
        flavour->set<std::int32_t>(offset, (std::int32_t)(i * 31 % 17));
        const float cd[3] = { unit(random), unit(random), unit(random) };
        colour->setTuple<float>(offset, std::span<const float>(cd, 3));
        label->setString(offset, "p" + std::to_string(i % 23));
    }

    return builder.finish();
}

// source with a 64-bit scale, which stays on the host, and a point group of every third point.
GeoDetail
withScaleAndGroup(const GeoDetail& source)
{
    std::mt19937 random(11);
    std::uniform_real_distribution<double> unit(0., 1.);
    GeoDetailBuilder builder { GeoDetail(source) };
    GeoAttribute& weight = addPointAttribute(builder, "weight", eGeoStorageFloat64, 1);
    GeoElementGroup& chosen = builder.addGroup(eGeoAttribClassPoint, "chosen");
    builder.detail().pointMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
        weight.set<double>((std::size_t)offset, 2. * unit(random) - 0.5);
        if (index % 3 == 0) {
            chosen.add(offset);
        }
    });

    return builder.finish();
}

// Particles with only positions, velocities, masses and the group "chosen": no life, so no dead.
GeoDetail
makeBareParticles()
{
    std::mt19937 random(5);
    std::uniform_real_distribution<float> unit(0.f, 1.f);
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(kPoints);
    GeoAttribute& v = addPointAttribute(builder, kGeoParticleAttrVelocity, eGeoStorageFloat32, 3, eGeoTypeInfoVector);
    GeoAttribute& mass = addPointAttribute(builder, kGeoParticleAttrMass, eGeoStorageFloat32, 1);
    GeoElementGroup& chosen = builder.addGroup(eGeoAttribClassPoint, "chosen");
    for (GeoIndex i = 0; i < kPoints; ++i) {
        const GeoOffset offset = first + i;
        builder.setPointPosition(offset, 20. * unit(random) - 10., 20. * unit(random) - 10., 4. * unit(random) - 2.);
        const float velocity[3] = { 4.f * unit(random) - 2.f, 6.f * unit(random), 4.f * unit(random) - 2.f };
        v.setTuple<float>((std::size_t)offset, std::span<const float>(velocity, 3));
        mass.set<float>((std::size_t)offset, 1.f);
        if (i % 4 == 1) {
            chosen.add(offset);
        }
    }

    return builder.finish();
}

// The force of step s on the live particles of detail, three floats per particle in point order,
// different for every particle so that a particle out of place shows.
std::vector<float>
forcesFor(const GeoDetail& detail,
          int s)
{
    const GeoAttribute* id = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrId);
    std::vector<float> forces;
    forces.reserve((std::size_t)detail.pointCount() * 3);
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        const float k = id ? (float)id->get<std::int32_t>((std::size_t)offset) : 0.f;
        forces.push_back(std::sin(0.37f * k + (float)s));
        forces.push_back(-9.8f + std::cos(0.11f * k));
        forces.push_back(3.f * std::sin(0.05f * k - (float)s));
    });

    return forces;
}

void
setCpuForces(GeoDetailBuilder& builder,
             const std::vector<float>& forces)
{
    GeoAttribute* force = builder.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrForce);
    ASSERT_TRUE(force != nullptr);
    std::size_t at = 0;
    builder.detail().pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        force->setTuple<float>((std::size_t)offset, std::span<const float>(forces.data() + at, 3));
        at += 3;
    });
}

// Equal infinities and two NaNs match, since their difference is NaN however close the values are.
bool
closeEnough(float expected,
            float got,
            double scale,
            double relative = kRelative)
{
    if (std::isnan(expected) || std::isnan(got)) {
        return std::isnan(expected) && std::isnan(got);
    }
    if (std::isinf(expected) || std::isinf(got)) {
        return expected == got;
    }

    return std::fabs((double)expected - (double)got) <= relative * std::max(scale, std::fabs((double)expected));
}

// Up to driftingParticles particles may miss kRelative, though never kDriftRelative.
void
expectSameParticles(const GeoDetail& cpu,
                    const GeoDetail& gpu,
                    const std::string& what,
                    std::size_t driftingParticles = 0)
{
    ASSERT_EQ(cpu.pointCount(), gpu.pointCount()) << what;
    const std::size_t n = (std::size_t)cpu.pointCount();
    ASSERT_EQ(n, cpu.elementOffsetSize(eGeoAttribClassPoint)) << what;
    ASSERT_EQ(n, gpu.elementOffsetSize(eGeoAttribClassPoint)) << what;
    std::vector<char> drifted(n, 0);
    for (std::size_t a = 0; a < cpu.attributeCount(eGeoAttribClassPoint); ++a) {
        const GeoAttribute& expected = cpu.attribute(eGeoAttribClassPoint, a);
        const GeoAttribute* got = gpu.findAttribute(eGeoAttribClassPoint, expected.name());
        ASSERT_TRUE(got != nullptr) << what << ": " << expected.name();
        ASSERT_EQ(expected.storage(), got->storage()) << what << ": " << expected.name();
        ASSERT_EQ(expected.tupleSize(), got->tupleSize()) << what << ": " << expected.name();
        const std::size_t values = n * (std::size_t)expected.tupleSize();
        if (expected.storage() == eGeoStorageFloat32) {
            std::vector<float> e(values);
            std::vector<float> g(values);
            expected.copyDense<float>(0, n, std::span<float>(e));
            got->copyDense<float>(0, n, std::span<float>(g));
            std::size_t mismatches = 0;
            std::size_t first = 0;
            for (std::size_t i = 0; i < values; ++i) {
                if (closeEnough(e[i], g[i], 1.)) {
                    continue;
                }
                if ((driftingParticles > 0) && closeEnough(e[i], g[i], 1., kDriftRelative)) {
                    drifted[i / (std::size_t)expected.tupleSize()] = 1;
                } else {
                    if (mismatches++ == 0) {
                        first = i;
                    }
                }
            }
            EXPECT_EQ(0u, mismatches) << what << ": " << expected.name() << " first at " << first << " cpu " << e[first] << " gpu "
                                      << g[first];
        } else if (expected.storage() == eGeoStorageInt32) {
            std::vector<std::int32_t> e(values);
            std::vector<std::int32_t> g(values);
            expected.copyDense<std::int32_t>(0, n, std::span<std::int32_t>(e));
            got->copyDense<std::int32_t>(0, n, std::span<std::int32_t>(g));
            EXPECT_TRUE(e == g) << what << ": " << expected.name();
        } else if (expected.storage() == eGeoStorageString) {
            std::size_t mismatches = 0;
            for (std::size_t i = 0; i < n; ++i) {
                if (expected.getString(i) != got->getString(i)) {
                    ++mismatches;
                }
            }
            EXPECT_EQ(0u, mismatches) << what << ": " << expected.name();
        }
    }
    EXPECT_LE((std::size_t)std::count(drifted.begin(), drifted.end(), 1), driftingParticles) << what << ": particles past the tolerance";
}

#ifdef NATRON_HAVE_GPU

// Writes forces, in live point order, into the force columns of state.
bool
uploadForces(ParticleGpuState& state,
             const std::vector<float>& forces)
{
    std::string error;
    EXPECT_TRUE(state.syncCounts(&error)) << error;
    EXPECT_EQ(forces.size(), state.liveBound() * 3);
    if (forces.size() != state.liveBound() * 3) {
        return false;
    }
    gpu::GpuRuntime& runtime = state.runtime();
    std::size_t at = 0;
    for (std::size_t i = 0; i < state.chunkCount(); ++i) {
        const ParticleGpuChunk chunk = state.chunk(i);
        for (int c = 0; c < 3 && chunk.bound > 0; ++c) {
            std::vector<float> component(chunk.bound);
            for (std::size_t e = 0; e < chunk.bound; ++e) {
                component[e] = forces[(at + e) * 3 + (std::size_t)c];
            }
            const int column = state.column(kGeoParticleAttrForce, c);
            gpu::TimelineValue done;
            gpu::GpuStatus s = runtime.upload(gpu::HostRange { component.data(), VkDeviceSize(component.size() * sizeof(float)) }, *chunk.data,
                                              VkDeviceSize(column) * chunk.capacity * sizeof(float), done);
            if (s) {
                s = runtime.wait(done);
            }
            EXPECT_TRUE(bool(s)) << s.message;
            if (!s) {
                return false;
            }
        }
        at += chunk.bound;
    }

    return true;
}

// kSteps steps of source on the CPU and on the GPU under the same forces, compared at the end.
void
expectStepsMatch(gpu::GpuRuntime& runtime,
                 const GeoDetail& source,
                 GeoParticleIntegratorEnum integrator,
                 bool planar,
                 const std::string& what,
                 std::size_t minChunks = 1)
{
    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime, source, &error);
    ASSERT_TRUE(state != nullptr) << what << ": " << error;
    EXPECT_GE(state->chunkCount(), minChunks) << what;

    GeoDetailBuilder cpu { GeoDetail(source) };
    GeoParticles::prepare(cpu);
    for (int s = 0; s < kSteps; ++s) {
        const std::vector<float> forces = forcesFor(cpu.detail(), s);
        setCpuForces(cpu, forces);
        ASSERT_TRUE(uploadForces(*state, forces)) << what << " step " << s;
        GeoParticles::step(cpu, integrator, kDt, planar);
        ASSERT_EQ(eParticleGpuDone, state->step(integrator, kDt, planar, std::function<bool()>(), &error)) << what << " step " << s << ": "
                                                                                                           << error;
    }
    const GeoDetail expected = cpu.finish();
    EXPECT_GT(expected.pointCount(), kPoints / 10) << what;
    EXPECT_LT(expected.pointCount(), kPoints * 3 / 4) << what;
    GeoDetail got;
    ASSERT_TRUE(state->readback(&got, &error)) << what << ": " << error;
    expectSameParticles(expected, got, what);
}

typedef std::function<bool(GeoDetailBuilder& builder, std::string* error)> CpuBody;
typedef std::function<ParticleGpuStatusEnum(ParticleGpuState& state, gpu::GpuRecordContext& context, std::string* error)> GpuBody;

// One substep of source with a body on the CPU and the body's GPU form recorded before the step,
// compared after it.
void
expectBodyMatches(gpu::GpuRuntime& runtime,
                  const GeoDetail& source,
                  const CpuBody& cpuBody,
                  const GpuBody& gpuBody,
                  const std::vector<GeoAttributeDesc>& ensure,
                  const std::string& what)
{
    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime, source, &error, ensure);
    ASSERT_TRUE(state != nullptr) << what << ": " << error;

    GeoDetailBuilder cpu { GeoDetail(source) };
    GeoParticles::prepare(cpu);
    ASSERT_TRUE(cpuBody(cpu, &error)) << what << ": " << error;
    GeoParticles::step(cpu, eGeoParticleIntegratorSymplecticEuler, kDt, false);

    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus st = runtime.newRecordContext(context);
    ASSERT_TRUE(bool(st) && context != nullptr) << what << ": " << st.message;
    ASSERT_EQ(eParticleGpuDone, gpuBody(*state, *context, &error)) << what << ": " << error;
    ASSERT_EQ(eParticleGpuDone, state->recordStep(*context, eGeoParticleIntegratorSymplecticEuler, kDt, false, &error)) << what << ": " << error;
    st = context->submitAndWait();
    ASSERT_TRUE(bool(st)) << what << ": " << st.message;

    const GeoDetail expected = cpu.finish();
    GeoDetail got;
    ASSERT_TRUE(state->readback(&got, &error)) << what << ": " << error;
    expectSameParticles(expected, got, what);
}

// Both forms of a force node fail, as for a scale attribute of text.
void
expectBothFail(gpu::GpuRuntime& runtime,
               const GeoDetail& source,
               const CpuBody& cpuBody,
               const GpuBody& gpuBody,
               const std::string& what)
{
    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime, source, &error);
    ASSERT_TRUE(state != nullptr) << what << ": " << error;
    GeoDetailBuilder cpu { GeoDetail(source) };
    GeoParticles::prepare(cpu);
    EXPECT_FALSE(cpuBody(cpu, &error)) << what;
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus st = runtime.newRecordContext(context);
    ASSERT_TRUE(bool(st) && context != nullptr) << what << ": " << st.message;
    std::string gpuError;
    EXPECT_EQ(eParticleGpuFailed, gpuBody(*state, *context, &gpuError)) << what;
    EXPECT_EQ(error, gpuError) << what;
}

// A dense cluster of particles with a pscale of storage, masses, a scale attribute "weight", the
// group "chosen", some coincident pairs and some particles that do not interact.
GeoDetail
makeCluster(GeoIndex count,
            GeoStorageEnum pscaleStorage)
{
    std::mt19937 random(13);
    std::uniform_real_distribution<float> unit(0.f, 1.f);
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(count);
    GeoAttribute& v = addPointAttribute(builder, kGeoParticleAttrVelocity, eGeoStorageFloat32, 3, eGeoTypeInfoVector);
    GeoAttribute& mass = addPointAttribute(builder, kGeoParticleAttrMass, eGeoStorageFloat32, 1);
    GeoAttribute& pscale = addPointAttribute(builder, kGeoParticleAttrPscale, pscaleStorage, 1);
    GeoAttribute& weight = addPointAttribute(builder, "weight", eGeoStorageFloat32, 1);
    GeoElementGroup& chosen = builder.addGroup(eGeoAttribClassPoint, "chosen");
    double p[3] = { 0., 0., 0. };
    for (GeoIndex i = 0; i < count; ++i) {
        const GeoOffset offset = first + i;
        const std::size_t o = (std::size_t)offset;
        if (i % 50 != 1) {
            for (double& c : p) {
                c = 2. * unit(random) - 1.;
            }
        }
        builder.setPointPosition(offset, p[0], p[1], p[2]);
        const float velocity[3] = { unit(random), unit(random), unit(random) };
        v.setTuple<float>(o, std::span<const float>(velocity, 3));
        mass.set<float>(o, (i % 97 == 5) ? 0.f : 0.5f + unit(random));
        const bool negative = (i % 61 == 7);
        switch (pscaleStorage) {
        case eGeoStorageInt32:
            pscale.set<std::int32_t>(o, negative ? -1 : 1 + (std::int32_t)(i % 2));
            break;
        case eGeoStorageFloat64:
            pscale.set<double>(o, negative ? -1. : 0.5 + (double)unit(random));
            break;
        case eGeoStorageString:
            pscale.setString(o, "1");
            break;
        default:
            pscale.set<float>(o, negative ? -1.f : 0.5f + unit(random));
            break;
        }
        weight.set<float>(o, 0.5f + unit(random));
        if (i % 7 != 3) {
            chosen.add(offset);
        }
    }

    return builder.finish();
}

// The force of every point of detail, three floats per point in point order.
std::vector<float>
pointForces(const GeoDetail& detail)
{
    const GeoAttribute* force = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrForce);
    const std::size_t n = detail.elementOffsetSize(eGeoAttribClassPoint);
    std::vector<float> out(force ? n * 3 : 0);
    if (force) {
        force->copyDense<float>(0, n, std::span<float>(out));
    }

    return out;
}

void
cpuInteractionForces(const GeoDetail& source,
                     const ParticleForceCommonParams& common,
                     const ParticleInteractParams& params,
                     std::vector<float>* forces,
                     const std::string& what)
{
    std::string error;
    GeoDetailBuilder cpu { GeoDetail(source) };
    GeoParticles::prepare(cpu);
    ParticleForceResult result;
    ASSERT_TRUE(ParticleInteract::apply(cpu, common, params, &result, &error)) << what << ": " << error;
    *forces = pointForces(cpu.finish());
}

// ParticleInteract's forces recorded on the GPU, read back before any step.
void
gpuInteractionForces(gpu::GpuRuntime& runtime,
                     const GeoDetail& source,
                     const ParticleForceCommonParams& common,
                     const ParticleInteractParams& params,
                     std::size_t minChunks,
                     std::vector<float>* forces,
                     const std::string& what)
{
    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime, source, &error);
    ASSERT_TRUE(state != nullptr) << what << ": " << error;
    EXPECT_GE(state->chunkCount(), minChunks) << what;
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus st = runtime.newRecordContext(context);
    ASSERT_TRUE(bool(st) && context != nullptr) << what << ": " << st.message;
    ASSERT_EQ(eParticleGpuDone, ParticleInteract::recordGpu(*state, *context, common, params, &error)) << what << ": " << error;
    st = context->submitAndWait();
    ASSERT_TRUE(bool(st)) << what << ": " << st.message;
    GeoDetail got;
    ASSERT_TRUE(state->readback(&got, &error)) << what << ": " << error;
    *forces = pointForces(got);
}

// The GPU sums in float where the CPU sums in double, so each force may differ by the rounding of
// its sum, which scale, the largest single push, bounds from below.
void
expectSameForces(const std::vector<float>& cpu,
                 const std::vector<float>& gpu,
                 double scale,
                 const std::string& what)
{
    ASSERT_EQ(cpu.size(), gpu.size()) << what;
    std::size_t mismatches = 0;
    std::size_t first = 0;
    for (std::size_t i = 0; i < cpu.size(); ++i) {
        if (!closeEnough(cpu[i], gpu[i], scale)) {
            if (mismatches++ == 0) {
                first = i;
            }
        }
    }
    EXPECT_EQ(0u, mismatches) << what << ": first at " << first << " cpu " << (cpu.empty() ? 0.f : cpu[first]) << " gpu "
                              << (gpu.empty() ? 0.f : gpu[first]);
}

// Every push and pull is equal and opposite, so the forces sum to about 0.
void
expectForcesCancel(const std::vector<float>& forces,
                   const std::string& what)
{
    for (std::size_t c = 0; c < 3; ++c) {
        double sum = 0.;
        double magnitude = 0.;
        for (std::size_t i = c; i < forces.size(); i += 3) {
            sum += forces[i];
            magnitude += std::fabs(forces[i]);
        }
        EXPECT_LE(std::fabs(sum), kRelative * magnitude + 1e-6) << what << " component " << c;
    }
}

std::size_t
nonZeroForces(const std::vector<float>& forces)
{
    std::size_t n = 0;
    for (std::size_t i = 0; i + 2 < forces.size(); i += 3) {
        if (forces[i] != 0.f || forces[i + 1] != 0.f || forces[i + 2] != 0.f) {
            ++n;
        }
    }

    return n;
}

#endif // NATRON_HAVE_GPU

const char*
integratorName(GeoParticleIntegratorEnum integrator)
{
    switch (integrator) {
    case eGeoParticleIntegratorEuler:
        return "Euler";
    case eGeoParticleIntegratorSymplecticEuler:
        return "SymplecticEuler";
    case eGeoParticleIntegratorConstantAcceleration:
    default:
        return "ConstantAcceleration";
    }
}

} // namespace

class ParticleSolverGpuTest
    : public BaseTest {
};

TEST_F(ParticleSolverGpuTest, StepsMatchTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoDetail source = makeParticles();
    for (GeoParticleIntegratorEnum integrator :
         { eGeoParticleIntegratorEuler, eGeoParticleIntegratorSymplecticEuler, eGeoParticleIntegratorConstantAcceleration }) {
        for (bool planar : { false, true }) {
            expectStepsMatch(runtime->runtime(), source, integrator, planar,
                             std::string(integratorName(integrator)) + (planar ? " 2D" : " 3D"));
        }
    }
#endif
}

TEST_F(ParticleSolverGpuTest, ChunksKeepTheOrderOfRemoveDead)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoDetail source = makeParticles();
    std::string error;
    std::size_t columns = 0;
    {
        std::unique_ptr<ParticleGpuState> whole = ParticleGpuState::upload(runtime->runtime(), source, &error);
        ASSERT_TRUE(whole != nullptr) << error;
        columns = whole->columns().size();
    }
    const std::uint64_t pageBytes = std::uint64_t(columns) * 4u * kGeoPageSize;
    std::uint64_t limit = pageBytes;
    while (gpu::largestSizeWithin(limit) < pageBytes) {
        limit += pageBytes / 8 + 1;
    }
    gpu::GpuRecordContext::setMaxStorageBufferBytesForTests(limit);
    expectStepsMatch(runtime->runtime(), source, eGeoParticleIntegratorSymplecticEuler, false, "chunked", 2);
    gpu::GpuRecordContext::setMaxStorageBufferBytesForTests(0);
#endif
}

TEST_F(ParticleSolverGpuTest, DeathsKeepOrderAndIds)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(kPoints);
    GeoAttribute& lives = addPointAttribute(builder, kGeoParticleAttrLife, eGeoStorageFloat32, 1);
    for (GeoIndex i = 0; i < kPoints; ++i) {
        builder.setPointPosition(first + i, (double)i, 0., 0.);
        lives.set<float>((std::size_t)(first + i), (i % 3 == 1 || i % 251 == 0) ? 0.f : 1.f);
    }
    const GeoDetail source = builder.finish();
    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime->runtime(), source, &error);
    ASSERT_TRUE(state != nullptr) << error;
    ASSERT_EQ(eParticleGpuDone, state->step(eGeoParticleIntegratorEuler, kDt, false, std::function<bool()>(), &error)) << error;
    GeoDetail gpu;
    ASSERT_TRUE(state->readback(&gpu, &error)) << error;

    GeoDetailBuilder cpu { GeoDetail(source) };
    GeoParticles::step(cpu, eGeoParticleIntegratorEuler, kDt);
    const GeoDetail expected = cpu.finish();
    ASSERT_LT(expected.pointCount(), kPoints);
    expectSameParticles(expected, gpu, "deaths");

    const GeoAttribute* ids = gpu.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrId);
    ASSERT_TRUE(ids != nullptr);
    std::int32_t previous = -1;
    bool increasing = true;
    gpu.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        const std::int32_t id = ids->get<std::int32_t>((std::size_t)offset);
        increasing = increasing && id > previous && (id % 3 != 1) && (id % 251 != 0);
        previous = id;
    });
    EXPECT_TRUE(increasing);
#endif
}

#ifdef NATRON_HAVE_GPU
namespace {

// source with a detail attribute, an empty primitive attribute and an edge group, and with
// primitives a polygon of immortal points and one that loses a point already dead. Points that
// are multiples of 5 are immortal and multiples of 113 start dead.
GeoDetail
withHostOnlyParts(const GeoDetail& source,
                  bool primitives)
{
    GeoDetailBuilder builder { GeoDetail(source) };
    GeoAttributeDesc seed { "seed", eGeoStorageInt32, 1, eGeoTypeInfoNone, false };
    builder.addAttribute(eGeoAttribClassDetail, seed).set<std::int32_t>(0, 42);
    GeoAttributeDesc material { "material", eGeoStorageString, 1, eGeoTypeInfoNone, false };
    (void)builder.addAttribute(eGeoAttribClassPrimitive, material);
    GeoEdgeGroup& edges = builder.addEdgeGroup("seams");
    (void)edges.add(0, 5);
    (void)edges.add(5, 10);
    (void)edges.add(200, 7000);
    if (primitives) {
        const GeoOffset kept[3] = { 5, 10, 15 };
        (void)builder.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(kept, 3));
        const GeoOffset losing[3] = { 113, 120, 125 };
        (void)builder.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(losing, 3));
    }

    return builder.finish();
}

// What readback gives when the dead are deleted from state's source the way the CPU removes them
// and each resident attribute is then taken from got whole.
GeoDetail
deletedTheDeadOf(const ParticleGpuState& state,
                 const GeoDetail& got)
{
    const GeoDetail& source = state.source();
    const GeoAttribute* sourceIds = source.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrId);
    const GeoAttribute* gotIds = got.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrId);
    std::set<std::int32_t> alive;
    got.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) { alive.insert(gotIds->get<std::int32_t>((std::size_t)offset)); });
    std::vector<GeoOffset> dead;
    source.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        if (alive.count(sourceIds->get<std::int32_t>((std::size_t)offset)) == 0) {
            dead.push_back(offset);
        }
    });
    GeoDetailBuilder builder { GeoDetail(source) };
    builder.deletePoints(std::span<const GeoOffset>(dead), eGeoPointDeleteDegenerate);
    builder.defragment();
    const std::size_t n = (std::size_t)got.pointCount();
    for (std::size_t i = 0; i < source.attributeCount(eGeoAttribClassPoint); ++i) {
        const GeoAttribute& attribute = source.attribute(eGeoAttribClassPoint, i);
        if (state.column(attribute.name(), 0) < 0) {
            continue;
        }
        const GeoAttribute& from = *got.findAttribute(eGeoAttribClassPoint, attribute.name());
        GeoAttribute& to = (attribute.name() == GeoDetail::kPositionName) ? builder.positionForWriting()
                                                                          : *builder.attributeForWriting(eGeoAttribClassPoint, attribute.name());
        const std::size_t values = n * (std::size_t)attribute.tupleSize();
        if (attribute.storage() == eGeoStorageFloat32) {
            std::vector<float> v(values);
            from.copyDense<float>(0, n, std::span<float>(v));
            to.scatterDense<float>(0, n, std::span<const float>(v));
        } else {
            std::vector<std::int32_t> v(values);
            from.copyDense<std::int32_t>(0, n, std::span<std::int32_t>(v));
            to.scatterDense<std::int32_t>(0, n, std::span<const std::int32_t>(v));
        }
    }

    return builder.finish();
}

void
expectSameDetail(const GeoDetail& expected,
                 const GeoDetail& got,
                 const std::string& what)
{
    for (int c = 0; c < kGeoAttribClassCount; ++c) {
        const GeoAttribClassEnum cls = (GeoAttribClassEnum)c;
        ASSERT_EQ(expected.attributeCount(cls), got.attributeCount(cls)) << what << ": class " << c;
        for (std::size_t i = 0; i < expected.attributeCount(cls); ++i) {
            EXPECT_EQ(expected.attribute(cls, i).name(), got.attribute(cls, i).name()) << what << ": class " << c << " #" << i;
            EXPECT_EQ(expected.attribute(cls, i).contentHash(), got.attribute(cls, i).contentHash())
                << what << ": " << expected.attribute(cls, i).name();
        }
        EXPECT_EQ(expected.elementOffsetSize(cls), got.elementOffsetSize(cls)) << what << ": class " << c;
    }
    for (int c = eGeoAttribClassPoint; c <= eGeoAttribClassPrimitive; ++c) {
        const GeoAttribClassEnum cls = (GeoAttribClassEnum)c;
        ASSERT_TRUE(expected.groupNames(cls) == got.groupNames(cls)) << what << ": class " << c;
        for (const std::string& name : expected.groupNames(cls)) {
            EXPECT_EQ(expected.findGroup(cls, name)->contentHash(), got.findGroup(cls, name)->contentHash()) << what << ": " << name;
        }
    }
    ASSERT_TRUE(expected.edgeGroupNames() == got.edgeGroupNames()) << what;
    for (const std::string& name : expected.edgeGroupNames()) {
        EXPECT_EQ(expected.findEdgeGroup(name)->contentHash(), got.findEdgeGroup(name)->contentHash()) << what << ": " << name;
    }
    EXPECT_EQ(expected.primitiveCount(), got.primitiveCount()) << what;
    EXPECT_EQ(expected.contentHash(), got.contentHash()) << what;
}

} // namespace
#endif

TEST_F(ParticleSolverGpuTest, ReadbackMatchesDeletingTheDead)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    for (bool primitives : { false, true }) {
        const std::string what = primitives ? "with primitives" : "points only";
        const GeoDetail source = withHostOnlyParts(withScaleAndGroup(makeParticles()), primitives);
        std::string error;
        std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime->runtime(), source, &error);
        ASSERT_TRUE(state != nullptr) << what << ": " << error;
        GeoDetail untouched;
        ASSERT_TRUE(state->readback(&untouched, &error)) << what << ": " << error;
        expectSameDetail(deletedTheDeadOf(*state, untouched), untouched, what + ", before a step");
        for (int s = 0; s < 4; ++s) {
            ASSERT_EQ(eParticleGpuDone, state->step(eGeoParticleIntegratorSymplecticEuler, 4.f * kDt, false, std::function<bool()>(), &error))
                << what << ": " << error;
        }
        GeoDetail got;
        ASSERT_TRUE(state->readback(&got, &error)) << what << ": " << error;
        ASSERT_LT(got.pointCount(), state->source().pointCount()) << what;
        expectSameDetail(deletedTheDeadOf(*state, got), got, what);
        if (primitives) {
            EXPECT_EQ(1, got.primitiveCount()) << what;
        }
    }
#endif
}

TEST_F(ParticleSolverGpuTest, ReadbackProfileSplitsItsTime)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime->runtime(), withScaleAndGroup(makeParticles()), &error);
    ASSERT_TRUE(state != nullptr) << error;
    ASSERT_EQ(eParticleGpuDone, state->step(eGeoParticleIntegratorEuler, kDt, false, std::function<bool()>(), &error)) << error;
    GeoDetail got;
    ASSERT_TRUE(state->readback(&got, &error)) << error;
    const ParticleGpuTransferProfile& profile = state->profile();
    EXPECT_GT(profile.readbackMs, 0.);
    EXPECT_GT(profile.readbackSyncMs, 0.);
    EXPECT_GT(profile.readbackDmaMs, 0.);
    EXPECT_GT(profile.readbackBuildMs, 0.);
    const double parts = profile.readbackSyncMs + profile.readbackDmaMs + profile.readbackBuildMs;
    EXPECT_NEAR(profile.readbackMs, parts, 0.1 * profile.readbackMs);
#endif
}

TEST_F(ParticleSolverGpuTest, SixtyFourBitPositionsStayOnTheCpu)
{
    const GeoDetail source = makeParticles(true);
    std::string reason;
    EXPECT_FALSE(ParticleGpuState::accepts(source, &reason));
    EXPECT_FALSE(reason.empty());
#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    std::string error;
    EXPECT_TRUE(ParticleGpuState::upload(runtime->runtime(), source, &error) == nullptr);
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(ParticleGpuState::accepts(makeParticles(false), &reason)) << reason;
#endif
}

TEST_F(ParticleSolverGpuTest, PointNumbersKeepForcesOnTheCpu)
{
    std::string reason;
    EXPECT_TRUE(ParticleGpu::patternRunsOnGpu("", &reason));
    EXPECT_TRUE(ParticleGpu::patternRunsOnGpu("chosen ^@flavour<5 !chosen *", &reason));
    EXPECT_FALSE(ParticleGpu::patternRunsOnGpu("chosen 0-10", &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(ParticleGpu::patternRunsOnGpu("^!7", &reason));
}

TEST_F(ParticleSolverGpuTest, ForceNodesMatchTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoDetail source = withScaleAndGroup(makeParticles());

    ParticleForceParams force;
    force.gravity = { 0., -9.8, 0.5 };
    force.force = { 1.5, 0.25, -2. };
    ParticleWindParams wind;
    wind.wind = { 3., -1., 0.5 };
    wind.airResistance = 0.7;
    ParticleDragParams drag;
    drag.drag = 0.6;
    ParticleAxisForceParams axis;
    axis.center = { 1., 0., -0.5 };
    axis.axis = { 0.2, 1., 0.3 };
    axis.radius = 4.;
    axis.falloff = 3.;
    axis.orbitSpeed = 2.;
    axis.suctionSpeed = 0.75;
    axis.liftSpeed = 1.25;
    axis.airResistance = 0.8;
    ParticleSpeedLimitParams limit;
    limit.minimumSpeed = 1.5;
    limit.maximumSpeed = 3.;

    struct Node {
        const char* name;
        std::function<CpuBody(const ParticleForceCommonParams&)> cpu;
        std::function<GpuBody(const ParticleForceCommonParams&)> gpu;
    };
    const std::vector<Node> nodes = {
        { "ParticleForce",
          [&](const ParticleForceCommonParams& c) -> CpuBody {
              return [&force, c](GeoDetailBuilder& b, std::string* e) { ParticleForceResult r; return ParticleForce::apply(b, c, force, &r, e); };
          },
          [&](const ParticleForceCommonParams& c) -> GpuBody {
              return [&force, c](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleForce::recordGpu(st, x, c, force, e); };
          } },
        { "ParticleWind",
          [&](const ParticleForceCommonParams& c) -> CpuBody {
              return [&wind, c](GeoDetailBuilder& b, std::string* e) { ParticleForceResult r; return ParticleWind::apply(b, c, wind, &r, e); };
          },
          [&](const ParticleForceCommonParams& c) -> GpuBody {
              return [&wind, c](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleWind::recordGpu(st, x, c, wind, e); };
          } },
        { "ParticleDrag",
          [&](const ParticleForceCommonParams& c) -> CpuBody {
              return [&drag, c](GeoDetailBuilder& b, std::string* e) { ParticleForceResult r; return ParticleDrag::apply(b, c, drag, &r, e); };
          },
          [&](const ParticleForceCommonParams& c) -> GpuBody {
              return [&drag, c](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleDrag::recordGpu(st, x, c, drag, e); };
          } },
        { "ParticleAxisForce",
          [&](const ParticleForceCommonParams& c) -> CpuBody {
              return [&axis, c](GeoDetailBuilder& b, std::string* e) { ParticleForceResult r; return ParticleAxisForce::apply(b, c, axis, &r, e); };
          },
          [&](const ParticleForceCommonParams& c) -> GpuBody {
              return [&axis, c](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleAxisForce::recordGpu(st, x, c, axis, e); };
          } },
        { "ParticleSpeedLimit",
          [&](const ParticleForceCommonParams& c) -> CpuBody {
              return [&limit, c](GeoDetailBuilder& b, std::string* e) { ParticleForceResult r; return ParticleSpeedLimit::apply(b, c, limit, &r, e); };
          },
          [&](const ParticleForceCommonParams& c) -> GpuBody {
              return [&limit, c](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleSpeedLimit::recordGpu(st, x, c, limit, e); };
          } },
    };
    // A named group, resident float and int comparisons with removal and negation, and a
    // comparison on text, which stays on the host.
    const char* const groups[] = { "", "chosen", "@temperature>150.5 ^@flavour<5", "!chosen ^@label==p3 @flavour==7", "* ^@mass<=0.9" };
    // Resident float and int scales and a 64-bit one uploaded per point.
    const char* const scales[] = { "", "temperature", " flavour ", "weight" };
    for (const Node& node : nodes) {
        for (const char* group : groups) {
            for (const char* scale : scales) {
                ParticleForceCommonParams common;
                common.group = group;
                common.scaleAttribute = scale;
                expectBodyMatches(runtime->runtime(), source, node.cpu(common), node.gpu(common), {},
                                  std::string(node.name) + " group '" + group + "' scale '" + scale + "'");
            }
        }
        ParticleForceCommonParams disabled;
        disabled.enable = false;
        disabled.group = "chosen";
        expectBodyMatches(runtime->runtime(), source, node.cpu(disabled), node.gpu(disabled), {}, std::string(node.name) + " disabled");
        ParticleForceCommonParams text;
        text.scaleAttribute = "label";
        expectBothFail(runtime->runtime(), source, node.cpu(text), node.gpu(text), std::string(node.name) + " text scale");
        ParticleForceCommonParams missing;
        missing.scaleAttribute = "nothing";
        expectBothFail(runtime->runtime(), source, node.cpu(missing), node.gpu(missing), std::string(node.name) + " missing scale");
    }
    ParticleAxisForceParams flat = axis;
    flat.axis = { 0., 0., 0. };
    expectBothFail(
        runtime->runtime(), source,
        [&flat](GeoDetailBuilder& b, std::string* e) {
            ParticleForceResult r;
            return ParticleAxisForce::apply(b, ParticleForceCommonParams(), flat, &r, e);
        },
        [&flat](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleAxisForce::recordGpu(st, x, ParticleForceCommonParams(), flat, e); },
        "ParticleAxisForce zero axis");
#endif
}

TEST_F(ParticleSolverGpuTest, KillMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoDetail source = withScaleAndGroup(makeParticles());
    const GeoDetail bare = makeBareParticles();
    std::vector<GeoAttributeDesc> ensure;
    {
        GeoAttributeDesc dead;
        dead.name = kGeoParticleAttrDead;
        dead.storage = eGeoStorageInt32;
        dead.tupleSize = 1;
        ensure.push_back(dead);
    }

    std::vector<std::pair<std::string, ParticleKillParams>> cases;
    for (bool invert : { false, true }) {
        const std::string inverted = invert ? " inverted" : "";
        ParticleKillParams p;
        p.invert = invert;
        p.mode = eParticleKillModeGroup;
        p.group = "chosen ^@temperature<100";
        cases.emplace_back("group" + inverted, p);
        p.group = " ";
        cases.emplace_back("blank group" + inverted, p);
        p.mode = eParticleKillModeRegion;
        p.shape = eParticleKillShapeBox;
        p.center = { 1., -2., 0.5 };
        p.size = { 8., 6., 3. };
        cases.emplace_back("box" + inverted, p);
        p.shape = eParticleKillShapeSphere;
        p.radius = 5.;
        cases.emplace_back("sphere" + inverted, p);
        p.mode = eParticleKillModeAttribute;
        p.attribute = "temperature";
        p.op = eGeoCompareGreater;
        p.value = 200.25;
        cases.emplace_back("attribute" + inverted, p);
        p.attribute = "flavour";
        p.op = eGeoCompareNotEqual;
        p.value = 4.;
        cases.emplace_back("int attribute" + inverted, p);
        p.attribute = "weight";
        p.op = eGeoCompareLessEqual;
        p.value = 0.3;
        cases.emplace_back("host attribute" + inverted, p);
    }
    for (const auto& [what, params] : cases) {
        const ParticleKillParams p = params;
        const CpuBody cpu = [p](GeoDetailBuilder& b, std::string* e) { return ParticleKill::kill(b, p, nullptr, e); };
        const GpuBody gpu = [p](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleKill::recordGpu(st, x, p, e); };
        expectBodyMatches(runtime->runtime(), source, cpu, gpu, ensure, "ParticleKill " + what);
        if (p.mode != eParticleKillModeAttribute) {
            expectBodyMatches(runtime->runtime(), bare, cpu, gpu, ensure, "ParticleKill without dead " + what);
        }
    }
    ParticleKillParams missing;
    missing.mode = eParticleKillModeAttribute;
    missing.attribute = "nothing";
    expectBothFail(
        runtime->runtime(), source, [missing](GeoDetailBuilder& b, std::string* e) { return ParticleKill::kill(b, missing, nullptr, e); },
        [missing](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleKill::recordGpu(st, x, missing, e); },
        "ParticleKill missing attribute");
#endif
}

TEST_F(ParticleSolverGpuTest, InteractMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoIndex count = 3000;

    struct Case {
        std::string what;
        GeoStorageEnum pscale;
        ParticleForceCommonParams common;
        ParticleInteractParams params;
        bool interacts;
    };
    std::vector<Case> cases;
    ParticleInteractParams push;
    push.radius = 0.2;
    push.separation = 10.;
    ParticleInteractParams pull = push;
    pull.attraction = 4.;
    pull.attractionRadius = 0.35;
    ParticleForceCommonParams chosen;
    chosen.group = "chosen";
    chosen.scaleAttribute = "weight";
    cases.push_back({ "push", eGeoStorageFloat32, ParticleForceCommonParams(), push, true });
    cases.push_back({ "push and pull", eGeoStorageFloat32, ParticleForceCommonParams(), pull, true });
    cases.push_back({ "group and scale", eGeoStorageFloat32, chosen, pull, true });
    cases.push_back({ "int pscale", eGeoStorageInt32, chosen, pull, true });
    cases.push_back({ "host pscale", eGeoStorageFloat64, chosen, pull, true });
    ParticleInteractParams flat = pull;
    flat.usePscale = false;
    cases.push_back({ "without pscale", eGeoStorageFloat32, chosen, flat, true });
    ParticleInteractParams repel = pull;
    repel.attraction = -3.;
    cases.push_back({ "negative attraction", eGeoStorageFloat32, ParticleForceCommonParams(), repel, true });
    ParticleInteractParams narrow = pull;
    narrow.attractionRadius = 0.15;
    cases.push_back({ "band below radius", eGeoStorageFloat32, ParticleForceCommonParams(), narrow, true });
    ParticleInteractParams off = pull;
    off.radius = 0.;
    cases.push_back({ "zero radius", eGeoStorageFloat32, ParticleForceCommonParams(), off, false });
    ParticleForceCommonParams disabled;
    disabled.enable = false;
    cases.push_back({ "disabled", eGeoStorageFloat32, disabled, pull, false });

    for (const Case& c : cases) {
        const GeoDetail source = makeCluster(count, c.pscale);
        std::vector<float> cpu;
        cpuInteractionForces(source, c.common, c.params, &cpu, c.what);
        std::vector<float> gpu;
        gpuInteractionForces(runtime->runtime(), source, c.common, c.params, 1, &gpu, c.what);
        expectSameForces(cpu, gpu, c.params.separation, c.what);
        expectForcesCancel(gpu, c.what);
        if (c.interacts) {
            EXPECT_GT(nonZeroForces(gpu), (std::size_t)count / 2) << c.what;
        } else {
            EXPECT_EQ(0u, nonZeroForces(gpu)) << c.what;
        }
        std::vector<float> again;
        gpuInteractionForces(runtime->runtime(), source, c.common, c.params, 1, &again, c.what);
        EXPECT_TRUE(gpu == again) << c.what << ": two runs differ";
    }

    const GeoDetail source = makeCluster(count, eGeoStorageFloat32);
    const CpuBody cpuBody = [&](GeoDetailBuilder& b, std::string* e) {
        ParticleForceResult r;
        return ParticleInteract::apply(b, chosen, pull, &r, e);
    };
    const GpuBody gpuBody = [&](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleInteract::recordGpu(st, x, chosen, pull, e); };
    expectBodyMatches(runtime->runtime(), source, cpuBody, gpuBody, std::vector<GeoAttributeDesc>(), "ParticleInteract step");
#endif
}

TEST_F(ParticleSolverGpuTest, InteractAcrossChunksMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoDetail source = makeCluster(5000, eGeoStorageFloat32);
    std::string error;
    std::size_t columns = 0;
    {
        std::unique_ptr<ParticleGpuState> whole = ParticleGpuState::upload(runtime->runtime(), source, &error);
        ASSERT_TRUE(whole != nullptr) << error;
        columns = whole->columns().size();
    }
    const std::uint64_t pageBytes = std::uint64_t(columns) * 4u * kGeoPageSize;
    std::uint64_t limit = pageBytes;
    while (gpu::largestSizeWithin(limit) < pageBytes) {
        limit += pageBytes / 8 + 1;
    }
    ParticleInteractParams params;
    params.radius = 0.2;
    params.attraction = 4.;
    params.attractionRadius = 0.35;
    std::vector<float> cpu;
    cpuInteractionForces(source, ParticleForceCommonParams(), params, &cpu, "chunked");
    gpu::GpuRecordContext::setMaxStorageBufferBytesForTests(limit);
    std::vector<float> gpu;
    gpuInteractionForces(runtime->runtime(), source, ParticleForceCommonParams(), params, 2, &gpu, "chunked");
    gpu::GpuRecordContext::setMaxStorageBufferBytesForTests(0);
    expectSameForces(cpu, gpu, params.separation, "chunked");
    expectForcesCancel(gpu, "chunked");
#endif
}

TEST_F(ParticleSolverGpuTest, InteractFailsAsTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const auto both = [&](const GeoDetail& source, const ParticleForceCommonParams& common, const ParticleInteractParams& params, const std::string& what) {
        expectBothFail(
            runtime->runtime(), source,
            [common, params](GeoDetailBuilder& b, std::string* e) {
                ParticleForceResult r;
                return ParticleInteract::apply(b, common, params, &r, e);
            },
            [common, params](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleInteract::recordGpu(st, x, common, params, e); },
            what);
    };
    const GeoDetail cluster = makeCluster(500, eGeoStorageFloat32);
    ParticleInteractParams infinite;
    infinite.radius = std::numeric_limits<double>::infinity();
    both(cluster, ParticleForceCommonParams(), infinite, "infinite radius");
    ParticleInteractParams undefined;
    undefined.attractionRadius = std::numeric_limits<double>::quiet_NaN();
    both(cluster, ParticleForceCommonParams(), undefined, "NaN attraction radius");
    ParticleForceCommonParams missing;
    missing.scaleAttribute = "nothing";
    both(cluster, missing, ParticleInteractParams(), "missing scale");
    both(makeCluster(500, eGeoStorageString), ParticleForceCommonParams(), ParticleInteractParams(), "text pscale");
    const GeoDetail particles = withScaleAndGroup(makeParticles());
    ParticleForceCommonParams text;
    text.scaleAttribute = "label";
    both(particles, text, ParticleInteractParams(), "text scale");
#endif
}

namespace {

#ifdef NATRON_HAVE_GPU

// Targets spread over the particles. With ids, a float64 id that repeats, rounds, goes negative,
// passes the int32 range and is NaN; without, the point number is the id.
GeoDetail
makeTargets(GeoIndex count,
            bool ids)
{
    std::mt19937 random(17);
    std::uniform_real_distribution<double> unit(0., 1.);
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(count);
    for (GeoIndex i = 0; i < count; ++i) {
        builder.setPointPosition(first + i, 20. * unit(random) - 10., 20. * unit(random) - 10., 4. * unit(random) - 2.);
    }
    if (ids) {
        GeoAttribute& id = addPointAttribute(builder, kGeoParticleAttrId, eGeoStorageFloat64, 1);
        for (GeoIndex i = 0; i < count; ++i) {
            double value = (double)((i * 7) % (kPoints + 2000)) - 50.;
            if (i % 31 == 3) {
                value += 0.4;
            } else if (i % 37 == 5) {
                value = 5e9;
            } else if (i % 41 == 6) {
                value = std::numeric_limits<double>::quiet_NaN();
            }
            id.set<double>((std::size_t)(first + i), value);
        }
    }

    return builder.finish();
}

// Particles at rest on the centres of a unit lattice's cells, each as near eight targets on the
// lattice's corners, which come in a shuffled point order with duplicates, NaNs and targets
// beyond the float range among them.
void
makeTies(GeoDetail* particles,
         GeoDetail* targets)
{
    const int side = 10;
    std::vector<std::array<double, 3>> corners;
    for (int x = 0; x <= side; ++x) {
        for (int y = 0; y <= side; ++y) {
            for (int z = 0; z <= side; ++z) {
                corners.push_back({ (double)x, (double)y, (double)z });
                if ((x + 2 * y + 3 * z) % 7 == 0) {
                    corners.push_back({ (double)x, (double)y, (double)z });
                }
            }
        }
    }
    corners.push_back({ std::numeric_limits<double>::quiet_NaN(), 1., 1. });
    corners.push_back({ 1e300, 0., 0. });
    corners.push_back({ -1e39, 5., 5. });
    std::mt19937 random(23);
    std::shuffle(corners.begin(), corners.end(), random);
    GeoDetailBuilder t;
    const GeoOffset firstTarget = t.appendPoints((GeoIndex)corners.size());
    for (std::size_t i = 0; i < corners.size(); ++i) {
        t.setPointPosition(firstTarget + (GeoOffset)i, corners[i][0], corners[i][1], corners[i][2]);
    }
    *targets = t.finish();

    GeoDetailBuilder p;
    const GeoOffset firstParticle = p.appendPoints((GeoIndex)(side * side * side + 2));
    GeoOffset at = firstParticle;
    for (int x = 0; x < side; ++x) {
        for (int y = 0; y < side; ++y) {
            for (int z = 0; z < side; ++z) {
                p.setPointPosition(at++, x + 0.5, y + 0.5, z + 0.5);
            }
        }
    }
    p.setPointPosition(at++, 3e38, 0., 0.);
    p.setPointPosition(at++, -0.5, -0.5, 4.5);
    GeoParticles::prepare(p);
    *particles = p.finish();
}

typedef std::function<bool(GeoDetailBuilder&, const ParticleForceCommonParams&, std::string*)> CpuNode;
typedef std::function<ParticleGpuStatusEnum(ParticleGpuState&, gpu::GpuRecordContext&, const ParticleForceCommonParams&, std::string*)> GpuNode;
// One substep of node on the CPU and on the GPU under groups and scales, then disabled, then,
// unless the node has nothing to scale, with scales both forms refuse.
void
expectNodeMatches(gpu::GpuRuntime& runtime,
                  const GeoDetail& source,
                  const CpuNode& cpu,
                  const GpuNode& gpu,
                  const std::string& what,
                  bool readsScale = true)
{
    const char* const groups[] = { "", "chosen", "@temperature>150.5 ^@flavour<5" };
    const char* const scales[] = { "", "temperature", " flavour ", "weight" };
    for (const char* group : groups) {
        for (const char* scale : scales) {
            ParticleForceCommonParams common;
            common.group = group;
            common.scaleAttribute = scale;
            // A driver crash in the submit ends the process before gtest names the failing body.
            std::fprintf(stderr, "%s group '%s' scale '%s'\n", what.c_str(), group, scale);
            expectBodyMatches(
                runtime, source, [&](GeoDetailBuilder& b, std::string* e) { return cpu(b, common, e); },
                [&](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return gpu(st, x, common, e); }, {},
                what + " group '" + group + "' scale '" + scale + "'");
        }
    }
    ParticleForceCommonParams disabled;
    disabled.enable = false;
    disabled.group = "chosen";
    expectBodyMatches(
        runtime, source, [&](GeoDetailBuilder& b, std::string* e) { return cpu(b, disabled, e); },
        [&](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return gpu(st, x, disabled, e); }, {}, what + " disabled");
    for (const char* scale : { "label", "nothing" }) {
        if (!readsScale) {
            break;
        }
        ParticleForceCommonParams bad;
        bad.scaleAttribute = scale;
        expectBothFail(
            runtime, source, [&](GeoDetailBuilder& b, std::string* e) { return cpu(b, bad, e); },
            [&](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return gpu(st, x, bad, e); }, what + " scale '" + scale + "'");
    }
}
#endif // NATRON_HAVE_GPU

} // namespace

namespace {

#ifdef NATRON_HAVE_GPU

// Rows of a detail's live points by particle id.
std::map<std::int32_t, std::size_t>
rowsById(const GeoDetail& detail)
{
    const std::size_t n = (std::size_t)detail.pointCount();
    std::vector<std::int32_t> ids(n);
    detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrId)->copyDense<std::int32_t>(0, n, std::span<std::int32_t>(ids));
    std::map<std::int32_t, std::size_t> rows;
    for (std::size_t i = 0; i < n; ++i) {
        rows[ids[i]] = i;
    }

    return rows;
}

// One body on each side with no step after it, so force and v are compared bit for bit with no
// integration between the node's writes and the readback.
void
expectNodeBitExact(gpu::GpuRuntime& runtime,
                   const GeoDetail& source,
                   const CpuNode& cpuNode,
                   const GpuNode& gpuNode,
                   const ParticleForceCommonParams& common,
                   const std::string& what)
{
    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime, source, &error);
    ASSERT_TRUE(state != nullptr) << what << ": " << error;
    GeoDetailBuilder builder { GeoDetail(source) };
    GeoParticles::prepare(builder);
    ASSERT_TRUE(cpuNode(builder, common, &error)) << what << ": " << error;
    const GeoDetail expected = builder.finish();

    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus st = runtime.newRecordContext(context);
    ASSERT_TRUE(bool(st) && context != nullptr) << what << ": " << st.message;
    ASSERT_EQ(eParticleGpuDone, gpuNode(*state, *context, common, &error)) << what << ": " << error;
    st = context->submitAndWait();
    ASSERT_TRUE(bool(st)) << what << ": " << st.message;
    GeoDetail got;
    ASSERT_TRUE(state->readback(&got, &error)) << what << ": " << error;

    const std::size_t n = (std::size_t)got.pointCount();
    ASSERT_GT(n, 0u) << what;
    ASSERT_EQ(n, got.elementOffsetSize(eGeoAttribClassPoint)) << what;
    ASSERT_EQ((std::size_t)expected.pointCount(), expected.elementOffsetSize(eGeoAttribClassPoint)) << what;
    const std::map<std::int32_t, std::size_t> expectedRows = rowsById(expected);
    const std::map<std::int32_t, std::size_t> gotRows = rowsById(got);
    for (const char* name : { kGeoParticleAttrForce, kGeoParticleAttrVelocity }) {
        const GeoAttribute* fromCpu = expected.findAttribute(eGeoAttribClassPoint, name);
        const GeoAttribute* fromGpu = got.findAttribute(eGeoAttribClassPoint, name);
        ASSERT_TRUE(fromCpu != nullptr && fromGpu != nullptr) << what << ": " << name;
        std::vector<float> e((std::size_t)expected.pointCount() * 3);
        std::vector<float> g(n * 3);
        fromCpu->copyDense<float>(0, (std::size_t)expected.pointCount(), std::span<float>(e));
        fromGpu->copyDense<float>(0, n, std::span<float>(g));
        std::size_t mismatches = 0;
        std::string first;
        for (const auto& [id, row] : gotRows) {
            const auto found = expectedRows.find(id);
            ASSERT_TRUE(found != expectedRows.end()) << what << ": id " << id;
            for (std::size_t c = 0; c < 3; ++c) {
                const float a = e[found->second * 3 + c];
                const float b = g[row * 3 + c];
                if (std::memcmp(&a, &b, sizeof(float)) != 0) {
                    if (mismatches++ == 0) {
                        first = "id " + std::to_string(id) + "[" + std::to_string(c) + "] cpu " + std::to_string(a) + " gpu " + std::to_string(b);
                    }
                }
            }
        }
        EXPECT_EQ(0u, mismatches) << what << ": " << name << " first at " << first;
    }
}

struct NoiseCase {
    const char* name;
    ParticleNoiseParams params;
};

std::vector<NoiseCase>
noiseCases()
{
    ParticleNoiseParams base;
    base.amplitude = 2.5;
    base.pixelAmplitude = 40.;
    base.frequency = { 0.35, 0.5, 0.8 };
    base.pixelFrequency = { 0.3, 0.2, 0.7 };
    base.offset = { 0.25, -1.5, 3. };
    base.time = 1.75;
    base.animationSpeed = 0.6;
    std::vector<NoiseCase> cases;
    cases.push_back({ "Curl", base });
    NoiseCase c { "Vector", base };
    c.params.field = eParticleNoiseFieldVector;
    cases.push_back(c);
    c = { "Gradient", base };
    c.params.field = eParticleNoiseFieldGradient;
    cases.push_back(c);
    c = { "Simplex six octaves", base };
    c.params.type = NoiseCore::kNoiseTypeSimplex;
    c.params.octaves = 6;
    c.params.lacunarity = 2.3;
    c.params.gain = 0.65;
    c.params.seed = 41;
    cases.push_back(c);
    c = { "Value Ridged Gradient", base };
    c.params.type = NoiseCore::kNoiseTypeValue;
    c.params.fractal = NoiseCore::kNoiseFractalRidged;
    c.params.field = eParticleNoiseFieldGradient;
    cases.push_back(c);
    c = { "Cellular Manhattan F2-F1", base };
    c.params.type = NoiseCore::kNoiseTypeCellular;
    c.params.metric = NoiseCore::kNoiseMetricManhattan;
    c.params.output = NoiseCore::kNoiseCellularF2MinusF1;
    cases.push_back(c);
    c = { "Cellular Smooth F1", base };
    c.params.type = NoiseCore::kNoiseTypeCellular;
    c.params.output = NoiseCore::kNoiseCellularSmoothF1;
    c.params.seed = -3;
    cases.push_back(c);
    c = { "White Vector", base };
    c.params.type = NoiseCore::kNoiseTypeWhite;
    c.params.field = eParticleNoiseFieldVector;
    cases.push_back(c);
    c = { "Perlin warp", base };
    c.params.warpType = NoiseCore::kNoiseWarpPerlin;
    c.params.warpAmount = 0.8;
    c.params.warpFrequency = 1.3;
    cases.push_back(c);
    c = { "Velocity", base };
    c.params.mode = eParticleNoiseModeVelocity;
    c.params.blend = 0.4;
    cases.push_back(c);
    c = { "Velocity clamped", base };
    c.params.mode = eParticleNoiseModeVelocity;
    c.params.blend = 3.;
    cases.push_back(c);

    return cases;
}

CpuNode
noiseCpu(const ParticleNoiseParams& params)
{
    return [params](GeoDetailBuilder& b, const ParticleForceCommonParams& c, std::string* e) {
        ParticleForceResult r;
        return ParticleNoise::apply(b, c, params, &r, e);
    };
}

GpuNode
noiseGpu(const ParticleNoiseParams& params)
{
    return [params](ParticleGpuState& st, gpu::GpuRecordContext& x, const ParticleForceCommonParams& c, std::string* e) {
        return ParticleNoise::recordGpu(st, x, c, params, e);
    };
}

#endif // NATRON_HAVE_GPU

} // namespace

TEST_F(ParticleSolverGpuTest, NoiseMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoDetail source = withScaleAndGroup(makeParticles());
    ParticleForceCommonParams grouped;
    grouped.group = "chosen";
    grouped.scaleAttribute = "temperature";
    for (NoiseCase c : noiseCases()) {
        for (bool planar : { false, true }) {
            c.params.planar = planar;
            const std::string what = std::string("ParticleNoise ") + c.name + (planar ? " 2D" : " 3D");
            // A driver crash in the submit ends the process before gtest names the failing case.
            std::fprintf(stderr, "%s\n", what.c_str());
            expectNodeBitExact(runtime->runtime(), source, noiseCpu(c.params), noiseGpu(c.params), ParticleForceCommonParams(), what);
            expectNodeBitExact(runtime->runtime(), source, noiseCpu(c.params), noiseGpu(c.params), grouped, what + " grouped and scaled");
            if (::testing::Test::HasFatalFailure()) {
                return;
            }
        }
    }
    // Disabled, every group and scale, and the scales both forms refuse, through a step.
    for (const NoiseCase& c : noiseCases()) {
        if ((std::string(c.name) == "Curl") || (std::string(c.name) == "Velocity")) {
            expectNodeMatches(runtime->runtime(), source, noiseCpu(c.params), noiseGpu(c.params), std::string("ParticleNoise ") + c.name);
        }
    }
#endif
}

TEST_F(ParticleSolverGpuTest, CpuOnlyNoiseDeclinesTheGpuForm)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_PARTICLENOISE));
    ASSERT_TRUE(node != NULL);
    const ParticleGpuForm* form = dynamic_cast<const ParticleGpuForm*>(node->getEffectInstance().get());
    ASSERT_TRUE(form != NULL);
    std::string reason;
    EXPECT_TRUE(form->gpuFormRuns(0., ViewIdx(0), &reason)) << reason;

    KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kParticleNoiseParamType));
    KnobChoicePtr metric = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kParticleNoiseParamMetric));
    KnobChoicePtr output = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kParticleNoiseParamOutput));
    ASSERT_TRUE(type != NULL && metric != NULL && output != NULL);
    struct Option {
        int type;
        int metric;
        int output;
        const char* named;
    };
    const Option options[] = {
        { NoiseCore::kNoiseTypeCubic, NoiseCore::kNoiseMetricEuclidean, NoiseCore::kNoiseCellularF1, "Type Cubic" },
        { NoiseCore::kNoiseTypeCellular, NoiseCore::kNoiseMetricNatural, NoiseCore::kNoiseCellularF1, "Metric Natural" },
        { NoiseCore::kNoiseTypeCellular, NoiseCore::kNoiseMetricEuclidean, NoiseCore::kNoiseCellularRanked, "Output F[Rank 1]" },
        { NoiseCore::kNoiseTypeCellular, NoiseCore::kNoiseMetricEuclidean, NoiseCore::kNoiseCellularRankedDiv, "Output F[Rank 0] / F[Rank 1]" },
    };
    for (const Option& o : options) {
        type->setValue(o.type);
        metric->setValue(o.metric);
        output->setValue(o.output);
        reason.clear();
        EXPECT_FALSE(form->gpuFormRuns(0., ViewIdx(0), &reason)) << o.named;
        EXPECT_NE(std::string::npos, reason.find(o.named)) << reason;

        ParticleNoiseParams params;
        params.type = o.type;
        params.metric = o.metric;
        params.output = o.output;
        std::string direct;
        EXPECT_FALSE(ParticleNoise::gpuSupports(params, &direct)) << o.named;
        EXPECT_EQ(reason, direct) << o.named;
    }
    // A disabled node leaves the GPU eligibility alone, whatever it is set to.
    type->setValue(NoiseCore::kNoiseTypeCubic);
    KnobBoolPtr enable = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kParticleForceParamEnable));
    ASSERT_TRUE(enable != NULL);
    enable->setValue(false);
    reason.clear();
    EXPECT_TRUE(form->gpuFormRuns(0., ViewIdx(0), &reason)) << reason;
    enable->setValue(true);

    // Cellular with a GPU metric and output runs on the GPU again.
    type->setValue(NoiseCore::kNoiseTypeCellular);
    metric->setValue(NoiseCore::kNoiseMetricChebyshev);
    output->setValue(NoiseCore::kNoiseCellularDistanceToEdge);
    reason.clear();
    EXPECT_TRUE(form->gpuFormRuns(0., ViewIdx(0), &reason)) << reason;

#ifdef NATRON_HAVE_GPU
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoDetail source = withScaleAndGroup(makeParticles());
    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime->runtime(), source, &error);
    ASSERT_TRUE(state != nullptr) << error;
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus st = runtime->runtime().newRecordContext(context);
    ASSERT_TRUE(bool(st) && context != nullptr) << st.message;
    ParticleNoiseParams cubic;
    cubic.type = NoiseCore::kNoiseTypeCubic;
    EXPECT_EQ(eParticleGpuFailed, ParticleNoise::recordGpu(*state, *context, ParticleForceCommonParams(), cubic, &error));
    EXPECT_NE(std::string::npos, error.find("Type Cubic")) << error;
#endif
}

TEST_F(ParticleSolverGpuTest, PixelTwinsUsedIn2DOnly)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoDetail source = withScaleAndGroup(makeParticles());
    const ParticleForceCommonParams common;

    // Pixel values far from the 3D ones, so a form that read the wrong control would not match.
    ParticleForceParams force;
    force.pixelGravity = { 15., -200., 0. };
    ParticleWindParams wind;
    wind.pixelWind = { 100., -30., 0. };
    ParticleSpeedLimitParams limit;
    limit.maximumSpeed = 0.5;
    limit.pixelMaximumSpeed = 3.;
    limit.minimumSpeed = 0.;
    limit.pixelMinimumSpeed = 1.5;
    ParticleNoiseParams noise;
    noise.pixelAmplitude = 40.;
    noise.pixelFrequency = { 0.3, 0.2, 0.1 };
    noise.time = 0.5;
    ParticleNoiseParams noiseVelocity = noise;
    noiseVelocity.mode = eParticleNoiseModeVelocity;
    noiseVelocity.blend = 0.5;
    ParticleAxisForceParams axis;
    axis.axis = { 0., 1., 0. };
    axis.pixelAxis = { 0., 0., 1. };
    axis.radius = 0.1;
    axis.pixelRadius = 3.;
    axis.falloff = 0.;
    axis.pixelFalloff = 2.;
    axis.orbitSpeed = 1.;
    axis.pixelOrbitSpeed = 7.;
    axis.suctionSpeed = 0.;
    axis.pixelSuctionSpeed = 2.;
    axis.liftSpeed = 0.;
    axis.pixelLiftSpeed = 3.;
    axis.pixelCenter = { 0.2, -0.1, 0. };
    ParticleKillParams box;
    box.mode = eParticleKillModeRegion;
    box.shape = eParticleKillShapeBox;
    box.size = { 0.1, 0.1, 0.1 };
    box.pixelSize = { 8., 6., 3. };
    box.pixelCenter = { 0.5, -0.5, 0. };
    ParticleKillParams sphere = box;
    sphere.shape = eParticleKillShapeSphere;
    sphere.radius = 0.1;
    sphere.pixelRadius = 5.;

    for (bool planar : { false, true }) {
        const std::string space = planar ? " 2D" : " 3D";
        force.planar = wind.planar = limit.planar = noise.planar = noiseVelocity.planar = axis.planar = box.planar = sphere.planar = planar;
        expectBodyMatches(
            runtime->runtime(), source,
            [&force, &common](GeoDetailBuilder& b, std::string* e) { return ParticleForce::apply(b, common, force, NULL, e); },
            [&force, &common](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleForce::recordGpu(st, x, common, force, e); },
            {}, "ParticleForce" + space);
        expectBodyMatches(
            runtime->runtime(), source,
            [&wind, &common](GeoDetailBuilder& b, std::string* e) { return ParticleWind::apply(b, common, wind, NULL, e); },
            [&wind, &common](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleWind::recordGpu(st, x, common, wind, e); },
            {}, "ParticleWind" + space);
        expectBodyMatches(
            runtime->runtime(), source,
            [&limit, &common](GeoDetailBuilder& b, std::string* e) { return ParticleSpeedLimit::apply(b, common, limit, NULL, e); },
            [&limit, &common](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleSpeedLimit::recordGpu(st, x, common, limit, e); },
            {}, "ParticleSpeedLimit" + space);
        for (const ParticleNoiseParams* p : { &noise, &noiseVelocity }) {
            expectBodyMatches(
                runtime->runtime(), source,
                [p, &common](GeoDetailBuilder& b, std::string* e) { return ParticleNoise::apply(b, common, *p, NULL, e); },
                [p, &common](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleNoise::recordGpu(st, x, common, *p, e); },
                {}, std::string("ParticleNoise ") + (p == &noise ? "force" : "velocity") + space);
        }
        expectBodyMatches(
            runtime->runtime(), source,
            [&axis, &common](GeoDetailBuilder& b, std::string* e) { return ParticleAxisForce::apply(b, common, axis, NULL, e); },
            [&axis, &common](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleAxisForce::recordGpu(st, x, common, axis, e); },
            {}, "ParticleAxisForce" + space);

        std::vector<GeoAttributeDesc> ensure;
        GeoAttributeDesc dead;
        dead.name = kGeoParticleAttrDead;
        dead.storage = eGeoStorageInt32;
        dead.tupleSize = 1;
        ensure.push_back(dead);
        for (const ParticleKillParams* p : { &box, &sphere }) {
            expectBodyMatches(
                runtime->runtime(), source,
                [p](GeoDetailBuilder& b, std::string* e) { return ParticleKill::kill(b, *p, nullptr, e); },
                [p](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) { return ParticleKill::recordGpu(st, x, *p, e); },
                ensure, std::string("ParticleKill ") + (p == &box ? "box" : "sphere") + space);
        }
    }
#endif
}

TEST_F(ParticleSolverGpuTest, AttractMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoDetail source = withScaleAndGroup(makeParticles());
    const GeoDetail withIds = makeTargets(3000, true);
    const GeoDetail numbered = makeTargets(3000, false);
    const GeoDetail few = makeTargets(20, false);
    const GeoDetail none = makeTargets(0, false);

    ParticleAttractParams goal;
    goal.goal = { 1.25, -3.5, 0.75 };
    goal.strength = 3.3;
    goal.damping = 1.7;
    ParticleAttractParams byId = goal;
    byId.mode = eParticleAttractModeTargets;
    byId.match = eParticleAttractMatchId;
    ParticleAttractParams nearest = byId;
    nearest.match = eParticleAttractMatchNearest;
    struct Case {
        const char* name;
        ParticleAttractParams params;
        const GeoDetail* targets;
        bool readsScale;
    };
    const Case cases[] = {
        { "goal", goal, nullptr, true },
        { "id", byId, &withIds, true },
        { "id by point number", byId, &numbered, true },
        { "id without targets", byId, nullptr, false },
        { "nearest", nearest, &numbered, true },
        { "nearest of few", nearest, &few, true },
        { "nearest of none", nearest, &none, false },
    };
    for (const Case& c : cases) {
        const ParticleAttractParams params = c.params;
        const GeoDetail* targets = c.targets;
        expectNodeMatches(
            runtime->runtime(), source,
            [params, targets](GeoDetailBuilder& b, const ParticleForceCommonParams& common, std::string* e) {
                ParticleForceResult r;
                return ParticleAttract::apply(b, common, params, targets, &r, e);
            },
            [params, targets](ParticleGpuState& st, gpu::GpuRecordContext& x, const ParticleForceCommonParams& common, std::string* e) {
                return ParticleAttract::recordGpu(st, x, common, params, targets, e);
            },
            std::string("ParticleAttract ") + c.name, c.readsScale);
    }
#endif
}

TEST_F(ParticleSolverGpuTest, AttractPicksTheNearestAsGeoPointTree)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    GeoDetail particles;
    GeoDetail targets;
    makeTies(&particles, &targets);
    ParticleAttractParams params;
    params.mode = eParticleAttractModeTargets;
    params.match = eParticleAttractMatchNearest;
    params.strength = 1.;
    params.damping = 0.;

    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime->runtime(), particles, &error);
    ASSERT_TRUE(state != nullptr) << error;
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus st = runtime->runtime().newRecordContext(context);
    ASSERT_TRUE(bool(st) && context != nullptr) << st.message;
    ASSERT_EQ(eParticleGpuDone, ParticleAttract::recordGpu(*state, *context, ParticleForceCommonParams(), params, &targets, &error)) << error;
    st = context->submitAndWait();
    ASSERT_TRUE(bool(st)) << st.message;
    GeoDetail got;
    ASSERT_TRUE(state->readback(&got, &error)) << error;

    const std::shared_ptr<const GeoPointTree> tree = GeoPointTree::forDetail(targets);
    ASSERT_TRUE(tree != nullptr);
    const std::vector<std::array<double, 3>> targetPositions = geoPointPositions(targets);
    const std::vector<std::array<double, 3>> positions = geoPointPositions(got);
    const GeoAttribute* force = got.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrForce);
    ASSERT_TRUE(force != nullptr);
    std::size_t ties = 0;
    std::size_t mismatches = 0;
    got.pointMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
        const std::array<double, 3>& p = positions[(std::size_t)offset];
        const GeoIndex nearest = tree->nearest(p);
        ASSERT_GE(nearest, (GeoIndex)0) << "particle " << index;
        const std::array<double, 3>& t = targetPositions[(std::size_t)targets.pointMap().offsetFromIndex(nearest)];
        std::size_t equal = 0;
        targets.pointMap().forEachLive([&](GeoIndex, GeoOffset o) {
            const std::array<double, 3>& other = targetPositions[(std::size_t)o];
            const double dx = other[0] - p[0];
            const double dy = other[1] - p[1];
            const double dz = other[2] - p[2];
            const double ex = t[0] - p[0];
            const double ey = t[1] - p[1];
            const double ez = t[2] - p[2];
            if (dx * dx + dy * dy + dz * dz == ex * ex + ey * ey + ez * ez) {
                ++equal;
            }
        });
        if (equal > 1) {
            ++ties;
        }
        for (int c = 0; c < 3; ++c) {
            const float expected = (float)(1. * (1. * (t[(std::size_t)c] - p[(std::size_t)c]) - 0. * 0.));
            if (force->get<float>((std::size_t)offset, c) != expected) {
                ++mismatches;
            }
        }
    });
    EXPECT_GT(ties, (std::size_t)900);
    EXPECT_EQ(0u, mismatches);
#endif
}

namespace {

#ifdef NATRON_HAVE_GPU

bool
compileKernel(const std::string& source,
              KernelProgram& program)
{
    const GeoKernelBinding binding(eGeoAttribClassPoint);
    KernelCompileError error;
    const bool ok = kernelCompile(source, binding, program, error);
    EXPECT_TRUE(ok) << source << "\n"
                    << error.line << ":" << error.column << ": " << error.message;

    return ok;
}

GeoKernelRunOptions
kernelOptions()
{
    GeoKernelRunOptions options;
    options.frame = 3.;
    options.time = 0.125;
    options.timeInc = kDt;

    return options;
}

#endif // NATRON_HAVE_GPU

} // namespace

TEST_F(ParticleSolverGpuTest, GravityKernelMatchesParticleForce)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoDetail source = makeBareParticles();
    KernelProgram program;
    ASSERT_TRUE(compileKernel("v@force.y += -9.8 * f@mass; v@force.z += 0.5 * f@mass;", program));
    const KernelGpuPlan plan = kernelGpuPlan(program, geoKernelResidentGpuTarget());
    ASSERT_TRUE(plan.runsOnGpu()) << plan.cpuOnlyReason;
    ASSERT_EQ(std::string(), geoKernelResidentProblem(program, plan));
    const GeoKernelRunOptions options = kernelOptions();

    ParticleForceParams gravity;
    gravity.gravity = { 0., -9.8, 0.5 };
    gravity.force = { 0., 0., 0. };
    expectBodyMatches(
        runtime->runtime(), source,
        [&gravity](GeoDetailBuilder& b, std::string* e) {
            ParticleForceResult r;
            return ParticleForce::apply(b, ParticleForceCommonParams(), gravity, &r, e);
        },
        [&](ParticleGpuState& st, gpu::GpuRecordContext& x, std::string* e) {
            return geoKernelRecordResident(program, plan, st, x, nullptr, options, e);
        },
        {}, "gravity kernel");
#endif
}

TEST_F(ParticleSolverGpuTest, KernelReadingSecondMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoDetail source = makeBareParticles();
    const GeoDetail second = makeTargets(kPoints - 300, true);
    const std::string snippet = "v@force += v@opinput1_P * 0.5; f@x = npoints(1) + f@opinput1_id + @TimeInc; i@n = @ptnum * 2 + @numpt;";
    KernelProgram program;
    ASSERT_TRUE(compileKernel(snippet, program));
    const KernelGpuPlan plan = kernelGpuPlan(program, geoKernelResidentGpuTarget());
    ASSERT_TRUE(plan.runsOnGpu()) << plan.cpuOnlyReason;
    ASSERT_EQ(std::string(), geoKernelResidentProblem(program, plan));
    const GeoKernelRunOptions options = kernelOptions();

    GeoAttributeDesc x;
    x.name = "x";
    GeoAttributeDesc n;
    n.name = "n";
    n.storage = eGeoStorageInt32;
    const std::vector<GeoAttributeDesc> ensure = { x, n };

    GeoDetailBuilder prepared { GeoDetail(source) };
    GeoParticles::prepare(prepared);
    const GeoDetail before = prepared.finish();
    const GeoDetail* inputs[] = { &before, &second };
    GeoKernelRunResult ran = geoKernelRun(program, eGeoAttribClassPoint, std::span<const GeoDetail* const>(inputs), options);
    ASSERT_EQ(KernelRunStatus::eDone, ran.status) << ran.error;
    GeoDetailBuilder cpu { std::move(ran.detail) };
    GeoParticles::step(cpu, eGeoParticleIntegratorSymplecticEuler, kDt, false);
    const GeoDetail expected = cpu.finish();
    ASSERT_TRUE(expected.findAttribute(eGeoAttribClassPoint, "x") != nullptr);
    ASSERT_TRUE(expected.findAttribute(eGeoAttribClassPoint, "n") != nullptr);

    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime->runtime(), source, &error, ensure);
    ASSERT_TRUE(state != nullptr) << error;
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus st = runtime->runtime().newRecordContext(context);
    ASSERT_TRUE(bool(st) && context != nullptr) << st.message;
    ASSERT_EQ(eParticleGpuDone, geoKernelRecordResident(program, plan, *state, *context, &second, options, &error)) << error;
    ASSERT_EQ(eParticleGpuDone, state->recordStep(*context, eGeoParticleIntegratorSymplecticEuler, kDt, false, &error)) << error;
    st = context->submitAndWait();
    ASSERT_TRUE(bool(st)) << st.message;
    GeoDetail got;
    ASSERT_TRUE(state->readback(&got, &error)) << error;
    expectSameParticles(expected, got, "kernel reading Second");
#endif
}

namespace {

#ifdef NATRON_HAVE_GPU

// Installs a forced GPU context for its lifetime: the application's own may refuse the device, as
// Auto ignores CPU-type ones.
class ForcedGpuContext {
public:
    ForcedGpuContext()
    {
        GpuContextOptions options;
        options.mode = GpuResolvedMode::Force;
        options.device = gputest::cpuFallbackSelector();
        std::shared_ptr<std::string> unavailable = std::make_shared<std::string>();
        options.infoLog = [unavailable](const std::string& line) {
            *unavailable = line;
        };
        std::unique_ptr<GpuContext> forced(new GpuContext(options));
        if (!forced->waitForInit(std::chrono::seconds(60)) || !forced->isAvailable()) {
            _reason = unavailable->empty() ? std::string("no Vulkan device") : *unavailable;

            return;
        }
        _previous = appPTR->swapGpuContextForTests(std::move(forced));
        _installed = true;
    }

    ~ForcedGpuContext()
    {
        if (_installed) {
            std::unique_ptr<GpuContext> forced = appPTR->swapGpuContextForTests(std::move(_previous));
            forced.reset();
        }
    }

    ForcedGpuContext(const ForcedGpuContext&) = delete;
    ForcedGpuContext& operator=(const ForcedGpuContext&) = delete;

    bool installed() const { return _installed; }
    const std::string& reason() const { return _reason; }

private:
    std::unique_ptr<GpuContext> _previous;
    bool _installed = false;
    std::string _reason;
};

// Puts solvers on the GPU however few their particles for its lifetime.
class ForcedGpuPlacement {
public:
    ForcedGpuPlacement()
    {
        ParticleSolverEnd::forceGpuPlacementForTests(true);
    }

    ~ForcedGpuPlacement()
    {
        ParticleSolverEnd::forceGpuPlacementForTests(false);
    }

    ForcedGpuPlacement(const ForcedGpuPlacement&) = delete;
    ForcedGpuPlacement& operator=(const ForcedGpuPlacement&) = delete;
};

GeoDetail
defragmented(const GeoDetail& detail)
{
    GeoDetailBuilder builder { GeoDetail(detail) };
    builder.defragment();

    return builder.finish();
}

std::set<std::string>
pointAttributeNames(const GeoDetail& detail)
{
    std::set<std::string> names;
    for (std::size_t a = 0; a < detail.attributeCount(eGeoAttribClassPoint); ++a) {
        names.insert(detail.attribute(eGeoAttribClassPoint, a).name());
    }

    return names;
}

#endif // NATRON_HAVE_GPU

} // namespace

class ParticleSolverGpuGraphTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != NULL) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    NodePtr primitive(GeoShapeEnum shape)
    {
        NodePtr node = add(PLUGINID_NATRON_GEOPRIMITIVE);

        if (node) {
            setChoice(node, kGeoPrimitiveParamType, (int)shape);
        }

        return node;
    }

    NodePtr kernel(const NodePtr& input,
                   const std::string& snippet)
    {
        NodePtr node = add(PLUGINID_NATRON_GEOKERNEL);

        if (!node) {
            return node;
        }
        if (input) {
            connectNodes(input, node, 0, true);
        }
        setString(node, kGeoKernelParamSnippet, snippet);
        setChoice(node, kGeoKernelParamRunOver, 0);

        return node;
    }

    NodePtr kernelGraph()
    {
        NodePtr node = createShaderNode(getApp(), PLUGINID_NATRON_PARTICLEKERNELGRAPH, getApp()->getProject());

        EXPECT_TRUE(node != NULL);
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    static NodeGroupPtr groupOf(const NodePtr& node)
    {
        return node ? std::dynamic_pointer_cast<NodeGroup>(node->getEffectInstance()) : NodeGroupPtr();
    }

    static NetworkNode* networkOf(const NodePtr& node)
    {
        return node ? dynamic_cast<NetworkNode*>(node->getEffectInstance().get()) : nullptr;
    }

    NodePtr createInner(const NodePtr& graph,
                        const std::string& pluginId)
    {
        const NodeGroupPtr group = groupOf(graph);

        return group ? createShaderNode(getApp(), pluginId, group) : NodePtr();
    }

    static NodePtr graphOutput(const NodePtr& graph)
    {
        const std::string pluginId = kernelContextPluginId(ParticleKernelContext::instance(), KernelContextPlugin::Output);
        const NodeGroupPtr group = groupOf(graph);
        if (group) {
            for (const NodePtr& node : group->getNodes()) {
                if (node->getPluginID() == pluginId) {
                    return node;
                }
            }
        }

        return NodePtr();
    }

    // Connects port of downstream to output of upstream.
    static bool connectPortTo(const NodePtr& downstream,
                              const std::string& port,
                              const NodePtr& upstream,
                              const std::string& output)
    {
        NetworkNode* effect = networkOf(downstream);
        if (!effect) {
            return false;
        }
        const std::vector<std::string> ports = effect->getPorts();
        const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), port);

        return (it != ports.end()) && effect->connectPort((int)(it - ports.begin()), upstream, output);
    }

    static void chooseAttribute(const NodePtr& node,
                                const char* attribute,
                                const std::string& id)
    {
        NetworkNode* effect = networkOf(node);
        ASSERT_TRUE(effect != nullptr);
        const KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(effect->getAttributeKnob(attribute));
        ASSERT_TRUE(knob != NULL) << attribute;
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        const std::vector<ChoiceOption>::const_iterator it = std::find_if(entries.begin(), entries.end(), [&id](const ChoiceOption& entry) { return entry.id == id; });
        ASSERT_TRUE(it != entries.end()) << id;
        knob->setValue((int)(it - entries.begin()));
    }

    /**
     * @brief A Particle Kernel Graph whose force is Input 0's force plus the value output of a node
     * of pluginId, with its position port fed by Input 0's P; null on any failure.
     **/
    NodePtr graphAddingToForce(const std::string& pluginId,
                               const std::string& signature = std::string())
    {
        const NodePtr graph = kernelGraph();
        if (!graph) {
            return NodePtr();
        }
        const NodePtr input = groupOf(graph)->getGroupInputNode(0);
        const NodePtr output = graphOutput(graph);
        const NodePtr field = createInner(graph, pluginId);
        const NodePtr sum = createInner(graph, "kernel_Add");
        if (!input || !output || !field || !sum) {
            return NodePtr();
        }
        if (!signature.empty()) {
            chooseAttribute(field, kKernelNodeParamSignature, signature);
        }
        chooseAttribute(sum, kKernelNodeParamSignature, "vector");
        if (::testing::Test::HasFatalFailure()) {
            return NodePtr();
        }
        if (!connectPortTo(field, "position", input, "P") || !connectPortTo(sum, "input1", input, kGeoParticleAttrForce)
            || !networkOf(sum)->showPort("input2") || !connectPortTo(sum, "input2", field, "value")
            || !connectPortTo(output, kGeoParticleAttrForce, sum, "sum")) {
            return NodePtr();
        }

        return graph;
    }

    /**
     * @brief No particles -> ParticleSolverBegin -> ParticleEmit on a grid -> middle, if given ->
     * ParticleForce with its default gravity -> last, if given -> ParticleSolverEnd.
     **/
    NodePtr sourceAndGravity(const NodePtr& middle = NodePtr(),
                             const NodePtr& last = NodePtr())
    {
        NodePtr empty = kernel(primitive(eGeoShapeCube), "int r = removepoint(0, @ptnum);");
        NodePtr grid = primitive(eGeoShapeGrid);
        NodePtr begin = add(PLUGINID_NATRON_PARTICLESOLVERBEGIN);
        NodePtr source = add(PLUGINID_NATRON_PARTICLEEMIT);
        NodePtr gravity = add(PLUGINID_NATRON_PARTICLEFORCE);
        NodePtr end = add(PLUGINID_NATRON_PARTICLESOLVEREND);

        if (!empty || !grid || !begin || !source || !gravity || !end) {
            return NodePtr();
        }
        connectNodes(empty, begin, 0, true);
        connectNodes(begin, source, 0, true);
        connectNodes(grid, source, 1, true);
        setDouble(source, kParticleEmitParamBirthRate, 2000.);
        setDouble(source, kParticleEmitParamLife, 0.5);
        setDouble(source, kParticleEmitParamLifeVariance, 0.2);
        if (middle) {
            connectNodes(source, middle, 0, true);
            connectNodes(middle, gravity, 0, true);
        } else {
            connectNodes(source, gravity, 0, true);
        }
        if (last) {
            connectNodes(gravity, last, 0, true);
            connectNodes(last, end, 0, true);
        } else {
            connectNodes(gravity, end, 0, true);
        }
        setInt(end, kGeoSolverEndParamSubsteps, 2);

        return end;
    }

    static std::shared_ptr<ParticleSolverEnd> solver(const NodePtr& node)
    {
        return std::dynamic_pointer_cast<ParticleSolverEnd>(node->getEffectInstance());
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value)
    {
        KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    EffectInstance::RenderRoIRetCode pull(const NodePtr& node,
                                          double time,
                                          GeoDetailConstPtr* detail,
                                          std::string* error,
                                          AbortableRenderInfoPtr abortInfo = AbortableRenderInfoPtr())
    {
        if (!abortInfo) {
            abortInfo = AbortableRenderInfo::create(true, 0);
        }
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 abortInfo,
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());

        return node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), true), detail, error);
    }

#ifdef NATRON_HAVE_GPU
    // Solves frames 2 to 25 on the CPU, then again on the GPU, and compares each frame. resident
    // also expects every GPU frame after the first to go on from the particles left on the device.
    void expectGpuSolveMatchesTheCpu(GeoParticleSpaceEnum space,
                                     const NodePtr& middle = NodePtr(),
                                     const NodePtr& last = NodePtr(),
                                     bool resident = false)
    {
        NodePtr sim = sourceAndGravity(middle, last);
        ASSERT_TRUE(sim != NULL);
        setChoice(sim, kParticleSolverEndParamSpace, (int)space);
        const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
        ASSERT_TRUE(end != NULL);
        const int first = 2;
        const int last = 25;

        std::vector<GeoDetail> cpu;
        for (int frame = first; frame <= last; ++frame) {
            GeoDetailConstPtr result;
            std::string error;
            ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << error;
            ASSERT_TRUE(result != NULL);
            cpu.push_back(defragmented(*result));
        }
        ASSERT_EQ(0u, end->getGpuSolvedFrameCount());
        ASSERT_GT(cpu.back().pointCount(), (GeoIndex)0);

        ForcedGpuContext gpu;
        if (!gpu.installed()) {
            reportNoGpu(gpu.reason());

            return;
        }
        ForcedGpuPlacement placement;
        end->resetSimulation();
        for (int frame = first; frame <= last; ++frame) {
            GeoDetailConstPtr result;
            std::string error;
            ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << error;
            ASSERT_TRUE(result != NULL);
            const GeoDetail got = defragmented(*result);
            const GeoDetail& expected = cpu[(std::size_t)(frame - first)];
            const std::string what = "frame " + std::to_string(frame);
            EXPECT_TRUE(pointAttributeNames(expected) == pointAttributeNames(got)) << what;
            expectSameParticles(expected, got, what);
            if (::testing::Test::HasFatalFailure()) {
                return;
            }
            if (resident) {
                EXPECT_EQ(frame > first, end->lastSolveProfile().residentHit) << what;
            }
        }
        EXPECT_EQ((std::uint64_t)(last - first + 1), end->getGpuSolvedFrameCount());
        if (resident) {
            EXPECT_EQ((std::uint64_t)(last - first), end->getResidentFrameCount());
        }
    }
#endif // NATRON_HAVE_GPU

    std::vector<NodePtr> _nodes;
};

TEST_F(ParticleSolverGpuGraphTest, SourceAndGravityMatchTheCpuIn3D)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    expectGpuSolveMatchesTheCpu(eGeoParticleSpace3D);
#endif
}

TEST_F(ParticleSolverGpuGraphTest, SourceAndGravityMatchTheCpuIn2D)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    expectGpuSolveMatchesTheCpu(eGeoParticleSpace2D);
#endif
}

TEST_F(ParticleSolverGpuGraphTest, NoiseMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    for (GeoParticleSpaceEnum space : { eGeoParticleSpace3D, eGeoParticleSpace2D }) {
        NodePtr noise = add(PLUGINID_NATRON_PARTICLENOISE);
        ASSERT_TRUE(noise != NULL);
        setDouble(noise, kParticleNoiseParamAmplitude, 4.);
        setDouble(noise, kParticleNoiseParamPixelAmplitude, 40.);
        expectGpuSolveMatchesTheCpu(space, noise);
        if (::testing::Test::HasFatalFailure()) {
            return;
        }
    }
#endif
}

TEST_F(ParticleSolverGpuGraphTest, CpuOnlyNoiseRunsTheLoopOnTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr noise = add(PLUGINID_NATRON_PARTICLENOISE);
    ASSERT_TRUE(noise != NULL);
    setChoice(noise, kParticleNoiseParamType, NoiseCore::kNoiseTypeCubic);
    NodePtr sim = sourceAndGravity(noise);
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 4., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    EXPECT_GT(result->pointCount(), (GeoIndex)0);
    EXPECT_EQ(0u, end->getGpuSolvedFrameCount());

    QString message;
    int type = -1;
    sim->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeInfo, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8(noise->getFullyQualifiedName().c_str()))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("Type Cubic"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("Ran on the CPU"))) << message.toStdString();
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AttractToTargetsMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    for (ParticleAttractMatchEnum match : { eParticleAttractMatchId, eParticleAttractMatchNearest }) {
        NodePtr attract = add(PLUGINID_NATRON_PARTICLEATTRACT);
        NodePtr targets = primitive(eGeoShapeSphere);
        ASSERT_TRUE(attract != NULL && targets != NULL);
        connectNodes(targets, attract, 1, true);
        setChoice(attract, kParticleAttractParamMode, (int)eParticleAttractModeTargets);
        setChoice(attract, kParticleAttractParamMatch, (int)match);
        expectGpuSolveMatchesTheCpu(eGeoParticleSpace3D, attract);
        if (::testing::Test::HasFatalFailure()) {
            return;
        }
    }
#endif
}

// A disabled emitter in the body passes the particles through on the GPU too: its Source input,
// geometry without a GPU form, would otherwise send the block to the CPU.
TEST_F(ParticleSolverGpuGraphTest, ADisabledEmitterPassesTheParticlesThrough)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr disabledEmitter = add(PLUGINID_NATRON_PARTICLEEMIT);
    NodePtr sphere = primitive(eGeoShapeSphere);
    ASSERT_TRUE(disabledEmitter != NULL);
    ASSERT_TRUE(sphere != NULL);
    connectNodes(sphere, disabledEmitter, 1, true);
    disabledEmitter->getDisabledKnob()->setValue(true);
    expectGpuSolveMatchesTheCpu(eGeoParticleSpace3D, disabledEmitter);
    if (::testing::Test::HasFatalFailure()) {
        return;
    }
    const NodePtr upstream = disabledEmitter->getPreferredInputNode();
    ASSERT_TRUE(upstream != NULL);
    EXPECT_EQ(std::string(PLUGINID_NATRON_PARTICLEEMIT), upstream->getPluginID());
    EXPECT_FALSE(upstream->isNodeDisabled());
#endif
}

TEST_F(ParticleSolverGpuGraphTest, ANodeWithoutAGpuFormRunsTheBlockOnTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr transform = add(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(transform != NULL);
    NodePtr sim = sourceAndGravity(transform);
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 4., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    EXPECT_GT(result->pointCount(), (GeoIndex)0);
    EXPECT_EQ(0u, end->getGpuSolvedFrameCount());

    QString message;
    int type = -1;
    sim->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeInfo, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8(transform->getFullyQualifiedName().c_str()))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("Ran on the CPU"))) << message.toStdString();
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AKernelMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr kernel = add(PLUGINID_NATRON_PARTICLEKERNEL);
    ASSERT_TRUE(kernel != NULL);
    setString(kernel, kGeoKernelParamSnippet, "v@force.x += 1.5; f@heat = @Time + @TimeInc * 2;");
    expectGpuSolveMatchesTheCpu(eGeoParticleSpace3D, kernel);
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AnUnsupportedKernelRunsTheBlockOnTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr kernel = add(PLUGINID_NATRON_PARTICLEKERNEL);
    ASSERT_TRUE(kernel != NULL);
    setString(kernel, kGeoKernelParamSnippet, "for (int k = 0; k < 3; k++) v@force.y -= 1;");
    NodePtr sim = sourceAndGravity(kernel);
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 4., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    EXPECT_GT(result->pointCount(), (GeoIndex)0);
    EXPECT_EQ(0u, end->getGpuSolvedFrameCount());

    QString message;
    int type = -1;
    sim->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeInfo, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8(kernel->getFullyQualifiedName().c_str()))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("Ran on the CPU"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("loops run on the CPU"))) << message.toStdString();
#endif
}

TEST_F(ParticleSolverGpuGraphTest, ADictKernelRunsTheBlockOnTheCpuAndSaysWhy)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr kernel = add(PLUGINID_NATRON_PARTICLEKERNEL);
    ASSERT_TRUE(kernel != NULL);
    setString(kernel, kGeoKernelParamSnippet, "d@meta = setkey(dict(), \"n\", @ptnum); v@force.y -= 1;");
    NodePtr sim = sourceAndGravity(kernel);
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 4., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    EXPECT_GT(result->pointCount(), (GeoIndex)0);
    EXPECT_EQ(0u, end->getGpuSolvedFrameCount());

    QString message;
    int type = -1;
    sim->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeInfo, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8(kernel->getFullyQualifiedName().c_str()))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("Ran on the CPU"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("dict values have no GPU form"))) << message.toStdString();
#endif
}

TEST_F(ParticleSolverGpuGraphTest, ADictGeoKernelRunsOnTheCpuAndSaysWhy)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    NodePtr node = kernel(primitive(eGeoShapeCube), "d@meta = setkey(dict(), \"n\", @ptnum); @P.y += 1;");
    ASSERT_TRUE(node != NULL);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(node, 1., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    const GeoAttribute* meta = result->findAttribute(eGeoAttribClassPoint, "meta");
    ASSERT_TRUE(meta != NULL);
    EXPECT_EQ(eGeoStorageDict, meta->storage());

    QString message;
    int type = -1;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeInfo, type);
    EXPECT_TRUE(message.startsWith(QString::fromUtf8("Ran on the CPU: "))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("@meta: dict values have no GPU form"))) << message.toStdString();
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AGraphAddingNoiseToForceMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    const NodePtr graph = graphAddingToForce("kernel_Noise", "vector_to_vector");
    ASSERT_TRUE(graph != NULL);
    expectGpuSolveMatchesTheCpu(eGeoParticleSpace3D, graph);
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AGraphReadingInputOneMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    const NodePtr graph = kernelGraph();
    ASSERT_TRUE(graph != NULL);
    const NodeGroupPtr group = groupOf(graph);
    ASSERT_TRUE(group != NULL);
    const NodePtr input = group->getGroupInputNode(0);
    const NodePtr second = group->getGroupInputNode(1);
    const NodePtr output = graphOutput(graph);
    const NodePtr sum = createInner(graph, "kernel_Add");
    ASSERT_TRUE(input != NULL);
    ASSERT_TRUE(second != NULL);
    ASSERT_TRUE(output != NULL);
    ASSERT_TRUE(sum != NULL);
    chooseAttribute(sum, kKernelNodeParamSignature, "vector");
    ASSERT_TRUE(connectPortTo(sum, "input1", input, kGeoParticleAttrForce));
    ASSERT_TRUE(networkOf(sum)->showPort("input2"));
    ASSERT_TRUE(connectPortTo(sum, "input2", second, "P"));
    ASSERT_TRUE(connectPortTo(output, kGeoParticleAttrForce, sum, "sum"));
    const NodePtr targets = primitive(eGeoShapeSphere);
    ASSERT_TRUE(targets != NULL);
    connectNodes(targets, graph, 1, true);
    expectGpuSolveMatchesTheCpu(eGeoParticleSpace3D, graph);
#endif
}

/*
 * Read Attribute heat, which the particles lack, -> Write Attribute warmth. Before any cook of the
 * graph its GPU compile is of code reading heat, while the particles call for the default: the first
 * frame must run on the CPU rather than compile while recording, and the next ones on the GPU.
 */
TEST_F(ParticleSolverGpuGraphTest, AGraphReadingAMissingAttributeWaitsForItsCompile)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    const NodePtr graph = kernelGraph();
    ASSERT_TRUE(graph != NULL);
    const NodePtr read = createInner(graph, PLUGINID_KERNEL_READATTRIBUTE);
    const NodePtr write = createInner(graph, PLUGINID_KERNEL_WRITEATTRIBUTE);
    ASSERT_TRUE(read != NULL);
    ASSERT_TRUE(write != NULL);
    const KnobStringPtr readName = std::dynamic_pointer_cast<KnobString>(networkOf(read)->getAttributeKnob(kKernelContextNodeParamName));
    const KnobStringPtr writeName = std::dynamic_pointer_cast<KnobString>(networkOf(write)->getAttributeKnob(kKernelContextNodeParamName));
    const KnobDoublePtr fallback = std::dynamic_pointer_cast<KnobDouble>(networkOf(read)->getAttributeKnob(kKernelReadAttributeParamDefaultValue));
    ASSERT_TRUE(readName != NULL);
    ASSERT_TRUE(writeName != NULL);
    ASSERT_TRUE(fallback != NULL);
    readName->setValue(std::string("heat"));
    writeName->setValue(std::string("warmth"));
    chooseAttribute(read, kKernelContextNodeParamType, "float");
    chooseAttribute(write, kKernelContextNodeParamType, "float");
    fallback->setValue(2.5);
    ASSERT_TRUE(connectPortTo(write, kKernelWriteAttributeValuePort, read, kKernelValueOutput));

    NodePtr sim = sourceAndGravity(graph);
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);
    const int first = 2;
    const int last = 8;

    std::vector<GeoDetail> gpuFrames;
    std::uint64_t gpuSolved = 0;
    {
        ForcedGpuContext gpu;
        if (!gpu.installed()) {
            reportNoGpu(gpu.reason());

            return;
        }
        ForcedGpuPlacement placement;
        for (int frame = first; frame <= last; ++frame) {
            const std::string what = "frame " + std::to_string(frame);
            GeoDetailConstPtr result;
            std::string error;
            ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << what << ": " << error;
            ASSERT_TRUE(result != NULL) << what;
            gpuFrames.push_back(defragmented(*result));
            if (frame == first) {
                EXPECT_EQ(0u, end->getGpuSolvedFrameCount());
                QString message;
                int type = -1;
                sim->getPersistentMessage(&message, &type, false);
                EXPECT_EQ((int)eMessageTypeInfo, type);
                EXPECT_TRUE(message.contains(QString::fromUtf8(graph->getFullyQualifiedName().c_str()))) << message.toStdString();
                EXPECT_TRUE(message.contains(QString::fromUtf8("not compiled for the GPU yet"))) << message.toStdString();
            }
        }
        gpuSolved = end->getGpuSolvedFrameCount();
        EXPECT_EQ((std::uint64_t)(last - first), gpuSolved);
    }

    const GeoDetail& lastFrame = gpuFrames.back();
    const GeoAttribute* warmth = lastFrame.findAttribute(eGeoAttribClassPoint, "warmth");
    ASSERT_TRUE(warmth != nullptr);
    ASSERT_GT(lastFrame.pointCount(), (GeoIndex)0);
    for (std::size_t i = 0; i < (std::size_t)lastFrame.pointCount(); ++i) {
        EXPECT_EQ(2.5f, warmth->get<float>(i)) << i;
    }

    end->resetSimulation();
    for (int frame = first; frame <= last; ++frame) {
        const std::string what = "frame " + std::to_string(frame);
        GeoDetailConstPtr result;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << what << ": " << error;
        ASSERT_TRUE(result != NULL) << what;
        const GeoDetail cpu = defragmented(*result);
        const GeoDetail& got = gpuFrames[(std::size_t)(frame - first)];
        EXPECT_TRUE(pointAttributeNames(cpu) == pointAttributeNames(got)) << what;
        expectSameParticles(cpu, got, what);
        if (::testing::Test::HasFatalFailure()) {
            return;
        }
    }
    EXPECT_EQ(gpuSolved, end->getGpuSolvedFrameCount());
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AGraphWithALoopRunsTheBlockOnTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    const NodePtr graph = kernelGraph();
    ASSERT_TRUE(graph != NULL);
    const NodePtr input = groupOf(graph)->getGroupInputNode(0);
    const NodePtr output = graphOutput(graph);
    const NodePtr begin = createInner(graph, PLUGINID_KERNEL_FORLOOPBEGIN);
    const NodePtr end = createInner(graph, PLUGINID_KERNEL_FORLOOPEND);
    ASSERT_TRUE(input != NULL);
    ASSERT_TRUE(output != NULL);
    ASSERT_TRUE(begin != NULL);
    ASSERT_TRUE(end != NULL);
    for (const NodePtr& block : { begin, end }) {
        const KnobStringPtr values = std::dynamic_pointer_cast<KnobString>(networkOf(block)->getAttributeKnob(kKernelBlockParamValues));
        ASSERT_TRUE(values != NULL);
        values->setValue(std::string("vector p"));
    }
    ASSERT_TRUE(connectPortTo(begin, "p", input, kGeoParticleAttrForce));
    ASSERT_TRUE(connectPortTo(end, kKernelBlockBeginPort, begin, kKernelBlockOutput));
    ASSERT_TRUE(connectPortTo(end, "p", begin, "p"));
    ASSERT_TRUE(connectPortTo(output, kGeoParticleAttrForce, end, "p"));
    NodePtr sim = sourceAndGravity(graph);
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> solverEnd = solver(sim);
    ASSERT_TRUE(solverEnd != NULL);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 4., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    EXPECT_GT(result->pointCount(), (GeoIndex)0);
    EXPECT_EQ(0u, solverEnd->getGpuSolvedFrameCount());

    QString message;
    int type = -1;
    sim->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeInfo, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8(graph->getFullyQualifiedName().c_str()))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("Ran on the CPU"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("loops run on the CPU"))) << message.toStdString();
#endif
}

// Each body is checked against its own CPU solve: the emitter seeds births from its node name, so
// the graph and the snippet see different particles.
TEST_F(ParticleSolverGpuGraphTest, CurlNoiseGraphAndKernelRunOnTheGpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    const NodePtr graph = graphAddingToForce("kernel_CurlNoise");
    ASSERT_TRUE(graph != NULL);
    expectGpuSolveMatchesTheCpu(eGeoParticleSpace3D, graph);
    if (::testing::Test::HasFatalFailure()) {
        return;
    }

    NodePtr kernel = add(PLUGINID_NATRON_PARTICLEKERNEL);
    ASSERT_TRUE(kernel != NULL);
    setString(kernel, kGeoKernelParamSnippet,
              "v@force += curlnoise(vector4(@P * {1, 1, 1} + {0, 0, 0}) + set(0, 0, 0, 0), 4, 2, 0.5) * 1;");
    expectGpuSolveMatchesTheCpu(eGeoParticleSpace3D, kernel);
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AnAbortDropsTheFrame)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 4);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);

    const int last = 3000;
    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    std::atomic<bool> done(false);
    std::thread aborter([&]() {
        while (!done.load() && (end->getGpuSolvedFrameCount() < 20)) {
            std::this_thread::yield();
        }
        abortInfo->setAborted();
    });
    GeoDetailConstPtr result;
    std::string error;
    const EffectInstance::RenderRoIRetCode code = pull(sim, (double)last, &result, &error, abortInfo);
    done = true;
    aborter.join();
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, code) << error;
    const std::uint64_t solved = end->getSolvedFrameCount();
    EXPECT_GE(end->getGpuSolvedFrameCount(), 20u);
    EXPECT_EQ(solved, end->getGpuSolvedFrameCount());
    EXPECT_LT(solved, (std::uint64_t)(last - 1));
    // The start frame and every whole frame, but not the one the abort cut short.
    EXPECT_EQ(solved + 1, end->getSimCache().ramFrameCount());
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AnAbortDoesNotWaitForAKernelCompile)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    const int delay = 3000;
    struct CompileDelay {
        explicit CompileDelay(int milliseconds) { ParticleKernel::delayGpuCompileForTests(milliseconds); }
        ~CompileDelay() { ParticleKernel::delayGpuCompileForTests(0); }
    } compileDelay(delay);
    NodePtr kernel = add(PLUGINID_NATRON_PARTICLEKERNEL);
    ASSERT_TRUE(kernel != NULL);
    // A snippet no other test uses, so this node starts a fresh compile instead of reusing a finished one.
    setString(kernel, kGeoKernelParamSnippet, "v@force.z += 0.25 * @Time; f@abortcompile = 3.5;");
    NodePtr sim = sourceAndGravity(kernel);
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    std::thread aborter([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        abortInfo->setAborted();
    });
    GeoDetailConstPtr result;
    std::string error;
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    const EffectInstance::RenderRoIRetCode code = pull(sim, 4., &result, &error, abortInfo);
    const double waited = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    aborter.join();
    ParticleKernel::delayGpuCompileForTests(0);
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, code) << error;
    EXPECT_LT(waited, delay * 0.5);
    EXPECT_EQ(0u, end->getGpuSolvedFrameCount());

    // The compile the aborted solve started goes on, and the next solve waits for it.
    result.reset();
    error.clear();
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 4., &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    EXPECT_GT(result->pointCount(), (GeoIndex)0);
    EXPECT_GT(end->getGpuSolvedFrameCount(), 0u);
#endif
}

TEST_F(ParticleSolverGpuGraphTest, ProfileCountsAFramesTransfers)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);
    const int first = 2;
    const int last = 3;

    std::vector<ParticleSolveProfile> cpu;
    for (int frame = first; frame <= last; ++frame) {
        GeoDetailConstPtr result;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << error;
        ASSERT_TRUE(result != NULL);
        const ParticleSolveProfile profile = end->lastSolveProfile();
        EXPECT_EQ(frame, profile.frame);
        EXPECT_FALSE(profile.gpu);
        EXPECT_EQ(2, profile.substeps);
        EXPECT_EQ((std::uint64_t)result->pointCount(), profile.live);
        EXPECT_GT(profile.totalMs, 0.);
        cpu.push_back(profile);
    }
    EXPECT_GT(cpu.front().births, 0u);
    EXPECT_EQ(0u, end->getPendingCpuSolveCount());

    {
        // A frame cut short on the CPU leaves no unfinished profile behind.
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        const std::uint64_t solvedBefore = end->getSolvedFrameCount();
        std::atomic<bool> done(false);
        std::thread aborter([&]() {
            while (!done.load() && (end->getSolvedFrameCount() < solvedBefore + 3)) {
                std::this_thread::yield();
            }
            abortInfo->setAborted();
        });
        GeoDetailConstPtr result;
        std::string error;
        const EffectInstance::RenderRoIRetCode code = pull(sim, 3000., &result, &error, abortInfo);
        done = true;
        aborter.join();
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, code) << error;
        EXPECT_EQ(0u, end->getPendingCpuSolveCount());
    }

    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    end->resetSimulation();
    for (int frame = first; frame <= last; ++frame) {
        GeoDetailConstPtr result;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << error;
        ASSERT_TRUE(result != NULL);
        const ParticleSolveProfile profile = end->lastSolveProfile();
        const std::string what = "frame " + std::to_string(frame);
        EXPECT_EQ(frame, profile.frame) << what;
        EXPECT_TRUE(profile.gpu) << what;
        EXPECT_EQ(2, profile.substeps) << what;
        EXPECT_EQ(cpu[(std::size_t)(frame - first)].births, profile.births) << what;
        EXPECT_EQ((std::uint64_t)result->pointCount(), profile.live) << what;
        EXPECT_GT(profile.transfers.uploadBytes, 0u) << what;
        EXPECT_GT(profile.transfers.readbackBytes, 0u) << what;
        EXPECT_GE(profile.submits, 2u) << what;
        EXPECT_GE(profile.totalMs, profile.waitMs + profile.rebaseMs) << what;
        EXPECT_EQ(1u, profile.rebases) << what;
        EXPECT_EQ(frame > first, profile.residentHit) << what;
    }
    EXPECT_EQ((std::uint64_t)(last - first + 1), end->getGpuSolvedFrameCount());
#endif
}

TEST_F(ParticleSolverGpuGraphTest, ProfileWritesJsonLines)
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / ("natron-particle-profile-" + std::to_string((long)::getpid()) + ".jsonl");
    std::filesystem::remove(path);
    struct ProfilePath {
        explicit ProfilePath(const std::string& to) { ParticleSolverEnd::setSolveProfilePathForTests(to); }
        ~ProfilePath() { ParticleSolverEnd::setSolveProfilePathForTests(std::string()); }
    } profilePath(path.string());

    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    const int first = 2;
    const int last = 3;
    for (int frame = first; frame <= last; ++frame) {
        GeoDetailConstPtr result;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << error;
        ASSERT_TRUE(result != NULL);
    }

    std::ifstream in(path);
    ASSERT_TRUE(in.good()) << path.string();
    std::vector<std::string> lines;
    for (std::string line; std::getline(in, line);) {
        lines.push_back(line);
    }
    in.close();
    std::filesystem::remove(path);
    ASSERT_EQ((std::size_t)(last - first + 1), lines.size());
    const std::string node = sim->getFullyQualifiedName();
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        ASSERT_FALSE(line.empty());
        EXPECT_EQ('{', line.front()) << line;
        EXPECT_EQ('}', line.back()) << line;
        EXPECT_NE(std::string::npos, line.find("\"node\":\"" + node + "\"")) << line;
        EXPECT_NE(std::string::npos, line.find("\"frame\":" + std::to_string(first + (int)i) + ",")) << line;
        EXPECT_NE(std::string::npos, line.find("\"path\":\"cpu\"")) << line;
        for (const char* key : { "live", "births", "substeps", "upload_bytes", "upload_ms", "readback_bytes", "readback_ms",
                                 "sync_counts_calls", "sync_counts_ms", "submits", "wait_ms", "birth_cpu_ms", "birth_uploads", "birth_batches", "record_ms",
                                 "total_ms", "resident_hit" }) {
            EXPECT_NE(std::string::npos, line.find("\"" + std::string(key) + "\":")) << key << " in " << line;
        }
    }
}

namespace {

typedef std::array<double, 3> SdfVec;

const double kSdfVoxel = 0.05;

// The box lo..hi of six outward-facing quads, turned by angle radians about the y axis.
GeoDetail
sdfBox(const SdfVec& lo,
       const SdfVec& hi,
       double angle)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(8);
    const double c = std::cos(angle);
    const double s = std::sin(angle);

    for (int i = 0; i < 8; ++i) {
        const double x = (i & 1) ? hi[0] : lo[0];
        const double z = (i & 4) ? hi[2] : lo[2];
        builder.setPointPosition(first + i, c * x + s * z, (i & 2) ? hi[1] : lo[1], -s * x + c * z);
    }
    const int faces[6][4] = { { 0, 4, 6, 2 }, { 1, 3, 7, 5 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 2, 3, 1 }, { 4, 5, 7, 6 } };
    for (const auto& face : faces) {
        const GeoOffset points[4] = { first + face[0], first + face[1], first + face[2], first + face[3] };
        builder.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(points, 4));
    }

    return builder.finish();
}

// One open quad at height y, whose field is unsigned.
GeoDetail
sdfPlane(double y)
{
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(4);
    const double corners[4][2] = { { -0.8, -0.7 }, { 0.75, -0.7 }, { 0.75, 0.65 }, { -0.8, 0.65 } };

    for (int i = 0; i < 4; ++i) {
        builder.setPointPosition(first + i, corners[i][0], y, corners[i][1]);
    }
    const GeoOffset points[4] = { first, first + 1, first + 2, first + 3 };
    builder.appendPrimitive(eGeoPrimitivePolygon, std::span<const GeoOffset>(points, 4));

    return builder.finish();
}

std::shared_ptr<const GeoSdfField>
sdfField(const GeoDetail& collider)
{
    std::string info;
    std::string error;
    std::shared_ptr<const GeoSdfField> field = geoBuildSdfField(collider, kSdfVoxel, &info, &error);

    EXPECT_TRUE(field != NULL) << info << error;

    return field;
}

#ifdef NATRON_HAVE_GPU

const double kSdfTolerance = 1e-5;

// Float positions, three per point, around the box lo..hi: inside it, within a few voxels of its
// faces, around it, far beyond any grid built for it, and on voxel corners, where the GPU's float
// world-to-index may land on either side of a cell boundary.
std::vector<float>
sdfPositions(const SdfVec& lo,
             const SdfVec& hi)
{
    std::mt19937 rng(409);
    std::vector<float> out;
    const auto push = [&out](double x,
                             double y,
                             double z) {
        out.push_back((float)x);
        out.push_back((float)y);
        out.push_back((float)z);
    };
    const auto uniform = [&rng](double a,
                                double b) {
        return std::uniform_real_distribution<double>(a, b)(rng);
    };

    for (int i = 0; i < 64; ++i) {
        push(uniform(lo[0], hi[0]), uniform(lo[1], hi[1]), uniform(lo[2], hi[2]));
    }
    for (int i = 0; i < 192; ++i) {
        SdfVec p = { uniform(lo[0], hi[0]), uniform(lo[1], hi[1]), uniform(lo[2], hi[2]) };
        const int axis = i % 3;
        p[axis] = (((i / 3) % 2) ? hi[axis] : lo[axis]) + uniform(-4. * kSdfVoxel, 4. * kSdfVoxel);
        push(p[0], p[1], p[2]);
    }
    for (int i = 0; i < 64; ++i) {
        push(uniform(lo[0] - 0.5, hi[0] + 0.5), uniform(lo[1] - 0.5, hi[1] + 0.5), uniform(lo[2] - 0.5, hi[2] + 0.5));
    }
    for (int i = 0; i < 32; ++i) {
        const double sign = (i % 2) ? 1. : -1.;
        push(sign * uniform(3., 50.), uniform(-40., 40.), -sign * uniform(3., 50.));
    }
    for (int i = 0; i < 32; ++i) {
        const int k = (int)uniform(-15., 15.);
        push(k * kSdfVoxel, (k % 7) * kSdfVoxel, (k % 5) * kSdfVoxel);
    }

    return out;
}

bool
sdfTransfer(gpu::GpuRuntime& runtime,
            gpu::GpuBuffer& buffer,
            void* data,
            std::size_t bytes,
            bool toDevice)
{
    gpu::TimelineValue done;
    const gpu::HostRange range { data, bytes };
    gpu::GpuStatus s = toDevice ? runtime.upload(range, buffer, 0, done) : runtime.download(buffer, 0, range, done);
    if (s) {
        s = runtime.wait(done);
    }
    EXPECT_TRUE(bool(s)) << s.message;

    return bool(s);
}

// Mirrors NanoVdbTestParams in Kernels/nanovdb_test.slang.
struct NanoVdbTestParams {
    std::uint32_t count;
    std::uint32_t distanceGrid;
    std::uint32_t velocityGrid;
    std::uint32_t flags;
};
static_assert(sizeof(NanoVdbTestParams) == 16);

// kNanoVdbTestHasVelocity in Kernels/nanovdb_test.slang.
const std::uint32_t kNanoVdbTestHasVelocity = 1u;

// Four floats per position: the distance grid's sample, then the velocity grid's or zeros.
bool
nanoVdbSamples(GpuParityRuntime& runtime,
               const NanoVdbDeviceGrids& grids,
               std::uint32_t distanceGrid,
               std::uint32_t velocityGrid,
               const std::vector<float>& positionsIn,
               std::vector<float>* out)
{
    gpu::GpuRuntime& vk = runtime.runtime();
    std::vector<float> positions = positionsIn;
    const std::size_t count = positions.size() / 3;
    std::vector<float> samples(count * 4, std::numeric_limits<float>::quiet_NaN());

    gpu::GpuBuffer* positionBuffer = runtime.buffer(0, positions.size());
    gpu::GpuBuffer* sampleBuffer = runtime.buffer(1, samples.size());
    if (!grids.buffer() || !positionBuffer || !sampleBuffer) {
        ADD_FAILURE() << "no device buffers";

        return false;
    }
    if (!sdfTransfer(vk, *positionBuffer, positions.data(), positions.size() * sizeof(float), true)
        || !sdfTransfer(vk, *sampleBuffer, samples.data(), samples.size() * sizeof(float), true)) {
        return false;
    }

    NanoVdbTestParams p {};
    p.count = (std::uint32_t)count;
    p.distanceGrid = distanceGrid;
    p.velocityGrid = velocityGrid;
    p.flags = (velocityGrid != NanoVdbDeviceGrids::kNoGrid) ? kNanoVdbTestHasVelocity : 0u;

    std::unique_ptr<gpu::GpuRecordContext> context;
    const gpu::GpuStatus created = vk.newRecordContext(context);
    EXPECT_TRUE(bool(created)) << created.message;
    if (!created) {
        return false;
    }
    const gpu::GpuStatus dispatched = context->dispatch(gpu::GpuKernelId::nanovdb_test, { grids.buffer(), positionBuffer, sampleBuffer }, p, { p.count, 1, 1 });
    EXPECT_TRUE(bool(dispatched)) << dispatched.message;
    if (!dispatched) {
        return false;
    }
    const gpu::GpuStatus submitted = context->submitAndWait();
    EXPECT_TRUE(bool(submitted)) << submitted.message;
    context.reset();
    if (!submitted || !sdfTransfer(vk, *sampleBuffer, samples.data(), samples.size() * sizeof(float), false)) {
        return false;
    }
    *out = samples;

    return true;
}

// The GPU samples of field and velocity at positions against geoSdfFieldDistance() and
// geoSdfVelocityAt() at the same float positions.
void
expectSamplesMatch(const std::vector<float>& positions,
                   const std::vector<float>& samples,
                   const GeoSdfField& field,
                   const GeoSdfVelocity* velocity,
                   const std::string& what)
{
    ASSERT_EQ(positions.size() / 3 * 4, samples.size()) << what;
    int failures = 0;
    for (std::size_t i = 0; (i < positions.size() / 3) && (failures < 8); ++i) {
        const SdfVec p = { positions[3 * i], positions[3 * i + 1], positions[3 * i + 2] };
        const std::string where = what + " at (" + std::to_string(p[0]) + ", " + std::to_string(p[1]) + ", " + std::to_string(p[2]) + ")";
        const double distance = geoSdfFieldDistance(field, p);
        const SdfVec v = velocity ? geoSdfVelocityAt(*velocity, p) : SdfVec { 0., 0., 0. };
        bool ok = std::abs((double)samples[4 * i] - distance) <= kSdfTolerance;
        for (int c = 0; c < 3; ++c) {
            ok = ok && (std::abs((double)samples[4 * i + 1 + c] - v[c]) <= kSdfTolerance);
        }
        if (!ok) {
            ++failures;
            ADD_FAILURE() << where << ": GPU distance " << samples[4 * i] << ", CPU " << distance << "; GPU velocity (" << samples[4 * i + 1] << ", "
                          << samples[4 * i + 2] << ", " << samples[4 * i + 3] << "), CPU (" << v[0] << ", " << v[1] << ", " << v[2] << ")";
        }
    }
}

#endif // NATRON_HAVE_GPU

} // namespace

TEST_F(ParticleSolverGpuTest, NanoVdbSamplesMatchTheCpuField)
{
    const SdfVec lo = { -0.52, -0.41, -0.33 };
    const SdfVec hi = { 0.61, 0.47, 0.38 };
    const double angle = 0.08;
    const GeoDetail before = sdfBox(lo, hi, 0.);
    const GeoDetail after = sdfBox(lo, hi, angle);
    const GeoDetail plane = sdfPlane(0.13);

    const std::shared_ptr<const GeoSdfField> boxField = sdfField(before);
    const std::shared_ptr<const GeoSdfField> planeField = sdfField(plane);
    ASSERT_TRUE(boxField != NULL);
    ASSERT_TRUE(planeField != NULL);
    EXPECT_FALSE(geoSdfFieldIsUnsigned(*boxField));
    EXPECT_TRUE(geoSdfFieldIsUnsigned(*planeField));
    const std::shared_ptr<const GeoSdfVelocity> boxVelocity = geoBuildSdfVelocity(before, *boxField, geoColliderPointVelocities(before, &after, 1. / 24.));
    ASSERT_TRUE(boxVelocity != NULL);

    std::string error;
    const std::shared_ptr<const NanoVdbGrid> boxNano = geoSdfFieldNanoVdb(*boxField, &error);
    ASSERT_TRUE(boxNano != NULL) << error;
    const std::shared_ptr<const NanoVdbGrid> velocityNano = geoSdfVelocityNanoVdb(*boxVelocity, &error);
    ASSERT_TRUE(velocityNano != NULL) << error;
    const std::shared_ptr<const NanoVdbGrid> planeNano = geoSdfFieldNanoVdb(*planeField, &error);
    ASSERT_TRUE(planeNano != NULL) << error;
    EXPECT_EQ(eNanoVdbGridFloat, boxNano->type());
    EXPECT_EQ(eNanoVdbGridVec3f, velocityNano->type());
    EXPECT_TRUE(geoSdfFieldNanoVdb(*boxField, &error) == boxNano);
    EXPECT_TRUE(geoSdfVelocityNanoVdb(*boxVelocity, &error) == velocityNano);

    std::string nullError;
    EXPECT_TRUE(nanoVdbConvert(GeoVDBGridBaseConstPtr(), &nullError) == NULL);
    EXPECT_FALSE(nullError.empty());

#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    // A null grid among them, so that the grids after it sit at offsets other than 0.
    const std::shared_ptr<const NanoVdbGrid> held[4] = { planeNano, std::shared_ptr<const NanoVdbGrid>(), boxNano, velocityNano };
    const std::span<const std::shared_ptr<const NanoVdbGrid>> list(held, 4);
    std::unique_ptr<NanoVdbDeviceGrids> grids = NanoVdbDeviceGrids::upload(runtime->runtime(), list, &error);
    ASSERT_TRUE(grids != NULL) << error;
    EXPECT_TRUE(grids->holds(list));
    EXPECT_FALSE(grids->holds(list.first(3)));
    EXPECT_EQ(0u, grids->offset(0));
    EXPECT_EQ(NanoVdbDeviceGrids::kNoGrid, grids->offset(1));
    EXPECT_EQ(NanoVdbDeviceGrids::kNoGrid, grids->offset(4));
    for (std::size_t i : { std::size_t(2), std::size_t(3) }) {
        EXPECT_NE(NanoVdbDeviceGrids::kNoGrid, grids->offset(i));
        EXPECT_NE(0u, grids->offset(i));
        EXPECT_EQ(0u, grids->offset(i) % 32u);
    }

    const std::vector<float> positions = sdfPositions(lo, hi);
    std::vector<float> samples;
    if (nanoVdbSamples(*runtime, *grids, grids->offset(2), grids->offset(3), positions, &samples)) {
        expectSamplesMatch(positions, samples, *boxField, boxVelocity.get(), "closed box");
    }
    if (nanoVdbSamples(*runtime, *grids, grids->offset(0), NanoVdbDeviceGrids::kNoGrid, positions, &samples)) {
        expectSamplesMatch(positions, samples, *planeField, NULL, "open plane");
    }
#endif
}

TEST_F(ParticleSolverGpuTest, NanoVdbGridCacheUploadsEachSetOnce)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    std::vector<std::shared_ptr<const NanoVdbGrid>> made;
    for (std::size_t i = 0; i <= NanoVdbDeviceGridCache::kCapacity; ++i) {
        made.push_back(std::make_shared<const NanoVdbGrid>(eNanoVdbGridFloat, std::vector<std::uint32_t>(8, (std::uint32_t)i)));
    }
    const auto set = [&](std::size_t i) { return std::span<const std::shared_ptr<const NanoVdbGrid>>(&made[i], 1); };
    std::string error;
    {
        NanoVdbDeviceGridCache cache;
        const std::shared_ptr<NanoVdbDeviceGrids> first = cache.find(runtime->runtime(), set(0), &error);
        ASSERT_TRUE(first != NULL) << error;
        EXPECT_TRUE(cache.find(runtime->runtime(), set(0), &error) == first);
        EXPECT_EQ(1u, cache.uploadCount());

        // Past the capacity, the least recently used upload goes.
        for (std::size_t i = 1; i <= NanoVdbDeviceGridCache::kCapacity; ++i) {
            EXPECT_TRUE(cache.find(runtime->runtime(), set(i), &error) != NULL) << error;
        }
        EXPECT_EQ(1u + NanoVdbDeviceGridCache::kCapacity, cache.uploadCount());
        EXPECT_TRUE(cache.find(runtime->runtime(), set(NanoVdbDeviceGridCache::kCapacity), &error) != NULL);
        EXPECT_EQ(1u + NanoVdbDeviceGridCache::kCapacity, cache.uploadCount());
        EXPECT_TRUE(cache.find(runtime->runtime(), set(0), &error) != first);
        EXPECT_EQ(2u + NanoVdbDeviceGridCache::kCapacity, cache.uploadCount());

        cache.clear();
        EXPECT_TRUE(cache.find(runtime->runtime(), set(0), &error) != NULL);
        EXPECT_EQ(3u + NanoVdbDeviceGridCache::kCapacity, cache.uploadCount());
    }
#endif
}

namespace {

#ifdef NATRON_HAVE_GPU

const double kCollideSeconds = 1. / 24.;

// Particles around the box lo..hi heading into it at up to speed: most from outside, some from
// inside it, some massless, dead, stuck to collider 0 or stuck to collider 3.
GeoDetail
collideParticles(const SdfVec& lo,
                 const SdfVec& hi,
                 double speed)
{
    const int count = 3000;
    std::mt19937 random(409);
    std::uniform_real_distribution<double> unit(0., 1.);
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(count);
    GeoAttribute& v = addPointAttribute(builder, kGeoParticleAttrVelocity, eGeoStorageFloat32, 3, eGeoTypeInfoVector);
    GeoAttribute& mass = addPointAttribute(builder, kGeoParticleAttrMass, eGeoStorageFloat32, 1);
    GeoAttribute& dead = addPointAttribute(builder, kGeoParticleAttrDead, eGeoStorageInt32, 1);
    GeoAttribute& stuck = addPointAttribute(builder, kGeoParticleAttrStuck, eGeoStorageInt32, 1);
    GeoAttribute& stuckId = addPointAttribute(builder, kGeoParticleAttrStuckId, eGeoStorageInt32, 1);
    for (int i = 0; i < count; ++i) {
        const std::size_t offset = (std::size_t)(first + i);
        SdfVec p;
        SdfVec aim;
        double length = 0.;
        for (std::size_t c = 0; c < 3; ++c) {
            const double centre = 0.5 * (lo[c] + hi[c]);
            const double half = 0.5 * (hi[c] - lo[c]);
            p[c] = centre + (2. * unit(random) - 1.) * (half + 0.6);
            aim[c] = centre + 0.8 * (2. * unit(random) - 1.) * half - p[c];
            length += aim[c] * aim[c];
        }
        length = std::sqrt(length);
        const double s = speed * (0.2 + 0.8 * unit(random)) / std::max(length, 1e-3);
        const float velocity[3] = { (float)(s * aim[0]), (float)(s * aim[1]), (float)(s * aim[2]) };
        builder.setPointPosition((GeoOffset)offset, p[0], p[1], p[2]);
        v.setTuple<float>(offset, std::span<const float>(velocity, 3));
        mass.set<float>(offset, (i % 53 == 0) ? 0.f : (float)(0.5 + unit(random)));
        dead.set<std::int32_t>(offset, (i % 61 == 0) ? 1 : 0);
        stuck.set<std::int32_t>(offset, (i % 17 == 0) ? 1 : 0);
        stuckId.set<std::int32_t>(offset, (i % 34 == 0) ? 3 : 0);
    }

    return builder.finish();
}

GeoSdfCollideStep
stillStep(const std::shared_ptr<const GeoSdfField>& field,
          GeoParticleIntegratorEnum integrator)
{
    GeoSdfCollideStep step;
    step.integrator = integrator;
    step.seconds = kCollideSeconds;
    step.frames = 1.;
    step.startFrame = 1.;
    step.before.field = field;

    return step;
}

// The collider a at the start of the step and b at its end, each with the velocity of its points
// towards the other.
GeoSdfCollideStep
deformingStep(const GeoDetail& a,
              const GeoDetail& b,
              GeoParticleIntegratorEnum integrator)
{
    GeoSdfCollideStep step = stillStep(sdfField(a), integrator);
    step.after.field = sdfField(b);
    if (step.before.field && step.after.field) {
        step.before.velocity = geoBuildSdfVelocity(a, *step.before.field, geoColliderPointVelocities(a, &b, kCollideSeconds));
        step.after.velocity = geoBuildSdfVelocity(b, *step.after.field, geoColliderPointVelocities(b, &a, -kCollideSeconds));
    }
    step.weightEnd = 1.;

    return step;
}

// source turned by angle radians about the x axis.
GeoDetail
tippedAboutX(const GeoDetail& source,
             double angle)
{
    GeoDetailBuilder builder(source);
    const double c = std::cos(angle);
    const double s = std::sin(angle);

    source.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        const std::array<double, 3> p = source.pointPosition(point);
        builder.setPointPosition(point, p[0], c * p[1] - s * p[2], s * p[1] + c * p[2]);
    });

    return builder.finish();
}

std::vector<GeoAttributeDesc>
collideResidentAttributes()
{
    std::vector<GeoAttributeDesc> out;
    const auto add = [&out](const char* name,
                            GeoStorageEnum storage,
                            int tupleSize,
                            GeoTypeInfoEnum typeInfo) {
        GeoAttributeDesc desc;
        desc.name = name;
        desc.storage = storage;
        desc.tupleSize = tupleSize;
        desc.typeInfo = typeInfo;
        out.push_back(desc);
    };
    add(kGeoParticleAttrStuck, eGeoStorageInt32, 1, eGeoTypeInfoNone);
    add(kGeoParticleAttrStuckId, eGeoStorageInt32, 1, eGeoTypeInfoNone);
    add(kGeoParticleAttrHitNum, eGeoStorageInt32, 1, eGeoTypeInfoNone);
    add(kGeoParticleAttrHitTime, eGeoStorageFloat32, 1, eGeoTypeInfoNone);
    add(kGeoParticleAttrHitPos, eGeoStorageFloat32, 3, eGeoTypeInfoPoint);
    add(kGeoParticleAttrHitN, eGeoStorageFloat32, 3, eGeoTypeInfoNormal);
    add(kGeoParticleAttrHitV, eGeoStorageFloat32, 3, eGeoTypeInfoVector);
    add(kGeoParticleAttrCollideShift, eGeoStorageFloat32, 3, eGeoTypeInfoVector);
    add(kGeoParticleAttrDead, eGeoStorageInt32, 1, eGeoTypeInfoNone);

    return out;
}

struct CollideCall {
    GeoSdfCollideParams params;
    GeoSdfCollideStep step;
};

std::int32_t
pointInt(const GeoDetail& detail,
         const char* name,
         GeoOffset point)
{
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, name);

    return a ? a->get<std::int32_t>((std::size_t)point) : 0;
}

// One substep of source on the CPU and on the GPU: the collisions of calls in order, under the
// same forces, then the step with the first call's integrator. got, if given, receives the GPU's
// particles.
void
expectCollisionsMatch(gpu::GpuRuntime& runtime,
                      const GeoDetail& source,
                      const std::vector<CollideCall>& calls,
                      const std::string& what,
                      GeoDetail* got = nullptr)
{
    ASSERT_FALSE(calls.empty()) << what;
    const GeoParticleIntegratorEnum integrator = calls.front().step.integrator;
    const bool planar = calls.front().step.planar;
    const float dt = (float)calls.front().step.seconds;
    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime, source, &error, collideResidentAttributes());
    ASSERT_TRUE(state != nullptr) << what << ": " << error;

    GeoDetailBuilder cpu { GeoDetail(source) };
    GeoParticles::prepare(cpu);
    const std::vector<float> forces = forcesFor(cpu.detail(), 0);
    setCpuForces(cpu, forces);
    ASSERT_TRUE(uploadForces(*state, forces)) << what;
    GeoIndex hits = 0;
    for (const CollideCall& call : calls) {
        GeoSdfCollideResult result;
        ASSERT_TRUE(geoSdfCollide(cpu, call.params, call.step, &result, &error)) << what << ": " << error;
        hits += result.hits + result.killed + result.stuck;
    }
    EXPECT_GT(hits, (GeoIndex)0) << what;
    geoSdfCollideEndStep(cpu);
    GeoParticles::step(cpu, integrator, dt, planar);

    // Dropped before the runtime, which the GPU context does not own here.
    NanoVdbDeviceGridCache grids;
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus st = runtime.newRecordContext(context);
    ASSERT_TRUE(bool(st) && context != nullptr) << what << ": " << st.message;
    for (std::size_t i = 0; i < calls.size(); ++i) {
        ASSERT_EQ(eParticleGpuDone, ParticleCollide::recordGpu(*state, *context, calls[i].params, calls[i].step, i == 0, &grids, &error))
            << what << " collision " << i << ": " << error;
    }
    ASSERT_EQ(eParticleGpuDone, state->recordStep(*context, integrator, dt, planar, &error)) << what << ": " << error;
    st = context->submitAndWait();
    ASSERT_TRUE(bool(st)) << what << ": " << st.message;

    GeoDetail read;
    ASSERT_TRUE(state->readback(&read, &error)) << what << ": " << error;
    GeoDetailBuilder ended { std::move(read) };
    geoSdfCollideEndStep(ended);
    const GeoDetail gpu = ended.finish();
    EXPECT_TRUE(gpu.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrCollideShift) == nullptr) << what;
    // Float and double resolve a sample at a bisection step or at the surface offset differently
    // for about 0.1% of particles; an edge normal then moves their velocity past kRelative.
    expectSameParticles(cpu.finish(), gpu, what, ((std::size_t)gpu.pointCount() + 999) / 1000);
    if (got) {
        *got = gpu;
    }
}

#endif // NATRON_HAVE_GPU

} // namespace

TEST_F(ParticleSolverGpuTest, CollideResponsesMatchTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const SdfVec lo = { -0.5, -0.4, -0.6 };
    const SdfVec hi = { 0.45, 0.5, 0.55 };
    const GeoDetail box = sdfBox(lo, hi, 0.3);
    const GeoDetail moved = sdfBox({ lo[0] + 0.1, lo[1] + 0.15, lo[2] }, { hi[0] + 0.1, hi[1] + 0.15, hi[2] }, 0.45);
    const std::shared_ptr<const GeoSdfField> boxField = sdfField(box);
    const std::shared_ptr<const GeoSdfField> openField = sdfField(sdfPlane(0.05));
    ASSERT_TRUE(boxField != NULL && openField != NULL);
    const GeoDetail source = collideParticles(lo, hi, 30.);

    const struct {
        GeoSdfCollideResponseEnum response;
        const char* name;
    } responses[] = {
        { eGeoSdfCollideResponseBounce, "Bounce" },
        { eGeoSdfCollideResponseSlide, "Slide" },
        { eGeoSdfCollideResponseStick, "Stick" },
        { eGeoSdfCollideResponseKill, "Kill" },
    };
    for (GeoParticleIntegratorEnum integrator :
         { eGeoParticleIntegratorEuler, eGeoParticleIntegratorSymplecticEuler, eGeoParticleIntegratorConstantAcceleration }) {
        const struct {
            GeoSdfCollideStep step;
            const char* name;
        } colliders[] = {
            { stillStep(boxField, integrator), "still box" },
            { deformingStep(box, moved, integrator), "deforming box" },
            { stillStep(openField, integrator), "open mesh" },
        };
        for (const auto& collider : colliders) {
            ASSERT_TRUE(collider.step.before.field != NULL);
            for (const auto& response : responses) {
                CollideCall call;
                call.params.response = response.response;
                call.params.restitution = 0.6;
                call.params.friction = 0.4;
                call.params.colliderId = 7;
                call.step = collider.step;
                expectCollisionsMatch(runtime->runtime(), source, { call },
                                      std::string(integratorName(integrator)) + " " + collider.name + " " + response.name);
                if (::testing::Test::HasFatalFailure()) {
                    return;
                }
            }
        }
    }

    // The ground plane, with the box and alone.
    for (bool withField : { true, false }) {
        CollideCall call;
        call.params.groundPlane = true;
        call.params.groundOrigin = { 0., -0.3, 0. };
        call.params.groundNormal = { 0.2, 1., -0.1 };
        call.params.friction = 0.2;
        call.step = stillStep(withField ? boxField : std::shared_ptr<const GeoSdfField>(), eGeoParticleIntegratorSymplecticEuler);
        expectCollisionsMatch(runtime->runtime(), source, { call }, withField ? "ground and box" : "ground alone");
        if (::testing::Test::HasFatalFailure()) {
            return;
        }
    }

    // In 2D, particles in the z = 0 plane under forces with a z part, against a box tipped about
    // the x axis and a ground plane leaning along z, whose normals are projected into the plane.
    // The steep box's faces gain little distance per in-plane move, so the particles starting
    // inside it take the longest push-out; the deforming one also moves along z.
    GeoDetailBuilder flat { GeoDetail(source) };
    GeoParticles::flatten(flat);
    const GeoDetail planarSource = flat.finish();
    const std::shared_ptr<const GeoSdfField> tippedField = sdfField(tippedAboutX(box, 0.5));
    const std::shared_ptr<const GeoSdfField> steepField = sdfField(tippedAboutX(box, 1.3));
    ASSERT_TRUE(tippedField != NULL && steepField != NULL);
    const GeoDetail movedAlongZ = sdfBox({ lo[0] + 0.1, lo[1], lo[2] + 0.2 }, { hi[0] + 0.1, hi[1], hi[2] + 0.2 }, 0.45);
    for (GeoParticleIntegratorEnum integrator :
         { eGeoParticleIntegratorEuler, eGeoParticleIntegratorSymplecticEuler, eGeoParticleIntegratorConstantAcceleration }) {
        const struct {
            GeoSdfCollideStep step;
            const char* name;
        } colliders[] = {
            { stillStep(tippedField, integrator), "tipped box" },
            { stillStep(steepField, integrator), "steep box" },
            { deformingStep(tippedAboutX(box, 0.5), tippedAboutX(movedAlongZ, 0.5), integrator), "deforming tipped box" },
        };
        for (const auto& collider : colliders) {
            ASSERT_TRUE(collider.step.before.field != NULL);
            for (const auto& response : responses) {
                CollideCall call;
                call.params.response = response.response;
                call.params.restitution = 0.6;
                call.params.friction = 0.4;
                call.params.colliderId = 7;
                call.step = collider.step;
                call.step.planar = true;
                expectCollisionsMatch(runtime->runtime(), planarSource, { call },
                                      std::string(integratorName(integrator)) + " 2D " + collider.name + " " + response.name);
                if (::testing::Test::HasFatalFailure()) {
                    return;
                }
            }
        }
    }
    CollideCall leaning;
    leaning.params.groundPlane = true;
    leaning.params.groundOrigin = { 0., -0.3, 0. };
    leaning.params.groundNormal = { 0.2, 1., 0.7 };
    leaning.params.friction = 0.2;
    leaning.step = stillStep(tippedField, eGeoParticleIntegratorSymplecticEuler);
    leaning.step.planar = true;
    expectCollisionsMatch(runtime->runtime(), planarSource, { leaning }, "2D leaning ground and tipped box");
#endif
}

// In one step each particle moves 80 times the thickness of a one-voxel wall, and still stops
// at its near side.
TEST_F(ParticleSolverGpuTest, CollideDoesNotTunnelThroughAOneVoxelWall)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const double face = 0.2;
    const std::shared_ptr<const GeoSdfField> wall = sdfField(sdfBox({ -1., -1., face }, { 1., 1., face + kSdfVoxel }, 0.));
    ASSERT_TRUE(wall != NULL);

    const int side = 20;
    GeoDetailBuilder builder;
    const GeoOffset first = builder.appendPoints(side * side);
    GeoAttribute& v = addPointAttribute(builder, kGeoParticleAttrVelocity, eGeoStorageFloat32, 3, eGeoTypeInfoVector);
    for (int i = 0; i < side * side; ++i) {
        const GeoOffset offset = first + i;
        builder.setPointPosition(offset, -0.8 + 1.6 * (i % side) / (side - 1), -0.8 + 1.6 * (i / side) / (side - 1), -0.5);
        const float velocity[3] = { 0.f, 0.f, (float)(80. * kSdfVoxel / kCollideSeconds) };
        v.setTuple<float>((std::size_t)offset, std::span<const float>(velocity, 3));
    }
    const GeoDetail source = builder.finish();

    CollideCall call;
    call.params.restitution = 1.;
    call.step = stillStep(wall, eGeoParticleIntegratorEuler);
    GeoDetail got;
    expectCollisionsMatch(runtime->runtime(), source, { call }, "one-voxel wall", &got);
    if (::testing::Test::HasFatalFailure()) {
        return;
    }
    ASSERT_EQ((GeoIndex)(side * side), got.pointCount());
    got.pointMap().forEachLive([&](GeoIndex index, GeoOffset offset) {
        EXPECT_LT(got.pointPosition(offset)[2], face) << "particle " << index;
        EXPECT_EQ(1, pointInt(got, kGeoParticleAttrHitNum, offset)) << "particle " << index;
    });
#endif
}

// A box that bounces, then an open mesh with a ground plane that sticks, in one substep.
TEST_F(ParticleSolverGpuTest, ChainedCollidesMatchTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const SdfVec lo = { -0.3, 0.1, -0.35 };
    const SdfVec hi = { 0.35, 0.5, 0.3 };
    const std::shared_ptr<const GeoSdfField> boxField = sdfField(sdfBox(lo, hi, 0.2));
    const std::shared_ptr<const GeoSdfField> openField = sdfField(sdfPlane(-0.2));
    ASSERT_TRUE(boxField != NULL && openField != NULL);
    const GeoDetail source = collideParticles({ -0.5, -0.4, -0.5 }, { 0.5, 0.5, 0.5 }, 30.);

    for (GeoParticleIntegratorEnum integrator :
         { eGeoParticleIntegratorEuler, eGeoParticleIntegratorSymplecticEuler, eGeoParticleIntegratorConstantAcceleration }) {
        CollideCall bounce;
        bounce.params.restitution = 0.7;
        bounce.params.friction = 0.3;
        bounce.params.colliderId = 1;
        bounce.step = stillStep(boxField, integrator);
        CollideCall stick;
        stick.params.response = eGeoSdfCollideResponseStick;
        stick.params.colliderId = 3;
        stick.params.groundPlane = true;
        stick.params.groundOrigin = { 0., -0.35, 0. };
        stick.step = stillStep(openField, integrator);
        expectCollisionsMatch(runtime->runtime(), source, { bounce, stick }, std::string(integratorName(integrator)) + " chained");
        if (::testing::Test::HasFatalFailure()) {
            return;
        }
    }
#endif
}

// ParticleEmit -> ParticleForce -> ParticleCollide against a rising cube, over several frames.
TEST_F(ParticleSolverGpuGraphTest, CollideMatchesTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    for (GeoParticleSpaceEnum space : { eGeoParticleSpace3D, eGeoParticleSpace2D }) {
        NodePtr collide = add(PLUGINID_NATRON_PARTICLECOLLIDE);
        NodePtr cube = primitive(eGeoShapeCube);
        ASSERT_TRUE(collide != NULL && cube != NULL);
        // Three units across, its top at y = 0.01 frame - 0.35, under the grid the particles
        // are born on.
        NodePtr rising = kernel(cube, "@P.x = 3.0 * @P.x; @P.z = 3.0 * @P.z; @P.y = 0.01 * @Frame - 0.35 + 2.0 * (@P.y - 0.5);");
        ASSERT_TRUE(rising != NULL);
        connectNodes(rising, collide, 1, true);
        setDouble(collide, kParticleCollideParamVoxelSize, 0.1);
        setDouble(collide, kParticleCollideParamFriction, 0.3);
        expectGpuSolveMatchesTheCpu(space, NodePtr(), collide);
        if (::testing::Test::HasFatalFailure()) {
            return;
        }
    }
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AStillColliderIsUploadedOnce)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr collide = add(PLUGINID_NATRON_PARTICLECOLLIDE);
    NodePtr cube = primitive(eGeoShapeCube);
    ASSERT_TRUE(collide != NULL && cube != NULL);
    NodePtr ground = kernel(cube, "@P.x = 3.0 * @P.x; @P.z = 3.0 * @P.z; @P.y = 2.0 * (@P.y - 0.5) - 0.3;");
    ASSERT_TRUE(ground != NULL);
    connectNodes(ground, collide, 1, true);
    setDouble(collide, kParticleCollideParamVoxelSize, 0.1);
    NodePtr sim = sourceAndGravity(NodePtr(), collide);
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);

    const int first = 2;
    const int last = 8;
    for (int frame = first; frame <= last; ++frame) {
        GeoDetailConstPtr result;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << error;
    }
    EXPECT_EQ((std::uint64_t)(last - first + 1), end->getGpuSolvedFrameCount());
    EXPECT_EQ(1u, end->getColliderGridUploadCount());

    end->resetSimulation();
    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)first, &result, &error)) << error;
    EXPECT_EQ(2u, end->getColliderGridUploadCount());
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AFailingEmitterKeepsTheSolveOnTheCpuUntilItChanges)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);
    NodePtr source;
    for (const NodePtr& node : _nodes) {
        if (node->getPluginID() == PLUGINID_NATRON_PARTICLEEMIT) {
            source = node;
        }
    }
    ASSERT_TRUE(source != NULL);
    setString(source, kParticleEmitParamDensityAttribute, "nosuchattr");

    GeoDetailConstPtr result;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 2., &result, &error));
    const std::uint64_t attempted = end->getGpuAttemptedFrameCount();
    EXPECT_GE(attempted, 1u);
    error.clear();
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 2., &result, &error));
    EXPECT_NE(std::string::npos, error.find("nosuchattr")) << error;
    EXPECT_EQ(attempted, end->getGpuAttemptedFrameCount());
    EXPECT_EQ(0u, end->getGpuSolvedFrameCount());

    setString(source, kParticleEmitParamDensityAttribute, std::string());
    error.clear();
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 2., &result, &error)) << error;
    EXPECT_GT(end->getGpuSolvedFrameCount(), 0u);
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AnEmptySourcePassesTheParticlesThrough)
{
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);
    NodePtr source;
    NodePtr grid;
    NodePtr begin;
    for (const NodePtr& node : _nodes) {
        if (node->getPluginID() == PLUGINID_NATRON_PARTICLEEMIT) {
            source = node;
            grid = node->getInput(1);
        } else if (node->getPluginID() == PLUGINID_NATRON_PARTICLESOLVERBEGIN) {
            begin = node;
        }
    }
    ASSERT_TRUE(source != NULL && grid != NULL && begin != NULL);
    NodePtr empty = begin->getInput(0);
    ASSERT_TRUE(empty != NULL);
    disconnectNodes(grid, source, true);
    disconnectNodes(empty, begin, true);
    connectNodes(grid, begin, 0, true);
    GeoDetailConstPtr initial;
    std::string initialError;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(grid, 1., &initial, &initialError)) << initialError;
    ASSERT_TRUE(initial != NULL);
    ASSERT_GT(initial->pointCount(), (GeoIndex)0);

    std::vector<GeoDetailConstPtr> cpu;
    for (int frame = 2; frame <= 4; ++frame) {
        GeoDetailConstPtr result;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << "CPU frame " << frame << ": " << error;
        ASSERT_TRUE(result != NULL);
        EXPECT_EQ(initial->pointCount(), result->pointCount()) << "CPU frame " << frame;
        cpu.push_back(result);
    }
    QString message;
    int type = 0;
    source->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeInfo, type) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("Source"))) << message.toStdString();

#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    end->resetSimulation();
    for (int frame = 2; frame <= 4; ++frame) {
        GeoDetailConstPtr result;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << "GPU frame " << frame << ": " << error;
        ASSERT_TRUE(result != NULL);
        const std::string what = "GPU frame " + std::to_string(frame);
        expectSameParticles(defragmented(*cpu[(std::size_t)(frame - 2)]), defragmented(*result), what);
    }
    EXPECT_GT(end->getGpuSolvedFrameCount(), 0u);
#endif
}

TEST_F(ParticleSolverGpuTest, RebasedStateMatchesAFreshUpload)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const SdfVec lo = { -0.5, -0.4, -0.6 };
    const SdfVec hi = { 0.45, 0.5, 0.55 };
    const std::shared_ptr<const GeoSdfField> boxField = sdfField(sdfBox(lo, hi, 0.3));
    ASSERT_TRUE(boxField != NULL);
    CollideCall call;
    call.params.response = eGeoSdfCollideResponseKill;
    call.params.colliderId = 7;
    call.step = stillStep(boxField, eGeoParticleIntegratorSymplecticEuler);
    const std::vector<GeoAttributeDesc> ensure = collideResidentAttributes();
    NanoVdbDeviceGridCache grids;

    const auto collideAndStep = [&](ParticleGpuState& state, GeoDetail* out) {
        std::string error;
        std::unique_ptr<gpu::GpuRecordContext> context;
        gpu::GpuStatus st = runtime->runtime().newRecordContext(context);
        ASSERT_TRUE(bool(st) && context != nullptr) << st.message;
        ASSERT_EQ(eParticleGpuDone, ParticleCollide::recordGpu(state, *context, call.params, call.step, true, &grids, &error)) << error;
        ASSERT_EQ(eParticleGpuDone, state.recordStep(*context, call.step.integrator, (float)call.step.seconds, false, &error)) << error;
        st = context->submitAndWait();
        ASSERT_TRUE(bool(st)) << st.message;
        GeoDetail read;
        ASSERT_TRUE(state.readback(&read, &error)) << error;
        GeoDetailBuilder ended { std::move(read) };
        geoSdfCollideEndStep(ended);
        *out = ended.finish();
    };

    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime->runtime(), collideParticles(lo, hi, 30.), &error, ensure);
    ASSERT_TRUE(state != nullptr) << error;

    // Births: new particles after the uploaded ones, as an emitter appends them.
    GeoDetailBuilder births { GeoDetail(state->source()) };
    const GeoIndex old = births.detail().pointCount();
    const GeoIndex born = 500;
    const GeoOffset first = births.appendPoints(born);
    GeoAttribute* ids = births.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrId);
    GeoAttribute* velocities = births.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrVelocity);
    ASSERT_TRUE(ids != nullptr && velocities != nullptr);
    for (GeoIndex i = 0; i < born; ++i) {
        const std::size_t offset = (std::size_t)(first + i);
        births.setPointPosition((GeoOffset)offset, -1.2 + 0.004 * i, 0.05 * (i % 7), 0.1);
        const float velocity[3] = { 12.f, 0.f, 0.f };
        velocities->setTuple<float>(offset, std::span<const float>(velocity, 3));
        ids->set<std::int32_t>(offset, (std::int32_t)(old + i));
    }
    ASSERT_EQ(eParticleGpuAppended, state->append(births.finish(), &error)) << error;

    GeoDetail output;
    collideAndStep(*state, &output);
    if (::testing::Test::HasFatalFailure()) {
        return;
    }
    ASSERT_LT(output.pointCount(), old + born);

    ASSERT_TRUE(state->rebase(output, ensure, std::function<bool()>(), &error)) << error;
    EXPECT_EQ(output.pointCount(), state->source().pointCount());
    std::unique_ptr<ParticleGpuState> fresh = ParticleGpuState::upload(runtime->runtime(), output, &error, ensure);
    ASSERT_TRUE(fresh != nullptr) << error;

    GeoDetail rebased;
    collideAndStep(*state, &rebased);
    GeoDetail uploaded;
    collideAndStep(*fresh, &uploaded);
    if (::testing::Test::HasFatalFailure()) {
        return;
    }
    expectSameParticles(uploaded, rebased, "rebased");
    EXPECT_EQ(uploaded.contentHash(), rebased.contentHash());
#endif
}

TEST_F(ParticleSolverGpuTest, AnIdleStateIsEvictedUnderPressure)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoDetail source = makeParticles();
    std::string error;
    std::unique_ptr<ParticleGpuState> kept = ParticleGpuState::upload(runtime->runtime(), source, &error);
    ASSERT_TRUE(kept != nullptr) << error;
    EXPECT_GT(kept->deviceBytes(), 0u);
    bool keptEvicted = false;
    kept->markIdle([&keptEvicted] { keptEvicted = true; });
    EXPECT_TRUE(kept->takeFromIdle());
    EXPECT_FALSE(keptEvicted);

    std::unique_ptr<ParticleGpuState> idle = ParticleGpuState::upload(runtime->runtime(), source, &error);
    ASSERT_TRUE(idle != nullptr) << error;
    int evictions = 0;
    idle->markIdle([&evictions] { ++evictions; });
    // Beyond the pooled free buffers, which the pool gives back before asking any owner.
    (void)runtime->runtime().pool().evict(runtime->runtime().pool().stats().pooledBytes + idle->deviceBytes());
    EXPECT_EQ(1, evictions);
    EXPECT_FALSE(idle->takeFromIdle());
    EXPECT_FALSE(keptEvicted);
    idle.reset();

    GeoDetail read;
    EXPECT_TRUE(kept->readback(&read, &error)) << error;
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AForwardSolveUploadsOnce)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);

    // The first frame goes up from the start frame, which has no particles: its bytes per birth
    // bound those of every later frame, which uploads its births only.
    const int first = 2;
    const int last = 10;
    std::uint64_t perBirth = 0;
    std::uint64_t previousLive = 0;
    for (int frame = first; frame <= last; ++frame) {
        GeoDetailConstPtr result;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << error;
        ASSERT_TRUE(result != NULL);
        const ParticleSolveProfile profile = end->lastSolveProfile();
        const std::string what = "frame " + std::to_string(frame);
        ASSERT_TRUE(profile.gpu) << what;
        ASSERT_GT(profile.births, 0u) << what;
        if (frame == first) {
            EXPECT_FALSE(profile.residentHit) << what;
            perBirth = (profile.transfers.uploadBytes + profile.births - 1) / profile.births;
        } else {
            EXPECT_TRUE(profile.residentHit) << what;
            EXPECT_LE(profile.transfers.uploadBytes, profile.births * perBirth + 256) << what;
            EXPECT_GT(previousLive * perBirth, (std::uint64_t)256) << what;
        }
        previousLive = profile.live;
    }
    EXPECT_EQ((std::uint64_t)(last - first), end->getResidentFrameCount());
    EXPECT_EQ(1u, end->getResidentViewCount());

    // A walk over several frames goes on from the device too.
    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)(last + 4), &result, &error)) << error;
    EXPECT_EQ((std::uint64_t)(last + 4 - first), end->getResidentFrameCount());
    EXPECT_EQ(end->getGpuAttemptedFrameCount() - 1, end->getResidentFrameCount());
#endif
}

TEST_F(ParticleSolverGpuGraphTest, ResidentFramesMatchTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr collide = add(PLUGINID_NATRON_PARTICLECOLLIDE);
    NodePtr cube = primitive(eGeoShapeCube);
    ASSERT_TRUE(collide != NULL && cube != NULL);
    NodePtr rising = kernel(cube, "@P.x = 3.0 * @P.x; @P.z = 3.0 * @P.z; @P.y = 0.01 * @Frame - 0.35 + 2.0 * (@P.y - 0.5);");
    ASSERT_TRUE(rising != NULL);
    connectNodes(rising, collide, 1, true);
    setDouble(collide, kParticleCollideParamVoxelSize, 0.1);
    setDouble(collide, kParticleCollideParamFriction, 0.3);
    expectGpuSolveMatchesTheCpu(eGeoParticleSpace3D, NodePtr(), collide, true);
#endif
}

TEST_F(ParticleSolverGpuGraphTest, ScrubbingBackUploadsAgain)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    // Without the cache, going back solves again from the start frame.
    KnobBoolPtr cacheSimulation = std::dynamic_pointer_cast<KnobBool>(sim->getKnobByName(kGeoSolverEndParamCacheSimulation));
    ASSERT_TRUE(cacheSimulation != NULL);
    cacheSimulation->setValue(false);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);

    const auto uploads = [&end]() { return end->getGpuAttemptedFrameCount() - end->getResidentFrameCount(); };
    GeoDetailConstPtr forward;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 4., &forward, &error)) << error;
    ASSERT_TRUE(forward != NULL);
    GeoDetailConstPtr ahead;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 6., &ahead, &error)) << error;
    EXPECT_EQ(1u, uploads());

    GeoDetailConstPtr back;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 4., &back, &error)) << error;
    ASSERT_TRUE(back != NULL);
    EXPECT_EQ(2u, uploads());
    EXPECT_TRUE(end->lastSolveProfile().residentHit);
    expectSameParticles(defragmented(*forward), defragmented(*back), "frame 4 again");
#endif
}

TEST_F(ParticleSolverGpuGraphTest, ResetSimulationDropsTheResidentState)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);

    GeoDetailConstPtr result;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 4., &result, &error)) << error;
    EXPECT_EQ(1u, end->getResidentViewCount());
    end->resetSimulation();
    EXPECT_EQ(0u, end->getResidentViewCount());

    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 4., &result, &error)) << error;
    EXPECT_EQ(2u, end->getGpuAttemptedFrameCount() - end->getResidentFrameCount());
    EXPECT_EQ(1u, end->getResidentViewCount());
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AnUpstreamEditDropsTheResidentState)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr push = add(PLUGINID_NATRON_PARTICLEKERNEL);
    ASSERT_TRUE(push != NULL);
    setString(push, kGeoKernelParamSnippet, "v@force.x += 1.0;");
    NodePtr sim = sourceAndGravity(push);
    ASSERT_TRUE(sim != NULL);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);
    const int last = 6;

    // The edited body's frames on the CPU.
    setString(push, kGeoKernelParamSnippet, "v@force.x += 3.0;");
    std::vector<GeoDetail> cpu;
    for (int frame = 2; frame <= last; ++frame) {
        GeoDetailConstPtr result;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << error;
        ASSERT_TRUE(result != NULL);
        cpu.push_back(defragmented(*result));
    }
    setString(push, kGeoKernelParamSnippet, "v@force.x += 1.0;");

    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    end->resetSimulation();
    for (int frame = 2; frame <= 4; ++frame) {
        GeoDetailConstPtr result;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << error;
    }
    ASSERT_EQ(3u, end->getGpuSolvedFrameCount());
    EXPECT_EQ(1u, end->getResidentViewCount());

    setString(push, kGeoKernelParamSnippet, "v@force.x += 3.0;");
    for (int frame = 2; frame <= last; ++frame) {
        GeoDetailConstPtr result;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << error;
        ASSERT_TRUE(result != NULL);
        const std::string what = "frame " + std::to_string(frame);
        expectSameParticles(cpu[(std::size_t)(frame - 2)], defragmented(*result), what);
        EXPECT_EQ(frame > 2, end->lastSolveProfile().residentHit) << what;
    }
    EXPECT_EQ(2u, end->getGpuAttemptedFrameCount() - end->getResidentFrameCount());
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AnAbortDropsTheResidentState)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 4);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    std::atomic<bool> done(false);
    std::thread aborter([&]() {
        while (!done.load() && (end->getGpuSolvedFrameCount() < 10)) {
            std::this_thread::yield();
        }
        abortInfo->setAborted();
    });
    GeoDetailConstPtr result;
    std::string error;
    const EffectInstance::RenderRoIRetCode code = pull(sim, 3000., &result, &error, abortInfo);
    done = true;
    aborter.join();
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeAborted, code) << error;
    // The frame the abort cut short took the particles off the device with it.
    EXPECT_EQ(0u, end->getResidentViewCount());

    // The walk goes on from the last kept frame, uploading it, and gives what a solve that was
    // never cut short gives.
    const int kept = 1 + (int)end->getSolvedFrameCount();
    const std::uint64_t uploads = end->getGpuAttemptedFrameCount() - end->getResidentFrameCount();
    error.clear();
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)(kept + 3), &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    EXPECT_EQ(uploads + 1, end->getGpuAttemptedFrameCount() - end->getResidentFrameCount());
    const GeoDetail resumed = defragmented(*result);

    end->resetSimulation();
    error.clear();
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)(kept + 3), &result, &error)) << error;
    ASSERT_TRUE(result != NULL);
    expectSameParticles(defragmented(*result), resumed, "resumed");
#endif
}

TEST_F(ParticleSolverGpuGraphTest, TwoSolversShareTheDevice)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr push = add(PLUGINID_NATRON_PARTICLEKERNEL);
    ASSERT_TRUE(push != NULL);
    setString(push, kGeoKernelParamSnippet, "v@force.z += 2.0;");
    const NodePtr sims[2] = { sourceAndGravity(), sourceAndGravity(push) };
    ASSERT_TRUE(sims[0] != NULL && sims[1] != NULL);
    const std::shared_ptr<ParticleSolverEnd> ends[2] = { solver(sims[0]), solver(sims[1]) };
    ASSERT_TRUE(ends[0] != NULL && ends[1] != NULL);
    const int first = 2;
    const int last = 10;

    std::vector<GeoDetail> cpu[2];
    for (int i = 0; i < 2; ++i) {
        for (int frame = first; frame <= last; ++frame) {
            GeoDetailConstPtr result;
            std::string error;
            ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sims[i], (double)frame, &result, &error)) << error;
            ASSERT_TRUE(result != NULL);
            cpu[i].push_back(defragmented(*result));
        }
    }

    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    ends[0]->resetSimulation();
    ends[1]->resetSimulation();
    for (int frame = first; frame <= last; ++frame) {
        for (int i = 0; i < 2; ++i) {
            GeoDetailConstPtr result;
            std::string error;
            ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sims[i], (double)frame, &result, &error)) << error;
            ASSERT_TRUE(result != NULL);
            const std::string what = "solver " + std::to_string(i) + " frame " + std::to_string(frame);
            expectSameParticles(cpu[i][(std::size_t)(frame - first)], defragmented(*result), what);
            if (::testing::Test::HasFatalFailure()) {
                return;
            }
        }
    }
    for (int i = 0; i < 2; ++i) {
        EXPECT_EQ((std::uint64_t)(last - first + 1), ends[i]->getGpuSolvedFrameCount()) << i;
        EXPECT_EQ((std::uint64_t)(last - first), ends[i]->getResidentFrameCount()) << i;
        EXPECT_EQ(1u, ends[i]->getResidentViewCount()) << i;
    }
#endif
}

#ifdef NATRON_HAVE_GPU
namespace {

// Steps source once on the device, appends born particles to it there without reading it back,
// and compares the particles read back with the stepped particles read back and the births
// appended on the host. growth also expects a chunk to have grown.
void
expectBirthsAppendOnTheDevice(gpu::GpuRuntime& runtime,
                              const GeoDetail& source,
                              GeoIndex born,
                              bool growth,
                              const std::string& what)
{
    const float dt = 0.04f;
    std::string error;
    GeoDetail stepped;
    {
        std::unique_ptr<ParticleGpuState> reference = ParticleGpuState::upload(runtime, source, &error);
        ASSERT_TRUE(reference != nullptr) << what << ": " << error;
        ASSERT_EQ(eParticleGpuDone, reference->step(eGeoParticleIntegratorSymplecticEuler, dt, false, std::function<bool()>(), &error)) << what << ": " << error;
        ASSERT_TRUE(reference->readback(&stepped, &error)) << what << ": " << error;
    }
    ASSERT_LT(stepped.pointCount(), source.pointCount()) << what;

    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime, source, &error);
    ASSERT_TRUE(state != nullptr) << what << ": " << error;
    ASSERT_EQ(eParticleGpuDone, state->step(eGeoParticleIntegratorSymplecticEuler, dt, false, std::function<bool()>(), &error)) << what << ": " << error;
    std::size_t capacity = 0;
    for (std::size_t c = 0; c < state->chunkCount(); ++c) {
        capacity += state->chunk(c).capacity;
    }
    const std::size_t chunks = state->chunkCount();

    GeoDetailBuilder schema { state->birthSchema() };
    ASSERT_EQ((GeoIndex)0, schema.detail().pointCount()) << what;
    const GeoOffset first = schema.appendPoints(born);
    GeoAttribute* flavour = schema.attributeForWriting(eGeoAttribClassPoint, "flavour");
    GeoAttribute* temperature = schema.attributeForWriting(eGeoAttribClassPoint, "temperature");
    ASSERT_TRUE(flavour != nullptr && temperature != nullptr) << what;
    for (GeoIndex i = 0; i < born; ++i) {
        const std::size_t offset = (std::size_t)(first + i);
        schema.setPointPosition((GeoOffset)offset, 0.001 * (double)i, -0.002 * (double)i, 0.5);
        flavour->set<std::int32_t>(offset, (std::int32_t)(1000000 + i));
        temperature->set<float>(offset, (float)i);
    }
    const GeoDetail births = schema.finish();

    GeoDetail expected;
    {
        GeoDetailBuilder host { defragmented(stepped) };
        const GeoOffset at = host.appendPoints(born);
        std::vector<std::pair<GeoOffset, GeoOffset>> pairs((std::size_t)born);
        for (GeoIndex i = 0; i < born; ++i) {
            pairs[(std::size_t)i] = std::make_pair(at + (GeoOffset)i, first + (GeoOffset)i);
        }
        geoCopyElements(host, births, eGeoAttribClassPoint, std::span<const std::pair<GeoOffset, GeoOffset>>(pairs));
        expected = host.finish();
    }

    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus st = runtime.newRecordContext(context);
    ASSERT_TRUE(bool(st) && context != nullptr) << what << ": " << st.message;
    std::vector<gpu::TimelineValue> uploads;
    ASSERT_EQ(eParticleGpuAppended, state->appendBirths(*context, births, &uploads, &error)) << what << ": " << error;
    EXPECT_FALSE(uploads.empty()) << what;
    for (const gpu::TimelineValue& upload : uploads) {
        st = runtime.wait(upload);
        ASSERT_TRUE(bool(st)) << what << ": " << st.message;
    }
    st = context->submitAndWait();
    ASSERT_TRUE(bool(st)) << what << ": " << st.message;
    EXPECT_EQ(0u, state->profile().syncCountsCalls) << what;
    EXPECT_EQ(source.pointCount() + born, state->source().pointCount()) << what;
    if (growth) {
        std::size_t grown = 0;
        for (std::size_t c = 0; c < state->chunkCount(); ++c) {
            grown += state->chunk(c).capacity;
        }
        EXPECT_GT(grown, capacity) << what;
        EXPECT_EQ(chunks, state->chunkCount()) << what;
    }

    GeoDetail got;
    ASSERT_TRUE(state->readback(&got, &error)) << what << ": " << error;
    EXPECT_EQ(1u, state->profile().syncCountsCalls) << what;
    expectSameParticles(defragmented(expected), defragmented(got), what);
}

} // namespace
#endif // NATRON_HAVE_GPU

TEST_F(ParticleSolverGpuTest, BirthsAppendAfterTheLiveParticlesWithoutSyncingCounts)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    expectBirthsAppendOnTheDevice(runtime->runtime(), makeParticles(), 37, false, "few births");
#endif
}

TEST_F(ParticleSolverGpuTest, GrowthCopiesOnTheDevice)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    expectBirthsAppendOnTheDevice(runtime->runtime(), makeParticles(), 3 * kGeoPageSize + 17, true, "growth");
#endif
}

TEST_F(ParticleSolverGpuTest, BirthsSpillIntoNewChunks)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    const GeoDetail source = makeParticles();
    std::string error;
    std::size_t columns = 0;
    {
        std::unique_ptr<ParticleGpuState> whole = ParticleGpuState::upload(runtime->runtime(), source, &error);
        ASSERT_TRUE(whole != nullptr) << error;
        columns = whole->columns().size();
    }
    const std::uint64_t pageBytes = std::uint64_t(columns) * 4u * kGeoPageSize;
    std::uint64_t limit = pageBytes;
    while (gpu::largestSizeWithin(limit) < pageBytes) {
        limit += pageBytes / 8 + 1;
    }
    gpu::GpuRecordContext::setMaxStorageBufferBytesForTests(limit);
    expectBirthsAppendOnTheDevice(runtime->runtime(), source, 2 * kGeoPageSize + 5, false, "chunked");
    gpu::GpuRecordContext::setMaxStorageBufferBytesForTests(0);
#endif
}

TEST_F(ParticleSolverGpuTest, BirthsBringingAnAttributeAreRefused)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    std::unique_ptr<GpuParityRuntime> runtime;
    if (!createRuntime(runtime)) {
        return;
    }
    std::string error;
    std::unique_ptr<ParticleGpuState> state = ParticleGpuState::upload(runtime->runtime(), makeParticles(), &error);
    ASSERT_TRUE(state != nullptr) << error;
    const GeoIndex before = state->source().pointCount();
    GeoDetailBuilder schema { state->birthSchema() };
    schema.appendPoints(4);
    addPointAttribute(schema, "brandnew", eGeoStorageFloat32, 1);
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus st = runtime->runtime().newRecordContext(context);
    ASSERT_TRUE(bool(st) && context != nullptr) << st.message;
    std::vector<gpu::TimelineValue> uploads;
    EXPECT_EQ(eParticleGpuAppendColumns, state->appendBirths(*context, schema.finish(), &uploads, &error)) << error;
    EXPECT_TRUE(uploads.empty());
    EXPECT_EQ(before, state->source().pointCount());
    st = context->submitAndWait();
    EXPECT_TRUE(bool(st)) << st.message;
#endif
}

// The emitter's births go up without reading the particles back: the frame's only wait is for its
// readback, and the only count sync the readback's own. Frame 2 is exempt: its births bring life
// and pscale, which the empty start frame lacks, so they join the particles read back.
TEST_F(ParticleSolverGpuGraphTest, TheEmitterPathWaitsOncePerFrame)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 4);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);
    for (int frame = 2; frame <= 6; ++frame) {
        GeoDetailConstPtr result;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << error;
        ASSERT_TRUE(result != NULL);
        const ParticleSolveProfile profile = end->lastSolveProfile();
        const std::string what = "frame " + std::to_string(frame);
        EXPECT_TRUE(profile.gpu) << what;
        EXPECT_GT(profile.births, 0u) << what;
        if (frame == 2) {
            continue;
        }
        EXPECT_EQ(1u, profile.waits) << what;
        EXPECT_EQ(1u, profile.transfers.syncCountsCalls) << what;
        EXPECT_EQ(4u, profile.submits) << what;
    }
    EXPECT_EQ(5u, end->getGpuSolvedFrameCount());
#endif
}

TEST_F(ParticleSolverGpuGraphTest, AnAbortDuringBirthsStopsPromptly)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 8);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    std::atomic<bool> done(false);
    std::chrono::steady_clock::time_point abortedAt;
    std::thread aborter([&]() {
        while (!done.load() && (end->getGpuSolvedFrameCount() < 5)) {
            std::this_thread::yield();
        }
        abortedAt = std::chrono::steady_clock::now();
        abortInfo->setAborted();
    });
    GeoDetailConstPtr result;
    std::string error;
    const EffectInstance::RenderRoIRetCode code = pull(sim, 3000., &result, &error, abortInfo);
    const std::chrono::steady_clock::time_point returned = std::chrono::steady_clock::now();
    done = true;
    aborter.join();
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, code) << error;
    EXPECT_GE(end->getGpuSolvedFrameCount(), 5u);
    const double abortMs = std::chrono::duration<double, std::milli>(returned - abortedAt).count();
    EXPECT_LT(abortMs, 200.);
#endif
}

#ifdef NATRON_HAVE_GPU
namespace {

// Keeps every particle substep submitted while it lives queued on the device, behind a timeline
// value only it signals.
class SubstepHold {
public:
    explicit SubstepHold(gpu::GpuDevice& device)
        : _device(device)
    {
        if (!_device.createTimelineSemaphore(0, _semaphore).ok()) {
            _semaphore = VK_NULL_HANDLE;

            return;
        }
        const gpu::TimelineValue until { _semaphore, 1 };
        ParticleSolverEnd::holdSubstepsForTests(&until);
    }

    ~SubstepHold()
    {
        release();
    }

    SubstepHold(const SubstepHold&) = delete;
    SubstepHold& operator=(const SubstepHold&) = delete;

    bool created() const { return _semaphore != VK_NULL_HANDLE; }

    void release()
    {
        if (_semaphore == VK_NULL_HANDLE) {
            return;
        }
        ParticleSolverEnd::holdSubstepsForTests(nullptr);
        VkSemaphoreSignalInfo si { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO };
        si.semaphore = _semaphore;
        si.value = 1;
        EXPECT_EQ(VK_SUCCESS, vkSignalSemaphore(_device.device(), &si));
        _device.finishRetiring();
        if (!_device.hasAbandonedWork()) {
            vkDestroySemaphore(_device.device(), _semaphore, nullptr);
        }
        _semaphore = VK_NULL_HANDLE;
    }

private:
    gpu::GpuDevice& _device;
    VkSemaphore _semaphore = VK_NULL_HANDLE;
};

} // namespace
#endif

// A stop does not wait for the substeps the device has queued and not yet run: they are left to
// finish on the device, which keeps what they use until then.
TEST_F(ParticleSolverGpuGraphTest, AnAbortWithManySubstepsQueuedStopsPromptly)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 64);
    const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
    ASSERT_TRUE(end != NULL);
    // Frame 4 then goes on from the particles left on the device, and its births bring no new
    // attributes, so no substep of it waits before the frame's last.
    for (int frame = 2; frame <= 3; ++frame) {
        GeoDetailConstPtr result;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << error;
    }
    const std::uint64_t solved = end->getGpuSolvedFrameCount();
    ASSERT_EQ(2u, solved);
    gpu::GpuRuntime* const runtime = appPTR->getGpuContext()->runtime();
    ASSERT_TRUE(runtime != NULL);
    gpu::GpuDevice& device = runtime->device();
    SubstepHold hold(device);
    ASSERT_TRUE(hold.created());

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    std::chrono::steady_clock::time_point abortedAt;
    std::thread aborter([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        abortedAt = std::chrono::steady_clock::now();
        abortInfo->setAborted();
    });
    GeoDetailConstPtr result;
    std::string error;
    const EffectInstance::RenderRoIRetCode code = pull(sim, 4., &result, &error, abortInfo);
    const std::chrono::steady_clock::time_point returned = std::chrono::steady_clock::now();
    aborter.join();
    const bool retiring = device.hasRetiringWork();
    hold.release();
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, code) << error;
    EXPECT_EQ(solved, end->getGpuSolvedFrameCount());
    EXPECT_TRUE(retiring);
    EXPECT_FALSE(device.hasAbandonedWork());
    const double abortMs = std::chrono::duration<double, std::milli>(returned - abortedAt).count();
    EXPECT_LT(abortMs, 200.);

    // The device stays usable: the next frame solves on it.
    error.clear();
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, 4., &result, &error)) << error;
    EXPECT_EQ(solved + 1, end->getGpuSolvedFrameCount());
#endif
}

#ifdef NATRON_HAVE_GPU
namespace {

// Gives each substep's births as its substep comes for its lifetime.
class PerSubstepBirths {
public:
    PerSubstepBirths()
    {
        ParticleSolverEnd::disableBirthBatchesForTests(true);
    }

    ~PerSubstepBirths()
    {
        ParticleSolverEnd::disableBirthBatchesForTests(false);
    }

    PerSubstepBirths(const PerSubstepBirths&) = delete;
    PerSubstepBirths& operator=(const PerSubstepBirths&) = delete;
};

// Places every birth on the CPU, whose births alone match per-substep births bit for bit.
class CpuBirths {
public:
    CpuBirths()
    {
        ParticleGpuBirthTables::disableForTests(true);
    }

    ~CpuBirths()
    {
        ParticleGpuBirthTables::disableForTests(false);
    }

    CpuBirths(const CpuBirths&) = delete;
    CpuBirths& operator=(const CpuBirths&) = delete;
};

// Places births as on a device without 64-bit integers.
class NoInt64Births {
public:
    NoInt64Births()
    {
        ParticleGpuBirthTables::disableInt64ForTests(true);
    }

    ~NoInt64Births()
    {
        ParticleGpuBirthTables::disableInt64ForTests(false);
    }

    NoInt64Births(const NoInt64Births&) = delete;
    NoInt64Births& operator=(const NoInt64Births&) = delete;
};

// Every point attribute of got holds the very bits of expected's, NaNs included.
void
expectIdenticalParticles(const GeoDetail& expected,
                         const GeoDetail& got,
                         const std::string& what)
{
    ASSERT_EQ(expected.pointCount(), got.pointCount()) << what;
    ASSERT_TRUE(pointAttributeNames(expected) == pointAttributeNames(got)) << what;
    const std::size_t n = (std::size_t)expected.pointCount();
    ASSERT_EQ(n, expected.elementOffsetSize(eGeoAttribClassPoint)) << what;
    ASSERT_EQ(n, got.elementOffsetSize(eGeoAttribClassPoint)) << what;
    for (std::size_t a = 0; a < expected.attributeCount(eGeoAttribClassPoint); ++a) {
        const GeoAttribute& e = expected.attribute(eGeoAttribClassPoint, a);
        const GeoAttribute* g = got.findAttribute(eGeoAttribClassPoint, e.name());
        ASSERT_TRUE(g != nullptr) << what << ": " << e.name();
        ASSERT_TRUE(e.desc() == g->desc()) << what << ": " << e.name();
        const std::size_t values = n * (std::size_t)e.tupleSize();
        if (e.storage() == eGeoStorageFloat32) {
            std::vector<float> ev(values);
            std::vector<float> gv(values);
            e.copyDense<float>(0, n, std::span<float>(ev));
            g->copyDense<float>(0, n, std::span<float>(gv));
            std::size_t mismatches = 0;
            for (std::size_t i = 0; i < values; ++i) {
                std::uint32_t eb = 0;
                std::uint32_t gb = 0;
                std::memcpy(&eb, &ev[i], sizeof(eb));
                std::memcpy(&gb, &gv[i], sizeof(gb));
                mismatches += (eb != gb) ? 1u : 0u;
            }
            EXPECT_EQ(0u, mismatches) << what << ": " << e.name();
        } else if (e.storage() == eGeoStorageInt32) {
            std::vector<std::int32_t> ev(values);
            std::vector<std::int32_t> gv(values);
            e.copyDense<std::int32_t>(0, n, std::span<std::int32_t>(ev));
            g->copyDense<std::int32_t>(0, n, std::span<std::int32_t>(gv));
            EXPECT_TRUE(ev == gv) << what << ": " << e.name();
        }
    }
}

} // namespace
#endif // NATRON_HAVE_GPU

class ParticleBirthBatchTest
    : public ParticleSolverGpuGraphTest {
protected:
#ifdef NATRON_HAVE_GPU
    NodePtr emitter() const
    {
        for (const NodePtr& node : _nodes) {
            if (node->getPluginID() == PLUGINID_NATRON_PARTICLEEMIT) {
                return node;
            }
        }

        return NodePtr();
    }

    // Solves frames first to last from a reset simulation, keeping each frame's particles and profile.
    void solveFrames(const NodePtr& sim,
                     int first,
                     int last,
                     std::vector<GeoDetail>* frames,
                     std::vector<ParticleSolveProfile>* profiles)
    {
        const std::shared_ptr<ParticleSolverEnd> end = solver(sim);
        ASSERT_TRUE(end != NULL);
        end->resetSimulation();
        frames->clear();
        profiles->clear();
        for (int frame = first; frame <= last; ++frame) {
            GeoDetailConstPtr result;
            std::string error;
            ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sim, (double)frame, &result, &error)) << error;
            ASSERT_TRUE(result != NULL);
            frames->push_back(defragmented(*result));
            profiles->push_back(end->lastSolveProfile());
        }
    }

    /**
     * @brief Solves frames 2 to 7 of sim on the CPU, on the GPU a substep's births at a time and on
     * the GPU a frame's births at a time: the two GPU solves match bit for bit, and both the CPU.
     * batchedFrames are the frames expected to give their births together. Frame 2 never is: its
     * births bring life and pscale, which the empty start frame lacks, and births adding columns
     * join the particles read back instead.
     **/
    void expectBatchesMatch(const NodePtr& sim,
                            const std::set<int>& batchedFrames)
    {
        const int first = 2;
        const int last = 7;
        std::vector<GeoDetail> cpu;
        std::vector<ParticleSolveProfile> cpuProfiles;
        solveFrames(sim, first, last, &cpu, &cpuProfiles);
        if (::testing::Test::HasFatalFailure()) {
            return;
        }
        ASSERT_GT(cpu.back().pointCount(), (GeoIndex)0);

        ForcedGpuContext gpu;
        if (!gpu.installed()) {
            reportNoGpu(gpu.reason());

            return;
        }
        ForcedGpuPlacement placement;
        CpuBirths cpuBirths;
        std::vector<GeoDetail> perSubstep;
        std::vector<ParticleSolveProfile> perSubstepProfiles;
        {
            PerSubstepBirths unbatched;
            solveFrames(sim, first, last, &perSubstep, &perSubstepProfiles);
        }
        if (::testing::Test::HasFatalFailure()) {
            return;
        }
        std::vector<GeoDetail> batched;
        std::vector<ParticleSolveProfile> batchedProfiles;
        solveFrames(sim, first, last, &batched, &batchedProfiles);
        if (::testing::Test::HasFatalFailure()) {
            return;
        }
        for (int frame = first; frame <= last; ++frame) {
            const std::size_t i = (std::size_t)(frame - first);
            const std::string what = "frame " + std::to_string(frame);
            EXPECT_TRUE(perSubstepProfiles[i].gpu) << what;
            EXPECT_TRUE(batchedProfiles[i].gpu) << what;
            EXPECT_EQ(0u, perSubstepProfiles[i].birthBatches) << what;
            EXPECT_EQ(batchedFrames.count(frame) ? 1u : 0u, batchedProfiles[i].birthBatches) << what;
            EXPECT_EQ(cpuProfiles[i].births, batchedProfiles[i].births) << what;
            EXPECT_EQ(perSubstepProfiles[i].births, batchedProfiles[i].births) << what;
            expectIdenticalParticles(perSubstep[i], batched[i], what);
            expectSameParticles(cpu[i], batched[i], what);
            if (::testing::Test::HasFatalFailure()) {
                return;
            }
        }
    }
#endif // NATRON_HAVE_GPU
};

TEST_F(ParticleBirthBatchTest, BatchedBirthsMatchPerSubstepBirths)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 8);
    expectBatchesMatch(sim, { 3, 4, 5, 6, 7 });
#endif
}

TEST_F(ParticleBirthBatchTest, AnAnimatedSourceBatchesAtEachSubstepTime)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 4);
    const NodePtr source = emitter();
    ASSERT_TRUE(source != NULL);
    const NodePtr grid = source->getInput(1);
    ASSERT_TRUE(grid != NULL);
    KnobDoublePtr size = std::dynamic_pointer_cast<KnobDouble>(grid->getKnobByName(kGeoPrimitiveParamGridSize));
    ASSERT_TRUE(size != NULL);
    for (int frame = 1; frame <= 7; ++frame) {
        for (int d = 0; d < 2; ++d) {
            size->setValueAtTime((double)frame, 1. + 0.75 * (double)(frame - 1) * (double)(d + 1), ViewSpec::all(), d);
        }
    }
    KnobDoublePtr rate = std::dynamic_pointer_cast<KnobDouble>(source->getKnobByName(kParticleEmitParamBirthRate));
    ASSERT_TRUE(rate != NULL);
    rate->setValueAtTime(1., 500., ViewSpec::all(), 0);
    rate->setValueAtTime(7., 3000., ViewSpec::all(), 0);
    expectBatchesMatch(sim, { 3, 4, 5, 6, 7 });
#endif
}

TEST_F(ParticleBirthBatchTest, APlanChangingMidFrameBirthsPerSubstep)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 4);
    const NodePtr source = emitter();
    ASSERT_TRUE(source != NULL);
    KnobBoolPtr disabled = source->getDisabledKnob();
    ASSERT_TRUE(disabled != NULL);
    // Frame 4's substeps run from 3.25 to 4: the emitter gives birth in its first two only. Frames
    // 5 and 6 have no emitter, and frame 7 is the first to have it again throughout.
    disabled->setValueAtTime(1., false, ViewSpec::all(), 0);
    disabled->setValueAtTime(3.6, true, ViewSpec::all(), 0);
    disabled->setValueAtTime(6.1, false, ViewSpec::all(), 0);
    expectBatchesMatch(sim, { 3, 7 });
#endif
}

// A frame's births go up in one upload, whatever its substeps. Frame 2's births add columns, as
// expectBatchesMatch() tells, so only later frames count.
TEST_F(ParticleBirthBatchTest, AFramesBirthsGoUpOnce)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    CpuBirths cpuBirths;
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 8);
    std::vector<GeoDetail> frames;
    std::vector<ParticleSolveProfile> profiles;
    solveFrames(sim, 2, 5, &frames, &profiles);
    if (::testing::Test::HasFatalFailure()) {
        return;
    }
    for (std::size_t i = 0; i < profiles.size(); ++i) {
        const ParticleSolveProfile& profile = profiles[i];
        const std::string what = "frame " + std::to_string(2 + (int)i);
        EXPECT_TRUE(profile.gpu) << what;
        EXPECT_GT(profile.births, 0u) << what;
        if (i == 0) {
            continue;
        }
        EXPECT_EQ(1u, profile.birthBatches) << what;
        EXPECT_EQ(1u, profile.transfers.birthUploads) << what;
    }

    PerSubstepBirths unbatched;
    solveFrames(sim, 2, 4, &frames, &profiles);
    if (::testing::Test::HasFatalFailure()) {
        return;
    }
    for (std::size_t i = 1; i < profiles.size(); ++i) {
        const std::string what = "per substep, frame " + std::to_string(2 + (int)i);
        EXPECT_EQ(0u, profiles[i].birthBatches) << what;
        EXPECT_GE(profiles[i].transfers.birthUploads, 8u) << what;
    }
#endif
}

class ParticleGpuBirthTest
    : public ParticleBirthBatchTest {
protected:
#ifdef NATRON_HAVE_GPU
    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setDoubles(const NodePtr& node,
                           const char* name,
                           const std::vector<double>& values)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        for (std::size_t d = 0; d < values.size(); ++d) {
            knob->setValue(values[d], ViewSpec::all(), (int)d);
        }
    }

    // sourceAndGravity() over 4 substeps, its particles born by emission from source instead of the grid.
    NodePtr birthsFrom(const NodePtr& source,
                       ParticleEmitEmissionEnum emission,
                       GeoParticleSpaceEnum space = eGeoParticleSpace3D)
    {
        NodePtr sim = sourceAndGravity();
        const NodePtr emitterNode = emitter();

        if (!sim || !source || !emitterNode) {
            return NodePtr();
        }
        const NodePtr grid = emitterNode->getInput(1);
        if (grid) {
            disconnectNodes(grid, emitterNode, true);
        }
        connectNodes(source, emitterNode, 1, true);
        setChoice(emitterNode, kParticleEmitParamEmissionType, (int)emission);
        setInt(sim, kGeoSolverEndParamSubsteps, 4);
        setChoice(sim, kParticleSolverEndParamSpace, (int)space);

        return sim;
    }

    NodePtr sphereVolume(bool fog)
    {
        NodePtr sphere = primitive(eGeoShapeSphere);
        NodePtr vdb = add(PLUGINID_NATRON_VDBFROMPOLYGONS);

        if (!sphere || !vdb) {
            return NodePtr();
        }
        connectNodes(sphere, vdb, 0, true);
        setDouble(vdb, kVDBFromPolygonsParamVoxelSize, 0.05);
        setBool(vdb, kVDBFromPolygonsParamDistanceVDB, !fog);
        setBool(vdb, kVDBFromPolygonsParamFogVDB, fog);

        return vdb;
    }

    static std::string persistentMessage(const NodePtr& node)
    {
        QString message;
        int type = -1;

        node->getPersistentMessage(&message, &type, false);

        return std::to_string(type) + ": " + message.toStdString();
    }

    /**
     * @brief Solves frames 2 to 11 of sim on the CPU, then on the GPU: every frame matches, the
     * emitter tells the same, and the device placed every birth when onDevice, else none. Frame
     * 2's births are placed on the CPU either way, since they add columns (see expectBatchesMatch()).
     **/
    void expectGpuBirthsMatchTheCpu(const NodePtr& sim,
                                    bool onDevice)
    {
        const int first = 2;
        const int last = 11;
        const NodePtr emitterNode = emitter();
        ASSERT_TRUE(emitterNode != NULL);
        ParticleGpuBirthTables::clear();
        std::vector<GeoDetail> cpu;
        std::vector<ParticleSolveProfile> cpuProfiles;
        solveFrames(sim, first, last, &cpu, &cpuProfiles);
        if (::testing::Test::HasFatalFailure()) {
            return;
        }
        ASSERT_GT(cpu.back().pointCount(), (GeoIndex)0);
        const std::string cpuMessage = persistentMessage(emitterNode);

        ForcedGpuContext gpu;
        if (!gpu.installed()) {
            reportNoGpu(gpu.reason());

            return;
        }
        ForcedGpuPlacement placement;
        std::vector<GeoDetail> frames;
        std::vector<ParticleSolveProfile> profiles;
        solveFrames(sim, first, last, &frames, &profiles);
        if (::testing::Test::HasFatalFailure()) {
            return;
        }
        for (int frame = first; frame <= last; ++frame) {
            const std::size_t i = (std::size_t)(frame - first);
            const std::string what = "frame " + std::to_string(frame);
            const ParticleSolveProfile& profile = profiles[i];
            EXPECT_TRUE(profile.gpu) << what;
            EXPECT_GT(profile.births, 0u) << what;
            EXPECT_EQ(cpuProfiles[i].births, profile.births) << what;
            EXPECT_EQ((onDevice && (frame > first)) ? profile.births : 0u, profile.gpuBirths) << what;
            EXPECT_TRUE(pointAttributeNames(cpu[i]) == pointAttributeNames(frames[i])) << what;
            expectSameParticles(cpu[i], frames[i], what);
            if (::testing::Test::HasFatalFailure()) {
                return;
            }
        }
        EXPECT_EQ(cpuMessage, persistentMessage(emitterNode));
    }

    // Solves sim on the GPU from frame 2, whose births add columns and so are placed on the CPU
    // without a table, then one frame per entry of uploads, each placing every birth there and
    // uploading as many tables as its entry.
    void expectTableUploads(const NodePtr& sim,
                            const std::vector<std::uint64_t>& uploads)
    {
        std::vector<GeoDetail> frames;
        std::vector<ParticleSolveProfile> profiles;
        solveFrames(sim, 2, 2 + (int)uploads.size(), &frames, &profiles);
        if (::testing::Test::HasFatalFailure()) {
            return;
        }
        for (std::size_t i = 0; i < profiles.size(); ++i) {
            const std::string what = "frame " + std::to_string(2 + (int)i);
            EXPECT_TRUE(profiles[i].gpu) << what;
            EXPECT_GT(profiles[i].births, 0u) << what;
            EXPECT_EQ((i == 0) ? 0u : profiles[i].births, profiles[i].gpuBirths) << what;
            EXPECT_EQ((i == 0) ? 0u : uploads[i - 1], profiles[i].birthTableUploads) << what;
        }
    }
#endif // NATRON_HAVE_GPU
};

// Two suites, so that each runs as its own ctest test inside the default timeout.
class ParticleGpuBirthPart1 : public ParticleGpuBirthTest { };
class ParticleGpuBirthPart2 : public ParticleGpuBirthTest { };

TEST_F(ParticleGpuBirthPart1, BirthTablesUploadOncePerSourceChange)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    ParticleGpuBirthTables::clear();
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 4);
    const std::uint64_t before = ParticleGpuBirthTables::uploadCount();
    expectTableUploads(sim, { 1, 0, 0, 0 });
    if (::testing::Test::HasFatalFailure()) {
        return;
    }
    // Solving again from the start reads the table still there.
    expectTableUploads(sim, { 0, 0, 0, 0 });
    if (::testing::Test::HasFatalFailure()) {
        return;
    }
    EXPECT_EQ(before + 1, ParticleGpuBirthTables::uploadCount());

    const NodePtr source = emitter();
    ASSERT_TRUE(source != NULL);
    const NodePtr grid = source->getInput(1);
    ASSERT_TRUE(grid != NULL);
    setDoubles(grid, kGeoPrimitiveParamGridSize, { 2.5, 1.5 });
    expectTableUploads(sim, { 1, 0, 0, 0 });
    EXPECT_EQ(before + 2, ParticleGpuBirthTables::uploadCount());
#endif
}

// Each solver's tables age by its own frames, so a still source keeps its table however many
// other solvers give birth between two of its frames.
TEST_F(ParticleGpuBirthPart1, InterleavedSolversUploadOncePerSourceChange)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    ParticleGpuBirthTables::clear();
    const int kSolvers = 6;
    std::vector<NodePtr> sims;
    for (int i = 0; i < kSolvers; ++i) {
        NodePtr sim = sourceAndGravity();
        ASSERT_TRUE(sim != NULL);
        setInt(sim, kGeoSolverEndParamSubsteps, 4);
        const NodePtr gravity = sim->getInput(0);
        ASSERT_TRUE(gravity != NULL);
        const NodePtr source = gravity->getInput(0);
        ASSERT_TRUE(source != NULL);
        const NodePtr grid = source->getInput(1);
        ASSERT_TRUE(grid != NULL);
        // A source of its own, so that no two solvers share a table.
        setDoubles(grid, kGeoPrimitiveParamGridSize, { 1. + 0.25 * (double)i, 1.5 });
        sims.push_back(sim);
    }
    const std::uint64_t before = ParticleGpuBirthTables::uploadCount();
    for (int frame = 2; frame <= 9; ++frame) {
        for (int i = 0; i < kSolvers; ++i) {
            GeoDetailConstPtr result;
            std::string error;
            ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, pull(sims[(std::size_t)i], (double)frame, &result, &error)) << error;
            const std::shared_ptr<ParticleSolverEnd> end = solver(sims[(std::size_t)i]);
            ASSERT_TRUE(end != NULL);
            const ParticleSolveProfile profile = end->lastSolveProfile();
            const std::string what = "solver " + std::to_string(i) + " frame " + std::to_string(frame);
            EXPECT_TRUE(profile.gpu) << what;
            // Frame 2's births add columns and are placed on the CPU, so frame 3 is the first to
            // upload a table.
            EXPECT_EQ((frame == 3) ? 1u : 0u, profile.birthTableUploads) << what;
        }
    }
    EXPECT_EQ(before + (std::uint64_t)kSolvers, ParticleGpuBirthTables::uploadCount());
#endif
}

TEST_F(ParticleGpuBirthPart1, AnAnimatedSourceUploadsItsEndpointsPerFrame)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    ForcedGpuContext gpu;
    if (!gpu.installed()) {
        reportNoGpu(gpu.reason());

        return;
    }
    ForcedGpuPlacement placement;
    ParticleGpuBirthTables::clear();
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 4);
    const NodePtr source = emitter();
    ASSERT_TRUE(source != NULL);
    const NodePtr grid = source->getInput(1);
    ASSERT_TRUE(grid != NULL);
    KnobDoublePtr size = std::dynamic_pointer_cast<KnobDouble>(grid->getKnobByName(kGeoPrimitiveParamGridSize));
    ASSERT_TRUE(size != NULL);
    for (int frame = 1; frame <= 7; ++frame) {
        for (int d = 0; d < 2; ++d) {
            size->setValueAtTime((double)frame, 1. + 0.5 * (double)(frame - 1) * (double)(d + 1), ViewSpec::all(), d);
        }
    }
    std::vector<GeoDetail> frames;
    std::vector<ParticleSolveProfile> profiles;
    solveFrames(sim, 2, 7, &frames, &profiles);
    if (::testing::Test::HasFatalFailure()) {
        return;
    }
    // Each frame's births read the source at the frame before and at the frame, whose table the
    // next frame reads again: every endpoint goes up once. Frame 2's births add columns and are
    // placed on the CPU, so frame 3 is the first to upload tables.
    ASSERT_FALSE(profiles.empty());
    EXPECT_TRUE(profiles[0].gpu) << "frame 2";
    EXPECT_EQ(0u, profiles[0].gpuBirths) << "frame 2";
    EXPECT_EQ(0u, profiles[0].birthTableUploads) << "frame 2";
    std::uint64_t total = 0;
    for (std::size_t i = 1; i < profiles.size(); ++i) {
        const std::string what = "frame " + std::to_string(2 + (int)i);
        EXPECT_TRUE(profiles[i].gpu) << what;
        EXPECT_GT(profiles[i].births, 0u) << what;
        EXPECT_EQ(profiles[i].births, profiles[i].gpuBirths) << what;
        EXPECT_GE(profiles[i].birthTableUploads, 1u) << what;
        EXPECT_LE(profiles[i].birthTableUploads, i == 1 ? 2u : 1u) << what;
        total += profiles[i].birthTableUploads;
    }
    EXPECT_EQ((std::uint64_t)profiles.size(), total);
#endif
}

TEST_F(ParticleGpuBirthPart1, GpuBirthsMatchTheCpuPoints)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr sim = birthsFrom(primitive(eGeoShapeSphere), eParticleEmitEmissionPoints);
    ASSERT_TRUE(sim != NULL);
    setDoubles(emitter(), kParticleEmitParamVelocityVariance, { 0.5, 0.25, 0.75 });
    expectGpuBirthsMatchTheCpu(sim, true);
#endif
}

TEST_F(ParticleGpuBirthPart1, GpuBirthsMatchTheCpuSurface)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr sim = birthsFrom(primitive(eGeoShapeSphere), eParticleEmitEmissionSurface);
    ASSERT_TRUE(sim != NULL);
    setDoubles(emitter(), kParticleEmitParamVelocityVariance, { 0.5, 0.25, 0.75 });
    expectGpuBirthsMatchTheCpu(sim, true);
#endif
}

TEST_F(ParticleGpuBirthPart1, GpuBirthsMatchTheCpuCurves)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr curves = kernel(NodePtr(),
                            "int a = addpoint(0, {0, 0, 0});\n"
                            "int b = addpoint(0, {2, 0, 0});\n"
                            "int c = addpoint(0, {2, 1, 0.5});\n"
                            "int d = addpoint(0, {-1, 1, 0});\n"
                            "int q = addprim(0, \"polyline\", a, b);\n"
                            "int v = addvertex(0, q, c);\n"
                            "int r = addprim(0, \"polyline\", d, a);\n");
    ASSERT_TRUE(curves != NULL);
    setChoice(curves, kGeoKernelParamRunOver, 3);
    NodePtr sim = birthsFrom(curves, eParticleEmitEmissionCurves);
    ASSERT_TRUE(sim != NULL);
    expectGpuBirthsMatchTheCpu(sim, true);
#endif
}

TEST_F(ParticleGpuBirthPart2, GpuBirthsMatchTheCpuVolumeSdf)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr sim = birthsFrom(sphereVolume(false), eParticleEmitEmissionVolume);
    ASSERT_TRUE(sim != NULL);
    setChoice(emitter(), kParticleEmitParamVolumeMode, (int)eParticleEmitVolumeInsideSdf);
    expectGpuBirthsMatchTheCpu(sim, true);
#endif
}

TEST_F(ParticleGpuBirthPart2, GpuBirthsMatchTheCpuVolumeFog)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr sim = birthsFrom(sphereVolume(true), eParticleEmitEmissionVolume);
    ASSERT_TRUE(sim != NULL);
    setChoice(emitter(), kParticleEmitParamVolumeMode, (int)eParticleEmitVolumeFogDensity);
    expectGpuBirthsMatchTheCpu(sim, true);
#endif
}

TEST_F(ParticleGpuBirthPart2, GpuBirthsMatchTheCpuAffineVolume)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr volume = sphereVolume(false);
    NodePtr transform = add(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(volume != NULL && transform != NULL);
    connectNodes(volume, transform, 0, true);
    setDoubles(transform, kGeoTransformParamTranslate, { 0.5, -0.25, 1. });
    setDoubles(transform, kGeoTransformParamRotate, { 30., 20., 10. });
    setDoubles(transform, kGeoTransformParamScale, { 1.5, 0.7, 1.2 });
    NodePtr sim = birthsFrom(transform, eParticleEmitEmissionVolume);
    ASSERT_TRUE(sim != NULL);
    setChoice(emitter(), kParticleEmitParamVolumeMode, (int)eParticleEmitVolumeInsideSdf);
    expectGpuBirthsMatchTheCpu(sim, true);
#endif
}

TEST_F(ParticleGpuBirthPart2, GpuBirthsMatchTheCpuIn2D)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr sim = birthsFrom(primitive(eGeoShapeSphere), eParticleEmitEmissionSurface, eGeoParticleSpace2D);
    ASSERT_TRUE(sim != NULL);
    setDoubles(emitter(), kParticleEmitParamPixelVelocityVariance, { 20., 10. });
    expectGpuBirthsMatchTheCpu(sim, true);
#endif
}

TEST_F(ParticleGpuBirthPart2, AnUnsupportedInheritedAttributeBirthsOnTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NodePtr tagged = kernel(primitive(eGeoShapeGrid), "i@tag = @ptnum;");
    ASSERT_TRUE(tagged != NULL);
    NodePtr sim = birthsFrom(tagged, eParticleEmitEmissionPoints);
    ASSERT_TRUE(sim != NULL);
    setString(emitter(), kParticleEmitParamInheritAttributes, "tag");
    expectGpuBirthsMatchTheCpu(sim, false);
#endif
}

TEST_F(ParticleGpuBirthPart2, NoInt64BirthsOnTheCpu)
{
#ifndef NATRON_HAVE_GPU
    reportNoGpu("built without the GPU backend");
#else
    NoInt64Births noInt64;
    NodePtr sim = sourceAndGravity();
    ASSERT_TRUE(sim != NULL);
    setInt(sim, kGeoSolverEndParamSubsteps, 4);
    expectGpuBirthsMatchTheCpu(sim, false);
#endif
}
