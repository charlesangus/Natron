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

#include <array>
#include <cmath>
#include <string>
#include <vector>

#include <QThreadPool>

#include <gtest/gtest.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoEdit.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoNodeHandles.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Geometry/GeoUVProject.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"
#include "Gui/SceneTransformTarget.h"

NATRON_NAMESPACE_USING

namespace {

const int kTranslateX = 0;
const int kRotateY = 4;
const int kRotateZ = 5;
const int kScaleX = 6;

class GeoTransformHandlesTest
    : public ::testing::Test {
protected:
    virtual void SetUp() OVERRIDE
    {
        _app = appPTR->getTopLevelInstance();
        ASSERT_TRUE(bool(_app));
        _app->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        if (_app) {
            _app->getProject()->reset(false, true);
        }
        QThreadPool::globalInstance()->waitForDone();
    }

    NodePtr create(const char* pluginID)
    {
        CreateNodeArgs args(pluginID, _app->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);

        return _app->createNode(args);
    }

    static KnobDoublePtr doubleKnob(const NodePtr& node,
                                    const char* name)
    {
        return std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
    }

    static bool handleOf(const NodePtr& node,
                         double time,
                         GeoNodeHandle* handle)
    {
        const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(node->getEffectInstance().get());
        std::vector<GeoNodeHandle> handles;
        if (!native || !native->getGeoNodeHandles(time, &handles) || handles.empty()) {
            return false;
        }
        *handle = handles.front();

        return true;
    }

    // Drags part of node's handle by change at time and writes the result as the viewer does.
    static bool drag(const NodePtr& node,
                     double time,
                     int part,
                     double change,
                     bool pivotMode = false)
    {
        GeoNodeHandle handle;
        std::vector<GeoHandleKnobValue> values;
        if (!handleOf(node, time, &handle) || !computeGeoHandleValues(handle, part, pivotMode, change, 0., &values)) {
            return false;
        }
        std::vector<SceneKnobEdit> edits;
        for (const GeoHandleKnobValue& v : values) {
            edits.push_back(makeSceneKnobEdit(v.knob, v.dimension, time, v.value));
        }
        applySceneKnobEdits(node, time, edits, nullptr, QString());

        return true;
    }

    static std::array<double, 3> value3(const KnobDoublePtr& knob,
                                        double time = 0.)
    {
        return { knob->getValueAtTime(time, 0), knob->getValueAtTime(time, 1), knob->getValueAtTime(time, 2) };
    }

    static void set3(const KnobDoublePtr& knob,
                     double x,
                     double y,
                     double z)
    {
        knob->setValue(x, ViewSpec::all(), 0);
        knob->setValue(y, ViewSpec::all(), 1);
        knob->setValue(z, ViewSpec::all(), 2);
    }

    // Drags part of node's handle in space by change at frame 0 and writes the result.
    static bool dragIn(const NodePtr& node,
                       GeoHandleSpaceEnum space,
                       int part,
                       double change,
                       bool pivotMode = false)
    {
        GeoNodeHandle handle;
        std::vector<GeoHandleKnobValue> values;
        if (!handleOf(node, 0., &handle) || !computeGeoHandleValues(geoHandleInSpace(handle, space), part, pivotMode, change, 0., &values)) {
            return false;
        }
        std::vector<SceneKnobEdit> edits;
        for (const GeoHandleKnobValue& v : values) {
            edits.push_back(makeSceneKnobEdit(v.knob, v.dimension, 0., v.value));
        }
        applySceneKnobEdits(node, 0., edits, nullptr, QString());

        return true;
    }

    AppInstancePtr _app;
};

void
expectSameRotation(const GeoMatrix4& expected,
                   const GeoMatrix4& actual)
{
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(expected[std::size_t(r * 4 + c)], actual[std::size_t(r * 4 + c)], 1e-9) << "row " << r << " column " << c;
        }
    }
}

GeoMatrix4
rotationOf(const std::array<double, 3>& degrees,
           GeoRotateOrderEnum order = eGeoRotateOrderXYZ)
{
    return geoComposeTransform({ 0., 0., 0. }, degrees, { 1., 1., 1. }, { 0., 0., 0. }, order);
}

GeoDetail
cube()
{
    GeoShapeParams p;
    p.shape = eGeoShapeCube;
    p.cubeSubdivisions = { 1, 1, 1 };
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);

    return builder.finish();
}

GeoComponentSelection
primitive(GeoIndex index)
{
    GeoComponentSelection selection;
    selection.type = eGeoComponentPrimitives;
    selection.elements.push_back(index);

    return selection;
}

std::array<double, 3>
selectionCentre(const GeoDetail& detail,
                const GeoComponentSelection& selection)
{
    std::array<double, 3> centre = { 0., 0., 0. };
    EXPECT_TRUE(GeoEdit::centre(detail, GeoEdit::targets(detail, selection), &centre));

    return centre;
}

} // namespace

TEST(GeoSelectionCentre, OnThePointMidEdgeAndAtAPrimitivesPointsCentroid)
{
    const GeoDetail detail = cube();
    const GeoIndexMap& points = detail.pointMap();

    GeoComponentSelection point;
    point.type = eGeoComponentPoints;
    point.elements.push_back(3);
    const std::array<double, 3> corner = detail.pointPosition(points.offsetFromIndex(3));
    const std::array<double, 3> onPoint = selectionCentre(detail, point);
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(corner[std::size_t(i)], onPoint[std::size_t(i)], 1e-12);
    }

    GeoEdge first;
    bool found = false;
    geoForEachEdge(detail, [&first, &found](const GeoEdge& edge, GeoOffset) {
        if (!found) {
            first = edge;
            found = true;
        }
    });
    ASSERT_TRUE(found);
    GeoComponentSelection edge;
    edge.type = eGeoComponentEdges;
    edge.edges.push_back(GeoEdge(points.indexFromOffset(first.p0), points.indexFromOffset(first.p1)));
    const std::array<double, 3> a = detail.pointPosition(first.p0);
    const std::array<double, 3> b = detail.pointPosition(first.p1);
    const std::array<double, 3> midEdge = selectionCentre(detail, edge);
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR((a[std::size_t(i)] + b[std::size_t(i)]) * 0.5, midEdge[std::size_t(i)], 1e-12);
    }

    // A cube face's corners average to the face's centre: one coordinate on the face, the others 0.
    const std::array<double, 3> face = selectionCentre(detail, primitive(0));
    int onFace = 0;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(std::abs(face[std::size_t(i)]) - 0.5) < 1e-12) {
            ++onFace;
        } else {
            EXPECT_NEAR(0., face[std::size_t(i)], 1e-12);
        }
    }
    EXPECT_EQ(1, onFace);
}

TEST_F(GeoTransformHandlesTest, TranslateDragWritesTheBoundKnob)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr translate = doubleKnob(node, kGeoTransformParamTranslate);
    ASSERT_TRUE(bool(translate));
    set3(translate, 1., 2., 3.);
    ASSERT_TRUE(drag(node, 0., kTranslateX, 1.5));
    EXPECT_DOUBLE_EQ(2.5, translate->getValue(0));
    EXPECT_DOUBLE_EQ(2., translate->getValue(1));
    EXPECT_DOUBLE_EQ(3., translate->getValue(2));
}

TEST_F(GeoTransformHandlesTest, DragOnAnAnimatedKnobSetsAKey)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr translate = doubleKnob(node, kGeoTransformParamTranslate);
    ASSERT_TRUE(bool(translate));
    translate->setValueAtTime(1., 0., ViewSpec::all(), 0);
    ASSERT_EQ(1, translate->getKeyFramesCount(ViewSpec::current(), 0));
    ASSERT_TRUE(drag(node, 5., kTranslateX, 2.));
    EXPECT_EQ(2, translate->getKeyFramesCount(ViewSpec::current(), 0));
    EXPECT_DOUBLE_EQ(2., translate->getValueAtTime(5., 0));
    EXPECT_DOUBLE_EQ(0., translate->getValueAtTime(1., 0));
}

TEST_F(GeoTransformHandlesTest, RotateRingWritesDegreesAndFrameSitsAtThePivot)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr translate = doubleKnob(node, kGeoTransformParamTranslate);
    KnobDoublePtr rotate = doubleKnob(node, kGeoTransformParamRotate);
    KnobDoublePtr pivot = doubleKnob(node, kGeoTransformParamPivot);
    ASSERT_TRUE(translate && rotate && pivot);
    set3(translate, 1., 2., 3.);
    set3(pivot, 0.5, 0., -1.);
    GeoNodeHandle handle;
    ASSERT_TRUE(handleOf(node, 0., &handle));
    EXPECT_DOUBLE_EQ(1.5, handle.origin[0]);
    EXPECT_DOUBLE_EQ(2., handle.origin[1]);
    EXPECT_DOUBLE_EQ(2., handle.origin[2]);
    ASSERT_TRUE(drag(node, 0., kRotateY, 90.));
    EXPECT_DOUBLE_EQ(0., rotate->getValue(0));
    EXPECT_DOUBLE_EQ(90., rotate->getValue(1));
    EXPECT_DOUBLE_EQ(0., rotate->getValue(2));
}

TEST_F(GeoTransformHandlesTest, PivotMoveKeepsTheGeometryInPlace)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr translate = doubleKnob(node, kGeoTransformParamTranslate);
    KnobDoublePtr rotate = doubleKnob(node, kGeoTransformParamRotate);
    KnobDoublePtr scale = doubleKnob(node, kGeoTransformParamScale);
    KnobDoublePtr pivot = doubleKnob(node, kGeoTransformParamPivot);
    ASSERT_TRUE(translate && rotate && scale && pivot);
    set3(translate, 1., 0., 0.);
    set3(rotate, 0., 0., 90.);
    set3(scale, 2., 1., 1.);
    const GeoMatrix4 before = geoComposeTransform(value3(translate), value3(rotate), value3(scale), value3(pivot), eGeoRotateOrderXYZ);
    GeoNodeHandle handle;
    ASSERT_TRUE(handleOf(node, 0., &handle));
    const std::array<double, 3> origin = handle.origin;
    ASSERT_TRUE(drag(node, 0., kTranslateX, 1., true));
    const GeoMatrix4 after = geoComposeTransform(value3(translate), value3(rotate), value3(scale), value3(pivot), eGeoRotateOrderXYZ);
    const std::array<std::array<double, 3>, 3> points = { { { 0., 0., 0. }, { 1., 2., 3. }, { -4., 0.5, 2. } } };
    for (const std::array<double, 3>& p : points) {
        const std::array<double, 3> a = geoTransformPoint(before, p);
        const std::array<double, 3> b = geoTransformPoint(after, p);
        for (int i = 0; i < 3; ++i) {
            EXPECT_NEAR(a[std::size_t(i)], b[std::size_t(i)], 1e-9);
        }
    }
    ASSERT_TRUE(handleOf(node, 0., &handle));
    EXPECT_NEAR(origin[0] + 1., handle.origin[0], 1e-9);
    EXPECT_NEAR(origin[1], handle.origin[1], 1e-9);
    EXPECT_NEAR(origin[2], handle.origin[2], 1e-9);
}

TEST_F(GeoTransformHandlesTest, RecentredHandleTurnsAboutTheSelectionCentre)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr translate = doubleKnob(node, kGeoTransformParamTranslate);
    KnobDoublePtr rotate = doubleKnob(node, kGeoTransformParamRotate);
    KnobDoublePtr scale = doubleKnob(node, kGeoTransformParamScale);
    KnobDoublePtr pivot = doubleKnob(node, kGeoTransformParamPivot);
    ASSERT_TRUE(translate && rotate && scale && pivot);
    set3(translate, 1., 0., 0.);
    set3(rotate, 0., 30., 0.);
    set3(scale, 2., 1., 1.);
    const GeoMatrix4 before = geoComposeTransform(value3(translate), value3(rotate), value3(scale), value3(pivot), eGeoRotateOrderXYZ);
    const std::array<double, 3> input = { 0.5, 0.5, 0.5 };
    const std::array<double, 3> picked = geoTransformPoint(before, input);

    GeoNodeHandle handle, recentred;
    ASSERT_TRUE(handleOf(node, 0., &handle));
    std::vector<GeoHandleKnobValue> moves;
    ASSERT_TRUE(geoHandleRecentre(handle, picked, &recentred, &moves));
    for (int i = 0; i < 3; ++i) {
        EXPECT_DOUBLE_EQ(picked[std::size_t(i)], recentred.origin[std::size_t(i)]);
    }

    // The drag writes the pivot move with the turn, as the viewer does, and the picked point,
    // on the handle, stays put while the turn moves the rest.
    std::vector<GeoHandleKnobValue> values;
    ASSERT_TRUE(computeGeoHandleValues(recentred, kRotateZ, false, 45., 0., &values));
    for (const GeoHandleKnobValue& m : moves) {
        bool dragged = false;
        for (const GeoHandleKnobValue& v : values) {
            dragged = dragged || ((v.knob == m.knob) && (v.dimension == m.dimension));
        }
        if (!dragged) {
            values.push_back(m);
        }
    }
    std::vector<SceneKnobEdit> edits;
    for (const GeoHandleKnobValue& v : values) {
        edits.push_back(makeSceneKnobEdit(v.knob, v.dimension, 0., v.value));
    }
    applySceneKnobEdits(node, 0., edits, nullptr, QString());
    const GeoMatrix4 after = geoComposeTransform(value3(translate), value3(rotate), value3(scale), value3(pivot), eGeoRotateOrderXYZ);
    const std::array<double, 3> kept = geoTransformPoint(after, input);
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(picked[std::size_t(i)], kept[std::size_t(i)], 1e-9);
    }
    const std::array<double, 3> other = { -0.5, 0.5, 0.5 };
    const std::array<double, 3> a = geoTransformPoint(before, other);
    const std::array<double, 3> b = geoTransformPoint(after, other);
    EXPECT_GT(std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]), 1e-3);
    GeoNodeHandle read;
    ASSERT_TRUE(handleOf(node, 0., &read));
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(picked[std::size_t(i)], read.origin[std::size_t(i)], 1e-9);
    }
}

TEST_F(GeoTransformHandlesTest, PrimitiveScaleBoxSizesTheCube)
{
    NodePtr node = create(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(bool(node));
    KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kGeoPrimitiveParamType));
    KnobDoublePtr size = doubleKnob(node, kGeoPrimitiveParamCubeSize);
    ASSERT_TRUE(type && size);
    type->setValue((int)eGeoShapeCube);
    set3(size, 1.5, 1., 1.);
    ASSERT_TRUE(drag(node, 0., kScaleX, 2.));
    EXPECT_DOUBLE_EQ(3., size->getValue(0));
    EXPECT_DOUBLE_EQ(1., size->getValue(1));
    EXPECT_DOUBLE_EQ(1., size->getValue(2));
}

TEST_F(GeoTransformHandlesTest, UVProjectTranslateWritesItsTranslate)
{
    NodePtr node = create(PLUGINID_NATRON_GEOUVPROJECT);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr translate = doubleKnob(node, kGeoUVProjectParamTranslate);
    ASSERT_TRUE(bool(translate));
    const double x = translate->getValue(0);
    ASSERT_TRUE(drag(node, 0., kTranslateX, 0.5));
    EXPECT_DOUBLE_EQ(x + 0.5, translate->getValue(0));
}

TEST_F(GeoTransformHandlesTest, ExpressionMakesItsPartReadOnly)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr translate = doubleKnob(node, kGeoTransformParamTranslate);
    ASSERT_TRUE(bool(translate));
    translate->setExpression(0, "2", false, false);
    GeoNodeHandle handle;
    ASSERT_TRUE(handleOf(node, 0., &handle));
    EXPECT_TRUE(geoHandlePartReadOnly(handle, kTranslateX, false));
    EXPECT_FALSE(geoHandlePartReadOnly(handle, kTranslateX + 1, false));
    EXPECT_FALSE(geoHandlePartReadOnly(handle, kRotateY, false));
}

TEST_F(GeoTransformHandlesTest, OwnerIsTheNearestGeoTransformGroupingTheSelection)
{
    NodePtr source = create(PLUGINID_NATRON_GEOPRIMITIVE);
    NodePtr a = create(PLUGINID_NATRON_GEOTRANSFORM);
    NodePtr b = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(source && a && b);
    ASSERT_TRUE(a->connectInput(source, 0));
    ASSERT_TRUE(b->connectInput(a, 0));
    const struct {
        NodePtr node;
        const char* group;
    } groups[] = { { a, "0" }, { b, "1" } };
    for (const auto& g : groups) {
        KnobStringPtr group = std::dynamic_pointer_cast<KnobString>(g.node->getKnobByName(kGeoTransformParamGroup));
        KnobChoicePtr groupType = std::dynamic_pointer_cast<KnobChoice>(g.node->getKnobByName(kGeoTransformParamGroupType));
        ASSERT_TRUE(group && groupType);
        group->setValue(g.group);
        groupType->setValueFromID("primitives", 0);
    }
    const GeoDetail detail = cube();
    EXPECT_EQ(b, findGeoHandleOwner(b, &detail, primitive(1)));
    EXPECT_EQ(a, findGeoHandleOwner(b, &detail, primitive(0)));
    EXPECT_FALSE(bool(findGeoHandleOwner(b, &detail, primitive(2))));
    a->setNodeDisabled(true);
    EXPECT_FALSE(bool(findGeoHandleOwner(b, &detail, primitive(0))));
}

TEST_F(GeoTransformHandlesTest, ASelectedPrimitiveUpstreamOffersItsScaleBoxesAndTheirDragSizesIt)
{
    NodePtr primitive = create(PLUGINID_NATRON_GEOPRIMITIVE);
    NodePtr viewed = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(primitive && viewed);
    ASSERT_TRUE(viewed->connectInput(primitive, 0));
    KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(primitive->getKnobByName(kGeoPrimitiveParamType));
    KnobDoublePtr size = doubleKnob(primitive, kGeoPrimitiveParamCubeSize);
    ASSERT_TRUE(type && size);
    type->setValue((int)eGeoShapeCube);
    set3(size, 1.5, 1., 1.);

    ASSERT_EQ(primitive, findSelectedGeoHandleNode(viewed, std::vector<NodePtr> { primitive }, 0.));
    EXPECT_EQ(primitive, findSelectedGeoHandleNode(viewed, std::vector<NodePtr> { primitive }, 0., SceneTransform::eToolScale));
    // With no part for the tool, the drag goes to the targeted components, as for an unselected node.
    EXPECT_FALSE(bool(findSelectedGeoHandleNode(viewed, std::vector<NodePtr> { primitive }, 0., SceneTransform::eToolTranslate)));
    EXPECT_FALSE(bool(findSelectedGeoHandleNode(viewed, std::vector<NodePtr> { primitive }, 0., SceneTransform::eToolRotate)));
    GeoNodeHandle handle;
    ASSERT_TRUE(handleOf(primitive, 0., &handle));
    for (int part = kScaleX; part < kScaleX + 3; ++part) {
        EXPECT_FALSE(handle.bindings[std::size_t(part)].empty()) << "part " << part;
    }
    ASSERT_TRUE(drag(primitive, 0., kScaleX, 2.));
    EXPECT_DOUBLE_EQ(3., size->getValue(0));
    EXPECT_DOUBLE_EQ(1., doubleKnob(viewed, kGeoTransformParamScale)->getValue(0));
}

TEST_F(GeoTransformHandlesTest, ASelectedGeoTransformUpstreamMovesItselfNotTheNearerOne)
{
    NodePtr source = create(PLUGINID_NATRON_GEOPRIMITIVE);
    NodePtr farther = create(PLUGINID_NATRON_GEOTRANSFORM);
    NodePtr nearer = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(source && farther && nearer);
    ASSERT_TRUE(farther->connectInput(source, 0));
    ASSERT_TRUE(nearer->connectInput(farther, 0));
    ASSERT_EQ(nearer, findGeoHandleOwner(nearer, nullptr, GeoComponentSelection()));

    const NodePtr selected = findSelectedGeoHandleNode(nearer, std::vector<NodePtr> { farther }, 0.);
    ASSERT_EQ(farther, selected);
    ASSERT_TRUE(drag(selected, 0., kTranslateX, 0.5));
    EXPECT_DOUBLE_EQ(0.5, doubleKnob(farther, kGeoTransformParamTranslate)->getValue(0));
    EXPECT_DOUBLE_EQ(0., doubleKnob(nearer, kGeoTransformParamTranslate)->getValue(0));

    // Of several selected, the last one moves.
    EXPECT_EQ(nearer, findSelectedGeoHandleNode(nearer, std::vector<NodePtr> { farther, nearer }, 0.));
    EXPECT_EQ(farther, findSelectedGeoHandleNode(nearer, std::vector<NodePtr> { nearer, farther }, 0.));
}

TEST_F(GeoTransformHandlesTest, ASelectedNodeNotUpstreamOrDisabledMovesNothing)
{
    NodePtr source = create(PLUGINID_NATRON_GEOPRIMITIVE);
    NodePtr viewed = create(PLUGINID_NATRON_GEOTRANSFORM);
    NodePtr elsewhere = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(source && viewed && elsewhere);
    ASSERT_TRUE(viewed->connectInput(source, 0));
    ASSERT_TRUE(elsewhere->connectInput(source, 0));

    EXPECT_FALSE(bool(findSelectedGeoHandleNode(viewed, std::vector<NodePtr> { elsewhere }, 0.)));
    EXPECT_FALSE(bool(findSelectedGeoHandleNode(viewed, std::vector<NodePtr>(), 0.)));
    EXPECT_FALSE(bool(findSelectedGeoHandleNode(NodePtr(), std::vector<NodePtr> { viewed }, 0.)));
    EXPECT_EQ(viewed, findSelectedGeoHandleNode(viewed, std::vector<NodePtr> { viewed, elsewhere }, 0.));
    viewed->setNodeDisabled(true);
    EXPECT_FALSE(bool(findSelectedGeoHandleNode(viewed, std::vector<NodePtr> { viewed }, 0.)));
}

TEST_F(GeoTransformHandlesTest, ANodeFeedingADisabledMergesOtherInputMovesNothing)
{
    NodePtr left = create(PLUGINID_NATRON_GEOPRIMITIVE);
    NodePtr right = create(PLUGINID_NATRON_GEOPRIMITIVE);
    NodePtr passed = create(PLUGINID_NATRON_GEOTRANSFORM);
    NodePtr dropped = create(PLUGINID_NATRON_GEOTRANSFORM);
    NodePtr merge = create(PLUGINID_NATRON_GEOMERGE);
    ASSERT_TRUE(left && right && passed && dropped && merge);
    ASSERT_TRUE(passed->connectInput(left, 0));
    ASSERT_TRUE(dropped->connectInput(right, 0));
    ASSERT_TRUE(merge->connectInput(passed, 0));
    ASSERT_TRUE(merge->connectInput(dropped, 1));
    EXPECT_EQ(dropped, findSelectedGeoHandleNode(merge, std::vector<NodePtr> { dropped }, 0.));
    EXPECT_EQ(passed, findSelectedGeoHandleNode(merge, std::vector<NodePtr> { passed }, 0.));

    // The pass-through input of a variadic merge follows its connections, so ask it once wired.
    merge->setNodeDisabled(true);
    const NodePtr throughNode = merge->getDisabledInputNode();
    EXPECT_TRUE((throughNode == passed) || (throughNode == dropped) || !throughNode);
    for (const NodePtr& candidate : { passed, dropped }) {
        const NodePtr found = findSelectedGeoHandleNode(merge, std::vector<NodePtr> { candidate }, 0.);
        if (candidate == throughNode) {
            EXPECT_EQ(candidate, found);
        } else {
            EXPECT_FALSE(bool(found));
        }
    }
}

TEST_F(GeoTransformHandlesTest, OwnerSearchStopsAtAMergeOfTwoBranches)
{
    NodePtr left = create(PLUGINID_NATRON_GEOPRIMITIVE);
    NodePtr right = create(PLUGINID_NATRON_GEOPRIMITIVE);
    NodePtr moved = create(PLUGINID_NATRON_GEOTRANSFORM);
    NodePtr merge = create(PLUGINID_NATRON_GEOMERGE);
    NodePtr after = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(left && right && moved && merge && after);
    ASSERT_TRUE(moved->connectInput(left, 0));
    ASSERT_TRUE(merge->connectInput(moved, 0));
    ASSERT_TRUE(merge->connectInput(right, 1));
    ASSERT_TRUE(after->connectInput(merge, 0));
    KnobStringPtr group = std::dynamic_pointer_cast<KnobString>(after->getKnobByName(kGeoTransformParamGroup));
    KnobChoicePtr groupType = std::dynamic_pointer_cast<KnobChoice>(after->getKnobByName(kGeoTransformParamGroupType));
    ASSERT_TRUE(group && groupType);
    group->setValue("3");
    groupType->setValueFromID("primitives", 0);
    const GeoDetail detail = cube();

    // An empty group matches any selection, so only the merge keeps moved from being taken as
    // the owner of a primitive that may come from the other branch.
    EXPECT_FALSE(bool(findGeoHandleOwner(merge, &detail, primitive(0))));
    EXPECT_FALSE(bool(findGeoHandleOwner(after, &detail, primitive(0))));
    EXPECT_EQ(after, findGeoHandleOwner(after, &detail, primitive(3)));

    ASSERT_GE(merge->disconnectInput(1), 0);
    EXPECT_EQ(moved, findGeoHandleOwner(merge, &detail, primitive(0)));
    EXPECT_EQ(moved, findGeoHandleOwner(after, &detail, primitive(0)));
}

TEST_F(GeoTransformHandlesTest, CreatedGeoTransformGroupsTheSelectionAfterTheViewedNode)
{
    NodePtr source = create(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(bool(source));
    const GeoDetail detail = cube();
    const std::array<double, 3> pivot = { 0.25, -0.5, 1. };
    NodePtr created = createGeoTransformAfter(source, &detail, primitive(3), pivot);
    ASSERT_TRUE(bool(created));
    EXPECT_EQ(std::string(PLUGINID_NATRON_GEOTRANSFORM), created->getPluginID());
    EXPECT_EQ(source, created->getInput(0));
    KnobChoicePtr groupType = std::dynamic_pointer_cast<KnobChoice>(created->getKnobByName(kGeoTransformParamGroupType));
    ASSERT_TRUE(bool(groupType));
    EXPECT_EQ(std::string("primitives"), groupType->getEntry(groupType->getValue()).id);
    EXPECT_TRUE(geoTransformGroupMatches(created, &detail, primitive(3)));
    EXPECT_FALSE(geoTransformGroupMatches(created, &detail, primitive(2)));
    const std::array<double, 3> written = value3(doubleKnob(created, kGeoTransformParamPivot));
    for (int i = 0; i < 3; ++i) {
        EXPECT_DOUBLE_EQ(pivot[std::size_t(i)], written[std::size_t(i)]);
    }
    EXPECT_EQ(created, findGeoHandleOwner(created, &detail, primitive(3)));
}

TEST(GeoHandleSpace, DecomposedRotationComposesBackInEveryOrder)
{
    const std::array<std::array<double, 3>, 4> angles = { { { 10., 20., 30. }, { -75., 40., 160. }, { 120., -60., -5. }, { 0., 89., 45. } } };
    for (int order = eGeoRotateOrderXYZ; order <= eGeoRotateOrderZYX; ++order) {
        for (const std::array<double, 3>& a : angles) {
            const GeoMatrix4 rotation = rotationOf(a, GeoRotateOrderEnum(order));
            const std::array<double, 3> found = geoDecomposeRotation(rotation, GeoRotateOrderEnum(order), a);
            expectSameRotation(rotation, rotationOf(found, GeoRotateOrderEnum(order)));
            for (int i = 0; i < 3; ++i) {
                EXPECT_NEAR(a[std::size_t(i)], found[std::size_t(i)], 1e-6) << "order " << order;
            }
        }
    }
    // Of the equivalent angles, the ones nearest the hint, a turn past 180 included.
    const std::array<double, 3> wrapped = geoDecomposeRotation(rotationOf({ 0., 0., 190. }), eGeoRotateOrderXYZ, { 0., 0., 185. });
    EXPECT_NEAR(190., wrapped[2], 1e-9);
}

TEST_F(GeoTransformHandlesTest, LocalArrowsFollowTheRotationAndWorldArrowsDoNot)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr translate = doubleKnob(node, kGeoTransformParamTranslate);
    KnobDoublePtr rotate = doubleKnob(node, kGeoTransformParamRotate);
    ASSERT_TRUE(translate && rotate);
    set3(rotate, 0., 0., 90.);
    GeoNodeHandle handle;
    ASSERT_TRUE(handleOf(node, 0., &handle));
    ASSERT_TRUE(geoHandleHasSpace(handle));
    const GeoNodeHandle local = geoHandleInSpace(handle, eGeoHandleSpaceLocal);
    EXPECT_NEAR(0., local.axes[0][0], 1e-12);
    EXPECT_NEAR(1., local.axes[0][1], 1e-12);
    EXPECT_NEAR(-1., local.axes[1][0], 1e-12);
    EXPECT_NEAR(0., local.axes[1][1], 1e-12);
    const GeoNodeHandle world = geoHandleInSpace(handle, eGeoHandleSpaceWorld);
    EXPECT_DOUBLE_EQ(1., world.axes[0][0]);
    EXPECT_DOUBLE_EQ(0., world.axes[0][1]);

    ASSERT_TRUE(dragIn(node, eGeoHandleSpaceLocal, kTranslateX, 2.));
    EXPECT_NEAR(0., translate->getValue(0), 1e-12);
    EXPECT_NEAR(2., translate->getValue(1), 1e-12);
    EXPECT_NEAR(0., translate->getValue(2), 1e-12);
    ASSERT_TRUE(dragIn(node, eGeoHandleSpaceWorld, kTranslateX, 3.));
    EXPECT_NEAR(3., translate->getValue(0), 1e-12);
    EXPECT_NEAR(2., translate->getValue(1), 1e-12);
}

TEST_F(GeoTransformHandlesTest, WorldRingTurnsAboutTheWorldAxisAndLocalRingAboutItsOwn)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr translate = doubleKnob(node, kGeoTransformParamTranslate);
    KnobDoublePtr rotate = doubleKnob(node, kGeoTransformParamRotate);
    KnobDoublePtr pivot = doubleKnob(node, kGeoTransformParamPivot);
    ASSERT_TRUE(translate && rotate && pivot);
    set3(translate, 1., 2., 3.);
    set3(pivot, 0.5, 0., -1.);
    set3(rotate, 90., 0., 0.);
    GeoNodeHandle handle;
    ASSERT_TRUE(handleOf(node, 0., &handle));
    const GeoNodeHandle world = geoHandleInSpace(handle, eGeoHandleSpaceWorld);
    EXPECT_DOUBLE_EQ(1., world.rotateAxes[2][2]);
    EXPECT_FALSE(geoHandlePartReadOnly(world, kRotateZ, false));

    // About world Z the turn comes after the transform's own rotation.
    const GeoMatrix4 expected = geoMatrixMultiply(rotationOf({ 0., 0., 30. }), rotationOf({ 90., 0., 0. }));
    ASSERT_TRUE(dragIn(node, eGeoHandleSpaceWorld, kRotateZ, 30.));
    expectSameRotation(expected, rotationOf(value3(rotate)));
    // The frame sits at pivot + translate, which a turn about it leaves where it is.
    EXPECT_DOUBLE_EQ(1., translate->getValue(0));
    EXPECT_DOUBLE_EQ(2., translate->getValue(1));
    EXPECT_DOUBLE_EQ(3., translate->getValue(2));

    // About its own Y, the turn comes before it.
    set3(rotate, 0., 0., 90.);
    const GeoMatrix4 own = geoMatrixMultiply(rotationOf({ 0., 0., 90. }), rotationOf({ 0., 25., 0. }));
    ASSERT_TRUE(dragIn(node, eGeoHandleSpaceLocal, kRotateY, 25.));
    expectSameRotation(own, rotationOf(value3(rotate)));
}

TEST_F(GeoTransformHandlesTest, PivotMoveInLocalSpaceKeepsTheGeometryInPlace)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr translate = doubleKnob(node, kGeoTransformParamTranslate);
    KnobDoublePtr rotate = doubleKnob(node, kGeoTransformParamRotate);
    KnobDoublePtr scale = doubleKnob(node, kGeoTransformParamScale);
    KnobDoublePtr pivot = doubleKnob(node, kGeoTransformParamPivot);
    ASSERT_TRUE(translate && rotate && scale && pivot);
    set3(translate, 1., 0., 0.);
    set3(rotate, 0., 0., 90.);
    set3(scale, 2., 1., 1.);
    const GeoMatrix4 before = geoComposeTransform(value3(translate), value3(rotate), value3(scale), value3(pivot), eGeoRotateOrderXYZ);
    GeoNodeHandle handle;
    ASSERT_TRUE(handleOf(node, 0., &handle));
    const std::array<double, 3> origin = handle.origin;
    ASSERT_TRUE(dragIn(node, eGeoHandleSpaceLocal, kTranslateX, 1., true));
    const GeoMatrix4 after = geoComposeTransform(value3(translate), value3(rotate), value3(scale), value3(pivot), eGeoRotateOrderXYZ);
    for (std::size_t i = 0; i < before.size(); ++i) {
        EXPECT_NEAR(before[i], after[i], 1e-9);
    }
    // The local X arrow points along world Y once turned by 90 about Z.
    ASSERT_TRUE(handleOf(node, 0., &handle));
    EXPECT_NEAR(origin[0], handle.origin[0], 1e-9);
    EXPECT_NEAR(origin[1] + 1., handle.origin[1], 1e-9);
    EXPECT_NEAR(origin[2], handle.origin[2], 1e-9);
}

TEST_F(GeoTransformHandlesTest, InvertedAndScaleOnlyHandlesHaveNoSpace)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(bool(node));
    KnobBoolPtr invert = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kGeoTransformParamInvertTransform));
    ASSERT_TRUE(invert != nullptr);
    invert->setValue(true);
    GeoNodeHandle handle;
    ASSERT_TRUE(handleOf(node, 0., &handle));
    EXPECT_FALSE(geoHandleHasSpace(handle));
    const GeoNodeHandle same = geoHandleInSpace(handle, eGeoHandleSpaceLocal);
    EXPECT_FALSE(same.turnsAboutAxes);
    for (int i = 0; i < 3; ++i) {
        for (int k = 0; k < 3; ++k) {
            EXPECT_DOUBLE_EQ(handle.axes[std::size_t(i)][std::size_t(k)], same.axes[std::size_t(i)][std::size_t(k)]);
        }
    }

    NodePtr cubeNode = create(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(bool(cubeNode));
    GeoNodeHandle box;
    ASSERT_TRUE(handleOf(cubeNode, 0., &box));
    EXPECT_FALSE(geoHandleHasSpace(box));
}

namespace {

const int kTranslateZ = 2;

typedef std::array<double, 3> Vec3;

double
dot3(const Vec3& a,
     const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3
cross3(const Vec3& a,
       const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

void
expectNear(const Vec3& expected,
           const Vec3& actual,
           const char* what)
{
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[std::size_t(i)], actual[std::size_t(i)], 1e-6) << what << " component " << i;
    }
}

void
expectRightHanded(const GeoEditFrame& frame)
{
    expectNear(frame.axes[2], cross3(frame.axes[0], frame.axes[1]), "X x Y");
    EXPECT_NEAR(0., dot3(frame.axes[0], frame.axes[1]), 1e-9);
}

const double kTilt = M_PI / 6.;

// A grid, which faces +Y, turned by kTilt about X so it faces (0, cos, sin).
GeoDetail
tiltedGrid()
{
    GeoShapeParams p;
    p.shape = eGeoShapeGrid;
    GeoDetailBuilder builder;
    buildGeoShape(p, builder);
    const double c = std::cos(kTilt);
    const double s = std::sin(kTilt);
    for (GeoIndex i = 0; i < builder.detail().pointCount(); ++i) {
        const GeoOffset o = builder.detail().pointMap().offsetFromIndex(i);
        const std::array<double, 3> a = builder.detail().pointPosition(o);
        builder.setPointPosition(o, a[0], c * a[1] - s * a[2], s * a[1] + c * a[2]);
    }

    return builder.finish();
}

GeoComponentSelection
point(GeoIndex index)
{
    GeoComponentSelection selection;
    selection.type = eGeoComponentPoints;
    selection.elements.push_back(index);

    return selection;
}

} // namespace

TEST(GeoHandleLocalFrame, APointOnATiltedPlaneTakesThePlaneNormalAsZ)
{
    const GeoDetail grid = tiltedGrid();
    GeoEditFrame frame;
    ASSERT_TRUE(GeoEdit::localFrame(grid, point(60), eGeoEditFrameMethodComponent, &frame));
    const Vec3 normal { 0., std::cos(kTilt), std::sin(kTilt) };
    expectNear(normal, frame.axes[2], "Z");
    // A point has no edge: X is world X, the world axis furthest from the normal.
    expectNear({ 1., 0., 0. }, frame.axes[0], "X");
    expectRightHanded(frame);
}

TEST(GeoHandleLocalFrame, APrimitiveTakesItsFaceNormalAndFirstEdge)
{
    const GeoDetail detail = cube();
    const GeoOffset face = detail.primitiveMap().offsetFromIndex(0);
    const GeoVertexRange vertices = detail.primitiveVertices(face);
    ASSERT_GE(vertices.count, 2);
    const Vec3 a = detail.pointPosition(detail.vertexPoint(vertices.start));
    const Vec3 b = detail.pointPosition(detail.vertexPoint(vertices.start + 1));
    const Vec3 centre = selectionCentre(detail, primitive(0));

    GeoEditFrame frame;
    ASSERT_TRUE(GeoEdit::localFrame(detail, primitive(0), eGeoEditFrameMethodComponent, &frame));
    // A cube face's normal is a world axis pointing out of the cube, through the face's centre.
    const Vec3& z = frame.axes[2];
    EXPECT_NEAR(1., std::abs(z[0]) + std::abs(z[1]) + std::abs(z[2]), 1e-9);
    EXPECT_NEAR(0.5, dot3(z, centre), 1e-9);
    // The first edge lies in the face, so it is X as it is.
    Vec3 edge { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
    const double length = std::sqrt(dot3(edge, edge));
    ASSERT_GT(length, 0.);
    for (double& v : edge) {
        v /= length;
    }
    expectNear(edge, frame.axes[0], "X");
    expectRightHanded(frame);
}

TEST(GeoHandleLocalFrame, AnUpAttributeTurnsY)
{
    GeoDetailBuilder builder(tiltedGrid());
    GeoAttribute& up = builder.addAttribute(eGeoAttribClassPoint, GeoAttributeDesc { "up", eGeoStorageFloat32, 3, eGeoTypeInfoVector, false });
    const float along[3] = { 1.f, 0.f, 1.f };
    for (GeoIndex i = 0; i < builder.detail().pointCount(); ++i) {
        up.setTuple<float>(std::size_t(builder.detail().pointMap().offsetFromIndex(i)), std::span<const float>(along, 3));
    }
    const GeoDetail grid = builder.finish();
    const Vec3 normal { 0., std::cos(kTilt), std::sin(kTilt) };
    Vec3 y { 1., 0., 1. };
    const double d = dot3(y, normal);
    for (int i = 0; i < 3; ++i) {
        y[std::size_t(i)] -= d * normal[std::size_t(i)];
    }
    const double length = std::sqrt(dot3(y, y));
    for (double& v : y) {
        v /= length;
    }
    for (GeoEditFrameMethodEnum method : { eGeoEditFrameMethodComponent, eGeoEditFrameMethodNormal }) {
        GeoEditFrame frame;
        ASSERT_TRUE(GeoEdit::localFrame(grid, point(60), method, &frame)) << "method " << int(method);
        expectNear(normal, frame.axes[2], "Z");
        expectNear(y, frame.axes[1], "Y");
        expectRightHanded(frame);
    }
}

TEST(GeoHandleLocalFrame, GlobalKeepsTheWorldAxesAndLocalFrameTakesTheNormal)
{
    const GeoDetail grid = tiltedGrid();
    GeoEditOptions options;
    options.space = eGeoEditSpaceGlobal;
    const std::vector<GeoEditIsland> islands = GeoEdit::islands(grid, point(60), options);
    ASSERT_EQ(1u, islands.size());
    EXPECT_EQ(GeoEditFrame().axes, islands[0].frame.axes);
    options.space = eGeoEditSpaceLocalFrame;
    const std::vector<GeoEditIsland> local = GeoEdit::islands(grid, point(60), options);
    ASSERT_EQ(1u, local.size());
    expectNear({ 0., std::cos(kTilt), std::sin(kTilt) }, local[0].frame.axes[2], "Local Frame Z");
}

TEST_F(GeoTransformHandlesTest, ArrowsInTheSelectionFrameMoveAlongItsNormal)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(bool(node));
    KnobDoublePtr translate = doubleKnob(node, kGeoTransformParamTranslate);
    KnobDoublePtr rotate = doubleKnob(node, kGeoTransformParamRotate);
    ASSERT_TRUE(translate && rotate);
    const GeoDetail grid = tiltedGrid();
    GeoEditFrame frame;
    ASSERT_TRUE(GeoEdit::localFrame(grid, point(60), eGeoEditFrameMethodComponent, &frame));
    GeoNodeHandle handle;
    ASSERT_TRUE(handleOf(node, 0., &handle));
    const GeoNodeHandle framed = geoHandleInFrame(handle, frame.axes);
    for (int i = 0; i < 3; ++i) {
        expectNear(frame.axes[std::size_t(i)], framed.axes[std::size_t(i)], "arrow");
        expectNear(frame.axes[std::size_t(i)], framed.rotateAxes[std::size_t(i)], "ring");
    }

    std::vector<GeoHandleKnobValue> values;
    ASSERT_TRUE(computeGeoHandleValues(framed, kTranslateZ, false, 2., 0., &values));
    std::vector<SceneKnobEdit> edits;
    for (const GeoHandleKnobValue& v : values) {
        edits.push_back(makeSceneKnobEdit(v.knob, v.dimension, 0., v.value));
    }
    applySceneKnobEdits(node, 0., edits, nullptr, QString());
    expectNear({ 0., 2. * std::cos(kTilt), 2. * std::sin(kTilt) }, value3(translate), "translate");

    // A turn on the Z ring is about the normal.
    ASSERT_TRUE(computeGeoHandleValues(framed, kRotateZ, false, 40., 0., &values));
    edits.clear();
    for (const GeoHandleKnobValue& v : values) {
        edits.push_back(makeSceneKnobEdit(v.knob, v.dimension, 0., v.value));
    }
    applySceneKnobEdits(node, 0., edits, nullptr, QString());
    const GeoMatrix4 turned = rotationOf(value3(rotate));
    const Vec3& n = frame.axes[2];
    expectNear(n, { turned[0] * n[0] + turned[1] * n[1] + turned[2] * n[2], turned[4] * n[0] + turned[5] * n[1] + turned[6] * n[2], turned[8] * n[0] + turned[9] * n[1] + turned[10] * n[2] }, "the normal, turned about itself");

    expectNear({ 1., 0., 0. }, geoHandleInSpace(handle, eGeoHandleSpaceWorld).axes[0], "World X");
}

namespace {

bool
dragPreview(const NodePtr& node,
            double time,
            const std::vector<GeoHandleKnobValue>& values,
            std::array<double, 16>* delta)
{
    const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(node->getEffectInstance().get());

    return native && native->getGeoDragPreview(time, values, delta);
}

// A point moved by a delta in GfMatrix4d's layout: a row vector times the matrix.
std::array<double, 3>
previewPoint(const std::array<double, 16>& delta,
             const std::array<double, 3>& p)
{
    std::array<double, 3> out;
    for (int c = 0; c < 3; ++c) {
        out[std::size_t(c)] = p[0] * delta[std::size_t(c)] + p[1] * delta[std::size_t(4 + c)] + p[2] * delta[std::size_t(8 + c)] + delta[std::size_t(12 + c)];
    }

    return out;
}

std::vector<std::array<double, 3>>
cookedCube(const GeoTransformParams& params)
{
    GeoShapeParams shape;
    shape.shape = eGeoShapeCube;
    shape.cubeSubdivisions = { 2, 2, 2 };
    GeoDetailBuilder builder;
    buildGeoShape(shape, builder);
    std::string error;
    EXPECT_TRUE(GeoTransform::apply(builder, params, &error)) << error;
    const GeoDetail detail = builder.finish();
    std::vector<std::array<double, 3>> points;
    for (std::size_t i = 0; i < detail.pointCount(); ++i) {
        points.push_back(detail.pointPosition(GeoOffset(i)));
    }

    return points;
}

std::vector<GeoHandleKnobValue>
knobValues(const NodePtr& node,
           const GeoTransformParams& params)
{
    std::vector<GeoHandleKnobValue> values;
    const auto add = [&](const char* name, int dimension, double value) {
        GeoHandleKnobValue v;
        v.knob = std::dynamic_pointer_cast<KnobDouble>(node->getKnobByName(name));
        v.dimension = dimension;
        v.value = value;
        values.push_back(v);
    };
    for (int d = 0; d < 3; ++d) {
        add(kGeoTransformParamTranslate, d, params.translate[std::size_t(d)]);
        add(kGeoTransformParamRotate, d, params.rotate[std::size_t(d)]);
        add(kGeoTransformParamScale, d, params.scale[std::size_t(d)]);
        add(kGeoTransformParamPivot, d, params.pivot[std::size_t(d)]);
    }
    add(kGeoTransformParamUniformScale, 0, params.uniformScale);

    return values;
}

void
setKnobs(const NodePtr& node,
         const GeoTransformParams& params)
{
    for (const GeoHandleKnobValue& v : knobValues(node, params)) {
        ASSERT_TRUE(v.knob != nullptr);
        v.knob->setValue(v.value, ViewSpec::all(), v.dimension);
    }
    const KnobChoicePtr order = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kGeoTransformParamRotateOrder));
    const KnobBoolPtr invert = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kGeoTransformParamInvertTransform));
    ASSERT_TRUE(order != nullptr);
    ASSERT_TRUE(invert != nullptr);
    order->setValue((int)params.rotateOrder, ViewSpec::all(), 0);
    invert->setValue(params.invert, ViewSpec::all(), 0);
}

} // namespace

TEST_F(GeoTransformHandlesTest, DragPreviewAnswersOnlyForAnUngroupedEnabledTransform)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(node != nullptr);
    KnobDoublePtr translate = doubleKnob(node, kGeoTransformParamTranslate);
    KnobDoublePtr scale = doubleKnob(node, kGeoTransformParamScale);
    ASSERT_TRUE(translate != nullptr);
    ASSERT_TRUE(scale != nullptr);
    std::array<double, 16> delta;
    std::vector<GeoHandleKnobValue> values(1);
    values[0].knob = translate;
    values[0].dimension = 0;
    values[0].value = 2.;
    EXPECT_TRUE(dragPreview(node, 0., {}, &delta));
    ASSERT_TRUE(dragPreview(node, 0., values, &delta));
    EXPECT_NEAR(delta[12], 2., 1e-12);

    KnobStringPtr group = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kGeoTransformParamGroup));
    ASSERT_TRUE(group != nullptr);
    group->setValue(std::string("  "), ViewSpec::all(), 0);
    EXPECT_TRUE(dragPreview(node, 0., values, &delta));
    group->setValue(std::string("0-3"), ViewSpec::all(), 0);
    EXPECT_FALSE(dragPreview(node, 0., values, &delta));
    EXPECT_FALSE(dragPreview(node, 0., {}, &delta));
    group->setValue(std::string(), ViewSpec::all(), 0);

    KnobBoolPtr disabled = node->getDisabledKnob();
    ASSERT_TRUE(disabled != nullptr);
    disabled->setValue(true, ViewSpec::all(), 0);
    EXPECT_FALSE(dragPreview(node, 0., values, &delta));
    disabled->setValue(false, ViewSpec::all(), 0);
    EXPECT_TRUE(dragPreview(node, 0., values, &delta));

    scale->setValue(0., ViewSpec::all(), 1);
    EXPECT_FALSE(dragPreview(node, 0., values, &delta));
    scale->setValue(1., ViewSpec::all(), 1);

    NodePtr other = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(other != nullptr);
    std::vector<GeoHandleKnobValue> foreign = values;
    foreign[0].knob = doubleKnob(other, kGeoTransformParamTranslate);
    EXPECT_FALSE(dragPreview(node, 0., foreign, &delta));
    EXPECT_TRUE(dragPreview(node, 0., values, &delta));
}

TEST_F(GeoTransformHandlesTest, DragPreviewMovesTheCookedPointsOntoTheDraggedCook)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(node != nullptr);
    for (const bool invert : { false, true }) {
        GeoTransformParams a;
        a.translate = { 1., -2., 0.5 };
        a.rotate = { 20., -35., 70. };
        a.scale = { 2., 0.5, 1.5 };
        a.uniformScale = 1.25;
        a.pivot = { 0.3, -0.4, 0.2 };
        a.rotateOrder = eGeoRotateOrderZXY;
        a.invert = invert;
        GeoTransformParams b = a;
        b.translate = { -0.5, 3., 1. };
        b.rotate = { -10., 50., 15. };
        b.scale = { 0.75, 1.5, 3. };
        b.uniformScale = 0.8;
        b.pivot = { -0.2, 0.6, 1. };
        setKnobs(node, a);

        std::array<double, 16> delta;
        ASSERT_TRUE(dragPreview(node, 0., knobValues(node, b), &delta)) << "invert " << invert;
        const std::vector<std::array<double, 3>> cookA = cookedCube(a);
        const std::vector<std::array<double, 3>> cookB = cookedCube(b);
        ASSERT_EQ(cookA.size(), cookB.size());
        ASSERT_FALSE(cookA.empty());
        for (std::size_t i = 0; i < cookA.size(); ++i) {
            const std::array<double, 3> moved = previewPoint(delta, cookA[i]);
            for (std::size_t k = 0; k < 3; ++k) {
                EXPECT_NEAR(moved[k], cookB[i][k], 1e-5 * std::max(1., std::abs(cookB[i][k]))) << "invert " << invert << " point " << i << " axis " << k;
            }
        }
    }
}

TEST_F(GeoTransformHandlesTest, APivotMoveDragPreviewsTheIdentity)
{
    NodePtr node = create(PLUGINID_NATRON_GEOTRANSFORM);
    ASSERT_TRUE(node != nullptr);
    KnobDoublePtr translate = doubleKnob(node, kGeoTransformParamTranslate);
    KnobDoublePtr rotate = doubleKnob(node, kGeoTransformParamRotate);
    KnobDoublePtr scale = doubleKnob(node, kGeoTransformParamScale);
    ASSERT_TRUE(translate && rotate && scale);
    set3(translate, 1., 0., 2.);
    set3(rotate, 10., 0., 90.);
    set3(scale, 2., 1., 0.5);
    GeoNodeHandle handle;
    ASSERT_TRUE(handleOf(node, 0., &handle));
    std::vector<GeoHandleKnobValue> values;
    ASSERT_TRUE(computeGeoHandleValues(handle, kTranslateX, true, 1.5, 0., &values));
    std::array<double, 16> delta;
    ASSERT_TRUE(dragPreview(node, 0., values, &delta));
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(delta[std::size_t(r * 4 + c)], r == c ? 1. : 0., 1e-9) << "row " << r << " column " << c;
        }
    }
}
