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

// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>

#include "Global/Macros.h"

#include <atomic>
#include <list>
#include <map>
#include <memory>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CountingTestEffect.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_USING

/*
 * A node that returns a partial frame marks the request refining: its output, and every output
 * downstream of it, stays out of the image cache, so the next request renders them again, while
 * the request's other nodes cache theirs as usual.
 */
class RefiningOutputCache
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        appPTR->clearAllCaches();
        CountingTestRegistry::reset();
    }

    virtual void TearDown() OVERRIDE
    {
        CountingTestRegistry::setRenderHook(CountingTestRegistry::RenderHook());
        CountingTestRegistry::reset();
        getApp()->getProject()->reset(false, true);
        appPTR->clearAllCaches();
        BaseTest::TearDown();
    }

    NodePtr countingNode(const char* pluginId,
                         double value)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginId));
        if (!node) {
            return NodePtr();
        }
        KnobBool* cache = dynamic_cast<KnobBool*>(node->getKnobByName("cacheOutput").get());
        KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName("value").get());
        if (!cache || !knob) {
            return NodePtr();
        }
        cache->setValue(true);
        knob->setValue(value);

        return node;
    }

    // Renders root's RGBA through the image cache as the viewer's request info would.
    bool renderThroughCache(const NodePtr& root,
                            const AbortableRenderInfoPtr& info,
                            std::map<ImageLayerDesc, ImagePtr>* returned = nullptr)
    {
        const double time = 1.;
        ParallelRenderArgsSetter frameArgs(time,
                                           ViewIdx(0),
                                           true /*isRenderUserInteraction*/,
                                           false /*isSequential*/,
                                           info,
                                           root,
                                           0 /*textureIndex*/,
                                           getApp()->getTimeLine().get(),
                                           NodePtr(),
                                           false /*isAnalysis*/,
                                           false /*draftMode*/,
                                           RenderStatsPtr());
        const RectI roi(0, 0, kCountingTestSize, kCountingTestSize);
        const RectD window(0., 0., kCountingTestSize, kCountingTestSize);
        std::shared_ptr<FrameRequestMap> request = std::make_shared<FrameRequestMap>();
        if (EffectInstance::computeRequestPass(time, ViewIdx(0), 0 /*mipmapLevel*/, window, root, *request) == eStatusFailed) {
            ADD_FAILURE() << "request pass failed";

            return false;
        }
        frameArgs.updateNodesRequest(*request);

        std::list<ImageLayerDesc> components;
        components.push_back(ImageLayerDesc::getRGBAComponents());
        EffectInstance::RenderRoIArgs args(time,
                                           RenderScale::fromMipmapLevel(0),
                                           0 /*mipmapLevel*/,
                                           ViewIdx(0),
                                           false /*byPassCache*/,
                                           roi,
                                           RectD(),
                                           components,
                                           eImageBitDepthFloat,
                                           false /*calledFromGetImage*/,
                                           0 /*caller*/,
                                           eStorageModeRAM,
                                           time);
        std::map<ImageLayerDesc, ImagePtr> planes;
        if (root->getEffectInstance()->renderRoI(args, &planes) != EffectInstance::eRenderRoIRetCodeOk) {
            ADD_FAILURE() << "renderRoI failed";

            return false;
        }
        if (returned) {
            *returned = planes;
        }

        return !planes.empty();
    }
};

TEST_F(RefiningOutputCache, RefiningOutputsStayUncachedAndOthersCache)
{
    NodePtr source = countingNode(kTestPluginIDCounting, 0.25);
    NodePtr other = countingNode(kTestPluginIDCounting, 0.5);
    NodePtr merge = countingNode(kTestPluginIDCountingMerge, 0.75);
    ASSERT_TRUE(source && other && merge);
    connectNodes(source, merge, 0, true);
    connectNodes(other, merge, 1, true);

    std::shared_ptr<std::atomic<bool>> refining = std::make_shared<std::atomic<bool>>(true);
    std::shared_ptr<std::atomic<bool>> sawRefinementInfo = std::make_shared<std::atomic<bool>>(false);
    const Node* sourceNode = source.get();
    CountingTestRegistry::setRenderHook([refining, sawRefinementInfo, sourceNode](const Node* node) {
        if ((node != sourceNode) || !refining->load()) {
            return;
        }
        const AbortableRenderInfoPtr info = node->getEffectInstance()->getRefinementInfo();
        if (info) {
            sawRefinementInfo->store(true);
            info->markRefining(node);
        }
    });

    AbortableRenderInfoPtr first = AbortableRenderInfo::create(true, 0);
    first->setAcceptsRefinement();
    ASSERT_TRUE(renderThroughCache(merge, first));
    EXPECT_TRUE(sawRefinementInfo->load());
    EXPECT_TRUE(first->isRefining());
    EXPECT_TRUE(first->isRefiningOutputOf(source->getEffectInstance().get()));
    EXPECT_TRUE(first->isRefiningOutputOf(merge->getEffectInstance().get()));
    EXPECT_FALSE(first->isRefiningOutputOf(other->getEffectInstance().get()));
    EXPECT_EQ(1, CountingTestRegistry::renders(source));
    EXPECT_EQ(1, CountingTestRegistry::renders(other));
    EXPECT_EQ(1, CountingTestRegistry::renders(merge));

    // The partial outputs were not cached; the other input's was.
    refining->store(false);
    CountingTestRegistry::reset();
    AbortableRenderInfoPtr second = AbortableRenderInfo::create(true, 0);
    second->setAcceptsRefinement();
    ASSERT_TRUE(renderThroughCache(merge, second));
    EXPECT_FALSE(second->isRefining());
    EXPECT_EQ(1, CountingTestRegistry::renders(source));
    EXPECT_EQ(0, CountingTestRegistry::renders(other));
    EXPECT_EQ(1, CountingTestRegistry::renders(merge));

    // The final outputs were.
    CountingTestRegistry::reset();
    AbortableRenderInfoPtr third = AbortableRenderInfo::create(true, 0);
    third->setAcceptsRefinement();
    ASSERT_TRUE(renderThroughCache(merge, third));
    EXPECT_EQ(0, CountingTestRegistry::renders(source));
    EXPECT_EQ(0, CountingTestRegistry::renders(other));
    EXPECT_EQ(0, CountingTestRegistry::renders(merge));
}

TEST_F(RefiningOutputCache, RefinementInfoIsOnlyForRequestsThatAcceptIt)
{
    NodePtr source = countingNode(kTestPluginIDCounting, 0.25);
    ASSERT_TRUE(bool(source));

    std::shared_ptr<std::atomic<int>> seen = std::make_shared<std::atomic<int>>(0);
    std::shared_ptr<std::atomic<int>> renders = std::make_shared<std::atomic<int>>(0);
    CountingTestRegistry::setRenderHook([seen, renders](const Node* node) {
        ++*renders;
        if (node->getEffectInstance()->getRefinementInfo()) {
            ++*seen;
        }
    });
    EXPECT_FALSE(bool(source->getEffectInstance()->getRefinementInfo()));

    AbortableRenderInfoPtr plain = AbortableRenderInfo::create(true, 0);
    ASSERT_TRUE(renderThroughCache(source, plain));
    EXPECT_EQ(1, renders->load());
    EXPECT_EQ(0, seen->load());
}

// A refining pass leaves the cache with its rectangles still marked rendered for its own request's consumers. A request
// that reached the image before it left must not take those pixels as the node's final output.
TEST_F(RefiningOutputCache, ARefiningPassServesOnlyItsOwnRequest)
{
    NodePtr source = countingNode(kTestPluginIDCounting, 0.25);
    ASSERT_TRUE(bool(source));

    std::shared_ptr<std::atomic<bool>> refining = std::make_shared<std::atomic<bool>>(true);
    const Node* sourceNode = source.get();
    CountingTestRegistry::setRenderHook([refining, sourceNode](const Node* node) {
        if ((node != sourceNode) || !refining->load()) {
            return;
        }
        const AbortableRenderInfoPtr info = node->getEffectInstance()->getRefinementInfo();
        if (info) {
            info->markRefining(node);
        }
    });

    AbortableRenderInfoPtr first = AbortableRenderInfo::create(true, 0);
    first->setAcceptsRefinement();
    std::map<ImageLayerDesc, ImagePtr> pass;
    ASSERT_TRUE(renderThroughCache(source, first, &pass));
    ASSERT_TRUE(first->isRefining());
    const ImagePtr partial = pass.begin()->second;
    ASSERT_TRUE(partial != nullptr);
    ASSERT_TRUE(partial->getEntryHeader() != nullptr);
    AbortableRenderInfoPtr other = AbortableRenderInfo::create(true, 0);
    EXPECT_TRUE(partial->getEntryHeader()->servesRequest(first->getRenderSequence()));
    EXPECT_FALSE(partial->getEntryHeader()->servesRequest(other->getRenderSequence()));
    EXPECT_FALSE(partial->getEntryHeader()->servesRequest(0));

    refining->store(false);
    CountingTestRegistry::reset();
    std::map<ImageLayerDesc, ImagePtr> converged;
    ASSERT_TRUE(renderThroughCache(source, other, &converged));
    EXPECT_EQ(1, CountingTestRegistry::renders(source));
    const ImagePtr finished = converged.begin()->second;
    ASSERT_TRUE(finished != nullptr);
    EXPECT_TRUE(finished != partial);
    ASSERT_TRUE(finished->getEntryHeader() != nullptr);
    EXPECT_TRUE(finished->getEntryHeader()->servesRequest(0));
    EXPECT_TRUE(finished->getEntryHeader()->servesRequest(first->getRenderSequence()));
}
