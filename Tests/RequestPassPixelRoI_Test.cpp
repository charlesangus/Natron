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

#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "CountingTestEffect.h"
#include "IdentityHopTestEffect.h"
#include "NativeParity.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Image/EdgeModeKnob.h"
#include "Engine/Nodes/Image/NativeGenerator.h"
#include "Engine/Nodes/Transform/Crop.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderStats.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#include <ofxCore.h>
#include <ofxNatron.h>

NATRON_NAMESPACE_USING

namespace {

const double kTime = 10.;
const unsigned int kMaxCheckedLevel = 4;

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

std::string
describe(const RectI& r)
{
    std::ostringstream ss;
    ss << "(" << r.x1 << ", " << r.y1 << ", " << r.x2 << ", " << r.y2 << ")";

    return ss.str();
}

// What the canonical RoI covers at level and par, a side at the infinite flag kept at it. RectD::toPixelEnclosing()
// converts each side on its own, so the finite sides are converted with the infinite ones zeroed.
RectI
expectedPixelRoI(const RectD& canonical,
                 unsigned int level,
                 double par)
{
    const bool x1Infinite = canonical.x1 <= kOfxFlagInfiniteMin;
    const bool y1Infinite = canonical.y1 <= kOfxFlagInfiniteMin;
    const bool x2Infinite = canonical.x2 >= kOfxFlagInfiniteMax;
    const bool y2Infinite = canonical.y2 >= kOfxFlagInfiniteMax;
    RectD finite = canonical;
    if (x1Infinite) {
        finite.x1 = 0.;
    }
    if (y1Infinite) {
        finite.y1 = 0.;
    }
    if (x2Infinite) {
        finite.x2 = 0.;
    }
    if (y2Infinite) {
        finite.y2 = 0.;
    }
    RectI ret = finite.toPixelEnclosing(level, par);
    if (x1Infinite) {
        ret.x1 = kOfxFlagInfiniteMin;
    }
    if (y1Infinite) {
        ret.y1 = kOfxFlagInfiniteMin;
    }
    if (x2Infinite) {
        ret.x2 = kOfxFlagInfiniteMax;
    }
    if (y2Infinite) {
        ret.y2 = kOfxFlagInfiniteMax;
    }

    return ret;
}

const NodeFrameRequest*
entryOf(const FrameRequestMap& request,
        const NodePtr& node)
{
    FrameRequestMap::const_iterator found = request.find(NodeCtxKey(node, 0));

    return (found == request.end()) ? 0 : found->second.get();
}

} // namespace

class RequestPassPixelRoI
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        resetProject();
        CountingTestRegistry::reset();
    }

    virtual void TearDown() OVERRIDE
    {
        CountingTestRegistry::reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    void resetProject()
    {
        ProjectPtr project = getApp()->getProject();

        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "requestPassPixelRoIPar1", 1.));
    }

    NodePtr makeSource()
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);

        EXPECT_NE(nullptr, source.get());
        if (source) {
            setParitySourceOrigin(source, 3, 5);
        }

        return source;
    }

    // A Crop reformatting to a 50 x 40 format of pixel aspect 2, reading input.
    NodePtr makeRatioTwoCrop(const NodePtr& input)
    {
        NodePtr crop = createNode(QString::fromUtf8(PLUGINID_NATRON_CROP), PLUGIN_MAJOR_NATRON_CROP);

        EXPECT_NE(nullptr, crop.get());
        if (!crop) {
            return crop;
        }
        if (input) {
            connectNodes(input, crop, 0, true);
        }
        EXPECT_TRUE(setKnobValue(crop, kNativeGeneratorParamExtent, std::string(kNativeGeneratorExtentFormat)));
        EXPECT_TRUE(setKnobValues(crop, kNatronParamFormatSize, { 50., 40. }));
        EXPECT_TRUE(setKnobValues(crop, kNatronParamFormatPar, { 2. }));
        EXPECT_TRUE(setKnobValues(crop, kCropParamReformat, { 1. }));
        EXPECT_TRUE(setKnobValues(crop, kCropParamSoftness, { 0. }));
        EXPECT_TRUE(setKnobValue(crop, kEdgeModeParam, std::string("black")));
        EXPECT_EQ(2., ownPar(crop));

        return crop;
    }

    double ownPar(const NodePtr& node)
    {
        const NodeMetadataConstPtr metadata = node->getEffectInstance()->getTimeInvariantMetadata();
        if (!metadata) {
            ADD_FAILURE() << node->getScriptName_mt_safe() << " has no metadata";

            return 1.;
        }

        return metadata->getPixelAspectRatio(-1);
    }

    // Checks the planned pixel RoI of every frame/view of request against its canonical RoI at the
    // node's own ratio, at each level, and returns how many frame/views it checked.
    int checkPixelRoIs(const FrameRequestMap& request)
    {
        int checked = 0;

        for (FrameRequestMap::const_iterator entry = request.begin(); entry != request.end(); ++entry) {
            if (!entry->first.node || !entry->second) {
                ADD_FAILURE() << "an entry of the request pass has no node or no request";
                continue;
            }
            const std::string name = entry->first.node->getScriptName_mt_safe();
            const double par = ownPar(entry->first.node);
            for (NodeFrameViewRequestData::const_iterator fv = entry->second->frames.begin(); fv != entry->second->frames.end(); ++fv) {
                const RectD& canonical = fv->second.finalData.finalRoi;
                EXPECT_EQ(expectedPixelRoI(canonical, 0, par), fv->second.finalData.finalPixelRoI)
                    << name << " at " << fv->first.time << ": " << describe(fv->second.finalData.finalPixelRoI);
                for (unsigned int level = 0; level <= kMaxCheckedLevel; ++level) {
                    RectI planned;
                    if (!entry->second->getFrameViewPixelRoI(fv->first.time, fv->first.view, level, &planned)) {
                        ADD_FAILURE() << name << " at " << fv->first.time << " has no pixel RoI";
                        break;
                    }
                    const RectI expected = expectedPixelRoI(canonical, level, par);
                    if (!(planned == expected)) {
                        ADD_FAILURE() << name << " at " << fv->first.time << " level " << level << ": planned " << describe(planned) << ", expected "
                                      << describe(expected);
                    }
                }
                ++checked;
            }
        }

        return checked;
    }

    bool plan(const NodePtr& root,
              unsigned int mipmapLevel,
              const RectD& roi,
              FrameRequestMap* request)
    {
        AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(false, 0);
        ParallelRenderArgsSetter frameArgs(kTime,
                                           ViewIdx(0),
                                           false /*isRenderUserInteraction*/,
                                           false /*isSequential*/,
                                           abortInfo,
                                           root,
                                           0 /*textureIndex*/,
                                           getApp()->getTimeLine().get(),
                                           NodePtr(),
                                           false /*isAnalysis*/,
                                           false /*draftMode*/,
                                           RenderStatsPtr());

        return EffectInstance::computeRequestPass(kTime, ViewIdx(0), mipmapLevel, roi, root, *request) != eStatusFailed;
    }
};

// A ratio-2 node's pixel RoI is its canonical RoI halved horizontally, its input's at ratio 1, at
// every level; the odd window edges make each rounding step count.
TEST_F(RequestPassPixelRoI, RatioTwoNodeAtMipmapZero)
{
    NodePtr source = makeSource();
    NodePtr crop = makeRatioTwoCrop(source);
    ASSERT_NE(nullptr, crop.get());
    ASSERT_EQ(1., ownPar(source));

    FrameRequestMap request;
    ASSERT_TRUE(plan(crop, 0, RectD(3., 5., 71., 33.), &request));
    EXPECT_GE(checkPixelRoIs(request), 2);

    const NodeFrameRequest* cropEntry = entryOf(request, crop);
    ASSERT_NE(nullptr, cropEntry);
    RectI planned;
    ASSERT_TRUE(cropEntry->getFrameViewPixelRoI(kTime, ViewIdx(0), 0, &planned));
    EXPECT_EQ(RectI(1, 5, 36, 33), planned) << describe(planned);
}

TEST_F(RequestPassPixelRoI, RatioTwoNodeAtMipmapOne)
{
    NodePtr source = makeSource();
    NodePtr crop = makeRatioTwoCrop(source);
    ASSERT_NE(nullptr, crop.get());

    FrameRequestMap request;
    ASSERT_TRUE(plan(crop, 1, RectD(3., 5., 71., 33.), &request));
    EXPECT_GE(checkPixelRoIs(request), 2);
}

// Identities forwarding to their input a frame earlier add entries at other times, each planned
// at its own node's ratio.
TEST_F(RequestPassPixelRoI, IdentityHopChain)
{
    NodePtr frameValue = createNode(QString::fromUtf8(kTestPluginIDFrameValue));
    NodePtr first = createNode(QString::fromUtf8(kTestPluginIDTimeShiftIdentity));
    NodePtr second = createNode(QString::fromUtf8(kTestPluginIDTimeShiftIdentity));
    ASSERT_NE(nullptr, frameValue.get());
    ASSERT_NE(nullptr, first.get());
    ASSERT_NE(nullptr, second.get());
    connectNodes(frameValue, first, 0, true);
    connectNodes(first, second, 0, true);
    NodePtr crop = makeRatioTwoCrop(second);
    ASSERT_NE(nullptr, crop.get());

    FrameRequestMap request;
    ASSERT_TRUE(plan(crop, 1, RectD(1., 3., 29., 31.), &request));
    EXPECT_GE(checkPixelRoIs(request), 4);

    const NodeFrameRequest* sourceEntry = entryOf(request, frameValue);
    ASSERT_NE(nullptr, sourceEntry);
    RectI planned;
    EXPECT_TRUE(sourceEntry->getFrameViewPixelRoI(kTime - 2., ViewIdx(0), 0, &planned));
}

// A node without render scale is planned at level 0 and pulls its input at scale one while the
// frame renders at mipmap 1.
TEST_F(RequestPassPixelRoI, NodePullingInputsAtScaleOne)
{
    NodePtr source = makeSource();
    NodePtr fullScale;
    {
        RenderScaleDisabledGuard noRenderScale(PLUGINID_NATRON_BLUR);
        ASSERT_TRUE(noRenderScale.valid());
        fullScale = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR), PLUGIN_MAJOR_NATRON_BLUR);
    }
    ASSERT_NE(nullptr, fullScale.get());
    ASSERT_EQ(EffectInstance::eSupportsNo, fullScale->getEffectInstance()->supportsRenderScaleMaybe());
    connectNodes(source, fullScale, 0, true);
    ASSERT_TRUE(setKnobValues(fullScale, kBlurParamSize, { 3. }));
    NodePtr crop = makeRatioTwoCrop(fullScale);
    ASSERT_NE(nullptr, crop.get());

    FrameRequestMap request;
    ASSERT_TRUE(plan(crop, 1, RectD(3., 5., 71., 33.), &request));
    EXPECT_GE(checkPixelRoIs(request), 3);
}

// Extending a planned frame merges each entry's pixel RoI as its canonical one, so the invariant
// still holds after the extension.
TEST_F(RequestPassPixelRoI, ContinuationExtension)
{
    NodePtr source = makeSource();
    NodePtr crop = makeRatioTwoCrop(source);
    ASSERT_NE(nullptr, crop.get());

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(false, 0);
    ParallelRenderArgsSetter frameArgs(kTime,
                                       ViewIdx(0),
                                       false /*isRenderUserInteraction*/,
                                       false /*isSequential*/,
                                       abortInfo,
                                       crop,
                                       0 /*textureIndex*/,
                                       getApp()->getTimeLine().get(),
                                       NodePtr(),
                                       false /*isAnalysis*/,
                                       false /*draftMode*/,
                                       RenderStatsPtr());
    FrameRequestMap request;
    ASSERT_NE(eStatusFailed, EffectInstance::computeRequestPass(kTime, ViewIdx(0), 0 /*mipmapLevel*/, RectD(3., 5., 41., 33.), crop, request));
    frameArgs.updateNodesRequest(request);
    EXPECT_GE(checkPixelRoIs(request), 2);

    RequestPassRoot extension;
    extension.node = crop;
    extension.time = kTime;
    extension.view = ViewIdx(0);
    extension.mipmapLevel = 0;
    extension.roi = RectD(41., 7., 77., 39.);
    std::vector<RequestPassNewWork> newWork;
    ASSERT_NE(eStatusFailed, EffectInstance::extendRequestPass(std::vector<RequestPassRoot>(1, extension), request, &newWork));
    EXPECT_FALSE(newWork.empty());
    EXPECT_GE(checkPixelRoIs(request), 2);

    const NodeFrameRequest* cropEntry = entryOf(request, crop);
    ASSERT_NE(nullptr, cropEntry);
    RectI planned;
    ASSERT_TRUE(cropEntry->getFrameViewPixelRoI(kTime, ViewIdx(0), 0, &planned));
    EXPECT_EQ(RectI(1, 5, 39, 39), planned) << describe(planned);
}

// An infinite request stays infinite in pixels at every level instead of wrapping around.
TEST_F(RequestPassPixelRoI, InfiniteRoIStaysInfinite)
{
    NodePtr source = makeSource();
    NodePtr crop = makeRatioTwoCrop(source);
    ASSERT_NE(nullptr, crop.get());

    FrameRequestMap request;
    ASSERT_TRUE(plan(crop, 0, RectD(kOfxFlagInfiniteMin, kOfxFlagInfiniteMin, kOfxFlagInfiniteMax, kOfxFlagInfiniteMax), &request));
    EXPECT_GE(checkPixelRoIs(request), 1);

    const NodeFrameRequest* cropEntry = entryOf(request, crop);
    ASSERT_NE(nullptr, cropEntry);
    for (unsigned int level = 0; level <= kMaxCheckedLevel; ++level) {
        RectI planned;
        ASSERT_TRUE(cropEntry->getFrameViewPixelRoI(kTime, ViewIdx(0), level, &planned));
        EXPECT_EQ(RectI(kOfxFlagInfiniteMin, kOfxFlagInfiniteMin, kOfxFlagInfiniteMax, kOfxFlagInfiniteMax), planned) << "level " << level << ": " << describe(planned);
    }
}
