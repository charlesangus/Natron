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

#include <fstream>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "Native/NativeGpuParity.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneLensSource.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneSchemas.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Transform/LensDistortion.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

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

const char* const kDanglingLens = "#usda 1.0\n"
                                  "def Xform \"World\"\n{\n"
                                  "    def Camera \"Cam\"\n    {\n"
                                  "        rel natron:lenses = </World/Cam/gone>\n"
                                  "    }\n}\n";

bool
renderRGBA(const NodePtr& node,
           double time,
           const RectI& window,
           RenderedPlane* plane)
{
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    const bool ok = renderNodePlanesDirect(node, time, ViewIdx(0), 0, window, layers, &planes, &error);
    EXPECT_TRUE(ok) << node->getScriptName() << ": " << error;
    if (!ok || (planes.size() != 1)) {
        return false;
    }
    *plane = planes[0];

    return true;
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
