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
#include <array>
#include <limits>
#include <string>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoTrail.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Time/TimeOffset.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const int kTrailLength = 3;

struct XRange {
    GeoIndex points = 0;
    double xmin = std::numeric_limits<double>::max();
    double xmax = std::numeric_limits<double>::lowest();
};

XRange
xRangeOf(const GeoDetailConstPtr& detail)
{
    XRange range;
    if (!detail) {
        return range;
    }
    range.points = detail->pointCount();
    for (GeoIndex i = 0; i < range.points; ++i) {
        const std::array<double, 3> p = detail->pointPosition(detail->pointMap().offsetFromIndex(i));
        range.xmin = std::min(range.xmin, p[0]);
        range.xmax = std::max(range.xmax, p[0]);
    }

    return range;
}

} // anon namespace

// Animated cube -> GeoTransform (X keyed 0 at frame 1 to 19 at frame 20) -> GeoTrail (Preserve
// Original, length 3) -> TimeOffset (2: each frame shows the trail of two frames earlier).
class GeoTrailGraphTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        _cube = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        ASSERT_TRUE(_cube != NULL);
        KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(_cube->getKnobByName(kGeoPrimitiveParamType));
        ASSERT_TRUE(type != NULL);
        type->setValue((int)eGeoShapeCube);

        _transform = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTRANSFORM));
        ASSERT_TRUE(_transform != NULL);
        connectNodes(_cube, _transform, 0, true);
        KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(_transform->getKnobByName(kGeoTransformParamTranslate));
        ASSERT_TRUE(translate != NULL);
        translate->setValueAtTime(1, 0., ViewSpec::all(), 0);
        translate->setValueAtTime(20, 19., ViewSpec::all(), 0);

        _trail = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTRAIL));
        ASSERT_TRUE(_trail != NULL);
        connectNodes(_transform, _trail, 0, true);
        KnobChoicePtr resultType = std::dynamic_pointer_cast<KnobChoice>(_trail->getKnobByName(kGeoTrailParamResultType));
        ASSERT_TRUE(resultType != NULL);
        resultType->setValue((int)eGeoTrailResultPreserveOriginal);
        KnobIntPtr trailLength = std::dynamic_pointer_cast<KnobInt>(_trail->getKnobByName(kGeoTrailParamTrailLength));
        ASSERT_TRUE(trailLength != NULL);
        trailLength->setValue(kTrailLength);
        KnobBoolPtr matchByAttribute = std::dynamic_pointer_cast<KnobBool>(_trail->getKnobByName(kGeoTrailParamMatchByAttribute));
        ASSERT_TRUE(matchByAttribute != NULL);
        matchByAttribute->setValue(false);

        _shift = createNode(QString::fromUtf8(PLUGINID_NATRON_TIMEOFFSET));
        ASSERT_TRUE(_shift != NULL);
        connectNodes(_trail, _shift, 0, true);
        KnobDoublePtr offset = std::dynamic_pointer_cast<KnobDouble>(_shift->getKnobByName(kTimeOffsetParamTimeOffset));
        ASSERT_TRUE(offset != NULL);
        offset->setValue(2.);
    }

    virtual void TearDown() OVERRIDE
    {
        NodePtr* nodes[] = { &_shift, &_trail, &_transform, &_cube };
        for (NodePtr* node : nodes) {
            if (*node) {
                appPTR->removeAllCacheEntriesForHolder(node->get(), true);
                (*node)->destroyNode(false, false);
                node->reset();
            }
        }
        BaseTest::TearDown();
    }

    // underRender: pulled the way a render does, with frame args set up for the whole tree;
    // otherwise the direct call the viewer's scene path and the spreadsheet make.
    XRange pull(const NodePtr& node,
                double time,
                bool underRender)
    {
        GeoDetailConstPtr detail;
        std::string error;
        EffectInstance::RenderRoIRetCode code;
        if (underRender) {
            AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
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
            code = node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), false /*byPassCache*/), &detail, &error);
        } else {
            code = node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), false /*byPassCache*/), &detail, &error);
        }
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, code) << node->getScriptName_mt_safe() << " at " << time << ": " << error;

        return xRangeOf(detail);
    }

    // What a trail of kTrailLength at `time` must cover: one copy of the moving cube per sample.
    XRange expectedTrail(double time,
                         bool underRender)
    {
        XRange expected;
        for (int k = 0; k <= kTrailLength; ++k) {
            const XRange sample = pull(_transform, time - k, underRender);
            expected.points += sample.points;
            expected.xmin = std::min(expected.xmin, sample.xmin);
            expected.xmax = std::max(expected.xmax, sample.xmax);
        }

        return expected;
    }

    void expectTrail(const XRange& actual,
                     double trailTime,
                     bool underRender,
                     const char* what)
    {
        const XRange single = pull(_transform, trailTime, underRender);
        ASSERT_GT(single.points, 0);
        const XRange expected = expectedTrail(trailTime, underRender);
        EXPECT_EQ((kTrailLength + 1) * single.points, actual.points) << what << ", trail at " << trailTime;
        EXPECT_EQ(expected.points, actual.points) << what << ", trail at " << trailTime;
        EXPECT_NEAR(expected.xmin, actual.xmin, 1e-6) << what << ", trail at " << trailTime;
        EXPECT_NEAR(expected.xmax, actual.xmax, 1e-6) << what << ", trail at " << trailTime;
        // kTrailLength frames of motion at 1 unit per frame: the copies do not collapse onto one.
        EXPECT_NEAR((double)kTrailLength, (actual.xmax - actual.xmin) - (single.xmax - single.xmin), 1e-6)
            << what << ", trail at " << trailTime;
    }

    NodePtr _cube;
    NodePtr _transform;
    NodePtr _trail;
    NodePtr _shift;
};

TEST_F(GeoTrailGraphTest, TheTrailCooksThroughGeoTrail)
{
    const bool modes[] = { true, false };
    for (bool underRender : modes) {
        SCOPED_TRACE(underRender ? "under a render" : "direct call");
        for (double time = 8.; time <= 10.; time += 1.) {
            expectTrail(pull(_trail, time, underRender), time, underRender, "GeoTrail");
        }
    }
}

TEST_F(GeoTrailGraphTest, TimeOffsetDownstreamKeepsTheTrail)
{
    const bool modes[] = { true, false };
    for (bool underRender : modes) {
        SCOPED_TRACE(underRender ? "under a render" : "direct call");
        // The shift first, so GeoTrail's first cook at each frame is the shifted request.
        for (double time = 12.; time <= 14.; time += 1.) {
            expectTrail(pull(_shift, time, underRender), time - 2., underRender, "TimeOffset");
        }
        // Then GeoTrail itself, at frames the shift already pulled it at and at frames it did not.
        for (double time = 10.; time <= 14.; time += 1.) {
            expectTrail(pull(_trail, time, underRender), time, underRender, "GeoTrail below TimeOffset");
        }
        for (double time = 12.; time <= 14.; time += 1.) {
            expectTrail(pull(_shift, time, underRender), time - 2., underRender, "TimeOffset again");
        }
    }
}

TEST_F(GeoTrailGraphTest, TimeOffsetShiftsTheTrail)
{
    const bool modes[] = { true, false };
    for (bool underRender : modes) {
        SCOPED_TRACE(underRender ? "under a render" : "direct call");
        const XRange shifted = pull(_shift, 12., underRender);
        const XRange unshifted = pull(_trail, 12., underRender);
        const XRange source = pull(_trail, 10., underRender);
        EXPECT_EQ(unshifted.points, shifted.points);
        EXPECT_NEAR(source.xmin, shifted.xmin, 1e-6);
        EXPECT_NEAR(source.xmax, shifted.xmax, 1e-6);
        EXPECT_NEAR(unshifted.xmin - 2., shifted.xmin, 1e-6);
        EXPECT_NEAR(unshifted.xmax - 2., shifted.xmax, 1e-6);
    }
}
