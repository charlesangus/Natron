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
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CacheMemoryPressureGuard.h"
#include "DeepRenderTestEffect.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepSampleOptimizer.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Deep/DeepDepthBlur.h"
#include "Engine/Nodes/Deep/DeepMatteOpBase.h"
#include "Engine/Nodes/Deep/DeepPositionMatte.h"
#include "Engine/Nodes/Deep/DeepThinner.h"
#include "Engine/Nodes/Deep/DeepWorldPosition.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const double kTime = 1.;
const int kWidth = 4;
const int kHeight = 3;

struct FixtureSample {
    float z;
    float zback;
    float r;
    float g;
    float b;
    float a;
};

// Every pixel of a kWidth x kHeight image holds the given samples, in the given order.
DeepImagePtr
makeImage(const std::vector<FixtureSample>& samples,
          bool withAlpha = true)
{
    const RectI bounds(0, 0, kWidth, kHeight);
    DeepImagePtr image = std::make_shared<DeepImage>(bounds, RenderScale::identity, ViewIdx(0));
    SampleTable& table = image->getSampleTableForWriting();
    const std::size_t pixels = (std::size_t)(kWidth * kHeight);

    for (std::size_t p = 0; p < pixels; ++p) {
        table.setCount(p, (U32)samples.size());
    }
    table.recomputeOffsets();

    const std::size_t total = (std::size_t)table.getTotalSampleCount();
    float* z = image->getChannelForWriting("Z").dataForWriting();
    float* zback = image->getChannelForWriting("ZBack").dataForWriting();
    float* r = image->getChannelForWriting("R").dataForWriting();
    float* g = image->getChannelForWriting("G").dataForWriting();
    float* b = image->getChannelForWriting("B").dataForWriting();
    float* a = withAlpha ? image->getChannelForWriting("A").dataForWriting() : nullptr;
    for (std::size_t s = 0; s < total; ++s) {
        const FixtureSample& sample = samples[s % samples.size()];
        z[s] = sample.z;
        zback[s] = sample.zback;
        r[s] = sample.r;
        g[s] = sample.g;
        b[s] = sample.b;
        if (a) {
            a[s] = sample.a;
        }
    }
    image->setTidy(false);

    return image;
}

struct PixelSamples {
    std::vector<float> z;
    std::vector<float> zback;
    std::map<std::string, std::vector<float>> channels;
};

PixelSamples
pixelSamples(const DeepImage& image,
             int x,
             int y)
{
    PixelSamples result;
    const RectI bounds = image.getBounds();

    if (!bounds.contains(x, y)) {
        return result;
    }
    const std::size_t index = (std::size_t)((y - bounds.y1) * bounds.width() + (x - bounds.x1));
    const U32 count = image.getSampleTable().getCount(index);
    const U64 offset = image.getSampleTable().getOffset(index);
    for (std::map<std::string, DeepChannelBuffer>::const_iterator it = image.getChannels().begin(); it != image.getChannels().end(); ++it) {
        std::vector<float> values;
        for (U32 s = 0; s < count; ++s) {
            values.push_back(it->second.data()[offset + s]);
        }
        if (it->first == "Z") {
            result.z = values;
        } else if (it->first == "ZBack") {
            result.zback = values;
        } else {
            result.channels[it->first] = values;
        }
    }

    return result;
}

// Front-to-back over of one pixel's samples, taken in front depth order: { R, A }.
std::pair<double, double>
flattenRedAndAlpha(const PixelSamples& pixel)
{
    std::vector<std::size_t> order(pixel.z.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(), [&pixel](std::size_t l, std::size_t r) {
        return pixel.z[l] < pixel.z[r];
    });
    const std::vector<float>& red = pixel.channels.at("R");
    const std::vector<float>& alpha = pixel.channels.at("A");
    double r = 0.;
    double a = 0.;
    for (std::size_t i = 0; i < order.size(); ++i) {
        const double w = 1. - a;
        r += red[order[i]] * w;
        a += alpha[order[i]] * w;
    }

    return std::make_pair(r, a);
}

DeepSampleOptimizer::ThinnerSettings
neutralSettings()
{
    DeepSampleOptimizer::ThinnerSettings settings;

    settings.depthClip = false;
    settings.cullTransparent = false;
    settings.occlusionCutoff = false;
    settings.contributionCull = false;
    settings.volumetricCollapse = false;
    settings.mergeSamples = false;
    settings.maxSamples = 0;

    return settings;
}

// The surviving output samples' first members' original indices, nearest first.
std::vector<int>
thin(const DeepSampleOptimizer::ThinnerSettings& settings,
     const std::vector<FixtureSample>& samples)
{
    DeepSampleOptimizer::ThinnerScratch scratch;

    for (std::size_t i = 0; i < samples.size(); ++i) {
        DeepSampleOptimizer::ThinnerSample sample;
        sample.zFront = samples[i].z;
        sample.zBack = samples[i].zback;
        sample.alpha = samples[i].a;
        sample.rgb[0] = samples[i].r;
        sample.rgb[1] = samples[i].g;
        sample.rgb[2] = samples[i].b;
        sample.index = (int)i;
        scratch.sorted.push_back(sample);
    }
    DeepSampleOptimizer::thinSamples(settings, &scratch);

    std::vector<int> kept;
    for (std::size_t g = 0; g < scratch.groups.size(); ++g) {
        kept.push_back(scratch.sorted[(std::size_t)scratch.groups[g].start].index);
    }

    return kept;
}

std::vector<int>
indices(std::initializer_list<int> list)
{
    return std::vector<int>(list);
}

FixtureSample
point(float z,
      float a,
      float colour = 0.5f)
{
    return FixtureSample { z, z, colour * a, colour * a, colour * a, a };
}
} // namespace

class DeepWorldSampleToolsTest
    : public BaseTest {
protected:
    DisableUnreachableRAMPurging _noPurging;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        deepSyntheticSourceImages().clear();
        _nextSlot = 1;
    }

    // A blocking destroy: a queued one would leave the nodes active with no event loop to run it.
    virtual void TearDown() OVERRIDE
    {
        for (std::vector<NodePtr>::reverse_iterator it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            (*it)->destroyNode(true, false);
        }
        _nodes.clear();
        deepSyntheticSourceImages().clear();
        BaseTest::TearDown();
    }

    NodePtr createTrackedNode(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    NodePtr createSyntheticSource(const DeepImagePtr& image)
    {
        const int slot = _nextSlot++;

        deepSyntheticSourceImages()[slot] = image;
        NodePtr node = createTrackedNode(kTestPluginIDDeepSyntheticSource);
        if (!node) {
            return node;
        }
        KnobInt* knob = dynamic_cast<KnobInt*>(node->getKnobByName("slot").get());
        if (!knob) {
            return NodePtr();
        }
        knob->setValue(slot);

        return node;
    }

    NodePtr createOnSource(const char* pluginID,
                           const DeepImagePtr& image)
    {
        NodePtr source = createSyntheticSource(image);
        if (!source) {
            return NodePtr();
        }
        NodePtr node = createTrackedNode(pluginID);
        if (!node) {
            return NodePtr();
        }
        connectNodes(source, node, 0, true);

        return node;
    }

    EffectInstance::RenderRoIRetCode renderDeepFrame(const NodePtr& node,
                                                     DeepImagePtr* outputDeepImage,
                                                     const RectI& roi = RectI(0, 0, kWidth, kHeight),
                                                     bool byPassCache = false)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
        ParallelRenderArgsSetter frameRenderArgs(kTime,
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
        EffectInstance::RenderDeepRoIArgs args(kTime,
                                               RenderScale::identity,
                                               0 /*mipmapLevel*/,
                                               ViewIdx(0),
                                               byPassCache,
                                               roi,
                                               RectD(),
                                               0 /*caller*/,
                                               kTime);

        return node->getEffectInstance()->renderDeepRoI(args, outputDeepImage);
    }

    static void setDouble(const NodePtr& node,
                          const char* name,
                          double value,
                          int dimension = 0)
    {
        KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value, ViewSpec::all(), dimension);
    }

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value)
    {
        KnobInt* knob = dynamic_cast<KnobInt*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        KnobBool* knob = dynamic_cast<KnobBool*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());

        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

private:
    std::vector<NodePtr> _nodes;
    int _nextSlot = 1;
};

TEST_F(DeepWorldSampleToolsTest, SampleDepthPicksFrontBackOrAverage)
{
    EXPECT_FLOAT_EQ(2.f, DeepWorldPosition::sampleDepth(DeepWorldPosition::eDepthSampleFront, 2.f, 6.f));
    EXPECT_FLOAT_EQ(6.f, DeepWorldPosition::sampleDepth(DeepWorldPosition::eDepthSampleBack, 2.f, 6.f));
    EXPECT_FLOAT_EQ(4.f, DeepWorldPosition::sampleDepth(DeepWorldPosition::eDepthSampleAverage, 2.f, 6.f));
}

// A camera at (10, 20, 30) whose frame spans x / -z in [-1, 1] and y / -z in [-2/3, 2/3].
TEST_F(DeepWorldSampleToolsTest, UnprojectInvertsAHandBuiltCamera)
{
    const std::array<double, 16> cameraToWorld = {
        1., 0., 0., 0.,
        0., 1., 0., 0.,
        0., 0., 1., 0.,
        10., 20., 30., 1.
    };
    const std::array<double, 16> cameraToFrame = {
        1., 0., 0., 0.,
        0., 1.5, 0., 0.,
        -0.5, -0.5, 0., -1.,
        0., 0., 1., 0.
    };
    double world[3] = { 0., 0., 0. };

    ASSERT_TRUE(DeepWorldPosition::unproject(cameraToWorld, cameraToFrame, 0.75, 0.25, 4., world));
    EXPECT_NEAR(11., world[0], 1e-9);
    EXPECT_NEAR(20. - 2. / 3., world[1], 1e-9);
    EXPECT_NEAR(26., world[2], 1e-9);

    ASSERT_TRUE(DeepWorldPosition::unproject(cameraToWorld, cameraToFrame, 0.5, 0.5, 7., world));
    EXPECT_NEAR(10., world[0], 1e-9);
    EXPECT_NEAR(20., world[1], 1e-9);
    EXPECT_NEAR(23., world[2], 1e-9);
}

TEST_F(DeepWorldSampleToolsTest, WorldPositionWithoutACameraErrorsAndPassesThrough)
{
    const DeepImagePtr image = makeImage({ { 2.f, 4.f, 0.1f, 0.2f, 0.3f, 0.5f } });
    NodePtr world = createOnSource(PLUGINID_NATRON_DEEPWORLDPOSITION, image);
    ASSERT_TRUE(bool(world));
    KnobLayerSelect* layer = dynamic_cast<KnobLayerSelect*>(world->getKnobByName(kDeepWorldPositionParamOutputLayer).get());
    ASSERT_TRUE(layer != NULL);
    layer->setLayer(kNatronColorViewRGB);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(world, &output));
    ASSERT_TRUE(bool(output));
    EXPECT_TRUE(world->hasPersistentMessage());

    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const PixelSamples in = pixelSamples(*image, x, y);
            const PixelSamples out = pixelSamples(*output, x, y);
            EXPECT_EQ(in.z, out.z);
            EXPECT_EQ(in.zback, out.zback);
            EXPECT_EQ(in.channels, out.channels);
        }
    }
}

TEST_F(DeepWorldSampleToolsTest, WorldPositionHashFollowsItsOutputProjectLayer)
{
    std::vector<std::string> xyz;
    xyz.push_back("X");
    xyz.push_back("Y");
    xyz.push_back("Z");
    std::vector<std::string> xyzw = xyz;
    xyzw.push_back("W");
    std::string error;
    ASSERT_EQ(LayerRegistry::eAddResultAdded, getApp()->getProject()->addLayer(ImageLayerDesc("worldLayer", xyz), LayerRegistryEntry::eOriginFile, &error)) << error;

    const DeepImagePtr image = makeImage({ { 2.f, 4.f, 0.1f, 0.2f, 0.3f, 0.5f } });
    NodePtr world = createOnSource(PLUGINID_NATRON_DEEPWORLDPOSITION, image);
    ASSERT_TRUE(bool(world));
    KnobLayerSelect* layer = dynamic_cast<KnobLayerSelect*>(world->getKnobByName(kDeepWorldPositionParamOutputLayer).get());
    ASSERT_TRUE(layer != NULL);
    layer->setLayer("worldLayer");
    world->refreshChannelSelectors();
    const U64 before = world->getHashValue();

    ASSERT_EQ(LayerRegistry::eAddResultGrown, getApp()->getProject()->addLayer(ImageLayerDesc("worldLayer", xyzw), LayerRegistryEntry::eOriginFile, &error)) << error;
    EXPECT_NE(before, world->getHashValue());
}

TEST_F(DeepWorldSampleToolsTest, WorldPositionThroughACameraMatchesTheHandComputedPosition)
{
    const float zFront = 2.f;
    const float zBack = 4.f;
    const float alpha = 0.5f;
    const DeepImagePtr image = makeImage({ { zFront, zBack, 0.1f, 0.2f, 0.3f, alpha } });
    NodePtr world = createOnSource(PLUGINID_NATRON_DEEPWORLDPOSITION, image);
    ASSERT_TRUE(bool(world));
    NodePtr camera = createTrackedNode(PLUGINID_NATRON_USDCAMERA);
    ASSERT_TRUE(bool(camera));
    setDouble(camera, kSceneParamTranslate, 1., 0);
    setDouble(camera, kSceneParamTranslate, 2., 1);
    setDouble(camera, kSceneParamTranslate, 3., 2);
    connectNodes(camera, world, 1, true);

    KnobLayerSelect* layer = dynamic_cast<KnobLayerSelect*>(world->getKnobByName(kDeepWorldPositionParamOutputLayer).get());
    ASSERT_TRUE(layer != NULL);
    layer->setLayer(kNatronColorViewRGB);
    setChoice(world, kDeepWorldPositionParamFitMode, 1);

    const EffectInstancePtr source = world->getInput(0)->getEffectInstance();
    const NodeMetadataConstPtr metadata = source->getRenderMetadata(kTime, ViewIdx(0));
    ASSERT_TRUE(bool(metadata));
    const RectI format = metadata->getOutputFormat();
    ASSERT_FALSE(format.isNull());
    const double aspect = (double)format.width() * metadata->getPixelAspectRatio(-1) / (double)format.height();
    // A 50 mm lens behind a 36 mm wide aperture, fitted horizontally.
    const double halfWidth = 18. / 50.;
    const double halfHeight = halfWidth / aspect;

    const struct
    {
        int mode;
        bool premultiplied;
        double depth;
        double weight;
    } cases[] = {
        { DeepWorldPosition::eDepthSampleFront, false, zFront, 1. },
        { DeepWorldPosition::eDepthSampleBack, false, zBack, 1. },
        { DeepWorldPosition::eDepthSampleAverage, false, (zFront + zBack) * 0.5, 1. },
        { DeepWorldPosition::eDepthSampleFront, true, zFront, alpha },
    };
    for (const auto& c : cases) {
        setChoice(world, kDeepWorldPositionParamDepthSample, c.mode);
        setBool(world, kDeepWorldPositionParamPremultipliedOutput, c.premultiplied);

        DeepImagePtr output;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(world, &output));
        ASSERT_TRUE(bool(output));
        EXPECT_FALSE(world->hasPersistentMessage());

        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                const double u = ((double)x + 0.5 - (double)format.x1) / (double)format.width();
                const double v = ((double)y + 0.5 - (double)format.y1) / (double)format.height();
                const double expected[3] = {
                    1. + (2. * u - 1.) * halfWidth * c.depth,
                    2. + (2. * v - 1.) * halfHeight * c.depth,
                    3. - c.depth,
                };
                const PixelSamples out = pixelSamples(*output, x, y);
                ASSERT_EQ((std::size_t)1, out.z.size());
                EXPECT_NEAR(expected[0] * c.weight, out.channels.at("R")[0], 1e-3) << x << "," << y << " mode " << c.mode;
                EXPECT_NEAR(expected[1] * c.weight, out.channels.at("G")[0], 1e-3) << x << "," << y << " mode " << c.mode;
                EXPECT_NEAR(expected[2] * c.weight, out.channels.at("B")[0], 1e-3) << x << "," << y << " mode " << c.mode;
                EXPECT_FLOAT_EQ(alpha, out.channels.at("A")[0]);
            }
        }
    }
}

namespace {
// The world position DeepWorldPosition gives pixel (x, y) at depth through a 50 mm camera at
// (1, 2, 3) behind a 36 mm wide aperture fitted horizontally to format.
std::array<double, 3>
expectedWorldPosition(const RectI& format,
                      double pixelAspect,
                      int x,
                      int y,
                      double depth)
{
    const double aspect = (double)format.width() * pixelAspect / (double)format.height();
    const double halfWidth = 18. / 50.;
    const double halfHeight = halfWidth / aspect;
    const double u = ((double)x + 0.5 - (double)format.x1) / (double)format.width();
    const double v = ((double)y + 0.5 - (double)format.y1) / (double)format.height();

    return { 1. + (2. * u - 1.) * halfWidth * depth, 2. + (2. * v - 1.) * halfHeight * depth, 3. - depth };
}
} // namespace

TEST_F(DeepWorldSampleToolsTest, WorldPositionWithDefaultsAddsPAndKeepsTheColour)
{
    const float zFront = 2.f;
    const float alpha = 0.5f;
    const DeepImagePtr image = makeImage({ { zFront, 4.f, 0.1f, 0.2f, 0.3f, alpha } });
    NodePtr world = createOnSource(PLUGINID_NATRON_DEEPWORLDPOSITION, image);
    ASSERT_TRUE(bool(world));
    NodePtr camera = createTrackedNode(PLUGINID_NATRON_USDCAMERA);
    ASSERT_TRUE(bool(camera));
    setDouble(camera, kSceneParamTranslate, 1., 0);
    setDouble(camera, kSceneParamTranslate, 2., 1);
    setDouble(camera, kSceneParamTranslate, 3., 2);
    connectNodes(camera, world, 1, true);
    setChoice(world, kDeepWorldPositionParamFitMode, 1);

    const NodeMetadataConstPtr metadata = world->getInput(0)->getEffectInstance()->getRenderMetadata(kTime, ViewIdx(0));
    ASSERT_TRUE(bool(metadata));
    const RectI format = metadata->getOutputFormat();
    ASSERT_FALSE(format.isNull());

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(world, &output));
    ASSERT_TRUE(bool(output));
    EXPECT_FALSE(world->hasPersistentMessage());
    const char* const axes[3] = { "P.x", "P.y", "P.z" };
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const std::array<double, 3> expected = expectedWorldPosition(format, metadata->getPixelAspectRatio(-1), x, y, zFront);
            const PixelSamples out = pixelSamples(*output, x, y);
            ASSERT_EQ((std::size_t)1, out.z.size());
            for (int i = 0; i < 3; ++i) {
                ASSERT_TRUE(out.channels.count(axes[i]) != 0) << axes[i];
                // Premultiplied Output is on by default.
                EXPECT_NEAR(expected[i] * alpha, out.channels.at(axes[i])[0], 1e-3) << axes[i] << " at " << x << "," << y;
            }
            EXPECT_FLOAT_EQ(0.1f, out.channels.at("R")[0]);
            EXPECT_FLOAT_EQ(0.2f, out.channels.at("G")[0]);
            EXPECT_FLOAT_EQ(0.3f, out.channels.at("B")[0]);
            EXPECT_FLOAT_EQ(alpha, out.channels.at("A")[0]);
        }
    }
}

TEST_F(DeepWorldSampleToolsTest, PositionMatteWithDefaultsReadsTheWorldPositionWithDefaults)
{
    const float zFront = 2.f;
    const float alpha = 0.5f;
    const DeepImagePtr image = makeImage({ { zFront, 4.f, 0.1f, 0.2f, 0.3f, alpha } });
    NodePtr world = createOnSource(PLUGINID_NATRON_DEEPWORLDPOSITION, image);
    ASSERT_TRUE(bool(world));
    NodePtr camera = createTrackedNode(PLUGINID_NATRON_USDCAMERA);
    ASSERT_TRUE(bool(camera));
    setDouble(camera, kSceneParamTranslate, 1., 0);
    setDouble(camera, kSceneParamTranslate, 2., 1);
    setDouble(camera, kSceneParamTranslate, 3., 2);
    connectNodes(camera, world, 1, true);
    setChoice(world, kDeepWorldPositionParamFitMode, 1);
    NodePtr matte = createTrackedNode(PLUGINID_NATRON_DEEPPOSITIONMATTE);
    ASSERT_TRUE(bool(matte));
    connectNodes(world, matte, 0, true);

    const NodeMetadataConstPtr metadata = world->getInput(0)->getEffectInstance()->getRenderMetadata(kTime, ViewIdx(0));
    ASSERT_TRUE(bool(metadata));
    const RectI format = metadata->getOutputFormat();
    ASSERT_FALSE(format.isNull());
    const std::array<double, 3> center = expectedWorldPosition(format, metadata->getPixelAspectRatio(-1), 0, 0, zFront);
    for (int i = 0; i < 3; ++i) {
        setDouble(matte, kDeepMatteOpParamTranslate, center[i], i);
    }

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(matte, &output));
    ASSERT_TRUE(bool(output));
    EXPECT_FALSE(world->hasPersistentMessage());
    EXPECT_FALSE(matte->hasPersistentMessage());
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const PixelSamples out = pixelSamples(*output, x, y);
            ASSERT_EQ((std::size_t)1, out.z.size());
            ASSERT_TRUE(out.channels.count("deepMatte.alpha") != 0);
            const float value = out.channels.at("deepMatte.alpha")[0];
            EXPECT_GE(value, 0.f) << x << "," << y;
            EXPECT_LE(value, alpha + 1e-6f) << x << "," << y;
            EXPECT_FLOAT_EQ(0.1f, out.channels.at("R")[0]);
            EXPECT_FLOAT_EQ(0.2f, out.channels.at("G")[0]);
            EXPECT_FLOAT_EQ(0.3f, out.channels.at("B")[0]);
        }
    }
    // The sphere is centred on pixel (0, 0)'s world position, so the matte is full there.
    EXPECT_NEAR(alpha, pixelSamples(*output, 0, 0).channels.at("deepMatte.alpha")[0], 1e-3);

    for (int i = 0; i < 3; ++i) {
        setDouble(matte, kDeepMatteOpParamTranslate, center[i] + 100., i);
    }
    output.reset();
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(matte, &output));
    ASSERT_TRUE(bool(output));
    EXPECT_EQ(0.f, pixelSamples(*output, 0, 0).channels.at("deepMatte.alpha")[0]);
}

TEST_F(DeepWorldSampleToolsTest, EveryFalloffSharesTheWholeAlpha)
{
    const DeepDepthBlur::FalloffEnum falloffs[] = {
        DeepDepthBlur::eFalloffLinear, DeepDepthBlur::eFalloffGaussian, DeepDepthBlur::eFalloffSmoothstep, DeepDepthBlur::eFalloffExponential
    };

    for (DeepDepthBlur::FalloffEnum falloff : falloffs) {
        for (int n = 1; n <= 9; ++n) {
            const std::vector<float> weights = DeepDepthBlur::falloffWeights(n, falloff);
            ASSERT_EQ((std::size_t)n, weights.size());
            double sum = 0.;
            for (float w : weights) {
                EXPECT_GE(w, 0.f);
                sum += w;
            }
            EXPECT_NEAR(1., sum, 1e-5) << "falloff " << (int)falloff << " samples " << n;
        }
    }

    const std::vector<float> linear = DeepDepthBlur::falloffWeights(5, DeepDepthBlur::eFalloffLinear);
    EXPECT_FLOAT_EQ(0.f, linear[0]);
    EXPECT_FLOAT_EQ(0.25f, linear[1]);
    EXPECT_FLOAT_EQ(0.5f, linear[2]);
    EXPECT_FLOAT_EQ(0.25f, linear[3]);
    EXPECT_FLOAT_EQ(0.f, linear[4]);

    const std::vector<float> gaussian = DeepDepthBlur::falloffWeights(5, DeepDepthBlur::eFalloffGaussian);
    EXPECT_GT(gaussian[2], gaussian[1]);
    EXPECT_GT(gaussian[1], gaussian[0]);
    EXPECT_FLOAT_EQ(gaussian[0], gaussian[4]);
}

TEST_F(DeepWorldSampleToolsTest, DepthBlurSplitsEachSampleAndConservesItsCoverage)
{
    const float alpha = 0.5f;
    const float red = 0.4f;
    NodePtr blur = createOnSource(PLUGINID_NATRON_DEEPDEPTHBLUR, makeImage({ { 10.f, 10.f, red, red, red, alpha } }));
    ASSERT_TRUE(bool(blur));
    // Gaussian weights are all non-zero, so no sub-sample is dropped.
    setChoice(blur, kDeepDepthBlurParamFalloff, DeepDepthBlur::eFalloffGaussian);

    const int sampleTypes[] = { DeepDepthBlur::eSampleTypeVolumetric, DeepDepthBlur::eSampleTypeFlat };
    for (int sampleType : sampleTypes) {
        setChoice(blur, kDeepDepthBlurParamSampleType, sampleType);
        DeepImagePtr output;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(blur, &output));
        ASSERT_TRUE(bool(output));

        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth; ++x) {
                const PixelSamples out = pixelSamples(*output, x, y);
                ASSERT_EQ((std::size_t)5, out.z.size());
                const std::pair<double, double> flat = flattenRedAndAlpha(out);
                EXPECT_NEAR(alpha, flat.second, 1e-5);
                EXPECT_NEAR(red, flat.first, 1e-5);
                for (std::size_t k = 0; k < out.z.size(); ++k) {
                    const double centre = 9.6 + 0.2 * (double)k;
                    if (sampleType == DeepDepthBlur::eSampleTypeFlat) {
                        EXPECT_NEAR(centre, out.z[k], 1e-5);
                        EXPECT_FLOAT_EQ(out.z[k], out.zback[k]);
                    } else {
                        EXPECT_NEAR(centre - 0.1, out.z[k], 1e-5);
                        EXPECT_NEAR(centre + 0.1, out.zback[k], 1e-5);
                    }
                }
            }
        }
    }
}

TEST_F(DeepWorldSampleToolsTest, DepthBlurOfNumSamplesOneOrSpreadZeroPassesThrough)
{
    const DeepImagePtr image = makeImage({ { 10.f, 10.f, 0.4f, 0.4f, 0.4f, 0.5f } });
    NodePtr blur = createOnSource(PLUGINID_NATRON_DEEPDEPTHBLUR, image);
    ASSERT_TRUE(bool(blur));

    setInt(blur, kDeepDepthBlurParamNumSamples, 1);
    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(blur, &output));
    ASSERT_TRUE(bool(output));
    EXPECT_EQ(pixelSamples(*image, 1, 1).z, pixelSamples(*output, 1, 1).z);

    setInt(blur, kDeepDepthBlurParamNumSamples, 5);
    setDouble(blur, kDeepDepthBlurParamSpread, 0.);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(blur, &output));
    ASSERT_TRUE(bool(output));
    EXPECT_EQ(pixelSamples(*image, 1, 1).z, pixelSamples(*output, 1, 1).z);
}

TEST_F(DeepWorldSampleToolsTest, ThinnerDepthClipKeepsOnlyTheRange)
{
    const std::vector<FixtureSample> samples = { point(1.f, 0.5f), point(5.f, 0.5f), point(10.f, 0.5f) };
    DeepSampleOptimizer::ThinnerSettings settings = neutralSettings();

    EXPECT_EQ(indices({ 0, 1, 2 }), thin(settings, samples));
    settings.depthClip = true;
    settings.zNear = 2.f;
    settings.zFar = 8.f;
    EXPECT_EQ(indices({ 1 }), thin(settings, samples));
}

TEST_F(DeepWorldSampleToolsTest, ThinnerAlphaCullDropsSamplesAtOrBelowTheThreshold)
{
    const std::vector<FixtureSample> samples = { point(1.f, 0.f), point(2.f, 0.05f), point(3.f, 0.5f) };
    DeepSampleOptimizer::ThinnerSettings settings = neutralSettings();

    EXPECT_EQ(indices({ 0, 1, 2 }), thin(settings, samples));
    settings.cullTransparent = true;
    EXPECT_EQ(indices({ 1, 2 }), thin(settings, samples));
    settings.alphaThreshold = 0.05f;
    EXPECT_EQ(indices({ 2 }), thin(settings, samples));
}

TEST_F(DeepWorldSampleToolsTest, ThinnerOcclusionCutoffDropsWhatIsBehindTheCutoff)
{
    const std::vector<FixtureSample> samples = { point(3.f, 0.5f), point(1.f, 0.9f), point(2.f, 0.95f) };
    DeepSampleOptimizer::ThinnerSettings settings = neutralSettings();

    EXPECT_EQ(indices({ 1, 2, 0 }), thin(settings, samples));
    settings.occlusionCutoff = true;
    EXPECT_EQ(indices({ 1, 2, 0 }), thin(settings, samples));
    // 1 - 0.1 * 0.05 = 0.995 after the second sample.
    settings.occlusionAlpha = 0.99f;
    EXPECT_EQ(indices({ 1, 2 }), thin(settings, samples));
}

TEST_F(DeepWorldSampleToolsTest, ThinnerContributionCullDropsNegligibleSamples)
{
    const std::vector<FixtureSample> samples = { point(1.f, 0.9f), point(2.f, 0.9f), point(3.f, 0.9f), point(4.f, 0.9f) };
    DeepSampleOptimizer::ThinnerSettings settings = neutralSettings();

    EXPECT_EQ(indices({ 0, 1, 2, 3 }), thin(settings, samples));
    // Contributions 0.9, 0.09, 0.009, 0.0009.
    settings.contributionCull = true;
    EXPECT_EQ(indices({ 0, 1, 2 }), thin(settings, samples));
    settings.contributionMin = 0.01f;
    EXPECT_EQ(indices({ 0, 1 }), thin(settings, samples));
}

TEST_F(DeepWorldSampleToolsTest, ThinnerVolumetricCollapseKeepsOneOfEveryGroup)
{
    std::vector<FixtureSample> samples;
    for (int i = 0; i < 9; ++i) {
        samples.push_back(point(1.f + (float)i, 0.005f));
    }
    DeepSampleOptimizer::ThinnerSettings settings = neutralSettings();

    EXPECT_EQ((std::size_t)9, thin(settings, samples).size());
    settings.volumetricCollapse = true;
    EXPECT_EQ(indices({ 0, 4, 8 }), thin(settings, samples));
    settings.volumeGroupSize = 3;
    EXPECT_EQ(indices({ 0, 3, 6 }), thin(settings, samples));
    settings.volumeAlphaMax = 0.005f;
    EXPECT_EQ((std::size_t)9, thin(settings, samples).size());
}

TEST_F(DeepWorldSampleToolsTest, ThinnerMergesOnlyWithinBothTolerances)
{
    const std::vector<FixtureSample> samples = {
        point(1.f, 0.5f, 0.5f), point(1.005f, 0.5f, 0.5f), point(1.008f, 0.5f, 0.9f), point(1.5f, 0.5f, 0.9f)
    };
    DeepSampleOptimizer::ThinnerSettings settings = neutralSettings();

    EXPECT_EQ(indices({ 0, 1, 2, 3 }), thin(settings, samples));
    settings.mergeSamples = true;
    // The third sample is near in depth but differs in colour; the fourth is far in depth.
    EXPECT_EQ(indices({ 0, 2, 3 }), thin(settings, samples));
    settings.colorTolerance = 0.;
    EXPECT_EQ(indices({ 0, 3 }), thin(settings, samples));
    settings.tolerance = 1.f;
    EXPECT_EQ(indices({ 0 }), thin(settings, samples));
    settings.tolerance = 0.f;
    EXPECT_EQ(indices({ 0, 1, 2, 3 }), thin(settings, samples));
}

TEST_F(DeepWorldSampleToolsTest, ThinnerMaxSamplesKeepsTheNearest)
{
    const std::vector<FixtureSample> samples = { point(4.f, 0.1f), point(1.f, 0.1f), point(3.f, 0.1f), point(2.f, 0.1f) };
    DeepSampleOptimizer::ThinnerSettings settings = neutralSettings();

    settings.maxSamples = 2;
    EXPECT_EQ(indices({ 1, 3 }), thin(settings, samples));
}

TEST_F(DeepWorldSampleToolsTest, ThinnerReducesARedundantPixelAndKeepsItsLook)
{
    const std::vector<FixtureSample> samples = {
        point(1.f, 0.25f), point(1.002f, 0.25f), point(1.004f, 0.25f), point(1.006f, 0.25f),
        point(5.f, 0.f), point(9.f, 0.3f, 0.2f)
    };
    const DeepImagePtr image = makeImage(samples);
    NodePtr thinner = createOnSource(PLUGINID_NATRON_DEEPTHINNER, image);
    ASSERT_TRUE(bool(thinner));
    DeepThinner* effect = dynamic_cast<DeepThinner*>(thinner->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(thinner, &output));
    ASSERT_TRUE(bool(output));
    EXPECT_FALSE(thinner->hasPersistentMessage());

    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const PixelSamples in = pixelSamples(*image, x, y);
            const PixelSamples out = pixelSamples(*output, x, y);
            ASSERT_EQ((std::size_t)2, out.z.size());
            EXPECT_FLOAT_EQ(1.f, out.z[0]);
            EXPECT_FLOAT_EQ(1.006f, out.zback[0]);
            EXPECT_FLOAT_EQ(9.f, out.z[1]);
            const std::pair<double, double> before = flattenRedAndAlpha(in);
            const std::pair<double, double> after = flattenRedAndAlpha(out);
            EXPECT_NEAR(before.first, after.first, 1e-5);
            EXPECT_NEAR(before.second, after.second, 1e-5);
        }
    }

    const long long pixels = (long long)(kWidth * kHeight);
    EXPECT_EQ(pixels * 6, effect->lastSamplesIn());
    EXPECT_EQ(pixels * 2, effect->lastSamplesOut());
    effect->updateStatistics();
    KnobString* statistics = dynamic_cast<KnobString*>(thinner->getKnobByName(kDeepThinnerParamStatistics).get());
    ASSERT_TRUE(statistics != NULL);
    const std::string text = statistics->getValue();
    EXPECT_NE(std::string::npos, text.find("In: " + std::to_string(pixels * 6))) << text;
    EXPECT_NE(std::string::npos, text.find("Out: " + std::to_string(pixels * 2))) << text;
    EXPECT_NE(std::string::npos, text.find("Removed: " + std::to_string(pixels * 4))) << text;
}

TEST_F(DeepWorldSampleToolsTest, ThinnerStatisticsSumTheWindowsOfOneFrame)
{
    const std::vector<FixtureSample> samples = {
        point(1.f, 0.25f), point(1.002f, 0.25f), point(1.004f, 0.25f), point(1.006f, 0.25f),
        point(5.f, 0.f), point(9.f, 0.3f, 0.2f)
    };
    const DeepImagePtr image = makeImage(samples);
    NodePtr thinner = createOnSource(PLUGINID_NATRON_DEEPTHINNER, image);
    ASSERT_TRUE(bool(thinner));
    DeepThinner* effect = dynamic_cast<DeepThinner*>(thinner->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);

    DeepImagePtr top;
    DeepImagePtr bottom;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(thinner, &top, RectI(0, 0, kWidth, 1), true));
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(thinner, &bottom, RectI(0, 1, kWidth, kHeight), true));
    ASSERT_TRUE(bool(top));
    ASSERT_TRUE(bool(bottom));

    const long long pixels = (long long)(kWidth * kHeight);
    EXPECT_EQ(pixels * 6, effect->lastSamplesIn());
    EXPECT_EQ(pixels * 2, effect->lastSamplesOut());

    DeepImagePtr again;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(thinner, &again, RectI(0, 1, kWidth, kHeight), true));
    EXPECT_EQ(pixels * 6, effect->lastSamplesIn());

    DeepImagePtr whole;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(thinner, &whole, RectI(0, 0, kWidth, kHeight), true));
    EXPECT_EQ(pixels * 6, effect->lastSamplesIn());
    EXPECT_EQ(pixels * 2, effect->lastSamplesOut());
}

TEST_F(DeepWorldSampleToolsTest, ThinnerWithEveryPassOffIsLossless)
{
    const std::vector<FixtureSample> samples = { point(1.f, 0.f), point(1.001f, 0.4f), point(2.f, 0.9f), point(3.f, 0.9f) };
    const DeepImagePtr image = makeImage(samples);
    NodePtr thinner = createOnSource(PLUGINID_NATRON_DEEPTHINNER, image);
    ASSERT_TRUE(bool(thinner));
    setBool(thinner, kDeepThinnerParamCullTransparent, false);
    setBool(thinner, kDeepThinnerParamOcclusionCutoff, false);
    setBool(thinner, kDeepThinnerParamContributionCull, false);
    setBool(thinner, kDeepThinnerParamMergeSamples, false);

    DeepImagePtr output;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, renderDeepFrame(thinner, &output));
    ASSERT_TRUE(bool(output));
    const PixelSamples in = pixelSamples(*image, 2, 1);
    const PixelSamples out = pixelSamples(*output, 2, 1);
    EXPECT_EQ(in.z, out.z);
    EXPECT_EQ(in.zback, out.zback);
    EXPECT_EQ(in.channels, out.channels);
}
