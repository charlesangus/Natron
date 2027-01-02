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
#include <cstddef>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QString>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShape.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarp.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpContext.h"
#include "Engine/Project.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoLayer.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/ViewIdx.h"

using NATRON_NAMESPACE::BaseTest;
using NATRON_NAMESPACE::BezierCPPtr;
using NATRON_NAMESPACE::BezierPtr;
using NATRON_NAMESPACE::CurveNetCookContext;
using NATRON_NAMESPACE::CurveNetCookSettings;
using NATRON_NAMESPACE::CurveNetKnobDrivers;
using NATRON_NAMESPACE::CurveNetRangeMode;
using NATRON_NAMESPACE::CurveNetSampleSet;
using NATRON_NAMESPACE::CurveNetShapeSpace;
using NATRON_NAMESPACE::Format;
using NATRON_NAMESPACE::KnobBool;
using NATRON_NAMESPACE::KnobChoice;
using NATRON_NAMESPACE::KnobDouble;
using NATRON_NAMESPACE::KnobDoublePtr;
using NATRON_NAMESPACE::KnobIPtr;
using NATRON_NAMESPACE::KnobString;
using NATRON_NAMESPACE::NodeCollection;
using NATRON_NAMESPACE::NodeCollectionPtr;
using NATRON_NAMESPACE::NodePtr;
using NATRON_NAMESPACE::ProjectPtr;
using NATRON_NAMESPACE::RotoCurveContextPtr;
using NATRON_NAMESPACE::SplineWarpContext;
using NATRON_NAMESPACE::SplineWarpContextPtr;
using NATRON_NAMESPACE::TrackerContextPtr;
using NATRON_NAMESPACE::TrackMarkerPtr;
using NATRON_NAMESPACE::ViewIdx;
using NATRON_NAMESPACE::ViewSpec;

namespace {
const double kTolerance = 1e-9;
typedef std::vector<std::string> Names;
} // namespace

class CurveNetShape
    : public BaseTest {
protected:
    typedef NATRON_NAMESPACE::CurveNetShape Effect;

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        const ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, 64, 64, "curveNetShape64", 1.));
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const NodeCollectionPtr& collection,
                   const std::string& name)
    {
        NATRON_NAMESPACE::CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        if (pluginId == PLUGINID_NATRON_GROUP) {
            args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
        }
        const NodePtr node = getApp()->createNode(args);
        EXPECT_TRUE(node != nullptr) << pluginId;
        if (node) {
            node->setScriptName(name);
        }

        return node;
    }

    NodePtr createProject(const std::string& pluginId,
                          const std::string& name)
    {
        return create(pluginId, getApp()->getProject(), name);
    }

    NodePtr createIn(const NodePtr& group,
                     const std::string& pluginId,
                     const std::string& name)
    {
        return group ? create(pluginId, insideOf(group), name) : NodePtr();
    }

    // A Shape over frames 1 to 3, in a new network of its own.
    NodePtr createReader(const std::string& network,
                         const std::string& name)
    {
        const NodePtr reader = createIn(createProject(PLUGINID_NATRON_CURVENETWORK, network), PLUGINID_CURVE_SHAPE, name);
        EXPECT_TRUE(effectOf(reader) != nullptr);
        if (effectOf(reader)) {
            setRange(reader, 1., 3.);
        }

        return reader;
    }

    // A Roto node holding a square named Blob, keyed at frame 1 and again, moved, at frame 3.
    BezierPtr createRoto(const std::string& name,
                         NodePtr* roto)
    {
        *roto = createProject(PLUGINID_NATRON_ROTO, name);
        EXPECT_TRUE(bool(*roto));
        const RotoCurveContextPtr context = *roto ? (*roto)->getCurveContext() : RotoCurveContextPtr();
        EXPECT_TRUE(bool(context));
        if (!context) {
            return BezierPtr();
        }
        const BezierPtr square = context->makeSquare(10., 30., 12., 1.);
        EXPECT_TRUE(bool(square));
        if (square) {
            EXPECT_TRUE(square->setScriptName("Blob"));
            square->setKeyframe(3.);
            square->movePointByIndex(0, 3., 5., -4.);
        }

        return square;
    }

    static NodeCollectionPtr insideOf(const NodePtr& group)
    {
        return std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    }

    static Effect* effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<Effect*>(node->getEffectInstance().get()) : nullptr;
    }

    static KnobIPtr attribute(const NodePtr& node,
                              const std::string& name)
    {
        return effectOf(node)->getAttributeKnob(name);
    }

    static void setText(const NodePtr& node,
                        const std::string& name,
                        const std::string& text)
    {
        KnobString* const knob = dynamic_cast<KnobString*>(attribute(node, name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(text);
    }

    static std::string sourceText(const NodePtr& node)
    {
        KnobString* const source = dynamic_cast<KnobString*>(attribute(node, kCurveNetShapeParamSource).get());

        return source ? source->getValue() : std::string("<no source knob>");
    }

    static void setToggle(const NodePtr& node,
                          const std::string& name,
                          bool on)
    {
        KnobBool* const knob = dynamic_cast<KnobBool*>(attribute(node, name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(on);
    }

    static void setChoice(const NodePtr& node,
                          const std::string& name,
                          int index)
    {
        KnobChoice* const knob = dynamic_cast<KnobChoice*>(attribute(node, name).get());
        ASSERT_TRUE(knob != nullptr) << name;
        knob->setValue(index);
    }

    static void setRange(const NodePtr& node,
                         double start,
                         double end)
    {
        setChoice(node, kCurveNetNodeParamRange, (int)CurveNetRangeMode::Custom);
        KnobDouble* const first = dynamic_cast<KnobDouble*>(attribute(node, kCurveNetNodeParamStart).get());
        KnobDouble* const last = dynamic_cast<KnobDouble*>(attribute(node, kCurveNetNodeParamEnd).get());
        ASSERT_TRUE(first && last);
        first->setValue(start);
        last->setValue(end);
    }

    static bool cook(const NodePtr& node,
                     CurveNetSampleSet* set,
                     std::string* error)
    {
        CurveNetCookSettings settings;
        if (!effectOf(node)->resolveCookSettings(&settings, error)) {
            return false;
        }

        return effectOf(node)->cook(CurveNetCookContext(settings), set, error);
    }

    static Names cookedNames(const NodePtr& node)
    {
        CurveNetSampleSet set;
        std::string error;
        EXPECT_TRUE(cook(node, &set, &error)) << error;
        Names names;
        for (std::size_t i = 0; i < set.curveCount(); ++i) {
            names.push_back(set.curve(i).name());
        }

        return names;
    }

    static std::vector<double> samplesOf(const CurveNetSampleSet& set,
                                         const std::string& name)
    {
        const auto* const curve = set.find(name);

        return curve ? curve->samples() : std::vector<double>();
    }

    static std::string errorOf(const NodePtr& node)
    {
        CurveNetSampleSet set;
        std::string error;
        EXPECT_FALSE(cook(node, &set, &error));

        return error;
    }

    static bool hashesFrom(const NodePtr& node,
                           const NodePtr& source)
    {
        std::vector<NodePtr> sources;
        effectOf(node)->appendExtraHashSources(&sources);

        return std::find(sources.begin(), sources.end(), source) != sources.end();
    }

    static void pumpPosted()
    {
        for (int i = 0; i < 20; ++i) {
            QCoreApplication::processEvents();
        }
    }

    // The curves named curve hold where point is at frames 1 to 3, as the render reads it.
    static void expectPointPath(const CurveNetSampleSet& set,
                                const std::string& curve,
                                const BezierCPPtr& point)
    {
        const std::vector<double> xs = samplesOf(set, curve + "_x");
        const std::vector<double> ys = samplesOf(set, curve + "_y");
        ASSERT_EQ(3u, xs.size()) << curve;
        ASSERT_EQ(3u, ys.size()) << curve;
        for (int frame = 1; frame <= 3; ++frame) {
            double x = 0.;
            double y = 0.;
            point->getPositionAtTime(false, frame, ViewIdx(0), &x, &y);
            EXPECT_NEAR(x, xs[frame - 1], kTolerance) << curve << " frame " << frame;
            EXPECT_NEAR(y, ys[frame - 1], kTolerance) << curve << " frame " << frame;
        }
    }

    CurveNetKnobDrivers& drivers()
    {
        return *getApp()->getCurveNetKnobDrivers();
    }
};

TEST_F(CurveNetShape, PointsMatchKeys)
{
    NodePtr roto;
    const BezierPtr square = createRoto("Mask", &roto);
    const NodePtr reader = createReader("Net", "Reader");
    ASSERT_TRUE(square && reader);

    setText(reader, kCurveNetShapeParamSource, "Mask");
    EXPECT_TRUE(hashesFrom(reader, roto));
    EXPECT_EQ(Names({ "Blob_p0_x", "Blob_p0_y", "Blob_p1_x", "Blob_p1_y", "Blob_p2_x", "Blob_p2_y", "Blob_p3_x", "Blob_p3_y" }), cookedNames(reader));

    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(reader, &set, &error)) << error;
    for (int i = 0; i < 4; ++i) {
        expectPointPath(set, "Blob_p" + std::to_string(i), square->getControlPointAtIndex(i));
    }
    const std::vector<double> moved = samplesOf(set, "Blob_p0_x");
    ASSERT_EQ(3u, moved.size());
    EXPECT_NEAR(moved[0] + 5., moved[2], kTolerance);

    setToggle(reader, kCurveNetShapeParamPoints, false);
    setToggle(reader, kCurveNetShapeParamTangents, true);
    setToggle(reader, kCurveNetShapeParamFeather, true);
    setToggle(reader, kCurveNetShapeParamCenter, true);
    const Names names = cookedNames(reader);
    ASSERT_EQ(8u * 2u + 4u * 2u + 2u, names.size());
    EXPECT_EQ("Blob_lt0_x", names[0]);
    EXPECT_EQ("Blob_rt0_y", names[3]);
    EXPECT_EQ("Blob_f0_x", names[16]);
    EXPECT_EQ("Blob_center_x", names[24]);
    EXPECT_EQ("Blob_center_y", names[25]);

    set = CurveNetSampleSet();
    ASSERT_TRUE(cook(reader, &set, &error)) << error;
    for (int i = 0; i < 4; ++i) {
        expectPointPath(set, "Blob_f" + std::to_string(i), square->getFeatherPointAtIndex(i));
    }
    const std::vector<double> centre = samplesOf(set, "Blob_center_x");
    ASSERT_EQ(3u, centre.size());
    for (int frame = 1; frame <= 3; ++frame) {
        double sum = 0.;
        for (int i = 0; i < 4; ++i) {
            double x = 0.;
            double y = 0.;
            square->getControlPointAtIndex(i)->getPositionAtTime(false, frame, ViewIdx(0), &x, &y);
            sum += x;
        }
        EXPECT_NEAR(sum / 4., centre[frame - 1], kTolerance) << "frame " << frame;
    }

    // Keys moved later reach the cook through the source's hash.
    roto->refreshHashNow();
    reader->refreshHashNow();
    const U64 hash = reader->getContentHash();
    square->movePointByIndex(1, 3., 2., 2.);
    roto->refreshHashNow();
    reader->refreshHashNow();
    EXPECT_NE(hash, reader->getContentHash());
}

TEST_F(CurveNetShape, TransformedSpace)
{
    NodePtr roto;
    const BezierPtr square = createRoto("Mask", &roto);
    const NodePtr reader = createReader("Net", "Reader");
    ASSERT_TRUE(square && reader);
    KnobDouble* const translate = dynamic_cast<KnobDouble*>(square->getKnobByName("translate").get());
    ASSERT_TRUE(translate != nullptr);
    translate->setValue(4., ViewSpec::all(), 0);
    translate->setValue(-2., ViewSpec::all(), 1);

    setText(reader, kCurveNetShapeParamSource, "Mask");
    CurveNetSampleSet local;
    std::string error;
    ASSERT_TRUE(cook(reader, &local, &error)) << error;
    expectPointPath(local, "Blob_p2", square->getControlPointAtIndex(2));

    setChoice(reader, kCurveNetShapeParamSpace, (int)CurveNetShapeSpace::Transformed);
    CurveNetSampleSet moved;
    ASSERT_TRUE(cook(reader, &moved, &error)) << error;
    const std::vector<double> localX = samplesOf(local, "Blob_p2_x");
    const std::vector<double> localY = samplesOf(local, "Blob_p2_y");
    const std::vector<double> movedX = samplesOf(moved, "Blob_p2_x");
    const std::vector<double> movedY = samplesOf(moved, "Blob_p2_y");
    ASSERT_EQ(3u, movedX.size());
    ASSERT_EQ(3u, movedY.size());
    for (std::size_t i = 0; i < 3; ++i) {
        EXPECT_NEAR(localX[i] + 4., movedX[i], kTolerance) << i;
        EXPECT_NEAR(localY[i] - 2., movedY[i], kTolerance) << i;
    }
}

TEST_F(CurveNetShape, TrackLinkedPoint)
{
    NodePtr roto;
    const BezierPtr square = createRoto("Mask", &roto);
    const NodePtr tracker = createProject(PLUGINID_NATRON_TRACKER, "Tracker");
    const NodePtr reader = createReader("Net", "Reader");
    ASSERT_TRUE(square && tracker && reader);
    const TrackerContextPtr context = tracker->getTrackerContext();
    ASSERT_TRUE(bool(context));
    const TrackMarkerPtr marker = context->createMarker();
    ASSERT_TRUE(bool(marker));
    const KnobDoublePtr centre = marker->getCenterKnob();
    for (int frame = 1; frame <= 3; ++frame) {
        centre->setValueAtTime(frame, 20. + 3. * frame, ViewSpec::all(), 0);
        centre->setValueAtTime(frame, 15. - frame, ViewSpec::all(), 1);
    }
    square->linkPointToTrack(1, marker, 1.);
    ASSERT_TRUE(square->getControlPointAtIndex(1)->isLinkedToTrack());

    setText(reader, kCurveNetShapeParamSource, "Mask");
    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(reader, &set, &error)) << error;
    expectPointPath(set, "Blob_p1", square->getControlPointAtIndex(1));
    const std::vector<double> xs = samplesOf(set, "Blob_p1_x");
    ASSERT_EQ(3u, xs.size());
    EXPECT_NEAR(xs[0] + 6., xs[2], kTolerance);
}

TEST_F(CurveNetShape, SplineWarpSource)
{
    const NodePtr warp = createProject(PLUGINID_NATRON_SPLINEWARP, "Warp");
    const NodePtr reader = createReader("Net", "Reader");
    ASSERT_TRUE(warp && reader);
    const SplineWarpContextPtr context = std::dynamic_pointer_cast<SplineWarpContext>(warp->getCurveContext());
    ASSERT_TRUE(bool(context));
    const BezierPtr from = context->makeBezier(20., 15., "From", 1., false);
    ASSERT_TRUE(bool(from));
    from->addControlPoint(30., 15., 1.);
    from->addControlPoint(32., 25., 1.);
    from->setCurveFinished(true);
    ASSERT_TRUE(from->setScriptName("From"));

    setText(reader, kCurveNetShapeParamSource, "Warp");
    setText(reader, kCurveNetShapeParamShapes, "From");
    setToggle(reader, kCurveNetShapeParamFeather, true);
    EXPECT_TRUE(hashesFrom(reader, warp));
    EXPECT_EQ(Names({ "From_p0_x", "From_p0_y", "From_p1_x", "From_p1_y", "From_p2_x", "From_p2_y" }), cookedNames(reader));

    CurveNetSampleSet set;
    std::string error;
    ASSERT_TRUE(cook(reader, &set, &error)) << error;
    expectPointPath(set, "From_p2", from->getControlPointAtIndex(2));
}

TEST_F(CurveNetShape, RenameFollowed)
{
    const NodePtr group = createProject(PLUGINID_NATRON_GROUP, "Shot");
    const NodePtr roto = createIn(group, PLUGINID_NATRON_ROTO, "Mask");
    const NodePtr reader = createReader("Net", "Reader");
    ASSERT_TRUE(roto && reader);
    const RotoCurveContextPtr context = roto->getCurveContext();
    ASSERT_TRUE(bool(context));
    const BezierPtr square = context->makeSquare(0., 0., 10., 1.);
    ASSERT_TRUE(square && square->setScriptName("Blob"));

    setText(reader, kCurveNetShapeParamSource, "Shot.Mask");
    ASSERT_TRUE(hashesFrom(reader, roto));

    roto->setScriptName("Matte");
    pumpPosted();
    EXPECT_EQ("Shot.Matte", sourceText(reader));
    EXPECT_TRUE(hashesFrom(reader, roto));
    group->setScriptName("Scene");
    pumpPosted();
    EXPECT_EQ("Scene.Matte", sourceText(reader));

    // shapes is a pattern of names, so renaming a shape changes what it matches.
    const U64 hash = reader->getContentHash();
    ASSERT_TRUE(square->setScriptName("Spot"));
    pumpPosted();
    EXPECT_NE(hash, reader->getContentHash());
    const Names names = cookedNames(reader);
    ASSERT_FALSE(names.empty());
    EXPECT_EQ("Spot_p0_x", names[0]);

    const BezierPtr second = context->makeSquare(20., 20., 5., 1.);
    ASSERT_TRUE(second && second->setScriptName("Dot"));
    pumpPosted();
    EXPECT_EQ(16u, cookedNames(reader).size());

    setText(reader, kCurveNetShapeParamShapes, "D*");
    EXPECT_EQ("Dot_p0_x", cookedNames(reader).front());
}

TEST_F(CurveNetShape, DrivenSourceRefused)
{
    NodePtr roto;
    const BezierPtr square = createRoto("Mask", &roto);
    const NodePtr reader = createReader("Net", "Reader");
    ASSERT_TRUE(square && reader);
    const NodePtr driver = createIn(getApp()->getProject()->getNodeByName("Net"), PLUGINID_CURVE_WAVE, "Driver");
    ASSERT_TRUE(bool(driver));
    const KnobIPtr translate = square->getKnobByName("translate");
    ASSERT_TRUE(bool(translate));

    setText(reader, kCurveNetShapeParamSource, "Mask");
    ASSERT_TRUE(hashesFrom(reader, roto));

    drivers().setDriven(driver, { { translate, 0 } });
    pumpPosted();
    const std::string path = NATRON_NAMESPACE::CurveNetKnobPaths::dimensionPath(*translate, 0);
    EXPECT_NE(std::string::npos, path.find("Blob.translate"));
    EXPECT_EQ(path + " is driven by this network, which reads the shapes of Mask", errorOf(reader));
    EXPECT_FALSE(hashesFrom(reader, roto));

    drivers().setDriven(driver, {});
    pumpPosted();
    EXPECT_TRUE(hashesFrom(reader, roto));
    EXPECT_EQ(8u, cookedNames(reader).size());
}
