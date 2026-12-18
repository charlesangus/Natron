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
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <list>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QString>

#include "BaseTest.h"
#include "Native/CryptomatteTestSource.h"
#include "NativeParity.h"
#include "NativePluginIdentity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Keyer/Cryptomatte.h"
#include "Engine/Nodes/Keyer/CryptomatteSupport.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

using namespace CryptomatteTest;

namespace {
const double kTime = 1.;
const RectI kWindow(0, 0, CryptomatteTest::kWidth, CryptomatteTest::kHeight);

// The matte of the object ranks at column x for the selected IDs, summed in rank order as the
// node sums them.
float
expectedMatte(int x,
              const std::vector<std::uint32_t>& ids)
{
    Rank ranks[4];
    float matte = 0.f;

    objectRanks(x, ranks);
    for (int r = 0; r < 4; ++r) {
        if (std::find(ids.begin(), ids.end(), ranks[r].id) != ids.end()) {
            matte = matte + ranks[r].coverage;
        }
    }

    return matte;
}

const float*
pixelAt(const RenderedPlane& plane,
        int x,
        int y)
{
    const std::size_t n = plane.channels.size();

    return &plane.pixels[((std::size_t)(y - plane.window.y1) * plane.window.width() + (x - plane.window.x1)) * n];
}

void
messageOf(const NodePtr& node,
          QString* message,
          int* type)
{
    // getPersistentMessage appends to its out parameter.
    message->clear();
    *type = 0;
    node->getPersistentMessage(message, type, false);
}

Cryptomatte*
cryptomatteOf(const NodePtr& node)
{
    return node ? dynamic_cast<Cryptomatte*>(node->getEffectInstance().get()) : NULL;
}

std::string
matteListOf(const NodePtr& node)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(kCryptomatteParamMatteList).get());

    return knob ? knob->getValue() : std::string();
}

// Runs the event loop until the pick last asked for has been applied or dropped.
bool
waitForPick(Cryptomatte* effect)
{
    QElapsedTimer timer;

    timer.start();
    while (effect->isPickPending() && (timer.elapsed() < 20000)) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    return !effect->isPickPending();
}

// Sets the Pick or Remove knob as a click in a viewer does, without waiting for the pick.
bool
setPickPosition(const NodePtr& node,
                const char* knobName,
                double x,
                double y)
{
    KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(knobName).get());

    if (!knob) {
        return false;
    }
    knob->setValues(x, y, ViewSpec::all(), eValueChangedReasonNatronGuiEdited);

    return true;
}

bool
pickAndWait(const NodePtr& node,
            const char* knobName,
            double x,
            double y)
{
    return setPickPosition(node, knobName, x, y) && waitForPick(cryptomatteOf(node));
}

CryptomatteSupport::LayerSet
objectSet()
{
    const std::vector<CryptomatteSupport::LayerSet> sets = CryptomatteSupport::layerSetsOf(scenarioMetadata(eScenarioObject));

    EXPECT_EQ(1u, sets.size());

    return sets.empty() ? CryptomatteSupport::LayerSet() : sets.front();
}
} // namespace

class NativeCryptomatteTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        registerCryptomatteTestSourceOnce();
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, CryptomatteTest::kWidth, CryptomatteTest::kHeight, "nativeCryptomatte16x8", 1.));
    }

    // The scenario is set before the connection, which is when the node lists the layer sets.
    NodePtr makeKeyer(int scenario,
                      const std::string& matteList)
    {
        NodePtr source = createNodeAtMajor(getApp(), kCryptomatteTestSourceID, -1);
        EXPECT_TRUE(bool(source));
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_CRYPTOMATTE), PLUGIN_MAJOR_NATRON_CRYPTOMATTE);
        EXPECT_TRUE(node && cryptomatteOf(node));
        if (!source || !node) {
            return NodePtr();
        }
        EXPECT_TRUE(setKnobValues(source, kCryptomatteTestSourceParamScenario, { (double)scenario }));
        connectNodes(source, node, kCryptomatteInputSource, true);
        EXPECT_TRUE(setKnobValue(node, kCryptomatteParamMatteList, matteList));

        return node;
    }

    bool render(const NodePtr& node,
                RenderedPlane* plane,
                std::string* error)
    {
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        if (!renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, kWindow, layers, &planes, error)) {
            return false;
        }
        if ((planes.size() != 1) || (planes[0].channels.size() != 4)) {
            *error = "not one RGBA plane";

            return false;
        }
        *plane = planes[0];

        return true;
    }

    // Every pixel of node matches expected(x, y, rgba) within the arithmetic tolerance.
    void expectRGBA(const NodePtr& node,
                    const std::function<void(int, int, float*)>& expected,
                    const std::string& what)
    {
        RenderedPlane actual;
        std::string error;
        ASSERT_TRUE(render(node, &actual, &error)) << what << ": " << error;
        const ParityTolerance tolerance = ParityTolerance::arithmetic();
        std::size_t wrong = 0;
        for (int y = kWindow.y1; y < kWindow.y2; ++y) {
            for (int x = kWindow.x1; x < kWindow.x2; ++x) {
                float want[4];
                expected(x, y, want);
                const float* got = pixelAt(actual, x, y);
                for (int c = 0; c < 4; ++c) {
                    if (!std::isfinite(got[c]) || !tolerance.accepts(want[c], got[c])) {
                        if (wrong == 0) {
                            ADD_FAILURE() << what << ": first mismatch at (" << x << ", " << y << ") channel " << c << ": " << got[c] << " expected " << want[c];
                        }
                        ++wrong;
                        break;
                    }
                }
            }
        }
        EXPECT_EQ(0u, wrong) << what;
    }

    // The Source's colour with the matte of ids in alpha.
    void expectAlphaMatte(const NodePtr& node,
                          const std::vector<std::uint32_t>& ids,
                          const std::string& what)
    {
        expectRGBA(node, [&](int x, int /*y*/, float* out) {
            for (int c = 0; c < 3; ++c) {
                out[c] = sourceColour()[c];
            }
            out[3] = expectedMatte(x, ids); }, what);
    }
};

TEST_F(NativeCryptomatteTest, RegisteredIdentity)
{
    expectNativeIdentity(PLUGINID_NATRON_CRYPTOMATTE, PLUGIN_MAJOR_NATRON_CRYPTOMATTE, "Cryptomatte");
}

TEST_F(NativeCryptomatteTest, KnobsAndInputs)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_CRYPTOMATTE), PLUGIN_MAJOR_NATRON_CRYPTOMATTE);
    ASSERT_TRUE(bool(node));
    for (const char* name : { kCryptomatteParamLayer, kCryptomatteParamMatteList, kCryptomatteParamPick, kCryptomatteParamRemove, kCryptomatteParamMatteOnly,
                              kCryptomatteParamSingleSelection, kCryptomatteParamOutputChannel, kCryptomatteParamPreviewMode }) {
        EXPECT_TRUE(bool(node->getKnobByName(name))) << name;
    }
    EXPECT_EQ(2, node->getNInputs());
    KnobChoice* output = dynamic_cast<KnobChoice*>(node->getKnobByName(kCryptomatteParamOutputChannel).get());
    ASSERT_TRUE(output != NULL);
    EXPECT_EQ(std::string(kCryptomatteOutputChannelAlpha), output->getActiveEntry().id);
    for (const char* name : { kCryptomatteParamPick, kCryptomatteParamRemove }) {
        KnobDouble* picker = dynamic_cast<KnobDouble*>(node->getKnobByName(name).get());
        ASSERT_TRUE(picker != NULL) << name;
        EXPECT_EQ(2, picker->getDimension()) << name;
    }
}

// Each object keyed by name gets its own coverage, edges included.
TEST_F(NativeCryptomatteTest, KeysByName)
{
    NodePtr node = makeKeyer(eScenarioObject, kAlpha);
    ASSERT_TRUE(bool(node));
    expectAlphaMatte(node, { idOf(kAlpha) }, "alpha");

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamMatteList, std::string(kBeta)));
    expectAlphaMatte(node, { idOf(kBeta) }, "beta");

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamMatteList, std::string(kGamma)));
    expectAlphaMatte(node, { idOf(kGamma) }, "gamma, from the second rank layer");

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamMatteList, std::string(" chars/alpha ,props/gamma")));
    expectAlphaMatte(node, { idOf(kAlpha), idOf(kGamma) }, "alpha and gamma");

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamMatteList, std::string("chars/nobody")));
    expectAlphaMatte(node, std::vector<std::uint32_t>(), "an unknown name keys nothing");
}

TEST_F(NativeCryptomatteTest, KeysByWildcard)
{
    NodePtr node = makeKeyer(eScenarioObject, "chars/*");
    ASSERT_TRUE(bool(node));
    expectAlphaMatte(node, { idOf(kAlpha), idOf(kBeta) }, "chars/*");

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamMatteList, std::string("props/?amma")));
    expectAlphaMatte(node, { idOf(kGamma) }, "props/?amma");

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamMatteList, std::string("*")));
    expectAlphaMatte(node, { idOf(kAlpha), idOf(kBeta), idOf(kGamma) }, "*");

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamMatteList, std::string("Chars/*")));
    expectAlphaMatte(node, std::vector<std::uint32_t>(), "patterns are case sensitive");
}

// Without a manifest names key nothing, IDs still key, and the node warns.
TEST_F(NativeCryptomatteTest, HashEntriesKeyWithoutManifest)
{
    NodePtr node = makeKeyer(eScenarioObjectNoManifest, CryptomatteSupport::formatHashEntry(idOf(kBeta)));
    ASSERT_TRUE(bool(node));
    expectAlphaMatte(node, { idOf(kBeta) }, "beta by ID");

    QString message;
    int type = 0;
    messageOf(node, &message, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("Name matching is unavailable"))) << message.toStdString();

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamMatteList, std::string(kBeta)));
    expectAlphaMatte(node, std::vector<std::uint32_t>(), "beta by name");
}

TEST_F(NativeCryptomatteTest, NoMetadataIsAnError)
{
    NodePtr node = makeKeyer(eScenarioNoMetadata, kAlpha);
    ASSERT_TRUE(bool(node));
    RenderedPlane plane;
    std::string error;
    EXPECT_FALSE(render(node, &plane, &error));

    QString message;
    int type = 0;
    messageOf(node, &message, &type);
    EXPECT_EQ((int)eMessageTypeError, type) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("no Cryptomatte layers found"), Qt::CaseInsensitive)) << message.toStdString();
}

// The Layer menu lists both sets; switching keeps the Matte List and keys the chosen set.
TEST_F(NativeCryptomatteTest, LayerListsEverySet)
{
    NodePtr node = makeKeyer(eScenarioObjectAndMaterial, kBeta);
    ASSERT_TRUE(bool(node));
    KnobChoice* layer = dynamic_cast<KnobChoice*>(node->getKnobByName(kCryptomatteParamLayer).get());
    ASSERT_TRUE(layer != NULL);
    std::set<std::string> listed;
    for (const ChoiceOption& option : layer->getEntries_mt_safe()) {
        listed.insert(option.id);
    }
    EXPECT_EQ(std::set<std::string>({ kObjectSet, kMaterialSet }), listed);

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamLayer, std::string(kObjectSet)));
    expectAlphaMatte(node, { idOf(kBeta) }, "beta in CryptoObject");

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamLayer, std::string(kMaterialSet)));
    EXPECT_EQ(std::string(kBeta), matteListOf(node));
    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamMatteList, std::string(kBlue)));
    expectRGBA(node, [](int x, int /*y*/, float* out) {
        for (int c = 0; c < 3; ++c) {
            out[c] = sourceColour()[c];
        }
        out[3] = (x < CryptomatteTest::kWidth / 2) ? 0.f : 1.f; }, "blue in CryptoMaterial");
}

TEST_F(NativeCryptomatteTest, OutputChannelAndMatteOnly)
{
    NodePtr node = makeKeyer(eScenarioObject, kAlpha);
    ASSERT_TRUE(bool(node));
    const std::vector<std::uint32_t> ids = { idOf(kAlpha) };

    ASSERT_TRUE(setKnobValue(node, kCryptomatteParamOutputChannel, std::string(kCryptomatteOutputChannelGreen)));
    expectRGBA(node, [&](int x, int /*y*/, float* out) {
        for (int c = 0; c < 4; ++c) {
            out[c] = sourceColour()[c];
        }
        out[1] = expectedMatte(x, ids); }, "to green");

    ASSERT_TRUE(setKnobValues(node, kCryptomatteParamMatteOnly, { 1. }));
    expectRGBA(node, [&](int x, int /*y*/, float* out) {
        const float matte = expectedMatte(x, ids);
        out[0] = out[1] = out[2] = matte;
        out[3] = sourceColour()[3]; }, "matte only, to green");
}

TEST_F(NativeCryptomatteTest, PreviewColoursByID)
{
    NodePtr node = makeKeyer(eScenarioObject, kAlpha);
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(setKnobValues(node, kCryptomatteParamPreviewMode, { 1. }));
    const std::vector<std::uint32_t> ids = { idOf(kAlpha) };
    expectRGBA(node, [&](int x, int /*y*/, float* out) {
        Rank ranks[4];
        objectRanks(x, ranks);
        float r = 0.f;
        float g = 0.f;
        float b = 0.f;
        for (int k = 0; k < 4; ++k) {
            r = r + Cryptomatte::previewComponent(ranks[k].id, 1.f) * ranks[k].coverage;
            g = g + Cryptomatte::previewComponent(ranks[k].id, 16.f) * ranks[k].coverage;
            b = b + Cryptomatte::previewComponent(ranks[k].id, 64.f) * ranks[k].coverage;
        }
        const float matte = expectedMatte(x, ids);
        out[0] = matte + r;
        out[1] = matte + g;
        out[2] = b;
        out[3] = matte; }, "preview");
}

TEST_F(NativeCryptomatteTest, PreviewComponentIsTheMantissa)
{
    // 0x3F400000 is 0.75: its frexp() mantissa is 0.75, wrapped to [0, 0.25) it is 0.
    EXPECT_EQ(0.f, Cryptomatte::previewComponent(0x3F400000u, 1.f));
    // 0x3F500000 is 0.8125, whose mantissa wraps to 0.0625; times 2 it wraps to 0.125.
    EXPECT_EQ(0.0625f, Cryptomatte::previewComponent(0x3F500000u, 1.f));
    EXPECT_EQ(0.125f, Cryptomatte::previewComponent(0x3F500000u, 2.f));
    EXPECT_EQ(0.f, Cryptomatte::previewComponent(0u, 1.f));
    EXPECT_EQ(0.f, Cryptomatte::previewComponent(0x7F800000u, 1.f));
}

// The list edit a viewer pick makes.
TEST_F(NativeCryptomatteTest, PickEditsTheMatteList)
{
    const CryptomatteSupport::LayerSet set = objectSet();
    const std::uint32_t alpha = idOf(kAlpha);
    const std::uint32_t beta = idOf(kBeta);
    const std::uint32_t unnamed = 0x3F123456u;
    const std::string unnamedEntry = CryptomatteSupport::formatHashEntry(unnamed);

    EXPECT_EQ(std::string("chars/alpha"), Cryptomatte::editMatteList("", &set, alpha, false, false));
    EXPECT_EQ(std::string("chars/alpha, chars/beta"), Cryptomatte::editMatteList("chars/alpha", &set, beta, false, false));
    EXPECT_EQ(std::string("chars/alpha"), Cryptomatte::editMatteList("chars/alpha", &set, alpha, false, false));
    EXPECT_EQ(std::string("chars/alpha, ") + unnamedEntry, Cryptomatte::editMatteList("chars/alpha", &set, unnamed, false, false));
    EXPECT_EQ(CryptomatteSupport::formatHashEntry(beta), Cryptomatte::editMatteList("", NULL, beta, false, false));
    EXPECT_EQ(std::string("chars/beta"), Cryptomatte::editMatteList("chars/alpha, props/gamma", &set, beta, false, true));

    EXPECT_EQ(std::string("props/gamma"), Cryptomatte::editMatteList("chars/alpha, props/gamma", &set, alpha, true, false));
    EXPECT_EQ(std::string("chars/beta"), Cryptomatte::editMatteList(CryptomatteSupport::formatHashEntry(alpha) + ", chars/beta", &set, alpha, true, false));
    EXPECT_EQ(std::string("chars/*"), Cryptomatte::editMatteList("chars/*", &set, alpha, true, false));
    EXPECT_EQ(std::string("chars/alpha"), Cryptomatte::editMatteList("chars/alpha", &set, 0u, false, false));

    NodePtr node = makeKeyer(eScenarioObject, kAlpha);
    Cryptomatte* effect = cryptomatteOf(node);
    ASSERT_TRUE(effect != NULL);
    effect->applyPickedId(beta, false);
    EXPECT_EQ(std::string("chars/alpha, chars/beta"), matteListOf(node));
    expectAlphaMatte(node, { alpha, beta }, "after the pick");
    effect->applyPickedId(alpha, true);
    EXPECT_EQ(std::string("chars/beta"), matteListOf(node));
    ASSERT_TRUE(setKnobValues(node, kCryptomatteParamSingleSelection, { 1. }));
    effect->applyPickedId(alpha, false);
    EXPECT_EQ(std::string("chars/alpha"), matteListOf(node));
}

TEST_F(NativeCryptomatteTest, PickedRankIdTakesTheHighestCoverage)
{
    const float alpha = CryptomatteSupport::hashToFloat(idOf(kAlpha));
    const float beta = CryptomatteSupport::hashToFloat(idOf(kBeta));
    const float background = 0.f;

    const float split[4] = { alpha, 0.3f, beta, 0.7f };
    EXPECT_EQ(idOf(kBeta), Cryptomatte::pickedRankId(split, 4));
    const float overBackground[4] = { background, 0.9f, alpha, 0.1f };
    EXPECT_EQ(idOf(kAlpha), Cryptomatte::pickedRankId(overBackground, 4));
    const float uncovered[4] = { alpha, 0.f, background, 0.f };
    EXPECT_EQ(0u, Cryptomatte::pickedRankId(uncovered, 4));
    const float twoChannels[2] = { beta, 1.f };
    EXPECT_EQ(idOf(kBeta), Cryptomatte::pickedRankId(twoChannels, 2));
}

// A position set on Pick or Remove reads the Source's ID there on the worker and edits the list.
TEST_F(NativeCryptomatteTest, PickPositionEditsTheMatteList)
{
    NodePtr node = makeKeyer(eScenarioObject, "");
    Cryptomatte* effect = cryptomatteOf(node);
    ASSERT_TRUE(effect != NULL);

    ASSERT_TRUE(pickAndWait(node, kCryptomatteParamPick, 2.5, 4.5));
    EXPECT_EQ(std::string("chars/alpha"), matteListOf(node));
    expectAlphaMatte(node, { idOf(kAlpha) }, "after picking alpha");

    // Column 7 is an edge where beta has the higher coverage, in rank 0.
    ASSERT_TRUE(pickAndWait(node, kCryptomatteParamPick, 7.5, 2.5));
    EXPECT_EQ(std::string("chars/alpha, chars/beta"), matteListOf(node));

    ASSERT_TRUE(pickAndWait(node, kCryptomatteParamRemove, 1.5, 1.5));
    EXPECT_EQ(std::string("chars/beta"), matteListOf(node));

    // Outside the Source there is no ID: nothing changes.
    ASSERT_TRUE(pickAndWait(node, kCryptomatteParamPick, 40.5, 4.5));
    EXPECT_EQ(std::string("chars/beta"), matteListOf(node));

    // Column 6 is an edge where alpha has the higher coverage.
    ASSERT_TRUE(setKnobValues(node, kCryptomatteParamSingleSelection, { 1. }));
    ASSERT_TRUE(pickAndWait(node, kCryptomatteParamPick, 6.5, 3.5));
    EXPECT_EQ(std::string("chars/alpha"), matteListOf(node));
}

TEST_F(NativeCryptomatteTest, PickWithoutManifestAddsTheHash)
{
    NodePtr node = makeKeyer(eScenarioObjectNoManifest, "");
    ASSERT_TRUE(cryptomatteOf(node) != NULL);

    ASSERT_TRUE(pickAndWait(node, kCryptomatteParamPick, 12.5, 4.5));
    EXPECT_EQ(CryptomatteSupport::formatHashEntry(idOf(kBeta)), matteListOf(node));
    expectAlphaMatte(node, { idOf(kBeta) }, "after picking beta by hash");

    ASSERT_TRUE(pickAndWait(node, kCryptomatteParamRemove, 13.5, 4.5));
    EXPECT_EQ(std::string(), matteListOf(node));
}

// Only the last of picks made before any is applied changes the list.
TEST_F(NativeCryptomatteTest, NewerPickSupersedesARunningOne)
{
    NodePtr node = makeKeyer(eScenarioObject, "");
    Cryptomatte* effect = cryptomatteOf(node);
    ASSERT_TRUE(effect != NULL);

    ASSERT_TRUE(setPickPosition(node, kCryptomatteParamPick, 12.5, 4.5));
    ASSERT_TRUE(setPickPosition(node, kCryptomatteParamPick, 2.5, 4.5));
    ASSERT_TRUE(waitForPick(effect));
    EXPECT_EQ(std::string("chars/alpha"), matteListOf(node));
}

// Values set by a script or restored are positions, not picks.
TEST_F(NativeCryptomatteTest, InternalPositionChangeDoesNotPick)
{
    NodePtr node = makeKeyer(eScenarioObject, "");
    Cryptomatte* effect = cryptomatteOf(node);
    ASSERT_TRUE(effect != NULL);
    KnobDouble* pick = dynamic_cast<KnobDouble*>(node->getKnobByName(kCryptomatteParamPick).get());
    ASSERT_TRUE(pick != NULL);

    pick->setValues(2.5, 4.5, ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
    EXPECT_FALSE(effect->isPickPending());
    EXPECT_EQ(std::string(), matteListOf(node));
}
