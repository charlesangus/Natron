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

#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include <ofxImageEffect.h>
#include <ofxNatron.h>

#include "BaseTest.h"
#include "RawFixtures.h"
#include "RawNeuralDenoiseModels.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/DenoiseProfiled.h"
#include "Engine/Nodes/Raw/RawColorCalibration.h"
#include "Engine/Nodes/Raw/RawDemosaic.h"
#include "Engine/Nodes/Raw/RawDevelop.h"
#include "Engine/Nodes/Raw/RawHighlights.h"
#include "Engine/Nodes/Raw/RawInputColor.h"
#include "Engine/Nodes/Raw/RawNeuralDenoise.h"
#include "Engine/Nodes/Raw/RawPrepare.h"
#include "Engine/Nodes/Raw/RawTemperature.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kRawPath = "/shots/raw/IMG_0001.CR2";

// Whether every value of every int, choice, bool and double knob of a matches b's knob of the
// same name, reporting each difference as a test failure.
void
expectSameKnobValues(const NodePtr& a,
                     const NodePtr& b)
{
    const EffectInstancePtr effectB = b->getEffectInstance();
    for (const KnobIPtr& knob : a->getEffectInstance()->getKnobs()) {
        const KnobIPtr other = effectB->getKnobByName(knob->getName());
        EXPECT_TRUE(bool(other)) << a->getPluginID() << "." << knob->getName();
        if (!other) {
            continue;
        }
        for (int d = 0; d < knob->getDimension(); ++d) {
            if (const std::shared_ptr<Knob<int>> i = std::dynamic_pointer_cast<Knob<int>>(knob)) {
                EXPECT_EQ(i->getValue(d), std::dynamic_pointer_cast<Knob<int>>(other)->getValue(d)) << a->getPluginID() << "." << knob->getName() << "[" << d << "]";
            } else if (const std::shared_ptr<Knob<bool>> v = std::dynamic_pointer_cast<Knob<bool>>(knob)) {
                EXPECT_EQ(v->getValue(d), std::dynamic_pointer_cast<Knob<bool>>(other)->getValue(d)) << a->getPluginID() << "." << knob->getName() << "[" << d << "]";
            } else if (const std::shared_ptr<Knob<double>> x = std::dynamic_pointer_cast<Knob<double>>(knob)) {
                const double va = x->getValue(d);
                const double vb = std::dynamic_pointer_cast<Knob<double>>(other)->getValue(d);
                EXPECT_TRUE((va == vb) || ((va != va) && (vb != vb))) << a->getPluginID() << "." << knob->getName() << "[" << d << "]: " << va << " vs " << vb;
            }
        }
    }
}

std::map<std::string, int>
countByPlugin(const ProjectPtr& project)
{
    std::map<std::string, int> counts;

    for (const NodePtr& node : project->getNodes()) {
        ++counts[node->getPluginID()];
    }

    return counts;
}
} // namespace

class RawDevelopTest
    : public BaseTest {
protected:
    NodePtr createRawRead()
    {
        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_READ));

        EXPECT_TRUE(bool(read));
        if (read) {
            KnobFilePtr file = read->getEffectInstance()->getKnobByNameAndType<KnobFile>(kOfxImageEffectFileParamName);
            EXPECT_TRUE(bool(file));
            if (file) {
                file->setValue(std::string(kRawPath));
            }
        }

        return read;
    }
};

TEST_F(RawDevelopTest, BuildsTheSixNodesInOrderInABackdrop)
{
    NodePtr read = createRawRead();
    ASSERT_TRUE(bool(read));
    EXPECT_EQ(eDataKindRaw, read->getEffectiveOutputDataKind());

    const RawDevelop::Chain chain = RawDevelop::buildChain(read);
    ASSERT_TRUE(chain.complete());

    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWPREPARE), chain.prepare->getPluginID());
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWTEMPERATURE), chain.temperature->getPluginID());
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWHIGHLIGHTS), chain.highlights->getPluginID());
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWDEMOSAIC), chain.demosaic->getPluginID());
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWINPUTCOLOR), chain.inputColor->getPluginID());
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWCOLORCALIBRATION), chain.colorCalibration->getPluginID());
    EXPECT_EQ(std::string(PLUGINID_NATRON_BACKDROP), chain.backdrop->getPluginID());
    EXPECT_EQ(std::string(kRawDevelopBackdropName), chain.backdrop->getScriptName());

    EXPECT_EQ(read, chain.prepare->getInput(0));
    EXPECT_EQ(chain.prepare, chain.temperature->getInput(0));
    EXPECT_EQ(chain.temperature, chain.highlights->getInput(0));
    EXPECT_EQ(chain.highlights, chain.demosaic->getInput(0));
    EXPECT_EQ(chain.demosaic, chain.inputColor->getInput(0));
    EXPECT_EQ(chain.inputColor, chain.colorCalibration->getInput(0));
    EXPECT_EQ(eDataKindImage, chain.inputColor->getEffectiveOutputDataKind());
    EXPECT_EQ(eDataKindImage, chain.colorCalibration->getEffectiveOutputDataKind());

    // Loose nodes in the Read's own group, not a group of their own.
    for (const NodePtr& node : { chain.prepare, chain.temperature, chain.highlights, chain.demosaic, chain.inputColor, chain.colorCalibration, chain.backdrop }) {
        EXPECT_EQ(read->getGroup(), node->getGroup());
    }

    // Every node at its defaults, which are darktable's under its scene-referred workflow.
    EXPECT_EQ((int)eRawTemperatureModeAsShotToReference, chain.temperature->getEffectInstance()->getKnobByNameAndType<KnobChoice>(kRawTemperatureParamMode)->getValue());
    EXPECT_EQ((int)eRawHighlightsModeOpposed, chain.highlights->getEffectInstance()->getKnobByNameAndType<KnobChoice>(kRawHighlightsParamMode)->getValue());
    EXPECT_EQ((int)eRawDemosaicBayerRCD, chain.demosaic->getEffectInstance()->getKnobByNameAndType<KnobChoice>(kRawDemosaicParamBayerMethod)->getValue());
    EXPECT_EQ((int)eRawDemosaicXTransMarkesteijn1, chain.demosaic->getEffectInstance()->getKnobByNameAndType<KnobChoice>(kRawDemosaicParamXTransMethod)->getValue());
}

// The developRAWDenoise preference puts DenoiseProfiled where darktable's pipe runs its denoise
// (profiled): on camera RGB, after the demosaic and before the input colour profile.
TEST_F(RawDevelopTest, DenoisePreferenceInsertsDenoiseProfiledAfterTheDemosaic)
{
    KnobBoolPtr preference = appPTR->getCurrentSettings()->getKnobByNameAndType<KnobBool>("developRAWDenoise");
    ASSERT_TRUE(bool(preference));
    EXPECT_FALSE(preference->getDefaultValue(0));
    EXPECT_FALSE(appPTR->getCurrentSettings()->isDevelopRawDenoiseEnabled());

    NodePtr plainRead = createRawRead();
    ASSERT_TRUE(bool(plainRead));
    const RawDevelop::Chain plain = RawDevelop::buildChain(plainRead);
    ASSERT_TRUE(plain.complete());
    EXPECT_FALSE(bool(plain.denoise));
    EXPECT_EQ(plain.demosaic, plain.inputColor->getInput(0));

    preference->setValue(true);
    NodePtr read = createRawRead();
    RawDevelop::Chain chain;
    if (read) {
        chain = RawDevelop::buildChain(read);
    }
    preference->setValue(false);
    ASSERT_TRUE(bool(read));
    ASSERT_TRUE(chain.complete());
    ASSERT_TRUE(bool(chain.denoise));

    EXPECT_EQ(std::string(PLUGINID_NATRON_DENOISEPROFILED), chain.denoise->getPluginID());
    EXPECT_EQ(chain.highlights, chain.demosaic->getInput(0));
    EXPECT_EQ(chain.demosaic, chain.denoise->getInput(0));
    EXPECT_EQ(chain.denoise, chain.inputColor->getInput(0));
    EXPECT_EQ(chain.inputColor, chain.colorCalibration->getInput(0));
    EXPECT_EQ(read->getGroup(), chain.denoise->getGroup());
}

// The chain built with nothing to see or undo is the interactive one, node for node and knob for
// knob, without the backdrop or a node interface.
TEST_F(RawDevelopTest, TheHeadlessChainIsTheInteractiveOneWithoutTheBackdrop)
{
    NodePtr interactiveRead = createRawRead();
    ASSERT_TRUE(bool(interactiveRead));
    const RawDevelop::Chain interactive = RawDevelop::buildChain(interactiveRead);
    ASSERT_TRUE(interactive.complete());

    const std::map<std::string, int> before = countByPlugin(getApp()->getProject());
    NodePtr read = createRawRead();
    ASSERT_TRUE(bool(read));
    const RawDevelop::Chain chain = RawDevelop::buildHeadlessChain(read, false);
    ASSERT_TRUE(chain.hasDevelopNodes());
    EXPECT_FALSE(chain.complete());
    EXPECT_FALSE(bool(chain.backdrop));
    EXPECT_FALSE(bool(chain.denoise));
    const std::map<std::string, int> after = countByPlugin(getApp()->getProject());
    EXPECT_EQ(before.at(PLUGINID_NATRON_BACKDROP), after.at(PLUGINID_NATRON_BACKDROP));

    const std::vector<std::pair<NodePtr, NodePtr>> pairs = {
        { interactive.prepare, chain.prepare },
        { interactive.temperature, chain.temperature },
        { interactive.highlights, chain.highlights },
        { interactive.demosaic, chain.demosaic },
        { interactive.inputColor, chain.inputColor },
        { interactive.colorCalibration, chain.colorCalibration },
    };
    NodePtr previous = read;
    for (const std::pair<NodePtr, NodePtr>& pair : pairs) {
        EXPECT_EQ(pair.first->getPluginID(), pair.second->getPluginID());
        EXPECT_EQ(previous, pair.second->getInput(0)) << pair.second->getPluginID();
        EXPECT_EQ(read->getGroup(), pair.second->getGroup()) << pair.second->getPluginID();
        EXPECT_FALSE(bool(pair.second->getNodeGui())) << pair.second->getPluginID();
        EXPECT_TRUE(pair.second->isPartOfProject()) << pair.second->getPluginID();
        expectSameKnobValues(pair.first, pair.second);
        previous = pair.second;
    }
    EXPECT_EQ(eDataKindImage, chain.colorCalibration->getEffectiveOutputDataKind());
}

TEST_F(RawDevelopTest, TheHeadlessChainFollowsTheDenoisePreference)
{
    KnobBoolPtr preference = appPTR->getCurrentSettings()->getKnobByNameAndType<KnobBool>("developRAWDenoise");
    ASSERT_TRUE(bool(preference));
    preference->setValue(true);
    NodePtr read = createRawRead();
    RawDevelop::Chain chain;
    if (read) {
        chain = RawDevelop::buildHeadlessChain(read, false);
    }
    preference->setValue(false);
    ASSERT_TRUE(bool(read));
    ASSERT_TRUE(chain.hasDevelopNodes());
    ASSERT_TRUE(bool(chain.denoise));
    EXPECT_EQ(std::string(PLUGINID_NATRON_DENOISEPROFILED), chain.denoise->getPluginID());
    EXPECT_EQ(chain.demosaic, chain.denoise->getInput(0));
    EXPECT_EQ(chain.denoise, chain.inputColor->getInput(0));
}

// A caller that wants the plain chain gets it whatever the preferences say.
TEST_F(RawDevelopTest, TheHeadlessChainCanIgnoreThePreferences)
{
    KnobBoolPtr denoise = appPTR->getCurrentSettings()->getKnobByNameAndType<KnobBool>("developRAWDenoise");
    ASSERT_TRUE(bool(denoise));
    KnobChoicePtr demosaic = appPTR->getCurrentSettings()->getKnobByNameAndType<KnobChoice>("developRAWDemosaic");
    ASSERT_TRUE(bool(demosaic));
    denoise->setValue(true);
    NodePtr plainRead = createRawRead();
    NodePtr followRead = createRawRead();
    RawDevelop::Chain plain;
    RawDevelop::Chain follow;
    if (plainRead && followRead) {
        demosaic->setValue(1);
        plain = RawDevelop::buildHeadlessChain(plainRead, false, false);
        demosaic->setValue(0);
        follow = RawDevelop::buildHeadlessChain(followRead, false, true);
    }
    demosaic->setValue(0);
    denoise->setValue(false);
    ASSERT_TRUE(bool(plainRead));
    ASSERT_TRUE(bool(followRead));

    ASSERT_TRUE(plain.hasDevelopNodes());
    EXPECT_FALSE(bool(plain.denoise));
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWDEMOSAIC), plain.demosaic->getPluginID());
    EXPECT_EQ(plain.demosaic, plain.inputColor->getInput(0));

    ASSERT_TRUE(follow.hasDevelopNodes());
    ASSERT_TRUE(bool(follow.denoise));
    EXPECT_EQ(std::string(PLUGINID_NATRON_DENOISEPROFILED), follow.denoise->getPluginID());
    EXPECT_EQ(follow.denoise, follow.inputColor->getInput(0));
}

// A preview graph's chain: internal nodes, under an internal Read, that a save never writes.
TEST_F(RawDevelopTest, AnOutOfProjectHeadlessChainIsNotSaved)
{
    CreateNodeArgs args(PLUGINID_NATRON_READ, getApp()->getProject());
    args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
    args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
    args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    NodePtr read = getApp()->createNode(args);
    ASSERT_TRUE(bool(read));
    KnobFilePtr file = read->getEffectInstance()->getKnobByNameAndType<KnobFile>(kOfxImageEffectFileParamName);
    ASSERT_TRUE(bool(file));
    file->setValue(std::string(kRawPath));

    const RawDevelop::Chain chain = RawDevelop::buildHeadlessChain(read, true);
    ASSERT_TRUE(chain.hasDevelopNodes());
    EXPECT_FALSE(bool(chain.backdrop));
    for (const NodePtr& node : { chain.prepare, chain.temperature, chain.highlights, chain.demosaic, chain.inputColor, chain.colorCalibration }) {
        EXPECT_FALSE(node->isPartOfProject()) << node->getPluginID();
        EXPECT_FALSE(bool(node->getNodeGui())) << node->getPluginID();
    }

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    QString saved;
    ProjectPtr project = getApp()->getProject();
    ASSERT_TRUE(project->saveProject(dirPath, QString::fromUtf8("preview.ntp"), &saved));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, QString::fromUtf8("preview.ntp")));
    const std::map<std::string, int> counts = countByPlugin(project);
    EXPECT_EQ(0u, counts.count(PLUGINID_NATRON_READ));
    EXPECT_EQ(0u, counts.count(PLUGINID_NATRON_RAWPREPARE));
    EXPECT_EQ(0u, counts.count(PLUGINID_NATRON_RAWCOLORCALIBRATION));
}

// Only a node the user creates in the interface asks for the chain: never Python's createNode(),
// which is silent, nor a project load or a paste, which carry a serialization.
TEST_F(RawDevelopTest, OnlyInteractiveCreationAsksForTheChain)
{
    CreateNodeArgs interactive(PLUGINID_NATRON_READ, getApp()->getProject());
    EXPECT_TRUE(RawDevelop::isInteractiveArgs(interactive));

    CreateNodeArgs python(PLUGINID_NATRON_READ, getApp()->getProject());
    python.setProperty<bool>(kCreateNodeArgsPropSilent, true);
    EXPECT_FALSE(RawDevelop::isInteractiveArgs(python));

    CreateNodeArgs loaded(PLUGINID_NATRON_READ, getApp()->getProject());
    loaded.setProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization, std::make_shared<Serialization::NodeSerialization>());
    EXPECT_FALSE(RawDevelop::isInteractiveArgs(loaded));

    CreateNodeArgs preview(PLUGINID_NATRON_READ, getApp()->getProject());
    preview.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
    EXPECT_FALSE(RawDevelop::isInteractiveArgs(preview));

    // This application has no interface, so even the interface's arguments ask for nothing.
    EXPECT_FALSE(RawDevelop::isInteractiveCreation(getApp(), interactive));
    const std::map<std::string, int> before = countByPlugin(getApp()->getProject());
    NodePtr read = createRawRead();
    ASSERT_TRUE(bool(read));
    const std::map<std::string, int> after = countByPlugin(getApp()->getProject());
    EXPECT_EQ(0u, after.count(PLUGINID_NATRON_RAWPREPARE));
    EXPECT_EQ(before.size() + 1, after.size());
}

TEST_F(RawDevelopTest, LoadingASavedProjectDoesNotAddASecondChain)
{
    NodePtr read = createRawRead();
    ASSERT_TRUE(bool(read));
    ASSERT_TRUE(RawDevelop::buildChain(read).complete());

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    QString saved;
    ProjectPtr project = getApp()->getProject();
    ASSERT_TRUE(project->saveProject(dirPath, QString::fromUtf8("develop.ntp"), &saved));
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, QString::fromUtf8("develop.ntp")));

    std::map<std::string, int> counts = countByPlugin(project);
    EXPECT_EQ(1, counts[PLUGINID_NATRON_READ]);
    EXPECT_EQ(1, counts[PLUGINID_NATRON_RAWPREPARE]);
    EXPECT_EQ(1, counts[PLUGINID_NATRON_RAWTEMPERATURE]);
    EXPECT_EQ(1, counts[PLUGINID_NATRON_RAWHIGHLIGHTS]);
    EXPECT_EQ(1, counts[PLUGINID_NATRON_RAWDEMOSAIC]);
    EXPECT_EQ(1, counts[PLUGINID_NATRON_RAWINPUTCOLOR]);
    EXPECT_EQ(1, counts[PLUGINID_NATRON_RAWCOLORCALIBRATION]);
    EXPECT_EQ(1, counts[PLUGINID_NATRON_BACKDROP]);
}

// RawTemperature defaults to As Shot to Reference wherever it is created, darktable's default
// under its default scene-referred workflow, not only in the Develop chain.
TEST_F(RawDevelopTest, AFreshRawTemperatureDefaultsToAsShotToReference)
{
    NodePtr temperature = createNode(QString::fromUtf8(PLUGINID_NATRON_RAWTEMPERATURE));
    ASSERT_TRUE(bool(temperature));
    KnobChoicePtr mode = temperature->getEffectInstance()->getKnobByNameAndType<KnobChoice>(kRawTemperatureParamMode);
    ASSERT_TRUE(bool(mode));
    EXPECT_EQ((int)eRawTemperatureModeAsShotToReference, mode->getValue());
    EXPECT_EQ((int)eRawTemperatureModeAsShotToReference, mode->getDefaultValue(0));
}

// Without an interface every node is 0 x 0 at the origin, so the layout buildChain() applies is
// checked on its own, with the sizes a node graph gives.
TEST_F(RawDevelopTest, TheLayoutKeepsTheSixNodesInOrderInsideTheBackdrop)
{
    const double readX = 100., readY = -40., readW = 104., readH = 34.;
    const std::vector<RawDevelop::NodeSize> sizes = { { 104., 34. }, { 120., 34. }, { 104., 50. }, { 104., 34. }, { 140., 34. }, { 150., 40. } };
    const RawDevelop::ChainLayout layout = RawDevelop::layoutChain(readX, readY, readW, readH, sizes);

    ASSERT_EQ(sizes.size(), layout.nodes.size());
    const RawDevelop::GraphRect& b = layout.backdrop;
    // Below the Read, which stays outside.
    EXPECT_GE(b.y, readY + readH);
    for (std::size_t i = 0; i < layout.nodes.size(); ++i) {
        const RawDevelop::GraphRect& n = layout.nodes[i];
        EXPECT_EQ(sizes[i].width, n.width) << i;
        EXPECT_EQ(sizes[i].height, n.height) << i;
        // Inside the backdrop, under its title bar.
        EXPECT_GT(n.y, b.y) << i;
        EXPECT_GE(n.x, b.x) << i;
        EXPECT_LE(n.x + n.width, b.x + b.width) << i;
        EXPECT_LE(n.y + n.height, b.y + b.height) << i;
        // Centred under the Read.
        EXPECT_DOUBLE_EQ(readX + readW / 2., n.x + n.width / 2.) << i;
        // Each below the one before, without overlapping it.
        if (i > 0) {
            const RawDevelop::GraphRect& above = layout.nodes[i - 1];
            EXPECT_GT(n.y, above.y + above.height) << i;
        }
    }
}

class RawDevelopDemosaicTest
    : public BaseTest {
protected:
    void SetUp() override
    {
        BaseTest::SetUp();
        _models.reset(new RawNeuralDenoiseModels);
        ASSERT_TRUE(_models->valid());
    }

    void TearDown() override
    {
        // The nodes refer to the model manager, so they go first.
        if (getApp()) {
            getApp()->getProject()->reset(false, true);
        }
        _models.reset();
        setNeural(false);
        setDenoise(false);
        BaseTest::TearDown();
    }

    static void setNeural(bool neural)
    {
        appPTR->getCurrentSettings()->getKnobByNameAndType<KnobChoice>("developRAWDemosaic")->setValue(neural ? 1 : 0);
    }

    static void setDenoise(bool denoise)
    {
        appPTR->getCurrentSettings()->getKnobByNameAndType<KnobBool>("developRAWDenoise")->setValue(denoise);
    }

    // The plug-in in the demosaic slot of the chain built under a Read of fixture.
    std::string demosaicOf(const RawFixture& fixture)
    {
        return chainOf(fixture, nullptr);
    }

    // As demosaicOf(), also reporting whether the chain has a DenoiseProfiled node.
    std::string chainOf(const RawFixture& fixture, bool* hasDenoise, bool headless = false)
    {
        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_READ));
        EXPECT_TRUE(bool(read));
        if (!read) {
            return std::string();
        }
        KnobFilePtr file = read->getEffectInstance()->getKnobByNameAndType<KnobFile>(kOfxImageEffectFileParamName);
        EXPECT_TRUE(bool(file));
        if (!file) {
            return std::string();
        }
        file->setValue(fixture.path());
        const RawDevelop::Chain chain = headless ? RawDevelop::buildHeadlessChain(read, false) : RawDevelop::buildChain(read);
        EXPECT_TRUE(chain.hasDevelopNodes()) << fixture.file;
        EXPECT_EQ(!headless, bool(chain.backdrop)) << fixture.file;
        if (!chain.hasDevelopNodes()) {
            return std::string();
        }
        EXPECT_EQ(chain.highlights, chain.demosaic->getInput(0)) << fixture.file;
        if (chain.denoise) {
            EXPECT_EQ(chain.demosaic, chain.denoise->getInput(0)) << fixture.file;
            EXPECT_EQ(chain.denoise, chain.inputColor->getInput(0)) << fixture.file;
        } else {
            EXPECT_EQ(chain.demosaic, chain.inputColor->getInput(0)) << fixture.file;
        }

        if (hasDenoise) {
            *hasDenoise = bool(chain.denoise);
        }

        return chain.demosaic->getPluginID();
    }

    std::unique_ptr<RawNeuralDenoiseModels> _models;
};

TEST_F(RawDevelopDemosaicTest, ThePreferenceIsClassicByDefault)
{
    KnobChoicePtr preference = appPTR->getCurrentSettings()->getKnobByNameAndType<KnobChoice>("developRAWDemosaic");
    ASSERT_TRUE(bool(preference));
    EXPECT_EQ("Develop RAW Demosaic", preference->getLabel());
    EXPECT_EQ(0, preference->getDefaultValue(0));
    EXPECT_FALSE(appPTR->getCurrentSettings()->isDevelopRawNeuralDemosaic());
}

TEST_F(RawDevelopDemosaicTest, ClassicBuildsRawDemosaicForBothMosaics)
{
    std::string error;
    ASSERT_TRUE(_models->install(&error)) << error;
    setNeural(false);
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWDEMOSAIC), demosaicOf(bayerFixture()));
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWDEMOSAIC), demosaicOf(xtransFixture()));
}

TEST_F(RawDevelopDemosaicTest, NeuralBuildsRawNeuralDenoiseForBayerOnly)
{
    std::string error;
    ASSERT_TRUE(_models->install(&error)) << error;
    setNeural(true);
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWNEURALDENOISE), demosaicOf(bayerFixture()));
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWDEMOSAIC), demosaicOf(xtransFixture()));
}

TEST_F(RawDevelopDemosaicTest, NeuralWithoutTheModelBuildsRawDemosaic)
{
    setNeural(true);
    ASSERT_FALSE(_models->installed(RawNeuralDenoiseModels::kMatchGain));
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWDEMOSAIC), demosaicOf(bayerFixture()));
}

TEST_F(RawDevelopDemosaicTest, NeuralDemosaicLeavesOutDenoiseProfiledEvenWithTheDenoisePreference)
{
    std::string error;
    ASSERT_TRUE(_models->install(&error)) << error;
    setDenoise(true);
    bool hasDenoise = true;

    setNeural(true);
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWNEURALDENOISE), chainOf(bayerFixture(), &hasDenoise));
    EXPECT_FALSE(hasDenoise);

    setNeural(false);
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWDEMOSAIC), chainOf(bayerFixture(), &hasDenoise));
    EXPECT_TRUE(hasDenoise);
}

TEST_F(RawDevelopDemosaicTest, TheHeadlessChainPicksTheSameDemosaicAndDenoise)
{
    std::string error;
    ASSERT_TRUE(_models->install(&error)) << error;
    setDenoise(true);
    bool hasDenoise = true;

    setNeural(true);
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWNEURALDENOISE), chainOf(bayerFixture(), &hasDenoise, true));
    EXPECT_FALSE(hasDenoise);
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWDEMOSAIC), chainOf(xtransFixture(), &hasDenoise, true));
    EXPECT_TRUE(hasDenoise);

    setNeural(false);
    EXPECT_EQ(std::string(PLUGINID_NATRON_RAWDEMOSAIC), chainOf(bayerFixture(), &hasDenoise, true));
    EXPECT_TRUE(hasDenoise);
}
