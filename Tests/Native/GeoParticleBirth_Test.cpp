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

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <set>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoImageSampler.h"
#include "Engine/Geo/GeoParticleBirth.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_USING

namespace {
// Gives birth to count particles with GeoParticleBirth the way an emitter does, returning their ids.
std::vector<std::int32_t>
giveBirth(GeoDetailBuilder& particles,
          const GeoParticleBirthStep& step,
          double birthRate)
{
    GeoParticleBirth::prepare(particles);
    double carry = 0.;
    const GeoIndex count = GeoParticleBirth::count(particles.detail(), step, birthRate, 0, &carry);
    const std::int64_t nextId = GeoParticleBirth::nextId(particles.detail());
    const GeoOffset first = (count > 0) ? particles.appendPoints(count) : 0;
    const GeoParticleBirth::Writer writer(particles, true);
    std::vector<std::int32_t> ids;

    for (GeoIndex i = 0; i < count; ++i) {
        writer.write((std::size_t)(first + (GeoOffset)i), nextId + i, 1.f);
        ids.push_back((std::int32_t)(nextId + i));
    }
    GeoParticleBirth::finish(particles, step, carry, nextId + count);

    return ids;
}

GeoParticleBirthStep
stepAt(std::int64_t frame,
       double seconds)
{
    GeoParticleBirthStep step;
    step.frame = frame;
    step.seconds = seconds;
    step.carryAttribute = std::string(kGeoParticleDetailCarryPrefix) + "test";

    return step;
}
} // namespace

TEST(GeoParticleBirth, TheCarryAccumulatesAcrossFrames)
{
    GeoDetailBuilder particles;
    std::size_t total = 0;

    // 10 per second at 24 frames per second: under one particle a frame, carried over.
    for (int frame = 0; frame < 24; ++frame) {
        total += giveBirth(particles, stepAt(frame, 1. / 24.), 10.).size();
        if (frame == 0) {
            EXPECT_EQ(0u, total);
            const GeoAttribute* carry = particles.detail().findAttribute(eGeoAttribClassDetail, std::string(kGeoParticleDetailCarryPrefix) + "test");
            ASSERT_TRUE(carry != NULL);
            EXPECT_NEAR(10. / 24., carry->get<double>(0), 1e-12);
        }
    }
    EXPECT_EQ(10u, total);
    EXPECT_EQ((GeoIndex)10, particles.detail().pointCount());
}

TEST(GeoParticleBirth, AnImpulseIsBornOnSubstepZeroOnly)
{
    GeoDetailBuilder particles;
    GeoParticleBirthStep step = stepAt(1, 0.);

    EXPECT_EQ((GeoIndex)7, GeoParticleBirth::count(particles.detail(), step, 0., 7, NULL));
    step.substep = 1;
    EXPECT_EQ((GeoIndex)0, GeoParticleBirth::count(particles.detail(), step, 0., 7, NULL));
}

TEST(GeoParticleBirth, IdsAreUniqueAndNeverReused)
{
    GeoDetailBuilder particles;
    std::set<std::int32_t> issued;

    for (int frame = 0; frame < 6; ++frame) {
        const std::vector<std::int32_t> ids = giveBirth(particles, stepAt(frame, 1.), 5.);
        ASSERT_EQ(5u, ids.size());
        for (std::int32_t id : ids) {
            EXPECT_TRUE(issued.insert(id).second) << "id " << id << " reused at frame " << frame;
        }
        // Every particle dies, so a reused id could only come from the detail attribute.
        std::vector<GeoOffset> all;
        particles.detail().pointMap().forEachLive([&](GeoIndex,
                                                      GeoOffset point) { all.push_back(point); });
        particles.deletePoints(std::span<const GeoOffset>(all), eGeoPointDeleteDegenerate);
        particles.defragment();
    }
    EXPECT_EQ(30u, issued.size());
}

TEST(GeoParticleBirth, WithoutTheDetailAttributeIdsStartPastTheLargest)
{
    GeoDetailBuilder particles;
    particles.appendPoints(3);
    GeoParticles::prepare(particles);
    GeoAttribute* id = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrId);
    ASSERT_TRUE(id != NULL);
    id->set<std::int32_t>(1, 41);

    EXPECT_EQ(42, GeoParticleBirth::nextId(particles.detail()));
}

TEST(GeoParticleBirth, TheParticlesAlreadyThereNeverDieOfAge)
{
    GeoDetailBuilder particles;
    particles.appendPoints(2);
    GeoParticleBirth::prepare(particles);
    const GeoAttribute* life = particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrLife);

    ASSERT_TRUE(life != NULL);
    EXPECT_EQ(std::numeric_limits<float>::infinity(), life->get<float>(0));
    EXPECT_EQ(std::numeric_limits<float>::infinity(), life->get<float>(1));
}

TEST(GeoParticleBirth, LifeVariesWithinTheVarianceAndNeverGoesBelowZero)
{
    EXPECT_FLOAT_EQ(2.f, GeoParticleBirth::lifeOf(2., 1., 0.5));
    EXPECT_FLOAT_EQ(1.f, GeoParticleBirth::lifeOf(2., 1., 0.));
    EXPECT_FLOAT_EQ(0.f, GeoParticleBirth::lifeOf(0.5, 1., 0.));
}

TEST(GeoParticleBirth, TheStepOutsideASolverIsOneFrame)
{
    const GeoParticleBirthStep a = GeoParticleBirth::stepFromContext("Group1.ParticleEmit1", 3.75, 24., NULL);
    const GeoParticleBirthStep b = GeoParticleBirth::stepFromContext("ParticleEmit2", 3.75, 24., NULL);

    EXPECT_EQ(3, a.frame);
    EXPECT_EQ(0, a.substep);
    EXPECT_NEAR(1. / 24., a.seconds, 1e-12);
    EXPECT_EQ(0u, a.carryAttribute.find(kGeoParticleDetailCarryPrefix));
    EXPECT_NE(a.carryAttribute, b.carryAttribute);
    EXPECT_NE(a.emitter, b.emitter);
}

TEST(GeoImageSampler, BilinearIsExactAtPixelCentresAndClampsAtTheEdges)
{
    // 2 x 2, two channels: channel 0 is 0, 1 / 2, 3 from the bottom-left; channel 1 is ten times it.
    GeoImageSampler image;
    image.width = 2;
    image.height = 2;
    image.channels = 2;
    image.values = { 0.f, 0.f, 1.f, 10.f, 2.f, 20.f, 3.f, 30.f };

    EXPECT_NEAR(0., image.sample(0.25, 0.25), 1e-9);
    EXPECT_NEAR(1., image.sample(0.75, 0.25), 1e-9);
    EXPECT_NEAR(2., image.sample(0.25, 0.75), 1e-9);
    EXPECT_NEAR(3., image.sample(0.75, 0.75), 1e-9);
    EXPECT_NEAR(30., image.sample(0.75, 0.75, 1), 1e-9);
    // Halfway between the four centres.
    EXPECT_NEAR(1.5, image.sample(0.5, 0.5), 1e-9);
    EXPECT_NEAR(15., image.sample(0.5, 0.5, 1), 1e-9);
    // The outer half pixel and beyond hold the edge pixel.
    EXPECT_NEAR(0., image.sample(0., 0.), 1e-9);
    EXPECT_NEAR(0., image.sample(-3., -3.), 1e-9);
    EXPECT_NEAR(3., image.sample(1., 1.), 1e-9);
    EXPECT_NEAR(1., image.sample(1., 0.), 1e-9);
    EXPECT_NEAR(0.5, image.sample(0.5, 0.), 1e-9);
    // A channel it does not have, and an empty image.
    EXPECT_EQ(0., image.sample(0.5, 0.5, 2));
    EXPECT_EQ(0., GeoImageSampler().sample(0.5, 0.5));
}

TEST(GeoImageSampler, CanonicalCoordinatesHonourTheOriginAndThePixelAspect)
{
    GeoImageSampler image;
    image.width = 100;
    image.height = 50;
    image.originX = 10;
    image.originY = -5;
    image.pixelAspect = 2.;

    EXPECT_NEAR(20., image.canonicalX(0.), 1e-9);
    EXPECT_NEAR(220., image.canonicalX(1.), 1e-9);
    EXPECT_NEAR(-5., image.canonicalY(0.), 1e-9);
    EXPECT_NEAR(45., image.canonicalY(1.), 1e-9);
}
