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
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "NativePluginIdentity.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoImageSampler.h"
#include "Engine/Geo/GeoParticleBirth.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Ramp.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Particles/ParticleEmitImage.h"
#include "Engine/Nodes/Particles/ParticleLoopBegin.h"
#include "Engine/Nodes/Particles/ParticleLoopEnd.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kStartFrame = 1.;

struct Particle {
    double p[3];
    float cd[3];
    float alpha;
    float v[3];
    std::int32_t id;
};

std::vector<Particle>
particlesOf(const GeoDetail& detail)
{
    std::vector<Particle> out;
    const GeoAttribute* cd = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrColour);
    const GeoAttribute* alpha = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrAlpha);
    const GeoAttribute* v = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrVelocity);
    const GeoAttribute* id = detail.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrId);

    detail.pointMap().forEachLive([&](GeoIndex,
                                      GeoOffset point) {
        Particle particle = {};
        for (int c = 0; c < 3; ++c) {
            particle.p[c] = (double)detail.position().get<float>((std::size_t)point, c);
            particle.cd[c] = cd ? cd->get<float>((std::size_t)point, c) : -1.f;
            particle.v[c] = v ? v->get<float>((std::size_t)point, c) : 0.f;
        }
        particle.alpha = alpha ? alpha->get<float>((std::size_t)point) : -1.f;
        particle.id = id ? id->get<std::int32_t>((std::size_t)point) : -1;
        out.push_back(particle);
    });

    return out;
}

// width x height RGBA, every pixel rgba where x < split and transparent black beyond.
GeoImageSampler
leftMask(int width,
         int height,
         int split,
         const float rgba[4])
{
    GeoImageSampler image;
    image.width = width;
    image.height = height;
    image.channels = 4;
    image.values.assign((std::size_t)(width * height * 4), 0.f);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < split; ++x) {
            for (int c = 0; c < 4; ++c) {
                image.values[(std::size_t)((y * width + x) * 4 + c)] = rgba[c];
            }
        }
    }

    return image;
}

GeoParticleBirthStep
impulseStep(std::int64_t frame)
{
    GeoParticleBirthStep step;
    step.frame = frame;
    step.seconds = 0.;
    step.carryAttribute = std::string(kGeoParticleDetailCarryPrefix) + "test";

    return step;
}
} // namespace

TEST(ParticleEmitImageBirth, ALeftHalfMaskGivesBirthOnlyOnTheLeftWithThePixelColour)
{
    const float colour[4] = { 0.2f, 0.6f, 0.9f, 1.f };
    GeoImageSampler image = leftMask(8, 4, 4, colour);
    image.originX = 10;
    image.originY = 20;
    image.pixelAspect = 2.;
    ParticleEmitImageParams params;
    params.birthRate = 0.;
    params.impulseCount = 500;
    GeoDetailBuilder particles;
    ParticleEmitImageResult result;
    std::string error;

    ASSERT_TRUE(particleEmitImageBirth(particles, image, nullptr, params, impulseStep(1), 24., &result, &error)) << error;
    EXPECT_EQ((GeoIndex)500, result.born);
    const std::vector<Particle> born = particlesOf(particles.detail());
    ASSERT_EQ(500u, born.size());
    for (const Particle& particle : born) {
        // Canonical x is pixel x times the pixel aspect ratio.
        EXPECT_GE(particle.p[0], 10. * 2. - 1e-4);
        EXPECT_LT(particle.p[0], (10. + 4.) * 2.);
        EXPECT_GE(particle.p[1], 20. - 1e-4);
        EXPECT_LE(particle.p[1], 24. + 1e-4);
        EXPECT_EQ(0., particle.p[2]);
        for (int c = 0; c < 3; ++c) {
            EXPECT_FLOAT_EQ(colour[c], particle.cd[c]);
        }
        EXPECT_FLOAT_EQ(1.f, particle.alpha);
    }
}

TEST(ParticleEmitImageBirth, CdIsThePixelEachParticleIsBornIn)
{
    // A horizontal ramp: the red of pixel x is (x + 1) / 10, alpha 1.
    GeoImageSampler image;
    image.width = 10;
    image.height = 3;
    image.channels = 4;
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            const float r = (float)(x + 1) / 10.f;
            image.values.insert(image.values.end(), { r, 1.f - r, 0.5f, 1.f });
        }
    }
    ParticleEmitImageParams params;
    params.birthRate = 0.;
    params.impulseCount = 300;
    params.writeAlpha = false;
    GeoDetailBuilder particles;
    std::string error;

    ASSERT_TRUE(particleEmitImageBirth(particles, image, nullptr, params, impulseStep(1), 24., NULL, &error)) << error;
    EXPECT_TRUE(particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrAlpha) == NULL);
    const std::vector<Particle> born = particlesOf(particles.detail());
    ASSERT_EQ(300u, born.size());
    std::size_t brighterHalf = 0;
    for (const Particle& particle : born) {
        const int x = (int)std::floor(particle.p[0]);
        ASSERT_GE(x, 0);
        ASSERT_LT(x, image.width);
        EXPECT_FLOAT_EQ(image.at(x, 0, 0), particle.cd[0]);
        EXPECT_FLOAT_EQ(image.at(x, 0, 1), particle.cd[1]);
        EXPECT_FLOAT_EQ(0.5f, particle.cd[2]);
        brighterHalf += (x >= 5) ? 1 : 0;
    }
    // Alpha is 1 everywhere, so the pixels are equally likely.
    EXPECT_NEAR(150., (double)brighterHalf, 10.);
}

TEST(ParticleEmitImageBirth, CdIsUnpremultipliedWhereAlphaIsAboveZero)
{
    // Left pixel premultiplied by alpha 0.5; right pixel alpha 0, whose RGB stays as it is.
    GeoImageSampler image;
    image.width = 2;
    image.height = 1;
    image.channels = 4;
    image.values = { 0.1f, 0.2f, 0.4f, 0.5f, 0.3f, 0.6f, 0.9f, 0.f };
    ParticleEmitImageParams params;
    params.emitFrom = eParticleEmitImageEmitFromLuminance;
    params.birthRate = 0.;
    params.impulseCount = 200;
    GeoDetailBuilder particles;
    std::string error;

    ASSERT_TRUE(particleEmitImageBirth(particles, image, nullptr, params, impulseStep(1), 24., NULL, &error)) << error;
    const std::vector<Particle> born = particlesOf(particles.detail());
    ASSERT_EQ(200u, born.size());
    std::size_t left = 0;
    std::size_t right = 0;
    for (const Particle& particle : born) {
        if (particle.p[0] < 1.) {
            ++left;
            EXPECT_FLOAT_EQ(0.2f, particle.cd[0]);
            EXPECT_FLOAT_EQ(0.4f, particle.cd[1]);
            EXPECT_FLOAT_EQ(0.8f, particle.cd[2]);
            EXPECT_FLOAT_EQ(0.5f, particle.alpha);
        } else {
            ++right;
            EXPECT_FLOAT_EQ(0.3f, particle.cd[0]);
            EXPECT_FLOAT_EQ(0.6f, particle.cd[1]);
            EXPECT_FLOAT_EQ(0.9f, particle.cd[2]);
            EXPECT_FLOAT_EQ(0.f, particle.alpha);
        }
    }
    EXPECT_GT(left, 0u);
    EXPECT_GT(right, 0u);
}

TEST(ParticleEmitImageBirth, DensityFollowsTheValueAboveTheThreshold)
{
    // Alpha 0.25 on the left, 0.75 on the right.
    GeoImageSampler image;
    image.width = 2;
    image.height = 1;
    image.channels = 4;
    image.values = { 1.f, 1.f, 1.f, 0.25f, 1.f, 1.f, 1.f, 0.75f };
    ParticleEmitImageParams params;
    params.birthRate = 0.;
    params.impulseCount = 400;
    std::string error;

    {
        GeoDetailBuilder particles;
        ASSERT_TRUE(particleEmitImageBirth(particles, image, nullptr, params, impulseStep(1), 24., NULL, &error)) << error;
        std::size_t right = 0;
        for (const Particle& particle : particlesOf(particles.detail())) {
            right += (particle.p[0] >= 1.) ? 1 : 0;
        }
        EXPECT_NEAR(300., (double)right, 2.);
    }
    {
        params.threshold = 0.5;
        GeoDetailBuilder particles;
        ASSERT_TRUE(particleEmitImageBirth(particles, image, nullptr, params, impulseStep(1), 24., NULL, &error)) << error;
        for (const Particle& particle : particlesOf(particles.detail())) {
            EXPECT_GE(particle.p[0], 1.);
        }
    }
    {
        params.threshold = 1.;
        GeoDetailBuilder particles;
        ParticleEmitImageResult result;
        ASSERT_TRUE(particleEmitImageBirth(particles, image, nullptr, params, impulseStep(1), 24., &result, &error)) << error;
        EXPECT_EQ((GeoIndex)0, result.born);
        EXPECT_FALSE(result.info.empty());
    }
}

TEST(ParticleEmitImageBirth, TheVelocityLayerAddsPixelsPerFrameAsUnitsPerSecond)
{
    const float colour[4] = { 1.f, 1.f, 1.f, 1.f };
    GeoImageSampler image = leftMask(2, 2, 2, colour);
    image.pixelAspect = 2.;
    GeoImageSampler vectors;
    vectors.width = 2;
    vectors.height = 2;
    vectors.channels = 2;
    vectors.values.assign(8, 0.f);
    for (std::size_t i = 0; i < 4; ++i) {
        vectors.values[2 * i] = 1.f;
        vectors.values[2 * i + 1] = -0.5f;
    }
    ParticleEmitImageParams params;
    params.birthRate = 0.;
    params.impulseCount = 10;
    params.initialVelocity = { 0., 0., 3. };
    params.velocityScale = 2.;
    GeoDetailBuilder particles;
    std::string error;

    ASSERT_TRUE(particleEmitImageBirth(particles, image, &vectors, params, impulseStep(1), 24., NULL, &error)) << error;
    const std::vector<Particle> born = particlesOf(particles.detail());
    ASSERT_EQ(10u, born.size());
    for (const Particle& particle : born) {
        EXPECT_FLOAT_EQ(1.f * 2.f * 24.f * 2.f, particle.v[0]);
        EXPECT_FLOAT_EQ(-0.5f * 24.f * 2.f, particle.v[1]);
        EXPECT_FLOAT_EQ(3.f, particle.v[2]);
    }
}

TEST(ParticleEmitImageBirth, IdsAreUniqueAcrossBirths)
{
    const float colour[4] = { 1.f, 1.f, 1.f, 1.f };
    const GeoImageSampler image = leftMask(4, 4, 2, colour);
    ParticleEmitImageParams params;
    params.birthRate = 0.;
    params.impulseCount = 20;
    GeoDetailBuilder particles;
    std::string error;

    for (int frame = 1; frame <= 5; ++frame) {
        ASSERT_TRUE(particleEmitImageBirth(particles, image, nullptr, params, impulseStep(frame), 24., NULL, &error)) << error;
    }
    std::set<std::int32_t> ids;
    for (const Particle& particle : particlesOf(particles.detail())) {
        EXPECT_TRUE(ids.insert(particle.id).second) << particle.id;
    }
    EXPECT_EQ(100u, ids.size());
}

TEST(ParticleEmitImageBirth, AnImageThatIsNotRgbaIsAnError)
{
    GeoImageSampler image;
    image.width = 1;
    image.height = 1;
    image.values = { 1.f };
    GeoDetailBuilder particles;
    std::string error;

    EXPECT_FALSE(particleEmitImageBirth(particles, image, nullptr, ParticleEmitImageParams(), impulseStep(1), 24., NULL, &error));
    EXPECT_FALSE(error.empty());
}

TEST(ParticleEmitImageBirth, ASubstepWithNoBirthNeedsNoImageButCarriesItsFraction)
{
    const GeoImageSampler noImage;
    ParticleEmitImageParams params;
    // Half a particle per substep: none on the first, one on the second.
    params.birthRate = 10.;
    params.impulseCount = 0;
    GeoParticleBirthStep step = impulseStep(1);
    step.seconds = 0.05;
    GeoDetailBuilder particles;
    ParticleEmitImageResult result;
    std::string error;

    ASSERT_TRUE(particleEmitImageBirth(particles, noImage, nullptr, params, step, 24., &result, &error)) << error;
    EXPECT_EQ((GeoIndex)0, result.born);
    EXPECT_EQ((GeoIndex)0, particles.detail().pointCount());

    step.substep = 1;
    EXPECT_FALSE(particleEmitImageBirth(particles, noImage, nullptr, params, step, 24., &result, &error));
    EXPECT_FALSE(error.empty());
}

class ParticleEmitImageTest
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

    NodePtr wrangle(const NodePtr& input,
                    const std::string& snippet)
    {
        NodePtr node = add(PLUGINID_NATRON_GEOWRANGLE);

        if (!node) {
            return node;
        }
        if (input) {
            connectNodes(input, node, 0, true);
        }
        setString(node, kGeoWrangleParamSnippet, snippet);
        setChoice(node, kGeoWrangleParamRunOver, 0);

        return node;
    }

    // A Ramp along x from colour0 at canonical x0 to colour1 at canonical x1.
    NodePtr ramp(double x0,
                 const double colour0[4],
                 double x1,
                 const double colour1[4])
    {
        NodePtr node = add(PLUGINID_NATRON_RAMP);

        if (!node) {
            return node;
        }
        setDoubles(node, kRampParamPoint0, { x0, 0. });
        setDoubles(node, kRampParamPoint1, { x1, 0. });
        setColour(node, kRampParamColor0, colour0);
        setColour(node, kRampParamColor1, colour1);

        return node;
    }

    // The project format's left edge, right edge and pixel aspect ratio.
    void projectFormat(int* x1,
                       int* x2,
                       double* par)
    {
        Format format;
        getApp()->getProject()->getProjectDefaultFormat(&format);
        *x1 = format.x1;
        *x2 = format.x2;
        *par = format.getPixelAspectRatio();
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

    static void setDoubles(const NodePtr& node,
                           const char* name,
                           const std::vector<double>& values)
    {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        for (std::size_t i = 0; i < values.size(); ++i) {
            knob->setValue(values[i], ViewSpec::all(), (int)i);
        }
    }

    static void setColour(const NodePtr& node,
                          const char* name,
                          const double values[4])
    {
        KnobColorPtr knob = std::dynamic_pointer_cast<KnobColor>(node->getKnobByName(name));

        ASSERT_TRUE(knob != NULL) << name;
        for (int i = 0; i < knob->getDimension() && i < 4; ++i) {
            knob->setValue(values[i], ViewSpec::all(), i);
        }
    }

    GeoDetailConstPtr pull(const NodePtr& node,
                           double time)
    {
        ParallelRenderArgsSetter frameRenderArgs(time,
                                                 ViewIdx(0),
                                                 true /*isRenderUserInteraction*/,
                                                 false /*isSequential*/,
                                                 AbortableRenderInfo::create(true, 0),
                                                 node,
                                                 0 /*textureIndex*/,
                                                 getApp()->getTimeLine().get(),
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        GeoDetailConstPtr detail;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), true), &detail, &error))
            << error;
        EXPECT_TRUE(detail != NULL);

        return detail;
    }

    std::vector<NodePtr> _nodes;
};

TEST_F(ParticleEmitImageTest, PluginIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_PARTICLEEMITIMAGE, 1, "ParticleEmitImage");
}

TEST_F(ParticleEmitImageTest, VelocityLayerIsALayerMenuDefaultingToNone)
{
    NodePtr emitter = add(PLUGINID_NATRON_PARTICLEEMITIMAGE);
    ASSERT_TRUE(emitter != NULL);
    KnobLayerSelectPtr layer = std::dynamic_pointer_cast<KnobLayerSelect>(emitter->getKnobByName(kParticleEmitImageParamVelocityLayer));
    ASSERT_TRUE(layer != NULL);
    EXPECT_TRUE(layer->getAllowNone());
    EXPECT_FALSE(layer->getWithChannelButtons());
    EXPECT_EQ(std::string(), layer->getLayer());
    const ParticleEmitImage* effect = dynamic_cast<const ParticleEmitImage*>(emitter->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    EXPECT_EQ(std::string(), effect->readParams(kStartFrame, ViewIdx(0)).velocityLayer);
}

TEST_F(ParticleEmitImageTest, ALeftHalfAlphaMaskGivesBirthOnlyInTheLeftHalf)
{
    int x1 = 0;
    int x2 = 0;
    double par = 1.;
    projectFormat(&x1, &x2, &par);
    ASSERT_GT(x2 - x1, 2);
    // The middle in canonical x; the ramp turns from colour to transparent across one pixel there,
    // so the centres of the pixels on either side are exactly one or the other.
    const double middle = (x1 + (x2 - x1) / 2) * par;
    const double colour[4] = { 0.2, 0.6, 0.9, 1. };
    const double clear[4] = { 0., 0., 0., 0. };
    NodePtr image = ramp(middle - 0.5 * par, colour, middle + 0.5 * par, clear);
    NodePtr emitter = add(PLUGINID_NATRON_PARTICLEEMITIMAGE);
    ASSERT_TRUE(image != NULL);
    ASSERT_TRUE(emitter != NULL);
    connectNodes(image, emitter, 1, true);
    setDouble(emitter, kParticleEmitImageParamBirthRate, 0.);
    setInt(emitter, kParticleEmitImageParamImpulseCount, 400);
    setDouble(emitter, kParticleEmitImageParamThreshold, 0.5);

    const GeoDetailConstPtr detail = pull(emitter, kStartFrame);
    ASSERT_TRUE(detail != NULL);
    const std::vector<Particle> born = particlesOf(*detail);
    ASSERT_EQ(400u, born.size());
    for (const Particle& particle : born) {
        EXPECT_LT(particle.p[0], middle + 1e-3);
        EXPECT_GE(particle.p[0], x1 * par - 1e-3);
        EXPECT_EQ(0., particle.p[2]);
        EXPECT_NEAR(0.2, particle.cd[0], 1e-4);
        EXPECT_NEAR(0.6, particle.cd[1], 1e-4);
        EXPECT_NEAR(0.9, particle.cd[2], 1e-4);
        EXPECT_NEAR(1., particle.alpha, 1e-4);
    }
}

TEST_F(ParticleEmitImageTest, CdMatchesTheSampledPixels)
{
    int x1 = 0;
    int x2 = 0;
    double par = 1.;
    projectFormat(&x1, &x2, &par);
    const int width = x2 - x1;
    ASSERT_GT(width, 2);
    // Red rises across the format from 0 to 1, alpha 1 everywhere: red at pixel x is
    // (x - x1 + 0.5) / width.
    const double black[4] = { 0., 0., 0., 1. };
    const double white[4] = { 1., 1., 1., 1. };
    NodePtr image = ramp(x1 * par, black, x2 * par, white);
    NodePtr emitter = add(PLUGINID_NATRON_PARTICLEEMITIMAGE);
    ASSERT_TRUE(image != NULL);
    ASSERT_TRUE(emitter != NULL);
    connectNodes(image, emitter, 1, true);
    setDouble(emitter, kParticleEmitImageParamBirthRate, 0.);
    setInt(emitter, kParticleEmitImageParamImpulseCount, 200);

    const GeoDetailConstPtr detail = pull(emitter, kStartFrame);
    ASSERT_TRUE(detail != NULL);
    const std::vector<Particle> born = particlesOf(*detail);
    ASSERT_EQ(200u, born.size());
    for (const Particle& particle : born) {
        const int x = (int)std::floor(particle.p[0] / par);
        const double expected = ((double)(x - x1) + 0.5) / (double)width;
        EXPECT_NEAR(expected, particle.cd[0], 1e-4) << "at x " << particle.p[0];
        EXPECT_NEAR(expected, particle.cd[2], 1e-4) << "at x " << particle.p[0];
    }
}

TEST_F(ParticleEmitImageTest, NoImageIsRenderedWhenNothingIsBorn)
{
    const double colour[4] = { 1., 1., 1., 1. };
    NodePtr image = ramp(0., colour, 10., colour);
    NodePtr emitter = add(PLUGINID_NATRON_PARTICLEEMITIMAGE);
    ASSERT_TRUE(image != NULL);
    ASSERT_TRUE(emitter != NULL);
    connectNodes(image, emitter, 1, true);
    // A velocity layer the image does not have fails as soon as the image is fetched.
    KnobLayerSelectPtr layer = std::dynamic_pointer_cast<KnobLayerSelect>(emitter->getKnobByName(kParticleEmitImageParamVelocityLayer));
    ASSERT_TRUE(layer != NULL);
    layer->setLayer("noSuchLayer");
    setDouble(emitter, kParticleEmitImageParamBirthRate, 0.);
    setInt(emitter, kParticleEmitImageParamImpulseCount, 0);

    const GeoDetailConstPtr detail = pull(emitter, kStartFrame);
    ASSERT_TRUE(detail != NULL);
    EXPECT_TRUE(particlesOf(*detail).empty());

    setInt(emitter, kParticleEmitImageParamImpulseCount, 10);
    ParallelRenderArgsSetter frameRenderArgs(kStartFrame,
                                             ViewIdx(0),
                                             true /*isRenderUserInteraction*/,
                                             false /*isSequential*/,
                                             AbortableRenderInfo::create(true, 0),
                                             emitter,
                                             0 /*textureIndex*/,
                                             getApp()->getTimeLine().get(),
                                             NodePtr(),
                                             false /*isAnalysis*/,
                                             false /*draftMode*/,
                                             RenderStatsPtr());
    GeoDetailConstPtr failed;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk,
              emitter->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(kStartFrame, ViewIdx(0), true), &failed, &error));
}

TEST_F(ParticleEmitImageTest, IdsAreUniqueAcrossFramesInASolver)
{
    const double colour[4] = { 1., 1., 1., 1. };
    NodePtr image = ramp(0., colour, 10., colour);
    NodePtr empty = add(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(empty != NULL);
    setChoice(empty, kGeoPrimitiveParamType, (int)eGeoShapeCube);
    NodePtr none = wrangle(empty, "int r = removepoint(0, @ptnum);");
    NodePtr begin = add(PLUGINID_NATRON_PARTICLELOOPBEGIN);
    NodePtr emitter = add(PLUGINID_NATRON_PARTICLEEMITIMAGE);
    NodePtr end = add(PLUGINID_NATRON_PARTICLELOOPEND);
    ASSERT_TRUE(image && none && begin && emitter && end);
    connectNodes(none, begin, 0, true);
    setChoice(begin, kGeoSolverBeginParamMethod, (int)eGeoSolverBeginPrevFrame);
    connectNodes(begin, emitter, 0, true);
    connectNodes(image, emitter, 1, true);
    connectNodes(emitter, end, 0, true);
    setChoice(end, kParticleLoopEndParamSpace, (int)eGeoParticleSpace2D);
    setDouble(emitter, kParticleEmitImageParamBirthRate, 0.);
    setInt(emitter, kParticleEmitImageParamImpulseCount, 25);
    const double fps = getApp()->getProjectFrameRate();
    ASSERT_GT(fps, 0.);
    // A particle outlives the frame it is born on, not the next: each frame shows only its own.
    setDouble(emitter, kParticleEmitImageParamLife, 1.5 / fps);

    std::set<std::int32_t> seen;
    std::size_t total = 0;
    for (int frame = 1; frame <= 5; ++frame) {
        const GeoDetailConstPtr detail = pull(end, kStartFrame + frame);
        ASSERT_TRUE(detail != NULL);
        const std::vector<Particle> live = particlesOf(*detail);
        EXPECT_FALSE(live.empty()) << "frame " << frame;
        for (const Particle& particle : live) {
            EXPECT_TRUE(seen.insert(particle.id).second) << "id " << particle.id << " again at frame " << frame;
            EXPECT_EQ(0., particle.p[2]);
        }
        total += live.size();
    }
    EXPECT_EQ(total, seen.size());
    EXPECT_GT(total, 0u);
}
