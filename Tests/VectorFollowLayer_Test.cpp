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
#include <chrono>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExport.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKeyed.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Project.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoCurveInteract.h"
#include "Engine/RotoKeyframeReduce.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoPoint.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/RotoUndoCommand.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Engine/VectorFollowLayer.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
class FollowStepRecorder
    : public UndoRecorderI {
public:
    virtual void openStep(const std::string& /*text*/) OVERRIDE FINAL
    {
        if (depth++ == 0) {
            ++serial;
        }
    }

    virtual void closeStep() OVERRIDE FINAL
    {
        if (depth > 0) {
            --depth;
        }
    }

    virtual bool isCapturing() const OVERRIDE FINAL
    {
        return depth > 0;
    }

    virtual std::uint64_t getCaptureSerial() const OVERRIDE FINAL
    {
        return serial;
    }

    virtual void record(const UndoCommandPtr& command,
                        const UndoTouched& /*touched*/) OVERRIDE FINAL
    {
        commands.push_back(command);
    }

    int depth = 0;
    std::uint64_t serial = 0;
    std::vector<UndoCommandPtr> commands;
};
} // namespace

class VectorFollowLayerTest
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
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->setUndoRecorder(UndoRecorderPtr());
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId,
                   const std::string& name)
    {
        CreateNodeArgs args(pluginId, getApp()->getProject());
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

    // A Roto node named Mask holding a square, keyed at frames 1 and 10.
    BezierPtr createSquare(const std::string& name,
                           NodePtr* roto)
    {
        if (!*roto) {
            *roto = create(PLUGINID_NATRON_ROTO, "Mask");
        }
        EXPECT_TRUE(bool(*roto));
        if (!*roto || !(*roto)->getCurveContext()) {
            return BezierPtr();
        }
        const BezierPtr square = (*roto)->getCurveContext()->makeSquare(10., 30., 12., 1.);
        EXPECT_TRUE(bool(square));
        if (square) {
            EXPECT_TRUE(square->setScriptName(name));
            square->setKeyframe(10.);
            square->movePointByIndex(0, 10., 5., -4.);
        }

        return square;
    }

    RotoStrokeItemPtr createStroke(NodePtr* paint)
    {
        *paint = create(PLUGINID_NATRON_ROTOPAINT, "Paint");
        EXPECT_TRUE(bool(*paint));
        const RotoContextPtr context = *paint ? (*paint)->getRotoContext() : RotoContextPtr();
        if (!context || context->getLayers().empty()) {
            ADD_FAILURE() << "RotoPaint has no layer";

            return RotoStrokeItemPtr();
        }
        RotoStrokeItemPtr stroke(new RotoStrokeItem(eRotoStrokeTypeSolid, context, "Stroke", RotoLayerPtr()));
        stroke->createNodes();
        context->addItem(context->getLayers().front(), 0, stroke, RotoItem::eSelectionReasonOther);
        for (int i = 0; i < 12; ++i) {
            stroke->appendPoint(i == 0, RotoPoint(4. + i, 4. + 2. * i, 0.5, 1. + 0.1 * i));
        }
        stroke->setStrokeFinished();

        return stroke;
    }

    static std::pair<double, double> pointAt(const BezierPtr& shape,
                                             int index,
                                             double time)
    {
        const BezierCPPtr point = shape->getControlPointAtIndex(index);
        std::pair<double, double> position(0., 0.);
        EXPECT_TRUE(bool(point));
        if (point) {
            point->getPositionAtTime(false, time, ViewIdx(0), &position.first, &position.second);
        }

        return position;
    }

    static KnobDouble* knobOf(const RotoDrawableItemPtr& item,
                              const std::string& name)
    {
        return dynamic_cast<KnobDouble*>(item->getKnobByName(name).get());
    }

    std::shared_ptr<FollowStepRecorder> record()
    {
        const std::shared_ptr<FollowStepRecorder> recorder = std::make_shared<FollowStepRecorder>();
        getApp()->setUndoRecorder(recorder);

        return recorder;
    }

    void undoAll(const std::shared_ptr<FollowStepRecorder>& recorder)
    {
        UndoReplayGuard replaying(getApp());
        for (std::vector<UndoCommandPtr>::reverse_iterator it = recorder->commands.rbegin(); it != recorder->commands.rend(); ++it) {
            (*it)->undo();
        }
    }

    void redoAll(const std::shared_ptr<FollowStepRecorder>& recorder)
    {
        UndoReplayGuard replaying(getApp());
        for (std::vector<UndoCommandPtr>::iterator it = recorder->commands.begin(); it != recorder->commands.end(); ++it) {
            (*it)->redo();
        }
    }

    static CurveNetKeyed::CurveKeys bezierKeys()
    {
        CurveNetKeyed::CurveKeys keys;
        keys.push_back(std::make_pair(VectorFollowLayer::pointCurveName("Blob", 0, false, 0), std::vector<CurveNetKeyed::Key> { { 1., 4. }, { 10., 4. } }));
        keys.push_back(std::make_pair(VectorFollowLayer::translateCurveName(0), std::vector<CurveNetKeyed::Key> { { 1., 2. } }));

        return keys;
    }
};

TEST_F(VectorFollowLayerTest, CurveNamesMatchShapeCurves)
{
    EXPECT_EQ("Blob_p3_x", VectorFollowLayer::pointCurveName("Blob", 3, false, 0));
    EXPECT_EQ("Blob_f0_y", VectorFollowLayer::pointCurveName("Blob", 0, true, 1));
    EXPECT_EQ("translate_y", VectorFollowLayer::translateCurveName(1));
    EXPECT_EQ("extraMatrix_8", VectorFollowLayer::matrixCurveName(8));
}

TEST_F(VectorFollowLayerTest, BezierEvaluatesAsOwnKeysPlusLayer)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    const std::pair<double, double> own3 = pointAt(square, 0, 3.);
    const std::pair<double, double> own10 = pointAt(square, 0, 10.);
    const std::pair<double, double> second3 = pointAt(square, 1, 3.);
    KnobDouble* const translate = knobOf(square, "translate");
    ASSERT_TRUE(translate != nullptr);
    EXPECT_FALSE(bool(VectorFollowLayer::networkOf(roto)));
    EXPECT_FALSE(bool(VectorFollowLayer::layerOf(square)));

    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, bezierKeys(), &error)) << error;
    const NodePtr network = VectorFollowLayer::networkOf(roto);
    ASSERT_TRUE(bool(network));
    EXPECT_EQ(roto->getGroup(), network->getGroup());
    const NodePtr layer = VectorFollowLayer::layerOf(square);
    ASSERT_TRUE(bool(layer));
    EXPECT_EQ(PLUGINID_CURVE_KEYED, layer->getPluginID());

    const std::pair<double, double> moved3(own3.first + 4., own3.second);
    ASSERT_TRUE(pumpUntil([&]() { return (pointAt(square, 0, 3.) == moved3) && (translate->getValueAtTime(3., 0) == 2.); }));
    pumpPosted();
    EXPECT_EQ(std::make_pair(own10.first + 4., own10.second), pointAt(square, 0, 10.));
    EXPECT_EQ(second3, pointAt(square, 1, 3.));
    EXPECT_EQ(2, square->getKeyframesCount());

    const VectorFollowLayerOffsets offsets = VectorFollowLayer::offsetsAt(square, 3.);
    ASSERT_EQ((std::size_t)square->getControlPointsCount(), offsets.points.size());
    EXPECT_EQ(4., offsets.points[0].first);
    EXPECT_EQ(0., offsets.points[0].second);
    EXPECT_EQ(0., offsets.points[1].first);
    EXPECT_EQ(2., offsets.translateX);
    EXPECT_EQ(0., offsets.translateY);
    EXPECT_FALSE(offsets.hasMatrix);
}

TEST_F(VectorFollowLayerTest, OneNetworkPerHost)
{
    NodePtr roto;
    const BezierPtr first = createSquare("Blob", &roto);
    const BezierPtr second = createSquare("Other", &roto);
    ASSERT_TRUE(first && second);
    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(first, bezierKeys(), &error)) << error;
    CurveNetKeyed::CurveKeys keys;
    keys.push_back(std::make_pair(VectorFollowLayer::translateCurveName(1), std::vector<CurveNetKeyed::Key> { { 1., 3. } }));
    ASSERT_TRUE(VectorFollowLayer::setKeys(second, keys, &error)) << error;

    int networks = 0;
    for (const NodePtr& node : getApp()->getProject()->getNodes()) {
        if (node && node->isActivated() && (node->getPluginID() == PLUGINID_NATRON_CURVENETWORK)) {
            ++networks;
        }
    }
    EXPECT_EQ(1, networks);
    const NodePtr firstLayer = VectorFollowLayer::layerOf(first);
    const NodePtr secondLayer = VectorFollowLayer::layerOf(second);
    ASSERT_TRUE(firstLayer && secondLayer);
    EXPECT_NE(firstLayer, secondLayer);
    EXPECT_EQ(firstLayer->getGroup(), secondLayer->getGroup());

    KnobDouble* const translate = knobOf(second, "translate");
    ASSERT_TRUE(translate != nullptr);
    ASSERT_TRUE(pumpUntil([&]() { return translate->getValueAtTime(3., 1) == 3.; }));
    EXPECT_EQ(3., VectorFollowLayer::offsetsAt(second, 3.).translateY);
}

namespace {
// The Keyed Curves node of a layer and the Exports it feeds.
NodesList
layerNodes(const NodePtr& keyed)
{
    NodesList nodes;
    NodeGroup* const network = keyed ? dynamic_cast<NodeGroup*>(keyed->getGroup().get()) : nullptr;
    if (!network) {
        return nodes;
    }
    nodes.push_back(keyed);
    for (const NodePtr& node : network->getNodes()) {
        if (node && (node != keyed) && (node->getInput(0) == keyed)) {
            nodes.push_back(node);
        }
    }

    return nodes;
}

int
activeNetworks(const AppInstancePtr& app)
{
    int networks = 0;
    for (const NodePtr& node : app->getProject()->getNodes()) {
        if (node && node->isActivated() && (node->getPluginID() == PLUGINID_NATRON_CURVENETWORK)) {
            ++networks;
        }
    }

    return networks;
}
} // namespace

TEST_F(VectorFollowLayerTest, DeletingAShapeRemovesItsLayer)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    const std::pair<double, double> own3 = pointAt(square, 0, 3.);
    const std::pair<double, double> moved3(own3.first + 4., own3.second);
    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, bezierKeys(), &error)) << error;
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == moved3; }));
    const NodePtr network = VectorFollowLayer::networkOf(roto);
    const NodePtr keyed = VectorFollowLayer::layerOf(square);
    ASSERT_TRUE(network && keyed);
    const NodesList nodes = layerNodes(keyed);
    ASSERT_EQ(3u, nodes.size());

    const RotoCurveInteractPtr interact = RotoCurveInteract::create(roto->getEffectInstance().get());
    ASSERT_TRUE(bool(interact));
    RemoveCurveUndoCommand command(interact, std::list<RotoDrawableItemPtr>(1, square));
    command.redo();
    for (const NodePtr& node : nodes) {
        EXPECT_FALSE(node->isActivated()) << node->getScriptName();
    }
    EXPECT_TRUE(network->isActivated());
    EXPECT_FALSE(bool(VectorFollowLayer::layerOf(square)));

    command.undo();
    for (const NodePtr& node : nodes) {
        EXPECT_TRUE(node->isActivated()) << node->getScriptName();
    }
    EXPECT_EQ(keyed, VectorFollowLayer::layerOf(square));
    EXPECT_EQ(network, VectorFollowLayer::networkOf(roto));
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == moved3; }));
    EXPECT_EQ(4., VectorFollowLayer::offsetsAt(square, 3.).points[0].first);

    command.redo();
    for (const NodePtr& node : nodes) {
        EXPECT_FALSE(node->isActivated()) << node->getScriptName();
    }
}

TEST_F(VectorFollowLayerTest, SameNamedShapeAfterDeleteGetsAFreshLayer)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, bezierKeys(), &error)) << error;
    const NodePtr network = VectorFollowLayer::networkOf(roto);
    const NodePtr keyed = VectorFollowLayer::layerOf(square);
    ASSERT_TRUE(network && keyed);
    const NodesList nodes = layerNodes(keyed);

    const RotoCurveInteractPtr interact = RotoCurveInteract::create(roto->getEffectInstance().get());
    ASSERT_TRUE(bool(interact));
    std::shared_ptr<RemoveCurveUndoCommand> command = std::make_shared<RemoveCurveUndoCommand>(interact, std::list<RotoDrawableItemPtr>(1, square));
    command->redo();
    command.reset();

    const BezierPtr fresh = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(fresh));
    ASSERT_EQ(std::string("Blob"), fresh->getScriptName());
    const std::pair<double, double> own3 = pointAt(fresh, 0, 3.);
    EXPECT_FALSE(bool(VectorFollowLayer::layerOf(fresh)));
    EXPECT_FALSE(VectorFollowLayer::hasCurves(fresh));
    pumpPosted();
    EXPECT_EQ(own3, pointAt(fresh, 0, 3.));
    EXPECT_EQ(0., VectorFollowLayer::offsetsAt(fresh, 3.).points[0].first);

    ASSERT_TRUE(VectorFollowLayer::setKeys(fresh, bezierKeys(), &error)) << error;
    const NodePtr freshKeyed = VectorFollowLayer::layerOf(fresh);
    ASSERT_TRUE(bool(freshKeyed));
    for (const NodePtr& node : layerNodes(freshKeyed)) {
        EXPECT_TRUE(std::find(nodes.begin(), nodes.end(), node) == nodes.end()) << node->getScriptName();
    }
    EXPECT_EQ(network, VectorFollowLayer::networkOf(roto));
    EXPECT_EQ(1, activeNetworks(getApp()));
    const std::pair<double, double> moved3(own3.first + 4., own3.second);
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(fresh, 0, 3.) == moved3; }));
    pumpPosted();
    EXPECT_EQ(moved3, pointAt(fresh, 0, 3.));
}

TEST_F(VectorFollowLayerTest, StrokeTranslateFollowsLayer)
{
    NodePtr paint;
    const RotoStrokeItemPtr stroke = createStroke(&paint);
    ASSERT_TRUE(bool(stroke));
    KnobDouble* const translate = knobOf(stroke, "translate");
    ASSERT_TRUE(translate != nullptr);
    translate->setValue(1., ViewSpec::all(), 1);

    std::string error;
    CurveNetKeyed::CurveKeys points;
    points.push_back(std::make_pair(VectorFollowLayer::pointCurveName("Stroke", 0, false, 0), std::vector<CurveNetKeyed::Key> { { 1., 1. } }));
    EXPECT_FALSE(VectorFollowLayer::setKeys(stroke, points, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(bool(VectorFollowLayer::networkOf(paint)));

    CurveNetKeyed::CurveKeys keys;
    keys.push_back(std::make_pair(VectorFollowLayer::translateCurveName(1), std::vector<CurveNetKeyed::Key> { { 1., 5. }, { 10., 5. } }));
    error.clear();
    ASSERT_TRUE(VectorFollowLayer::setKeys(stroke, keys, &error)) << error;
    ASSERT_TRUE(bool(VectorFollowLayer::networkOf(paint)));
    ASSERT_TRUE(bool(VectorFollowLayer::layerOf(stroke)));
    ASSERT_TRUE(pumpUntil([&]() { return translate->getValueAtTime(3., 1) == 6.; }));

    const VectorFollowLayerOffsets offsets = VectorFollowLayer::offsetsAt(stroke, 3.);
    EXPECT_TRUE(offsets.points.empty());
    EXPECT_EQ(5., offsets.translateY);
}

TEST_F(VectorFollowLayerTest, ExtraMatrixReplacesOwn)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    KnobDouble* const matrix = knobOf(square, "extraMatrix");
    ASSERT_TRUE(matrix != nullptr);

    std::string error;
    CurveNetKeyed::CurveKeys keys;
    keys.push_back(std::make_pair(VectorFollowLayer::matrixCurveName(2), std::vector<CurveNetKeyed::Key> { { 1., 7. } }));
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, keys, &error)) << error;

    const VectorFollowLayerOffsets offsets = VectorFollowLayer::offsetsAt(square, 3.);
    EXPECT_TRUE(offsets.hasMatrix);
    EXPECT_EQ(1., offsets.matrix[0]);
    EXPECT_EQ(7., offsets.matrix[2]);
    EXPECT_EQ(1., offsets.matrix[8]);
    ASSERT_TRUE(pumpUntil([&]() { return matrix->getValueAtTime(3., 2) == 7.; }));
    EXPECT_EQ(1., matrix->getValueAtTime(3., 0));
    EXPECT_EQ(0., matrix->getValueAtTime(3., 1));
    EXPECT_EQ(1., matrix->getValueAtTime(3., 4));
}

TEST_F(VectorFollowLayerTest, CreationUndoesCleanly)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    const std::pair<double, double> own3 = pointAt(square, 0, 3.);
    const std::pair<double, double> moved3(own3.first + 4., own3.second);

    const std::shared_ptr<FollowStepRecorder> recorder = record();
    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, bezierKeys(), &error)) << error;
    EXPECT_EQ(0, recorder->depth);
    EXPECT_FALSE(recorder->commands.empty());
    getApp()->setUndoRecorder(UndoRecorderPtr());
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == moved3; }));
    const NodePtr network = VectorFollowLayer::networkOf(roto);
    ASSERT_TRUE(bool(network));

    undoAll(recorder);
    EXPECT_FALSE(network->isActivated());
    EXPECT_FALSE(bool(VectorFollowLayer::networkOf(roto)));
    EXPECT_FALSE(bool(VectorFollowLayer::layerOf(square)));
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == own3; }));
    pumpPosted();
    EXPECT_EQ(own3, pointAt(square, 0, 3.));
    EXPECT_EQ(0., VectorFollowLayer::offsetsAt(square, 3.).points[0].first);

    redoAll(recorder);
    EXPECT_TRUE(network->isActivated());
    EXPECT_EQ(network, VectorFollowLayer::networkOf(roto));
    ASSERT_TRUE(bool(VectorFollowLayer::layerOf(square)));
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == moved3; }));
}

namespace {

struct ComposedPoint {
    double x = 0.;
    double y = 0.;
    double leftX = 0.;
    double leftY = 0.;
    double rightX = 0.;
    double rightY = 0.;
};

std::vector<ComposedPoint>
composedPointsAt(const BezierPtr& shape,
                 double time)
{
    std::vector<ComposedPoint> points;
    for (int feather = 0; feather < 2; ++feather) {
        for (int i = 0; i < shape->getControlPointsCount(); ++i) {
            const BezierCPPtr cp = feather ? shape->getFeatherPointAtIndex(i) : shape->getControlPointAtIndex(i);
            if (!cp) {
                continue;
            }
            ComposedPoint point;
            cp->getPositionAtTime(false, time, ViewIdx(0), &point.x, &point.y);
            cp->getLeftBezierPointAtTime(false, time, ViewIdx(0), &point.leftX, &point.leftY, false);
            cp->getRightBezierPointAtTime(false, time, ViewIdx(0), &point.rightX, &point.rightY, false);
            points.push_back(point);
        }
    }

    return points;
}

bool
samePoints(const std::vector<ComposedPoint>& a,
           const std::vector<ComposedPoint>& b)
{
    const double tolerance = 1e-9;
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        const double deltas[] = { a[i].x - b[i].x, a[i].y - b[i].y, a[i].leftX - b[i].leftX,
                                  a[i].leftY - b[i].leftY, a[i].rightX - b[i].rightX, a[i].rightY - b[i].rightY };
        for (double delta : deltas) {
            if ((delta > tolerance) || (delta < -tolerance)) {
                return false;
            }
        }
    }

    return true;
}

} // namespace

TEST_F(VectorFollowLayerTest, ClearRestoresOwnKeys)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    KnobDouble* const translate = knobOf(square, "translate");
    ASSERT_TRUE(translate != nullptr);
    const std::vector<ComposedPoint> own3 = composedPointsAt(square, 3.);
    const std::pair<double, double> moved3(pointAt(square, 0, 3.).first + 4., pointAt(square, 0, 3.).second);
    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, bezierKeys(), &error)) << error;
    ASSERT_TRUE(pumpUntil([&]() { return (pointAt(square, 0, 3.) == moved3) && (translate->getValueAtTime(3., 0) == 2.); }));
    EXPECT_TRUE(VectorFollowLayer::hasCurves(square));
    EXPECT_TRUE(VectorFollowLayer::isEnabled(square));

    const RotoCurveContextPtr context = roto->getCurveContext();
    UndoCommandPtr undo;
    EXPECT_TRUE(VectorFollowLayer::clearLayers(context, { square }, &undo).size() == 1);
    ASSERT_TRUE(bool(undo));
    EXPECT_FALSE(VectorFollowLayer::hasCurves(square));
    EXPECT_FALSE(VectorFollowLayer::isEnabled(square));
    EXPECT_TRUE(bool(VectorFollowLayer::layerOf(square)));
    ASSERT_TRUE(pumpUntil([&]() { return samePoints(own3, composedPointsAt(square, 3.)) && (translate->getValueAtTime(3., 0) == 0.); }));
    EXPECT_EQ(2, square->getKeyframesCount());

    UndoCommandPtr again;
    EXPECT_TRUE(VectorFollowLayer::clearLayers(context, { square }, &again).empty());
    EXPECT_FALSE(bool(again));

    undo->undo();
    EXPECT_TRUE(VectorFollowLayer::hasCurves(square));
    EXPECT_TRUE(VectorFollowLayer::isEnabled(square));
    ASSERT_TRUE(pumpUntil([&]() { return (pointAt(square, 0, 3.) == moved3) && (translate->getValueAtTime(3., 0) == 2.); }));

    undo->redo();
    EXPECT_FALSE(VectorFollowLayer::hasCurves(square));
    ASSERT_TRUE(pumpUntil([&]() { return samePoints(own3, composedPointsAt(square, 3.)) && (translate->getValueAtTime(3., 0) == 0.); }));
}

TEST_F(VectorFollowLayerTest, BakeKeepsComposedPathAtKeyedFrames)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    KnobDouble* const translate = knobOf(square, "translate");
    KnobDouble* const matrix = knobOf(square, "extraMatrix");
    ASSERT_TRUE(translate && matrix);
    const std::vector<ComposedPoint> own5 = composedPointsAt(square, 5.);

    CurveNetKeyed::CurveKeys keys = bezierKeys();
    keys.push_back(std::make_pair(VectorFollowLayer::pointCurveName("Blob", 0, false, 1), std::vector<CurveNetKeyed::Key> { { 5., 3. } }));
    keys.push_back(std::make_pair(VectorFollowLayer::pointCurveName("Blob", 1, true, 0), std::vector<CurveNetKeyed::Key> { { 1., -2. }, { 5., 1. } }));
    keys.push_back(std::make_pair(VectorFollowLayer::matrixCurveName(2), std::vector<CurveNetKeyed::Key> { { 1., 7. }, { 10., 9. } }));
    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, keys, &error)) << error;
    ASSERT_TRUE(pumpUntil([&]() {
        return !samePoints(own5, composedPointsAt(square, 5.)) && (translate->getValueAtTime(5., 0) == 2.) && (matrix->getValueAtTime(10., 2) == 9.);
    }));
    pumpPosted();
    const double frames[] = { 1., 5., 10. };
    std::vector<std::vector<ComposedPoint>> composed;
    for (double frame : frames) {
        composed.push_back(composedPointsAt(square, frame));
    }

    UndoCommandPtr undo;
    EXPECT_TRUE(VectorFollowLayer::bakeLayers(roto->getCurveContext(), { square }, &undo).size() == 1);
    ASSERT_TRUE(bool(undo));
    EXPECT_FALSE(VectorFollowLayer::hasCurves(square));
    const auto baked = [&]() {
        for (std::size_t i = 0; i < composed.size(); ++i) {
            if (!samePoints(composed[i], composedPointsAt(square, frames[i]))) {
                return false;
            }
        }

        return (translate->getValueAtTime(5., 0) == 2.) && (matrix->getValueAtTime(1., 2) == 7.) && (matrix->getValueAtTime(10., 2) == 9.);
    };
    ASSERT_TRUE(pumpUntil(baked));
    pumpPosted();
    EXPECT_TRUE(baked());
    EXPECT_EQ(3, square->getKeyframesCount());
    EXPECT_TRUE(translate->isAnimated(0));
    EXPECT_TRUE(matrix->isAnimated(2));
    EXPECT_EQ(0., VectorFollowLayer::offsetsAt(square, 5.).translateX);

    undo->undo();
    EXPECT_TRUE(VectorFollowLayer::hasCurves(square));
    EXPECT_EQ(2, square->getKeyframesCount());
    EXPECT_FALSE(translate->isAnimated(0));
    EXPECT_FALSE(matrix->isAnimated(2));
    ASSERT_TRUE(pumpUntil([&]() { return samePoints(composed[1], composedPointsAt(square, 5.)); }));

    undo->redo();
    EXPECT_FALSE(VectorFollowLayer::hasCurves(square));
    EXPECT_EQ(3, square->getKeyframesCount());
    ASSERT_TRUE(pumpUntil(baked));
}

TEST_F(VectorFollowLayerTest, BakeKeysStrokeTranslate)
{
    NodePtr paint;
    const RotoStrokeItemPtr stroke = createStroke(&paint);
    ASSERT_TRUE(bool(stroke));
    KnobDouble* const translate = knobOf(stroke, "translate");
    ASSERT_TRUE(translate != nullptr);
    translate->setValue(1., ViewSpec::all(), 1);
    CurveNetKeyed::CurveKeys keys;
    keys.push_back(std::make_pair(VectorFollowLayer::translateCurveName(1), std::vector<CurveNetKeyed::Key> { { 1., 5. }, { 10., 8. } }));
    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(stroke, keys, &error)) << error;
    ASSERT_TRUE(pumpUntil([&]() { return translate->getValueAtTime(10., 1) == 9.; }));

    UndoCommandPtr undo;
    EXPECT_TRUE(VectorFollowLayer::bakeLayers(paint->getCurveContext(), { stroke }, &undo).size() == 1);
    ASSERT_TRUE(bool(undo));
    ASSERT_TRUE(pumpUntil([&]() { return (translate->getValueAtTime(1., 1) == 6.) && (translate->getValueAtTime(10., 1) == 9.); }));
    pumpPosted();
    EXPECT_EQ(6., translate->getValueAtTime(1., 1));
    EXPECT_EQ(9., translate->getValueAtTime(10., 1));

    undo->undo();
    EXPECT_FALSE(translate->isAnimated(1));
    ASSERT_TRUE(pumpUntil([&]() { return translate->getValueAtTime(10., 1) == 9.; }));
}

TEST_F(VectorFollowLayerTest, EnableTogglesTheLayer)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    const std::pair<double, double> own3 = pointAt(square, 0, 3.);
    const std::pair<double, double> moved3(own3.first + 4., own3.second);
    const RotoCurveContextPtr context = roto->getCurveContext();
    UndoCommandPtr none;
    EXPECT_TRUE(VectorFollowLayer::setLayersEnabled(context, { square }, false, &none).empty());
    EXPECT_FALSE(bool(none));

    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, bezierKeys(), &error)) << error;
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == moved3; }));

    UndoCommandPtr undo;
    EXPECT_TRUE(VectorFollowLayer::setLayersEnabled(context, { square }, false, &undo).size() == 1);
    ASSERT_TRUE(bool(undo));
    EXPECT_FALSE(VectorFollowLayer::isEnabled(square));
    EXPECT_TRUE(VectorFollowLayer::hasCurves(square));
    EXPECT_EQ(4., VectorFollowLayer::offsetsAt(square, 3.).points[0].first);
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == own3; }));
    EXPECT_TRUE(VectorFollowLayer::setLayersEnabled(context, { square }, false, &none).empty());

    undo->undo();
    EXPECT_TRUE(VectorFollowLayer::isEnabled(square));
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == moved3; }));
    undo->redo();
    EXPECT_FALSE(VectorFollowLayer::isEnabled(square));
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == own3; }));

    ASSERT_TRUE(VectorFollowLayer::setKeys(square, bezierKeys(), &error)) << error;
    EXPECT_TRUE(VectorFollowLayer::isEnabled(square));
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 3.) == moved3; }));
}

namespace {

int
layerKeyCount(const RotoDrawableItemPtr& item,
              const std::string& name)
{
    for (const VectorFollowLayerCurve& curve : VectorFollowLayer::curvesOf(item)) {
        if (curve.name == name) {
            return curve.knob->getCurve(ViewIdx(0), 0)->getKeyFramesCount();
        }
    }

    return 0;
}

} // namespace

TEST_F(VectorFollowLayerTest, ReduceOnTheLayerKeepsOwnKeys)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    const std::string name = VectorFollowLayer::pointCurveName("Blob", 0, false, 0);
    std::vector<CurveNetKeyed::Key> ramp;
    for (int frame = 1; frame <= 10; ++frame) {
        ramp.push_back({ double(frame), 0.5 * (frame - 1) + ((frame == 6) ? 0.004 : 0.) });
    }
    CurveNetKeyed::CurveKeys keys;
    keys.push_back(std::make_pair(name, ramp));
    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, keys, &error)) << error;
    const std::pair<double, double> own10 = pointAt(square, 0, 10.);
    const std::pair<double, double> moved10(own10.first + 4.5, own10.second);
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 10.) == moved10; }));
    pumpPosted();
    std::vector<std::vector<ComposedPoint>> before;
    for (int frame = 1; frame <= 10; ++frame) {
        before.push_back(composedPointsAt(square, frame));
    }

    const double tolerance = 0.01;
    UndoCommandPtr undo;
    const std::vector<RotoReducedItem> reduced = reduceRotoKeyframes(roto->getCurveContext(), { square }, 1, 10, tolerance, RotoReduceTarget::eFollowLayer, &undo);
    ASSERT_EQ(1u, reduced.size());
    ASSERT_TRUE(bool(undo));
    EXPECT_FALSE(reduced.front().removed.empty());
    EXPECT_LT(layerKeyCount(square, name), 10);
    EXPECT_GE(layerKeyCount(square, name), 2);
    EXPECT_EQ(2, square->getKeyframesCount());
    EXPECT_TRUE(VectorFollowLayer::hasCurves(square));
    pumpPosted();
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 0, 10.) == moved10; }));
    for (int frame = 1; frame <= 10; ++frame) {
        const std::vector<ComposedPoint> after = composedPointsAt(square, frame);
        ASSERT_EQ(before[frame - 1].size(), after.size());
        for (std::size_t i = 0; i < after.size(); ++i) {
            EXPECT_NEAR(before[frame - 1][i].x, after[i].x, tolerance + 1e-9) << "frame " << frame << " point " << i;
            EXPECT_NEAR(before[frame - 1][i].y, after[i].y, tolerance + 1e-9) << "frame " << frame << " point " << i;
        }
    }

    undo->undo();
    EXPECT_EQ(10, layerKeyCount(square, name));
    EXPECT_EQ(2, square->getKeyframesCount());
    ASSERT_TRUE(pumpUntil([&]() { return samePoints(before[5], composedPointsAt(square, 6.)); }));
}

TEST_F(VectorFollowLayerTest, ReduceOnTheLayerFallsBackToOwnKeys)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    square->setKeyframe(5.);
    ASSERT_EQ(3, square->getKeyframesCount());

    UndoCommandPtr undo;
    const std::vector<RotoReducedItem> reduced = reduceRotoKeyframes(roto->getCurveContext(), { square }, 1, 10, 0.5, RotoReduceTarget::eFollowLayer, &undo);
    ASSERT_EQ(1u, reduced.size());
    EXPECT_EQ(std::set<int>({ 5 }), reduced.front().removed);
    EXPECT_EQ(2, square->getKeyframesCount());
    ASSERT_TRUE(bool(undo));
    undo->undo();
    EXPECT_EQ(3, square->getKeyframesCount());
}

TEST_F(VectorFollowLayerTest, LayerKnobsAreRegistered)
{
    const NodePtr roto = create(PLUGINID_NATRON_ROTO, "Mask");
    ASSERT_TRUE(bool(roto));
    const EffectInstancePtr effect = roto->getEffectInstance();
    const std::pair<const char*, const char*> buttons[] = {
        { "followLayerEnabled", "Follow Layer Enabled" },
        { "clearFollowLayer", "Clear Follow Layer" },
        { "bakeFollowLayer", "Bake Follow Layer" },
    };
    for (const std::pair<const char*, const char*>& expected : buttons) {
        const KnobButtonPtr button = std::dynamic_pointer_cast<KnobButton>(effect->getKnobByName(expected.first));
        ASSERT_TRUE(bool(button)) << expected.first;
        EXPECT_EQ(std::string(expected.second), button->getLabel());
        EXPECT_FALSE(button->getIconLabel().empty()) << expected.first;
        EXPECT_FALSE(button->getIsPersistent()) << expected.first;
        EXPECT_FALSE(button->isEnabled(0)) << expected.first;
    }
    const KnobButtonPtr enabled = std::dynamic_pointer_cast<KnobButton>(effect->getKnobByName("followLayerEnabled"));
    ASSERT_TRUE(bool(enabled));
    EXPECT_TRUE(enabled->getIsCheckable());

    const KnobChoicePtr target = std::dynamic_pointer_cast<KnobChoice>(effect->getKnobByName("reduceTarget"));
    ASSERT_TRUE(bool(target));
    EXPECT_EQ(std::string("Reduce Target"), target->getLabel());
    const std::vector<ChoiceOption> options = target->getEntries_mt_safe();
    ASSERT_EQ(2u, options.size());
    EXPECT_EQ(std::string("shapeKeys"), options[0].id);
    EXPECT_EQ(std::string("followLayer"), options[1].id);
    EXPECT_EQ(1, target->getDefaultValue(0));
}

namespace {
CurveNetKeyed::CurveKeys
laterPointKeys()
{
    CurveNetKeyed::CurveKeys keys;
    for (int i = 1; i < 4; ++i) {
        keys.push_back(std::make_pair(VectorFollowLayer::pointCurveName("Blob", i, false, 0), std::vector<CurveNetKeyed::Key> { { 1., (double)i }, { 10., (double)i } }));
    }
    keys.push_back(std::make_pair(VectorFollowLayer::pointCurveName("Blob", 3, true, 1), std::vector<CurveNetKeyed::Key> { { 1., 7. } }));

    return keys;
}

std::vector<double>
offsetsX(const BezierPtr& shape,
         double time)
{
    std::vector<double> ret;
    const VectorFollowLayerOffsets offsets = VectorFollowLayer::offsetsAt(shape, time);
    for (const std::pair<double, double>& point : offsets.points) {
        ret.push_back(point.first);
    }

    return ret;
}

std::vector<double>
featherOffsetsY(const BezierPtr& shape,
                double time)
{
    std::vector<double> ret;
    const VectorFollowLayerOffsets offsets = VectorFollowLayer::offsetsAt(shape, time);
    for (const std::pair<double, double>& point : offsets.feathers) {
        ret.push_back(point.second);
    }

    return ret;
}
} // namespace

TEST_F(VectorFollowLayerTest, RemovingAPointMovesTheLaterPointsCurves)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    ASSERT_EQ(4, square->getControlPointsCount());
    const std::pair<double, double> own2 = pointAt(square, 2, 3.);
    const std::pair<double, double> own3 = pointAt(square, 3, 3.);
    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, laterPointKeys(), &error)) << error;
    ASSERT_TRUE(pumpUntil([&]() { return pointAt(square, 3, 3.) == std::make_pair(own3.first + 3., own3.second); }));
    const std::vector<double> before = { 0., 1., 2., 3. };
    ASSERT_EQ(before, offsetsX(square, 3.));

    const RotoCurveInteractPtr interact = RotoCurveInteract::create(roto->getEffectInstance().get());
    ASSERT_TRUE(bool(interact));
    RemovePointUndoCommand command(interact, square, square->getControlPointAtIndex(1));
    const std::vector<double> after = { 0., 2., 3. };
    for (int pass = 0; pass < 2; ++pass) {
        command.redo();
        ASSERT_EQ(3, square->getControlPointsCount());
        EXPECT_EQ(after, offsetsX(square, 3.)) << "redo " << pass;
        EXPECT_EQ(std::vector<double>({ 0., 0., 7. }), featherOffsetsY(square, 3.)) << "redo " << pass;
        for (const VectorFollowLayerCurve& curve : VectorFollowLayer::curvesOf(square)) {
            EXPECT_LT(curve.index, 3) << curve.name;
        }
        EXPECT_TRUE(pumpUntil([&]() {
            return (pointAt(square, 1, 3.) == std::make_pair(own2.first + 2., own2.second)) && (pointAt(square, 2, 3.) == std::make_pair(own3.first + 3., own3.second));
        })) << "redo "
            << pass;

        command.undo();
        ASSERT_EQ(4, square->getControlPointsCount());
        EXPECT_EQ(before, offsetsX(square, 3.)) << "undo " << pass;
        EXPECT_EQ(std::vector<double>({ 0., 0., 0., 7. }), featherOffsetsY(square, 3.)) << "undo " << pass;
        EXPECT_TRUE(pumpUntil([&]() {
            return (pointAt(square, 2, 3.) == std::make_pair(own2.first + 2., own2.second)) && (pointAt(square, 3, 3.) == std::make_pair(own3.first + 3., own3.second));
        })) << "undo "
            << pass;
    }
}

TEST_F(VectorFollowLayerTest, AddingAPointMovesTheLaterPointsCurves)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    const std::pair<double, double> own3 = pointAt(square, 3, 3.);
    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, laterPointKeys(), &error)) << error;
    const std::vector<double> before = { 0., 1., 2., 3. };
    ASSERT_EQ(before, offsetsX(square, 3.));

    const RotoCurveInteractPtr interact = RotoCurveInteract::create(roto->getEffectInstance().get());
    ASSERT_TRUE(bool(interact));
    std::shared_ptr<AddPointUndoCommand> command = std::make_shared<AddPointUndoCommand>(interact, square, 1, 0.5);
    const std::vector<double> after = { 0., 1., 0., 2., 3. };
    for (int pass = 0; pass < 2; ++pass) {
        command->redo();
        ASSERT_EQ(5, square->getControlPointsCount());
        EXPECT_EQ(after, offsetsX(square, 3.)) << "redo " << pass;
        EXPECT_EQ(std::vector<double>({ 0., 0., 0., 0., 7. }), featherOffsetsY(square, 3.)) << "redo " << pass;
        EXPECT_TRUE(pumpUntil([&]() { return pointAt(square, 4, 3.) == std::make_pair(own3.first + 3., own3.second); })) << "redo " << pass;

        command->undo();
        ASSERT_EQ(4, square->getControlPointsCount());
        EXPECT_EQ(before, offsetsX(square, 3.)) << "undo " << pass;
        EXPECT_TRUE(pumpUntil([&]() { return pointAt(square, 3, 3.) == std::make_pair(own3.first + 3., own3.second); })) << "undo " << pass;
    }
}

TEST_F(VectorFollowLayerTest, RenamedShapeKeepsItsCurveNames)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    EXPECT_EQ("Blob", VectorFollowLayer::pointCurvePrefix(square));
    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, bezierKeys(), &error)) << error;
    ASSERT_TRUE(square->setScriptName("Disc"));
    pumpPosted();
    ASSERT_TRUE(bool(VectorFollowLayer::layerOf(square)));
    EXPECT_EQ("Blob", VectorFollowLayer::pointCurvePrefix(square));

    CurveNetKeyed::CurveKeys keys;
    keys.push_back(std::make_pair(VectorFollowLayer::pointCurveName(VectorFollowLayer::pointCurvePrefix(square), 0, false, 0), std::vector<CurveNetKeyed::Key> { { 5., 6. } }));
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, keys, &error)) << error;
    int curves = 0;
    for (const VectorFollowLayerCurve& curve : VectorFollowLayer::curvesOf(square)) {
        if ((curve.role == VectorFollowLayerRole::ePoint) && (curve.index == 0) && (curve.component == 0)) {
            ++curves;
        }
    }
    EXPECT_EQ(1, curves);
    EXPECT_EQ(6., VectorFollowLayer::offsetsAt(square, 5.).points[0].first);

    // A shape whose layer holds no point curve yet names them after itself.
    const BezierPtr other = createSquare("Other", &roto);
    ASSERT_TRUE(bool(other));
    EXPECT_EQ("Other", VectorFollowLayer::pointCurvePrefix(other));
}

TEST_F(VectorFollowLayerTest, LayerFoundThroughQualifiedTargets)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    ASSERT_TRUE(bool(square->getParentLayer()));
    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, bezierKeys(), &error)) << error;
    const NodePtr keyed = VectorFollowLayer::layerOf(square);
    ASSERT_TRUE(bool(keyed));

    // The form a rename of an item or layer can leave behind: the item named through its layer.
    const std::string plain = "Mask.Blob.";
    const std::string qualified = "Mask." + square->getParentLayer()->getScriptName() + ".Blob.";
    int rewritten = 0;
    for (const NodePtr& node : layerNodes(keyed)) {
        KnobString* const targets = dynamic_cast<KnobString*>(node->getKnobByName(kCurveNetExportParamTargets).get());
        if (!targets) {
            continue;
        }
        std::string text = targets->getValue();
        for (std::size_t at = text.find(plain); at != std::string::npos; at = text.find(plain, at + qualified.size())) {
            text.replace(at, plain.size(), qualified);
        }
        targets->setValue(text);
        ++rewritten;
    }
    ASSERT_LT(0, rewritten);
    pumpPosted();

    EXPECT_EQ(keyed, VectorFollowLayer::layerOf(square));
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, bezierKeys(), &error)) << error;
    EXPECT_EQ(keyed, VectorFollowLayer::layerOf(square));
    EXPECT_EQ(1, activeNetworks(getApp()));
    NodeGroup* const network = dynamic_cast<NodeGroup*>(keyed->getGroup().get());
    ASSERT_TRUE(network != nullptr);
    int keyedNodes = 0;
    for (const NodePtr& node : network->getNodes()) {
        if (node && node->isActivated() && (node->getPluginID() == PLUGINID_CURVE_KEYED)) {
            ++keyedNodes;
        }
    }
    EXPECT_EQ(1, keyedNodes);
}

TEST_F(VectorFollowLayerTest, DrivenFramesSpanTheLayerKeys)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    EXPECT_FALSE(VectorFollowLayer::drivenFrames(square).driven);

    CurveNetKeyed::CurveKeys keys;
    keys.push_back(std::make_pair(VectorFollowLayer::pointCurveName("Blob", 0, false, 0), std::vector<CurveNetKeyed::Key> { { 3., 4. }, { 7., 4. } }));
    keys.push_back(std::make_pair(VectorFollowLayer::translateCurveName(0), std::vector<CurveNetKeyed::Key> { { 5., 2. } }));
    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, keys, &error)) << error;
    ASSERT_TRUE(pumpUntil([&]() { return VectorFollowLayer::drivenFrames(square).driven; }));
    pumpPosted();
    const VectorFollowDrivenFrames driven = VectorFollowLayer::drivenFrames(square);
    EXPECT_FALSE(driven.unbounded);
    EXPECT_EQ(3., driven.first);
    EXPECT_EQ(7., driven.last);

    const RotoCurveContextPtr context = roto->getCurveContext();
    UndoCommandPtr undo;
    EXPECT_EQ(1u, VectorFollowLayer::clearLayers(context, { square }, &undo).size());
    ASSERT_TRUE(bool(undo));
    ASSERT_TRUE(pumpUntil([&]() { return !VectorFollowLayer::drivenFrames(square).driven; }));

    undo->undo();
    ASSERT_TRUE(pumpUntil([&]() { return VectorFollowLayer::drivenFrames(square).driven; }));
    EXPECT_EQ(3., VectorFollowLayer::drivenFrames(square).first);
    EXPECT_EQ(7., VectorFollowLayer::drivenFrames(square).last);
}

// The Curve Editor plots a shape point's own curve through its keys, and the followed motion apart.
TEST_F(VectorFollowLayerTest, OwnKeysStayOnTheOwnCurveWhileFollowing)
{
    NodePtr roto;
    const BezierPtr square = createSquare("Blob", &roto);
    ASSERT_TRUE(bool(square));
    const BezierCPPtr point = square->getControlPointAtIndex(0);
    ASSERT_TRUE(bool(point));
    std::set<double> ownTimes;
    square->getKeyframeTimes(&ownTimes);
    ASSERT_EQ(2u, ownTimes.size());
    const double key = *ownTimes.rbegin();
    const CurvePtr ownX = point->getXCurve();
    ASSERT_TRUE(bool(ownX));
    const double keyX = ownX->getValueAt(key, false);

    std::string error;
    ASSERT_TRUE(VectorFollowLayer::setKeys(square, bezierKeys(), &error)) << error;
    ASSERT_TRUE(pumpUntil([&]() {
        double x = 0., y = 0.;
        point->getPositionAtTime(false, key, ViewIdx(0), &x, &y);

        return x == keyX + 4.;
    }));
    pumpPosted();
    double ownXAtKey = 0., ownYAtKey = 0.;
    ASSERT_TRUE(point->getUnoverriddenPositionAtTime(true, key, &ownXAtKey, &ownYAtKey));
    EXPECT_EQ(keyX, ownXAtKey);
    std::set<double> followedTimes;
    square->getKeyframeTimes(&followedTimes);
    EXPECT_EQ(ownTimes, followedTimes);

    const RotoCurveContextPtr context = roto->getCurveContext();
    UndoCommandPtr undo;
    EXPECT_EQ(1u, VectorFollowLayer::clearLayers(context, { square }, &undo).size());
    ASSERT_TRUE(pumpUntil([&]() {
        double x = 0., y = 0.;
        point->getPositionAtTime(false, key, ViewIdx(0), &x, &y);

        return x == keyX;
    }));
    std::set<double> clearedTimes;
    square->getKeyframeTimes(&clearedTimes);
    EXPECT_EQ(ownTimes, clearedTimes);
}
