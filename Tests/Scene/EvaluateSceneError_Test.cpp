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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <string>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "SceneTestEffect.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

class EvaluateSceneErrorTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();

        sceneTestSourceHook() = std::function<void()>();
    }

    virtual void TearDown() OVERRIDE
    {
        sceneTestSourceHook() = std::function<void()>();

        BaseTest::TearDown();
    }

    EffectInstance::RenderRoIRetCode evaluate(const NodePtr& node,
                                              std::string* error)
    {
        ScenePayload payload;

        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, error);
    }

    EffectInstance::RenderRoIRetCode evaluateInRender(const NodePtr& node,
                                                      const AbortableRenderInfoPtr& abortInfo,
                                                      std::string* error)
    {
        const double time = 1.;
        ParallelRenderArgsSetter frameRenderArgs(time,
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
        ScenePayload payload;

        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(time, ViewIdx(0)), &payload, error);
    }

    NodePtr createFailingSource()
    {
        NodePtr source = createNode(QString::fromUtf8(kTestPluginIDSceneSource));
        EXPECT_TRUE(bool(source));
        KnobBool* fail = source ? dynamic_cast<KnobBool*>(source->getKnobByName("fail").get()) : NULL;
        EXPECT_TRUE(fail != NULL);
        if (fail) {
            fail->setValue(true);
        }

        return source;
    }

    NodePtr createOpOn(const NodePtr& source)
    {
        NodePtr op = createNode(QString::fromUtf8(kTestPluginIDSceneOp));
        EXPECT_TRUE(bool(op));
        if (op && source) {
            EXPECT_TRUE(op->connectInput(source, 0));
        }

        return op;
    }

    static bool hasKnownMessage(const std::string& error)
    {
        return error.find(kSceneTestSourceFailureMessage) != std::string::npos;
    }
};

TEST_F(EvaluateSceneErrorTest, FailingNodeReportsItsMessage)
{
    NodePtr source = createFailingSource();
    ASSERT_TRUE(bool(source));

    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, evaluate(source, &error));
    EXPECT_TRUE(hasKnownMessage(error)) << error;
}

TEST_F(EvaluateSceneErrorTest, UpstreamFailureReachesTheDownstreamCaller)
{
    NodePtr source = createFailingSource();
    NodePtr op = createOpOn(source);
    ASSERT_TRUE(source && op);

    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, evaluate(op, &error));
    EXPECT_TRUE(hasKnownMessage(error)) << error;
}

TEST_F(EvaluateSceneErrorTest, UpstreamFailureReachesTheCallerThroughAPassThrough)
{
    NodePtr source = createFailingSource();
    NodePtr passThrough = createOpOn(source);
    ASSERT_TRUE(source && passThrough);
    NodePtr after = createOpOn(passThrough);
    ASSERT_TRUE(bool(after));
    passThrough->setNodeDisabled(true);
    ASSERT_TRUE(passThrough->isNodeDisabled());

    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, evaluate(after, &error));
    EXPECT_TRUE(hasKnownMessage(error)) << error;
}

TEST_F(EvaluateSceneErrorTest, RepeatedEvaluationRepeatsTheMessage)
{
    NodePtr source = createFailingSource();
    NodePtr op = createOpOn(source);
    ASSERT_TRUE(source && op);

    for (int i = 0; i < 2; ++i) {
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed, evaluate(op, &error)) << i;
        EXPECT_TRUE(hasKnownMessage(error)) << i << ": " << error;
    }
}

TEST_F(EvaluateSceneErrorTest, FailureThatFlagsAbortKeepsItsMessage)
{
    NodePtr source = createFailingSource();
    NodePtr op = createOpOn(source);
    ASSERT_TRUE(source && op);

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    sceneTestSourceHook() = [abortInfo]() {
        abortInfo->setAborted();
    };

    std::string sourceError;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, evaluateInRender(source, abortInfo, &sourceError));
    EXPECT_TRUE(hasKnownMessage(sourceError)) << sourceError;

    AbortableRenderInfoPtr opAbortInfo = AbortableRenderInfo::create(true, 0);
    sceneTestSourceHook() = [opAbortInfo]() {
        opAbortInfo->setAborted();
    };

    std::string opError;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, evaluateInRender(op, opAbortInfo, &opError));
    EXPECT_TRUE(hasKnownMessage(opError)) << opError;
}

TEST_F(EvaluateSceneErrorTest, PureAbortLeavesAnExistingMessageAlone)
{
    NodePtr source = createNode(QString::fromUtf8(kTestPluginIDSceneSource));
    ASSERT_TRUE(bool(source));

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    sceneTestSourceHook() = [abortInfo]() {
        abortInfo->setAborted();
    };

    std::string error = "earlier message";
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, evaluateInRender(source, abortInfo, &error));
    EXPECT_EQ(std::string("earlier message"), error);
}
