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
#include <fstream>
#include <limits>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "LensMapTestUtils.h"
#include "Native/NativeGpuParity.h"
#include "NativeParity.h"
#include "RenderBothWays.h"
#include "WarpChainSampling.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/InverseWarpChain.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/SceneLensSource.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneSchemas.h"
#include "Engine/Nodes/Scene/USDLensDistortion.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Transform/LensDistortion.h"
#include "Engine/Nodes/Transform/STMap.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/OverlayMapFetch.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

const int kFetchTimeoutMs = 30000;

// The schema stores parameters as float, so the knobs match the scene only at float precision.
const double kSceneK1 = static_cast<double>(-0.05f);
const double kSceneK1AtFrame2 = static_cast<double>(-0.1f);

const char* const kStaticLens = "#usda 1.0\n"
                                "def Xform \"World\"\n{\n"
                                "    def Camera \"Cam\"\n    {\n"
                                "        def NatronLens \"lens\"\n        {\n"
                                "            uniform token model = \"nuke\"\n"
                                "            float parameters:k1 = -0.05\n"
                                "        }\n"
                                "    }\n}\n";

const char* const kAnimatedLens = "#usda 1.0\n"
                                  "def Xform \"World\"\n{\n"
                                  "    def Camera \"Cam\"\n    {\n"
                                  "        def NatronLens \"lens\"\n        {\n"
                                  "            uniform token model = \"nuke\"\n"
                                  "            float parameters:k1.timeSamples = { 1: -0.05, 2: -0.1 }\n"
                                  "        }\n"
                                  "    }\n}\n";

const char* const kBareCamera = "#usda 1.0\n"
                                "def Xform \"World\"\n{\n"
                                "    def Camera \"Cam\"\n    {\n"
                                "        float focalLength = 50\n"
                                "        float horizontalAperture = 36\n"
                                "        float verticalAperture = 27\n"
                                "    }\n}\n";

const char* const kUnknownModelLens = "#usda 1.0\n"
                                      "def Xform \"World\"\n{\n"
                                      "    def Camera \"Cam\"\n    {\n"
                                      "        def NatronLens \"lens\"\n        {\n"
                                      "            uniform token model = \"notAModel\"\n"
                                      "        }\n"
                                      "    }\n}\n";

const char* const kDanglingLens = "#usda 1.0\n"
                                  "def Xform \"World\"\n{\n"
                                  "    def Camera \"Cam\"\n    {\n"
                                  "        rel natron:lenses = </World/Cam/gone>\n"
                                  "    }\n}\n";

bool
renderRGBA(const NodePtr& node,
           double time,
           const RectI& window,
           RenderedPlane* plane,
           bool byPassCache = true)
{
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    const bool ok = renderNodePlanesDirect(node, time, ViewIdx(0), 0, window, layers, &planes, &error, byPassCache);
    EXPECT_TRUE(ok) << node->getScriptName() << ": " << error;
    if (!ok || (planes.size() != 1)) {
        return false;
    }
    *plane = planes[0];

    return true;
}

// Writes plane, whose rows run bottom-up, as a float EXR over its window.
bool
writeMap(const std::string& path,
         const RenderedPlane& plane)
{
    const int width = plane.window.width();
    const int height = plane.window.height();

    return LensMapTest::writeExr(path, width, height, RectI(0, 0, width, height), plane.pixels);
}

// The pixels of plane at least border pixels from its edges.
std::vector<float>
innerPixels(const RenderedPlane& plane,
            int border)
{
    const int width = plane.window.width();
    const int height = plane.window.height();
    std::vector<float> interior;
    for (int y = border; y < height - border; ++y) {
        const std::vector<float>::const_iterator row = plane.pixels.begin() + (std::ptrdiff_t)y * width * 4;
        interior.insert(interior.end(), row + (std::ptrdiff_t)border * 4, row + (std::ptrdiff_t)(width - border) * 4);
    }

    return interior;
}

// The pixels of plane without its outermost ones.
std::vector<float>
interiorPixels(const RenderedPlane& plane)
{
    return innerPixels(plane, 1);
}

// How far the STMap in plane is from LensMapTest::scaled() at worst, border pixels from its edges;
// a pixel outside the lens is infinitely far.
double
worstPositionError(const RenderedPlane& plane,
                   int border,
                   double scale)
{
    const RectI& window = plane.window;
    double worst = 0.;
    for (int y = window.y1 + border; y < window.y2 - border; ++y) {
        for (int x = window.x1 + border; x < window.x2 - border; ++x) {
            const float* pixel = &plane.pixels[((std::size_t)(y - window.y1) * window.width() + (x - window.x1)) * 4];
            if (pixel[3] != 1.f) {
                return std::numeric_limits<double>::infinity();
            }
            worst = std::max(worst, std::abs(pixel[0] - LensMapTest::scaled((x + 0.5) / kParitySourceWidth, scale)));
            worst = std::max(worst, std::abs(pixel[1] - LensMapTest::scaled((y + 0.5) / kParitySourceHeight, scale)));
        }
    }

    return worst;
}

// A camera whose lens has the maps attributes declare, and no model.
std::string
mapScene(const std::string& attributes)
{
    return "#usda 1.0\n"
           "def Xform \"World\"\n{\n"
           "    def Camera \"Cam\"\n    {\n"
           "        def NatronLens \"lens\"\n        {\n"
        + attributes + "        }\n"
                       "    }\n}\n";
}

bool
hasWarning(const NodePtr& node)
{
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);

    return !message.isEmpty() && (type == (int)eMessageTypeWarning);
}

double
knobValue(const NodePtr& node,
          const char* name)
{
    KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
    EXPECT_TRUE(knob != nullptr) << name;

    return knob ? knob->getValue() : 0.;
}

bool
knobEnabled(const NodePtr& node,
            const char* name)
{
    KnobIPtr knob = node->getKnobByName(name);
    EXPECT_TRUE(knob != nullptr) << name;

    return knob && knob->isEnabled(0);
}
} // namespace

class NativeLensDistortionSceneTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ASSERT_TRUE(_dir.isValid());
        ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "nativeLensDistortionScene64x48", 1.));
    }

    NodePtr makeSource()
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
        EXPECT_TRUE(bool(source));

        return source;
    }

    NodePtr makeReader(const char* text)
    {
        const std::string path = (_dir.path() + QString::fromUtf8("/scene") + QString::number(_files++) + QString::fromUtf8(".usda")).toStdString();
        {
            std::ofstream out(path.c_str());
            out << text;
        }
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(reader));
        if (!reader) {
            return reader;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        EXPECT_TRUE(file != nullptr);
        if (file) {
            file->setValue(path);
        }

        return reader;
    }

    NodePtr makeLensDistortion(const NodePtr& source)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_LENSDISTORTION), PLUGIN_MAJOR_NATRON_LENSDISTORTION);
        EXPECT_TRUE(bool(node));
        if (node && source) {
            connectNodes(source, node, kLensDistortionInputSource, true);
        }

        return node;
    }

    // A LensDistortion on source reading its model from the camera of the scene in text.
    NodePtr makeSceneNode(const NodePtr& source,
                          const char* text)
    {
        NodePtr node = makeLensDistortion(source);
        NodePtr reader = makeReader(text);
        if (!node || !reader) {
            return NodePtr();
        }
        connectNodes(reader, node, kLensDistortionInputScene, true);
        EXPECT_TRUE(setKnobValue(node, kLensDistortionParamModelSource, std::string(kLensDistortionModelSourceScene)));
        EXPECT_TRUE(setKnobValue(node, kLensDistortionParamCameraPath, std::string("/World/Cam")));

        return node;
    }

    NodePtr makeKnobsNode(const NodePtr& source,
                          double k1)
    {
        NodePtr node = makeLensDistortion(source);
        if (node) {
            EXPECT_TRUE(setKnobValue(node, kLensDistortionParamModel, std::string(kLensDistortionModelNuke)));
            EXPECT_TRUE(setKnobValues(node, kLensDistortionParamK1, { k1 }));
        }

        return node;
    }

    // Refreshes node's menus and shown values as the queued refresh does, at the current time.
    void refresh(const NodePtr& node)
    {
        LensDistortion* effect = dynamic_cast<LensDistortion*>(node->getEffectInstance().get());
        ASSERT_TRUE(effect != nullptr);
        const std::shared_ptr<SceneMenuJob> job = effect->refreshScene();
        ASSERT_TRUE(job != nullptr);
        job->wait();
        ASSERT_TRUE(effect->applyScene(job));
    }

    void expectPassesThrough(const NodePtr& source,
                             const NodePtr& node)
    {
        const RectI window = paritySourceWindow(source, kTime, 0);
        RenderedPlane expected;
        RenderedPlane actual;
        ASSERT_TRUE(renderRGBA(source, kTime, window, &expected));
        ASSERT_TRUE(renderRGBA(node, kTime, window, &actual));
        EXPECT_TRUE(expected.pixels == actual.pixels);
        EXPECT_TRUE(hasWarning(node));
    }

    QTemporaryDir _dir;
    int _files = 0;
};

TEST_F(NativeLensDistortionSceneTest, SceneLensMatchesTheKnobsOnTheCpu)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    NodePtr scene = makeSceneNode(source, kStaticLens);
    NodePtr knobs = makeKnobsNode(source, kSceneK1);
    ASSERT_TRUE(scene && knobs);

    const RectI window = paritySourceWindow(source, kTime, 0);
    RenderedPlane fromScene;
    RenderedPlane fromKnobs;
    ASSERT_TRUE(renderRGBA(scene, kTime, window, &fromScene));
    ASSERT_TRUE(renderRGBA(knobs, kTime, window, &fromKnobs));
    ASSERT_EQ(fromKnobs.pixels.size(), fromScene.pixels.size());
    EXPECT_TRUE(fromKnobs.pixels == fromScene.pixels);

    RenderedPlane plain;
    ASSERT_TRUE(renderRGBA(source, kTime, window, &plain));
    EXPECT_FALSE(plain.pixels == fromScene.pixels);
    EXPECT_FALSE(hasWarning(scene));
}

TEST_F(NativeLensDistortionSceneTest, SceneLensMatchesTheKnobsOnTheGpu)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    NodePtr scene = makeSceneNode(source, kStaticLens);
    NodePtr knobs = makeKnobsNode(source, kSceneK1);
    ASSERT_TRUE(scene && knobs);

    const RectI window = paritySourceWindow(source, kTime, 0);
    const EndToEndResult fromScene = renderEndToEnd(std::vector<NodePtr>({ scene }), scene, window, kTime);
    if (fromScene.skipped) {
        return;
    }
    const EndToEndResult fromKnobs = renderEndToEnd(std::vector<NodePtr>({ knobs }), knobs, window, kTime);
    if (fromKnobs.skipped) {
        return;
    }
    ASSERT_TRUE(fromScene.ok) << fromScene.error;
    ASSERT_TRUE(fromKnobs.ok) << fromKnobs.error;
    EXPECT_TRUE(fromScene.ranInRegion(scene));
    ASSERT_EQ(fromKnobs.gpu.size(), fromScene.gpu.size());
    EXPECT_TRUE(fromKnobs.gpu == fromScene.gpu);
}

TEST_F(NativeLensDistortionSceneTest, AnimatedSceneLensChangesTheOutputBetweenFrames)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    NodePtr scene = makeSceneNode(source, kAnimatedLens);
    NodePtr knobs = makeKnobsNode(source, kSceneK1AtFrame2);
    ASSERT_TRUE(scene && knobs);

    const RectI window = paritySourceWindow(source, kTime, 0);
    RenderedPlane frame1;
    RenderedPlane frame2;
    RenderedPlane expected2;
    ASSERT_TRUE(renderRGBA(scene, 1., window, &frame1));
    ASSERT_TRUE(renderRGBA(scene, 2., window, &frame2));
    ASSERT_TRUE(renderRGBA(knobs, 2., window, &expected2));
    EXPECT_FALSE(frame1.pixels == frame2.pixels);
    EXPECT_TRUE(expected2.pixels == frame2.pixels);
}

TEST_F(NativeLensDistortionSceneTest, NoneLensPassesThroughAndWarns)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    NodePtr scene = makeSceneNode(source, kStaticLens);
    ASSERT_TRUE(bool(scene));
    ASSERT_TRUE(setKnobValue(scene, kLensDistortionParamLens, SceneLensSource::noneLensId()));

    expectPassesThrough(source, scene);
}

TEST_F(NativeLensDistortionSceneTest, DanglingLensPassesThroughAndWarns)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    NodePtr scene = makeSceneNode(source, kDanglingLens);
    ASSERT_TRUE(bool(scene));

    expectPassesThrough(source, scene);
}

TEST_F(NativeLensDistortionSceneTest, NoCameraPassesThroughAndWarns)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    NodePtr scene = makeSceneNode(source, kStaticLens);
    ASSERT_TRUE(bool(scene));
    ASSERT_TRUE(setKnobValue(scene, kLensDistortionParamCameraPath, std::string("/World/NoSuchCamera")));

    expectPassesThrough(source, scene);
}

TEST_F(NativeLensDistortionSceneTest, KnobsShowTheSceneLensReadOnly)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    NodePtr scene = makeSceneNode(source, kAnimatedLens);
    ASSERT_TRUE(bool(scene));
    ASSERT_TRUE(setKnobValue(scene, kLensDistortionParamModel, std::string(kLensDistortionModelPFBarrel)));

    getApp()->getTimeLine()->seekFrame(1, false, NULL, eTimelineChangeReasonOtherSeek);
    refresh(scene);
    KnobChoicePtr model = std::dynamic_pointer_cast<KnobChoice>(scene->getKnobByName(kLensDistortionParamModel));
    ASSERT_TRUE(model != nullptr);
    EXPECT_EQ(std::string(kLensDistortionModelNuke), model->getActiveEntry().id);
    EXPECT_EQ(kSceneK1, knobValue(scene, kLensDistortionParamK1));
    EXPECT_FALSE(knobEnabled(scene, kLensDistortionParamK1));
    EXPECT_FALSE(knobEnabled(scene, kLensDistortionParamModel));

    getApp()->getTimeLine()->seekFrame(2, false, NULL, eTimelineChangeReasonOtherSeek);
    refresh(scene);
    EXPECT_EQ(kSceneK1AtFrame2, knobValue(scene, kLensDistortionParamK1));

    ASSERT_TRUE(setKnobValue(scene, kLensDistortionParamModelSource, std::string(kLensDistortionModelSourceKnobs)));
    EXPECT_TRUE(knobEnabled(scene, kLensDistortionParamK1));
    EXPECT_TRUE(knobEnabled(scene, kLensDistortionParamModel));
    EXPECT_EQ(kSceneK1AtFrame2, knobValue(scene, kLensDistortionParamK1));
    EXPECT_EQ(std::string(kLensDistortionModelNuke), model->getActiveEntry().id);

    getApp()->getTimeLine()->seekFrame(1, false, NULL, eTimelineChangeReasonOtherSeek);
}

// The maps of a lens without a model, written from what the STMap output of the same lens as a
// model holds, against STMap reading that output.
class NativeLensDistortionSceneMapTest
    : public NativeLensDistortionSceneTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneLensMaps::clearCache();
        NativeLensDistortionSceneTest::TearDown();
    }

    std::string mapPath()
    {
        return (_dir.path() + QString::fromUtf8("/map") + QString::number(_files++) + QString::fromUtf8(".exr")).toStdString();
    }

    // map renders direction's STMap, and lens warps source through the same map from a file.
    void makeMapped(const char* direction,
                    NodePtr* source,
                    NodePtr* map,
                    NodePtr* lens)
    {
        *source = makeSource();
        ASSERT_TRUE(bool(*source));
        *map = makeSceneNode(*source, kStaticLens);
        ASSERT_TRUE(bool(*map));
        ASSERT_TRUE(setKnobValue(*map, kLensDistortionParamDirection, std::string(direction)));
        ASSERT_TRUE(setKnobValue(*map, kLensDistortionParamOutputMode, std::string(kLensDistortionOutputSTMap)));
        RenderedPlane plane;
        ASSERT_TRUE(renderRGBA(*map, kTime, paritySourceWindow(*source, kTime, 0), &plane));
        const std::string path = (_dir.path() + QString::fromUtf8("/map") + QString::number(_files++) + QString::fromUtf8(".exr")).toStdString();
        ASSERT_TRUE(writeMap(path, plane)) << path;

        // Distort reads where the lens undistorts, which is what the redistort map holds.
        const bool distort = std::string(direction) == kLensDistortionDirectionDistort;
        *lens = makeSceneNode(*source, mapScene(std::string("            asset ") + (distort ? "redistortMap" : "undistortMap") + " = @" + path + "@\n").c_str());
        ASSERT_TRUE(bool(*lens));
        ASSERT_TRUE(setKnobValue(*lens, kLensDistortionParamDirection, std::string(direction)));
        ASSERT_TRUE(setKnobValues(*lens, kResamplerParamFilterType, { (double)Resampler::eFilterCubic }));
    }
};

TEST_F(NativeLensDistortionSceneMapTest, AMapOnlyLensWarpsAsSTMap)
{
    const char* const directions[2] = { kLensDistortionDirectionDistort, kLensDistortionDirectionUndistort };
    for (const char* direction : directions) {
        SCOPED_TRACE(direction);
        NodePtr source;
        NodePtr map;
        NodePtr lens;
        makeMapped(direction, &source, &map, &lens);
        if (HasFatalFailure()) {
            return;
        }
        NodePtr stmap = createNode(QString::fromUtf8(PLUGINID_NATRON_STMAP), PLUGIN_MAJOR_NATRON_STMAP);
        ASSERT_TRUE(bool(stmap));
        connectNodes(map, stmap, kSTMapInputUV, true);
        connectNodes(source, stmap, kSTMapInputSource, true);
        ASSERT_TRUE(setKnobValues(stmap, kResamplerParamFilterType, { (double)Resampler::eFilterCubic }));
        // STMap's default Clamp also moves positions within half a pixel inside the Source's border,
        // which the lens does not. Repeat leaves every position inside the Source as it is.
        ASSERT_TRUE(setKnobValue(stmap, kSTMapParamWrapU, std::string(kSTMapWrapRepeat)));
        ASSERT_TRUE(setKnobValue(stmap, kSTMapParamWrapV, std::string(kSTMapWrapRepeat)));

        const RectI window = paritySourceWindow(source, kTime, 0);
        RenderedPlane plain;
        RenderedPlane expected;
        RenderedPlane actual;
        ASSERT_TRUE(renderRGBA(source, kTime, window, &plain));
        ASSERT_TRUE(renderRGBA(stmap, kTime, window, &expected));
        ASSERT_TRUE(renderRGBA(lens, kTime, window, &actual));
        EXPECT_FALSE(hasWarning(lens));
        ASSERT_EQ(expected.pixels.size(), actual.pixels.size());
        EXPECT_FALSE(plain.pixels == actual.pixels);
        // The filter's footprint comes from neighbouring map pixels, and past the map's border STMap
        // reads 0 where the lens keeps the nearest texel.
        const ImageDiff diff = compareImages(interiorPixels(expected), interiorPixels(actual), ParityTolerance::resampling());
        EXPECT_GT(diff.compared, 0u);
        EXPECT_EQ(0u, diff.mismatches) << "worst " << diff.worstAbsolute << ", first at float " << diff.firstMismatchIndex;
    }
}

TEST_F(NativeLensDistortionSceneMapTest, AMapOnlyLensOutputsItsMap)
{
    NodePtr source;
    NodePtr map;
    NodePtr lens;
    makeMapped(kLensDistortionDirectionUndistort, &source, &map, &lens);
    if (HasFatalFailure()) {
        return;
    }
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamOutputMode, std::string(kLensDistortionOutputSTMap)));
    const RectI window = paritySourceWindow(source, kTime, 0);
    RenderedPlane expected;
    RenderedPlane actual;
    ASSERT_TRUE(renderRGBA(map, kTime, window, &expected));
    ASSERT_TRUE(renderRGBA(lens, kTime, window, &actual));
    ASSERT_EQ(expected.pixels.size(), actual.pixels.size());
    int inside = 0;
    for (std::size_t i = 0; i + 3 < expected.pixels.size(); i += 4) {
        ASSERT_EQ(expected.pixels[i + 3], actual.pixels[i + 3]) << "pixel " << i / 4;
        if (expected.pixels[i + 3] > 0.f) {
            ++inside;
            ASSERT_NEAR(expected.pixels[i], actual.pixels[i], 1e-6) << "pixel " << i / 4;
            ASSERT_NEAR(expected.pixels[i + 1], actual.pixels[i + 1], 1e-6) << "pixel " << i / 4;
        }
    }
    EXPECT_GT(inside, 0);
}

TEST_F(NativeLensDistortionSceneMapTest, AMapOnlyLensRendersAlikeOnTheGpu)
{
    const char* const directions[2] = { kLensDistortionDirectionDistort, kLensDistortionDirectionUndistort };
    for (const char* direction : directions) {
        SCOPED_TRACE(direction);
        NodePtr source;
        NodePtr map;
        NodePtr lens;
        makeMapped(direction, &source, &map, &lens);
        if (HasFatalFailure()) {
            return;
        }
        const EndToEndResult result = renderEndToEnd(std::vector<NodePtr>({ lens }), lens, paritySourceWindow(source, kTime, 0), kTime);
        if (result.skipped) {
            return;
        }
        ASSERT_TRUE(result.ok) << result.error;
        EXPECT_TRUE(result.ranInRegion(lens));
        ASSERT_EQ(result.cpu.size(), result.gpu.size());
        const ImageDiff diff = compareImages(result.cpu, result.gpu, ParityTolerance::resampling());
        EXPECT_GT(diff.compared, 0u);
        EXPECT_EQ(0u, diff.mismatches) << "worst " << diff.worstAbsolute << ", first at float " << diff.firstMismatchIndex;
    }
}

TEST_F(NativeLensDistortionSceneMapTest, AMissingMapFileIsAnError)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    const std::string path = (_dir.path() + QString::fromUtf8("/missing.exr")).toStdString();
    NodePtr lens = makeSceneNode(source, mapScene("            asset redistortMap = @" + path + "@\n").c_str());
    ASSERT_TRUE(bool(lens));

    const std::list<ImageLayerDesc> layers(1, ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    EXPECT_FALSE(renderNodePlanesDirect(lens, kTime, ViewIdx(0), 0, paritySourceWindow(source, kTime, 0), layers, &planes, &error));
    QString message;
    int type = 0;
    lens->getPersistentMessage(&message, &type, false);
    EXPECT_FALSE(message.isEmpty());
    EXPECT_EQ((int)eMessageTypeError, type);
}

// A map of another resolution than the plate's is the same lens: here one scaling the plate, whose
// positions are known in closed form.
TEST_F(NativeLensDistortionSceneMapTest, AMapOfAnotherResolutionWarpsAlike)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    const RectI window = paritySourceWindow(source, kTime, 0);
    const double scale = 0.5;
    const int sizes[3][2] = { { kParitySourceWidth, kParitySourceHeight }, { 160, 120 }, { 32, 24 } };
    std::vector<float> atPlateResolution;
    for (const int (&size)[2] : sizes) {
        SCOPED_TRACE(size[0]);
        const std::string path = mapPath();
        ASSERT_TRUE(LensMapTest::writeScalingMap(path, size[0], size[1], scale)) << path;
        NodePtr lens = makeSceneNode(source, mapScene("            asset undistortMap = @" + path + "@\n").c_str());
        ASSERT_TRUE(bool(lens));
        ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamDirection, std::string(kLensDistortionDirectionUndistort)));
        ASSERT_TRUE(setKnobValues(lens, kResamplerParamFilterType, { (double)Resampler::eFilterCubic }));

        // Compared within the outermost pixels, where a coarse map keeps its edge texels' positions.
        RenderedPlane image;
        ASSERT_TRUE(renderRGBA(lens, kTime, window, &image));
        EXPECT_FALSE(hasWarning(lens));
        if (atPlateResolution.empty()) {
            atPlateResolution = innerPixels(image, 3);
        } else {
            const ImageDiff diff = compareImages(atPlateResolution, innerPixels(image, 3), ParityTolerance::resampling());
            EXPECT_GT(diff.compared, 0u);
            EXPECT_EQ(0u, diff.mismatches) << "worst " << diff.worstAbsolute << ", first at float " << diff.firstMismatchIndex;
        }

        ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamOutputMode, std::string(kLensDistortionOutputSTMap)));
        RenderedPlane positions;
        ASSERT_TRUE(renderRGBA(lens, kTime, window, &positions));
        EXPECT_LE(worstPositionError(positions, 1, scale), 1e-5);
    }
}

// A square map over the 4:3 plate spans the plate's width as the model does, and is not squashed.
TEST_F(NativeLensDistortionSceneMapTest, AMapOfAnotherAspectWarpsAsItsModel)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    const RectI window = paritySourceWindow(source, kTime, 0);
    const double k1 = -0.2;
    const std::string path = mapPath();
    ASSERT_TRUE(LensMapTest::writeRadialMap(path, 256, 256, 1., k1)) << path;
    NodePtr lens = makeSceneNode(source, mapScene("            asset undistortMap = @" + path + "@\n").c_str());
    ASSERT_TRUE(bool(lens));
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamDirection, std::string(kLensDistortionDirectionUndistort)));
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamOutputMode, std::string(kLensDistortionOutputSTMap)));
    RenderedPlane positions;
    ASSERT_TRUE(renderRGBA(lens, kTime, window, &positions));

    const LensModels::Model model = LensMapTest::radialModel(kParitySourceWidth, kParitySourceHeight, 1., k1);
    double worst = 0.;
    for (int y = 0; y < kParitySourceHeight; ++y) {
        for (int x = 0; x < kParitySourceWidth; ++x) {
            LensModels::Sample expected;
            ASSERT_TRUE(model.map(LensModels::eDirectionDistort, x + 0.5, y + 0.5, &expected));
            const std::size_t i = ((std::size_t)(y - window.y1) * window.width() + (x - window.x1)) * 4;
            worst = std::max(worst, std::abs(positions.pixels[i] - expected.x / kParitySourceWidth));
            worst = std::max(worst, std::abs(positions.pixels[i + 1] - expected.y / kParitySourceHeight));
        }
    }
    // The map's texels are a quarter of a pixel, between which it is linear.
    EXPECT_LE(worst, 1e-4);
}

TEST_F(NativeLensDistortionSceneMapTest, AnOverscanMapIsUsedOutsideItsFormat)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    const double scale = 0.5;
    const std::string path = mapPath();
    ASSERT_TRUE(LensMapTest::writeScalingMap(path, kParitySourceWidth, kParitySourceHeight, RectI(-16, -12, kParitySourceWidth + 16, kParitySourceHeight + 12), scale)) << path;
    NodePtr lens = makeSceneNode(source, mapScene("            asset undistortMap = @" + path + "@\n").c_str());
    ASSERT_TRUE(bool(lens));
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamDirection, std::string(kLensDistortionDirectionUndistort)));
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamOutputMode, std::string(kLensDistortionOutputSTMap)));
    // Percent of the format, half on each side: 8 x 6 pixels, within the map's.
    ASSERT_TRUE(setKnobValues(lens, kLensDistortionParamOverscan, { 25. }));

    RenderedPlane positions;
    ASSERT_TRUE(renderRGBA(lens, kTime, RectI(-8, -6, kParitySourceWidth + 8, kParitySourceHeight + 6), &positions));
    EXPECT_FALSE(hasWarning(lens));
    EXPECT_LE(worstPositionError(positions, 0, scale), 1e-5);
}

// The redistort map halves the plate, so its inverse has positions over the middle half alone, and
// the pixels at the edge of that half read it beside texels without one.
TEST_F(NativeLensDistortionSceneMapTest, ALensWithOnlyARedistortMapIsExactToTheEdgeOfItsInverse)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    const RectI window = paritySourceWindow(source, kTime, 0);
    for (int factor = 2; factor <= 4; factor += 2) {
        SCOPED_TRACE(factor);
        const std::string path = mapPath();
        ASSERT_TRUE(LensMapTest::writeScalingMap(path, factor * kParitySourceWidth, factor * kParitySourceHeight, 0.5)) << path;
        NodePtr lens = makeSceneNode(source, mapScene("            asset redistortMap = @" + path + "@\n").c_str());
        ASSERT_TRUE(bool(lens));
        ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamDirection, std::string(kLensDistortionDirectionUndistort)));
        ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamOutputMode, std::string(kLensDistortionOutputSTMap)));
        RenderedPlane positions;
        ASSERT_TRUE(renderRGBA(lens, kTime, window, &positions));
        EXPECT_FALSE(hasWarning(lens));

        int wrongAlpha = 0;
        double worst = 0.;
        for (int y = 0; y < kParitySourceHeight; ++y) {
            for (int x = 0; x < kParitySourceWidth; ++x) {
                const bool inside = (x >= kParitySourceWidth / 4) && (x < 3 * kParitySourceWidth / 4) && (y >= kParitySourceHeight / 4) && (y < 3 * kParitySourceHeight / 4);
                const float* pixel = &positions.pixels[((std::size_t)(y - window.y1) * window.width() + (x - window.x1)) * 4];
                wrongAlpha += (pixel[3] != (inside ? 1.f : 0.f)) ? 1 : 0;
                if (inside) {
                    worst = std::max(worst, std::abs(pixel[0] - LensMapTest::scaled((x + 0.5) / kParitySourceWidth, 2.)));
                    worst = std::max(worst, std::abs(pixel[1] - LensMapTest::scaled((y + 0.5) / kParitySourceHeight, 2.)));
                }
            }
        }
        EXPECT_EQ(0, wrongAlpha);
        EXPECT_LE(worst, 1e-4);
    }
}

TEST_F(NativeLensDistortionSceneMapTest, ALiveMapWarpsAsItsFileDoes)
{
    NodePtr source;
    NodePtr map;
    NodePtr fromFile;
    makeMapped(kLensDistortionDirectionUndistort, &source, &map, &fromFile);
    if (HasFatalFailure()) {
        return;
    }
    NodePtr reader = makeReader(kBareCamera);
    NodePtr sceneLens = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLENSDISTORTION));
    NodePtr live = makeLensDistortion(source);
    ASSERT_TRUE(reader && sceneLens && live);
    connectNodes(reader, sceneLens, kUSDLensDistortionInputScene, true);
    connectNodes(map, sceneLens, kUSDLensDistortionInputUndistortMap, true);
    ASSERT_TRUE(setKnobValue(sceneLens, kUSDLensDistortionParamPrimPattern, std::string("/World/Cam")));
    ASSERT_TRUE(setKnobValue(sceneLens, kUSDLensDistortionParamAddToLenses, std::string("append")));
    ASSERT_TRUE(setKnobValue(sceneLens, "model", std::string("none")));
    connectNodes(sceneLens, live, kLensDistortionInputScene, true);
    ASSERT_TRUE(setKnobValue(live, kLensDistortionParamModelSource, std::string(kLensDistortionModelSourceScene)));
    ASSERT_TRUE(setKnobValue(live, kLensDistortionParamCameraPath, std::string("/World/Cam")));
    ASSERT_TRUE(setKnobValue(live, kLensDistortionParamDirection, std::string(kLensDistortionDirectionUndistort)));
    ASSERT_TRUE(setKnobValues(live, kResamplerParamFilterType, { (double)Resampler::eFilterCubic }));

    const RectI window = paritySourceWindow(source, kTime, 0);
    RenderedPlane plain;
    RenderedPlane expected;
    RenderedPlane actual;
    ASSERT_TRUE(renderRGBA(source, kTime, window, &plain));
    ASSERT_TRUE(renderRGBA(fromFile, kTime, window, &expected));
    // A live map is only ever rendered on a render thread, and clearing the caches purges every
    // node, which only the main thread may do.
    bool rendered = false;
    appPTR->clearAllCaches();
    std::thread renderThread([&]() { rendered = renderRGBA(live, kTime, window, &actual, false); });
    renderThread.join();
    appPTR->clearAllCaches();
    ASSERT_TRUE(rendered);
    EXPECT_FALSE(hasWarning(live));
    EXPECT_FALSE(plain.pixels == actual.pixels);
    // The file stops at the plate's border, past which the live map may go on.
    const ImageDiff diff = compareImages(interiorPixels(expected), interiorPixels(actual), ParityTolerance::resampling());
    EXPECT_GT(diff.compared, 0u);
    EXPECT_EQ(0u, diff.mismatches) << "worst " << diff.worstAbsolute << ", first at float " << diff.firstMismatchIndex;
}

TEST_F(NativeLensDistortionSceneMapTest, ALensWithAModelAndMapsUsesTheModel)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    const std::string path = mapPath();
    ASSERT_TRUE(LensMapTest::writeScalingMap(path, kParitySourceWidth, kParitySourceHeight, 0.5)) << path;
    const std::string model = "            uniform token model = \"nuke\"\n"
                              "            float parameters:k1 = -0.05\n";
    const std::string maps = "            asset undistortMap = @" + path + "@\n            asset redistortMap = @" + path + "@\n";
    const RectI window = paritySourceWindow(source, kTime, 0);
    const char* const directions[2] = { kLensDistortionDirectionDistort, kLensDistortionDirectionUndistort };
    for (const char* direction : directions) {
        SCOPED_TRACE(direction);
        const std::string scenes[3] = { mapScene(model), mapScene(model + maps), mapScene(maps) };
        RenderedPlane planes[3];
        for (int i = 0; i < 3; ++i) {
            NodePtr lens = makeSceneNode(source, scenes[i].c_str());
            ASSERT_TRUE(bool(lens));
            ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamDirection, std::string(direction)));
            ASSERT_TRUE(renderRGBA(lens, kTime, window, &planes[i])) << i;
            EXPECT_FALSE(hasWarning(lens)) << i;
        }
        EXPECT_TRUE(planes[0].pixels == planes[1].pixels);
        EXPECT_FALSE(planes[2].pixels == planes[1].pixels);
    }
}

TEST_F(NativeLensDistortionSceneMapTest, AnAbortedMapLoadLeavesNoMessageAndTheNextRenderLoadsIt)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    // Large enough to be read in several bands.
    const std::string path = mapPath();
    ASSERT_TRUE(LensMapTest::writeScalingMap(path, 1024, 768, 0.5)) << path;
    NodePtr lens = makeSceneNode(source, mapScene("            asset undistortMap = @" + path + "@\n").c_str());
    ASSERT_TRUE(bool(lens));
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamDirection, std::string(kLensDistortionDirectionUndistort)));
    SceneLensMaps::Request request;
    request.undistortMap = path;
    const RectI window = paritySourceWindow(source, kTime, 0);
    {
        const LensMapTest::AbortInMapRead abort;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, LensMapTest::renderAbortable(lens, kTime, window, abort.abortInfo()));
        EXPECT_TRUE(abort.reached());
    }
    EXPECT_TRUE(SceneLensMaps::findLoaded(request, SceneLensMaps::eDirectionUndistort) == nullptr);
    QString message;
    int type = 0;
    lens->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.isEmpty()) << message.toStdString();

    RenderedPlane plain;
    RenderedPlane warped;
    ASSERT_TRUE(renderRGBA(source, kTime, window, &plain));
    ASSERT_TRUE(renderRGBA(lens, kTime, window, &warped));
    EXPECT_FALSE(plain.pixels == warped.pixels);
    EXPECT_FALSE(SceneLensMaps::findLoaded(request, SceneLensMaps::eDirectionUndistort) == nullptr);
}

namespace {
Point
overlayPoint(double x,
             double y)
{
    Point p;
    p.x = x;
    p.y = y;

    return p;
}

// The maps of node's Source input at kTime, prepared as the overlay does.
OverlayPointMap::PreparedLegConstPtr
overlayLeg(const NodePtr& node)
{
    return node->getEffectInstance()->prepareOverlayMap_public(kTime, ViewIdx(0), kLensDistortionInputSource);
}

const OverlayPointMap::Direction kOverlayDirections[2] = { OverlayPointMap::eDirectionForward, OverlayPointMap::eDirectionInverse };
} // namespace

class NativeLensDistortionSceneChainTest
    : public NativeLensDistortionSceneTest {
protected:
    NodePtr makeTranslate(const NodePtr& input,
                          double dx,
                          double dy)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_TRANSFORM), PLUGIN_MAJOR_NATRON_TRANSFORM);
        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        if (input) {
            connectNodes(input, node, 0, true);
        }
        EXPECT_TRUE(setKnobValues(node, kTransformNodeParamTranslate, { dx, dy }));
        EXPECT_TRUE(setKnobValue(node, kResamplerParamFilterType, std::string("bilinear")));
        EXPECT_TRUE(setKnobValues(node, kResamplerParamFilterClamp, { 0. }));

        return node;
    }

    void setLens(const NodePtr& lens,
                 const char* direction)
    {
        EXPECT_TRUE(setKnobValue(lens, kLensDistortionParamDirection, std::string(direction)));
        EXPECT_TRUE(setKnobValue(lens, kResamplerParamFilterType, std::string("bilinear")));
    }

    // A scene lens on source that resolves to no model: 0 the None lens, 1 a camera that is not
    // in the scene, 2 a lens relationship that leads nowhere.
    NodePtr makePassThrough(const NodePtr& source,
                            int kind)
    {
        NodePtr node = makeSceneNode(source, (kind == 2) ? kDanglingLens : kStaticLens);
        if (!node) {
            return node;
        }
        if (kind == 0) {
            EXPECT_TRUE(setKnobValue(node, kLensDistortionParamLens, SceneLensSource::noneLensId()));
        } else if (kind == 1) {
            EXPECT_TRUE(setKnobValue(node, kLensDistortionParamCameraPath, std::string("/World/NoSuchCamera")));
        }

        return node;
    }

    void expectLegsAgree(const NodePtr& scene,
                         const NodePtr& knobs)
    {
        const OverlayPointMap::PreparedLegConstPtr fromScene = overlayLeg(scene);
        const OverlayPointMap::PreparedLegConstPtr fromKnobs = overlayLeg(knobs);
        ASSERT_TRUE(bool(fromScene));
        ASSERT_TRUE(bool(fromKnobs));
        int mapped = 0;
        for (OverlayPointMap::Direction direction : kOverlayDirections) {
            for (int y = 4; y < kParitySourceHeight; y += 8) {
                for (int x = 4; x < kParitySourceWidth; x += 8) {
                    const Point in = overlayPoint(x + 0.5, y + 0.5);
                    Point a = in;
                    Point b = in;
                    const OverlayPointMap::Result ra = fromScene->map(direction, in, &a);
                    const OverlayPointMap::Result rb = fromKnobs->map(direction, in, &b);
                    ASSERT_EQ(rb, ra) << x << ", " << y;
                    if (ra == OverlayPointMap::eMapped) {
                        ++mapped;
                        EXPECT_NEAR(b.x, a.x, 1e-6) << x << ", " << y;
                        EXPECT_NEAR(b.y, a.y, 1e-6) << x << ", " << y;
                    }
                }
            }
        }
        EXPECT_GT(mapped, 0);
    }

    void expectIdentityLeg(const NodePtr& node)
    {
        const OverlayPointMap::PreparedLegConstPtr leg = overlayLeg(node);
        ASSERT_TRUE(bool(leg));
        for (OverlayPointMap::Direction direction : kOverlayDirections) {
            const Point in = overlayPoint(20.5, 17.5);
            Point out = overlayPoint(-1., -1.);
            EXPECT_EQ(OverlayPointMap::eIdentity, leg->map(direction, in, &out));
        }
    }
};

TEST_F(NativeLensDistortionSceneChainTest, SceneLensMapsOverlayPointsAsTheKnobsDo)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    NodePtr scene = makeSceneNode(source, kStaticLens);
    NodePtr knobs = makeKnobsNode(source, kSceneK1);
    ASSERT_TRUE(scene && knobs);

    const char* const directions[2] = { kLensDistortionDirectionDistort, kLensDistortionDirectionUndistort };
    for (const char* direction : directions) {
        SCOPED_TRACE(direction);
        ASSERT_TRUE(setKnobValue(scene, kLensDistortionParamDirection, std::string(direction)));
        ASSERT_TRUE(setKnobValue(knobs, kLensDistortionParamDirection, std::string(direction)));
        expectLegsAgree(scene, knobs);
        if (HasFatalFailure()) {
            return;
        }
    }
}

TEST_F(NativeLensDistortionSceneChainTest, SceneLensConcatenatesAsTheKnobsDo)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    setParitySourceOrigin(source, 0, 0);
    NodePtr first = makeTranslate(source, 2.5, -1.5);
    ASSERT_TRUE(bool(first));
    NodePtr scene = makeSceneNode(first, kStaticLens);
    NodePtr knobs = makeKnobsNode(first, kSceneK1);
    ASSERT_TRUE(scene && knobs);
    NodePtr sceneConsumer = makeTranslate(scene, -1.25, 0.75);
    NodePtr knobsConsumer = makeTranslate(knobs, -1.25, 0.75);
    ASSERT_TRUE(sceneConsumer && knobsConsumer);

    const RectI window(0, 0, kParitySourceWidth, kParitySourceHeight);
    const RectI inside(8, 8, 56, 40);
    const char* const directions[2] = { kLensDistortionDirectionDistort, kLensDistortionDirectionUndistort };
    for (const char* direction : directions) {
        SCOPED_TRACE(direction);
        setLens(scene, direction);
        setLens(knobs, direction);

        std::optional<EdgeMode> edgeModes[2];
        const NodePtr consumers[2] = { sceneConsumer, knobsConsumer };
        for (int i = 0; i < 2; ++i) {
            InputMatrixMap transforms;
            consumers[i]->getEffectInstance()->tryConcatenateTransforms(kTime, false, ViewIdx(0), RenderScale::identity, &transforms);
            ASSERT_EQ(1u, transforms.count(0)) << i;
            const InputMatrix& im = transforms[0];
            ASSERT_TRUE(bool(im.warpChain)) << i;
            ASSERT_TRUE(bool(im.newInputEffect)) << i;
            EXPECT_EQ(source->getEffectInstance(), im.newInputEffect->getInput(im.newInputNbToFetchFrom)) << i;
            edgeModes[i] = consumers[i]->getEffectInstance()->getConcatenationEdgeMode(kTime, ViewIdx(0));
            ASSERT_TRUE(edgeModes[i].has_value()) << i;
        }

        const InverseWarpMapConstPtr sceneMap = WarpChainSampling::offeredMap(scene, kTime, WarpChainSampling::canonicalOf(window));
        const InverseWarpMapConstPtr knobsMap = WarpChainSampling::offeredMap(knobs, kTime, WarpChainSampling::canonicalOf(window));
        ASSERT_TRUE(bool(sceneMap));
        ASSERT_TRUE(bool(knobsMap));

        RenderedPlane image, fromScene, fromKnobs;
        ASSERT_TRUE(renderRGBA(source, kTime, window, &image));
        ASSERT_TRUE(renderRGBA(sceneConsumer, kTime, window, &fromScene));
        ASSERT_TRUE(renderRGBA(knobsConsumer, kTime, window, &fromKnobs));
        const RenderedPlane reference = WarpChainSampling::sampleThrough([&](std::size_t n, double* sx, double* sy, double* J) {
            for (std::size_t i = 0; i < n; ++i) {
                sx[i] += 1.25;
                sy[i] -= 0.75;
            }
            knobsMap->mapRow(n, sx, sy, J);
            for (std::size_t i = 0; i < n; ++i) {
                sx[i] -= 2.5;
                sy[i] += 1.5;
            } }, image, window, Resampler::eFilterBilinear, *edgeModes[1]);
        EXPECT_LE(WarpChainSampling::maxDiff(fromKnobs, reference, inside), 1e-4);
        EXPECT_LE(WarpChainSampling::maxDiff(fromScene, reference, inside), 1e-4);
        EXPECT_LE(WarpChainSampling::maxDiff(fromScene, fromKnobs, inside), 1e-4);
        EXPECT_GT(WarpChainSampling::maxDiff(image, reference, inside), 1e-3) << "the warps should move the Source";
    }
}

TEST_F(NativeLensDistortionSceneChainTest, PassThroughSceneLensMapsOverlayPointsAsIdentity)
{
    for (int kind = 0; kind < 3; ++kind) {
        SCOPED_TRACE(kind);
        NodePtr source = makeSource();
        ASSERT_TRUE(bool(source));
        NodePtr scene = makePassThrough(source, kind);
        ASSERT_TRUE(bool(scene));
        expectIdentityLeg(scene);
        if (HasFatalFailure()) {
            return;
        }
    }
}

TEST_F(NativeLensDistortionSceneChainTest, PassThroughSceneLensChainsAsTheSource)
{
    const RectI window(0, 0, kParitySourceWidth, kParitySourceHeight);
    const RectI inside(8, 8, 56, 40);
    for (int kind = 0; kind < 3; ++kind) {
        SCOPED_TRACE(kind);
        NodePtr source = makeSource();
        ASSERT_TRUE(bool(source));
        setParitySourceOrigin(source, 0, 0);
        NodePtr first = makeTranslate(source, 2.5, -1.5);
        NodePtr scene = makePassThrough(first, kind);
        ASSERT_TRUE(first && scene);
        NodePtr consumer = makeTranslate(scene, -1.25, 0.75);
        NodePtr direct = makeTranslate(source, 1.25, -0.75);
        ASSERT_TRUE(consumer && direct);

        int sourceNb = -1;
        EXPECT_FALSE(scene->getEffectInstance()->canOfferInverseWarp(kTime, ViewIdx(0), false, &sourceNb));

        RenderedPlane image, chained, expected;
        ASSERT_TRUE(renderRGBA(source, kTime, window, &image));
        ASSERT_TRUE(renderRGBA(consumer, kTime, window, &chained));
        ASSERT_TRUE(renderRGBA(direct, kTime, window, &expected));
        EXPECT_LE(WarpChainSampling::maxDiff(chained, expected, inside), 1e-4);
        EXPECT_GT(WarpChainSampling::maxDiff(image, expected, inside), 1e-3) << "the Transforms should move the Source";
    }
}

TEST_F(NativeLensDistortionSceneChainTest, UnresolvedSceneLensFailsInAChainAsUnchained)
{
    const RectI window(0, 0, kParitySourceWidth, kParitySourceHeight);
    const std::list<ImageLayerDesc> layers(1, ImageLayerDesc::getRGBAComponents());

    NodePtr unchainedSource = makeSource();
    ASSERT_TRUE(bool(unchainedSource));
    setParitySourceOrigin(unchainedSource, 0, 0);
    NodePtr unchainedFirst = makeTranslate(unchainedSource, 2.5, -1.5);
    NodePtr unchained = makeSceneNode(unchainedFirst, kUnknownModelLens);
    ASSERT_TRUE(unchainedFirst && unchained);

    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    setParitySourceOrigin(source, 0, 0);
    NodePtr first = makeTranslate(source, 2.5, -1.5);
    NodePtr scene = makeSceneNode(first, kUnknownModelLens);
    ASSERT_TRUE(first && scene);
    NodePtr consumer = makeTranslate(scene, -1.25, 0.75);
    ASSERT_TRUE(bool(consumer));

    std::vector<RenderedPlane> planes;
    std::string error;
    EXPECT_FALSE(renderNodePlanesDirect(unchained, kTime, ViewIdx(0), 0, window, layers, &planes, &error));
    QString unchainedMessage;
    int unchainedType = 0;
    unchained->getPersistentMessage(&unchainedMessage, &unchainedType, false);
    EXPECT_FALSE(unchainedMessage.isEmpty());
    EXPECT_EQ((int)eMessageTypeError, unchainedType);

    planes.clear();
    EXPECT_FALSE(renderNodePlanesDirect(consumer, kTime, ViewIdx(0), 0, window, layers, &planes, &error));
    QString chainedMessage;
    int chainedType = 0;
    scene->getPersistentMessage(&chainedMessage, &chainedType, false);
    EXPECT_EQ(unchainedMessage.toStdString(), chainedMessage.toStdString());
    EXPECT_EQ(unchainedType, chainedType);

    EXPECT_FALSE(bool(scene->getEffectInstance()->getInverseWarpMapFactory(kTime, ViewIdx(0), RenderScale::identity, false)));
    InputMatrixMap transforms;
    consumer->getEffectInstance()->tryConcatenateTransforms(kTime, false, ViewIdx(0), RenderScale::identity, &transforms);
    if (transforms.count(0) && transforms[0].newInputEffect) {
        EXPECT_FALSE(bool(transforms[0].warpChain));
        EXPECT_NE(first->getEffectInstance(), transforms[0].newInputEffect->getInput(transforms[0].newInputNbToFetchFrom));
    }
}

TEST_F(NativeLensDistortionSceneChainTest, ASceneLensChainBuildsItsMapOnTheModelItWasOfferedOn)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    NodePtr scene = makeSceneNode(source, kStaticLens);
    NodePtr knobs = makeKnobsNode(source, kSceneK1);
    ASSERT_TRUE(scene && knobs);
    setLens(scene, kLensDistortionDirectionDistort);
    setLens(knobs, kLensDistortionDirectionDistort);

    const RectD window = WarpChainSampling::canonicalOf(RectI(0, 0, kParitySourceWidth, kParitySourceHeight));
    const InverseWarpChain::MapFactory factory = scene->getEffectInstance()->getInverseWarpMapFactory(kTime, ViewIdx(0), RenderScale::identity, false);
    ASSERT_TRUE(bool(factory));
    const InverseWarpMapConstPtr resolved = WarpChainSampling::offeredMap(scene, kTime, window);
    ASSERT_TRUE(bool(resolved));
    std::vector<uint32_t> resolvedWords;
    ASSERT_NE(0u, resolved->packGpu(&resolvedWords));

    // The camera is gone by the time the chain is prepared: the scene now passes the Source through.
    ASSERT_TRUE(setKnobValue(scene, kLensDistortionParamCameraPath, std::string("/World/NoSuchCamera")));
    EXPECT_FALSE(bool(WarpChainSampling::offeredMap(scene, kTime, window)));
    EXPECT_FALSE(bool(scene->getEffectInstance()->getInverseWarpMapFactory(kTime, ViewIdx(0), RenderScale::identity, false)));

    const InverseWarpMapConstPtr offered = factory(window);
    const InverseWarpMapConstPtr expected = WarpChainSampling::offeredMap(knobs, kTime, window);
    ASSERT_TRUE(bool(offered));
    ASSERT_TRUE(bool(expected));
    // Words 1 to 4 are the crop, which a pass-through scene would have made the Source's region.
    std::vector<uint32_t> offeredWords;
    ASSERT_NE(0u, offered->packGpu(&offeredWords));
    ASSERT_TRUE((offeredWords.size() > 4) && (resolvedWords.size() > 4));
    for (std::size_t i = 1; i <= 4; ++i) {
        EXPECT_EQ(resolvedWords[i], offeredWords[i]) << i;
    }
    std::vector<double> ax, ay, bx, by;
    for (int y = 4; y < kParitySourceHeight; y += 8) {
        for (int x = 4; x < kParitySourceWidth; x += 8) {
            ax.push_back(x + 0.5);
            ay.push_back(y + 0.5);
        }
    }
    bx = ax;
    by = ay;
    offered->mapRow(ax.size(), ax.data(), ay.data(), nullptr);
    expected->mapRow(bx.size(), bx.data(), by.data(), nullptr);
    for (std::size_t i = 0; i < ax.size(); ++i) {
        ASSERT_FALSE(std::isnan(bx[i]) || std::isnan(by[i])) << i;
        EXPECT_NEAR(bx[i], ax[i], 1e-6) << i;
        EXPECT_NEAR(by[i], ay[i], 1e-6) << i;
    }
}

TEST_F(NativeLensDistortionSceneMapTest, AMapOnlyLensOffersNoInverseWarp)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    const std::string path = mapPath();
    ASSERT_TRUE(LensMapTest::writeScalingMap(path, kParitySourceWidth, kParitySourceHeight, 0.5)) << path;
    NodePtr mapped = makeSceneNode(source, mapScene("            asset undistortMap = @" + path + "@\n            asset redistortMap = @" + path + "@\n").c_str());
    NodePtr model = makeSceneNode(source, kStaticLens);
    ASSERT_TRUE(mapped && model);

    const char* const directions[2] = { kLensDistortionDirectionDistort, kLensDistortionDirectionUndistort };
    for (const char* direction : directions) {
        SCOPED_TRACE(direction);
        ASSERT_TRUE(setKnobValue(mapped, kLensDistortionParamDirection, std::string(direction)));
        ASSERT_TRUE(setKnobValue(model, kLensDistortionParamDirection, std::string(direction)));
        int inputNb = -1;
        EXPECT_TRUE(model->getEffectInstance()->canOfferInverseWarp(kTime, ViewIdx(0), false, &inputNb));
        EXPECT_EQ(kLensDistortionInputSource, inputNb);
        inputNb = -1;
        EXPECT_FALSE(mapped->getEffectInstance()->canOfferInverseWarp(kTime, ViewIdx(0), false, &inputNb));
        EXPECT_EQ(-1, inputNb);
    }
}

TEST_F(NativeLensDistortionSceneMapTest, AMapOnlyLensMapsOverlayPointsOnceItsMapIsFetched)
{
    NodePtr source = makeSource();
    ASSERT_TRUE(bool(source));
    const std::string path = mapPath();
    ASSERT_TRUE(LensMapTest::writeScalingMap(path, kParitySourceWidth, kParitySourceHeight, 0.5)) << path;
    NodePtr lens = makeSceneNode(source, mapScene("            asset undistortMap = @" + path + "@\n            asset redistortMap = @" + path + "@\n").c_str());
    ASSERT_TRUE(bool(lens));
    ASSERT_TRUE(setKnobValue(lens, kLensDistortionParamDirection, std::string(kLensDistortionDirectionUndistort)));

    const Point in = overlayPoint(8.5, 6.5);
    const OverlayPointMap::PreparedLegConstPtr waiting = overlayLeg(lens);
    ASSERT_TRUE(bool(waiting));
    EXPECT_FALSE(waiting->settled());
    Point out = in;
    EXPECT_EQ(OverlayPointMap::ePending, waiting->map(OverlayPointMap::eDirectionForward, in, &out));

    ASSERT_TRUE(OverlayMapFetch::waitForFetches(kFetchTimeoutMs));
    const OverlayPointMap::PreparedLegConstPtr ready = overlayLeg(lens);
    ASSERT_TRUE(bool(ready));
    EXPECT_TRUE(ready->settled());
    const Point centre = overlayPoint(kParitySourceWidth / 2., kParitySourceHeight / 2.);
    for (OverlayPointMap::Direction direction : kOverlayDirections) {
        out = in;
        ASSERT_EQ(OverlayPointMap::eMapped, ready->map(direction, in, &out));
        EXPECT_LT(std::abs(out.x - centre.x), std::abs(in.x - centre.x));
        EXPECT_LT(std::abs(out.y - centre.y), std::abs(in.y - centre.y));
    }
}
