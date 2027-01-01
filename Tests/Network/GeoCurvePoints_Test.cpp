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
#include <chrono>
#include <functional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QThread>

#include "BaseTest.h"
#include "GeoRenderTestEffect.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoCurvePoints.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGeometry.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetReadPins.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSceneRead.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING

namespace {
const double kTolerance = 1e-5;
} // namespace

class GeoCurvePointsTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        appPTR->clearAllCaches();
        KnobInt* const range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        ASSERT_TRUE(range != nullptr);
        range->setValue(1, ViewSpec::all(), 0);
        range->setValue(3, ViewSpec::all(), 1);
    }

    virtual void TearDown() OVERRIDE
    {
        appPTR->clearAllCaches();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const NodeCollectionPtr& collection,
                   const std::string& name)
    {
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        const NodePtr node = getApp()->createNode(args);
        EXPECT_TRUE(node != nullptr) << pluginId;
        if (node) {
            node->setScriptName(name);
        }

        return node;
    }

    // Net/Reader, a Geometry node reading the P of source.
    NodePtr createReader(const std::string& source)
    {
        const NodePtr network = create(PLUGINID_NATRON_CURVENETWORK, getApp()->getProject(), "Net");
        if (!network) {
            return NodePtr();
        }
        const NodePtr reader = create(PLUGINID_CURVE_GEOMETRY, std::dynamic_pointer_cast<NodeCollection>(network->getEffectInstance()), "Reader");
        CurveNetGeometry* const effect = reader ? dynamic_cast<CurveNetGeometry*>(reader->getEffectInstance().get()) : nullptr;
        KnobString* const sourceKnob = effect ? dynamic_cast<KnobString*>(effect->getAttributeKnob(kCurveNetGeometryParamSource).get()) : nullptr;
        EXPECT_TRUE(sourceKnob != nullptr);
        if (!sourceKnob) {
            return NodePtr();
        }
        sourceKnob->setValue(source);
        pumpPosted();

        return reader;
    }

    // GeoCurvePoints over input, reading curves.
    NodePtr createPoints(const NodePtr& input,
                         const std::string& curves)
    {
        const NodePtr points = create(PLUGINID_NATRON_GEOCURVEPOINTS, getApp()->getProject(), "Points");
        if (!points) {
            return NodePtr();
        }
        EXPECT_TRUE(points->connectInput(input, 0));
        setCurves(points, curves);

        return points;
    }

    static void setCurves(const NodePtr& points,
                          const std::string& curves)
    {
        KnobString* const knob = dynamic_cast<KnobString*>(points->getKnobByName(kGeoCurvePointsParamCurves).get());
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(curves);
        pumpPosted();
    }

    // The test triangle moved along x by 0, 1 and 2 at frames 1, 2 and 3.
    NodePtr createMove(const NodePtr& triangle)
    {
        const NodePtr move = create(PLUGINID_NATRON_GEOTRANSFORM, getApp()->getProject(), "Move");
        if (!move) {
            return NodePtr();
        }
        EXPECT_TRUE(move->connectInput(triangle, 0));
        for (int frame = 1; frame <= 3; ++frame) {
            translateOf(move)->setValueAtTime(frame, frame - 1., ViewSpec::all(), 0);
        }

        return move;
    }

    static KnobDouble* translateOf(const NodePtr& move)
    {
        KnobDouble* const translate = dynamic_cast<KnobDouble*>(move->getKnobByName(kGeoTransformParamTranslate).get());
        EXPECT_TRUE(translate != nullptr);

        return translate;
    }

    CurveNetReadPins& pins()
    {
        return *getApp()->getCurveNetReadPins();
    }

    static GeoCurvePoints* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<GeoCurvePoints*>(node->getEffectInstance().get()) : nullptr;
    }

    // Runs the event loop until done() holds. The limit only ends a test that would hang.
    static bool pumpUntil(const std::function<bool()>& done)
    {
        const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!done()) {
            if (std::chrono::steady_clock::now() > limit) {
                return false;
            }
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }

        return true;
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    static bool render(const NodePtr& node,
                       double frame,
                       GeoDetailConstPtr* detail,
                       std::string* error)
    {
        return readCurveNetGeometry(node, frame, CurveNetCookContext(CurveNetCookSettings()), detail, error);
    }

    static void expectPoint(const GeoDetail& detail,
                            int index,
                            const std::array<double, 3>& expected)
    {
        const std::array<double, 3> p = detail.pointPosition(detail.pointMap().offsetFromIndex(index));
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(expected[c], p[c], kTolerance) << "point " << index << " component " << c;
        }
    }
};

TEST_F(GeoCurvePointsTest, WritesP)
{
    const NodePtr triangle = create(kTestPluginIDGeoRenderTriangle, getApp()->getProject(), "Triangle");
    ASSERT_TRUE(bool(triangle));
    ASSERT_TRUE(bool(createMove(triangle)));
    const NodePtr reader = createReader("Move");
    ASSERT_TRUE(bool(reader));
    const NodePtr points = createPoints(triangle, "Net/Reader");
    ASSERT_TRUE(effectOf(points) != nullptr);
    EXPECT_EQ(std::string(), effectOf(points)->readError());
    ASSERT_TRUE(pumpUntil([&]() { return bool(pins().pin(reader)->set); }));
    pumpPosted();

    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_TRUE(render(points, 2., &detail, &error)) << error;
    ASSERT_TRUE(bool(detail));
    ASSERT_EQ(3, detail->pointCount());
    expectPoint(*detail, 0, { 1., 0., 0. });
    expectPoint(*detail, 1, { 2., 0., 0. });
    expectPoint(*detail, 2, { 1., 1., 0. });

    ASSERT_TRUE(render(points, 3., &detail, &error)) << error;
    expectPoint(*detail, 1, { 3., 0., 0. });
}

TEST_F(GeoCurvePointsTest, HashFollowsPublish)
{
    const NodePtr triangle = create(kTestPluginIDGeoRenderTriangle, getApp()->getProject(), "Triangle");
    ASSERT_TRUE(bool(triangle));
    const NodePtr move = createMove(triangle);
    ASSERT_TRUE(bool(move));
    const NodePtr reader = createReader("Move");
    ASSERT_TRUE(bool(reader));
    const NodePtr points = createPoints(triangle, "Net/Reader");
    ASSERT_TRUE(effectOf(points) != nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return bool(pins().pin(reader)->set); }));
    pumpPosted();

    const U64 before = points->getContentHash();
    const U64 serial = pins().pin(reader)->serial;
    translateOf(move)->setValueAtTime(2., 5., ViewSpec::all(), 0);
    // Nothing is published yet, so the points still render the pinned curves.
    EXPECT_EQ(before, points->getContentHash());

    ASSERT_TRUE(pumpUntil([&]() { return pins().pin(reader)->serial != serial; }));
    pumpPosted();
    EXPECT_NE(before, points->getContentHash());

    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_TRUE(render(points, 2., &detail, &error)) << error;
    ASSERT_TRUE(bool(detail));
    expectPoint(*detail, 1, { 6., 0., 0. });
}

TEST_F(GeoCurvePointsTest, CycleRefused)
{
    const NodePtr triangle = create(kTestPluginIDGeoRenderTriangle, getApp()->getProject(), "Triangle");
    ASSERT_TRUE(bool(triangle));
    const NodePtr points = createPoints(triangle, "");
    ASSERT_TRUE(effectOf(points) != nullptr);
    const NodePtr reader = createReader("Points");
    ASSERT_TRUE(bool(reader));

    setCurves(points, "Net/Reader");
    const std::string refusal = effectOf(points)->readError();
    EXPECT_NE(std::string::npos, refusal.find("cycle")) << refusal;
    std::vector<NodePtr> sources;
    points->getEffectInstance()->appendExtraHashSources(&sources);
    EXPECT_TRUE(sources.empty());

    GeoDetailConstPtr detail;
    std::string error;
    EXPECT_FALSE(render(points, 1., &detail, &error));
}

TEST_F(GeoCurvePointsTest, RenameFollowed)
{
    const NodePtr triangle = create(kTestPluginIDGeoRenderTriangle, getApp()->getProject(), "Triangle");
    ASSERT_TRUE(bool(triangle));
    ASSERT_TRUE(bool(createMove(triangle)));
    const NodePtr reader = createReader("Move");
    ASSERT_TRUE(bool(reader));
    const NodePtr network = getApp()->getProject()->getNodeByName("Net");
    ASSERT_TRUE(bool(network));
    const NodePtr points = createPoints(triangle, "Net/Reader");
    ASSERT_TRUE(effectOf(points) != nullptr);
    KnobString* const curves = dynamic_cast<KnobString*>(points->getKnobByName(kGeoCurvePointsParamCurves).get());
    ASSERT_TRUE(curves != nullptr);

    network->setScriptName("Shot");
    pumpPosted();
    EXPECT_EQ(std::string("Shot/Reader"), curves->getValue());
    EXPECT_EQ(std::string(), effectOf(points)->readError());

    reader->setScriptName("Moves");
    pumpPosted();
    EXPECT_EQ(std::string("Shot/Moves"), curves->getValue());
    EXPECT_EQ(std::string(), effectOf(points)->readError());

    ASSERT_TRUE(pumpUntil([&]() { return bool(pins().pin(reader)->set); }));
    pumpPosted();
    GeoDetailConstPtr detail;
    std::string error;
    ASSERT_TRUE(render(points, 2., &detail, &error)) << error;
    ASSERT_TRUE(bool(detail));
    expectPoint(*detail, 1, { 2., 0., 0. });

    setCurves(points, "Shot");
    network->setScriptName("Plate");
    pumpPosted();
    EXPECT_EQ(std::string("Plate"), curves->getValue());
    EXPECT_EQ(std::string(), effectOf(points)->readError());
}
