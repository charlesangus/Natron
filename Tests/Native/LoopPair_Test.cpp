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
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Loop/GeoForEachBegin.h"
#include "Engine/Nodes/Loop/GeoForEachEnd.h"
#include "Engine/Nodes/Loop/GeoSolverBegin.h"
#include "Engine/Nodes/Loop/GeoSolverEnd.h"
#include "Engine/Nodes/Loop/LoopBegin.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/Loop/LoopPair.h"
#include "Engine/Nodes/Particles/ParticleEmit.h"
#include "Engine/Nodes/Particles/ParticleEmitImage.h"
#include "Engine/Nodes/Particles/ParticleSolverBegin.h"
#include "Engine/Nodes/Particles/ParticleSolverEnd.h"
#include "Engine/Project.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"

NATRON_NAMESPACE_USING

namespace {

struct ExpectedPair {
    std::string name;
    std::string beginPluginID;
    std::string endPluginID;
};

void
PrintTo(const ExpectedPair& pair, std::ostream* os)
{
    *os << pair.name;
}

bool
endIsPairedTo(const ExpectedPair& pair, const NodePtr& begin, const NodePtr& end)
{
    const EffectInstancePtr effect = end->getEffectInstance();
    if (pair.name == "GeoForEach") {
        return GeoForEachEnd::pairedEndOf(begin).get() == effect.get();
    }
    if ((pair.name == "GeoSolver") || (pair.name == "ParticleSolver")) {
        return GeoSolverEnd::pairedEndOf(begin).get() == effect.get();
    }

    return LoopEnd::pairedEndOf(begin).get() == effect.get();
}

// The node the End is wired to: the Begin, or the body a kind builds between them.
NodePtr
bodyOf(const LoopPairNodes& nodes)
{
    return nodes.built.empty() ? nodes.begin : nodes.built.front();
}

class StepRecorder
    : public UndoRecorderI {
public:
    StepRecorder()
        : UndoRecorderI()
        , depth(0)
        , serial(0)
        , stepTexts()
        , commands()
    {
    }

    virtual void openStep(const std::string& text) OVERRIDE FINAL
    {
        if (depth++ == 0) {
            ++serial;
            stepTexts.push_back(text);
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
    std::vector<std::string> stepTexts;
    std::vector<UndoCommandPtr> commands;
};

class LoopPairFixture
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            appPTR->removeAllCacheEntriesForHolder(it->get(), true);
            (*it)->destroyNode(false, false);
        }
        _nodes.clear();
        BaseTest::TearDown();
    }

    LoopPairNodes create(const LoopPairKind& kind,
                         const NodePtr& source = NodePtr())
    {
        NodeCollectionPtr project = getApp()->getProject();
        const auto makeArgs = [&project](CreateNodeArgs& args) {
            args.setProperty<NodeCollectionPtr>(kCreateNodeArgsPropGroupContainer, project);
            args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
            args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
            args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
            args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        };
        LoopPairNodes nodes = createLoopPair(getApp(), kind, makeArgs, source);
        for (const NodePtr& node : nodes.built) {
            _nodes.push_back(node);
        }
        if (nodes.end) {
            _nodes.push_back(nodes.end);
        }
        if (nodes.begin) {
            _nodes.push_back(nodes.begin);
        }

        return nodes;
    }

    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != NULL) << pluginID;
        if (node) {
            _nodes.push_front(node);
        }

        return node;
    }

    void destroy(const NodePtr& node)
    {
        _nodes.remove(node);
        appPTR->removeAllCacheEntriesForHolder(node.get(), true);
        // Without blocking, a node still processing leaves the collection only once an event loop runs.
        node->destroyNode(true, false);
    }

    NodesList _nodes;
};

class LoopPairTest
    : public LoopPairFixture,
      public ::testing::WithParamInterface<ExpectedPair> {
};

class ParticleSolverPair
    : public LoopPairFixture {
protected:
    virtual void TearDown() OVERRIDE
    {
        getApp()->setUndoRecorder(UndoRecorderPtr());
        LoopPairFixture::TearDown();
    }

    const LoopPairKind& kind() const
    {
        const LoopPairKind* found = findLoopPairKind("ParticleSolver");

        EXPECT_TRUE(found != nullptr);

        return *found;
    }

    static std::string loopNameOf(const NodePtr& end)
    {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(end->getKnobByName(kGeoSolverEndParamLoopName));

        return knob ? knob->getValue() : std::string();
    }

    static int spaceOf(const NodePtr& end)
    {
        KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(end->getKnobByName(kParticleSolverEndParamSpace));

        return knob ? knob->getValue() : -1;
    }
};

TEST_P(LoopPairTest, TheKindIsListedWithItsBeginAndEnd)
{
    const LoopPairKind* kind = findLoopPairKind(GetParam().name);

    ASSERT_TRUE(kind != nullptr);
    EXPECT_EQ(GetParam().beginPluginID, std::string(kind->beginPluginID));
    EXPECT_EQ(GetParam().endPluginID, std::string(kind->endPluginID));
}

TEST_P(LoopPairTest, CreatesAPairedBeginAndEnd)
{
    const LoopPairKind* kind = findLoopPairKind(GetParam().name);
    ASSERT_TRUE(kind != nullptr);

    LoopPairNodes nodes = create(*kind);

    ASSERT_TRUE(nodes.begin != nullptr);
    ASSERT_TRUE(nodes.end != nullptr);
    EXPECT_EQ(GetParam().beginPluginID, nodes.begin->getPluginID());
    EXPECT_EQ(GetParam().endPluginID, nodes.end->getPluginID());
    EXPECT_TRUE(nodes.begin->getGroup() == getApp()->getProject());
    EXPECT_TRUE(nodes.end->getGroup() == getApp()->getProject());
    EXPECT_TRUE(nodes.end->getInput(0) == bodyOf(nodes));
    if (!nodes.built.empty()) {
        EXPECT_TRUE(bodyOf(nodes)->getInput(0) == nodes.begin);
    }
    EXPECT_TRUE(nodes.begin->getInput(0) == nullptr);
    EXPECT_TRUE(endIsPairedTo(GetParam(), nodes.begin, nodes.end));
}

TEST_P(LoopPairTest, TheEndIsPlacedBelowTheBegin)
{
    const LoopPairKind* kind = findLoopPairKind(GetParam().name);
    ASSERT_TRUE(kind != nullptr);

    LoopPairNodes nodes = create(*kind);
    ASSERT_TRUE(nodes.begin != nullptr);
    ASSERT_TRUE(nodes.end != nullptr);

    double beginX, beginY, beginWidth, beginHeight, endX, endY;
    nodes.begin->getPosition(&beginX, &beginY);
    nodes.begin->getSize(&beginWidth, &beginHeight);
    nodes.end->getPosition(&endX, &endY);
    EXPECT_GT(endY, beginY + beginHeight);
}

TEST_P(LoopPairTest, TwoPairsAreEachPairedToTheirOwnBegin)
{
    const LoopPairKind* kind = findLoopPairKind(GetParam().name);
    ASSERT_TRUE(kind != nullptr);

    LoopPairNodes first = create(*kind);
    LoopPairNodes second = create(*kind);
    ASSERT_TRUE(first.end != nullptr);
    ASSERT_TRUE(second.end != nullptr);

    EXPECT_TRUE(second.end->getInput(0) == bodyOf(second));
    EXPECT_TRUE(endIsPairedTo(GetParam(), first.begin, first.end));
    EXPECT_TRUE(endIsPairedTo(GetParam(), second.begin, second.end));
    EXPECT_NE(first.begin->getScriptName(), second.begin->getScriptName());
}

INSTANTIATE_TEST_CASE_P(Kinds, LoopPairTest, ::testing::Values(ExpectedPair { "GeoForEach", PLUGINID_NATRON_GEOFOREACHBEGIN, PLUGINID_NATRON_GEOFOREACHEND }, ExpectedPair { "GeoSolver", PLUGINID_NATRON_GEOSOLVERBEGIN, PLUGINID_NATRON_GEOSOLVEREND }, ExpectedPair { "Loop", PLUGINID_NATRON_LOOPBEGIN, PLUGINID_NATRON_LOOPEND }, ExpectedPair { "ParticleSolver", PLUGINID_NATRON_PARTICLESOLVERBEGIN, PLUGINID_NATRON_PARTICLESOLVEREND }));

TEST(LoopPairKinds, ListsEachKindOnce)
{
    EXPECT_EQ(4u, loopPairKinds().size());
    for (const LoopPairKind& kind : loopPairKinds()) {
        EXPECT_TRUE(findLoopPairKind(kind.name) == &kind) << kind.name;
    }
}

TEST(LoopPairKinds, AnUnknownNameIsNoKind)
{
    EXPECT_TRUE(findLoopPairKind("GeoForEachBegin") == nullptr);
    EXPECT_TRUE(findLoopPairKind("") == nullptr);
}

TEST_F(ParticleSolverPair, WithoutASourceTheEmitterStillSitsBetween)
{
    LoopPairNodes nodes = create(kind());
    ASSERT_TRUE(nodes.begin != NULL);
    ASSERT_TRUE(nodes.end != NULL);
    ASSERT_EQ(1u, nodes.built.size());

    const NodePtr emitter = nodes.built.front();
    EXPECT_EQ(std::string(PLUGINID_NATRON_PARTICLEEMIT), emitter->getPluginID());
    EXPECT_TRUE(emitter->getInput(0) == nodes.begin);
    EXPECT_TRUE(emitter->getInput(1) == nullptr);
    EXPECT_TRUE(nodes.end->getInput(0) == emitter);
    EXPECT_TRUE(nodes.begin->getInput(0) == nullptr);
    EXPECT_EQ((int)eGeoParticleSpace3D, spaceOf(nodes.end));
}

TEST_F(ParticleSolverPair, AGeometrySourceFeedsTheEmittersSource)
{
    NodePtr grid = add(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(grid != NULL);

    LoopPairNodes nodes = create(kind(), grid);
    ASSERT_TRUE(nodes.end != NULL);
    ASSERT_EQ(1u, nodes.built.size());

    const NodePtr emitter = nodes.built.front();
    EXPECT_EQ(std::string(PLUGINID_NATRON_PARTICLEEMIT), emitter->getPluginID());
    EXPECT_TRUE(emitter->getInput(0) == nodes.begin);
    EXPECT_TRUE(emitter->getInput(1) == grid);
    EXPECT_TRUE(nodes.end->getInput(0) == emitter);
    EXPECT_TRUE(nodes.begin->getInput(0) == nullptr);
    EXPECT_EQ((int)eGeoParticleSpace3D, spaceOf(nodes.end));
    EXPECT_TRUE(endIsPairedTo(ExpectedPair { "ParticleSolver", PLUGINID_NATRON_PARTICLESOLVERBEGIN, PLUGINID_NATRON_PARTICLESOLVEREND },
                              nodes.begin, nodes.end));

    double sourceX, sourceY, beginX, beginY, emitterX, emitterY, endX, endY;
    grid->getPosition(&sourceX, &sourceY);
    nodes.begin->getPosition(&beginX, &beginY);
    emitter->getPosition(&emitterX, &emitterY);
    nodes.end->getPosition(&endX, &endY);
    EXPECT_GT(beginY, sourceY);
    EXPECT_GT(emitterY, beginY);
    EXPECT_GT(endY, emitterY);
}

TEST_F(ParticleSolverPair, AnImageSourceGivesAnImageEmitterAndA2DEnd)
{
    NodePtr constant = add(PLUGINID_NATRON_CONSTANT);
    ASSERT_TRUE(constant != NULL);

    LoopPairNodes nodes = create(kind(), constant);
    ASSERT_TRUE(nodes.end != NULL);
    ASSERT_EQ(1u, nodes.built.size());

    const NodePtr emitter = nodes.built.front();
    EXPECT_EQ(std::string(PLUGINID_NATRON_PARTICLEEMITIMAGE), emitter->getPluginID());
    EXPECT_TRUE(emitter->getInput(0) == nodes.begin);
    EXPECT_TRUE(emitter->getInput(1) == constant);
    EXPECT_TRUE(nodes.end->getInput(0) == emitter);
    EXPECT_EQ((int)eGeoParticleSpace2D, spaceOf(nodes.end));
}

TEST_F(ParticleSolverPair, TheBlockIsNamedWithTheFirstFreeNumber)
{
    LoopPairNodes first = create(kind());
    LoopPairNodes second = create(kind());
    ASSERT_TRUE(first.end != NULL);
    ASSERT_TRUE(second.end != NULL);

    EXPECT_EQ("ParticleSolver1Begin", first.begin->getScriptName());
    EXPECT_EQ("ParticleSolver1End", first.end->getScriptName());
    EXPECT_EQ("ParticleSolver1", loopNameOf(first.end));
    EXPECT_EQ("ParticleSolver2Begin", second.begin->getScriptName());
    EXPECT_EQ("ParticleSolver2End", second.end->getScriptName());
    EXPECT_EQ("ParticleSolver2", loopNameOf(second.end));

    destroy(first.end);
    for (const NodePtr& node : first.built) {
        destroy(node);
    }
    destroy(first.begin);
    ASSERT_TRUE(getApp()->getProject()->getNodeByName("ParticleSolver1Begin") == nullptr);

    LoopPairNodes third = create(kind());
    ASSERT_TRUE(third.end != NULL);
    EXPECT_EQ("ParticleSolver1Begin", third.begin->getScriptName());
    EXPECT_EQ("ParticleSolver1", loopNameOf(third.end));
}

TEST_F(ParticleSolverPair, ADeletedBlocksNumberIsFreeAgain)
{
    LoopPairNodes first = create(kind());
    ASSERT_TRUE(first.end != NULL);
    ASSERT_EQ("ParticleSolver1", loopNameOf(first.end));

    first.end->deactivate();
    for (const NodePtr& node : first.built) {
        node->deactivate();
    }
    first.begin->deactivate();

    LoopPairNodes second = create(kind());
    ASSERT_TRUE(second.end != NULL);
    EXPECT_EQ("ParticleSolver1Begin", second.begin->getScriptName());
    EXPECT_EQ("ParticleSolver1", loopNameOf(second.end));
}

TEST_F(ParticleSolverPair, ANumberUsedAsAnotherEndsLoopNameIsSkipped)
{
    const LoopPairKind* solver = findLoopPairKind("GeoSolver");
    ASSERT_TRUE(solver != nullptr);
    LoopPairNodes other = create(*solver);
    ASSERT_TRUE(other.end != NULL);
    KnobStringPtr otherName = std::dynamic_pointer_cast<KnobString>(other.end->getKnobByName(kGeoSolverEndParamLoopName));
    ASSERT_TRUE(otherName != NULL);
    otherName->setValue("ParticleSolver1");

    LoopPairNodes nodes = create(kind());
    ASSERT_TRUE(nodes.end != NULL);
    EXPECT_EQ("ParticleSolver2Begin", nodes.begin->getScriptName());
    EXPECT_EQ("ParticleSolver2", loopNameOf(nodes.end));
}

TEST_F(ParticleSolverPair, TheWholeBuildIsOneUndoStep)
{
    NodePtr grid = add(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(grid != NULL);

    std::shared_ptr<StepRecorder> recorder = std::make_shared<StepRecorder>();
    getApp()->setUndoRecorder(recorder);

    LoopPairNodes nodes = create(kind(), grid);
    ASSERT_TRUE(nodes.end != NULL);
    ASSERT_EQ(1u, nodes.built.size());
    const NodePtr emitter = nodes.built.front();

    EXPECT_EQ(1u, recorder->serial);
    ASSERT_EQ(1u, recorder->stepTexts.size());
    EXPECT_EQ("Create ParticleSolver", recorder->stepTexts.front());
    EXPECT_EQ(0, recorder->depth);
    ASSERT_FALSE(recorder->commands.empty());

    {
        UndoReplayGuard replaying(getApp());
        for (std::vector<UndoCommandPtr>::reverse_iterator it = recorder->commands.rbegin(); it != recorder->commands.rend(); ++it) {
            (*it)->undo();
        }
    }
    EXPECT_FALSE(nodes.begin->isActivated());
    EXPECT_FALSE(nodes.end->isActivated());
    EXPECT_FALSE(emitter->isActivated());
    EXPECT_TRUE(grid->isActivated());

    {
        UndoReplayGuard replaying(getApp());
        for (std::vector<UndoCommandPtr>::iterator it = recorder->commands.begin(); it != recorder->commands.end(); ++it) {
            (*it)->redo();
        }
    }
    EXPECT_TRUE(nodes.begin->isActivated());
    EXPECT_TRUE(nodes.end->isActivated());
    EXPECT_TRUE(emitter->isActivated());
    EXPECT_TRUE(emitter->getInput(0) == nodes.begin);
    EXPECT_TRUE(emitter->getInput(1) == grid);
    EXPECT_TRUE(nodes.end->getInput(0) == emitter);
}

} // namespace
