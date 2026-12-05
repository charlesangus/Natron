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
#include <limits>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Tests/BaseTest.h"
#include "Tests/Native/NativeGpuParity.h"

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/Geo/ParticleGpuState.h"
#include "Engine/GeoDetail.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/Gpu/GpuSizeClass.h"
#endif

NATRON_NAMESPACE_USING

namespace {

const GeoIndex kPoints = 10000;
const int kSteps = 24;
const float kDt = 1.f / 48.f;
const double kRelative = 1e-4;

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

void
expectSameParticles(const GeoDetail& cpu,
                    const GeoDetail& gpu,
                    const std::string& what)
{
    ASSERT_EQ(cpu.pointCount(), gpu.pointCount()) << what;
    const std::size_t n = (std::size_t)cpu.pointCount();
    ASSERT_EQ(n, cpu.elementOffsetSize(eGeoAttribClassPoint)) << what;
    ASSERT_EQ(n, gpu.elementOffsetSize(eGeoAttribClassPoint)) << what;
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
                const double d = std::fabs((double)e[i] - (double)g[i]);
                if (!(d <= kRelative * std::max(1., std::fabs((double)e[i])))) {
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
