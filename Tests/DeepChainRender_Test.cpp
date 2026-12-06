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

#include <signal.h>

#include <algorithm>
#include <bitset>
#include <chrono>
#include <cmath>
#include <exception>
#include <functional>
#include <iostream>
#include <list>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QtCore/QCoreApplication>
#include <QtCore/QFile>
#include <QtCore/QString>
#include <QtCore/QTemporaryDir>
#include <QtCore/QThread>

#include "BaseTest.h"
#include "FlatExrReader.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Merge/Merge.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RenderScale.h"
#include "Engine/TLSHolder.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const int kFormatSize = 4;

// The recursive walks take about 2.2 kB of stack per node, so this chain needs over 6 MB on the
// 1 MiB step thread and overflows within its first 500 nodes. A walk that does each node's own
// work at depth one needs a few kB whatever the chain's length.
const int kStepGrades = 3000;
const int kStepStackBytes = 1024 * 1024;

// The writer's scheduler thread runs on the process's default stack, 8 MiB under the usual
// ulimit -s, which a 3000-node chain at about 2.2 kB per node would still fit. A larger limit
// hides a regression of the writer's walks here, so the small-stack steps run them too.
const int kWriterGrades = 5000;

// Each pair is a Grade and a Merge, so the diamond chain is as deep as the plain one.
const int kStepDiamonds = kStepGrades / 2;

const int kAltStackBytes = 256 * 1024;

// sin(22) is close to zero, so each group of four expressions gains about 0.7% and the whole
// chain's gain stays far inside the float range. At frame 1 it would overflow to inf.
const double kFrame = 22.;

const double kConstantColor[4] = { 0.5, 0.25, 0.125, 1. };

enum ExpressionKindEnum {
    eExpressionKindConstant = 0,
    eExpressionKindFrame,
    eExpressionKindSibling,
    eExpressionKindClamp,
    eExpressionKindCount
};

NodePtr
createNamedNode(const AppInstancePtr& app,
                const char* pluginID,
                const std::string& name)
{
    CreateNodeArgs args(pluginID, app->getProject());

    args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);

    return app->createNode(args);
}

void
setColor(const NodePtr& node,
         const char* knobName,
         const double* rgba)
{
    KnobColor* color = dynamic_cast<KnobColor*>(node->getKnobByName(knobName).get());

    ASSERT_TRUE(color != NULL) << node->getScriptName() << "." << knobName;
    ASSERT_EQ(4, color->getDimension());
    color->setValues(rgba[0], rgba[1], rgba[2], rgba[3], ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
}

void
setGradeMultiply(const NodePtr& grade,
                 double value)
{
    KnobColor* multiply = dynamic_cast<KnobColor*>(grade->getKnobByName(kGradeParamMultiply).get());

    ASSERT_TRUE(multiply != NULL) << grade->getScriptName();
    for (int d = 0; d < multiply->getDimension(); ++d) {
        multiply->setValue(value, ViewSpec::all(), d);
    }
}

std::string
whiteExpression(int index,
                const NodePtr& previous)
{
    const std::string ref = previous->getScriptName() + "." + kGradeParamWhite + ".getValue(0)";

    switch (index % eExpressionKindCount) {
    case eExpressionKindConstant:
        return "2.0 * 0.5";
    case eExpressionKindFrame:
        return "1 + 0.1 * sin(frame)";
    case eExpressionKindSibling:
        return ref;
    default:
        return "min(max(" + ref + " * 1.01, 0.5), 2.0)";
    }
}

double
expectedChainGain(int nGrades,
                  double frame)
{
    double previous = 1.;
    double gain = 1.;

    for (int i = 0; i < nGrades; ++i) {
        double white = previous;
        switch (i % eExpressionKindCount) {
        case eExpressionKindConstant:
            white = 2.0 * 0.5;
            break;
        case eExpressionKindFrame:
            white = 1. + 0.1 * std::sin(frame);
            break;
        case eExpressionKindSibling:
            break;
        default:
            white = std::min(std::max(previous * 1.01, 0.5), 2.0);
            break;
        }
        gain *= white;
        previous = white;
    }

    return gain;
}

void
clearActionsCaches(const std::vector<NodePtr>& nodes)
{
    for (std::vector<NodePtr>::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        (*it)->getEffectInstance()->clearActionsCache();
    }
}

// A thread with the stack of a pool or scheduler thread smaller than the walks need. The process's crash
// handler runs on the alternate stack, which only covers the thread that installs it, so without one here
// an overflow would end the run with no backtrace.
class SmallStackThread
    : public QThread {
public:
    explicit SmallStackThread(std::function<void()> step)
        : _step(std::move(step))
    {
        setStackSize(kStepStackBytes);
    }

    void runToCompletion()
    {
        start();
        // The main thread keeps serving queued calls, as it does while a render's scheduler runs.
        while (!wait(10)) {
            QCoreApplication::processEvents();
        }
    }

protected:
    void run() OVERRIDE
    {
        std::vector<char> altStack(kAltStackBytes);
        stack_t ss;

        ss.ss_sp = altStack.data();
        ss.ss_size = altStack.size();
        ss.ss_flags = 0;
        const bool hasAltStack = sigaltstack(&ss, NULL) == 0;

        _step();
        appPTR->getAppTLS()->cleanupTLSForThread();

        if (hasAltStack) {
            stack_t off;
            off.ss_sp = NULL;
            off.ss_size = 0;
            off.ss_flags = SS_DISABLE;
            sigaltstack(&off, NULL);
        }
    }

private:
    std::function<void()> _step;
};

} // namespace

class DeepChainRenderTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        project()->reset(false, true);
        project()->setAutoSetProjectFormatEnabled(true);
        project()->setOrAddProjectFormat(Format(0, 0, kFormatSize, kFormatSize, "deepChain", 1.));
    }

    virtual void TearDown() OVERRIDE
    {
        _chain.clear();
        project()->reset(false, true);
        appPTR->clearAllCaches();
        BaseTest::TearDown();
    }

    ProjectPtr project() const
    {
        return getApp()->getProject();
    }

    // Constant -> nGrades Grades. With expressions, each Grade's red white cycles through a constant, a frame,
    // a sibling and a clamped sibling expression; without, each Grade multiplies by a plain value.
    void buildChain(int nGrades,
                    bool withExpressions)
    {
        const AppInstancePtr app = getApp();
        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();

        NodePtr constant = createNamedNode(app, PLUGINID_NATRON_CONSTANT, "DeepChainConstant");
        ASSERT_TRUE(constant != nullptr);
        ASSERT_NO_FATAL_FAILURE(setColor(constant, "color", kConstantColor));
        _chain.push_back(constant);
        for (int i = 0; i < nGrades; ++i) {
            NodePtr grade = createNamedNode(app, PLUGINID_NATRON_GRADE, "DeepChainGrade" + std::to_string(i + 1));
            ASSERT_TRUE(grade != nullptr);
            ASSERT_TRUE(grade->connectInput(_chain.back(), 0));
            if (withExpressions) {
                KnobIPtr white = grade->getKnobByName(kGradeParamWhite);
                ASSERT_TRUE(white != nullptr) << grade->getScriptName();
                const std::string expression = whiteExpression(i, _chain.back());
                try {
                    white->setExpression(0, expression, false /*hasRetVariable*/, true /*failIfInvalid*/);
                } catch (const std::exception& e) {
                    FAIL() << grade->getScriptName() << ".white = " << expression << ": " << e.what();
                }
            } else {
                ASSERT_NO_FATAL_FAILURE(setGradeMultiply(grade, 1.0001));
            }
            _chain.push_back(grade);
        }
        std::cout << "DeepChainRender " << nGrades << " grades built in "
                  << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()
                  << " ms" << std::endl;
    }

    // Constant -> nPairs Merges, each with the previous node as B and a Grade of it as A, so every Merge reads the
    // previous node both directly and through the Grade.
    void buildDiamondChain(int nPairs)
    {
        const AppInstancePtr app = getApp();

        NodePtr constant = createNamedNode(app, PLUGINID_NATRON_CONSTANT, "DeepDiamondConstant");
        ASSERT_TRUE(constant != nullptr);
        ASSERT_NO_FATAL_FAILURE(setColor(constant, "color", kConstantColor));
        _chain.push_back(constant);
        for (int i = 0; i < nPairs; ++i) {
            const NodePtr previous = _chain.back();
            NodePtr grade = createNamedNode(app, PLUGINID_NATRON_GRADE, "DeepDiamondGrade" + std::to_string(i + 1));
            ASSERT_TRUE(grade != nullptr);
            ASSERT_TRUE(grade->connectInput(previous, 0));
            ASSERT_NO_FATAL_FAILURE(setGradeMultiply(grade, 1.0001));
            NodePtr merge = createNamedNode(app, PLUGINID_NATRON_NATIVE_MERGE, "DeepDiamondMerge" + std::to_string(i + 1));
            ASSERT_TRUE(merge != nullptr);
            ASSERT_TRUE(merge->connectInput(previous, kNativeMergeInputB));
            ASSERT_TRUE(merge->connectInput(grade, kNativeMergeInputA));
            _chain.push_back(grade);
            _chain.push_back(merge);
        }
    }

    // source -> nGrades Grades, each multiplying by a plain value.
    void buildPlainChainAbove(const NodePtr& source,
                              int nGrades)
    {
        const AppInstancePtr app = getApp();

        _chain.push_back(source);
        for (int i = 0; i < nGrades; ++i) {
            NodePtr grade = createNamedNode(app, PLUGINID_NATRON_GRADE, "DeepChainGrade" + std::to_string(i + 1));
            ASSERT_TRUE(grade != nullptr);
            ASSERT_TRUE(grade->connectInput(_chain.back(), 0));
            ASSERT_NO_FATAL_FAILURE(setGradeMultiply(grade, 1.0001));
            _chain.push_back(grade);
        }
    }

    NodePtr root() const
    {
        return _chain.back();
    }

    // A Grade's RoD is its input's, so a source whose RoD is empty or fails fails every Grade above it.
    void expectColdRoDFailsOnSmallStack()
    {
        const EffectInstancePtr rootEffect = root()->getEffectInstance();
        clearActionsCaches(_chain);

        StatusEnum stat = eStatusOK;
        RectD rod;
        bool isProjectFormat = false;
        SmallStackThread thread([&]() {
            stat = rootEffect->getRegionOfDefinition_public(rootEffect->getRenderHash(), kFrame, RenderScale::identity, ViewIdx(0), &rod, &isProjectFormat);
        });
        thread.runToCompletion();

        EXPECT_EQ(eStatusFailed, stat);
    }

    void expectColdRoDOnSmallStack()
    {
        const EffectInstancePtr rootEffect = root()->getEffectInstance();
        clearActionsCaches(_chain);

        StatusEnum stat = eStatusFailed;
        RectD rod;
        bool isProjectFormat = false;
        SmallStackThread thread([&]() {
            stat = rootEffect->getRegionOfDefinition_public(rootEffect->getRenderHash(), kFrame, RenderScale::identity, ViewIdx(0), &rod, &isProjectFormat);
        });
        thread.runToCompletion();

        ASSERT_EQ(eStatusOK, stat);
        const EffectInstancePtr constantEffect = _chain.front()->getEffectInstance();
        RectD constantRoD;
        ASSERT_EQ(eStatusOK, constantEffect->getRegionOfDefinition_public(constantEffect->getRenderHash(), kFrame, RenderScale::identity, ViewIdx(0), &constantRoD, NULL));
        EXPECT_FALSE(rod.isNull());
        EXPECT_EQ(constantRoD.x1, rod.x1);
        EXPECT_EQ(constantRoD.y1, rod.y1);
        EXPECT_EQ(constantRoD.x2, rod.x2);
        EXPECT_EQ(constantRoD.y2, rod.y2);
    }

    std::vector<NodePtr> _chain;
};

class DeepChainRenderArgs
    : public DeepChainRenderTest {
};

class DeepChainRegionOfDefinition
    : public DeepChainRenderTest {
};

class DeepChainRegionOfDefinitionNoExpressions
    : public DeepChainRenderTest {
};

class DeepChainWriterRender
    : public DeepChainRenderTest {
};

class DeepChainWriterComponents
    : public DeepChainRenderTest {
};

class DeepChainDiamondRegionOfDefinition
    : public DeepChainRenderTest {
};

class DeepChainEmptySourceRegionOfDefinition
    : public DeepChainRenderTest {
};

class DeepChainFailingSourceRegionOfDefinition
    : public DeepChainRenderTest {
};

TEST_F(DeepChainRenderArgs, UpstreamArgsAndFrameVaryingWalksFitASmallStack)
{
    ASSERT_NO_FATAL_FAILURE(buildChain(kStepGrades, true));
    const NodePtr treeRoot = root();
    const TimeLine* timeline = getApp()->getTimeLine().get();

    bool constructed = false;
    SmallStackThread thread([&]() {
        ParallelRenderArgsSetter frameRenderArgs(kFrame,
                                                 ViewIdx(0),
                                                 false /*isRenderUserInteraction*/,
                                                 true /*isSequential*/,
                                                 AbortableRenderInfo::create(false, 0),
                                                 treeRoot,
                                                 0 /*textureIndex*/,
                                                 timeline,
                                                 NodePtr(),
                                                 false /*isAnalysis*/,
                                                 false /*draftMode*/,
                                                 RenderStatsPtr());
        constructed = true;
    });
    thread.runToCompletion();

    EXPECT_TRUE(constructed);
}

TEST_F(DeepChainRegionOfDefinition, ColdRoDOfAnExpressionChainFitsASmallStack)
{
    ASSERT_NO_FATAL_FAILURE(buildChain(kStepGrades, true));
    ASSERT_NO_FATAL_FAILURE(expectColdRoDOnSmallStack());
}

TEST_F(DeepChainRegionOfDefinitionNoExpressions, ColdRoDOfAPlainChainFitsASmallStack)
{
    ASSERT_NO_FATAL_FAILURE(buildChain(kStepGrades, false));
    ASSERT_NO_FATAL_FAILURE(expectColdRoDOnSmallStack());
}

TEST_F(DeepChainDiamondRegionOfDefinition, ColdRoDOfAChainOfDiamondsFitsASmallStack)
{
    ASSERT_NO_FATAL_FAILURE(buildDiamondChain(kStepDiamonds));
    ASSERT_NO_FATAL_FAILURE(expectColdRoDOnSmallStack());
}

TEST_F(DeepChainEmptySourceRegionOfDefinition, ColdRoDOfAChainAboveAnEmptyRotoFitsASmallStack)
{
    NodePtr roto = createNamedNode(getApp(), PLUGINID_NATRON_ROTO, "DeepChainEmptyRoto");
    ASSERT_TRUE(roto != nullptr);
    const EffectInstancePtr rotoEffect = roto->getEffectInstance();
    RectD rotoRoD;
    ASSERT_EQ(eStatusFailed, rotoEffect->getRegionOfDefinition_public(rotoEffect->getRenderHash(), kFrame, RenderScale::identity, ViewIdx(0), &rotoRoD, NULL));
    ASSERT_TRUE(rotoRoD.isNull());

    ASSERT_NO_FATAL_FAILURE(buildPlainChainAbove(roto, kStepGrades));
    ASSERT_NO_FATAL_FAILURE(expectColdRoDFailsOnSmallStack());
}

TEST_F(DeepChainFailingSourceRegionOfDefinition, ColdRoDOfAChainAboveAFailingSourceFitsASmallStack)
{
    // Disabled with nothing to pass through, its RoD fails and is never cached.
    NodePtr source = createNamedNode(getApp(), PLUGINID_NATRON_GRADE, "DeepChainMissingSource");
    ASSERT_TRUE(source != nullptr);
    source->setNodeDisabled(true);

    ASSERT_NO_FATAL_FAILURE(buildPlainChainAbove(source, kStepGrades));
    ASSERT_NO_FATAL_FAILURE(expectColdRoDFailsOnSmallStack());
}

TEST_F(DeepChainWriterComponents, ColdComponentsAfterTheWriterWarmFitASmallStack)
{
    ASSERT_NO_FATAL_FAILURE(buildChain(kStepGrades, true));
    const EffectInstancePtr rootEffect = root()->getEffectInstance();
    const NodePtr treeRoot = root();
    clearActionsCaches(_chain);

    EffectInstance::ComponentsNeededMap neededComps;
    SmallStackThread thread([&]() {
        EffectInstance::warmRegionsOfDefinition(kFrame, ViewIdx(0), 0, treeRoot);
        std::list<ImageLayerDesc> passThroughLayers;
        double passThroughTime = 0.;
        int passThroughView = 0;
        std::bitset<4> processChannels;
        EffectInstance::ProcessChannelsPerPlaneMap processChannelsPerPlane;
        int passThroughInputNb = -1;
        rootEffect->getComponentsNeededAndProduced_public(rootEffect->getRenderHash(), kFrame, ViewIdx(0), &neededComps, &passThroughLayers, &passThroughTime, &passThroughView, &processChannels, &processChannelsPerPlane, &passThroughInputNb);
    });
    thread.runToCompletion();

    EffectInstance::ComponentsNeededMap::const_iterator output = neededComps.find(-1);
    ASSERT_TRUE(output != neededComps.end());
    EXPECT_FALSE(output->second.empty());
}

TEST_F(DeepChainWriterRender, AWriterRendersTheExpressionChain)
{
    ASSERT_NO_FATAL_FAILURE(buildChain(kWriterGrades, true));

    double knobGain = 1.;
    for (std::size_t i = 1; i < _chain.size(); ++i) {
        KnobColorPtr white = std::dynamic_pointer_cast<KnobColor>(_chain[i]->getKnobByName(kGradeParamWhite));
        ASSERT_TRUE(white != nullptr) << _chain[i]->getScriptName();
        knobGain *= white->getValueAtTime(kFrame, 0);
    }
    const double gain = expectedChainGain(kWriterGrades, kFrame);
    ASSERT_GT(gain, 2.);
    ASSERT_NEAR(1., knobGain / gain, 1e-9) << "the expressions do not evaluate as written";

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = (dir.path() + QString::fromUtf8("/deepChain.exr")).toStdString();
    NodePtr writer = createNativeWriter(path);
    ASSERT_TRUE(writer != nullptr);
    connectNodes(root(), writer, 0, true);
    const char* const choices[][2] = { { "partSplitting", "single" }, { "bitDepth", "32f" }, { "compression", "none" } };
    for (const auto& choice : choices) {
        KnobChoice* knob = dynamic_cast<KnobChoice*>(writer->getKnobByName(choice[0]).get());
        ASSERT_TRUE(knob != NULL) << choice[0];
        knob->setValueFromID(choice[1], 0);
    }
    OutputEffectInstance* writerEffect = dynamic_cast<OutputEffectInstance*>(writer->getEffectInstance().get());
    ASSERT_TRUE(writerEffect != NULL);

    std::list<AppInstance::RenderWork> works;
    works.push_back(AppInstance::RenderWork(writerEffect, (int)kFrame, (int)kFrame, 1, false));
    getApp()->startWritersRendering(eRenderModeBlocking, works);

    ASSERT_TRUE(QFile::exists(QString::fromStdString(path))) << "frame was not rendered: " << path;
    FlatExrImage image;
    std::string error;
    ASSERT_TRUE(readFlatExr(path, &image, &error)) << error;
    const float red = image.at(image.x1, image.y1, "R");
    ASSERT_TRUE(std::isfinite(red));
    EXPECT_NEAR(1., red / (kConstantColor[0] * gain), 1e-3);
    EXPECT_NEAR(kConstantColor[1], image.at(image.x1, image.y1, "G"), 1e-4);
    EXPECT_NEAR(kConstantColor[2], image.at(image.x1, image.y1, "B"), 1e-4);
    writer.reset();
}
