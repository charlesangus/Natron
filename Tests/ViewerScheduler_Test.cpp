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

#include "BaseTest.h"
#include "RenderBothWays.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/Grade.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kCheckerBoardPluginID = "CheckerBoard";

const int kFormatSize = 256;

const std::vector<int>&
poolSizes()
{
    static const std::vector<int> sizes { 1, 4, 16 };

    return sizes;
}

// Effects read the plug-in's render scale preference when they are constructed, so the nodes
// created while this guard lives do not support render scale and later ones do again.
class RenderScaleDisabledGuard {
public:
    explicit RenderScaleDisabledGuard(const char* pluginID)
        : _plugin(appPTR->getPluginBinary(QString::fromUtf8(pluginID), -1, -1, false))
        , _saved(_plugin ? _plugin->isRenderScaleEnabled() : true)
    {
        if (_plugin) {
            _plugin->setRenderScaleEnabled(false);
        }
    }

    ~RenderScaleDisabledGuard()
    {
        if (_plugin) {
            _plugin->setRenderScaleEnabled(_saved);
        }
    }

    RenderScaleDisabledGuard(const RenderScaleDisabledGuard&) = delete;
    RenderScaleDisabledGuard& operator=(const RenderScaleDisabledGuard&) = delete;

    bool valid() const
    {
        return _plugin != NULL;
    }

private:
    Plugin* _plugin;
    bool _saved;
};

// Everything a viewer frame needs to be rendered by the RenderScheduler.
ViewerInstance::SchedulerEligibility
eligibleFrame()
{
    ViewerInstance::SchedulerEligibility eligibility;

    eligibility.hasFrameArgs = true;
    eligibility.inputHasFrameArgs = true;

    return eligibility;
}

std::string
reasonOf(const ViewerInstance::SchedulerEligibility& eligibility)
{
    const char* reason = 0;

    EXPECT_FALSE(ViewerInstance::isFrameEligibleForScheduler(eligibility, &reason));

    return reason ? std::string(reason) : std::string();
}

} // namespace

class ViewerScheduler
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        Format format(0, 0, kFormatSize, kFormatSize, "viewerSchedulerFormat", 1.);
        getApp()->getProject()->setOrAddProjectFormat(format);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr createChecker()
    {
        NodePtr checker = createNode(QString::fromUtf8(kCheckerBoardPluginID));
        EXPECT_TRUE(bool(checker));

        return checker;
    }

    // The request a viewer makes for the image input shows, as the refinement rule sees it.
    static AbortableRenderInfoPtr requestShowing(const NodePtr& input)
    {
        AbortableRenderInfoPtr info = AbortableRenderInfo::create(true, 0);
        info->setAcceptsRefinement();
        const EffectInstancePtr direct = ViewerInstance::getDirectRefinementSource(input->getEffectInstance(), 0.);
        info->setDirectSource(direct ? direct->getNode().get() : NULL);

        return info;
    }

    NodePtr createGrade(const NodePtr& source,
                        double factor)
    {
        NodePtr grade = createNode(QString::fromUtf8(PLUGINID_NATRON_GRADE));
        EXPECT_TRUE(bool(grade));
        if (!grade) {
            return grade;
        }
        KnobColor* multiply = dynamic_cast<KnobColor*>(grade->getKnobByName("multiply").get());
        EXPECT_TRUE(multiply != NULL);
        if (multiply) {
            multiply->setValues(factor, factor, factor, 1., ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
        }
        if (source) {
            connectNodes(source, grade, 0, true);
        }

        return grade;
    }
};

// What the viewer asks of its input: the input's planes at the viewer's mipmap level, across a
// chain where one node renders at full scale and takes its input at level 0.
TEST_F(ViewerScheduler, ViewerInputAcrossAGradeChainWithoutRenderScale)
{
    NodePtr upstream = createChecker();
    ASSERT_TRUE(bool(upstream));
    for (int i = 0; i < 20; ++i) {
        const double factor = (i % 2) ? 1.07 : 0.95;
        if (i == 10) {
            RenderScaleDisabledGuard noRenderScale(PLUGINID_NATRON_GRADE);
            ASSERT_TRUE(noRenderScale.valid());
            upstream = createGrade(upstream, factor);
            ASSERT_TRUE(bool(upstream));
            ASSERT_EQ(EffectInstance::eSupportsNo, upstream->getEffectInstance()->supportsRenderScaleMaybe());
        } else {
            upstream = createGrade(upstream, factor);
            ASSERT_TRUE(bool(upstream));
        }
    }

    const unsigned mipmapLevels[] = { 0, 2 };
    for (unsigned mipmapLevel : mipmapLevels) {
        const int size = kFormatSize >> mipmapLevel;
        const RenderMismatch m = renderBothWaysDirect(upstream, 1., ViewIdx(0), mipmapLevel, RectI(0, 0, size, size), poolSizes());
        EXPECT_FALSE(m.any) << "mipmap level " << mipmapLevel << ": " << describe(m);
    }
}

TEST_F(ViewerScheduler, EligibleFrame)
{
    const char* reason = "unset";

    EXPECT_TRUE(ViewerInstance::isFrameEligibleForScheduler(eligibleFrame(), &reason));
    EXPECT_TRUE(reason == 0);
    EXPECT_TRUE(ViewerInstance::isFrameEligibleForScheduler(eligibleFrame(), NULL));
}

TEST_F(ViewerScheduler, IneligibleFrames)
{
    ViewerInstance::SchedulerEligibility e;

    e = eligibleFrame();
    e.isDoingPartialUpdates = true;
    EXPECT_EQ("partial updates", reasonOf(e));

    e = eligibleFrame();
    e.deepUpstream = true;
    EXPECT_EQ("deep input", reasonOf(e));

    e = eligibleFrame();
    e.paintStroke = true;
    EXPECT_EQ("paint stroke", reasonOf(e));

    e = eligibleFrame();
    e.forceRender = true;
    EXPECT_EQ("refresh", reasonOf(e));

    e = eligibleFrame();
    e.analysis = true;
    EXPECT_EQ("analysis", reasonOf(e));

    e = eligibleFrame();
    e.onPoolThread = true;
    EXPECT_EQ("render thread is a pool thread", reasonOf(e));

    e = eligibleFrame();
    e.onMainThread = true;
    EXPECT_EQ("render thread is the main thread", reasonOf(e));

    e = eligibleFrame();
    e.hasFrameArgs = false;
    EXPECT_EQ("no frame args", reasonOf(e));

    e = eligibleFrame();
    e.inputHasFrameArgs = false;
    EXPECT_EQ("input outside the frame args", reasonOf(e));
}

TEST_F(ViewerScheduler, FrameArgsScan)
{
    NodePtr first = createChecker();
    NodePtr second = createChecker();
    ASSERT_TRUE(first && second);

    std::map<NodePtr, ParallelRenderArgsPtr> args;
    args[first] = std::make_shared<ParallelRenderArgs>();
    args[second] = std::make_shared<ParallelRenderArgs>();

    {
        ViewerInstance::SchedulerEligibility e = eligibleFrame();
        ViewerInstance::scanFrameArgsForScheduler(args, &e);
        EXPECT_FALSE(e.paintStroke);
        EXPECT_FALSE(e.analysis);
        EXPECT_TRUE(ViewerInstance::isFrameEligibleForScheduler(e, NULL));
    }

    // Tasks render GL nodes on their own thread's context, so OpenGL support keeps the frame on the scheduler.
    args[first]->currentOpenglSupport = ePluginOpenGLRenderSupportNeeded;
    {
        ViewerInstance::SchedulerEligibility e = eligibleFrame();
        ViewerInstance::scanFrameArgsForScheduler(args, &e);
        EXPECT_TRUE(ViewerInstance::isFrameEligibleForScheduler(e, NULL));
    }
    args[first]->currentOpenglSupport = ePluginOpenGLRenderSupportNone;

    args[second]->isDuringPaintStrokeCreation = true;
    {
        ViewerInstance::SchedulerEligibility e = eligibleFrame();
        ViewerInstance::scanFrameArgsForScheduler(args, &e);
        EXPECT_TRUE(e.paintStroke);
        EXPECT_FALSE(e.analysis);
        EXPECT_EQ("paint stroke", reasonOf(e));
    }

    args[second]->isDuringPaintStrokeCreation = false;
    args[first]->isAnalysis = true;
    {
        ViewerInstance::SchedulerEligibility e = eligibleFrame();
        ViewerInstance::scanFrameArgsForScheduler(args, &e);
        EXPECT_FALSE(e.paintStroke);
        EXPECT_TRUE(e.analysis);
        EXPECT_EQ("analysis", reasonOf(e));
    }

    std::map<NodePtr, ParallelRenderArgsPtr> withNullArgs;
    withNullArgs[first] = ParallelRenderArgsPtr();
    {
        ViewerInstance::SchedulerEligibility e = eligibleFrame();
        ViewerInstance::scanFrameArgsForScheduler(withNullArgs, &e);
        EXPECT_TRUE(ViewerInstance::isFrameEligibleForScheduler(e, NULL));
    }
}

TEST_F(ViewerScheduler, DirectRefinementSourceIsTheViewedNode)
{
    NodePtr source = createChecker();
    ASSERT_TRUE(bool(source));

    const AbortableRenderInfoPtr info = requestShowing(source);
    EXPECT_TRUE(info->isDirectSource(source.get()));
}

TEST_F(ViewerScheduler, DirectRefinementSourceSeesThroughADot)
{
    NodePtr source = createChecker();
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(source && dot);
    connectNodes(source, dot, 0, true);

    const AbortableRenderInfoPtr info = requestShowing(dot);
    EXPECT_TRUE(info->isDirectSource(source.get()));
    EXPECT_FALSE(info->isDirectSource(dot.get()));
}

TEST_F(ViewerScheduler, DirectRefinementSourceSeesThroughADisabledNode)
{
    NodePtr source = createChecker();
    NodePtr grade = createGrade(source, 0.5);
    ASSERT_TRUE(source && grade);
    grade->setNodeDisabled(true);

    const AbortableRenderInfoPtr info = requestShowing(grade);
    EXPECT_TRUE(info->isDirectSource(source.get()));
}

TEST_F(ViewerScheduler, DirectRefinementSourceStopsAtAPixelChangingNode)
{
    NodePtr source = createChecker();
    NodePtr grade = createGrade(source, 0.5);
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(source && grade && dot);
    connectNodes(grade, dot, 0, true);

    const AbortableRenderInfoPtr info = requestShowing(dot);
    EXPECT_FALSE(info->isDirectSource(source.get()));
    EXPECT_TRUE(info->isDirectSource(grade.get()));
}

TEST_F(ViewerScheduler, DirectRefinementSourceStopsAtAMerge)
{
    NodePtr source = createChecker();
    NodePtr other = createChecker();
    NodePtr merge = createNode(QString::fromUtf8("Merge"));
    ASSERT_TRUE(source && other && merge);
    connectNodes(other, merge, 0, true);
    connectNodes(source, merge, 1, true);

    const AbortableRenderInfoPtr info = requestShowing(merge);
    EXPECT_FALSE(info->isDirectSource(source.get()));
    EXPECT_FALSE(info->isDirectSource(other.get()));
    EXPECT_TRUE(info->isDirectSource(merge.get()));
}

TEST_F(ViewerScheduler, DirectRefinementSourceOfTheBInput)
{
    NodePtr sourceA = createChecker();
    NodePtr sourceB = createChecker();
    NodePtr dotB = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(sourceA && sourceB && dotB);
    connectNodes(sourceB, dotB, 0, true);

    const AbortableRenderInfoPtr infoA = requestShowing(sourceA);
    const AbortableRenderInfoPtr infoB = requestShowing(dotB);
    EXPECT_TRUE(infoA->isDirectSource(sourceA.get()));
    EXPECT_FALSE(infoA->isDirectSource(sourceB.get()));
    EXPECT_TRUE(infoB->isDirectSource(sourceB.get()));
    EXPECT_FALSE(infoB->isDirectSource(sourceA.get()));
}

TEST_F(ViewerScheduler, RequestWithoutASourceCountsEveryNodeAsDirect)
{
    NodePtr source = createChecker();
    ASSERT_TRUE(bool(source));

    const AbortableRenderInfoPtr info = AbortableRenderInfo::create(true, 0);
    EXPECT_TRUE(info->isDirectSource(source.get()));
}

TEST_F(ViewerScheduler, APassShowsRefinementOnlyWhileTheViewerStillShowsItsSource)
{
    NodePtr source = createChecker();
    NodePtr other = createChecker();
    NodePtr merge = createNode(QString::fromUtf8("Merge"));
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(source && other && merge && dot);
    connectNodes(other, merge, 0, true);
    connectNodes(source, merge, 1, true);
    connectNodes(source, dot, 0, true);

    const AbortableRenderInfoPtr info = requestShowing(source);
    const EffectInstancePtr throughDot = ViewerInstance::getDirectRefinementSource(dot->getEffectInstance(), 0.);
    const EffectInstancePtr throughMerge = ViewerInstance::getDirectRefinementSource(merge->getEffectInstance(), 0.);
    EXPECT_TRUE(ViewerInstance::showsRefinementOf(info, source->getEffectInstance()));
    EXPECT_TRUE(ViewerInstance::showsRefinementOf(info, throughDot));
    EXPECT_FALSE(ViewerInstance::showsRefinementOf(info, throughMerge));
    EXPECT_FALSE(ViewerInstance::showsRefinementOf(info, EffectInstancePtr()));
    EXPECT_FALSE(ViewerInstance::showsRefinementOf(AbortableRenderInfoPtr(), source->getEffectInstance()));
}
