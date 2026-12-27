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
#include <string>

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
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetConstant.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExport.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetReadPins.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShape.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShapeTarget.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Nodes/Transform/Transform.h"
#include "Engine/Project.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoLayer.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"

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
        KnobInt* const count = dynamic_cast<KnobInt*>(source->getKnobByName(kCurveNetConstantParamRowCount).get());
        ASSERT_TRUE(count != nullptr);
        count->setValue((int)rows.size());
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const std::string row = "row" + std::to_string(i + 1);
            KnobString* const name = dynamic_cast<KnobString*>(source->getKnobByName(row + "Name").get());
            KnobDouble* const value = dynamic_cast<KnobDouble*>(source->getKnobByName(row + "Value").get());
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
    setRows({ { "Blob_p0_x", 4. }, { "Blob_p0_y", 6. }, { "Blob_f0_x", 7. } });
    text(exporter, kCurveNetExportParamTargets)->setValue("Mask.Blob.points Mask.Blob.featherPoints.p0_x");

    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == std::make_pair(4., 6.); }));
    pumpPosted();
    EXPECT_EQ(std::make_pair(4., 6.), pointAt(square, 0, 10.));
    EXPECT_EQ(7., pointAt(square, 0, 3., true).first);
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

TEST_F(CurveNetExportTest, OffRestoresKeys)
{
    NodePtr roto;
    const BezierPtr square = createSquare(&roto);
    ASSERT_TRUE(bool(square));
    const std::pair<double, double> first = pointAt(square, 0, 1.);
    const std::pair<double, double> last = pointAt(square, 0, 10.);
    const U64 hash = square->getContentHash();
    match(exporter)->setValue((int)CurveNetExportMatch::InOrder);
    text(exporter, kCurveNetExportParamTargets)->setValue("Mask.Blob.points.p0_x Mask.Blob.points.p0_y");
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 10.) == std::make_pair(4., 6.); }));
    EXPECT_NE(hash, square->getContentHash());

    active(exporter)->setValue(false);
    EXPECT_FALSE(bool(exporterOf(square, 0, 0)));
    EXPECT_FALSE(square->hasPointOverrides());
    EXPECT_EQ(first, pointAt(square, 0, 1.));
    EXPECT_EQ(last, pointAt(square, 0, 10.));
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
