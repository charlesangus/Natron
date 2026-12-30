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
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "NativeParity.h"
#include "NativePluginIdentity.h"
#include "RenderBothWays.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Generator/LensFlare.h"
#include "Engine/Nodes/Generator/LensFlareGhostImage.h"
#include "Engine/Nodes/Generator/LensFlareGhosts.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDatabase.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Trace.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RenderScale.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;
const char* const kLensArchive = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/lenses.zmx.gz";
const char* const kGlassCatalogue = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";

bool
isNative(const NodePtr& node)
{
    return node && dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get());
}

template <typename KNOB>
std::shared_ptr<KNOB>
findKnob(const NodePtr& node,
         const char* name)
{
    std::shared_ptr<KNOB> knob = std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));

    EXPECT_TRUE(knob != nullptr) << "no knob \"" << name << "\" of the expected type";

    return knob;
}

RectD
regionOfDefinition(const NodePtr& node)
{
    EffectInstancePtr effect = node->getEffectInstance();
    RectD rod;
    const StatusEnum stat = effect->getRegionOfDefinition(effect->getRenderHash(), kTime, RenderScale::identity, ViewIdx(0), &rod);

    EXPECT_NE(eStatusFailed, stat);

    return rod;
}

std::string
lightKnob(int number,
          const char* suffix)
{
    return LensFlareOp::lightKnobName(number, suffix);
}

bool
hasLight(const NodePtr& node,
         int number)
{
    return bool(node->getKnobByName(lightKnob(number, "")));
}

std::string
lightList(const NodePtr& node)
{
    KnobStringPtr list = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kLensFlareParamLights));

    return list ? list->getValue() : std::string("<no lights knob>");
}

// Keeps every record, so that a test can undo and redo the last one.
class LightsRecorder
    : public UndoRecorderI {
public:
    LightsRecorder()
        : UndoRecorderI()
        , depth(0)
        , serial(0)
        , commands()
    {
    }

    virtual void openStep(const std::string& /*text*/) OVERRIDE FINAL
    {
        if (depth++ == 0) {
            ++serial;
        }
    }

    virtual void closeStep() OVERRIDE FINAL
    {
        if (depth > 0) {
            --depth;
        }
    }

    virtual bool isCapturing() const OVERRIDE FINAL
    {
        return depth > 0;
    }

    virtual std::uint64_t getCaptureSerial() const OVERRIDE FINAL
    {
        return serial;
    }

    virtual void record(const UndoCommandPtr& command,
                        const UndoTouched& /*touched*/) OVERRIDE FINAL
    {
        commands.push_back(command);
    }

    int depth;
    std::uint64_t serial;
    std::vector<UndoCommandPtr> commands;
};

} // namespace

class NativeLensFlareTest
    : public BaseTest {
protected:
    void SetUp() override
    {
        BaseTest::SetUp();
        // Both are false once another test loaded them, from the same bundled files.
        Optics::LensDatabase::setSharedArchivePath(kLensArchive);
        Optics::GlassCatalogue::setSharedPath(kGlassCatalogue);
    }

    // Only the first setOrAddProjectFormat after setAutoSetProjectFormatEnabled makes its format the project's; a later
    // one merely adds a choice to the format menu.
    void resetProject(const Format& format = Format(0, 0, 64, 48, "nativeLensFlare", 1.))
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(format);
    }

    NodePtr makeNode()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_LENSFLARE), PLUGIN_MAJOR_NATRON_LENSFLARE);

        EXPECT_TRUE(isNative(node));

        return node;
    }
};

TEST_F(NativeLensFlareTest, KnobsHaveTheirDefaults)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);

    KnobChoicePtr model = findKnob<KnobChoice>(node, "lensModel");
    ASSERT_TRUE(model != nullptr);
    EXPECT_EQ(std::string(kLensModelDatabase), model->getEntries_mt_safe()[model->getDefaultValue(0)].id);
    KnobStringPtr lens = findKnob<KnobString>(node, "lens");
    ASSERT_TRUE(lens != nullptr);
    EXPECT_EQ(std::string(kLensFlareDefaultLens), lens->getDefaultValue(0));
    EXPECT_TRUE(findKnob<KnobFile>(node, "lensFile") != nullptr);
    EXPECT_TRUE(findKnob<KnobChoice>(node, "glassVendor") != nullptr);
    KnobDoublePtr abbe = findKnob<KnobDouble>(node, "abbeOffset");
    ASSERT_TRUE(abbe != nullptr);
    EXPECT_EQ(0., abbe->getDefaultValue(0));
    KnobBoolPtr aspheric = findKnob<KnobBool>(node, "useAspheric");
    ASSERT_TRUE(aspheric != nullptr);
    EXPECT_TRUE(aspheric->getDefaultValue(0));

    KnobDoublePtr sensor = findKnob<KnobDouble>(node, kLensFlareParamSensorSize);
    ASSERT_TRUE(sensor != nullptr);
    EXPECT_EQ(2, sensor->getDimension());
    EXPECT_EQ(36., sensor->getDefaultValue(0));
    EXPECT_EQ(24., sensor->getDefaultValue(1));
    EXPECT_EQ(std::string("Sensor Size"), sensor->getLabel());
    KnobDoublePtr fStop = findKnob<KnobDouble>(node, kLensFlareParamFStop);
    ASSERT_TRUE(fStop != nullptr);
    EXPECT_EQ(2.8, fStop->getDefaultValue(0));
    EXPECT_EQ(std::string("F Stop"), fStop->getLabel());

    const struct {
        const char* name;
        int value;
    } ints[] = {
        { kLensFlareParamWavelengths, 5 },
        { kLensFlareParamSubWavelengths, 1 },
        { kLensFlareParamMinDivisions, 16 },
        { kLensFlareParamMaxDivisions, 64 },
        { kLensFlareParamGhost, 0 },
        { "ghostApertureBlades", kLensFlareDefaultGhostBlades },
    };
    for (const auto& entry : ints) {
        KnobIntPtr knob = findKnob<KnobInt>(node, entry.name);
        ASSERT_TRUE(knob != nullptr) << entry.name;
        EXPECT_EQ(entry.value, knob->getDefaultValue(0)) << entry.name;
    }

    const struct {
        const char* name;
        double value;
    } doubles[] = {
        { kLensFlareParamMinArea, 0.01 },
        { kLensFlareParamMinSliver, 0.1 },
        { kLensFlareParamCullPercentage, 0.5 },
        { kLensFlareParamGhostDistance, 2. },
        { kLensFlareParamGhostVignette, 0.1 },
        { kLensFlareParamLightSize, 0. },
    };
    for (const auto& entry : doubles) {
        KnobDoublePtr knob = findKnob<KnobDouble>(node, entry.name);
        ASSERT_TRUE(knob != nullptr) << entry.name;
        EXPECT_EQ(entry.value, knob->getDefaultValue(0)) << entry.name;
    }

    EXPECT_EQ(std::string("Light Size"), findKnob<KnobDouble>(node, kLensFlareParamLightSize)->getLabel());

    const char* const bools[] = { kLensFlareParamIsolateGhost, kLensFlareParamWireframe };
    for (const char* name : bools) {
        KnobBoolPtr knob = findKnob<KnobBool>(node, name);
        ASSERT_TRUE(knob != nullptr) << name;
        EXPECT_FALSE(knob->getDefaultValue(0)) << name;
    }

    KnobChoicePtr supersampling = findKnob<KnobChoice>(node, kLensFlareParamSupersampling);
    ASSERT_TRUE(supersampling != nullptr);
    ASSERT_EQ(2u, supersampling->getEntries_mt_safe().size());
    EXPECT_EQ(std::string(kLensFlareSupersamplingNone), supersampling->getEntries_mt_safe()[supersampling->getDefaultValue(0)].id);

    KnobChoicePtr resolution = findKnob<KnobChoice>(node, kLensFlareParamGhostResolution);
    ASSERT_TRUE(resolution != nullptr);
    const std::vector<ChoiceOption> sizes = resolution->getEntries_mt_safe();
    ASSERT_EQ(5u, sizes.size());
    EXPECT_EQ(std::string("256"), sizes[0].id);
    EXPECT_EQ(std::string("4096"), sizes[4].id);
    EXPECT_EQ(std::string("1024"), sizes[resolution->getDefaultValue(0)].id);
}

TEST_F(NativeLensFlareTest, UsdLightKnobsHaveTheirDefaults)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);

    KnobBoolPtr usdLights = findKnob<KnobBool>(node, kLensFlareParamUsdLights);
    ASSERT_TRUE(usdLights != nullptr);
    EXPECT_TRUE(usdLights->getDefaultValue(0));
    EXPECT_EQ(std::string("USD Lights"), usdLights->getLabel());
    EXPECT_TRUE(findKnob<KnobChoice>(node, kLensFlareParamCamera) != nullptr);
    KnobStringPtr cameraPath = findKnob<KnobString>(node, kLensFlareParamCameraPath);
    ASSERT_TRUE(cameraPath != nullptr);
    EXPECT_EQ(std::string(), cameraPath->getDefaultValue(0));
    KnobStringPtr pattern = findKnob<KnobString>(node, kLensFlareParamLightPattern);
    ASSERT_TRUE(pattern != nullptr);
    EXPECT_EQ(std::string(kLensFlareDefaultLightPattern), pattern->getDefaultValue(0));
    EXPECT_EQ(std::string("Light Pattern"), pattern->getLabel());
    KnobDoublePtr scale = findKnob<KnobDouble>(node, kLensFlareParamUsdIntensityScale);
    ASSERT_TRUE(scale != nullptr);
    EXPECT_EQ(1., scale->getDefaultValue(0));
    EXPECT_EQ(std::string("USD Intensity Scale"), scale->getLabel());
    KnobIntPtr samples = findKnob<KnobInt>(node, kLensFlareParamOcclusionSamples);
    ASSERT_TRUE(samples != nullptr);
    EXPECT_EQ(kLensFlareDefaultOcclusionSamples, samples->getDefaultValue(0));
    EXPECT_EQ(std::string("Occlusion Samples"), samples->getLabel());
    KnobDoublePtr tolerance = findKnob<KnobDouble>(node, kLensFlareParamOcclusionTolerance);
    ASSERT_TRUE(tolerance != nullptr);
    EXPECT_EQ(kLensFlareDefaultOcclusionTolerance, tolerance->getDefaultValue(0));
    EXPECT_EQ(std::string("Occlusion Tolerance"), tolerance->getLabel());
    KnobIPtr depthLayer = node->getKnobByName(kLensFlareParamDepthLayer);
    ASSERT_TRUE(depthLayer != nullptr);
    EXPECT_EQ(std::string("Depth Layer"), depthLayer->getLabel());

    // With nothing connected to Scene, Sensor Size is the knob's own.
    KnobDoublePtr sensor = findKnob<KnobDouble>(node, kLensFlareParamSensorSize);
    ASSERT_TRUE(sensor != nullptr);
    EXPECT_TRUE(sensor->isEnabled(0));
}

TEST_F(NativeLensFlareTest, ApertureInputsAreOptional)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    EffectInstancePtr effect = node->getEffectInstance();

    EXPECT_EQ(4, effect->getNInputs());
    EXPECT_EQ(std::string("Ghost Aperture"), effect->getInputLabel(kLensFlareInputGhostAperture));
    EXPECT_TRUE(effect->isInputOptional(kLensFlareInputGhostAperture));
    EXPECT_EQ(std::string("Starburst Aperture"), effect->getInputLabel(kLensFlareInputStarburstAperture));
    EXPECT_TRUE(effect->isInputOptional(kLensFlareInputStarburstAperture));
    EXPECT_EQ(std::string("Scene"), effect->getInputLabel(kLensFlareInputScene));
    EXPECT_TRUE(effect->isInputOptional(kLensFlareInputScene));
    EXPECT_EQ(std::string("Depth"), effect->getInputLabel(kLensFlareInputDepth));
    EXPECT_TRUE(effect->isInputOptional(kLensFlareInputDepth));

    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    const RectI window(0, 0, 64, 48);
    ASSERT_TRUE(renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, layers, &planes, &error)) << error;
    ASSERT_EQ(1u, planes.size());
}

TEST_F(NativeLensFlareTest, RegionOfDefinitionFollowsTheExtent)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);

    RectD rod = regionOfDefinition(node);
    EXPECT_EQ(0., rod.x1);
    EXPECT_EQ(0., rod.y1);
    EXPECT_EQ(64., rod.x2);
    EXPECT_EQ(48., rod.y2);

    ASSERT_TRUE(setKnobValue(node, kNativeGeneratorParamExtent, kNativeGeneratorExtentSize));
    ASSERT_TRUE(setKnobValues(node, kNativeGeneratorParamBottomLeft, { 10., 20. }));
    ASSERT_TRUE(setKnobValues(node, kNativeGeneratorParamSize, { 100., 50. }));
    rod = regionOfDefinition(node);
    EXPECT_EQ(10., rod.x1);
    EXPECT_EQ(20., rod.y1);
    EXPECT_EQ(110., rod.x2);
    EXPECT_EQ(70., rod.y2);
}

TEST_F(NativeLensFlareTest, DisabledLightsRenderBlackWithAlphaZeroWithoutTracing)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    ASSERT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightEnabledSuffix), { 0. }));

    const std::uint64_t traces = LensFlare::traceCount();
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    const RectI window(0, 0, 64, 48);
    ASSERT_TRUE(renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, layers, &planes, &error)) << error;
    ASSERT_EQ(1u, planes.size());
    ASSERT_EQ(4u, planes[0].channels.size());
    ASSERT_EQ((size_t)64 * 48 * 4, planes[0].pixels.size());
    for (size_t i = 0; i < planes[0].pixels.size(); ++i) {
        ASSERT_EQ(0.f, planes[0].pixels[i]) << "value " << i;
    }
    EXPECT_EQ(traces, LensFlare::traceCount());
}

TEST_F(NativeLensFlareTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_LENSFLARE, PLUGIN_MAJOR_NATRON_LENSFLARE, "LensFlare");
}

TEST_F(NativeLensFlareTest, LightOneExistsWithItsDefaults)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);

    EXPECT_EQ(std::string("1"), lightList(node));
    EXPECT_FALSE(hasLight(node, 2));
    KnobGroupPtr group = findKnob<KnobGroup>(node, lightKnob(1, "").c_str());
    ASSERT_TRUE(group != nullptr);
    EXPECT_EQ(std::string("Light 1"), group->getLabel());
    KnobBoolPtr enabled = findKnob<KnobBool>(node, lightKnob(1, kLensFlareLightEnabledSuffix).c_str());
    ASSERT_TRUE(enabled != nullptr);
    EXPECT_TRUE(enabled->getValue());
    EXPECT_EQ(std::string("Light 1 Enabled"), enabled->getLabel());
    KnobDoublePtr position = findKnob<KnobDouble>(node, lightKnob(1, kLensFlareLightPositionSuffix).c_str());
    ASSERT_TRUE(position != nullptr);
    ASSERT_EQ(2, position->getDimension());
    EXPECT_EQ(32., position->getValue(0));
    EXPECT_EQ(24., position->getValue(1));
    EXPECT_TRUE(position->getHasHostOverlayHandle());
    EXPECT_EQ(std::string("Light 1 Position"), position->getLabel());
    KnobDoublePtr intensity = findKnob<KnobDouble>(node, lightKnob(1, kLensFlareLightIntensitySuffix).c_str());
    ASSERT_TRUE(intensity != nullptr);
    EXPECT_EQ(1., intensity->getValue());
    KnobChoicePtr illuminant = findKnob<KnobChoice>(node, lightKnob(1, kLensFlareLightIlluminantSuffix).c_str());
    ASSERT_TRUE(illuminant != nullptr);
    EXPECT_EQ(std::string(kLensFlareDefaultIlluminant), illuminant->getEntries_mt_safe()[illuminant->getValue()].id);
    KnobColorPtr tint = findKnob<KnobColor>(node, lightKnob(1, kLensFlareLightTintSuffix).c_str());
    ASSERT_TRUE(tint != nullptr);
    ASSERT_EQ(3, tint->getDimension());
    for (int d = 0; d < 3; ++d) {
        EXPECT_EQ(1., tint->getValue(d)) << d;
    }
}

// Lights added and animated survive a save and a load; Remove Light takes one out without
// renumbering the others, and undoes and redoes as one record.
TEST_F(NativeLensFlareTest, LightsSurviveSaveLoadAndRemoveUndoes)
{
    resetProject();
    ProjectPtr project = getApp()->getProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);

    KnobButtonPtr add = findKnob<KnobButton>(node, kLensFlareParamAddLight);
    ASSERT_TRUE(add != nullptr);
    add->trigger();
    add->trigger();
    EXPECT_EQ(std::string("1 2 3"), lightList(node));
    ASSERT_TRUE(hasLight(node, 2) && hasLight(node, 3));

    KnobDoublePtr position = findKnob<KnobDouble>(node, lightKnob(2, kLensFlareLightPositionSuffix).c_str());
    ASSERT_TRUE(position != nullptr);
    position->setValueAtTime(1., 10., ViewSpec::all(), 0);
    position->setValueAtTime(10., 50., ViewSpec::all(), 0);
    KnobDoublePtr intensity = findKnob<KnobDouble>(node, lightKnob(3, kLensFlareLightIntensitySuffix).c_str());
    ASSERT_TRUE(intensity != nullptr);
    intensity->setValue(4.);
    position.reset();
    intensity.reset();
    add.reset();

    const std::string name = node->getScriptName();
    node.reset();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("lensflare-lights.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    node = project->getNodeByName(name);
    ASSERT_TRUE(node != nullptr);
    EXPECT_EQ(std::string("1 2 3"), lightList(node));
    EXPECT_TRUE(hasLight(node, 1));
    EXPECT_TRUE(hasLight(node, 2));
    EXPECT_TRUE(hasLight(node, 3));
    EXPECT_FALSE(hasLight(node, 4));
    position = findKnob<KnobDouble>(node, lightKnob(2, kLensFlareLightPositionSuffix).c_str());
    ASSERT_TRUE(position != nullptr);
    EXPECT_EQ(2, position->getKeyFramesCount(ViewSpec::current(), 0));
    EXPECT_EQ(10., position->getValueAtTime(1., 0));
    EXPECT_EQ(50., position->getValueAtTime(10., 0));
    intensity = findKnob<KnobDouble>(node, lightKnob(3, kLensFlareLightIntensitySuffix).c_str());
    ASSERT_TRUE(intensity != nullptr);
    EXPECT_EQ(4., intensity->getValue());
    position.reset();
    intensity.reset();

    std::shared_ptr<LightsRecorder> recorder = std::make_shared<LightsRecorder>();
    getApp()->setUndoRecorder(recorder);
    {
        KnobButtonPtr remove = findKnob<KnobButton>(node, (std::string(kLensFlareParamRemoveLightPrefix) + "2").c_str());
        ASSERT_TRUE(remove != nullptr);
        UndoStepGuard step(getApp(), "test");
        remove->trigger();
    }
    ASSERT_EQ(1u, recorder->commands.size());
    EXPECT_EQ(std::string("1 3"), lightList(node));
    EXPECT_TRUE(hasLight(node, 1));
    EXPECT_FALSE(hasLight(node, 2));
    EXPECT_FALSE(bool(node->getKnobByName(lightKnob(2, kLensFlareLightPositionSuffix))));
    EXPECT_TRUE(hasLight(node, 3));

    {
        UndoReplayGuard replaying(getApp());
        recorder->commands.back()->undo();
    }
    EXPECT_EQ(std::string("1 2 3"), lightList(node));
    position = findKnob<KnobDouble>(node, lightKnob(2, kLensFlareLightPositionSuffix).c_str());
    ASSERT_TRUE(position != nullptr);
    EXPECT_EQ(2, position->getKeyFramesCount(ViewSpec::current(), 0));
    EXPECT_EQ(10., position->getValueAtTime(1., 0));
    EXPECT_EQ(50., position->getValueAtTime(10., 0));
    EXPECT_TRUE(position->getHasHostOverlayHandle());
    position.reset();

    {
        UndoReplayGuard replaying(getApp());
        recorder->commands.back()->redo();
    }
    EXPECT_EQ(std::string("1 3"), lightList(node));
    EXPECT_FALSE(hasLight(node, 2));

    // The next light is numbered past the highest, not into the gap.
    {
        KnobButtonPtr add2 = findKnob<KnobButton>(node, kLensFlareParamAddLight);
        ASSERT_TRUE(add2 != nullptr);
        UndoStepGuard step(getApp(), "test");
        add2->trigger();
    }
    ASSERT_EQ(2u, recorder->commands.size());
    EXPECT_EQ(std::string("1 3 4"), lightList(node));
    {
        UndoReplayGuard replaying(getApp());
        recorder->commands.back()->undo();
    }
    EXPECT_EQ(std::string("1 3"), lightList(node));
    EXPECT_FALSE(hasLight(node, 4));

    recorder->commands.clear();
    getApp()->setUndoRecorder(UndoRecorderPtr());
}

namespace {

void
notifyChanged(const NodePtr& node,
              const KnobIPtr& knob)
{
    node->getEffectInstance()->onKnobValueChanged_public(knob.get(), eValueChangedReasonUserEdited, kTime, ViewIdx(0), true);
}

std::list<std::vector<std::string>>
coatingRows(const NodePtr& node)
{
    std::list<std::vector<std::string>> rows;
    KnobCoatingsPtr table = std::dynamic_pointer_cast<KnobCoatings>(node->getKnobByName(kLensFlareParamCoatings));

    EXPECT_TRUE(table != nullptr);
    if (table) {
        table->getTable(&rows);
    }

    return rows;
}

void
setSeed(const NodePtr& node,
        int seed)
{
    KnobIntPtr knob = findKnob<KnobInt>(node, kLensFlareParamCoatingSeed);

    ASSERT_TRUE(knob != nullptr);
    knob->setValue(seed);
    notifyChanged(node, knob);
}

std::vector<Optics::Coating>
tracerCoatings(const NodePtr& node,
               std::size_t surfaceCount)
{
    const LensFlare* effect = dynamic_cast<const LensFlare*>(node->getEffectInstance().get());

    EXPECT_TRUE(effect != nullptr);

    return effect ? effect->generatorOp().coatings(surfaceCount) : std::vector<Optics::Coating>();
}

} // namespace

TEST_F(NativeLensFlareTest, CoatingKnobsHaveTheirDefaults)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);

    KnobIntPtr seed = findKnob<KnobInt>(node, kLensFlareParamCoatingSeed);
    ASSERT_TRUE(seed != nullptr);
    EXPECT_EQ(0, seed->getValue());
    KnobDoublePtr wavelengths = findKnob<KnobDouble>(node, kLensFlareParamCoatingWavelengthRange);
    ASSERT_TRUE(wavelengths != nullptr);
    EXPECT_EQ(390., wavelengths->getValue(0));
    EXPECT_EQ(730., wavelengths->getValue(1));
    KnobDoublePtr ior = findKnob<KnobDouble>(node, kLensFlareParamCoatingIorRange);
    ASSERT_TRUE(ior != nullptr);
    EXPECT_EQ(1.38, ior->getValue(0));
    EXPECT_EQ(2.2, ior->getValue(1));
    EXPECT_TRUE(findKnob<KnobButton>(node, kLensFlareParamRandomizeCoatings) != nullptr);
    EXPECT_FALSE(coatingRows(node).empty());
    for (const std::vector<std::string>& row : coatingRows(node)) {
        ASSERT_EQ((std::size_t)KnobCoatings::eColumnCount, row.size());
        const double w = std::atof(row[KnobCoatings::eColumnWavelength].c_str());
        const double n = std::atof(row[KnobCoatings::eColumnIor].c_str());
        EXPECT_GE(w, 390.);
        EXPECT_LE(w, 730.);
        EXPECT_GE(n, 1.38);
        EXPECT_LE(n, 2.2);
    }

    KnobIntPtr blades = findKnob<KnobInt>(node, "ghostApertureBlades");
    ASSERT_TRUE(blades != nullptr);
    EXPECT_GE(blades->getDisplayMaximum(), kLensFlareDefaultGhostBlades);
}

TEST_F(NativeLensFlareTest, CoatingsFollowTheSeedAndRandomizeChangesIt)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);

    setSeed(node, 7);
    const std::list<std::vector<std::string>> first = coatingRows(node);
    ASSERT_FALSE(first.empty());
    setSeed(node, 8);
    EXPECT_NE(first, coatingRows(node));
    setSeed(node, 7);
    EXPECT_EQ(first, coatingRows(node));

    KnobIntPtr seed = findKnob<KnobInt>(node, kLensFlareParamCoatingSeed);
    KnobButtonPtr randomize = findKnob<KnobButton>(node, kLensFlareParamRandomizeCoatings);
    ASSERT_TRUE(seed != nullptr && randomize != nullptr);
    randomize->trigger();
    EXPECT_NE(7, seed->getValue());
    EXPECT_NE(first, coatingRows(node));
}

TEST_F(NativeLensFlareTest, EditedCoatingSurvivesSaveAndLoadAndReachesTheHelper)
{
    resetProject();
    ProjectPtr project = getApp()->getProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);

    setSeed(node, 3);
    std::list<std::vector<std::string>> rows = coatingRows(node);
    ASSERT_FALSE(rows.empty());
    const int surface = std::atoi(rows.front()[KnobCoatings::eColumnSurface].c_str());
    rows.front()[KnobCoatings::eColumnIor] = "1.75";
    KnobCoatingsPtr table = std::dynamic_pointer_cast<KnobCoatings>(node->getKnobByName(kLensFlareParamCoatings));
    ASSERT_TRUE(table != nullptr);
    table->setTable(rows);
    table.reset();

    const std::size_t surfaceCount = 64;
    std::vector<Optics::Coating> before = tracerCoatings(node, surfaceCount);
    ASSERT_EQ(surfaceCount, before.size());
    EXPECT_EQ(1.75, before[surface - 1].ior);

    const std::string name = node->getScriptName();
    node.reset();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("lensflare-coatings.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    node = project->getNodeByName(name);
    ASSERT_TRUE(node != nullptr);
    EXPECT_EQ(rows, coatingRows(node));
    const std::vector<Optics::Coating> after = tracerCoatings(node, surfaceCount);
    ASSERT_EQ(surfaceCount, after.size());
    EXPECT_EQ(1.75, after[surface - 1].ior);
    EXPECT_EQ(before[surface - 1].wavelengthNm, after[surface - 1].wavelengthNm);
}

namespace {

const RectI kFrame(0, 0, 64, 48);

// Few wavelengths, coarse grids and the smallest ghost image, so that a render takes little time.
void
makeQuick(const NodePtr& node)
{
    EXPECT_TRUE(setKnobValues(node, kLensFlareParamWavelengths, { 3. }));
    EXPECT_TRUE(setKnobValues(node, kLensFlareParamMinDivisions, { 4. }));
    EXPECT_TRUE(setKnobValues(node, kLensFlareParamMaxDivisions, { 8. }));
    EXPECT_TRUE(setKnobValues(node, kLensFlareParamGhostResolution, { 0. }));
}

std::vector<float>
renderRgba(const NodePtr& node,
           const RectI& window,
           bool byPassCache)
{
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;

    if (!renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, layers, &planes, &error, byPassCache)) {
        ADD_FAILURE() << error;

        return std::vector<float>();
    }
    if ((planes.size() != 1) || (planes[0].channels.size() != 4)) {
        ADD_FAILURE() << "expected one RGBA plane";

        return std::vector<float>();
    }

    return planes[0].pixels;
}

void
addLight(const NodePtr& node)
{
    KnobButtonPtr add = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(kLensFlareParamAddLight));

    ASSERT_TRUE(add != nullptr);
    add->trigger();
}

} // namespace

TEST_F(NativeLensFlareTest, PythonEditsTheCoatingsButNotItsSurfaces)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    setSeed(node, 3);
    std::list<std::vector<std::string>> rows = coatingRows(node);
    ASSERT_FALSE(rows.empty());
    const std::string surface = rows.front()[KnobCoatings::eColumnSurface];

    const std::string param = "param = " + getApp()->getAppIDString() + ".getNode(\"" + node->getScriptName() + "\").getParam(\"" + kLensFlareParamCoatings + "\")\n";
    const std::string script = "import NatronEngine\n" + param + "assert isinstance(param, NatronEngine.CoatingsParam), type(param)\n"
                                                                 "rows = param.getTable()\n"
                                                                 "rows[0][2] = '1.75'\n"
                                                                 "param.setTable(rows)\n"
                                                                 "for bad in (rows[1:], [[rows[0][0] + '0', rows[0][1], rows[0][2]]] + rows[1:], [[rows[0][0], 'x', rows[0][2]]] + rows[1:]):\n"
                                                                 "    try:\n"
                                                                 "        param.setTable(bad)\n"
                                                                 "        raise AssertionError(bad)\n"
                                                                 "    except ValueError:\n"
                                                                 "        pass\n"
                                                                 "assert param.getTable() == rows, param.getTable()\n";
    std::string error, output;
    ASSERT_TRUE(Natron::Python::interpretPythonScript(script, &error, &output)) << error;

    rows = coatingRows(node);
    ASSERT_FALSE(rows.empty());
    EXPECT_EQ(surface, rows.front()[KnobCoatings::eColumnSurface]);
    EXPECT_EQ(std::string("1.75"), rows.front()[KnobCoatings::eColumnIor]);
}

TEST_F(NativeLensFlareTest, AppliedSettingsAndListEditsRecreateTheLights)
{
    resetProject();
    NodePtr source = makeNode();
    NodePtr target = makeNode();
    ASSERT_TRUE(source != nullptr);
    ASSERT_TRUE(target != nullptr);

    KnobButtonPtr add = findKnob<KnobButton>(source, kLensFlareParamAddLight);
    ASSERT_TRUE(add != nullptr);
    add->trigger();
    add->trigger();
    ASSERT_EQ(std::string("1 2 3"), lightList(source));
    KnobDoublePtr intensity = findKnob<KnobDouble>(source, lightKnob(3, kLensFlareLightIntensitySuffix).c_str());
    ASSERT_TRUE(intensity != nullptr);
    intensity->setValue(4.);

    Serialization::NodeSerialization settings;
    source->toSerialization(&settings, false);
    target->applyPresetSerialization(settings, Node::ePresetApplyModeSnapshot, NULL);
    EXPECT_EQ(std::string("1 2 3"), lightList(target));
    EXPECT_TRUE(hasLight(target, 2));
    ASSERT_TRUE(hasLight(target, 3));
    intensity = findKnob<KnobDouble>(target, lightKnob(3, kLensFlareLightIntensitySuffix).c_str());
    ASSERT_TRUE(intensity != nullptr);
    EXPECT_EQ(4., intensity->getValue());
    intensity.reset();

    KnobStringPtr list = findKnob<KnobString>(target, kLensFlareParamLights);
    ASSERT_TRUE(list != nullptr);
    list->setValue(std::string("5 3 1"));
    notifyChanged(target, list);
    EXPECT_EQ(std::string("1 3 5"), lightList(target));
    EXPECT_TRUE(hasLight(target, 1));
    EXPECT_FALSE(hasLight(target, 2));
    EXPECT_TRUE(hasLight(target, 3));
    EXPECT_TRUE(hasLight(target, 5));

    Serialization::NodeSerialization defaults;
    makeNode()->toSerialization(&defaults, false);
    target->applyPresetSerialization(defaults, Node::ePresetApplyModeSnapshot, NULL);
    EXPECT_EQ(std::string("1"), lightList(target));
    EXPECT_TRUE(hasLight(target, 1));
    EXPECT_FALSE(hasLight(target, 3));
    EXPECT_FALSE(hasLight(target, 5));
}

TEST_F(NativeLensFlareTest, DefaultLensRenderIsDeterministicAndLit)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);

    const std::vector<float> first = renderRgba(node, kFrame, true);
    const std::uint64_t traces = LensFlare::traceCount();
    node->getEffectInstance()->purgeCaches();
    const std::vector<float> second = renderRgba(node, kFrame, true);
    EXPECT_EQ(traces + 1, LensFlare::traceCount()) << "the second render did not trace again";
    ASSERT_EQ((size_t)64 * 48 * 4, first.size());
    ASSERT_EQ(first.size(), second.size());
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.isEmpty()) << message.toStdString();

    double sum = 0.;
    for (size_t i = 0; i < first.size(); ++i) {
        ASSERT_EQ(first[i], second[i]) << "value " << i;
        if ((i % 4) == 3) {
            ASSERT_EQ(0.f, first[i]) << "alpha of pixel " << i / 4;
        } else {
            ASSERT_GE(first[i], 0.f) << "value " << i;
            sum += first[i];
        }
    }
    EXPECT_GT(sum, 0.);
}

TEST_F(NativeLensFlareTest, AnUntraceableLensRendersBlackWithoutBuildingTheGhostImage)
{
    resetProject();
    appPTR->clearAllCaches();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    ASSERT_TRUE(setKnobValue(node, "lensModel", std::string(kLensModelFromFile)));
    ASSERT_TRUE(setKnobValues(node, kLensFlareParamGhostResolution, { 4. }));

    LensFlareGhostImage::Cache& ghostCache = LensFlareGhostImage::sharedCache();
    ghostCache.clear();
    const std::uint64_t misses = ghostCache.misses();
    const std::uint64_t traces = LensFlare::traceCount();
    const auto start = std::chrono::steady_clock::now();
    const std::vector<float> pixels = renderRgba(node, kFrame, true);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

    ASSERT_EQ((size_t)64 * 48 * 4, pixels.size());
    for (size_t i = 0; i < pixels.size(); ++i) {
        ASSERT_EQ(0.f, pixels[i]) << "value " << i;
    }
    EXPECT_EQ(misses, ghostCache.misses());
    EXPECT_EQ((std::size_t)0, ghostCache.size());
    EXPECT_EQ(traces, LensFlare::traceCount());
    EXPECT_LT(seconds, 5.);
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_FALSE(message.isEmpty());
}

TEST_F(NativeLensFlareTest, MovingALightTracesOnlyThatLight)
{
    resetProject();
    // A render cached by an earlier case would be served without running the node.
    appPTR->clearAllCaches();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    addLight(node);
    ASSERT_TRUE(setKnobValues(node, lightKnob(2, kLensFlareLightPositionSuffix), { 12., 30. }));

    const std::uint64_t before = LensFlare::traceCount();
    EXPECT_FALSE(renderRgba(node, kFrame, false).empty());
    EXPECT_EQ(before + 2, LensFlare::traceCount());

    ASSERT_TRUE(setKnobValues(node, lightKnob(2, kLensFlareLightPositionSuffix), { 50., 10. }));
    EXPECT_FALSE(renderRgba(node, kFrame, false).empty());
    EXPECT_EQ(before + 3, LensFlare::traceCount());
}

TEST_F(NativeLensFlareTest, ChangingIntensityDrawsAgainWithoutTracing)
{
    resetProject();
    // A render cached by an earlier case would be served without running the node.
    appPTR->clearAllCaches();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);

    const std::uint64_t before = LensFlare::traceCount();
    const std::vector<float> once = renderRgba(node, kFrame, false);
    ASSERT_EQ(before + 1, LensFlare::traceCount());

    ASSERT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightIntensitySuffix), { 2. }));
    const std::vector<float> twice = renderRgba(node, kFrame, false);
    EXPECT_EQ(before + 1, LensFlare::traceCount());
    ASSERT_EQ(once.size(), twice.size());
    double sumOnce = 0.;
    double sumTwice = 0.;
    for (size_t i = 0; i < once.size(); ++i) {
        sumOnce += once[i];
        sumTwice += twice[i];
    }
    EXPECT_GT(sumOnce, 0.);
    EXPECT_NEAR(2. * sumOnce, sumTwice, 1e-4 * sumTwice);
}

TEST_F(NativeLensFlareTest, TiledRenderEqualsWholeFrame)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    ASSERT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightPositionSuffix), { 20., 30. }));

    const std::vector<float> whole = renderRgba(node, kFrame, true);
    ASSERT_EQ((size_t)kFrame.width() * kFrame.height() * 4, whole.size());
    const int xs[3] = { 0, 23, 64 };
    const int ys[3] = { 0, 17, 48 };
    for (int ty = 0; ty < 2; ++ty) {
        for (int tx = 0; tx < 2; ++tx) {
            const RectI tile(xs[tx], ys[ty], xs[tx + 1], ys[ty + 1]);
            const std::vector<float> part = renderRgba(node, tile, true);
            ASSERT_EQ((size_t)tile.width() * tile.height() * 4, part.size());
            for (int y = tile.y1; y < tile.y2; ++y) {
                for (int x = tile.x1; x < tile.x2; ++x) {
                    for (int c = 0; c < 4; ++c) {
                        const float expected = whole[((size_t)(y - kFrame.y1) * kFrame.width() + (x - kFrame.x1)) * 4 + c];
                        const float got = part[((size_t)(y - tile.y1) * tile.width() + (x - tile.x1)) * 4 + c];
                        ASSERT_EQ(expected, got) << "pixel (" << x << ", " << y << ") channel " << c;
                    }
                }
            }
        }
    }
}

namespace {

const LensFlareOutputEnum kLayerOutputs[] = {
    eLensFlareOutputFlare,
    eLensFlareOutputStarburst,
    eLensFlareOutputGhost,
    eLensFlareOutputGhostAperture,
    eLensFlareOutputStarburstAperture,
};

const char* const kOutputIds[] = {
    kLensFlareOutputComp,
    kLensFlareOutputFlare,
    kLensFlareOutputStarburst,
    kLensFlareOutputGhost,
    kLensFlareOutputGhostAperture,
    kLensFlareOutputStarburstAperture,
    kLensFlareOutputDiagram,
};

std::vector<RenderedPlane>
renderLayers(const NodePtr& node,
             const RectI& window,
             const std::list<ImageLayerDesc>& layers)
{
    std::vector<RenderedPlane> planes;
    std::string error;

    if (!renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, layers, &planes, &error, true)) {
        ADD_FAILURE() << error;
        planes.clear();
    }

    return planes;
}

double
channelSum(const std::vector<float>& pixels)
{
    double sum = 0.;

    for (const float v : pixels) {
        sum += v;
    }

    return sum;
}

} // namespace

TEST_F(NativeLensFlareTest, OutputChoiceAndLayersHaveTheirDefaults)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);

    KnobChoicePtr output = findKnob<KnobChoice>(node, kLensFlareParamOutput);
    ASSERT_TRUE(output != nullptr);
    EXPECT_EQ(std::string("Output"), output->getLabel());
    const std::vector<ChoiceOption> entries = output->getEntries_mt_safe();
    ASSERT_EQ(7u, entries.size());
    for (int i = 0; i < 7; ++i) {
        EXPECT_EQ(std::string(kOutputIds[i]), entries[i].id) << i;
    }
    EXPECT_EQ(std::string(kLensFlareOutputComp), entries[output->getDefaultValue(0)].id);

    KnobIntPtr divisions = findKnob<KnobInt>(node, kLensFlareParamDiagramDivisions);
    ASSERT_TRUE(divisions != nullptr);
    EXPECT_EQ(8, divisions->getDefaultValue(0));
    EXPECT_EQ(std::string("Diagram Divisions"), divisions->getLabel());
    KnobIntPtr size = findKnob<KnobInt>(node, kLensFlareParamDiagramSize);
    ASSERT_TRUE(size != nullptr);
    ASSERT_EQ(2, size->getDimension());
    EXPECT_EQ(2048, size->getDefaultValue(0));
    EXPECT_EQ(1024, size->getDefaultValue(1));
    EXPECT_EQ(std::string("Diagram Size"), size->getLabel());

    for (const LensFlareOutputEnum layer : kLayerOutputs) {
        const ImageLayerDesc& desc = LensFlare::outputLayer(layer);
        EXPECT_EQ(std::string(kOutputIds[layer]), desc.getLayerID());
        EXPECT_EQ(3, desc.getNumComponents()) << desc.getLayerID();
    }
}

TEST_F(NativeLensFlareTest, CompIsFlarePlusStarburst)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    ASSERT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightPositionSuffix), { 20., 30. }));

    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    layers.push_back(LensFlare::outputLayer(eLensFlareOutputFlare));
    layers.push_back(LensFlare::outputLayer(eLensFlareOutputStarburst));
    const std::vector<RenderedPlane> planes = renderLayers(node, kFrame, layers);
    ASSERT_EQ(3u, planes.size());
    ASSERT_EQ(4u, planes[0].channels.size());
    ASSERT_EQ(3u, planes[1].channels.size());
    ASSERT_EQ(3u, planes[2].channels.size());
    const std::size_t count = (std::size_t)kFrame.width() * kFrame.height();
    ASSERT_EQ(count * 4, planes[0].pixels.size());
    ASSERT_EQ(count * 3, planes[1].pixels.size());
    ASSERT_EQ(count * 3, planes[2].pixels.size());
    EXPECT_GT(channelSum(planes[1].pixels), 0.) << "the flare layer is black";
    EXPECT_GT(channelSum(planes[2].pixels), 0.) << "the starburst layer is black";

    for (std::size_t i = 0; i < count; ++i) {
        for (int c = 0; c < 3; ++c) {
            const double comp = planes[0].pixels[i * 4 + c];
            const double sum = (double)planes[1].pixels[i * 3 + c] + planes[2].pixels[i * 3 + c];
            ASSERT_NEAR(sum, comp, 1e-6 * std::max(1., std::fabs(sum))) << "pixel " << i << " channel " << c;
        }
        ASSERT_EQ(0.f, planes[0].pixels[i * 4 + 3]) << "alpha of pixel " << i;
    }
}

TEST_F(NativeLensFlareTest, StarburstApertureAloneRunsNoGhostRaster)
{
    resetProject();
    // A render cached by an earlier case would be served without running the node.
    appPTR->clearAllCaches();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    node->getEffectInstance()->purgeCaches();

    const std::uint64_t rasters = LensFlare::ghostRasterCount();
    const std::uint64_t traces = LensFlare::traceCount();
    std::list<ImageLayerDesc> layers;
    layers.push_back(LensFlare::outputLayer(eLensFlareOutputStarburstAperture));
    const std::vector<RenderedPlane> planes = renderLayers(node, kFrame, layers);
    ASSERT_EQ(1u, planes.size());
    EXPECT_GT(channelSum(planes[0].pixels), 0.) << "the aperture's middle is open";
    EXPECT_EQ(rasters, LensFlare::ghostRasterCount());
    EXPECT_EQ(traces, LensFlare::traceCount());

    std::list<ImageLayerDesc> flare;
    flare.push_back(LensFlare::outputLayer(eLensFlareOutputFlare));
    EXPECT_EQ(1u, renderLayers(node, kFrame, flare).size());
    EXPECT_EQ(rasters + 1, LensFlare::ghostRasterCount()) << "the flare layer does not count its raster";
}

TEST_F(NativeLensFlareTest, EachLayerMatchesItsOutputChoice)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    ASSERT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightPositionSuffix), { 20., 30. }));
    const std::size_t count = (std::size_t)kFrame.width() * kFrame.height();

    for (const LensFlareOutputEnum output : kLayerOutputs) {
        ASSERT_TRUE(setKnobValue(node, kLensFlareParamOutput, std::string(kLensFlareOutputComp)));
        std::list<ImageLayerDesc> layer;
        layer.push_back(LensFlare::outputLayer(output));
        const std::vector<RenderedPlane> layerPlanes = renderLayers(node, kFrame, layer);
        ASSERT_EQ(1u, layerPlanes.size()) << kOutputIds[output];
        ASSERT_EQ(count * 3, layerPlanes[0].pixels.size()) << kOutputIds[output];
        EXPECT_GT(channelSum(layerPlanes[0].pixels), 0.) << kOutputIds[output] << " is black";

        ASSERT_TRUE(setKnobValue(node, kLensFlareParamOutput, std::string(kOutputIds[output])));
        const std::vector<float> rgba = renderRgba(node, kFrame, true);
        ASSERT_EQ(count * 4, rgba.size()) << kOutputIds[output];
        for (std::size_t i = 0; i < count; ++i) {
            for (int c = 0; c < 3; ++c) {
                ASSERT_EQ(layerPlanes[0].pixels[i * 3 + c], rgba[i * 4 + c]) << kOutputIds[output] << " pixel " << i << " channel " << c;
            }
            ASSERT_EQ(0.f, rgba[i * 4 + 3]) << kOutputIds[output] << " alpha of pixel " << i;
        }
    }
}

TEST_F(NativeLensFlareTest, LayersAreTheSameWhateverTheTargetLayer)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    ASSERT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightPositionSuffix), { 20., 30. }));
    const std::size_t count = (std::size_t)kFrame.width() * kFrame.height();

    std::list<ImageLayerDesc> layers;
    layers.push_back(LensFlare::outputLayer(eLensFlareOutputFlare));
    layers.push_back(LensFlare::outputLayer(eLensFlareOutputGhostAperture));
    const std::vector<RenderedPlane> onColour = renderLayers(node, kFrame, layers);
    ASSERT_EQ(2u, onColour.size());

    const KnobIPtr knob = node->getLayerKnob();
    KnobLayerSelectPtr layerSelect = std::dynamic_pointer_cast<KnobLayerSelect>(knob);
    ASSERT_TRUE(layerSelect != nullptr);
    ASSERT_TRUE(node->isTargetLayerKnob(knob));
    layerSelect->setLayer("depth");
    const std::vector<RenderedPlane> onDepth = renderLayers(node, kFrame, layers);
    ASSERT_EQ(2u, onDepth.size());

    for (std::size_t p = 0; p < layers.size(); ++p) {
        const std::string id = onDepth[p].layer.getLayerID();
        ASSERT_EQ(onColour[p].layer.getLayerID(), id);
        ASSERT_EQ(count * 3, onColour[p].pixels.size()) << id;
        ASSERT_EQ(count * 3, onDepth[p].pixels.size()) << id;
        EXPECT_GT(channelSum(onDepth[p].pixels), 0.) << id << " is black on the depth target";
        for (std::size_t i = 0; i < count * 3; ++i) {
            ASSERT_EQ(onColour[p].pixels[i], onDepth[p].pixels[i]) << id << " pixel " << i / 3 << " channel " << i % 3;
        }
    }
}

TEST_F(NativeLensFlareTest, ApertureOutputsAreCentredAtTheirOwnResolution)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);

    ASSERT_TRUE(setKnobValue(node, kLensFlareParamOutput, std::string(kLensFlareOutputGhostAperture)));
    RectD rod = regionOfDefinition(node);
    EXPECT_EQ(32. - 128., rod.x1);
    EXPECT_EQ(24. - 128., rod.y1);
    EXPECT_EQ(32. + 128., rod.x2);
    EXPECT_EQ(24. + 128., rod.y2);

    ASSERT_TRUE(setKnobValue(node, kLensFlareParamOutput, std::string(kLensFlareOutputStarburstAperture)));
    ASSERT_TRUE(setKnobValues(node, kLensFlareParamStarburstResolution, { 0. }));
    rod = regionOfDefinition(node);
    EXPECT_EQ(32. - 128., rod.x1);
    EXPECT_EQ(32. + 128., rod.x2);

    // The mask is symmetric about its centre, so its centre pixel sits where the format's is.
    const RectI window(-96, -104, 160, 152);
    const std::vector<float> pixels = renderRgba(node, window, true);
    ASSERT_EQ((size_t)256 * 256 * 4, pixels.size());
    EXPECT_GT(pixels[((size_t)128 * 256 + 128) * 4], 0.5f);
    EXPECT_EQ(0.f, pixels[0]) << "the mask's corner is closed";

    ASSERT_TRUE(setKnobValue(node, kLensFlareParamOutput, std::string(kLensFlareOutputComp)));
    rod = regionOfDefinition(node);
    EXPECT_EQ(0., rod.x1);
    EXPECT_EQ(64., rod.x2);
}

TEST_F(NativeLensFlareTest, DiagramRegionIsTheDiagramSizeAtTheOrigin)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    ASSERT_TRUE(setKnobValue(node, kLensFlareParamOutput, std::string(kLensFlareOutputDiagram)));

    RectD rod = regionOfDefinition(node);
    EXPECT_EQ(0., rod.x1);
    EXPECT_EQ(0., rod.y1);
    EXPECT_EQ(2048., rod.x2);
    EXPECT_EQ(1024., rod.y2);

    ASSERT_TRUE(setKnobValues(node, kLensFlareParamDiagramSize, { 320., 160. }));
    rod = regionOfDefinition(node);
    EXPECT_EQ(320., rod.x2);
    EXPECT_EQ(160., rod.y2);

    const std::uint64_t rasters = LensFlare::ghostRasterCount();
    const RectI window(0, 0, 320, 160);
    const std::vector<float> pixels = renderRgba(node, window, true);
    ASSERT_EQ((size_t)320 * 160 * 4, pixels.size());
    double sum = 0.;
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        if ((i % 4) == 3) {
            ASSERT_EQ(0.f, pixels[i]) << "alpha of pixel " << i / 4;
        } else {
            sum += pixels[i];
        }
    }
    EXPECT_GT(sum, 0.);
    EXPECT_EQ(rasters, LensFlare::ghostRasterCount());
}

namespace {

std::list<ImageLayerDesc>
allPlanes(const ImageLayerDesc& target)
{
    std::list<ImageLayerDesc> planes;

    planes.push_back(target);
    for (const LensFlareOutputEnum output : kLayerOutputs) {
        planes.push_back(LensFlare::outputLayer(output));
    }

    return planes;
}

void
expectEachPlaneAloneEqualsAllPlanesTogether(const NodePtr& node,
                                            const RectI& window,
                                            const std::string& what,
                                            const ImageLayerDesc& target = ImageLayerDesc::getRGBAComponents())
{
    const std::list<ImageLayerDesc> layers = allPlanes(target);
    const std::vector<RenderedPlane> together = renderLayers(node, window, layers);

    ASSERT_EQ(layers.size(), together.size()) << what;
    std::size_t p = 0;
    for (const ImageLayerDesc& layer : layers) {
        const std::string id = what + " " + layer.getLayerID();
        const std::vector<RenderedPlane> alone = renderLayers(node, window, std::list<ImageLayerDesc>(1, layer));
        ASSERT_EQ(1u, alone.size()) << id;
        ASSERT_EQ(alone[0].layer.getLayerID(), together[p].layer.getLayerID()) << id;
        ASSERT_EQ(alone[0].channels, together[p].channels) << id;
        ASSERT_EQ(alone[0].pixels.size(), together[p].pixels.size()) << id;
        const std::size_t nComps = alone[0].channels.size();
        for (std::size_t i = 0; i < alone[0].pixels.size(); ++i) {
            ASSERT_EQ(alone[0].pixels[i], together[p].pixels[i]) << id << " pixel " << i / nComps << " channel " << i % nComps;
        }
        ++p;
    }
}

} // namespace

TEST_F(NativeLensFlareTest, EachPlaneAloneEqualsAllPlanesInOneRequest)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    ASSERT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightPositionSuffix), { 20., 30. }));

    expectEachPlaneAloneEqualsAllPlanesTogether(node, kFrame, kLensFlareOutputComp);

    ASSERT_TRUE(setKnobValues(node, kLensFlareParamDiagramSize, { 320., 160. }));
    ASSERT_TRUE(setKnobValue(node, kLensFlareParamOutput, std::string(kLensFlareOutputDiagram)));
    expectEachPlaneAloneEqualsAllPlanesTogether(node, kFrame, kLensFlareOutputDiagram);
}

TEST_F(NativeLensFlareTest, EachPlaneAloneEqualsAllPlanesOnTheDepthTarget)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    ASSERT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightPositionSuffix), { 20., 30. }));
    KnobLayerSelectPtr layerSelect = std::dynamic_pointer_cast<KnobLayerSelect>(node->getLayerKnob());
    ASSERT_TRUE(layerSelect != nullptr);
    layerSelect->setLayer("depth");

    // The comp goes to the target layer in place of RGBA, which a generator with no source then does not produce.
    expectEachPlaneAloneEqualsAllPlanesTogether(node, kFrame, "depth target", ImageLayerDesc("depth", std::vector<std::string>(1, "Z")));
}

TEST_F(NativeLensFlareTest, EachPlaneAloneEqualsAllPlanesWithAnApertureOutput)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    ASSERT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightPositionSuffix), { 20., 30. }));

    ASSERT_TRUE(setKnobValue(node, kLensFlareParamOutput, std::string(kLensFlareOutputGhostAperture)));
    expectEachPlaneAloneEqualsAllPlanesTogether(node, kFrame, kLensFlareOutputGhostAperture);
    ASSERT_TRUE(setKnobValue(node, kLensFlareParamOutput, std::string(kLensFlareOutputStarburstAperture)));
    expectEachPlaneAloneEqualsAllPlanesTogether(node, kFrame, kLensFlareOutputStarburstAperture);
}

TEST_F(NativeLensFlareTest, EachPlaneAloneEqualsAllPlanesWithConnectedApertures)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    ASSERT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightPositionSuffix), { 20., 30. }));
    const int inputs[] = { kLensFlareInputGhostAperture, kLensFlareInputStarburstAperture };
    const double grey[] = { 0.5, 0.25 };
    for (int i = 0; i < 2; ++i) {
        NodePtr aperture = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT), PLUGIN_MAJOR_NATRON_CONSTANT);
        ASSERT_TRUE(aperture != nullptr);
        ASSERT_TRUE(setKnobValues(aperture, kConstantParamColor, { grey[i], grey[i], grey[i], 1. }));
        connectNodes(aperture, node, inputs[i], true);
    }

    expectEachPlaneAloneEqualsAllPlanesTogether(node, kFrame, "connected apertures");
}

TEST_F(NativeLensFlareTest, TargetChannelsMaskOnlyTheTargetPlaneOfAManyPlaneRequest)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    ASSERT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightPositionSuffix), { 20., 30. }));
    KnobLayerSelectPtr layerSelect = std::dynamic_pointer_cast<KnobLayerSelect>(node->getLayerKnob());
    ASSERT_TRUE(layerSelect != nullptr);
    layerSelect->setChannels(std::vector<std::string>(1, "R"));
    const std::size_t count = (std::size_t)kFrame.width() * kFrame.height();

    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    layers.push_back(LensFlare::outputLayer(eLensFlareOutputFlare));
    const std::vector<RenderedPlane> planes = renderLayers(node, kFrame, layers);
    ASSERT_EQ(2u, planes.size());
    ASSERT_EQ(count * 4, planes[0].pixels.size());
    ASSERT_EQ(count * 3, planes[1].pixels.size());
    double red = 0.;
    double flareGreen = 0.;
    for (std::size_t i = 0; i < count; ++i) {
        red += planes[0].pixels[i * 4];
        ASSERT_EQ(0.f, planes[0].pixels[i * 4 + 1]) << "green of pixel " << i;
        ASSERT_EQ(0.f, planes[0].pixels[i * 4 + 2]) << "blue of pixel " << i;
        flareGreen += planes[1].pixels[i * 3 + 1];
    }
    EXPECT_GT(red, 0.) << "the selected channel is black";
    EXPECT_GT(flareGreen, 0.) << "the flare layer took the target layer's channels";

    expectEachPlaneAloneEqualsAllPlanesTogether(node, kFrame, "red only");
}

// This case asserts a wall-clock bound, so it forms its own suite and runs alone while the rest of the fixture's cases run in parallel.
class NativeLensFlareTiming : public NativeLensFlareTest { };

TEST_F(NativeLensFlareTiming, AnAbortMidRenderReturnsWithinASecond)
{
    resetProject();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    // Enough lights at the default quality that the render is still tracing when the abort lands.
    const double positions[6][2] = { { 32., 24. }, { 5., 5. }, { 60., 40. }, { 10., 44. }, { 55., 8. }, { -20., 30. } };
    for (int i = 1; i < 6; ++i) {
        addLight(node);
    }
    for (int i = 0; i < 6; ++i) {
        ASSERT_TRUE(setKnobValues(node, lightKnob(i + 1, kLensFlareLightPositionSuffix), { positions[i][0], positions[i][1] }));
    }

    typedef std::chrono::steady_clock Clock;
    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    ParallelRenderArgsSetter frameArgs(kTime,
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
    EffectInstancePtr effect = node->getEffectInstance();
    const RectD canonicalWindow = kFrame.toCanonical_noClipping(0, 1.);
    std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();
    ASSERT_NE(eStatusFailed, EffectInstance::computeRequestPass(kTime, ViewIdx(0), 0, canonicalWindow, node, *request));
    frameArgs.updateNodesRequest(*request);

    const std::uint64_t before = LensFlare::traceCount();
    std::atomic<bool> done(false);
    std::atomic<long long> abortedAtNs(0);
    // How long the first light may take to trace: about 20 s alone in a debug build and several
    // times that on a loaded runner, kept under the suite's ctest timeout.
    const std::chrono::seconds traceStartBound(200);
    std::thread aborter([&]() {
        const Clock::time_point start = Clock::now();
        while (!done.load() && (LensFlare::traceCount() == before) && (Clock::now() - start < traceStartBound)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        abortedAtNs = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
        abortInfo->setAborted();
    });

    std::list<ImageLayerDesc> components;
    components.push_back(ImageLayerDesc::getRGBAComponents());
    EffectInstance::RenderRoIArgs args(kTime,
                                       RenderScale::fromMipmapLevel(0),
                                       0,
                                       ViewIdx(0),
                                       true /*byPassCache*/,
                                       kFrame,
                                       RectD(),
                                       components,
                                       eImageBitDepthFloat,
                                       false /*calledFromGetImage*/,
                                       0 /*caller*/,
                                       eStorageModeRAM,
                                       kTime);
    std::map<ImageLayerDesc, ImagePtr> planes;
    EffectInstance::RenderRoIRetCode code = EffectInstance::eRenderRoIRetCodeOk;
    try {
        code = effect->renderRoI(args, &planes);
    } catch (const std::exception&) {
        code = EffectInstance::eRenderRoIRetCodeFailed;
    }
    const long long returnedAtNs = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
    done = true;
    aborter.join();

    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, code) << "the render finished before the abort";
    EXPECT_GT(LensFlare::traceCount(), before) << "no light was traced within " << traceStartBound.count() << " s of the render starting";
    EXPECT_LT(LensFlare::traceCount(), before + 6) << "every light was traced before the abort";
    const double ms = (returnedAtNs - abortedAtNs.load()) / 1e6;
    EXPECT_LT(ms, 1000.) << "the render returned " << ms << " ms after the abort";
}

TEST_F(NativeLensFlareTiming, CachedPlanesAreNotDrawnAgain)
{
    resetProject();
    appPTR->clearAllCaches();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    ASSERT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightPositionSuffix), { 20., 30. }));
    node->getEffectInstance()->purgeCaches();

    const std::list<ImageLayerDesc> everything = allPlanes(ImageLayerDesc::getRGBAComponents());
    std::list<ImageLayerDesc> some;
    some.push_back(LensFlare::outputLayer(eLensFlareOutputFlare));
    some.push_back(LensFlare::outputLayer(eLensFlareOutputStarburst));

    std::vector<RenderedPlane> first;
    std::string error;
    std::uint64_t draws = LensFlare::drawCount();
    ASSERT_TRUE(renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, kFrame, some, &first, &error, false)) << error;
    EXPECT_EQ(draws + 1, LensFlare::drawCount());

    std::vector<RenderedPlane> mixed;
    draws = LensFlare::drawCount();
    ASSERT_TRUE(renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, kFrame, everything, &mixed, &error, false)) << error;
    EXPECT_EQ(draws + 1, LensFlare::drawCount()) << "the missing planes were not drawn together, once";

    std::vector<RenderedPlane> again;
    draws = LensFlare::drawCount();
    ASSERT_TRUE(renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, kFrame, everything, &again, &error, false)) << error;
    EXPECT_EQ(draws, LensFlare::drawCount()) << "planes in the cache were drawn again";

    const std::vector<RenderedPlane> cold = renderLayers(node, kFrame, everything);
    ASSERT_EQ(everything.size(), cold.size());
    ASSERT_EQ(cold.size(), mixed.size());
    ASSERT_EQ(cold.size(), again.size());
    for (std::size_t p = 0; p < cold.size(); ++p) {
        const std::string id = cold[p].layer.getLayerID();
        ASSERT_EQ(cold[p].pixels.size(), mixed[p].pixels.size()) << id;
        ASSERT_EQ(cold[p].pixels.size(), again[p].pixels.size()) << id;
        for (std::size_t i = 0; i < cold[p].pixels.size(); ++i) {
            ASSERT_EQ(cold[p].pixels[i], mixed[p].pixels[i]) << id << " element " << i;
            ASSERT_EQ(cold[p].pixels[i], again[p].pixels[i]) << id << " cached element " << i;
        }
    }
}

TEST_F(NativeLensFlareTiming, AllPlanesRenderInOneDraw)
{
    resetProject();
    appPTR->clearAllCaches();
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    makeQuick(node);
    ASSERT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightPositionSuffix), { 20., 30. }));
    node->getEffectInstance()->purgeCaches();

    typedef std::chrono::steady_clock Clock;
    const std::list<ImageLayerDesc> layers = allPlanes(ImageLayerDesc::getRGBAComponents());
    const std::uint64_t draws = LensFlare::drawCount();
    const std::uint64_t rasters = LensFlare::ghostRasterCount();
    const std::uint64_t traces = LensFlare::traceCount();
    const Clock::time_point start = Clock::now();
    const std::vector<RenderedPlane> planes = renderLayers(node, kFrame, layers);
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();

    std::cout << "[ lensflare ] " << layers.size() << " planes in one request: " << ms << " ms, "
              << LensFlare::drawCount() - draws << " draws, " << LensFlare::ghostRasterCount() - rasters << " ghost rasters, "
              << LensFlare::traceCount() - traces << " traces" << std::endl;
    ASSERT_EQ(layers.size(), planes.size());
    EXPECT_EQ(draws + 1, LensFlare::drawCount()) << "the planes were not drawn together";
}

namespace {

const RectI kGhostFrame(0, 0, 384, 256);

struct GhostBox {
    bool lit = false;
    bool touchesEdge = false;
    int width = 0;
    int height = 0;

    double aspect() const { return (double)width / height; }
};

std::string
describe(int ghost,
         const GhostBox& box)
{
    if (!box.lit) {
        return " " + std::to_string(ghost) + ": dark";
    }

    return " " + std::to_string(ghost) + ": " + std::to_string(box.width) + " x " + std::to_string(box.height)
        + (box.touchesEdge ? " at the edge" : "");
}

// The box around the pixels of the flare layer brighter than a hundredth of its brightest.
GhostBox
ghostBox(const std::vector<float>& pixels,
         const RectI& frame)
{
    GhostBox box;
    const int width = frame.width();
    const int height = frame.height();
    const auto brightness = [&](int x, int y) {
        const std::size_t i = ((std::size_t)y * width + x) * 3;

        return (double)pixels[i] + pixels[i + 1] + pixels[i + 2];
    };
    double peak = 0.;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            peak = std::max(peak, brightness(x, y));
        }
    }
    if (peak <= 0.) {
        return box;
    }
    int x1 = width;
    int y1 = height;
    int x2 = -1;
    int y2 = -1;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            if (brightness(x, y) > peak / 100.) {
                x1 = std::min(x1, x);
                y1 = std::min(y1, y);
                x2 = std::max(x2, x);
                y2 = std::max(y2, y);
            }
        }
    }
    box.lit = true;
    box.touchesEdge = x1 == 0 || y1 == 0 || x2 == width - 1 || y2 == height - 1;
    box.width = x2 - x1 + 1;
    box.height = y2 - y1 + 1;

    return box;
}

// The brightest ghosts of the light at (x, y) over kGhostFrame, at most count of them, so that the test renders only
// those in isolation rather than every ghost of the lens.
std::vector<int>
brightestGhosts(const char* lensId,
                double x,
                double y,
                std::size_t count)
{
    Optics::Prescription lens;
    std::string error;
    EXPECT_TRUE(Optics::LensDatabase::shared().prescription(lensId, &lens, &error)) << error;
    Optics::ParaxialFacts facts;
    EXPECT_TRUE(Optics::paraxialFacts(lens, &facts, &error)) << error;
    const LensFlareGhosts::FilmFormat film { 0., 0., (double)kGhostFrame.width(), (double)kGhostFrame.height() };
    const Optics::Vec3 direction = LensFlareGhosts::lightDirection(x, y, film, 36., facts.effectiveFocalLength,
                                                                   LensFlareGhosts::focalLengthX(lens, facts.effectiveFocalLength));
    const Optics::GlassCatalogue noCatalogue;
    const Optics::TraceSystem system(lens, noCatalogue, std::string(), 0., { LensFlareGhosts::kPreprocessWavelengthNm });
    LensFlareGhosts::PreprocessSettings settings;
    settings.minDivisions = 4;
    settings.maxDivisions = 8;
    std::vector<LensFlareGhosts::GhostGrid> survivors;
    EXPECT_TRUE(LensFlareGhosts::preprocessGhosts(system, 0, direction, settings, 1, [] { return false; }, &survivors));
    std::stable_sort(survivors.begin(), survivors.end(), [](const LensFlareGhosts::GhostGrid& a, const LensFlareGhosts::GhostGrid& b) {
        return a.meanIntensity > b.meanIntensity;
    });
    std::vector<int> ghosts;
    for (std::size_t i = 0; i < survivors.size() && i < count; ++i) {
        ghosts.push_back(survivors[i].ghostIndex);
    }

    return ghosts;
}

// The isolated ghost's box in the flare layer, which leaves the starburst out.
GhostBox
isolatedGhostBox(const NodePtr& node,
                 int ghost)
{
    EXPECT_TRUE(setKnobValues(node, kLensFlareParamGhost, { (double)ghost }));
    std::list<ImageLayerDesc> layers;
    layers.push_back(LensFlare::outputLayer(eLensFlareOutputFlare));
    const std::vector<RenderedPlane> planes = renderLayers(node, kGhostFrame, layers);
    if (planes.size() != 1 || planes[0].pixels.size() != (std::size_t)kGhostFrame.width() * kGhostFrame.height() * 3) {
        ADD_FAILURE() << "expected one RGB plane over the frame";

        return GhostBox();
    }

    return ghostBox(planes[0].pixels, kGhostFrame);
}

void
isolateGhosts(const NodePtr& node,
              const char* lensId,
              double x,
              double y)
{
    makeQuick(node);
    EXPECT_TRUE(setKnobValue(node, "lens", std::string(lensId)));
    EXPECT_TRUE(setKnobValues(node, lightKnob(1, kLensFlareLightPositionSuffix), { x, y }));
    EXPECT_TRUE(setKnobValues(node, kLensFlareParamIsolateGhost, { 1. }));
}

} // namespace

TEST_F(NativeLensFlareTest, AnamorphicGhostsAreElongatedAndSphericalOnesRound)
{
    resetProject(Format(kGhostFrame.x1, kGhostFrame.y1, kGhostFrame.x2, kGhostFrame.y2, "nativeLensFlareGhosts", 1.));

    {
        const char* const anamorphic = "Panavision/c50-50mm-t2.3";
        const double x = kGhostFrame.width() / 2. + 80.;
        const double y = kGhostFrame.height() / 2. + 50.;
        NodePtr node = makeNode();
        ASSERT_TRUE(node != nullptr);
        isolateGhosts(node, anamorphic, x, y);
        // The brightest ghosts bounce only between the front cylinders, which have no power in y: they focus to
        // lines about a pixel high. Those of the rear group image the stop through round elements and stay round.
        const std::vector<int> ghosts = brightestGhosts(anamorphic, x, y, 16);
        ASSERT_FALSE(ghosts.empty());
        int lit = 0;
        double farthest = 0.;
        std::string boxes;
        for (const int ghost : ghosts) {
            const GhostBox box = isolatedGhostBox(node, ghost);
            boxes += describe(ghost, box);
            // Pixel steps alone stretch a round box at least 8 pixels long by far less than twice.
            if (box.lit && !box.touchesEdge && std::max(box.width, box.height) >= 8) {
                ++lit;
                farthest = std::max(farthest, std::fabs(std::log(box.aspect())));
            }
        }
        EXPECT_GT(lit, 0) << boxes;
        EXPECT_GT(farthest, std::log(2.)) << "no ghost's box is twice as long one way as the other:" << boxes;
    }
    {
        const char* const spherical = "Classic Designs/dgauss50";
        const double x = kGhostFrame.width() / 2.;
        const double y = kGhostFrame.height() / 2.;
        NodePtr node = makeNode();
        ASSERT_TRUE(node != nullptr);
        isolateGhosts(node, spherical, x, y);
        int measured = 0;
        for (const int ghost : brightestGhosts(spherical, x, y, 6)) {
            SCOPED_TRACE(ghost);
            const GhostBox box = isolatedGhostBox(node, ghost);
            // Pixel steps alone move a smaller box's aspect by more than the tolerance.
            if (box.lit && !box.touchesEdge && std::min(box.width, box.height) >= 50) {
                ++measured;
                EXPECT_NEAR(1., box.aspect(), 0.02) << box.width << " x " << box.height;
            }
        }
        EXPECT_GT(measured, 0);
    }
}

TEST_F(NativeLensFlareTest, LightSizeGivesAnamorphicLinesHeightWithoutTracing)
{
    resetProject(Format(kGhostFrame.x1, kGhostFrame.y1, kGhostFrame.x2, kGhostFrame.y2, "nativeLensFlareLightSize", 1.));
    appPTR->clearAllCaches();
    const char* const anamorphic = "Panavision/c50-50mm-t2.3";
    const double x = kGhostFrame.width() / 2. + 80.;
    const double y = kGhostFrame.height() / 2. + 50.;
    NodePtr node = makeNode();
    ASSERT_TRUE(node != nullptr);
    isolateGhosts(node, anamorphic, x, y);

    // The ghost of a point light drawn as the longest thin horizontal line.
    int line = -1;
    GhostBox point;
    std::string boxes;
    for (const int ghost : brightestGhosts(anamorphic, x, y, 16)) {
        const GhostBox box = isolatedGhostBox(node, ghost);
        boxes += describe(ghost, box);
        if (box.lit && !box.touchesEdge && box.height <= 4 && box.width >= 16 && box.width > point.width) {
            line = ghost;
            point = box;
        }
    }
    ASSERT_GE(line, 0) << "no ghost of a point light is a thin line:" << boxes;
    ASSERT_TRUE(setKnobValues(node, kLensFlareParamGhost, { (double)line }));
    const std::list<ImageLayerDesc> flare { LensFlare::outputLayer(eLensFlareOutputFlare) };
    const std::vector<RenderedPlane> before = renderLayers(node, kGhostFrame, flare);
    ASSERT_EQ(1u, before.size());

    // renderLayers() clears every cache before and after it renders, the node's traces with them, so
    // the renders that must reuse this ghost's trace go through the caches instead.
    const auto cachedBox = [&]() -> GhostBox {
        std::vector<RenderedPlane> planes;
        std::string error;
        if (!renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, kGhostFrame, flare, &planes, &error, false)) {
            ADD_FAILURE() << error;

            return GhostBox();
        }
        if (planes.size() != 1 || planes[0].pixels.size() != (std::size_t)kGhostFrame.width() * kGhostFrame.height() * 3) {
            ADD_FAILURE() << "expected one RGB plane over the frame";

            return GhostBox();
        }

        return ghostBox(planes[0].pixels, kGhostFrame);
    };
    ASSERT_TRUE(cachedBox().lit);

    const std::uint64_t traces = LensFlare::traceCount();
    int previous = point.height;
    // On this 384 px frame the lines are about 7 px high at 0.25 degrees and 13 px at 0.5.
    for (const double size : { 0.25, 0.5 }) {
        ASSERT_TRUE(setKnobValues(node, kLensFlareParamLightSize, { size }));
        const std::uint64_t draws = LensFlare::drawCount();
        const GhostBox box = cachedBox();
        EXPECT_LT(draws, LensFlare::drawCount()) << size << " degrees came from the render cache";
        ASSERT_TRUE(box.lit) << size;
        EXPECT_GT(box.height, previous + 2) << size << " degrees: " << box.width << " x " << box.height;
        EXPECT_GE(box.width, point.width - 2) << size << " degrees: " << box.width << " x " << box.height;
        previous = box.height;
    }
    EXPECT_EQ(traces, LensFlare::traceCount());

    // Back at 0 the line is drawn exactly as before.
    ASSERT_TRUE(setKnobValues(node, kLensFlareParamLightSize, { 0. }));
    const std::vector<RenderedPlane> after = renderLayers(node, kGhostFrame, flare);
    ASSERT_EQ(1u, after.size());
    ASSERT_EQ(before[0].pixels.size(), after[0].pixels.size());
    EXPECT_EQ(0, std::memcmp(before[0].pixels.data(), after[0].pixels.data(), before[0].pixels.size() * sizeof(float)));
}
