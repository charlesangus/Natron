/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include <chrono>
#include <functional>
#include <iterator>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QString>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/GraphOpApply.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoCurvePoints.h"
#include "Engine/Nodes/Network/CurveNet/CurveKernelGraph.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetConstant.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExport.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExportFlag.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetFetch.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetImageSample.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetReadPins.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShape.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShapeTarget.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoLayer.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"

#include "Serialization/GraphOpTestHelpers.h"
#include "Serialization/NodeSerialization.h"
#include "Serialization/Ops/GraphOp.h"

NATRON_NAMESPACE_USING

class CurveNetExportTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        KnobInt* range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        ASSERT_TRUE(range != nullptr);
        range->setValue(1, ViewSpec::all(), 0);
        range->setValue(10, ViewSpec::all(), 1);
        move = create(PLUGINID_NATRON_TRANSFORM, "Move");
        source = create(PLUGINID_CURVE_CONSTANT, "Source");
        exporter = create(PLUGINID_CURVE_EXPORT, "Exporter");
        ASSERT_TRUE(move && source && exporter);
        ASSERT_TRUE(exporter->connectInput(source, 0));
        setRows({ { "translate_x", 4. }, { "translate_y", 6. } });
    }

    virtual void TearDown() OVERRIDE
    {
        move.reset();
        source.reset();
        exporter.reset();
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const std::string& name,
                   const NodePtr& group = NodePtr())
    {
        const NodeCollectionPtr collection = group ? std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance()) : NodeCollectionPtr(getApp()->getProject());
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        const NodePtr node = getApp()->createNode(args);
        if (node) {
            node->setScriptName(name);
        }

        return node;
    }

    void setRows(const std::vector<std::pair<std::string, double>>& rows)
    {
        setRowsOf(source, rows);
    }

    static void setRowsOf(const NodePtr& node,
                          const std::vector<std::pair<std::string, double>>& rows)
    {
        KnobInt* const count = dynamic_cast<KnobInt*>(node->getKnobByName(kCurveNetConstantParamRowCount).get());
        ASSERT_TRUE(count != nullptr);
        count->setValue((int)rows.size());
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const std::string row = "row" + std::to_string(i + 1);
            KnobString* const name = dynamic_cast<KnobString*>(node->getKnobByName(row + "Name").get());
            KnobDouble* const value = dynamic_cast<KnobDouble*>(node->getKnobByName(row + "Value").get());
            ASSERT_TRUE(name && value) << row;
            name->setValue(rows[i].first);
            value->setValue(rows[i].second);
        }
    }

    static KnobString* text(const NodePtr& node,
                            const char* name)
    {
        return dynamic_cast<KnobString*>(node->getKnobByName(name).get());
    }

    static KnobBool* active(const NodePtr& node)
    {
        return dynamic_cast<KnobBool*>(node->getKnobByName(kCurveNetExportParamActive).get());
    }

    static KnobChoice* match(const NodePtr& node)
    {
        return dynamic_cast<KnobChoice*>(node->getKnobByName(kCurveNetExportParamMatch).get());
    }

    KnobDouble* translate() const
    {
        return dynamic_cast<KnobDouble*>(move->getKnobByName(kTransformNodeParamTranslate).get());
    }

    KnobDouble* rotate() const
    {
        return dynamic_cast<KnobDouble*>(move->getKnobByName(kTransformNodeParamRotate).get());
    }

    std::string message() const
    {
        return getApp()->getCurveNetExports()->getMessage(exporter);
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

    // A Roto node named Mask holding a square named Blob, keyed at frames 1 and 10.
    BezierPtr createSquare(NodePtr* roto)
    {
        *roto = create(PLUGINID_NATRON_ROTO, "Mask");
        EXPECT_TRUE(bool(*roto));
        if (!*roto || !(*roto)->getCurveContext()) {
            return BezierPtr();
        }
        const BezierPtr square = (*roto)->getCurveContext()->makeSquare(10., 30., 12., 1.);
        EXPECT_TRUE(bool(square));
        if (square) {
            EXPECT_TRUE(square->setScriptName("Blob"));
            square->setKeyframe(10.);
            square->movePointByIndex(0, 10., 5., -4.);
        }

        return square;
    }

    static std::pair<double, double> pointAt(const BezierPtr& shape,
                                             int index,
                                             double time,
                                             bool feather = false)
    {
        const BezierCPPtr point = feather ? shape->getFeatherPointAtIndex(index) : shape->getControlPointAtIndex(index);
        std::pair<double, double> position(0., 0.);
        EXPECT_TRUE(bool(point));
        // The returned flag only tells whether a key sits at time.
        if (point) {
            point->getPositionAtTime(false, time, ViewIdx(0), &position.first, &position.second);
        }

        return position;
    }

    NodePtr exporterOf(const BezierPtr& shape,
                       int index,
                       int component) const
    {
        return getApp()->getCurveNetExports()->getExporter(CurveNetShapeTarget::target(shape, false, index, component)->getIdentity());
    }

    static std::string cookError(const NodePtr& node)
    {
        CurveNetNode* const effect = dynamic_cast<CurveNetNode*>(node->getEffectInstance().get());
        if (!effect) {
            return "<not a curve node>";
        }
        CurveNetCookSettings settings;
        std::string error;
        if (!effect->resolveCookSettings(&settings, &error)) {
            return error;
        }
        CurveNetSampleSet set;
        effect->cook(CurveNetCookContext(settings), &set, &error);

        return error;
    }

    NodePtr move;
    NodePtr source;
    NodePtr exporter;
};

TEST_F(CurveNetExportTest, ByNameMapsTranslateX)
{
    rotate()->setValue(30.);
    text(exporter, kCurveNetExportParamTargets)->setValue("Move.translate Move.rotate");

    ASSERT_TRUE(pumpUntil([&]() { return (translate()->getValueAtTime(3., 0) == 4.) && (translate()->getValueAtTime(3., 1) == 6.); }));
    pumpPosted();
    EXPECT_EQ(30., rotate()->getValueAtTime(3., 0));
    EXPECT_EQ(exporter, getApp()->getCurveNetExports()->getExporter(*translate(), 1));
    EXPECT_NE(std::string::npos, message().find("Move.rotate (rotate)")) << message();

    text(exporter, kCurveNetExportParamCurves)->setValue("*_y");
    ASSERT_TRUE(pumpUntil([&]() { return translate()->getValueAtTime(3., 0) == 0.; }));
    EXPECT_EQ(6., translate()->getValueAtTime(3., 1));
}

TEST_F(CurveNetExportTest, InOrderCountMismatchErrors)
{
    match(exporter)->setValue((int)CurveNetExportMatch::InOrder);
    text(exporter, kCurveNetExportParamTargets)->setValue("Move.rotate Move.translate.y");
    ASSERT_TRUE(pumpUntil([&]() { return rotate()->getValueAtTime(3., 0) == 4.; }));
    EXPECT_EQ(6., translate()->getValueAtTime(3., 1));

    text(exporter, kCurveNetExportParamTargets)->setValue("Move.rotate");
    ASSERT_TRUE(pumpUntil([&]() { return !message().empty(); }));
    EXPECT_EQ("Match is In Order, but Curves selects 2 curves for 1 target dimensions", message());
    EXPECT_EQ(0., rotate()->getValueAtTime(3., 0));
}

TEST_F(CurveNetExportTest, InactiveRestoresKeys)
{
    KnobDouble* const angle = rotate();
    angle->setValueAtTime(1., 10., ViewSpec::all(), 0);
    angle->setValueAtTime(10., 100., ViewSpec::all(), 0);
    match(exporter)->setValue((int)CurveNetExportMatch::InOrder);
    text(exporter, kCurveNetExportParamCurves)->setValue("translate_x");
    text(exporter, kCurveNetExportParamTargets)->setValue("Move.rotate");
    ASSERT_TRUE(pumpUntil([&]() { return angle->getValueAtTime(10., 0) == 4.; }));

    active(exporter)->setValue(false);
    EXPECT_FALSE(bool(getApp()->getCurveNetKnobDrivers()->getDriver(*angle, 0)));
    EXPECT_EQ(100., angle->getValueAtTime(10., 0));
    pumpPosted();
    EXPECT_EQ(100., angle->getValueAtTime(10., 0));
    EXPECT_EQ(10., angle->getValueAtTime(1., 0));
    EXPECT_FALSE(bool(getApp()->getCurveNetKnobDrivers()->getDriver(*angle, 0)));

    active(exporter)->setValue(true);
    ASSERT_TRUE(pumpUntil([&]() { return angle->getValueAtTime(10., 0) == 4.; }));
}

TEST_F(CurveNetExportTest, RenameTargetRewritesTargets)
{
    text(exporter, kCurveNetExportParamTargets)->setValue("Move.translate.x");
    ASSERT_TRUE(pumpUntil([&]() { return translate()->getValueAtTime(3., 0) == 4.; }));

    move->setScriptName("Shifted");
    pumpPosted();
    EXPECT_EQ("Shifted.translate.x", text(exporter, kCurveNetExportParamTargets)->getValue());
    EXPECT_EQ(4., translate()->getValueAtTime(3., 0));
}

TEST_F(CurveNetExportTest, TrackRenameFollowed)
{
    const NodePtr tracker = create(PLUGINID_NATRON_TRACKER, "Follow");
    ASSERT_TRUE(bool(tracker));
    const TrackMarkerPtr track = tracker->getTrackerContext()->createMarker();
    ASSERT_TRUE(track != nullptr);
    ASSERT_TRUE(track->setScriptName("Spot"));
    const KnobDoublePtr center = track->getCenterKnob();
    ASSERT_TRUE(center != nullptr);

    match(exporter)->setValue((int)CurveNetExportMatch::InOrder);
    text(exporter, kCurveNetExportParamCurves)->setValue("translate_x");
    text(exporter, kCurveNetExportParamTargets)->setValue("Follow.Spot.centerPoint.x");
    ASSERT_TRUE(pumpUntil([&]() { return center->getValueAtTime(3., 0) == 4.; }));

    ASSERT_TRUE(track->setScriptName("Corner"));
    pumpPosted();
    EXPECT_EQ("Follow.Corner.centerPoint.x", text(exporter, kCurveNetExportParamTargets)->getValue());
    EXPECT_EQ(4., center->getValueAtTime(3., 0));
    EXPECT_EQ(exporter, getApp()->getCurveNetExports()->getExporter(*center, 0));

    tracker->setScriptName("Chase");
    pumpPosted();
    EXPECT_EQ("Chase.Corner.centerPoint.x", text(exporter, kCurveNetExportParamTargets)->getValue());
    EXPECT_EQ(4., center->getValueAtTime(3., 0));
}

TEST_F(CurveNetExportTest, PassesInputThrough)
{
    const NodePtr node = exporter;
    CurveNetReadPins* const pins = getApp()->getCurveNetReadPins();
    int calls = 0;
    const CurveNetReadPins::ReaderPtr reader = std::make_shared<CurveNetReadPins::Reader>([&calls]() { ++calls; });
    const std::unique_ptr<CurveNetReadPins::Handle> handle = pins->acquire(node, reader);
    ASSERT_TRUE(pumpUntil([&]() { return bool(pins->pin(node)->set); }));
    const CurveNetReadPins::PinConstPtr pin = pins->pin(node);
    ASSERT_EQ(2u, pin->set->curveCount());
    double value = 0.;
    ASSERT_TRUE(pin->set->sample("translate_y", 5., &value));
    EXPECT_EQ(6., value);
}

TEST_F(CurveNetExportTest, SaveLoadKeepsExport)
{
    translate()->setValueAtTime(1., -1., ViewSpec::all(), 0);
    translate()->setValueAtTime(10., -10., ViewSpec::all(), 0);
    text(exporter, kCurveNetExportParamTargets)->setValue("Move.translate.x");
    ASSERT_TRUE(pumpUntil([&]() { return translate()->getValueAtTime(3., 0) == 4.; }));

    const ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("curve-export.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    move.reset();
    source.reset();
    exporter.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    move = project->getNodeByName("Move");
    exporter = project->getNodeByName("Exporter");
    ASSERT_TRUE(move && exporter);
    ASSERT_TRUE(pumpUntil([&]() { return translate()->getValueAtTime(3., 0) == 4.; }));
    EXPECT_EQ(2, translate()->getKeyFramesCount(ViewIdx(0), 0));
    EXPECT_EQ(exporter, getApp()->getCurveNetKnobDrivers()->getDriver(*translate(), 0));

    active(exporter)->setValue(false);
    pumpPosted();
    EXPECT_EQ(-10., translate()->getValueAtTime(10., 0));
}

TEST_F(CurveNetExportTest, AnimatesBezier)
{
    NodePtr roto;
    const BezierPtr square = createSquare(&roto);
    ASSERT_TRUE(bool(square));
    ASSERT_EQ(4, square->getControlPointsCount());
    const std::pair<double, double> second = pointAt(square, 1, 3.);
    const std::pair<double, double> keyedPoint = pointAt(square, 0, 3.);
    const std::pair<double, double> keyedFeather = pointAt(square, 0, 3., true);
    setRows({ { "Blob_p0_x", 4. }, { "Blob_p0_y", 6. }, { "Blob_f0_x", 7. } });
    text(exporter, kCurveNetExportParamTargets)->setValue("Mask.Blob.points Mask.Blob.featherPoints.p0_x");

    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == std::make_pair(4., 6.); }));
    pumpPosted();
    EXPECT_EQ(std::make_pair(4., 6.), pointAt(square, 0, 10.));
    EXPECT_EQ(7., pointAt(square, 0, 3., true).first);
    // The undriven feather y keeps its offset from the driven point.
    EXPECT_DOUBLE_EQ(keyedFeather.second + 6. - keyedPoint.second, pointAt(square, 0, 3., true).second);
    EXPECT_EQ(second, pointAt(square, 1, 3.));
    EXPECT_EQ(exporter, exporterOf(square, 0, 1));
    EXPECT_FALSE(bool(exporterOf(square, 1, 0)));
    EXPECT_NE(std::string::npos, message().find("Blob.points.p1_x (Blob_p1_x)")) << message();

    // A row edit moves the point through the same override, with no key written.
    const U64 hash = square->getContentHash();
    setRows({ { "Blob_p0_x", 2. }, { "Blob_p0_y", 6. }, { "Blob_f0_x", 7. } });
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.).first == 2.; }));
    EXPECT_NE(hash, square->getContentHash());
    EXPECT_EQ(2, square->getKeyframesCount());
}

TEST_F(CurveNetExportTest, ExtraPointCurvesWarn)
{
    NodePtr roto;
    const BezierPtr square = createSquare(&roto);
    ASSERT_TRUE(bool(square));
    ASSERT_EQ(4, square->getControlPointsCount());
    setRows({ { "Blob_p0_x", 4. }, { "Blob_p0_y", 6. }, { "Blob_p6_x", 1. }, { "Blob_f2_y", 2. }, { "Other_p9_x", 3. } });
    text(exporter, kCurveNetExportParamTargets)->setValue("Mask.Blob.points Mask.Blob.featherPoints.p0_x");

    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == std::make_pair(4., 6.); }));
    ASSERT_TRUE(pumpUntil([&]() { return message().find("No point of the target shapes is named for Blob_p6_x") != std::string::npos; })) << message();
    EXPECT_EQ(std::string::npos, message().find("Blob_f2_y")) << message();
    EXPECT_EQ(std::string::npos, message().find("Other_p9_x")) << message();
    EXPECT_EQ(std::string::npos, message().find("Blob_p0_x")) << message();
}

TEST_F(CurveNetExportTest, OffRestoresKeys)
{
    NodePtr roto;
    const BezierPtr square = createSquare(&roto);
    ASSERT_TRUE(bool(square));
    const std::pair<double, double> first = pointAt(square, 0, 1.);
    const std::pair<double, double> last = pointAt(square, 0, 10.);
    const std::pair<double, double> featherLast = pointAt(square, 0, 10., true);
    const U64 hash = square->getContentHash();
    match(exporter)->setValue((int)CurveNetExportMatch::InOrder);
    text(exporter, kCurveNetExportParamTargets)->setValue("Mask.Blob.points.p0_x Mask.Blob.points.p0_y");
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 10.) == std::make_pair(4., 6.); }));
    EXPECT_NE(hash, square->getContentHash());
    EXPECT_DOUBLE_EQ(featherLast.first + 4. - last.first, pointAt(square, 0, 10., true).first);
    EXPECT_DOUBLE_EQ(featherLast.second + 6. - last.second, pointAt(square, 0, 10., true).second);

    active(exporter)->setValue(false);
    EXPECT_FALSE(bool(exporterOf(square, 0, 0)));
    EXPECT_FALSE(square->hasPointOverrides());
    EXPECT_EQ(first, pointAt(square, 0, 1.));
    EXPECT_EQ(last, pointAt(square, 0, 10.));
    EXPECT_EQ(featherLast, pointAt(square, 0, 10., true));
    pumpPosted();
    EXPECT_EQ(last, pointAt(square, 0, 10.));
    EXPECT_EQ(2, square->getKeyframesCount());
    EXPECT_EQ(hash, square->getContentHash());

    active(exporter)->setValue(true);
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 10.) == std::make_pair(4., 6.); }));
}

TEST_F(CurveNetExportTest, ShapeOfSelfRefused)
{
    NodePtr roto;
    const BezierPtr square = createSquare(&roto);
    ASSERT_TRUE(bool(square));
    const NodePtr net = create(PLUGINID_NATRON_CURVENETWORK, "Net");
    ASSERT_TRUE(bool(net));
    const NodePtr values = create(PLUGINID_CURVE_CONSTANT, "Values", net);
    const NodePtr driver = create(PLUGINID_CURVE_EXPORT, "Driver", net);
    const NodePtr reader = create(PLUGINID_CURVE_SHAPE, "Points", net);
    ASSERT_TRUE(values && driver && reader);
    ASSERT_TRUE(driver->connectInput(values, 0));
    text(reader, kCurveNetShapeParamSource)->setValue("Mask");
    EXPECT_EQ("", cookError(reader));

    match(driver)->setValue((int)CurveNetExportMatch::InOrder);
    text(driver, kCurveNetExportParamTargets)->setValue("Mask.Blob.points.p0_x");
    ASSERT_TRUE(pumpUntil([&]() { return exporterOf(square, 0, 0) == driver; }));
    pumpPosted();
    const std::string error = cookError(reader);
    EXPECT_NE(std::string::npos, error.find("Blob.points.p0_x")) << error;
    EXPECT_NE(std::string::npos, error.find("is driven by this network, which reads the shapes of Mask")) << error;

    active(driver)->setValue(false);
    pumpPosted();
    EXPECT_FALSE(bool(exporterOf(square, 0, 0)));
    EXPECT_EQ("", cookError(reader));
}

TEST_F(CurveNetExportTest, UndoDeleteReinstalls)
{
    NodePtr roto;
    const BezierPtr square = createSquare(&roto);
    ASSERT_TRUE(bool(square));
    const RotoLayerPtr layer = square->getParentLayer();
    ASSERT_TRUE(layer != nullptr);
    const std::pair<double, double> keyed = pointAt(square, 0, 3.);
    setRows({ { "Blob_p0_x", 4. }, { "Blob_p0_y", 6. } });
    text(exporter, kCurveNetExportParamTargets)->setValue("Mask.Blob.points");
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == std::make_pair(4., 6.); }));

    roto->getCurveContext()->removeItem(square, RotoItem::eSelectionReasonOther);
    ASSERT_TRUE(pumpUntil([&]() { return !square->hasPointOverrides(); }));
    pumpPosted();
    EXPECT_EQ(keyed, pointAt(square, 0, 3.));
    EXPECT_FALSE(bool(exporterOf(square, 0, 0)));
    EXPECT_EQ("Mask.Blob.points", text(exporter, kCurveNetExportParamTargets)->getValue());

    roto->getCurveContext()->addItem(layer, 0, square, RotoItem::eSelectionReasonOther);
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == std::make_pair(4., 6.); }));
    EXPECT_EQ(exporter, exporterOf(square, 0, 0));
}

TEST_F(CurveNetExportTest, AddedPointRebinds)
{
    NodePtr roto;
    const BezierPtr square = createSquare(&roto);
    ASSERT_TRUE(bool(square));
    const BezierCPPtr last = square->getControlPointAtIndex(3);
    const std::pair<double, double> keyedLast = pointAt(square, 3, 3.);
    setRows({ { "Blob_p0_x", 4. }, { "Blob_p0_y", 6. }, { "Blob_p3_x", 8. } });
    text(exporter, kCurveNetExportParamTargets)->setValue("Mask.Blob.points");
    ASSERT_TRUE(pumpUntil([&]() { return (pointAt(square, 0, 3.) == std::make_pair(4., 6.)) && (pointAt(square, 3, 3.).first == 8.); }));

    // Appended: no curve is named for the new point, so it keeps its keys.
    ASSERT_TRUE(bool(square->addControlPointAfterIndex(3, 0.5)));
    ASSERT_EQ(5, square->getControlPointsCount());
    ASSERT_TRUE(pumpUntil([&]() { return message().find("Blob.points.p4_x (Blob_p4_x)") != std::string::npos; })) << message();
    pumpPosted();
    EXPECT_FALSE(bool(square->getPointOverride(4, false, 0)));
    EXPECT_FALSE(bool(square->getPointOverride(4, false, 1)));
    EXPECT_FALSE(bool(exporterOf(square, 4, 0)));
    EXPECT_EQ(std::make_pair(4., 6.), pointAt(square, 0, 3.));
    EXPECT_EQ(8., pointAt(square, 3, 3.).first);
    EXPECT_EQ(exporter, exporterOf(square, 3, 0));

    // Inserted after the first point: every later point moves up an index, and is driven by the
    // curve named for its new index, not by the one of its old.
    ASSERT_TRUE(bool(square->addControlPointAfterIndex(0, 0.5)));
    ASSERT_EQ(last, square->getControlPointAtIndex(4));
    ASSERT_TRUE(pumpUntil([&]() { return bool(square->getPointOverride(3, false, 0)) && !last->hasPositionOverride(true); }));
    pumpPosted();
    EXPECT_FALSE(last->hasPositionOverride(false));
    EXPECT_EQ(keyedLast, pointAt(square, 4, 3.));
    EXPECT_EQ(8., pointAt(square, 3, 3.).first);
    EXPECT_FALSE(bool(square->getPointOverride(1, false, 0)));
    EXPECT_FALSE(bool(square->getPointOverride(1, false, 1)));
    EXPECT_FALSE(bool(square->getPointOverride(5, false, 0)));
    EXPECT_EQ(std::make_pair(4., 6.), pointAt(square, 0, 3.));

    // Removing the inserted point again, as its undo does, gives the point back its override.
    square->removeControlPointByIndex(1);
    ASSERT_EQ(last, square->getControlPointAtIndex(3));
    ASSERT_TRUE(pumpUntil([&]() { return bool(last->getPositionOverride(true, 0)) && (pointAt(square, 3, 3.).first == 8.); }));
    pumpPosted();
    EXPECT_FALSE(bool(square->getPointOverride(4, false, 0)));
    EXPECT_EQ(std::make_pair(4., 6.), pointAt(square, 0, 3.));
    EXPECT_EQ(exporter, exporterOf(square, 3, 0));
}

TEST_F(CurveNetExportTest, RemovedPointClearsOverride)
{
    NodePtr roto;
    const BezierPtr square = createSquare(&roto);
    ASSERT_TRUE(bool(square));
    const BezierCPPtr last = square->getControlPointAtIndex(3);
    const std::pair<double, double> keyedThird = pointAt(square, 2, 3.);
    const std::pair<double, double> keyedLast = pointAt(square, 3, 3.);
    setRows({ { "Blob_p3_x", 8. }, { "Blob_p3_y", 9. } });
    text(exporter, kCurveNetExportParamTargets)->setValue("Mask.Blob.points");
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 3, 3.) == std::make_pair(8., 9.); }));

    // What an undo step keeps of the shape before a point is removed.
    const BezierPtr saved(new Bezier(square->getContext(), square->getScriptName(), RotoLayerPtr(), false));
    saved->clone(square.get());

    // The driven point moves down to an index no curve is named for.
    square->removeControlPointByIndex(1);
    ASSERT_EQ(last, square->getControlPointAtIndex(2));
    ASSERT_TRUE(pumpUntil([&]() { return !square->hasPointOverrides(); }));
    pumpPosted();
    EXPECT_FALSE(square->hasPointOverrides());
    EXPECT_FALSE(last->hasPositionOverride(false));
    EXPECT_EQ(keyedLast, pointAt(square, 2, 3.));
    EXPECT_FALSE(bool(exporterOf(square, 2, 0)));

    square->clone(saved.get());
    ASSERT_EQ(4, square->getControlPointsCount());
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 3, 3.) == std::make_pair(8., 9.); }));
    pumpPosted();
    EXPECT_EQ(exporter, exporterOf(square, 3, 0));
    EXPECT_FALSE(bool(square->getPointOverride(2, false, 0)));
    EXPECT_EQ(keyedThird, pointAt(square, 2, 3.));

    // Removing the driven point itself leaves no override on its neighbours.
    square->removeControlPointByIndex(3);
    ASSERT_TRUE(pumpUntil([&]() { return !square->hasPointOverrides(); }));
    pumpPosted();
    EXPECT_FALSE(square->hasPointOverrides());
    EXPECT_EQ(keyedThird, pointAt(square, 2, 3.));
    EXPECT_FALSE(bool(exporterOf(square, 3, 0)));
    EXPECT_FALSE(bool(exporterOf(square, 2, 0)));
}

class CurveNetExportFlagTest
    : public CurveNetExportTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        CurveNetExportTest::SetUp();
        flagNode = makeFlagNode();
        ASSERT_TRUE(flagNode != nullptr);
    }

    virtual void TearDown() OVERRIDE
    {
        flagNode.reset();
        CurveNetExportTest::TearDown();
    }

    virtual NodePtr makeFlagNode()
    {
        return source;
    }

    virtual NodePtr findFlagNode(const ProjectPtr& project)
    {
        return project->getNodeByName("Source");
    }

    NodePtr createIn(const NodeCollectionPtr& collection,
                     const std::string& pluginId,
                     const std::string& name)
    {
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        if (pluginId == PLUGINID_NATRON_GROUP) {
            args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
        }
        const NodePtr node = getApp()->createNode(args);
        if (node) {
            node->setScriptName(name);
        }

        return node;
    }

    static NodeCollectionPtr insideOf(const NodePtr& group)
    {
        return std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
    }

    static KnobString* prefixOf(const NodePtr& node)
    {
        return dynamic_cast<KnobString*>(node->getKnobByName(kCurveNetNodeParamExportPrefix).get());
    }

    static KnobBool* flagOf(const NodePtr& node)
    {
        return dynamic_cast<KnobBool*>(node->getKnobByName(kCurveNetNodeParamExport).get());
    }

    void exportTo(const std::string& prefix,
                  bool on = true)
    {
        KnobString* const prefixKnob = prefixOf(flagNode);
        KnobBool* const flag = flagOf(flagNode);
        ASSERT_TRUE(prefixKnob && flag);
        prefixKnob->setValue(prefix);
        flag->setValue(on);
    }

    std::string prefix() const
    {
        KnobString* const knob = prefixOf(flagNode);

        return knob ? knob->getValue() : std::string("<no prefix knob>");
    }

    std::string flagMessage() const
    {
        return getApp()->getCurveNetExports()->getMessage(flagNode);
    }

    static KnobDouble* translateOf(const NodePtr& node)
    {
        return dynamic_cast<KnobDouble*>(node->getKnobByName(kTransformNodeParamTranslate).get());
    }

    bool drives(const NodePtr& target) const
    {
        return drivenBy(flagNode, target);
    }

    bool drivenBy(const NodePtr& flag,
                  const NodePtr& target) const
    {
        KnobDouble* const knob = target ? translateOf(target) : nullptr;

        return knob && (knob->getValueAtTime(3., 0) == 4.) && (getApp()->getCurveNetExports()->getExporter(*knob, 0) == flag);
    }

    // The top-level node a paste copies to copy the flag node.
    virtual NodePtr holderOf(const NodePtr& flag)
    {
        return flag;
    }

    // The copy of the flag node in the copy of its holder, with the connections a paste restores.
    virtual NodePtr pastedFlagNode(const NodePtr& holderCopy)
    {
        return holderCopy;
    }

    // As the Node Graph pastes: every node of a group made before the links of its nodes are
    // stored, and those of the top-level nodes stored once all of them are made.
    NodePtr pasteOne(const Serialization::NodeSerializationPtr& serialization,
                     const NodeCollectionPtr& collection,
                     std::map<std::string, std::string>* renames)
    {
        CreateNodeArgs args(serialization->pluginID, collection);
        args.setProperty<Serialization::NodeSerializationPtr>(kCreateNodeArgsPropNodeSerialization, serialization);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        const NodePtr node = getApp()->createNode(args);
        if (!node) {
            return node;
        }
        if (node->getScriptName() != serialization->scriptName) {
            (*renames)[serialization->scriptName] = node->getScriptName();
        }
        const NodeCollectionPtr inside = std::dynamic_pointer_cast<NodeCollection>(node->getEffectInstance());
        if (inside && !serialization->children.empty()) {
            std::list<std::pair<Serialization::NodeSerializationPtr, NodePtr>> made;
            for (const Serialization::NodeSerializationPtr& child : serialization->children) {
                const NodePtr copy = pasteOne(child, inside, renames);
                if (copy) {
                    made.push_back(std::make_pair(child, copy));
                }
            }
            NodesList all;
            getApp()->getProject()->getActiveNodesExpandGroups(&all);
            for (const std::pair<Serialization::NodeSerializationPtr, NodePtr>& copy : made) {
                copy.second->storeKnobsLinks(*copy.first, *renames);
                copy.second->restoreKnobsLinks(all, *renames, false);
            }
        }

        return node;
    }

    NodesList paste(const NodesList& originals)
    {
        std::vector<Serialization::NodeSerializationPtr> copied;
        for (const NodePtr& original : originals) {
            const Serialization::NodeSerializationPtr serialization = std::make_shared<Serialization::NodeSerialization>();
            original->toSerialization(serialization.get());
            copied.push_back(serialization);
        }
        std::map<std::string, std::string> renames;
        std::list<std::pair<Serialization::NodeSerializationPtr, NodePtr>> made;
        NodesList pasted;
        for (const Serialization::NodeSerializationPtr& serialization : copied) {
            const NodePtr copy = pasteOne(serialization, getApp()->getProject(), &renames);
            if (!copy) {
                return NodesList();
            }
            renames[serialization->scriptName] = copy->getScriptName();
            made.push_back(std::make_pair(serialization, copy));
            pasted.push_back(copy);
        }
        NodesList all;
        getApp()->getProject()->getActiveNodesExpandGroups(&all);
        for (const std::pair<Serialization::NodeSerializationPtr, NodePtr>& copy : made) {
            copy.second->storeKnobsLinks(*copy.first, renames);
            copy.second->restoreKnobsLinks(all, renames, false);
        }
        KnobHelper::refreshPastedReadDependencies(pasted, renames);

        return pasted;
    }

    void checkPasteRetargets(const std::string& form)
    {
        const NodePtr target = createIn(getApp()->getProject(), PLUGINID_NATRON_TRANSFORM, "Target");
        ASSERT_TRUE(target != nullptr);
        exportTo(form + "Target");
        ASSERT_TRUE(pumpUntil([&]() { return drives(target); }));

        const NodesList pasted = paste({ holderOf(flagNode), target });
        ASSERT_EQ(2u, pasted.size());
        const NodePtr targetCopy = pasted.back();
        ASSERT_NE("Target", targetCopy->getScriptName());
        const NodePtr flagCopy = pastedFlagNode(pasted.front());
        ASSERT_TRUE(flagCopy != nullptr);
        ASSERT_NE(flagNode, flagCopy);

        EXPECT_EQ(form + targetCopy->getScriptName(), prefixOf(flagCopy)->getValue());
        EXPECT_EQ(form + "Target", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drivenBy(flagCopy, targetCopy); })) << getApp()->getCurveNetExports()->getMessage(flagCopy);
        ASSERT_TRUE(pumpUntil([&]() { return drives(target); })) << flagMessage();

        targetCopy->setScriptName("Copied");
        pumpPosted();
        EXPECT_EQ(form + "Copied", prefixOf(flagCopy)->getValue());
        EXPECT_EQ(form + "Target", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drivenBy(flagCopy, targetCopy); }));
        ASSERT_TRUE(pumpUntil([&]() { return drives(target); }));

        target->setScriptName("Moved");
        pumpPosted();
        EXPECT_EQ(form + "Moved", prefix());
        EXPECT_EQ(form + "Copied", prefixOf(flagCopy)->getValue());
        ASSERT_TRUE(pumpUntil([&]() { return drives(target); }));
    }

    void checkPasteRetargetsIntoGroup()
    {
        const NodePtr rig = createIn(getApp()->getProject(), PLUGINID_NATRON_GROUP, "Rig");
        ASSERT_TRUE(rig != nullptr);
        const NodePtr inner = createIn(insideOf(rig), PLUGINID_NATRON_TRANSFORM, "Inner");
        ASSERT_TRUE(inner != nullptr);
        exportTo("Rig.Inner");
        ASSERT_TRUE(pumpUntil([&]() { return drives(inner); }));

        const NodesList pasted = paste({ holderOf(flagNode), rig });
        ASSERT_EQ(2u, pasted.size());
        const NodePtr rigCopy = pasted.back();
        ASSERT_NE("Rig", rigCopy->getScriptName());
        const NodePtr innerCopy = insideOf(rigCopy)->getNodeByName("Inner");
        ASSERT_TRUE(innerCopy != nullptr);
        const NodePtr flagCopy = pastedFlagNode(pasted.front());
        ASSERT_TRUE(flagCopy != nullptr);

        EXPECT_EQ(rigCopy->getScriptName() + ".Inner", prefixOf(flagCopy)->getValue());
        EXPECT_EQ("Rig.Inner", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drivenBy(flagCopy, innerCopy); })) << getApp()->getCurveNetExports()->getMessage(flagCopy);
        ASSERT_TRUE(pumpUntil([&]() { return drives(inner); })) << flagMessage();
    }

    void checkPasteKeepsTargetLeftBehind()
    {
        const NodePtr target = createIn(getApp()->getProject(), PLUGINID_NATRON_TRANSFORM, "Target");
        ASSERT_TRUE(target != nullptr);
        const NodePtr other = createIn(getApp()->getProject(), PLUGINID_NATRON_TRANSFORM, "Other");
        ASSERT_TRUE(other != nullptr);
        exportTo("Target");
        ASSERT_TRUE(pumpUntil([&]() { return drives(target); }));

        const NodesList pasted = paste({ holderOf(flagNode), other });
        ASSERT_EQ(2u, pasted.size());
        const NodePtr flagCopy = pastedFlagNode(pasted.front());
        ASSERT_TRUE(flagCopy != nullptr);
        EXPECT_EQ("Target", prefixOf(flagCopy)->getValue());
        EXPECT_EQ("Target", prefix());

        target->setScriptName("Moved");
        pumpPosted();
        EXPECT_EQ("Moved", prefix());
        EXPECT_EQ("Moved", prefixOf(flagCopy)->getValue());
    }

    void checkRenameFollows()
    {
        exportTo("Move");
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));

        move->setScriptName("Shifted");
        pumpPosted();
        EXPECT_EQ("Shifted", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));

        const NodePtr rig = createIn(getApp()->getProject(), PLUGINID_NATRON_GROUP, "Rig");
        ASSERT_TRUE(rig != nullptr);
        const NodePtr inner = createIn(insideOf(rig), PLUGINID_NATRON_TRANSFORM, "Inner");
        ASSERT_TRUE(inner != nullptr);
        exportTo("Rig.Inner");
        ASSERT_TRUE(pumpUntil([&]() { return drives(inner); }));

        rig->setScriptName("Body");
        pumpPosted();
        EXPECT_EQ("Body.Inner", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drives(inner); }));

        inner->setScriptName("Core");
        pumpPosted();
        EXPECT_EQ("Body.Core", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drives(inner); }));
    }

    void checkProjectFormKept()
    {
        exportTo("app.Move");
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));

        move->setScriptName("Shifted");
        pumpPosted();
        EXPECT_EQ("app.Shifted", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));
    }

    void checkFollowsWhileOff()
    {
        exportTo("Move", false);
        pumpPosted();
        EXPECT_FALSE(bool(getApp()->getCurveNetExports()->getExporter(*translate(), 0)));

        move->setScriptName("Shifted");
        pumpPosted();
        EXPECT_EQ("Shifted", prefix());

        flagOf(flagNode)->setValue(true);
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));
    }

    // Undoing a rename in the Node Graph only sets the old script name back, and the prefix is
    // rewritten by a plain setValue that pushes no undo entry, so this is the undo step itself.
    void checkUndoRename()
    {
        exportTo("Move");
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));
        move->setScriptName("Shifted");
        EXPECT_EQ("Shifted", prefix());

        move->setScriptName("Move");
        EXPECT_EQ("Move", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));
    }

    void checkDeleteAndUndo()
    {
        exportTo("Move");
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));

        move->deactivate(std::list<NodePtr>(), true, false, true, false);
        ASSERT_TRUE(pumpUntil([&]() { return flagMessage().find("There is no node \"Move\"") != std::string::npos; })) << flagMessage();
        EXPECT_EQ("Move", prefix());

        move->activate(std::list<NodePtr>(), true, false);
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));
        EXPECT_EQ("Move", prefix());

        move->setScriptName("Shifted");
        pumpPosted();
        EXPECT_EQ("Shifted", prefix());
    }

    void checkNamesNothingYet()
    {
        exportTo("Later");
        ASSERT_TRUE(pumpUntil([&]() { return flagMessage().find("There is no node \"Later\"") != std::string::npos; })) << flagMessage();

        move->setScriptName("Shifted");
        pumpPosted();
        EXPECT_EQ("Later", prefix());

        move->setScriptName("Later");
        pumpPosted();
        EXPECT_EQ("Later", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); })) << flagMessage();

        move->setScriptName("Again");
        pumpPosted();
        EXPECT_EQ("Again", prefix());
    }

    static void deleteNode(const NodePtr& node)
    {
        node->deactivate(std::list<NodePtr>(), true, false, true, false);
    }

    // Whether anything still drives translate of a node that was deleted.
    bool drivenWhileMissing(const NodePtr& node) const
    {
        KnobDouble* const knob = translateOf(node);

        return !knob || getApp()->getCurveNetExports()->getExporter(*knob, 0) || getApp()->getCurveNetKnobDrivers()->getDriver(*knob, 0);
    }

    static Serialization::NodeSerializationPtr serialize(const NodePtr& node)
    {
        const Serialization::NodeSerializationPtr serialization = std::make_shared<Serialization::NodeSerialization>();
        node->toSerialization(serialization.get());

        return serialization;
    }

    // As Group From Selection does: a copy of node made in a new group takes the identity of
    // node, which is deleted.
    NodePtr groupFromSelection(const NodePtr& node,
                               NodePtr* group)
    {
        *group = createIn(getApp()->getProject(), PLUGINID_NATRON_GROUP, "Grouped");
        if (!*group) {
            return NodePtr();
        }
        std::map<std::string, std::string> renames;
        const NodePtr copy = pasteOne(serialize(node), insideOf(*group), &renames);
        if (!copy) {
            return copy;
        }
        deleteNode(node);
        Node::swapIdentity(node, copy);

        return copy;
    }

    // As undoing Group From Selection does.
    static void undoGroupFromSelection(const NodePtr& node,
                                       const NodePtr& copy,
                                       const NodePtr& group)
    {
        Node::swapIdentity(copy, node);
        node->activate(std::list<NodePtr>(), true, false);
        deleteNode(group);
    }

    void checkGroupFromSelectionFollows()
    {
        const NodePtr target = createIn(getApp()->getProject(), PLUGINID_NATRON_TRANSFORM, "Target");
        ASSERT_TRUE(target != nullptr);
        exportTo("Target");
        ASSERT_TRUE(pumpUntil([&]() { return drives(target); }));

        NodePtr group;
        const NodePtr copy = groupFromSelection(target, &group);
        ASSERT_TRUE(copy != nullptr);
        ASSERT_TRUE(pumpUntil([&]() { return drives(copy); })) << flagMessage();
        EXPECT_EQ("Grouped.Target", prefix());
        EXPECT_FALSE(drivenWhileMissing(target));

        copy->setScriptName("Inner");
        pumpPosted();
        EXPECT_EQ("Grouped.Inner", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drives(copy); }));
        copy->setScriptName("Target");
        pumpPosted();

        undoGroupFromSelection(target, copy, group);
        ASSERT_TRUE(pumpUntil([&]() { return drives(target); })) << flagMessage();
        EXPECT_EQ("Target", prefix());
    }

    // A cut deletes the node and a paste makes a new one from what was cut.
    void checkCutPasteRebinds()
    {
        const NodePtr target = createIn(getApp()->getProject(), PLUGINID_NATRON_TRANSFORM, "Target");
        ASSERT_TRUE(target != nullptr);
        exportTo("Target");
        ASSERT_TRUE(pumpUntil([&]() { return drives(target); }));

        const Serialization::NodeSerializationPtr cut = serialize(target);
        deleteNode(target);
        ASSERT_TRUE(pumpUntil([&]() { return flagMessage().find("There is no node \"Target\"") != std::string::npos; })) << flagMessage();
        EXPECT_EQ("Target", prefix());
        EXPECT_FALSE(drivenWhileMissing(target));

        std::map<std::string, std::string> renames;
        const NodePtr pasted = pasteOne(cut, getApp()->getProject(), &renames);
        ASSERT_TRUE(pasted != nullptr);
        ASSERT_EQ("Target", pasted->getScriptName());
        ASSERT_TRUE(pumpUntil([&]() { return drives(pasted); })) << flagMessage();
        EXPECT_EQ("Target", prefix());

        pasted->setScriptName("Moved");
        pumpPosted();
        EXPECT_EQ("Moved", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drives(pasted); }));
    }

    void checkRecreateRebinds()
    {
        exportTo("Move");
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));

        deleteNode(move);
        ASSERT_TRUE(pumpUntil([&]() { return flagMessage().find("There is no node \"Move\"") != std::string::npos; })) << flagMessage();
        EXPECT_EQ("Move", prefix());
        EXPECT_FALSE(drivenWhileMissing(move));

        const NodePtr remade = createIn(getApp()->getProject(), PLUGINID_NATRON_TRANSFORM, "Move");
        ASSERT_TRUE(remade != nullptr);
        ASSERT_EQ("Move", remade->getScriptName());
        ASSERT_TRUE(pumpUntil([&]() { return drives(remade); })) << flagMessage();
        EXPECT_EQ("Move", prefix());
        EXPECT_FALSE(drivenWhileMissing(move));

        remade->setScriptName("Shifted");
        pumpPosted();
        EXPECT_EQ("Shifted", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drives(remade); }));
    }

    void checkLinkedPrefixKept()
    {
        const NodePtr holder = createIn(getApp()->getProject(), PLUGINID_CURVE_CONSTANT, "Holder");
        ASSERT_TRUE(holder != nullptr);
        KnobInt* const count = dynamic_cast<KnobInt*>(holder->getKnobByName(kCurveNetConstantParamRowCount).get());
        ASSERT_TRUE(count != nullptr);
        count->setValue(1);
        const KnobIPtr master = holder->getKnobByName("row1Name");
        KnobString* const masterText = dynamic_cast<KnobString*>(master.get());
        ASSERT_TRUE(masterText != nullptr);
        masterText->setValue("Move");

        const KnobIPtr linked = flagNode->getKnobByName(kCurveNetNodeParamExportPrefix);
        ASSERT_TRUE(linked != nullptr);
        ASSERT_TRUE(linked->slaveTo(0, master, 0));
        flagOf(flagNode)->setValue(true);
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));

        move->setScriptName("Shifted");
        pumpPosted();
        EXPECT_TRUE(linked->getMaster(0).second == master);
        EXPECT_EQ("Move", masterText->getValue());
        EXPECT_EQ("Move", prefix());
    }

    void checkSaveLoadAfterRename()
    {
        exportTo("Move");
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));
        move->setScriptName("Shifted");
        pumpPosted();
        ASSERT_EQ("Shifted", prefix());

        const ProjectPtr project = getApp()->getProject();
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString dirPath = tmp.path() + QLatin1Char('/');
        const QString fileName = QString::fromUtf8("curve-export-flag.ntpz");
        QString savedFilePath;
        ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
        flagNode.reset();
        move.reset();
        source.reset();
        exporter.reset();
        project->reset(false, true);
        ASSERT_TRUE(project->loadProject(dirPath, fileName));

        move = project->getNodeByName("Shifted");
        flagNode = findFlagNode(project);
        ASSERT_TRUE(move != nullptr);
        ASSERT_TRUE(flagNode != nullptr);
        EXPECT_EQ("Shifted", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));

        move->setScriptName("Moved");
        pumpPosted();
        EXPECT_EQ("Moved", prefix());
        ASSERT_TRUE(pumpUntil([&]() { return drives(move); }));
    }

    NodePtr flagNode;
};

class CurveNetExportFlagVopTest
    : public CurveNetExportFlagTest {
protected:
    virtual NodePtr makeFlagNode() OVERRIDE
    {
        const NodePtr net = createIn(getApp()->getProject(), PLUGINID_NATRON_CURVENETWORK, "Net");
        if (!net) {
            return NodePtr();
        }
        const NodePtr rows = createIn(insideOf(net), PLUGINID_CURVE_CONSTANT, "Rows");
        const NodePtr vop = createIn(insideOf(net), PLUGINID_CURVE_KERNELGRAPH, "Vop");
        NetworkPorts* const ports = vop ? dynamic_cast<NetworkPorts*>(vop->getEffectInstance().get()) : nullptr;
        if (!rows || !ports) {
            return NodePtr();
        }
        setRowsOf(rows, { { "translate_x", 4. }, { "translate_y", 6. } });
        if (!ports->connectPort(0, rows, "out")) {
            return NodePtr();
        }

        return vop;
    }

    virtual NodePtr findFlagNode(const ProjectPtr& project) OVERRIDE
    {
        return project->getNodeByFullySpecifiedName("Net.Vop");
    }

    virtual NodePtr holderOf(const NodePtr& flag) OVERRIDE
    {
        return CurveNetKnobPaths::enclosingGroup(*flag);
    }

    virtual NodePtr pastedFlagNode(const NodePtr& holderCopy) OVERRIDE
    {
        const NodeCollectionPtr inside = insideOf(holderCopy);
        const NodePtr rows = inside ? inside->getNodeByName("Rows") : NodePtr();
        const NodePtr vop = inside ? inside->getNodeByName("Vop") : NodePtr();
        NetworkPorts* const ports = vop ? dynamic_cast<NetworkPorts*>(vop->getEffectInstance().get()) : nullptr;
        if (!rows || !ports || !ports->connectPort(0, rows, "out")) {
            return NodePtr();
        }

        return vop;
    }

    static Serialization::NodeSerializationPtr cut(const NodePtr& node,
                                                   int* nextId)
    {
        Serialization::NodeSerializationPtr serialization = std::make_shared<Serialization::NodeSerialization>();
        node->toSerialization(serialization.get());
        node->destroyNode(true, false);
        giveIds(serialization.get(), nextId);

        return serialization;
    }

    static void giveIds(Serialization::NodeSerialization* serialization,
                        int* nextId)
    {
        serialization->id = GraphOpTest::nid((*nextId)++);
        for (const Serialization::NodeSerializationPtr& child : serialization->children) {
            giveIds(child.get(), nextId);
        }
    }

    // A CreateNodeOp leaves out the inputs inside the tree it makes: these remake them.
    static void connectionsOf(const Serialization::NodeSerialization& serialization,
                              std::vector<Serialization::GraphOp>* ops)
    {
        for (const Serialization::NodeSerializationPtr& child : serialization.children) {
            for (const std::pair<const std::string, std::string>& input : child->inputs) {
                for (const Serialization::NodeSerializationPtr& source : serialization.children) {
                    if (source->scriptName == input.second) {
                        ops->push_back(Serialization::SetInputOp { child->id, input.first, source->id });
                    }
                }
            }
            connectionsOf(*child, ops);
        }
    }
};

TEST_F(CurveNetExportFlagTest, RenameFollows)
{
    checkRenameFollows();
}

TEST_F(CurveNetExportFlagVopTest, RenameFollows)
{
    checkRenameFollows();
}

TEST_F(CurveNetExportFlagTest, ProjectFormKept)
{
    checkProjectFormKept();
}

TEST_F(CurveNetExportFlagVopTest, ProjectFormKept)
{
    checkProjectFormKept();
}

TEST_F(CurveNetExportFlagTest, FollowsWhileOff)
{
    checkFollowsWhileOff();
}

TEST_F(CurveNetExportFlagVopTest, FollowsWhileOff)
{
    checkFollowsWhileOff();
}

TEST_F(CurveNetExportFlagTest, UndoRename)
{
    checkUndoRename();
}

TEST_F(CurveNetExportFlagVopTest, UndoRename)
{
    checkUndoRename();
}

TEST_F(CurveNetExportFlagTest, DeleteAndUndo)
{
    checkDeleteAndUndo();
}

TEST_F(CurveNetExportFlagVopTest, DeleteAndUndo)
{
    checkDeleteAndUndo();
}

TEST_F(CurveNetExportFlagTest, NamesNothingYet)
{
    checkNamesNothingYet();
}

TEST_F(CurveNetExportFlagVopTest, NamesNothingYet)
{
    checkNamesNothingYet();
}

TEST_F(CurveNetExportFlagTest, LinkedPrefixKept)
{
    checkLinkedPrefixKept();
}

TEST_F(CurveNetExportFlagVopTest, LinkedPrefixKept)
{
    checkLinkedPrefixKept();
}

TEST_F(CurveNetExportFlagTest, SaveLoadAfterRename)
{
    checkSaveLoadAfterRename();
}

TEST_F(CurveNetExportFlagVopTest, SaveLoadAfterRename)
{
    checkSaveLoadAfterRename();
}

// The network is restored, with its Curve VOP, before the node its prefix names is pasted.
TEST_F(CurveNetExportFlagVopTest, PastedNetworkFollowsPastedTarget)
{
    const ProjectPtr project = getApp()->getProject();
    NodePtr target = createIn(project, PLUGINID_NATRON_TRANSFORM, "Target");
    ASSERT_TRUE(target != nullptr);
    exportTo("Target");
    ASSERT_TRUE(pumpUntil([&]() { return drives(target); }));

    const NodePtr net = project->getNodeByName("Net");
    ASSERT_TRUE(net != nullptr);
    flagNode.reset();
    int nextId = 1;
    const Serialization::NodeSerializationPtr netSaved = cut(net, &nextId);
    const Serialization::NodeSerializationPtr targetSaved = cut(target, &nextId);
    target.reset();
    pumpPosted();

    std::vector<Serialization::GraphOp> ops = { Serialization::CreateNodeOp { std::string(), netSaved }, Serialization::CreateNodeOp { std::string(), targetSaved } };
    connectionsOf(*netSaved, &ops);
    ASSERT_LT(2u, ops.size());
    const std::vector<Serialization::OpResult> results = applyGraphOps(project, ops);
    ASSERT_EQ(ops.size(), results.size());
    for (std::size_t i = 0; i < results.size(); ++i) {
        EXPECT_TRUE(results[i].applied()) << "operation " << i << ": " << results[i].message;
    }

    flagNode = findFlagNode(project);
    target = project->findNodeById(targetSaved->id);
    ASSERT_TRUE(flagNode != nullptr);
    ASSERT_TRUE(target != nullptr);
    EXPECT_EQ("Target", prefix());
    ASSERT_TRUE(pumpUntil([&]() { return drives(target); })) << flagMessage();

    target->setScriptName("Moved");
    pumpPosted();
    EXPECT_EQ("Moved", prefix());
    ASSERT_TRUE(pumpUntil([&]() { return drives(target); })) << flagMessage();
}

TEST_F(CurveNetExportFlagTest, PasteRetargetsPastedTarget)
{
    checkPasteRetargets(std::string());
}

TEST_F(CurveNetExportFlagVopTest, PasteRetargetsPastedTarget)
{
    checkPasteRetargets(std::string());
}

TEST_F(CurveNetExportFlagTest, PasteRetargetsProjectForm)
{
    checkPasteRetargets("app.");
}

TEST_F(CurveNetExportFlagVopTest, PasteRetargetsProjectForm)
{
    checkPasteRetargets("app.");
}

TEST_F(CurveNetExportFlagTest, PasteRetargetsIntoPastedGroup)
{
    checkPasteRetargetsIntoGroup();
}

TEST_F(CurveNetExportFlagVopTest, PasteRetargetsIntoPastedGroup)
{
    checkPasteRetargetsIntoGroup();
}

TEST_F(CurveNetExportFlagTest, PasteKeepsTargetLeftBehind)
{
    checkPasteKeepsTargetLeftBehind();
}

TEST_F(CurveNetExportFlagVopTest, PasteKeepsTargetLeftBehind)
{
    checkPasteKeepsTargetLeftBehind();
}

TEST_F(CurveNetExportFlagTest, GroupFromSelectionFollows)
{
    checkGroupFromSelectionFollows();
}

TEST_F(CurveNetExportFlagVopTest, GroupFromSelectionFollows)
{
    checkGroupFromSelectionFollows();
}

TEST_F(CurveNetExportFlagTest, CutPasteRebinds)
{
    checkCutPasteRebinds();
}

TEST_F(CurveNetExportFlagVopTest, CutPasteRebinds)
{
    checkCutPasteRebinds();
}

TEST_F(CurveNetExportFlagTest, RecreateRebinds)
{
    checkRecreateRebinds();
}

TEST_F(CurveNetExportFlagVopTest, RecreateRebinds)
{
    checkRecreateRebinds();
}

TEST_F(CurveNetExportFlagTest, GroupFromSelectionFollowsExportTargets)
{
    text(exporter, kCurveNetExportParamTargets)->setValue("Move.translate.x");
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, move); })) << message();

    NodePtr group;
    const NodePtr copy = groupFromSelection(move, &group);
    ASSERT_TRUE(copy != nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, copy); })) << message();
    EXPECT_EQ("Grouped.Move.translate.x", text(exporter, kCurveNetExportParamTargets)->getValue());
    EXPECT_FALSE(drivenWhileMissing(move));

    undoGroupFromSelection(move, copy, group);
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, move); })) << message();
    EXPECT_EQ("Move.translate.x", text(exporter, kCurveNetExportParamTargets)->getValue());
}

TEST_F(CurveNetExportFlagTest, CutPasteRebindsExportTargets)
{
    text(exporter, kCurveNetExportParamTargets)->setValue("Move.translate.x");
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, move); })) << message();

    const Serialization::NodeSerializationPtr cut = serialize(move);
    deleteNode(move);
    ASSERT_TRUE(pumpUntil([&]() { return message().find("There is no parameter \"Move.translate.x\"") != std::string::npos; })) << message();
    EXPECT_EQ("Move.translate.x", text(exporter, kCurveNetExportParamTargets)->getValue());
    EXPECT_FALSE(drivenWhileMissing(move));

    std::map<std::string, std::string> renames;
    const NodePtr pasted = pasteOne(cut, getApp()->getProject(), &renames);
    ASSERT_TRUE(pasted != nullptr);
    ASSERT_EQ("Move", pasted->getScriptName());
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, pasted); })) << message();
    EXPECT_EQ("Move.translate.x", text(exporter, kCurveNetExportParamTargets)->getValue());
}

TEST_F(CurveNetExportFlagTest, RecreateRebindsExportTargets)
{
    text(exporter, kCurveNetExportParamTargets)->setValue("Move.translate.x");
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, move); })) << message();

    deleteNode(move);
    ASSERT_TRUE(pumpUntil([&]() { return message().find("There is no parameter \"Move.translate.x\"") != std::string::npos; })) << message();
    EXPECT_FALSE(drivenWhileMissing(move));

    const NodePtr remade = createIn(getApp()->getProject(), PLUGINID_NATRON_TRANSFORM, "Move");
    ASSERT_TRUE(remade != nullptr);
    ASSERT_EQ("Move", remade->getScriptName());
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, remade); })) << message();

    remade->setScriptName("Shifted");
    pumpPosted();
    EXPECT_EQ("Shifted.translate.x", text(exporter, kCurveNetExportParamTargets)->getValue());
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, remade); }));
}

TEST_F(CurveNetExportFlagTest, PasteRetargetsExportTargets)
{
    text(exporter, kCurveNetExportParamTargets)->setValue("Move.translate.x");
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, move); })) << message();

    const NodesList pasted = paste({ exporter, move });
    ASSERT_EQ(2u, pasted.size());
    const NodePtr exporterCopy = pasted.front();
    const NodePtr moveCopy = pasted.back();
    ASSERT_NE("Move", moveCopy->getScriptName());
    ASSERT_TRUE((exporterCopy->getInput(0) == source) || exporterCopy->replaceInput(source, 0));

    EXPECT_EQ(moveCopy->getScriptName() + ".translate.x", text(exporterCopy, kCurveNetExportParamTargets)->getValue());
    EXPECT_EQ("Move.translate.x", text(exporter, kCurveNetExportParamTargets)->getValue());
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporterCopy, moveCopy); })) << getApp()->getCurveNetExports()->getMessage(exporterCopy);
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, move); })) << message();

    moveCopy->setScriptName("Copied");
    pumpPosted();
    EXPECT_EQ("Copied.translate.x", text(exporterCopy, kCurveNetExportParamTargets)->getValue());
    EXPECT_EQ("Move.translate.x", text(exporter, kCurveNetExportParamTargets)->getValue());
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporterCopy, moveCopy); }));
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, move); }));
}

TEST_F(CurveNetExportFlagTest, PasteRetargetsEveryExportTarget)
{
    text(exporter, kCurveNetExportParamTargets)->setValue("app.Move.translate.x\n  Move.translate.y");
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, move); })) << message();

    const NodesList pasted = paste({ exporter, move });
    ASSERT_EQ(2u, pasted.size());
    const NodePtr exporterCopy = pasted.front();
    const std::string copied = pasted.back()->getScriptName();
    ASSERT_NE("Move", copied);
    ASSERT_TRUE((exporterCopy->getInput(0) == source) || exporterCopy->replaceInput(source, 0));

    EXPECT_EQ("app." + copied + ".translate.x\n  " + copied + ".translate.y", text(exporterCopy, kCurveNetExportParamTargets)->getValue());
    KnobDouble* const copiedTranslate = translateOf(pasted.back());
    ASSERT_TRUE(copiedTranslate != nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return copiedTranslate->getValueAtTime(3., 1) == 6.; })) << getApp()->getCurveNetExports()->getMessage(exporterCopy);
    EXPECT_EQ(exporterCopy, getApp()->getCurveNetExports()->getExporter(*copiedTranslate, 1));
    EXPECT_EQ(exporter, getApp()->getCurveNetExports()->getExporter(*translate(), 1));
}

TEST_F(CurveNetExportFlagTest, PasteRetargetsExportTargetsIntoPastedGroup)
{
    const NodePtr rig = createIn(getApp()->getProject(), PLUGINID_NATRON_GROUP, "Rig");
    ASSERT_TRUE(rig != nullptr);
    const NodePtr inner = createIn(insideOf(rig), PLUGINID_NATRON_TRANSFORM, "Inner");
    ASSERT_TRUE(inner != nullptr);
    text(exporter, kCurveNetExportParamTargets)->setValue("Rig.Inner.translate.x");
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, inner); })) << message();

    const NodesList pasted = paste({ exporter, rig });
    ASSERT_EQ(2u, pasted.size());
    const NodePtr exporterCopy = pasted.front();
    const NodePtr rigCopy = pasted.back();
    ASSERT_NE("Rig", rigCopy->getScriptName());
    const NodePtr innerCopy = insideOf(rigCopy)->getNodeByName("Inner");
    ASSERT_TRUE(innerCopy != nullptr);
    ASSERT_TRUE((exporterCopy->getInput(0) == source) || exporterCopy->replaceInput(source, 0));

    EXPECT_EQ(rigCopy->getScriptName() + ".Inner.translate.x", text(exporterCopy, kCurveNetExportParamTargets)->getValue());
    EXPECT_EQ("Rig.Inner.translate.x", text(exporter, kCurveNetExportParamTargets)->getValue());
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporterCopy, innerCopy); })) << getApp()->getCurveNetExports()->getMessage(exporterCopy);
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, inner); })) << message();
}

TEST_F(CurveNetExportFlagTest, PasteKeepsExportTargetLeftBehind)
{
    const NodePtr other = createIn(getApp()->getProject(), PLUGINID_NATRON_TRANSFORM, "Other");
    ASSERT_TRUE(other != nullptr);
    text(exporter, kCurveNetExportParamTargets)->setValue("Move.translate.x Other.translate.y");
    ASSERT_TRUE(pumpUntil([&]() { return drivenBy(exporter, move); })) << message();

    const NodesList pasted = paste({ exporter, other });
    ASSERT_EQ(2u, pasted.size());
    const std::string copied = pasted.back()->getScriptName();
    ASSERT_NE("Other", copied);
    EXPECT_EQ("Move.translate.x " + copied + ".translate.y", text(pasted.front(), kCurveNetExportParamTargets)->getValue());
    EXPECT_EQ("Move.translate.x Other.translate.y", text(exporter, kCurveNetExportParamTargets)->getValue());
}

TEST_F(CurveNetExportFlagTest, PasteRetargetsFetchKnobs)
{
    const NodePtr keep = createIn(getApp()->getProject(), PLUGINID_NATRON_TRANSFORM, "Keep");
    ASSERT_TRUE(keep != nullptr);
    const NodePtr net = createIn(getApp()->getProject(), PLUGINID_NATRON_CURVENETWORK, "Net");
    ASSERT_TRUE(net != nullptr);
    const NodePtr fetch = createIn(insideOf(net), PLUGINID_CURVE_FETCH, "Fetch");
    ASSERT_TRUE(fetch != nullptr);
    text(fetch, kCurveNetFetchParamKnobs)->setValue("Move.translate Keep.rotate");

    const NodesList pasted = paste({ net, move });
    ASSERT_EQ(2u, pasted.size());
    const NodePtr fetchCopy = insideOf(pasted.front())->getNodeByName("Fetch");
    ASSERT_TRUE(fetchCopy != nullptr);
    const std::string copied = pasted.back()->getScriptName();
    ASSERT_NE("Move", copied);

    EXPECT_EQ(copied + ".translate Keep.rotate", text(fetchCopy, kCurveNetFetchParamKnobs)->getValue());
    EXPECT_EQ("Move.translate Keep.rotate", text(fetch, kCurveNetFetchParamKnobs)->getValue());

    pasted.back()->setScriptName("Copied");
    pumpPosted();
    EXPECT_EQ("Copied.translate Keep.rotate", text(fetchCopy, kCurveNetFetchParamKnobs)->getValue());
    EXPECT_EQ("Move.translate Keep.rotate", text(fetch, kCurveNetFetchParamKnobs)->getValue());
}

TEST_F(CurveNetExportFlagTest, PasteRetargetsImageSampleSource)
{
    const NodePtr net = createIn(getApp()->getProject(), PLUGINID_NATRON_CURVENETWORK, "Net");
    ASSERT_TRUE(net != nullptr);
    const NodePtr sampler = createIn(insideOf(net), PLUGINID_CURVE_IMAGE_SAMPLE, "Sampler");
    ASSERT_TRUE(sampler != nullptr);
    text(sampler, kCurveNetImageSampleParamSource)->setValue("Move");

    const NodesList pasted = paste({ net, move });
    ASSERT_EQ(2u, pasted.size());
    const NodePtr samplerCopy = insideOf(pasted.front())->getNodeByName("Sampler");
    ASSERT_TRUE(samplerCopy != nullptr);
    ASSERT_NE("Move", pasted.back()->getScriptName());
    EXPECT_EQ(pasted.back()->getScriptName(), text(samplerCopy, kCurveNetImageSampleParamSource)->getValue());
    EXPECT_EQ("Move", text(sampler, kCurveNetImageSampleParamSource)->getValue());

    const NodesList alone = paste({ net });
    ASSERT_EQ(1u, alone.size());
    const NodePtr samplerAlone = insideOf(alone.front())->getNodeByName("Sampler");
    ASSERT_TRUE(samplerAlone != nullptr);
    EXPECT_EQ("Move", text(samplerAlone, kCurveNetImageSampleParamSource)->getValue());
}

TEST_F(CurveNetExportFlagTest, PasteRetargetsShapeSource)
{
    NodePtr roto;
    ASSERT_TRUE(bool(createSquare(&roto)));
    const NodePtr net = createIn(getApp()->getProject(), PLUGINID_NATRON_CURVENETWORK, "Net");
    ASSERT_TRUE(net != nullptr);
    const NodePtr shape = createIn(insideOf(net), PLUGINID_CURVE_SHAPE, "Points");
    ASSERT_TRUE(shape != nullptr);
    text(shape, kCurveNetShapeParamSource)->setValue("Mask");
    const NodePtr fetch = createIn(insideOf(net), PLUGINID_CURVE_FETCH, "Fetch");
    ASSERT_TRUE(fetch != nullptr);
    text(fetch, kCurveNetFetchParamKnobs)->setValue("Mask.Blob.translate.x");

    const NodesList pasted = paste({ net, roto });
    ASSERT_EQ(2u, pasted.size());
    const NodePtr shapeCopy = insideOf(pasted.front())->getNodeByName("Points");
    const NodePtr fetchCopy = insideOf(pasted.front())->getNodeByName("Fetch");
    ASSERT_TRUE(shapeCopy && fetchCopy);
    const std::string copied = pasted.back()->getScriptName();
    ASSERT_NE("Mask", copied);
    EXPECT_EQ(copied, text(shapeCopy, kCurveNetShapeParamSource)->getValue());
    EXPECT_EQ(copied + ".Blob.translate.x", text(fetchCopy, kCurveNetFetchParamKnobs)->getValue());
    EXPECT_EQ("Mask", text(shape, kCurveNetShapeParamSource)->getValue());
    EXPECT_EQ("Mask.Blob.translate.x", text(fetch, kCurveNetFetchParamKnobs)->getValue());

    const NodesList alone = paste({ net });
    ASSERT_EQ(1u, alone.size());
    const NodePtr shapeAlone = insideOf(alone.front())->getNodeByName("Points");
    ASSERT_TRUE(shapeAlone != nullptr);
    EXPECT_EQ("Mask", text(shapeAlone, kCurveNetShapeParamSource)->getValue());
}

TEST_F(CurveNetExportFlagTest, PasteRetargetsGeoCurvePointsNetwork)
{
    const NodePtr net = createIn(getApp()->getProject(), PLUGINID_NATRON_CURVENETWORK, "Net");
    ASSERT_TRUE(net != nullptr);
    ASSERT_TRUE(createIn(insideOf(net), PLUGINID_CURVE_CONSTANT, "Rows") != nullptr);
    const NodePtr points = createIn(getApp()->getProject(), PLUGINID_NATRON_GEOCURVEPOINTS, "Points");
    const NodePtr whole = createIn(getApp()->getProject(), PLUGINID_NATRON_GEOCURVEPOINTS, "Whole");
    ASSERT_TRUE(points && whole);
    text(points, kGeoCurvePointsParamCurves)->setValue("Net/Rows");
    text(whole, kGeoCurvePointsParamCurves)->setValue("Net");

    const NodesList pasted = paste({ points, whole, net });
    ASSERT_EQ(3u, pasted.size());
    const std::string copied = pasted.back()->getScriptName();
    ASSERT_NE("Net", copied);
    EXPECT_EQ(copied + "/Rows", text(pasted.front(), kGeoCurvePointsParamCurves)->getValue());
    EXPECT_EQ(copied, text(*std::next(pasted.begin()), kGeoCurvePointsParamCurves)->getValue());
    EXPECT_EQ("Net/Rows", text(points, kGeoCurvePointsParamCurves)->getValue());
    EXPECT_EQ("Net", text(whole, kGeoCurvePointsParamCurves)->getValue());

    const NodesList alone = paste({ points });
    ASSERT_EQ(1u, alone.size());
    EXPECT_EQ("Net/Rows", text(alone.front(), kGeoCurvePointsParamCurves)->getValue());
}

namespace {
KnobChoice*
exportMode(const NodePtr& node)
{
    return dynamic_cast<KnobChoice*>(node->getKnobByName(kCurveNetExportParamMode).get());
}
} // anonymous namespace

TEST_F(CurveNetExportTest, AddModeAddsToKeyedKnob)
{
    ASSERT_TRUE(exportMode(exporter) != nullptr);
    EXPECT_EQ("Export Mode", exportMode(exporter)->getLabel());
    EXPECT_EQ((int)CurveNetExportMode::Replace, exportMode(exporter)->getValue());
    translate()->setValueAtTime(1., -1., ViewSpec::all(), 0);
    translate()->setValueAtTime(10., -10., ViewSpec::all(), 0);
    const double own3 = translate()->getValueAtTime(3., 0);
    const double own10 = translate()->getValueAtTime(10., 0);

    exportMode(exporter)->setValue((int)CurveNetExportMode::Add);
    text(exporter, kCurveNetExportParamTargets)->setValue("Move.translate.x");
    ASSERT_TRUE(pumpUntil([&]() { return translate()->getValueAtTime(3., 0) == own3 + 4.; }));
    EXPECT_EQ(own10 + 4., translate()->getValueAtTime(10., 0));
    EXPECT_EQ(exporter, getApp()->getCurveNetExports()->getExporter(*translate(), 0));
    EXPECT_TRUE(translate()->refreshesOnTimeChange(0));

    // Changing the mode installs the override again.
    exportMode(exporter)->setValue((int)CurveNetExportMode::Replace);
    ASSERT_TRUE(pumpUntil([&]() { return translate()->getValueAtTime(3., 0) == 4.; }));
    exportMode(exporter)->setValue((int)CurveNetExportMode::Add);
    ASSERT_TRUE(pumpUntil([&]() { return translate()->getValueAtTime(3., 0) == own3 + 4.; }));

    active(exporter)->setValue(false);
    pumpPosted();
    EXPECT_EQ(own3, translate()->getValueAtTime(3., 0));
    EXPECT_EQ(2, translate()->getKeyFramesCount(ViewIdx(0), 0));
}

TEST_F(CurveNetExportTest, AddModeAddsToPoints)
{
    NodePtr roto;
    const BezierPtr square = createSquare(&roto);
    ASSERT_TRUE(bool(square));
    const std::pair<double, double> point3 = pointAt(square, 0, 3.);
    const std::pair<double, double> point10 = pointAt(square, 0, 10.);
    const std::pair<double, double> feather3 = pointAt(square, 0, 3., true);
    const std::pair<double, double> second3 = pointAt(square, 1, 3.);
    setRows({ { "Blob_p0_x", 4. }, { "Blob_p0_y", 6. } });
    exportMode(exporter)->setValue((int)CurveNetExportMode::Add);
    text(exporter, kCurveNetExportParamTargets)->setValue("Mask.Blob.points");

    const std::pair<double, double> moved3(point3.first + 4., point3.second + 6.);
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == moved3; }));
    pumpPosted();
    EXPECT_EQ(std::make_pair(point10.first + 4., point10.second + 6.), pointAt(square, 0, 10.));
    // The undriven feather point moves by its control point's offset.
    EXPECT_EQ(std::make_pair(feather3.first + 4., feather3.second + 6.), pointAt(square, 0, 3., true));
    EXPECT_EQ(second3, pointAt(square, 1, 3.));
    EXPECT_EQ(exporter, exporterOf(square, 0, 0));
    EXPECT_EQ(2, square->getKeyframesCount());

    exportMode(exporter)->setValue((int)CurveNetExportMode::Replace);
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == std::make_pair(4., 6.); }));

    active(exporter)->setValue(false);
    pumpPosted();
    EXPECT_EQ(point3, pointAt(square, 0, 3.));
    EXPECT_EQ(feather3, pointAt(square, 0, 3., true));
}

TEST_F(CurveNetExportTest, SaveLoadKeepsAddMode)
{
    translate()->setValueAtTime(1., -1., ViewSpec::all(), 0);
    translate()->setValueAtTime(10., -10., ViewSpec::all(), 0);
    const double own3 = translate()->getValueAtTime(3., 0);
    exportMode(exporter)->setValue((int)CurveNetExportMode::Add);
    text(exporter, kCurveNetExportParamTargets)->setValue("Move.translate.x");
    ASSERT_TRUE(pumpUntil([&]() { return translate()->getValueAtTime(3., 0) == own3 + 4.; }));

    const ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("curve-export-add.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    move.reset();
    source.reset();
    exporter.reset();
    project->reset(false, true);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));

    move = project->getNodeByName("Move");
    exporter = project->getNodeByName("Exporter");
    ASSERT_TRUE(move && exporter);
    ASSERT_TRUE(exportMode(exporter) != nullptr);
    EXPECT_EQ((int)CurveNetExportMode::Add, exportMode(exporter)->getValue());
    ASSERT_TRUE(pumpUntil([&]() { return translate()->getValueAtTime(3., 0) == own3 + 4.; }));
    EXPECT_EQ(2, translate()->getKeyFramesCount(ViewIdx(0), 0));
}
