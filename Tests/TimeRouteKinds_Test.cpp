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
#include <cmath>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "DataKindTestEffect.h"
#include "DeepRenderTestEffect.h"
#include "SceneTestEffect.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/DeepImage.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoFileCache.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoScatter.h"
#include "Engine/Nodes/Geometry/GeoTrail.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Time/FrameHold.h"
#include "Engine/Nodes/Time/Retime.h"
#include "Engine/Nodes/Time/TimeOffset.h"
#include "Engine/Nodes/Time/TimeWarp.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// The smallest x of a geometry: the cube below moves along x at every frame between its keys,
// so it names the frame the geometry was cooked at.
double
xminOf(const GeoDetailConstPtr& detail)
{
    double xmin = std::numeric_limits<double>::max();
    if (!detail) {
        return xmin;
    }
    for (GeoIndex i = 0; i < detail->pointCount(); ++i) {
        const std::array<double, 3> p = detail->pointPosition(detail->pointMap().offsetFromIndex(i));
        xmin = std::min(xmin, p[0]);
    }

    return xmin;
}

std::vector<std::array<double, 3>>
velocitiesOf(const GeoDetailConstPtr& detail)
{
    std::vector<std::array<double, 3>> velocities;
    const GeoAttribute* v = detail ? detail->findAttribute(eGeoAttribClassPoint, "v") : NULL;
    if (!v || (v->storage() != eGeoStorageFloat32) || (v->tupleSize() != 3)) {
        return velocities;
    }
    for (GeoIndex i = 0; i < detail->pointCount(); ++i) {
        float f[3] = { 0.f, 0.f, 0.f };
        v->getTuple<float>((std::size_t)detail->pointMap().offsetFromIndex(i), std::span<float>(f, 3));
        velocities.push_back({ { (double)f[0], (double)f[1], (double)f[2] } });
    }

    return velocities;
}

} // anon namespace

class TimeRouteKindsTest
    : public BaseTest {
protected:
    // A cube whose x moves from 0 at frame 1 to 19 at frame 20.
    NodePtr createMovingCube()
    {
        NodePtr cube = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        EXPECT_TRUE(cube != NULL);
        if (!cube) {
            return NodePtr();
        }
        KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(cube->getKnobByName(kGeoPrimitiveParamType));
        EXPECT_TRUE(type != NULL);
        if (type) {
            type->setValue((int)eGeoShapeCube);
        }

        NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTRANSFORM));
        EXPECT_TRUE(transform != NULL);
        if (!transform) {
            return NodePtr();
        }
        connectNodes(cube, transform, 0, true);
        KnobDoublePtr translate = std::dynamic_pointer_cast<KnobDouble>(transform->getKnobByName(kGeoTransformParamTranslate));
        EXPECT_TRUE(translate != NULL);
        if (translate) {
            translate->setValueAtTime(1, 0., ViewSpec::all(), 0);
            translate->setValueAtTime(20, 19., ViewSpec::all(), 0);
        }

        return transform;
    }

    // input, passed through a GeoFileCache whose frame range is set to [first, last].
    NodePtr createBoundedCache(const NodePtr& input,
                               int first,
                               int last)
    {
        NodePtr cache = createOver(PLUGINID_NATRON_GEOFILECACHE, input);
        if (!cache) {
            return NodePtr();
        }
        setKnob<KnobChoice>(cache, kGeoFileCacheParamMode, (int)GeoFileCache::eModePassThrough);
        setKnob<KnobChoice>(cache, kGeoFileCacheParamFrameRange, (int)GeoFileCache::eFrameRangeManual);
        setKnob<KnobInt>(cache, kGeoFileCacheParamFirstFrame, first);
        setKnob<KnobInt>(cache, kGeoFileCacheParamLastFrame, last);

        return cache;
    }

    NodePtr createOver(const char* pluginID,
                       const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));
        EXPECT_TRUE(node != NULL) << pluginID;
        if (node && input) {
            connectNodes(input, node, 0, true);
        }

        return node;
    }

    template <typename K, typename V>
    void setKnob(const NodePtr& node,
                 const char* name,
                 const V& value)
    {
        std::shared_ptr<K> knob = std::dynamic_pointer_cast<K>(node->getKnobByName(name));
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
    }

    GeoDetailConstPtr geometryAt(const NodePtr& node,
                                 double time)
    {
        GeoDetailConstPtr detail;
        std::string error;
        const EffectInstance::RenderRoIRetCode code = node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0), false /*byPassCache*/), &detail, &error);
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, code) << node->getScriptName_mt_safe() << " at " << time << ": " << error;
        EXPECT_TRUE(detail != NULL) << node->getScriptName_mt_safe() << " at " << time;
        if (detail) {
            EXPECT_GT(detail->pointCount(), (GeoIndex)0) << node->getScriptName_mt_safe() << " at " << time;
        }

        return detail;
    }

    double xminAt(const NodePtr& node,
                  double time)
    {
        return xminOf(geometryAt(node, time));
    }

    // The moving cube with a point velocity "v" of one unit per frame along x, in units per second.
    NodePtr createMovingCubeWithVelocity()
    {
        NodePtr cube = createMovingCube();
        if (!cube) {
            return NodePtr();
        }
        NodePtr trail = createOver(PLUGINID_NATRON_GEOTRAIL, cube);
        if (!trail) {
            return NodePtr();
        }
        setKnob<KnobChoice>(trail, kGeoTrailParamResultType, (int)eGeoTrailResultComputeVelocity);
        setKnob<KnobBool>(trail, kGeoTrailParamMatchByAttribute, false);

        return trail;
    }

    static double sampledFrameOf(const NodePtr& node,
                                 double time)
    {
        TimeSampledEffect* effect = node ? dynamic_cast<TimeSampledEffect*>(node->getEffectInstance().get()) : NULL;
        EXPECT_TRUE(effect != NULL);
        if (!effect) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        const TimeSample::Sample s = effect->sample(time, ViewIdx(0));
        EXPECT_EQ(TimeSample::Sample::eInput, s.kind) << "at " << time;
        EXPECT_EQ((std::size_t)1, s.times.size()) << "at " << time;

        return s.times.empty() ? std::numeric_limits<double>::quiet_NaN() : s.times[0];
    }

    void expectVelocityScaled(const NodePtr& node,
                              double time,
                              const NodePtr& source,
                              double sourceTime,
                              double factor)
    {
        const GeoDetailConstPtr out = geometryAt(node, time);
        const GeoDetailConstPtr in = geometryAt(source, sourceTime);
        ASSERT_NE(nullptr, out.get());
        ASSERT_NE(nullptr, in.get());
        ASSERT_EQ(in->pointCount(), out->pointCount());
        for (GeoIndex i = 0; i < in->pointCount(); ++i) {
            const std::array<double, 3> pIn = in->pointPosition(in->pointMap().offsetFromIndex(i));
            const std::array<double, 3> pOut = out->pointPosition(out->pointMap().offsetFromIndex(i));
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(pIn[c], pOut[c], 1e-9) << "P of point " << i << " at " << time;
            }
        }
        const std::vector<std::array<double, 3>> vIn = velocitiesOf(in);
        const std::vector<std::array<double, 3>> vOut = velocitiesOf(out);
        ASSERT_EQ((std::size_t)in->pointCount(), vIn.size());
        ASSERT_EQ(vIn.size(), vOut.size());
        bool moving = false;
        for (std::size_t i = 0; i < vIn.size(); ++i) {
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(factor * vIn[i][c], vOut[i][c], 1e-4 * (1. + std::abs(vIn[i][c]))) << "v of point " << i << " at " << time;
                moving = moving || (std::abs(vIn[i][c]) > 1e-3);
            }
        }
        EXPECT_TRUE(moving) << "the source at " << sourceTime << " has no velocity to scale";
    }

    // The geometry of node at time is that of source at sourceTime.
    void expectGeometryOf(const NodePtr& node,
                          double time,
                          const NodePtr& source,
                          double sourceTime)
    {
        EXPECT_NEAR(xminAt(source, sourceTime), xminAt(node, time), 1e-9) << "at " << time << ", expected the source at " << sourceTime;
    }

    NodePtr createGroupInput(const NodePtr& group,
                             const char* pluginID)
    {
        NodeCollectionPtr collection = std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
        if (!collection) {
            return NodePtr();
        }
        CreateNodeArgs args(pluginID, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);

        return getApp()->createNode(args);
    }

    NodePtr createEmptyGroup()
    {
        CreateNodeArgs args(PLUGINID_NATRON_GROUP, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);

        return getApp()->createNode(args);
    }

    static Route routeAt(const NodePtr& node,
                         double time)
    {
        NativeEffectBase* effect = node ? dynamic_cast<NativeEffectBase*>(node->getEffectInstance().get()) : NULL;
        EXPECT_TRUE(effect != NULL);

        return effect ? effect->route(time, ViewIdx(0)) : Route::none();
    }

    // Renders node's deep data at time the way the scheduler does, and answers the time the deep
    // source upstream rendered at.
    double deepSourceTimeOf(const NodePtr& node,
                            double time)
    {
        const int rendersBefore = deepRenderTestSourceRenderCount();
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
        EffectInstance::RenderDeepRoIArgs args(time,
                                               RenderScale::identity,
                                               0 /*mipmapLevel*/,
                                               ViewIdx(0),
                                               false /*byPassCache*/,
                                               RectI(0, 0, kDeepRenderTestWidth, kDeepRenderTestHeight),
                                               RectD(),
                                               0 /*caller*/,
                                               time);
        DeepImagePtr image;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, node->getEffectInstance()->renderDeepRoI(args, &image)) << "at " << time;
        EXPECT_TRUE(image != NULL) << "at " << time;
        if (image) {
            EXPECT_GT(image->getSampleTable().getTotalSampleCount(), (U64)0) << "at " << time;
        }
        EXPECT_GT(deepRenderTestSourceRenderCount(), rendersBefore) << "at " << time;

        return deepRenderTestSourceLastTime();
    }
};

TEST_F(TimeRouteKindsTest, GeometryTakesTheKindOfItsSource)
{
    NodePtr cube = createMovingCube();
    ASSERT_TRUE(cube != NULL);
    const char* ids[] = { PLUGINID_NATRON_FRAMEHOLD, PLUGINID_NATRON_TIMEOFFSET };
    for (const char* id : ids) {
        NodePtr node = createOver(id, cube);
        ASSERT_TRUE(node != NULL);
        EXPECT_EQ(eDataKindGeometry, node->getEffectiveOutputDataKind()) << id;
        EXPECT_TRUE(node->getEffectInstance()->producesGeometryData()) << id;
        EXPECT_FALSE(node->hasPersistentMessage()) << id;
    }
}

TEST_F(TimeRouteKindsTest, FrameHoldHoldsGeometry)
{
    NodePtr cube = createMovingCube();
    ASSERT_TRUE(cube != NULL);
    NodePtr hold = createOver(PLUGINID_NATRON_FRAMEHOLD, cube);
    ASSERT_TRUE(hold != NULL);
    setKnob<KnobDouble>(hold, kFrameHoldParamFirstFrame, 5.);

    expectGeometryOf(hold, 1., cube, 5.);
    expectGeometryOf(hold, 12., cube, 5.);
    EXPECT_GT(xminAt(cube, 12.) - xminAt(cube, 5.), 6.);
}

TEST_F(TimeRouteKindsTest, FrameHoldWithAnIncrementHoldsEveryIncrementthFrameOfGeometry)
{
    NodePtr cube = createMovingCube();
    ASSERT_TRUE(cube != NULL);
    NodePtr hold = createOver(PLUGINID_NATRON_FRAMEHOLD, cube);
    ASSERT_TRUE(hold != NULL);
    setKnob<KnobDouble>(hold, kFrameHoldParamFirstFrame, 1.);
    setKnob<KnobInt>(hold, kFrameHoldParamIncrement, 3);

    expectGeometryOf(hold, 7., cube, 7.);
    expectGeometryOf(hold, 8., cube, 7.);
    expectGeometryOf(hold, 9., cube, 7.);
    expectGeometryOf(hold, 10., cube, 10.);
}

TEST_F(TimeRouteKindsTest, TimeOffsetMovesGeometryForward)
{
    NodePtr cube = createMovingCube();
    ASSERT_TRUE(cube != NULL);
    NodePtr offset = createOver(PLUGINID_NATRON_TIMEOFFSET, cube);
    ASSERT_TRUE(offset != NULL);
    setKnob<KnobDouble>(offset, kTimeOffsetParamTimeOffset, 2.);

    expectGeometryOf(offset, 10., cube, 8.);
    EXPECT_LT(xminAt(offset, 10.), xminAt(cube, 10.));

    setKnob<KnobDouble>(offset, kTimeOffsetParamTimeOffset, -3.);
    expectGeometryOf(offset, 10., cube, 13.);
}

// The moving cube reports no bounded frame range, so reverse and clip have nothing to work from.
TEST_F(TimeRouteKindsTest, ReverseAndClipSkipAnUnboundedGeometrySource)
{
    NodePtr cube = createMovingCube();
    ASSERT_TRUE(cube != NULL);
    NodePtr offset = createOver(PLUGINID_NATRON_TIMEOFFSET, cube);
    ASSERT_TRUE(offset != NULL);
    setKnob<KnobDouble>(offset, kTimeOffsetParamTimeOffset, 2.);
    setKnob<KnobBool>(offset, kTimeOffsetParamReverseInput, true);
    setKnob<KnobBool>(offset, kTimeOffsetParamClipToInputRange, true);

    expectGeometryOf(offset, 10., cube, 8.);
    expectGeometryOf(offset, 15., cube, 13.);
}

TEST_F(TimeRouteKindsTest, ReverseRunsABoundedGeometrySourceBackwards)
{
    NodePtr cube = createMovingCube();
    ASSERT_TRUE(cube != NULL);
    NodePtr cache = createBoundedCache(cube, 1, 5);
    ASSERT_TRUE(cache != NULL);
    NodePtr offset = createOver(PLUGINID_NATRON_TIMEOFFSET, cache);
    ASSERT_TRUE(offset != NULL);
    setKnob<KnobBool>(offset, kTimeOffsetParamReverseInput, true);

    expectGeometryOf(offset, 1., cube, 5.);
    expectGeometryOf(offset, 2., cube, 4.);
    expectGeometryOf(offset, 5., cube, 1.);

    setKnob<KnobDouble>(offset, kTimeOffsetParamTimeOffset, 1.);
    expectGeometryOf(offset, 3., cube, 4.);
}

TEST_F(TimeRouteKindsTest, ClipHoldsTheEndsOfABoundedGeometrySource)
{
    NodePtr cube = createMovingCube();
    ASSERT_TRUE(cube != NULL);
    NodePtr cache = createBoundedCache(cube, 1, 5);
    ASSERT_TRUE(cache != NULL);
    NodePtr offset = createOver(PLUGINID_NATRON_TIMEOFFSET, cache);
    ASSERT_TRUE(offset != NULL);
    setKnob<KnobDouble>(offset, kTimeOffsetParamTimeOffset, 2.);
    setKnob<KnobBool>(offset, kTimeOffsetParamClipToInputRange, true);

    expectGeometryOf(offset, 1., cube, 1.);
    expectGeometryOf(offset, 5., cube, 3.);
    expectGeometryOf(offset, 12., cube, 5.);
}

TEST_F(TimeRouteKindsTest, DeepIsReadAtTheRoutedTime)
{
    NodePtr offsetSource = createNode(QString::fromUtf8(kTestPluginIDDeepRenderSource));
    ASSERT_TRUE(offsetSource != NULL);
    NodePtr offset = createOver(PLUGINID_NATRON_TIMEOFFSET, offsetSource);
    ASSERT_TRUE(offset != NULL);
    setKnob<KnobDouble>(offset, kTimeOffsetParamTimeOffset, 3.);
    EXPECT_EQ(eDataKindDeep, offset->getEffectiveOutputDataKind());
    EXPECT_TRUE(offset->getEffectInstance()->producesDeepData());

    const Route offsetRoute = routeAt(offset, 10.);
    EXPECT_EQ(Route::Kind::Input, offsetRoute.kind);
    EXPECT_DOUBLE_EQ(7., offsetRoute.time);
    EXPECT_DOUBLE_EQ(7., deepSourceTimeOf(offset, 10.));

    NodePtr holdSource = createNode(QString::fromUtf8(kTestPluginIDDeepRenderSource));
    ASSERT_TRUE(holdSource != NULL);
    NodePtr hold = createOver(PLUGINID_NATRON_FRAMEHOLD, holdSource);
    ASSERT_TRUE(hold != NULL);
    setKnob<KnobDouble>(hold, kFrameHoldParamFirstFrame, 4.);
    EXPECT_EQ(eDataKindDeep, hold->getEffectiveOutputDataKind());

    EXPECT_DOUBLE_EQ(4., deepSourceTimeOf(hold, 10.));
}

TEST_F(TimeRouteKindsTest, ASceneIsRefused)
{
    const char* ids[] = { PLUGINID_NATRON_FRAMEHOLD, PLUGINID_NATRON_TIMEOFFSET };
    for (const char* id : ids) {
        SCOPED_TRACE(id);
        NodePtr scene = createNode(QString::fromUtf8(kTestPluginIDDataKindScenePolicy));
        ASSERT_TRUE(scene != NULL);
        NodePtr node = createNode(QString::fromUtf8(id));
        ASSERT_TRUE(node != NULL);

        EXPECT_EQ(Node::eCanConnectInput_incompatibleDataKind, node->canConnectInput(scene, 0));

        // A scene arriving through a pass-through connected afterwards is refused at the
        // pass-through.
        NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
        ASSERT_TRUE(dot != NULL);
        connectNodes(dot, node, 0, true);
        EXPECT_EQ(Node::eCanConnectInput_incompatibleDataKind, dot->canConnectInput(scene, 0));
        node->disconnectInput(0);

        // An edge made past the check puts the node in error and leaves it no route.
        ASSERT_TRUE(node->connectInput(scene, 0));
        EXPECT_TRUE(node->hasPersistentMessage());
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);
        EXPECT_TRUE(message.contains(QString::fromUtf8("cannot change the time of a USD scene"))) << message.toStdString();
        EXPECT_EQ(Route::Kind::None, routeAt(node, 10.).kind);

        node->disconnectInput(0);
        EXPECT_FALSE(node->hasPersistentMessage());
    }
}

TEST_F(TimeRouteKindsTest, RetimeNearestRoutesGeometry)
{
    NodePtr cube = createMovingCube();
    ASSERT_TRUE(cube != NULL);
    NodePtr retime = createOver(PLUGINID_NATRON_RETIME, cube);
    ASSERT_TRUE(retime != NULL);
    EXPECT_EQ(eDataKindGeometry, retime->getEffectiveOutputDataKind());
    EXPECT_FALSE(retime->hasPersistentMessage());
    setKnob<KnobDouble>(retime, kRetimeParamSpeed, 0.5);
    setKnob<KnobChoice>(retime, kRetimeParamFilter, (int)TimeSample::eFilterNearest);

    // Output frame t reads the source at 1 + (t - 1) * 0.5, rounded half up.
    expectGeometryOf(retime, 11., cube, 6.);
    expectGeometryOf(retime, 10., cube, 6.);
    expectGeometryOf(retime, 9., cube, 5.);
    expectGeometryOf(retime, 5., cube, 3.);
}

// Output frame 2 reads source frame 1.5: the cube's points move rigidly, so the blend's smallest
// x is the mean of the two frames'.
TEST_F(TimeRouteKindsTest, RetimeBlendInterpolatesGeometry)
{
    NodePtr cube = createMovingCube();
    ASSERT_TRUE(cube != NULL);
    NodePtr retime = createOver(PLUGINID_NATRON_RETIME, cube);
    ASSERT_TRUE(retime != NULL);
    setKnob<KnobDouble>(retime, kRetimeParamSpeed, 0.5);
    setKnob<KnobChoice>(retime, kRetimeParamFilter, (int)TimeSample::eFilterBlend);

    EXPECT_EQ(Route::Kind::None, routeAt(retime, 2.).kind);
    const double expected = 0.5 * (xminAt(cube, 1.) + xminAt(cube, 2.));
    EXPECT_GT(xminAt(cube, 2.) - xminAt(cube, 1.), 1e-3);
    EXPECT_NEAR(expected, xminAt(retime, 2.), 1e-5);
    const GeoDetailConstPtr in = geometryAt(cube, 1.);
    const GeoDetailConstPtr out = geometryAt(retime, 2.);
    ASSERT_NE(nullptr, in.get());
    ASSERT_NE(nullptr, out.get());
    EXPECT_EQ(in->pointCount(), out->pointCount());
}

// The scatter's point count changes from frame 1 to 2, so the blend takes the frame with the larger
// weight, the earlier on a tie.
TEST_F(TimeRouteKindsTest, RetimeBlendFallsBackWhenTopologyChanges)
{
    NodePtr cube = createMovingCube();
    ASSERT_TRUE(cube != NULL);
    NodePtr scatter = createOver(PLUGINID_NATRON_GEOSCATTER, cube);
    ASSERT_TRUE(scatter != NULL);
    KnobIntPtr count = std::dynamic_pointer_cast<KnobInt>(scatter->getKnobByName(kGeoScatterParamCount));
    ASSERT_TRUE(count != NULL);
    count->setValueAtTime(1, 50, ViewSpec::all(), 0);
    count->setValueAtTime(2, 60, ViewSpec::all(), 0);
    NodePtr retime = createOver(PLUGINID_NATRON_RETIME, scatter);
    ASSERT_TRUE(retime != NULL);
    setKnob<KnobDouble>(retime, kRetimeParamSpeed, 0.25);
    setKnob<KnobChoice>(retime, kRetimeParamFilter, (int)TimeSample::eFilterBlend);

    const GeoDetailConstPtr first = geometryAt(scatter, 1.);
    const GeoDetailConstPtr second = geometryAt(scatter, 2.);
    ASSERT_NE(nullptr, first.get());
    ASSERT_NE(nullptr, second.get());
    ASSERT_NE(first->pointCount(), second->pointCount());

    // Output frame 4 reads source frame 1.75, output frame 3 reads 1.5.
    const GeoDetailConstPtr at4 = geometryAt(retime, 4.);
    const GeoDetailConstPtr at3 = geometryAt(retime, 3.);
    ASSERT_NE(nullptr, at4.get());
    ASSERT_NE(nullptr, at3.get());
    EXPECT_EQ(second->contentHash(), at4->contentHash());
    EXPECT_EQ(first->contentHash(), at3->contentHash());
}

TEST_F(TimeRouteKindsTest, RetimeScalesVelocityBySpeed)
{
    NodePtr source = createMovingCubeWithVelocity();
    ASSERT_TRUE(source != NULL);
    NodePtr retime = createOver(PLUGINID_NATRON_RETIME, source);
    ASSERT_TRUE(retime != NULL);
    setKnob<KnobDouble>(retime, kRetimeParamSpeed, 2.);
    setKnob<KnobChoice>(retime, kRetimeParamFilter, (int)TimeSample::eFilterNearest);

    // Output frame 4 reads source frame 1 + 3 * 2.
    EXPECT_DOUBLE_EQ(7., sampledFrameOf(retime, 4.));
    EXPECT_EQ(Route::Kind::None, routeAt(retime, 4.).kind);
    expectVelocityScaled(retime, 4., source, 7., 2.);

    // Reversed, the original range plays from Original Out (100) downwards.
    setKnob<KnobBool>(retime, kRetimeParamReverse, true);
    const double reversed = sampledFrameOf(retime, 45.);
    EXPECT_DOUBLE_EQ(12., reversed);
    expectVelocityScaled(retime, 45., source, reversed, -2.);
}

TEST_F(TimeRouteKindsTest, TimeWarpHoldZeroesVelocity)
{
    NodePtr source = createMovingCubeWithVelocity();
    ASSERT_TRUE(source != NULL);
    NodePtr warp = createOver(PLUGINID_NATRON_TIMEWARP, source);
    ASSERT_TRUE(warp != NULL);
    KnobDoublePtr lookup = std::dynamic_pointer_cast<KnobDouble>(warp->getKnobByName(kTimeWarpParamLookup));
    ASSERT_TRUE(lookup != NULL);
    lookup->removeAnimation(ViewSpec::all(), 0);
    lookup->setValueAtTime(1, 10., ViewSpec::all(), 0);
    lookup->setValueAtTime(20, 10., ViewSpec::all(), 0);

    EXPECT_EQ(Route::Kind::None, routeAt(warp, 5.).kind);
    expectVelocityScaled(warp, 5., source, 10., 0.);
}

TEST_F(TimeRouteKindsTest, SpeedOneKeepsTheRoute)
{
    NodePtr source = createMovingCubeWithVelocity();
    ASSERT_TRUE(source != NULL);
    NodePtr retime = createOver(PLUGINID_NATRON_RETIME, source);
    ASSERT_TRUE(retime != NULL);
    setKnob<KnobChoice>(retime, kRetimeParamFilter, (int)TimeSample::eFilterNearest);

    const Route r = routeAt(retime, 5.);
    EXPECT_EQ(Route::Kind::Input, r.kind);
    EXPECT_DOUBLE_EQ(5., r.time);
    const GeoDetailConstPtr out = geometryAt(retime, 5.);
    const GeoDetailConstPtr in = geometryAt(source, 5.);
    ASSERT_NE(nullptr, out.get());
    ASSERT_NE(nullptr, in.get());
    EXPECT_FALSE(velocitiesOf(in).empty());
    EXPECT_EQ(in->contentHash(), out->contentHash());
}

TEST_F(TimeRouteKindsTest, TimeWarpRoutesGeometryAtTheLookup)
{
    NodePtr cube = createMovingCube();
    ASSERT_TRUE(cube != NULL);
    NodePtr warp = createOver(PLUGINID_NATRON_TIMEWARP, cube);
    ASSERT_TRUE(warp != NULL);
    EXPECT_EQ(eDataKindGeometry, warp->getEffectiveOutputDataKind());
    EXPECT_FALSE(warp->hasPersistentMessage());
    KnobDoublePtr lookup = std::dynamic_pointer_cast<KnobDouble>(warp->getKnobByName(kTimeWarpParamLookup));
    ASSERT_TRUE(lookup != NULL);
    lookup->removeAnimation(ViewSpec::all(), 0);
    lookup->setValueAtTime(1, 15., ViewSpec::all(), 0);
    lookup->setValueAtTime(20, 15., ViewSpec::all(), 0);

    expectGeometryOf(warp, 3., cube, 15.);
    expectGeometryOf(warp, 12., cube, 15.);
}

TEST_F(TimeRouteKindsTest, RetimeRoutesDeep)
{
    NodePtr source = createNode(QString::fromUtf8(kTestPluginIDDeepRenderSource));
    ASSERT_TRUE(source != NULL);
    NodePtr retime = createOver(PLUGINID_NATRON_RETIME, source);
    ASSERT_TRUE(retime != NULL);
    setKnob<KnobDouble>(retime, kRetimeParamSpeed, 0.5);
    EXPECT_EQ(eDataKindDeep, retime->getEffectiveOutputDataKind());
    EXPECT_TRUE(retime->getEffectInstance()->producesDeepData());

    const Route whole = routeAt(retime, 11.);
    EXPECT_EQ(Route::Kind::Input, whole.kind);
    EXPECT_DOUBLE_EQ(6., whole.time);
    EXPECT_DOUBLE_EQ(6., deepSourceTimeOf(retime, 11.));

    // Frame 10 reads 5.5, a tie between 5 and 6 that goes to the earlier.
    EXPECT_DOUBLE_EQ(5., deepSourceTimeOf(retime, 10.));
}

TEST_F(TimeRouteKindsTest, ADeepBlendNeedsOnlyItsHeaviestFrame)
{
    NodePtr source = createNode(QString::fromUtf8(kTestPluginIDDeepRenderSource));
    ASSERT_TRUE(source != NULL);
    NodePtr retime = createOver(PLUGINID_NATRON_RETIME, source);
    ASSERT_TRUE(retime != NULL);
    setKnob<KnobDouble>(retime, kRetimeParamSpeed, 0.25);
    setKnob<KnobChoice>(retime, kRetimeParamFilter, (int)TimeSample::eFilterBlend);
    TimeSampledEffect* effect = dynamic_cast<TimeSampledEffect*>(retime->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);

    // Output frame 4 reads source frame 1.75: frame 1 weighs 0.25, frame 2 weighs 0.75.
    const TimeSample::Sample s = effect->sample(4., ViewIdx(0));
    ASSERT_EQ(TimeSample::Sample::eBlend, s.kind);
    const FramesNeededMap frames = effect->getFramesNeeded(4., ViewIdx(0));
    ASSERT_EQ((std::size_t)1, frames.size());
    const FramesNeededMap::const_iterator input = frames.find(0);
    ASSERT_TRUE(input != frames.end());
    const FrameRangesMap::const_iterator view = input->second.find(ViewIdx(0));
    ASSERT_TRUE(view != input->second.end());
    ASSERT_EQ((std::size_t)1, view->second.size());
    EXPECT_DOUBLE_EQ(2., view->second[0].min);
    EXPECT_DOUBLE_EQ(2., view->second[0].max);
    EXPECT_DOUBLE_EQ(2., deepSourceTimeOf(retime, 4.));
}

TEST_F(TimeRouteKindsTest, TimeWarpSpeedIsTheLookupSlope)
{
    NodePtr cube = createMovingCube();
    ASSERT_TRUE(cube != NULL);
    NodePtr warp = createOver(PLUGINID_NATRON_TIMEWARP, cube);
    ASSERT_TRUE(warp != NULL);
    KnobDoublePtr lookup = std::dynamic_pointer_cast<KnobDouble>(warp->getKnobByName(kTimeWarpParamLookup));
    ASSERT_TRUE(lookup != NULL);
    lookup->removeAnimation(ViewSpec::all(), 0);
    lookup->setValueAtTime(1, 1., ViewSpec::all(), 0);
    lookup->setValueAtTime(5, 20., ViewSpec::all(), 0);
    lookup->setValueAtTime(9, 22., ViewSpec::all(), 0);
    for (double frame : { 1., 5., 9. }) {
        KeyFrame key;
        EXPECT_TRUE(lookup->setInterpolationAtTime(eCurveChangeReasonInternal, ViewSpec::all(), 0, frame, eKeyframeTypeCubic, &key));
    }
    TimeSampledEffect* effect = dynamic_cast<TimeSampledEffect*>(warp->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);

    // Across a curved key segment a one-frame secant differs from the slope.
    const double slope = lookup->getDerivativeAtTime(3., ViewSpec(0), 0);
    const double secant = lookup->getValueAtTime(3.5, 0, ViewIdx(0)) - lookup->getValueAtTime(2.5, 0, ViewIdx(0));
    EXPECT_GT(std::abs(secant - slope), 1e-3);
    EXPECT_NEAR(slope, effect->speed(3., ViewIdx(0)), 1e-9);
}

TEST_F(TimeRouteKindsTest, ARetimeRefusesAScene)
{
    NodePtr scene = createNode(QString::fromUtf8(kTestPluginIDDataKindScenePolicy));
    ASSERT_TRUE(scene != NULL);
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_RETIME));
    ASSERT_TRUE(node != NULL);

    EXPECT_EQ(Node::eCanConnectInput_incompatibleDataKind, node->canConnectInput(scene, 0));

    ASSERT_TRUE(node->connectInput(scene, 0));
    EXPECT_TRUE(node->hasPersistentMessage());
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.contains(QString::fromUtf8("cannot change the time of a USD scene"))) << message.toStdString();
    EXPECT_EQ(Route::Kind::None, routeAt(node, 10.).kind);

    node->disconnectInput(0);
    EXPECT_FALSE(node->hasPersistentMessage());

    NodePtr source = createNode(QString::fromUtf8(kTestPluginIDSceneSource));
    ASSERT_TRUE(source != NULL);
    NodePtr evaluated = createNode(QString::fromUtf8(PLUGINID_NATRON_RETIME));
    ASSERT_TRUE(evaluated != NULL);
    ASSERT_TRUE(evaluated->connectInput(source, 0));
    ScenePayload payload;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed,
              evaluated->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
    EXPECT_NE(std::string::npos, error.find("cannot change the time of a USD scene")) << error;
}

TEST_F(TimeRouteKindsTest, ATimeWarpRefusesAScene)
{
    NodePtr scene = createNode(QString::fromUtf8(kTestPluginIDDataKindScenePolicy));
    ASSERT_TRUE(scene != NULL);
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_TIMEWARP));
    ASSERT_TRUE(node != NULL);

    EXPECT_EQ(Node::eCanConnectInput_incompatibleDataKind, node->canConnectInput(scene, 0));

    ASSERT_TRUE(node->connectInput(scene, 0));
    EXPECT_TRUE(node->hasPersistentMessage());
    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_TRUE(message.contains(QString::fromUtf8("cannot change the time of a USD scene"))) << message.toStdString();
    EXPECT_EQ(Route::Kind::None, routeAt(node, 10.).kind);

    node->disconnectInput(0);
    EXPECT_FALSE(node->hasPersistentMessage());

    NodePtr source = createNode(QString::fromUtf8(kTestPluginIDSceneSource));
    ASSERT_TRUE(source != NULL);
    NodePtr evaluated = createNode(QString::fromUtf8(PLUGINID_NATRON_TIMEWARP));
    ASSERT_TRUE(evaluated != NULL);
    ASSERT_TRUE(evaluated->connectInput(source, 0));
    ScenePayload payload;
    std::string error;
    EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed,
              evaluated->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
    EXPECT_NE(std::string::npos, error.find("cannot change the time of a USD scene")) << error;
}

TEST_F(TimeRouteKindsTest, TheKindFollowsAReconnectedSource)
{
    const char* ids[] = { PLUGINID_NATRON_FRAMEHOLD, PLUGINID_NATRON_TIMEOFFSET };
    for (const char* id : ids) {
        SCOPED_TRACE(id);
        NodePtr node = createNode(QString::fromUtf8(id));
        NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
        ASSERT_TRUE(node != NULL);
        ASSERT_TRUE(dot != NULL);
        connectNodes(node, dot, 0, true);

        NodePtr image = createNode(QString::fromUtf8(kTestPluginIDImageRenderSource));
        NodePtr geometry = createNode(QString::fromUtf8(kTestPluginIDDataKindGeometrySource));
        ASSERT_TRUE(image != NULL);
        ASSERT_TRUE(geometry != NULL);

        ASSERT_TRUE(node->connectInput(image, 0));
        EXPECT_EQ(eDataKindImage, node->getEffectiveOutputDataKind());
        EXPECT_EQ(eDataKindImage, dot->getEffectiveOutputDataKind());

        node->disconnectInput(0);
        ASSERT_TRUE(node->connectInput(geometry, 0));
        EXPECT_EQ(eDataKindGeometry, node->getEffectiveOutputDataKind());
        EXPECT_EQ(eDataKindGeometry, dot->getEffectiveOutputDataKind());
        EXPECT_FALSE(node->hasPersistentMessage());

        node->disconnectInput(0);
        ASSERT_TRUE(node->connectInput(image, 0));
        EXPECT_EQ(eDataKindImage, node->getEffectiveOutputDataKind());
        EXPECT_EQ(eDataKindImage, dot->getEffectiveOutputDataKind());
        EXPECT_FALSE(node->getEffectInstance()->producesGeometryData());
        EXPECT_FALSE(node->hasPersistentMessage());
    }
}

TEST_F(TimeRouteKindsTest, ATimeNodeBetweenTwoDotsRoutesAndRefuses)
{
    const char* ids[] = { PLUGINID_NATRON_FRAMEHOLD, PLUGINID_NATRON_TIMEOFFSET };
    for (const char* id : ids) {
        SCOPED_TRACE(id);
        NodePtr geometry = createNode(QString::fromUtf8(kTestPluginIDDataKindGeometrySource));
        NodePtr dotBefore = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
        NodePtr node = createNode(QString::fromUtf8(id));
        NodePtr dotAfter = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
        NodePtr sink = createNode(QString::fromUtf8(kTestPluginIDDataKindGeometrySink));
        ASSERT_TRUE(geometry && dotBefore && node && dotAfter && sink);

        ASSERT_TRUE(dotBefore->connectInput(geometry, 0));
        ASSERT_TRUE(node->connectInput(dotBefore, 0));
        ASSERT_TRUE(dotAfter->connectInput(node, 0));
        ASSERT_TRUE(sink->connectInput(dotAfter, 0));

        EXPECT_EQ(eDataKindGeometry, dotBefore->getEffectiveOutputDataKind());
        EXPECT_EQ(eDataKindGeometry, node->getEffectiveOutputDataKind());
        EXPECT_EQ(eDataKindGeometry, dotAfter->getEffectiveOutputDataKind());
        EXPECT_FALSE(node->hasPersistentMessage());

        NodePtr scene = createNode(QString::fromUtf8(kTestPluginIDDataKindScenePolicy));
        NodePtr imageSink = createNode(QString::fromUtf8(kTestPluginIDDataKindImageSink));
        ASSERT_TRUE(scene && imageSink);
        EXPECT_EQ(Node::eCanConnectInput_incompatibleDataKind, imageSink->canConnectInput(dotAfter, 0));

        // With the time node between, a scene is refused at the first Dot.
        dotBefore->disconnectInput(0);
        EXPECT_EQ(Node::eCanConnectInput_incompatibleDataKind, dotBefore->canConnectInput(scene, 0));
    }
}

TEST_F(TimeRouteKindsTest, ASceneIsRefusedAcrossAGroupBoundary)
{
    const char* ids[] = { PLUGINID_NATRON_FRAMEHOLD, PLUGINID_NATRON_TIMEOFFSET };
    for (const char* id : ids) {
        SCOPED_TRACE(id);
        NodePtr group = createEmptyGroup();
        ASSERT_TRUE(group != NULL);
        NodePtr groupInput = createGroupInput(group, PLUGINID_NATRON_INPUT);
        NodePtr inner = createGroupInput(group, id);
        NodePtr groupOutput = createGroupInput(group, PLUGINID_NATRON_OUTPUT);
        ASSERT_TRUE(groupInput && inner && groupOutput);
        ASSERT_TRUE(inner->connectInput(groupInput, 0));
        ASSERT_TRUE(groupOutput->connectInput(inner, 0));
        ASSERT_GE(group->getNInputs(), 1);

        NodePtr scene = createNode(QString::fromUtf8(kTestPluginIDDataKindScenePolicy));
        NodePtr image = createNode(QString::fromUtf8(kTestPluginIDImageRenderSource));
        NodePtr geometry = createNode(QString::fromUtf8(kTestPluginIDDataKindGeometrySource));
        ASSERT_TRUE(scene && image && geometry);

        EXPECT_EQ(Node::eCanConnectInput_incompatibleDataKind, group->canConnectInput(scene, 0));
        EXPECT_EQ(Node::eCanConnectInput_ok, group->canConnectInput(image, 0));
        EXPECT_EQ(Node::eCanConnectInput_ok, group->canConnectInput(geometry, 0));
    }
}

TEST_F(TimeRouteKindsTest, EvaluatingASceneThroughATimeNodeFailsWithTheMessage)
{
    const char* ids[] = { PLUGINID_NATRON_FRAMEHOLD, PLUGINID_NATRON_TIMEOFFSET };
    for (const char* id : ids) {
        SCOPED_TRACE(id);
        // A source that produces a scene, so the evaluation reaches the time node's own action.
        NodePtr scene = createNode(QString::fromUtf8(kTestPluginIDSceneSource));
        NodePtr node = createNode(QString::fromUtf8(id));
        ASSERT_TRUE(scene && node);
        ASSERT_TRUE(node->connectInput(scene, 0));

        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
        EXPECT_NE(std::string::npos, error.find("cannot change the time of a USD scene")) << error;
    }
}

// Nothing upstream gives an unconnected node a kind, so a scene input would otherwise resolve it
// as a scene.
TEST_F(TimeRouteKindsTest, AnUnconnectedTimeNodeIsRefusedAtASceneInputAndRendersBlack)
{
    const char* ids[] = { PLUGINID_NATRON_FRAMEHOLD, PLUGINID_NATRON_TIMEOFFSET };
    for (const char* id : ids) {
        SCOPED_TRACE(id);
        NodePtr node = createNode(QString::fromUtf8(id));
        NodePtr sceneSink = createNode(QString::fromUtf8(kTestPluginIDDataKindSceneSink));
        NodePtr imageSink = createNode(QString::fromUtf8(kTestPluginIDDataKindImageSink));
        ASSERT_TRUE(node && sceneSink && imageSink);

        EXPECT_EQ(Node::eCanConnectInput_incompatibleDataKind, sceneSink->canConnectInput(node, 0));
        EXPECT_EQ(Node::eCanConnectInput_ok, imageSink->canConnectInput(node, 0));

        EXPECT_EQ(Route::Kind::Black, routeAt(node, 10.).kind);
        ASSERT_TRUE(imageSink->connectInput(node, 0));
        EXPECT_EQ(Route::Kind::Black, routeAt(node, 10.).kind);
    }
}

// The frame args the setter installs without walking upstream carry no frame-varying answer: a
// cache keyed as time-invariant would serve the first time's geometry at the next. The source
// holds such args; the time node above it pulls it at other times.
TEST_F(TimeRouteKindsTest, GeometryIsNotServedStaleWhereTheFrameArgsAreUncomputed)
{
    NodePtr cube = createMovingCube();
    ASSERT_TRUE(cube != NULL);
    NodePtr offset = createOver(PLUGINID_NATRON_TIMEOFFSET, cube);
    ASSERT_TRUE(offset != NULL);
    setKnob<KnobDouble>(offset, kTimeOffsetParamTimeOffset, 2.);

    AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    ParallelRenderArgsSetter frameRenderArgs(10.,
                                             ViewIdx(0),
                                             true /*isRenderUserInteraction*/,
                                             false /*isSequential*/,
                                             abortInfo,
                                             cube,
                                             0 /*textureIndex*/,
                                             getApp()->getTimeLine().get(),
                                             NodePtr(),
                                             false /*isAnalysis*/,
                                             false /*draftMode*/,
                                             RenderStatsPtr(),
                                             false /*setUpstreamArgs*/);
    ParallelRenderArgsPtr args = cube->getEffectInstance()->getFrameArgs();
    ASSERT_TRUE(args != NULL);
    EXPECT_FALSE(args->frameVaryingComputed);

    expectGeometryOf(offset, 10., cube, 8.);
    expectGeometryOf(offset, 12., cube, 10.);
    EXPECT_NE(xminAt(cube, 8.), xminAt(cube, 10.));
    EXPECT_NE(xminAt(offset, 10.), xminAt(offset, 12.));
}
