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

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "Dctl/OpenDRTParity.h"
#include "Dctl/OpenDRTReference.h"
#include "NativeParity.h"
#include "Serialization/ProjectBundleTestHelpers.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/ODTOpenDRT.h"
#include "Engine/Nodes/Color/OpenDRT.h"
#include "Engine/Project.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

class CollectingRecorder
    : public UndoRecorderI {
public:
    CollectingRecorder()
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

// Every control as the stickshift DCTL's parameter values, so two states compare control by
// control.
std::map<std::string, double>
snapshot(const OpenDRT::Settings& s)
{
    const dctl::DctlProgram& p = dctl::openDrtStickshiftProgram();
    OpenDrtResetOnExit reset(p);
    setOpenDrtStickshift(p, s);
    std::map<std::string, double> values;
    for (const std::string& name : p.paramNames()) {
        values[name] = p.get(name);
    }

    return values;
}

// A state in which every control differs from what any preset writes.
OpenDRT::Settings
scrambled()
{
    OpenDRT::Settings s;
    s.inputGamut = OpenDRT::InputGamut::ArriWideGamut4;
    s.inputTransferFunction = OpenDRT::InputTransfer::ArriLogC4;
    s.displayPeakLuminance = 555.0f;
    s.hdrGreyBoost = 0.77f;
    s.hdrPurity = 0.11f;
    s.displayGreyLuminance = 21.0f;
    s.tonescaleOverlay = true;
    s.clamp = false;
    s.contrast = 1.99f;
    s.shoulderClip = 0.91f;
    s.toe = 0.099f;
    s.offset = 0.019f;
    s.enableContrastHigh = true;
    s.contrastHigh = -0.93f;
    s.contrastHighPivot = 3.9f;
    s.contrastHighStrength = 3.7f;
    s.enableContrastLow = true;
    s.contrastLow = 2.9f;
    s.contrastLowWidth = 1.9f;
    s.creativeWhite = OpenDRT::CreativeWhite::D50;
    s.creativeWhiteLimit = 0.93f;
    s.renderSpaceStrength = 0.59f;
    s.renderSpaceWeightR = 0.79f;
    s.renderSpaceWeightB = 0.01f;
    s.purityLimitLow = 0.97f;
    s.purityLimitHigh = 0.97f;
    s.puritySoftclipC = 0.24f;
    s.midPurityLow = 1.97f;
    s.midPurityHigh = -0.03f;
    s.brilliance = 1.97f;
    s.brilliancePost = -0.97f;
    s.hueContrastR = 1.97f;
    s.hueshiftR = 0.97f;
    s.hueshiftC = 0.97f;
    s.hueshiftYRange = 0.97f;
    return s;
}

} // namespace

class NativeODTOpenDRTPresetsTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        recorder = std::make_shared<CollectingRecorder>();
        getApp()->setUndoRecorder(recorder);
    }

    virtual void TearDown() OVERRIDE
    {
        recorder->commands.clear();
        getApp()->setUndoRecorder(UndoRecorderPtr());
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr makeNode()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_ODTOPENDRT), PLUGIN_MAJOR_NATRON_ODTOPENDRT);

        EXPECT_TRUE(bool(node));
        recorder->commands.clear();

        return node;
    }

    static ODTOpenDRT* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<ODTOpenDRT*>(node->getEffectInstance().get()) : NULL;
    }

    static KnobChoicePtr menu(const NodePtr& node,
                              const char* name)
    {
        return std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(name));
    }

    static std::string currentLook(const NodePtr& node)
    {
        KnobStringPtr label = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kODTOpenDRTParamCurrentLook));

        return label ? label->getValue() : std::string("<no label>");
    }

    // Puts the controls in the scrambled state with the menu on an entry other than index, so
    // that picking index is a change.
    void prepare(const NodePtr& node,
                 const KnobChoicePtr& preset,
                 int index)
    {
        const int count = static_cast<int>(preset->getEntries_mt_safe().size());
        preset->setValue((index + 1) % count);
        effectOf(node)->writeSettings(scrambled());
    }

    // Picks index the way the Properties panel does: one undo step that records the menu first.
    void pick(const KnobChoicePtr& preset,
              int index)
    {
        UndoStepGuard step(getApp(), "pick preset");
        recordKnobEdit(preset);
        preset->setValue(index);
    }

    std::shared_ptr<CollectingRecorder> recorder;
};

// Picking a look writes that look's values into the controls and leaves every other control as
// it was; the label names the look.
TEST_F(NativeODTOpenDRTPresetsTest, EachLookWritesItsValuesOnly)
{
    NodePtr node = makeNode();
    ODTOpenDRT* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);
    KnobChoicePtr look = menu(node, kODTOpenDRTParamLookPreset);
    ASSERT_TRUE(bool(look));

    for (int i = 0; i < OpenDRT::kLookPresetCount; ++i) {
        const OpenDRT::LookPreset preset = static_cast<OpenDRT::LookPreset>(i);
        prepare(node, look, i);
        EXPECT_EQ(snapshot(scrambled()), snapshot(effect->settingsAt(kTime, ViewIdx(0)))) << i;
        pick(look, i);
        OpenDRT::Settings want = scrambled();
        OpenDRT::applyLook(want, preset);
        EXPECT_EQ(snapshot(want), snapshot(effect->settingsAt(kTime, ViewIdx(0)))) << OpenDRT::lookPresetLabel(preset);
        EXPECT_EQ(std::string(OpenDRT::lookPresetLabel(preset)), currentLook(node));
    }
}

TEST_F(NativeODTOpenDRTPresetsTest, EachTonescaleWritesItsValuesOnly)
{
    NodePtr node = makeNode();
    ODTOpenDRT* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);
    KnobChoicePtr tonescale = menu(node, kODTOpenDRTParamTonescalePreset);
    ASSERT_TRUE(bool(tonescale));

    for (int i = 0; i < OpenDRT::kTonescalePresetCount; ++i) {
        const OpenDRT::TonescalePreset preset = static_cast<OpenDRT::TonescalePreset>(i);
        prepare(node, tonescale, i);
        pick(tonescale, i);
        OpenDRT::Settings want = scrambled();
        OpenDRT::applyTonescale(want, preset);
        EXPECT_EQ(snapshot(want), snapshot(effect->settingsAt(kTime, ViewIdx(0)))) << OpenDRT::tonescalePresetLabel(preset);
        EXPECT_EQ(ODTOpenDRT::currentLookText(OpenDRT::LookPreset::Standard, want), currentLook(node)) << OpenDRT::tonescalePresetLabel(preset);
    }
}

// The HDR encodings also set the peak luminance to 1000 nits, and every encoding turns clamp on.
TEST_F(NativeODTOpenDRTPresetsTest, EachDisplayEncodingWritesItsValuesOnly)
{
    NodePtr node = makeNode();
    ODTOpenDRT* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);
    KnobChoicePtr encoding = menu(node, kODTOpenDRTParamDisplayEncodingPreset);
    ASSERT_TRUE(bool(encoding));

    for (int i = 0; i < OpenDRT::kDisplayEncodingPresetCount; ++i) {
        const OpenDRT::DisplayEncodingPreset preset = static_cast<OpenDRT::DisplayEncodingPreset>(i);
        prepare(node, encoding, i);
        pick(encoding, i);
        OpenDRT::Settings want = scrambled();
        OpenDRT::applyDisplayEncoding(want, preset);
        const OpenDRT::Settings got = effect->settingsAt(kTime, ViewIdx(0));
        EXPECT_EQ(snapshot(want), snapshot(got)) << OpenDRT::displayEncodingPresetLabel(preset);
        EXPECT_TRUE(got.clamp) << OpenDRT::displayEncodingPresetLabel(preset);
    }
}

// Editing a control the look sets marks the label edited; setting it back clears the mark.
TEST_F(NativeODTOpenDRTPresetsTest, CurrentLookFollowsTheControls)
{
    NodePtr node = makeNode();
    ASSERT_TRUE(bool(node));
    EXPECT_EQ(std::string("Standard"), currentLook(node));
    KnobChoicePtr look = menu(node, kODTOpenDRTParamLookPreset);
    ASSERT_TRUE(bool(look));
    pick(look, static_cast<int>(OpenDRT::LookPreset::Aery));
    EXPECT_EQ(std::string("Aery"), currentLook(node));

    KnobDoublePtr contrast = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName("contrast"));
    ASSERT_TRUE(bool(contrast));
    const double picked = contrast->getValue();
    contrast->setValue(picked + 0.25);
    EXPECT_EQ(std::string("Aery (edited)"), currentLook(node));
    contrast->setValue(picked);
    EXPECT_EQ(std::string("Aery"), currentLook(node));

    KnobDoublePtr peak = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName("displayPeakLuminance"));
    ASSERT_TRUE(bool(peak));
    peak->setValue(400.);
    EXPECT_EQ(std::string("Aery"), currentLook(node));
}

// One undo after a pick restores every control, the menu and the label.
TEST_F(NativeODTOpenDRTPresetsTest, OneUndoRestoresTheStateBeforeThePick)
{
    NodePtr node = makeNode();
    ODTOpenDRT* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);
    KnobChoicePtr look = menu(node, kODTOpenDRTParamLookPreset);
    ASSERT_TRUE(bool(look));
    effect->writeSettings(scrambled());
    const std::string labelBefore = currentLook(node);
    const int lookBefore = look->getValue();
    const std::uint64_t serialBefore = recorder->serial;
    recorder->commands.clear();

    pick(look, static_cast<int>(OpenDRT::LookPreset::Umbra));
    EXPECT_EQ(serialBefore + 1, recorder->serial);
    ASSERT_FALSE(recorder->commands.empty());
    OpenDRT::Settings picked = scrambled();
    OpenDRT::applyLook(picked, OpenDRT::LookPreset::Umbra);
    ASSERT_EQ(snapshot(picked), snapshot(effect->settingsAt(kTime, ViewIdx(0))));
    EXPECT_EQ(std::string("Umbra"), currentLook(node));

    {
        UndoReplayGuard replaying(getApp());
        for (std::vector<UndoCommandPtr>::reverse_iterator it = recorder->commands.rbegin(); it != recorder->commands.rend(); ++it) {
            (*it)->undo();
        }
    }
    EXPECT_EQ(snapshot(scrambled()), snapshot(effect->settingsAt(kTime, ViewIdx(0))));
    EXPECT_EQ(lookBefore, look->getValue());
    EXPECT_EQ(labelBefore, currentLook(node));

    {
        UndoReplayGuard replaying(getApp());
        for (std::vector<UndoCommandPtr>::iterator it = recorder->commands.begin(); it != recorder->commands.end(); ++it) {
            (*it)->redo();
        }
    }
    EXPECT_EQ(snapshot(picked), snapshot(effect->settingsAt(kTime, ViewIdx(0))));
    EXPECT_EQ(static_cast<int>(OpenDRT::LookPreset::Umbra), look->getValue());
    EXPECT_EQ(std::string("Umbra"), currentLook(node));
}

// A project load restores the controls as saved: the picked presets are not applied again over
// the edits made after the pick.
TEST_F(NativeODTOpenDRTPresetsTest, SaveAndLoadKeepEditedValues)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr node = makeNode();
    ODTOpenDRT* effect = effectOf(node);
    ASSERT_TRUE(effect != NULL);
    pick(menu(node, kODTOpenDRTParamLookPreset), static_cast<int>(OpenDRT::LookPreset::Sylvan));
    pick(menu(node, kODTOpenDRTParamTonescalePreset), static_cast<int>(OpenDRT::TonescalePreset::Aces2));
    pick(menu(node, kODTOpenDRTParamDisplayEncodingPreset), static_cast<int>(OpenDRT::DisplayEncodingPreset::Rec2100Pq));
    ASSERT_TRUE(setKnobValues(node, "contrast", std::vector<double>(1, 1.23)));
    ASSERT_TRUE(setKnobValues(node, "displayPeakLuminance", std::vector<double>(1, 600.)));
    ASSERT_TRUE(setKnobValues(node, "enableBrilliance", std::vector<double>(1, 0.)));
    const std::map<std::string, double> saved = snapshot(effect->settingsAt(kTime, ViewIdx(0)));
    const std::string savedLabel = currentLook(node);
    EXPECT_EQ(std::string("Sylvan (edited)"), savedLabel);
    const std::string name = node->getScriptName();
    node.reset();
    recorder->commands.clear();

    std::string yaml;
    ProjectPtr project = getApp()->getProject();
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("opendrt.ntpz"), &yaml));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("opendrt.ntpz")));

    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    ODTOpenDRT* loadedEffect = effectOf(loaded);
    ASSERT_TRUE(loadedEffect != NULL);
    EXPECT_EQ(saved, snapshot(loadedEffect->settingsAt(kTime, ViewIdx(0))));
    EXPECT_EQ(savedLabel, currentLook(loaded));
    EXPECT_EQ(static_cast<int>(OpenDRT::LookPreset::Sylvan), menu(loaded, kODTOpenDRTParamLookPreset)->getValue());
    EXPECT_EQ(static_cast<int>(OpenDRT::TonescalePreset::Aces2), menu(loaded, kODTOpenDRTParamTonescalePreset)->getValue());
    EXPECT_EQ(static_cast<int>(OpenDRT::DisplayEncodingPreset::Rec2100Pq), menu(loaded, kODTOpenDRTParamDisplayEncodingPreset)->getValue());
}
