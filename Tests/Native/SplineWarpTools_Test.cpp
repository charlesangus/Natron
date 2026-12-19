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
#include <cmath>
#include <list>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QObject>
#include <QPointF>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "NativeParity.h"
#include "RenderBothWays.h"
#include "Serialization/ProjectBundleTestHelpers.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarp.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpContext.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpCurve.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpInteract.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpPanelHook.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpUndo.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/RectI.h"
#include "Engine/RotoCurveInteract.h"
#include "Engine/RotoCurvePanelHook.h"
#include "Engine/RotoItem.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoUndoCommand.h"
#include "Engine/UndoCommand.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;

SplineWarpContextPtr
contextOf(const NodePtr& node)
{
    return node ? std::dynamic_pointer_cast<SplineWarpContext>(node->getCurveContext()) : SplineWarpContextPtr();
}

SplineWarpInteractPtr
interactOf(const NodePtr& node)
{
    SplineWarp* effect = node ? dynamic_cast<SplineWarp*>(node->getEffectInstance().get()) : 0;

    return effect ? effect->getInteract() : SplineWarpInteractPtr();
}

BezierPtr
makeCurve(const SplineWarpContextPtr& ctx,
          const std::vector<std::pair<double, double>>& points,
          bool closed)
{
    BezierPtr bezier = ctx->makeBezier(points[0].first, points[0].second, kRotoBezierBaseName, kTime, !closed);
    if (!bezier) {
        return bezier;
    }
    for (std::size_t i = 1; i < points.size(); ++i) {
        bezier->addControlPoint(points[i].first, points[i].second, kTime);
    }
    bezier->setCurveFinished(true);

    return bezier;
}

std::vector<std::pair<double, double>>
quadPoints(double x,
           double y,
           double size,
           double dx = 0.,
           double dy = 0.)
{
    std::vector<std::pair<double, double>> points;
    points.push_back(std::make_pair(x + dx, y + dy));
    points.push_back(std::make_pair(x + size + dx, y + dy));
    points.push_back(std::make_pair(x + size * 1.2 + dx, y + size + dy));
    points.push_back(std::make_pair(x - size * 0.1 + dx, y + size * 0.8 + dy));

    return points;
}

BezierPtr
makeQuad(const SplineWarpContextPtr& ctx,
         double x,
         double y,
         double size,
         double dx = 0.,
         double dy = 0.)
{
    return makeCurve(ctx, quadPoints(x, y, size, dx, dy), true);
}

BezierPtr
makeOpenLine(const SplineWarpContextPtr& ctx,
             double x,
             double y)
{
    std::vector<std::pair<double, double>> points;
    points.push_back(std::make_pair(x, y));
    points.push_back(std::make_pair(x + 10., y + 4.));
    points.push_back(std::make_pair(x + 20., y - 2.));

    return makeCurve(ctx, points, false);
}

void
select(const SplineWarpInteractPtr& ui,
       const std::list<BezierPtr>& curves)
{
    std::list<RotoDrawableItemPtr> items(curves.begin(), curves.end());

    ui->setSelection(items, std::list<std::pair<BezierCPPtr, BezierCPPtr>>());
}

void
select(const SplineWarpInteractPtr& ui,
       const BezierPtr& curve)
{
    select(ui, std::list<BezierPtr>(1, curve));
}

QPointF
pointOf(const BezierPtr& curve,
        double u,
        double time = kTime)
{
    const Point p = SplineWarpCurveShape::fromBezier(*curve, time).pointAt(u);

    return QPointF(p.x, p.y);
}

bool
renderRGBA(const NodePtr& node,
           RenderedPlane* plane)
{
    const RectI window(0, 0, kParitySourceWidth, kParitySourceHeight);
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    const bool ok = renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, layers, &planes, &error);
    EXPECT_TRUE(ok) << node->getScriptName() << ": " << error;
    if (!ok || (planes.size() != 1) || (planes[0].channels.size() != 4)) {
        return false;
    }
    *plane = planes[0];

    return true;
}

// The largest and the mean RGB difference over the pixels at least margin away from the window's
// edges.
void
interiorRGBDiff(const RenderedPlane& a,
                const RenderedPlane& b,
                int margin,
                double* largest,
                double* mean)
{
    *largest = 1e9;
    *mean = 1e9;
    EXPECT_EQ(a.pixels.size(), b.pixels.size());
    EXPECT_EQ(std::size_t(4), a.channels.size());
    if ((a.pixels.size() != b.pixels.size()) || (a.channels.size() != 4)) {
        return;
    }
    const int width = a.window.width();
    const int height = a.window.height();
    double sum = 0.;
    int count = 0;
    *largest = 0.;
    for (int y = margin; y < height - margin; ++y) {
        for (int x = margin; x < width - margin; ++x) {
            for (int c = 0; c < 3; ++c) {
                const std::size_t i = ((std::size_t)y * width + x) * 4 + c;
                const double diff = std::abs(a.pixels[i] - b.pixels[i]);
                *largest = std::max(*largest, diff);
                sum += diff;
                ++count;
            }
        }
    }
    *mean = count ? sum / count : 0.;
}

// A quad and a copy of it with one corner moved, so the warp between them is not affine.
SplineWarpLinkPtr
makeBentLink(const SplineWarpContextPtr& ctx,
             BezierPtr* from,
             BezierPtr* to)
{
    *from = makeQuad(ctx, 20., 15., 16.);
    std::vector<std::pair<double, double>> points = quadPoints(20., 15., 16.);
    points[2].first += 4.;
    points[2].second += 3.;
    *to = makeCurve(ctx, points, true);
    if (!*from || !*to) {
        return SplineWarpLinkPtr();
    }

    return ctx->linkWithAlignment(*from, *to, 0., false);
}

double
maxDiff(const RenderedPlane& a,
        const RenderedPlane& b)
{
    EXPECT_EQ(a.pixels.size(), b.pixels.size());
    double diff = 0.;
    const std::size_t n = std::min(a.pixels.size(), b.pixels.size());
    for (std::size_t i = 0; i < n; ++i) {
        diff = std::max(diff, (double)std::abs(a.pixels[i] - b.pixels[i]));
    }

    return diff;
}

void
correspondenceAt(const SplineWarpLinkPtr& link,
                 int index,
                 double time,
                 double* s,
                 double* d)
{
    *s = -1.;
    *d = -1.;
    EXPECT_TRUE(link->getCorrespondence(index, time, s, d)) << index;
}

} // namespace

class SplineWarpToolsTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ProjectPtr project = getApp()->getProject();
        project->reset(false, true);
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kParitySourceWidth, kParitySourceHeight, "splineWarpTools64x48", 1.));
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr makeSource()
    {
        NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
        EXPECT_TRUE(bool(source));
        if (source) {
            setParitySourceOrigin(source, 0, 0);
        }

        return source;
    }

    NodePtr makeSplineWarp(const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_SPLINEWARP), PLUGIN_MAJOR_NATRON_SPLINEWARP);

        EXPECT_TRUE(bool(node));
        if (node && input) {
            connectNodes(input, node, 0, true);
        }

        return node;
    }
};

TEST_F(SplineWarpToolsTest, TheToolbarHoldsTheCurveAndCorrespondenceTools)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpInteractPtr ui = interactOf(node);
    ASSERT_TRUE(bool(ui));
    EXPECT_EQ(eRotoToolSelectAll, ui->getSelectedTool());

    KnobPagePtr toolbar = std::dynamic_pointer_cast<KnobPage>(node->getKnobByName(kRotoUIParamToolbar));
    ASSERT_TRUE(bool(toolbar));
    EXPECT_TRUE(toolbar->getIsToolBar());
    std::vector<KnobIPtr> groups = toolbar->getChildren();
    const char* const groupNames[] = {
        kRotoUIParamSelectionToolButton,
        kRotoUIParamEditPointsToolButton,
        kRotoUIParamBezierEditionToolButton,
        kSplineWarpUIParamCorrespondenceTools,
    };
    ASSERT_EQ(sizeof(groupNames) / sizeof(groupNames[0]), groups.size());
    for (std::size_t i = 0; i < groups.size(); ++i) {
        EXPECT_EQ(std::string(groupNames[i]), groups[i]->getName());
    }

    KnobGroupPtr shapes = std::dynamic_pointer_cast<KnobGroup>(groups[2]);
    ASSERT_TRUE(bool(shapes));
    std::vector<std::string> shapeTools;
    std::vector<KnobIPtr> children = shapes->getChildren();
    for (std::size_t i = 0; i < children.size(); ++i) {
        shapeTools.push_back(children[i]->getName());
    }
    EXPECT_NE(shapeTools.end(), std::find(shapeTools.begin(), shapeTools.end(), std::string(kRotoUIParamOpenBezierToolButtonAction)));
    EXPECT_NE(shapeTools.end(), std::find(shapeTools.begin(), shapeTools.end(), std::string(kRotoUIParamPointToolButtonAction)));

    KnobGroupPtr correspondences = std::dynamic_pointer_cast<KnobGroup>(groups[3]);
    ASSERT_TRUE(bool(correspondences));
    EXPECT_EQ(std::string(kSplineWarpUIParamCorrespondenceToolsLabel), correspondences->getLabel());
    children = correspondences->getChildren();
    ASSERT_EQ(std::size_t(1), children.size());
    EXPECT_EQ(std::string(kSplineWarpUIParamCorrespondenceTool), children[0]->getName());
    EXPECT_EQ(std::string(kSplineWarpUIParamCorrespondenceToolLabel), children[0]->getLabel());

    KnobButtonPtr tool = std::dynamic_pointer_cast<KnobButton>(children[0]);
    ASSERT_TRUE(bool(tool));
    RotoToolEnum mapped = eRotoToolSelectAll;
    EXPECT_TRUE(ui->getToolForAction(tool, &mapped));
    EXPECT_EQ(eRotoToolCorrespondence, mapped);
    RotoRoleEnum role = eRotoRoleSelection;
    EXPECT_TRUE(ui->getRoleForGroup(correspondences, &role));
    EXPECT_EQ(eRotoRoleCorrespondence, role);
}

TEST_F(SplineWarpToolsTest, ThePointToolMakesALinkedPairOfOnePointCurves)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);

    BezierPtr point = ui->makePointCurve(12., 34., kTime);
    ASSERT_TRUE(bool(point));
    EXPECT_EQ(1, point->getControlPointsCount());
    EXPECT_TRUE(point->isOpenBezier());
    EXPECT_FALSE(bool(ui->getBezierBeingBuild()));
    EXPECT_FALSE(SplineWarpCurveShape::isClosedCurve(*point));
    EXPECT_EQ(point, std::dynamic_pointer_cast<Bezier>(ctx->getItemByName(point->getScriptName())));
    const QPointF at = pointOf(point, 0.);
    EXPECT_DOUBLE_EQ(12., at.x());
    EXPECT_DOUBLE_EQ(34., at.y());

    // The point is the source of a link to a copy on it, which is selected, ready to drag.
    SplineWarpLinkPtr link = ctx->getLink(point);
    ASSERT_TRUE(bool(link));
    EXPECT_EQ(point, link->getSource());
    BezierPtr destination = link->getDestination();
    ASSERT_TRUE(bool(destination));
    EXPECT_NE(point, destination);
    EXPECT_EQ(1, destination->getControlPointsCount());
    EXPECT_TRUE(destination->isOpenBezier());
    const QPointF destinationAt = pointOf(destination, 0.);
    EXPECT_DOUBLE_EQ(12., destinationAt.x());
    EXPECT_DOUBLE_EQ(34., destinationAt.y());
    ASSERT_EQ(std::size_t(1), ui->selectedItems.size());
    EXPECT_EQ(destination, std::dynamic_pointer_cast<Bezier>(ui->selectedItems.front()));
    EXPECT_EQ(std::size_t(1), ctx->getLinks().size());

    // One undo step makes both points and the link, and takes them all back.
    const U64 hashBefore = ctx->getContentHash();
    std::shared_ptr<SplineWarpMakeLinkedPointUndoCommand> command = std::make_shared<SplineWarpMakeLinkedPointUndoCommand>(ui, 50., 60., kTime);
    command->redo();
    BezierPtr source = command->getSource();
    BezierPtr copy = command->getDestination();
    ASSERT_TRUE(source && copy);
    ASSERT_TRUE(bool(ctx->getLink(source)));
    EXPECT_EQ(copy, ctx->getLink(source)->getDestination());
    EXPECT_EQ(std::size_t(2), ctx->getLinks().size());
    const U64 hashAfter = ctx->getContentHash();
    EXPECT_NE(hashBefore, hashAfter);
    const std::string sourceName = source->getScriptName();
    const std::string copyName = copy->getScriptName();
    command->undo();
    EXPECT_FALSE(bool(ctx->getItemByName(sourceName)));
    EXPECT_FALSE(bool(ctx->getItemByName(copyName)));
    EXPECT_EQ(std::size_t(1), ctx->getLinks().size());
    EXPECT_EQ(hashBefore, ctx->getContentHash());
    command->redo();
    EXPECT_EQ(source, std::dynamic_pointer_cast<Bezier>(ctx->getItemByName(sourceName)));
    EXPECT_EQ(copy, std::dynamic_pointer_cast<Bezier>(ctx->getItemByName(copyName)));
    ASSERT_TRUE(bool(ctx->getLink(source)));
    EXPECT_EQ(copy, ctx->getLink(source)->getDestination());
    EXPECT_EQ(hashAfter, ctx->getContentHash());
    ASSERT_EQ(std::size_t(1), ui->selectedItems.size());
    EXPECT_EQ(copy, std::dynamic_pointer_cast<Bezier>(ui->selectedItems.front()));
}

TEST_F(SplineWarpToolsTest, SmoothAndCuspReturnOnWarpCurves)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);

    // Smoothing reads the curve transform, which SplineWarp composes through the curve's layer:
    // it used to do so under the curve's own lock and hang.
    BezierPtr source = makeQuad(ctx, 10., 10., 20.);
    BezierPtr boundary = makeQuad(ctx, 0., 0., 80.);
    BezierPtr plain = makeQuad(ctx, 40., 40., 10.);
    ASSERT_TRUE(source && boundary && plain);
    select(ui, source);
    ASSERT_EQ(std::string(), ui->duplicateAndLink());
    ASSERT_TRUE(bool(ctx->getLink(source)));
    BezierPtr destination = ctx->getLink(source)->getDestination();
    ASSERT_TRUE(bool(destination));
    ctx->setBoundary(boundary, true);
    ASSERT_EQ(std::string(), ui->linkTransform(std::list<RotoItemPtr> { boundary, plain }));

    const std::pair<double, double> pixelScale(1., 1.);
    const auto leftTangentOffset = [](const BezierPtr& curve, int index) {
        BezierCPPtr cp = curve->getControlPointAtIndex(index);
        double x = 0., y = 0., lx = 0., ly = 0.;
        cp->getPositionAtTime(false, kTime, ViewIdx(0), &x, &y);
        cp->getLeftBezierPointAtTime(false, kTime, ViewIdx(0), &lx, &ly);

        return std::hypot(lx - x, ly - y);
    };
    const std::list<BezierPtr> curves { source, destination, boundary, plain };
    for (std::list<BezierPtr>::const_iterator it = curves.begin(); it != curves.end(); ++it) {
        const double before = leftTangentOffset(*it, 1);
        (*it)->smoothPointAtIndex(1, kTime, pixelScale);
        const double smoothed = leftTangentOffset(*it, 1);
        EXPECT_GT(smoothed, before) << (*it)->getScriptName();
        (*it)->cuspPointAtIndex(1, kTime, pixelScale);
        EXPECT_LT(leftTangentOffset(*it, 1), smoothed) << (*it)->getScriptName();
    }

    // What Z and the Smooth menu entry push, over every point of the linked curves.
    std::list<SmoothCuspUndoCommand::SmoothCuspCurveData> datas;
    const std::list<BezierPtr> linked { source, destination };
    for (std::list<BezierPtr>::const_iterator it = linked.begin(); it != linked.end(); ++it) {
        SmoothCuspUndoCommand::SmoothCuspCurveData data;
        data.curve = *it;
        const std::list<BezierCPPtr>& cps = (*it)->getControlPoints();
        const std::list<BezierCPPtr>& fps = (*it)->getFeatherPoints();
        std::list<BezierCPPtr>::const_iterator itFp = fps.begin();
        for (std::list<BezierCPPtr>::const_iterator itCp = cps.begin(); itCp != cps.end(); ++itCp, ++itFp) {
            data.newPoints.push_back(std::make_pair(*itCp, *itFp));
        }
        datas.push_back(data);
    }
    const double before = leftTangentOffset(destination, 2);
    SmoothCuspUndoCommand smooth(ui, datas, kTime, false, pixelScale);
    smooth.redo();
    const double smoothed = leftTangentOffset(destination, 2);
    EXPECT_GT(smoothed, before);
    smooth.undo();
    EXPECT_NEAR(before, leftTangentOffset(destination, 2), 1e-9);
    smooth.redo();
    EXPECT_NEAR(smoothed, leftTangentOffset(destination, 2), 1e-9);
    SmoothCuspUndoCommand cusp(ui, datas, kTime, true, pixelScale);
    cusp.redo();
    EXPECT_LT(leftTangentOffset(destination, 2), smoothed);
    cusp.undo();
    EXPECT_NEAR(smoothed, leftTangentOffset(destination, 2), 1e-9);
}

TEST_F(SplineWarpToolsTest, DuplicateAndLinkStartsAtIdentityAndUndoes)
{
    NodePtr source = makeSource();
    NodePtr node = makeSplineWarp(source);
    ASSERT_TRUE(source && node);
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);

    BezierPtr original = makeQuad(ctx, 20., 15., 16.);
    ASSERT_TRUE(bool(original));
    const U64 hashBefore = ctx->getContentHash();
    select(ui, original);
    UndoCommandPtr command;
    ASSERT_EQ(std::string(), ui->duplicateAndLink(&command));
    ASSERT_TRUE(bool(command));

    SplineWarpLinkPtr link = ctx->getLink(original);
    ASSERT_TRUE(bool(link));
    EXPECT_EQ(original, link->getSource());
    BezierPtr copy = link->getDestination();
    ASSERT_TRUE(bool(copy));
    EXPECT_NE(original, copy);
    EXPECT_EQ(0., link->getStartOffset());
    EXPECT_FALSE(link->isReversed());
    EXPECT_EQ(0, link->getCorrespondenceCount());
    ASSERT_EQ(std::size_t(1), ui->selectedItems.size());
    EXPECT_EQ(copy, std::dynamic_pointer_cast<Bezier>(ui->selectedItems.front()));
    // Just above the original in its layer.
    RotoLayerPtr layer = original->getParentLayer();
    ASSERT_TRUE(bool(layer));
    EXPECT_EQ(layer, copy->getParentLayer());
    EXPECT_EQ(layer->getChildIndex(original) - 1, layer->getChildIndex(copy));
    for (int i = 0; i < 4; ++i) {
        const QPointF a = pointOf(original, i);
        const QPointF b = pointOf(copy, i);
        EXPECT_EQ(a.x(), b.x()) << i;
        EXPECT_EQ(a.y(), b.y()) << i;
    }

    RenderedPlane warped, plain;
    ASSERT_TRUE(renderRGBA(node, &warped));
    ASSERT_TRUE(renderRGBA(source, &plain));
    EXPECT_EQ(0., maxDiff(warped, plain));

    const U64 hashAfter = ctx->getContentHash();
    EXPECT_NE(hashBefore, hashAfter);
    const std::string copyName = copy->getScriptName();
    command->undo();
    EXPECT_TRUE(ctx->getLinks().empty());
    EXPECT_FALSE(bool(ctx->getItemByName(copyName)));
    EXPECT_EQ(hashBefore, ctx->getContentHash());
    command->redo();
    ASSERT_EQ(std::size_t(1), ctx->getLinks().size());
    EXPECT_EQ(link, ctx->getLinks()[0]);
    EXPECT_EQ(copy, link->getDestination());
    EXPECT_EQ(copy, std::dynamic_pointer_cast<Bezier>(ctx->getItemByName(copyName)));
    EXPECT_EQ(hashAfter, ctx->getContentHash());
}

TEST_F(SplineWarpToolsTest, LinkAlignsARestartedCopyAndUndoes)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);

    const std::vector<std::pair<double, double>> points = quadPoints(10., 10., 20.);
    std::vector<std::pair<double, double>> restarted;
    for (int i = 0; i < 4; ++i) {
        restarted.push_back(std::make_pair(points[(i + 2) % 4].first + 6., points[(i + 2) % 4].second - 3.));
    }
    BezierPtr source = makeCurve(ctx, points, true);
    BezierPtr destination = makeCurve(ctx, restarted, true);
    ASSERT_TRUE(source && destination);
    const U64 hashBefore = ctx->getContentHash();

    // Selection order makes the source, whatever the panel order.
    select(ui, std::list<BezierPtr> { source, destination });
    UndoCommandPtr command;
    ASSERT_EQ(std::string(), ui->linkSelected(&command));
    ASSERT_TRUE(bool(command));
    SplineWarpLinkPtr link = ctx->getLink(source);
    ASSERT_TRUE(bool(link));
    EXPECT_EQ(source, link->getSource());
    EXPECT_EQ(destination, link->getDestination());
    EXPECT_FALSE(link->isReversed());
    // Source point 0 is destination point 2.
    EXPECT_NEAR(2., link->getStartOffset(), 0.01);
    EXPECT_EQ(0, link->getCorrespondenceCount());

    const U64 hashAfter = ctx->getContentHash();
    command->undo();
    EXPECT_FALSE(bool(ctx->getLink(source)));
    EXPECT_EQ(hashBefore, ctx->getContentHash());
    command->redo();
    EXPECT_EQ(link, ctx->getLink(source));
    EXPECT_EQ(hashAfter, ctx->getContentHash());

    // Unlink, and its undo.
    select(ui, destination);
    ASSERT_EQ(std::string(), ui->unlinkSelected(&command));
    EXPECT_TRUE(ctx->getLinks().empty());
    command->undo();
    EXPECT_EQ(link, ctx->getLink(destination));
    EXPECT_EQ(hashAfter, ctx->getContentHash());
    command->redo();
    EXPECT_TRUE(ctx->getLinks().empty());
}

TEST_F(SplineWarpToolsTest, SwapMatchesInvert)
{
    NodePtr source = makeSource();
    NodePtr node = makeSplineWarp(source);
    ASSERT_TRUE(source && node);
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);

    BezierPtr from = makeQuad(ctx, 20., 15., 16.);
    BezierPtr to = makeQuad(ctx, 20., 15., 16., 3., -2.);
    ASSERT_TRUE(from && to);
    SplineWarpLinkPtr link = ctx->linkWithAlignment(from, to, 0., false);
    ASSERT_TRUE(bool(link));
    ctx->addCorrespondence(link, 1.5, 1.5);

    ASSERT_TRUE(setKnobValues(node, kSplineWarpParamInvert, { 1. }));
    RenderedPlane inverted;
    ASSERT_TRUE(renderRGBA(node, &inverted));
    ASSERT_TRUE(setKnobValues(node, kSplineWarpParamInvert, { 0. }));

    const U64 hashBefore = ctx->getContentHash();
    select(ui, from);
    UndoCommandPtr command;
    ASSERT_EQ(std::string(), ui->swapSelected(&command));
    EXPECT_EQ(to, link->getSource());
    EXPECT_EQ(from, link->getDestination());
    EXPECT_FALSE(link->isReversed());
    // Both curves start at the same point, so the walk start is 0 (or the whole loop).
    EXPECT_NEAR(0., std::min(link->getStartOffset(), 4. - link->getStartOffset()), 1e-9) << link->getStartOffset();
    ASSERT_EQ(1, link->getCorrespondenceCount());

    RenderedPlane swapped;
    ASSERT_TRUE(renderRGBA(node, &swapped));
    EXPECT_LE(maxDiff(inverted, swapped), 1e-5);

    command->undo();
    EXPECT_EQ(from, link->getSource());
    EXPECT_EQ(to, link->getDestination());
    EXPECT_EQ(hashBefore, ctx->getContentHash());
    command->redo();
    EXPECT_EQ(to, link->getSource());
}

TEST_F(SplineWarpToolsTest, SwapKeepsTheCorrespondenceKeys)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);

    BezierPtr from = makeQuad(ctx, 10., 10., 16.);
    BezierPtr to = makeQuad(ctx, 10., 10., 16., 5., 5.);
    ASSERT_TRUE(from && to);
    SplineWarpLinkPtr link = ctx->linkWithAlignment(from, to, 0., false);
    ASSERT_TRUE(bool(link));
    const int index = ctx->addCorrespondence(link, 1.25, 1.75);
    ctx->setCorrespondenceAtTime(link, index, 10., 1.5, 2.5);

    select(ui, to);
    ASSERT_EQ(std::string(), ui->swapSelected());
    std::vector<SplineWarpCorrespondence> swapped = link->getCorrespondences();
    ASSERT_EQ(std::size_t(1), swapped.size());
    EXPECT_TRUE(swapped[0].source.isAnimated());
    EXPECT_TRUE(swapped[0].destination.isAnimated());
    EXPECT_DOUBLE_EQ(2.5, swapped[0].source.getValueAt(10.));
    EXPECT_DOUBLE_EQ(1.5, swapped[0].destination.getValueAt(10.));
}

TEST_F(SplineWarpToolsTest, ActionsRefuseWhatTheyCannotDo)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);

    BezierPtr a = makeQuad(ctx, 10., 10., 10.);
    BezierPtr b = makeQuad(ctx, 30., 10., 10.);
    BezierPtr c = makeQuad(ctx, 10., 30., 10.);
    BezierPtr boundary = makeQuad(ctx, 0., 0., 60.);
    BezierPtr open = makeOpenLine(ctx, 5., 40.);
    ASSERT_TRUE(a && b && c && boundary && open);
    ASSERT_TRUE(bool(ctx->linkWithAlignment(a, b, 0., false)));
    ctx->setBoundary(boundary, true);
    const U64 hash = ctx->getContentHash();
    UndoCommandPtr command;

    // Duplicate And Link: nothing selected, two selected, a linked curve, a boundary.
    select(ui, std::list<BezierPtr>());
    EXPECT_NE(std::string(), ui->duplicateAndLink(&command));
    select(ui, std::list<BezierPtr> { c, open });
    EXPECT_NE(std::string(), ui->duplicateAndLink(&command));
    select(ui, a);
    EXPECT_NE(std::string(), ui->duplicateAndLink(&command));
    select(ui, boundary);
    EXPECT_NE(std::string(), ui->duplicateAndLink(&command));

    // Link: one curve, three curves, a linked curve, a boundary.
    select(ui, c);
    EXPECT_NE(std::string(), ui->linkSelected(&command));
    select(ui, std::list<BezierPtr> { c, open, a });
    EXPECT_NE(std::string(), ui->linkSelected(&command));
    select(ui, std::list<BezierPtr> { c, b });
    EXPECT_NE(std::string(), ui->linkSelected(&command));
    select(ui, std::list<BezierPtr> { boundary, c });
    EXPECT_NE(std::string(), ui->linkSelected(&command));

    // Unlink and Swap: no linked curve selected.
    select(ui, c);
    EXPECT_NE(std::string(), ui->unlinkSelected(&command));
    EXPECT_NE(std::string(), ui->swapSelected(&command));

    // Toggle Boundary: an open curve, a linked curve, nothing.
    select(ui, open);
    EXPECT_NE(std::string(), ui->canToggleBoundary());
    EXPECT_NE(std::string(), ui->toggleBoundarySelected(&command));
    select(ui, std::list<BezierPtr> { c, a });
    EXPECT_NE(std::string(), ui->canToggleBoundary());
    EXPECT_NE(std::string(), ui->toggleBoundarySelected(&command));
    select(ui, std::list<BezierPtr>());
    EXPECT_NE(std::string(), ui->canToggleBoundary());

    EXPECT_FALSE(bool(command));
    EXPECT_EQ(hash, ctx->getContentHash());
    EXPECT_EQ(std::size_t(1), ctx->getLinks().size());
    EXPECT_FALSE(ctx->isBoundary(c));
    EXPECT_EQ(std::size_t(1), ctx->getBoundaries().size());
}

TEST_F(SplineWarpToolsTest, ToggleBoundaryAndUndo)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);

    BezierPtr a = makeQuad(ctx, 10., 10., 10.);
    BezierPtr b = makeQuad(ctx, 30., 10., 10.);
    ASSERT_TRUE(a && b);
    ctx->setBoundary(a, true);
    const U64 hashBefore = ctx->getContentHash();

    // Mixed: all become boundaries.
    select(ui, std::list<BezierPtr> { a, b });
    EXPECT_EQ(std::string(), ui->canToggleBoundary());
    UndoCommandPtr command;
    ASSERT_EQ(std::string(), ui->toggleBoundarySelected(&command));
    EXPECT_TRUE(ctx->isBoundary(a));
    EXPECT_TRUE(ctx->isBoundary(b));
    const U64 hashAfter = ctx->getContentHash();
    command->undo();
    EXPECT_TRUE(ctx->isBoundary(a));
    EXPECT_FALSE(ctx->isBoundary(b));
    EXPECT_EQ(hashBefore, ctx->getContentHash());
    command->redo();
    EXPECT_TRUE(ctx->isBoundary(b));
    EXPECT_EQ(hashAfter, ctx->getContentHash());

    // All boundaries: none stay.
    ASSERT_EQ(std::string(), ui->toggleBoundarySelected());
    EXPECT_FALSE(ctx->isBoundary(a));
    EXPECT_FALSE(ctx->isBoundary(b));
}

TEST_F(SplineWarpToolsTest, OpeningACurveIsUndoneWithItsWarpState)
{
    NodePtr node = makeSplineWarp(makeSource());
    ASSERT_TRUE(bool(node));
    SplineWarpContextPtr ctx = contextOf(node);
    SplineWarpInteractPtr ui = interactOf(node);
    ASSERT_TRUE(ctx && ui);
    BezierPtr from, to;
    SplineWarpLinkPtr link = makeBentLink(ctx, &from, &to);
    ASSERT_TRUE(bool(link));
    // On the closing segment, which opening removes.
    ctx->addCorrespondence(link, 3.5, 3.5);
    ctx->setCookieCutter(from, true);
    BezierPtr boundary = makeQuad(ctx, 4., 4., 6.);
    ASSERT_TRUE(bool(boundary));
    ctx->setBoundary(boundary, true);
    const U64 hashBefore = ctx->getContentHash();
    double s, d;

    OpenCloseUndoCommand openLinked(ui, from);
    openLinked.redo();
    EXPECT_FALSE(ctx->isCookieCutter(from));
    correspondenceAt(link, 0, kTime, &s, &d);
    EXPECT_DOUBLE_EQ(3., s);
    openLinked.undo();
    EXPECT_TRUE(ctx->isCookieCutter(from));
    correspondenceAt(link, 0, kTime, &s, &d);
    EXPECT_DOUBLE_EQ(3.5, s);
    EXPECT_DOUBLE_EQ(3.5, d);
    EXPECT_EQ(hashBefore, ctx->getContentHash());
    openLinked.redo();
    EXPECT_FALSE(ctx->isCookieCutter(from));
    openLinked.undo();
    EXPECT_TRUE(ctx->isCookieCutter(from));

    OpenCloseUndoCommand openBoundary(ui, boundary);
    openBoundary.redo();
    EXPECT_FALSE(ctx->isBoundary(boundary));
    openBoundary.undo();
    EXPECT_TRUE(ctx->isBoundary(boundary));
    EXPECT_EQ(hashBefore, ctx->getContentHash());
}

// Parameters only: the insertion also rewrites the neighbouring tangents, and removing the point
// leaves them rewritten, so the curve's hash does not come back.
TEST_F(SplineWarpToolsTest, AddPointUndoRestoresTheLinkParameters)
{
    NodePtr node = makeSplineWarp(makeSource());
    ASSERT_TRUE(bool(node));
    SplineWarpContextPtr ctx = contextOf(node);
    SplineWarpInteractPtr ui = interactOf(node);
    ASSERT_TRUE(ctx && ui);
    BezierPtr from = makeQuad(ctx, 20., 15., 16.);
    BezierPtr to = makeQuad(ctx, 20., 15., 16., 3., 2.);
    ASSERT_TRUE(from && to);
    SplineWarpLinkPtr link = ctx->linkWithAlignment(from, to, 0.5, false);
    ASSERT_TRUE(bool(link));
    ctx->addCorrespondence(link, 0.5, 0.5);
    double s, d;

    // A split well off the middle of its segment: removal merges the segments by arc length, which
    // does not invert the insertion's split by t.
    AddPointUndoCommand onSource(ui, from, 0, 0.2);
    onSource.redo();
    ASSERT_EQ(5, from->getControlPointsCount());
    double insertedS;
    correspondenceAt(link, 0, kTime, &insertedS, &d);
    EXPECT_NE(0.5, insertedS);
    onSource.undo();
    ASSERT_EQ(4, from->getControlPointsCount());
    correspondenceAt(link, 0, kTime, &s, &d);
    EXPECT_DOUBLE_EQ(0.5, s);
    onSource.redo();
    correspondenceAt(link, 0, kTime, &s, &d);
    EXPECT_DOUBLE_EQ(insertedS, s);
    onSource.undo();
    correspondenceAt(link, 0, kTime, &s, &d);
    EXPECT_DOUBLE_EQ(0.5, s);

    AddPointUndoCommand onDestination(ui, to, 0, 0.2);
    onDestination.redo();
    const double insertedOffset = link->getStartOffset();
    double insertedD;
    correspondenceAt(link, 0, kTime, &s, &insertedD);
    EXPECT_NE(0.5, insertedOffset);
    EXPECT_NE(0.5, insertedD);
    onDestination.undo();
    correspondenceAt(link, 0, kTime, &s, &d);
    EXPECT_DOUBLE_EQ(0.5, link->getStartOffset());
    EXPECT_DOUBLE_EQ(0.5, d);
    onDestination.redo();
    correspondenceAt(link, 0, kTime, &s, &d);
    EXPECT_DOUBLE_EQ(insertedOffset, link->getStartOffset());
    EXPECT_DOUBLE_EQ(insertedD, d);
}

TEST_F(SplineWarpToolsTest, CorrespondencesAreMadeMovedAndDeleted)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);
    ctx->onAutoKeyingChanged(false);

    BezierPtr from = makeQuad(ctx, 10., 10., 20.);
    BezierPtr to = makeQuad(ctx, 10., 10., 20., 12., 6.);
    BezierPtr loose = makeQuad(ctx, 40., 30., 6.);
    ASSERT_TRUE(from && to && loose);
    SplineWarpLinkPtr link = ctx->linkWithAlignment(from, to, 0., false);
    ASSERT_TRUE(bool(link));
    const double tolerance = 1.;
    const U64 hashBefore = ctx->getContentHash();

    // An unlinked curve, and empty space, are no-ops.
    EXPECT_FALSE(ui->pressCorrespondence(pointOf(loose, 0.5), kTime, tolerance));
    EXPECT_FALSE(ui->pressCorrespondence(QPointF(-50., -50.), kTime, tolerance));
    EXPECT_FALSE(ui->hasSelectedCorrespondence());
    EXPECT_EQ(0, link->getCorrespondenceCount());

    // On the source: the partner is the same point of the translated destination.
    ASSERT_TRUE(ui->pressCorrespondence(pointOf(from, 0.5), kTime, tolerance));
    UndoCommandPtr command;
    ASSERT_TRUE(ui->releaseCorrespondence(&command));
    ASSERT_TRUE(bool(command));
    ASSERT_EQ(1, link->getCorrespondenceCount());
    double s, d;
    correspondenceAt(link, 0, kTime, &s, &d);
    EXPECT_NEAR(0.5, s, 1e-3);
    EXPECT_NEAR(0.5, d, 1e-3);
    std::vector<SplineWarpCorrespondence> values = link->getCorrespondences();
    EXPECT_FALSE(values[0].source.isAnimated());
    EXPECT_FALSE(values[0].destination.isAnimated());
    const U64 hashOne = ctx->getContentHash();
    command->undo();
    EXPECT_EQ(0, link->getCorrespondenceCount());
    EXPECT_EQ(hashBefore, ctx->getContentHash());
    command->redo();
    EXPECT_EQ(1, link->getCorrespondenceCount());
    EXPECT_EQ(hashOne, ctx->getContentHash());

    // On the destination.
    ASSERT_TRUE(ui->pressCorrespondence(pointOf(to, 2.5), kTime, tolerance));
    ASSERT_TRUE(ui->releaseCorrespondence());
    ASSERT_EQ(2, link->getCorrespondenceCount());
    correspondenceAt(link, 1, kTime, &s, &d);
    EXPECT_NEAR(2.5, s, 1e-3);
    EXPECT_NEAR(2.5, d, 1e-3);

    // Dragging the second's source end past the first is held just after it.
    ASSERT_TRUE(ui->pressCorrespondence(pointOf(from, 2.5), kTime, tolerance));
    SplineWarpLinkPtr selectedLink;
    int selectedIndex = -1;
    ASSERT_TRUE(ui->getSelectedCorrespondence(&selectedLink, &selectedIndex));
    EXPECT_EQ(link, selectedLink);
    EXPECT_EQ(1, selectedIndex);
    const U64 hashTwo = ctx->getContentHash();
    ASSERT_TRUE(ui->dragCorrespondence(pointOf(from, 0.2), kTime));
    ASSERT_TRUE(ui->releaseCorrespondence(&command));
    correspondenceAt(link, 1, kTime, &s, &d);
    EXPECT_GT(s, 0.5);
    EXPECT_LT(s, 0.52);
    EXPECT_NEAR(2.5, d, 1e-3);
    command->undo();
    correspondenceAt(link, 1, kTime, &s, &d);
    EXPECT_NEAR(2.5, s, 1e-3);
    EXPECT_EQ(hashTwo, ctx->getContentHash());
    command->redo();
    correspondenceAt(link, 1, kTime, &s, &d);
    EXPECT_GT(s, 0.5);

    // A drag along the curve stays on it.
    ASSERT_TRUE(ui->pressCorrespondence(pointOf(to, 2.5), kTime, tolerance));
    ASSERT_TRUE(ui->dragCorrespondence(pointOf(to, 3.2) + QPointF(0.3, 0.3), kTime));
    ASSERT_TRUE(ui->releaseCorrespondence());
    correspondenceAt(link, 1, kTime, &s, &d);
    EXPECT_NEAR(3.2, d, 0.05);

    // Delete, and its undo.
    ASSERT_TRUE(ui->pressCorrespondence(pointOf(to, 0.5), kTime, tolerance));
    EXPECT_FALSE(ui->releaseCorrespondence()) << "a press that moves nothing is no undo step";
    ASSERT_TRUE(ui->hasSelectedCorrespondence());
    const U64 hashThree = ctx->getContentHash();
    ASSERT_TRUE(ui->deleteSelectedCorrespondence(&command));
    EXPECT_FALSE(ui->hasSelectedCorrespondence());
    ASSERT_EQ(1, link->getCorrespondenceCount());
    correspondenceAt(link, 0, kTime, &s, &d);
    EXPECT_NEAR(3.2, d, 0.05);
    command->undo();
    EXPECT_EQ(2, link->getCorrespondenceCount());
    EXPECT_EQ(hashThree, ctx->getContentHash());
    command->redo();
    EXPECT_EQ(1, link->getCorrespondenceCount());
}

TEST_F(SplineWarpToolsTest, CorrespondencesFollowAutoKeying)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);

    BezierPtr from = makeQuad(ctx, 10., 10., 20.);
    BezierPtr to = makeQuad(ctx, 10., 10., 20., 12., 6.);
    ASSERT_TRUE(from && to);
    SplineWarpLinkPtr link = ctx->linkWithAlignment(from, to, 0., false);
    ASSERT_TRUE(bool(link));
    const double tolerance = 1.;

    // Auto-key off: static values, moved without keys.
    ctx->onAutoKeyingChanged(false);
    ASSERT_TRUE(ui->pressCorrespondence(pointOf(from, 0.5), kTime, tolerance));
    ASSERT_TRUE(ui->dragCorrespondence(pointOf(from, 0.7), kTime));
    ASSERT_TRUE(ui->releaseCorrespondence());
    std::vector<SplineWarpCorrespondence> values = link->getCorrespondences();
    ASSERT_EQ(std::size_t(1), values.size());
    EXPECT_FALSE(values[0].source.isAnimated());
    EXPECT_FALSE(values[0].destination.isAnimated());
    EXPECT_NEAR(0.7, values[0].source.getStaticValue(), 1e-3);

    // Auto-key on: a new one is keyed where it is made, and a drag keys its time.
    ctx->onAutoKeyingChanged(true);
    ASSERT_TRUE(ui->pressCorrespondence(pointOf(from, 2.5), kTime, tolerance));
    ASSERT_TRUE(ui->releaseCorrespondence());
    values = link->getCorrespondences();
    ASSERT_EQ(std::size_t(2), values.size());
    EXPECT_TRUE(values[1].source.isAnimated());
    EXPECT_EQ(std::vector<double>(1, kTime), values[1].source.getKeyFrameTimes());

    const double later = 5.;
    ASSERT_TRUE(ui->pressCorrespondence(pointOf(to, 0.5, later), later, tolerance));
    ASSERT_TRUE(ui->dragCorrespondence(pointOf(to, 1.2, later), later));
    ASSERT_TRUE(ui->releaseCorrespondence());
    values = link->getCorrespondences();
    EXPECT_TRUE(values[0].destination.isAnimated());
    EXPECT_EQ(std::vector<double>(1, later), values[0].destination.getKeyFrameTimes());
    EXPECT_NEAR(1.2, values[0].destination.getValueAt(later), 1e-3);

    // Auto-key off again: an animated value is keyed at the drag's time, as a knob is.
    ctx->onAutoKeyingChanged(false);
    const double third = 9.;
    ASSERT_TRUE(ui->pressCorrespondence(pointOf(to, 1.2, third), third, tolerance));
    ASSERT_TRUE(ui->dragCorrespondence(pointOf(to, 1.4, third), third));
    ASSERT_TRUE(ui->releaseCorrespondence());
    values = link->getCorrespondences();
    std::vector<double> expected;
    expected.push_back(later);
    expected.push_back(third);
    EXPECT_EQ(expected, values[0].destination.getKeyFrameTimes());
    EXPECT_NEAR(1.4, values[0].destination.getValueAt(third), 1e-3);
}

TEST_F(SplineWarpToolsTest, TheDisplayKnobsAreInTheViewerAndNeverSaved)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));

    KnobChoicePtr show = std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kSplineWarpUIParamShow));
    ASSERT_TRUE(bool(show));
    EXPECT_EQ(std::string(kSplineWarpUIParamShowLabel), show->getLabel());
    EXPECT_EQ((int)eSplineWarpShowBoth, show->getValue());
    EXPECT_FALSE(show->getIsPersistent());
    EXPECT_FALSE(show->getEvaluateOnChange());

    KnobButtonPtr output = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(kSplineWarpUIParamOutputWarped));
    ASSERT_TRUE(bool(output));
    EXPECT_EQ(std::string(kSplineWarpUIParamOutputWarpedLabel), output->getLabel());
    EXPECT_TRUE(output->getValue());
    EXPECT_FALSE(output->getIsPersistent());
    // Never saved, yet a change of it still re-renders.
    EXPECT_TRUE(output->isRenderHashed());

    const KnobsVec viewerKnobs = node->getEffectInstance()->getViewerUIKnobs();
    bool showInViewer = false, outputInViewer = false;
    for (KnobsVec::const_iterator it = viewerKnobs.begin(); it != viewerKnobs.end(); ++it) {
        showInViewer |= *it == show;
        outputInViewer |= *it == output;
    }
    EXPECT_TRUE(showInViewer);
    EXPECT_TRUE(outputInViewer);

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    ASSERT_TRUE(setKnobValues(node, kSplineWarpUIParamShow, { (double)eSplineWarpShowSource }));
    ASSERT_TRUE(setKnobValues(node, kSplineWarpUIParamOutputWarped, { 0. }));
    ASSERT_TRUE(setKnobValues(node, kSplineWarpParamInvert, { 1. }));
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(getApp()->getProject(), tmp, QString::fromUtf8("splinewarp-display.ntpz"), &yaml));
    EXPECT_NE(std::string::npos, yaml.find(kSplineWarpParamInvert)) << yaml;
    EXPECT_EQ(std::string::npos, yaml.find(kSplineWarpUIParamOutputWarped)) << yaml;
    EXPECT_EQ(std::string::npos, yaml.find(" " kSplineWarpUIParamShow ":")) << yaml;
}

TEST_F(SplineWarpToolsTest, OutputUnwarpedIsAnIdentityOfTheSource)
{
    NodePtr source = makeSource();
    NodePtr node = makeSplineWarp(source);
    ASSERT_TRUE(source && node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(bool(ctx));
    BezierPtr from, to;
    ASSERT_TRUE(bool(makeBentLink(ctx, &from, &to)));

    EffectInstancePtr effect = node->getEffectInstance();
    const RectI window(0, 0, kParitySourceWidth, kParitySourceHeight);
    double inputTime = 0.;
    ViewIdx inputView(0);
    int inputNb = -1;
    EXPECT_FALSE(effect->isIdentity_public(false, effect->getRenderHash(), kTime, RenderScale::identity, window, ViewIdx(0), &inputTime, &inputView, &inputNb));
    RenderedPlane warped, plain, unwarped;
    ASSERT_TRUE(renderRGBA(node, &warped));
    ASSERT_TRUE(renderRGBA(source, &plain));
    EXPECT_GT(maxDiff(warped, plain), 0.);

    const U64 hashBefore = effect->getRenderHash();
    ASSERT_TRUE(setKnobValues(node, kSplineWarpUIParamOutputWarped, { 0. }));
    EXPECT_NE(hashBefore, effect->getRenderHash());
    inputNb = -1;
    EXPECT_TRUE(effect->isIdentity_public(false, effect->getRenderHash(), kTime, RenderScale::identity, window, ViewIdx(0), &inputTime, &inputView, &inputNb));
    EXPECT_EQ(kSplineWarpInputSource, inputNb);
    ASSERT_TRUE(renderRGBA(node, &unwarped));
    EXPECT_EQ(0., maxDiff(unwarped, plain));

    ASSERT_TRUE(setKnobValues(node, kSplineWarpUIParamOutputWarped, { 1. }));
    EXPECT_FALSE(effect->isIdentity_public(false, effect->getRenderHash(), kTime, RenderScale::identity, window, ViewIdx(0), &inputTime, &inputView, &inputNb));
}

TEST_F(SplineWarpToolsTest, ShowHidesTheOtherSideFromSelectionAndTools)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);
    BezierPtr from, to;
    SplineWarpLinkPtr link = makeBentLink(ctx, &from, &to);
    ASSERT_TRUE(bool(link));
    BezierPtr loose = makeOpenLine(ctx, 5., 40.);
    ASSERT_TRUE(bool(loose));

    std::list<BezierPtr> all;
    all.push_back(from);
    all.push_back(to);
    all.push_back(loose);
    select(ui, all);
    ASSERT_TRUE(setKnobValues(node, kSplineWarpUIParamShow, { (double)eSplineWarpShowSource }));
    EXPECT_EQ(eSplineWarpShowSource, ui->getShow());
    std::list<RotoDrawableItemPtr> expected;
    expected.push_back(from);
    expected.push_back(loose);
    EXPECT_EQ(expected, std::list<RotoDrawableItemPtr>(ui->selectedItems.begin(), ui->selectedItems.end()));

    // The moved corner of the destination, away from every point of the source.
    const QPointF corner = pointOf(to, 2.);
    EXPECT_FALSE(ui->pressCorrespondence(corner, kTime, 1.));
    EXPECT_EQ(0, link->getCorrespondenceCount());

    ASSERT_TRUE(setKnobValues(node, kSplineWarpUIParamShow, { (double)eSplineWarpShowBoth }));
    EXPECT_TRUE(ui->pressCorrespondence(corner, kTime, 1.));
    EXPECT_TRUE(ui->releaseCorrespondence());
    EXPECT_EQ(1, link->getCorrespondenceCount());
}

TEST_F(SplineWarpToolsTest, ADraftRenderUsesTheCoarseField)
{
    NodePtr source = makeSource();
    NodePtr node = makeSplineWarp(source);
    ASSERT_TRUE(source && node);
    SplineWarp* effect = dynamic_cast<SplineWarp*>(node->getEffectInstance().get());
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(effect && ctx);
    EXPECT_TRUE(node->getEffectInstance()->supportsRenderQuality());
    BezierPtr from, to;
    ASSERT_TRUE(bool(makeBentLink(ctx, &from, &to)));

    RenderedPlane full;
    ASSERT_TRUE(renderRGBA(node, &full));
    std::vector<double> resolutions = effect->getCachedFieldResolutions();
    ASSERT_FALSE(resolutions.empty());
    EXPECT_EQ(8., resolutions.front());
    EXPECT_EQ(resolutions.end(), std::find(resolutions.begin(), resolutions.end(), 32.));

    const RectI window(0, 0, kParitySourceWidth, kParitySourceHeight);
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, layers, &planes, &error, true /*byPassCache*/, true /*draftMode*/)) << error;
    ASSERT_EQ(std::size_t(1), planes.size());
    resolutions = effect->getCachedFieldResolutions();
    ASSERT_FALSE(resolutions.empty());
    // Four times the default field step of 8.
    EXPECT_EQ(32., resolutions.front());

    // On the Source's smooth colour ramps, away from the edges the warp pulls black in from, the
    // draft stays close to the full render: within 0.3 anywhere, the ramps spanning 2 over the
    // frame, and within 0.05 on average. A model of the solve puts them near 0.15 and 0.03, from
    // the bilinear field missing the bend by up to 3.5 pixels near the moved corner.
    double largest = 0., mean = 0.;
    interiorRGBDiff(full, planes[0], 8, &largest, &mean);
    EXPECT_GT(largest, 0.);
    EXPECT_LT(largest, 0.3);
    EXPECT_LT(mean, 0.05);
}

TEST_F(SplineWarpToolsTest, PreviewResolutionSetsTheDraftFieldStep)
{
    NodePtr source = makeSource();
    NodePtr node = makeSplineWarp(source);
    ASSERT_TRUE(source && node);
    SplineWarp* effect = dynamic_cast<SplineWarp*>(node->getEffectInstance().get());
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(effect && ctx);
    BezierPtr from, to;
    ASSERT_TRUE(bool(makeBentLink(ctx, &from, &to)));

    const RectI window(0, 0, kParitySourceWidth, kParitySourceHeight);
    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    // previewResolution → the draft field step, from the default field step of 8.
    const std::pair<int, double> cases[] = { { 50, 16. }, { 10, 80. }, { 100, 8. } };
    for (const std::pair<int, double>& c : cases) {
        ASSERT_TRUE(setKnobValues(node, kSplineWarpParamPreviewResolution, { (double)c.first }));
        std::vector<RenderedPlane> planes;
        std::string error;
        ASSERT_TRUE(renderNodePlanesDirect(node, kTime, ViewIdx(0), 0, window, layers, &planes, &error, true /*byPassCache*/, true /*draftMode*/)) << error;
        ASSERT_EQ(std::size_t(1), planes.size());
        const std::vector<double> resolutions = effect->getCachedFieldResolutions();
        ASSERT_FALSE(resolutions.empty());
        EXPECT_EQ(c.second, resolutions.front()) << "previewResolution " << c.first;
    }
}

TEST_F(SplineWarpToolsTest, ThePanelShowsRolesAndPartners)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(bool(ctx));
    RotoCurvePanelHook* hook = node->getEffectInstance()->getCurvePanelHook();
    ASSERT_TRUE(hook != nullptr);

    const std::vector<RotoCurvePanelHook::Column> columns = hook->getColumns();
    ASSERT_EQ(std::size_t(4), columns.size());
    EXPECT_EQ(std::string("Role"), columns[SplineWarpPanelHook::eColumnRole].header);
    EXPECT_EQ(std::string("Linked To"), columns[SplineWarpPanelHook::eColumnLinkedTo].header);
    EXPECT_EQ(std::string("Cookie Cutter"), columns[SplineWarpPanelHook::eColumnCookieCutter].header);
    EXPECT_EQ(std::string("Transform Link"), columns[SplineWarpPanelHook::eColumnTransformLink].header);

    BezierPtr source = makeQuad(ctx, 10., 10., 10.);
    BezierPtr destination = makeQuad(ctx, 30., 10., 10.);
    BezierPtr boundary = makeQuad(ctx, 0., 0., 60.);
    BezierPtr loose = makeOpenLine(ctx, 5., 40.);
    ASSERT_TRUE(source && destination && boundary && loose);
    ASSERT_TRUE(bool(ctx->linkWithAlignment(source, destination, 0., false)));
    ctx->setBoundary(boundary, true);
    source->setLabel("Lip");
    destination->setLabel("LipTarget");

    EXPECT_EQ(std::string("Source"), hook->getItemText(source, SplineWarpPanelHook::eColumnRole));
    EXPECT_EQ(std::string("LipTarget"), hook->getItemText(source, SplineWarpPanelHook::eColumnLinkedTo));
    EXPECT_EQ(std::string("Destination"), hook->getItemText(destination, SplineWarpPanelHook::eColumnRole));
    EXPECT_EQ(std::string("Lip"), hook->getItemText(destination, SplineWarpPanelHook::eColumnLinkedTo));
    EXPECT_EQ(std::string("Boundary"), hook->getItemText(boundary, SplineWarpPanelHook::eColumnRole));
    EXPECT_EQ(std::string(), hook->getItemText(boundary, SplineWarpPanelHook::eColumnLinkedTo));
    EXPECT_EQ(std::string(), hook->getItemText(loose, SplineWarpPanelHook::eColumnRole));
    EXPECT_EQ(std::string(), hook->getItemText(loose, SplineWarpPanelHook::eColumnLinkedTo));
    EXPECT_EQ(std::string(), hook->getItemText(ctx->getOrCreateBaseLayer(), SplineWarpPanelHook::eColumnRole));

    // Swapping the link swaps the roles.
    SplineWarpInteractPtr ui = interactOf(node);
    ASSERT_TRUE(bool(ui));
    select(ui, source);
    ASSERT_EQ(std::string(), ui->swapSelected());
    EXPECT_EQ(std::string("Destination"), hook->getItemText(source, SplineWarpPanelHook::eColumnRole));
    EXPECT_EQ(std::string("Source"), hook->getItemText(destination, SplineWarpPanelHook::eColumnRole));
}

TEST_F(SplineWarpToolsTest, ThePanelMenuRunsTheWarpActions)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(bool(ctx));
    RotoCurvePanelHook* hook = node->getEffectInstance()->getCurvePanelHook();
    ASSERT_TRUE(hook != nullptr);

    BezierPtr a = makeQuad(ctx, 10., 10., 10.);
    BezierPtr b = makeQuad(ctx, 30., 10., 10.);
    BezierPtr open = makeOpenLine(ctx, 5., 40.);
    ASSERT_TRUE(a && b && open);

    struct Expected {
        const char* id;
        bool enabled;
    };
    const auto check = [hook](const std::list<RotoItemPtr>& items,
                              const std::vector<Expected>& expected) {
        const std::vector<RotoCurvePanelHook::MenuAction> actions = hook->getItemMenuActions(items);
        ASSERT_EQ(expected.size(), actions.size());
        for (std::size_t i = 0; i < expected.size(); ++i) {
            EXPECT_EQ(std::string(expected[i].id), actions[i].id);
            EXPECT_FALSE(actions[i].label.empty()) << expected[i].id;
            EXPECT_EQ(expected[i].enabled, actions[i].enabled) << expected[i].id;
        }
    };

    // Two unlinked curves: Link; the open one cannot be a boundary.
    check(std::list<RotoItemPtr> { b, open }, { { "duplicateAndLink", false }, { "link", true }, { "unlink", false }, { "swapSourceAndDestination", false }, { "toggleBoundary", false }, { "toggleCookieCutter", false }, { "linkTransformToFirst", true }, { "unlinkTransform", false }, { "followVectors", true }, { "reduceKeyframes", true } });
    // One closed unlinked curve: Duplicate And Link, Toggle Boundary.
    check(std::list<RotoItemPtr> { a }, { { "duplicateAndLink", true }, { "link", false }, { "unlink", false }, { "swapSourceAndDestination", false }, { "toggleBoundary", true }, { "toggleCookieCutter", true }, { "linkTransformToFirst", false }, { "unlinkTransform", false }, { "followVectors", true }, { "reduceKeyframes", true } });
    // A layer in the selection is not a curve.
    check(std::list<RotoItemPtr> { a, ctx->getOrCreateBaseLayer() }, { { "duplicateAndLink", false }, { "link", false }, { "unlink", false }, { "swapSourceAndDestination", false }, { "toggleBoundary", false }, { "toggleCookieCutter", false }, { "linkTransformToFirst", false }, { "unlinkTransform", false }, { "followVectors", true }, { "reduceKeyframes", true } });

    // The items' order picks the source.
    hook->onItemMenuActionTriggered("link", std::list<RotoItemPtr> { b, open });
    SplineWarpLinkPtr link = ctx->getLink(b);
    ASSERT_TRUE(bool(link));
    EXPECT_EQ(b, link->getSource());
    EXPECT_EQ(open, link->getDestination());
    check(std::list<RotoItemPtr> { open }, { { "duplicateAndLink", false }, { "link", false }, { "unlink", true }, { "swapSourceAndDestination", true }, { "toggleBoundary", false }, { "toggleCookieCutter", false }, { "linkTransformToFirst", false }, { "unlinkTransform", false }, { "followVectors", true }, { "reduceKeyframes", true } });

    hook->onItemMenuActionTriggered("swapSourceAndDestination", std::list<RotoItemPtr> { open });
    link = ctx->getLink(b);
    ASSERT_TRUE(bool(link));
    EXPECT_EQ(open, link->getSource());

    hook->onItemMenuActionTriggered("unlink", std::list<RotoItemPtr> { b });
    EXPECT_FALSE(bool(ctx->getLink(b)));
    EXPECT_FALSE(bool(ctx->getLink(open)));

    hook->onItemMenuActionTriggered("toggleBoundary", std::list<RotoItemPtr> { a });
    EXPECT_TRUE(ctx->isBoundary(a));
    hook->onItemMenuActionTriggered("toggleBoundary", std::list<RotoItemPtr> { open });
    EXPECT_FALSE(ctx->isBoundary(open));
    hook->onItemMenuActionTriggered("toggleCookieCutter", std::list<RotoItemPtr> { a });
    EXPECT_TRUE(ctx->isCookieCutter(a));
    EXPECT_TRUE(ctx->isBoundary(a));
    EXPECT_EQ(std::string("Yes"), hook->getItemText(a, SplineWarpPanelHook::eColumnCookieCutter));
    EXPECT_EQ(std::string(), hook->getItemText(open, SplineWarpPanelHook::eColumnCookieCutter));

    // A refused action changes nothing.
    const U64 hash = ctx->getContentHash();
    hook->onItemMenuActionTriggered("duplicateAndLink", std::list<RotoItemPtr> { a });
    EXPECT_EQ(hash, ctx->getContentHash());
    EXPECT_FALSE(bool(ctx->getLink(a)));

    hook->onItemMenuActionTriggered("duplicateAndLink", std::list<RotoItemPtr> { b });
    link = ctx->getLink(b);
    ASSERT_TRUE(bool(link));
    EXPECT_EQ(b, link->getSource());
}

TEST_F(SplineWarpToolsTest, TheViewerMenuOnACurveRunsTheWarpActions)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);

    BezierPtr a = makeQuad(ctx, 10., 10., 10.);
    BezierPtr b = makeQuad(ctx, 30., 10., 10.);
    BezierPtr open = makeOpenLine(ctx, 5., 40.);
    ASSERT_TRUE(a && b && open);

    // The menu lists the curve list's actions after the curve interact's own, enabled by the same
    // rules, on the selection.
    const auto menuFor = [&](const BezierPtr& curve) {
        ui->showMenuForCurve(curve);
        KnobChoicePtr menu = ui->rightClickMenuKnob.lock();
        std::vector<std::string> names;
        if (menu) {
            const std::vector<ChoiceOption> entries = menu->getEntries_mt_safe();
            for (std::size_t i = 0; i < entries.size(); ++i) {
                names.push_back(entries[i].id);
            }
        }

        return names;
    };
    const auto check = [&](const std::list<BezierPtr>& selection, const BezierPtr& clicked) {
        select(ui, selection);
        const std::vector<std::string> names = menuFor(clicked);
        const std::list<RotoItemPtr> items(selection.begin(), selection.end());
        const std::vector<RotoCurvePanelHook::MenuAction> actions = ui->getCurveMenuActions(items);
        ASSERT_EQ(std::size_t(8), actions.size());
        ASSERT_GE(names.size(), actions.size());
        EXPECT_NE(names.end(), std::find(names.begin(), names.end(), std::string("smoothSelectedItems")));
        const std::size_t first = names.size() - actions.size();
        for (std::size_t i = 0; i < actions.size(); ++i) {
            EXPECT_EQ(actions[i].id, names[first + i]);
            KnobButtonPtr button = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(names[first + i]));
            ASSERT_TRUE(bool(button)) << names[first + i];
            EXPECT_EQ(actions[i].label, button->getLabel()) << names[first + i];
            EXPECT_EQ(actions[i].enabled, button->isEnabled(0)) << names[first + i];
        }
    };
    const auto trigger = [&](const char* name) {
        KnobButtonPtr button = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(name));
        ASSERT_TRUE(bool(button)) << name;
        button->trigger();
    };

    check(std::list<BezierPtr> { a }, a);
    KnobButtonPtr duplicate = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName("duplicateAndLink"));
    KnobButtonPtr linkButton = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName("link"));
    ASSERT_TRUE(duplicate && linkButton);
    EXPECT_TRUE(duplicate->isEnabled(0));
    EXPECT_FALSE(linkButton->isEnabled(0));

    trigger("duplicateAndLink");
    SplineWarpLinkPtr link = ctx->getLink(a);
    ASSERT_TRUE(bool(link));
    EXPECT_EQ(a, link->getSource());
    ASSERT_EQ(std::size_t(1), ui->selectedItems.size());
    EXPECT_EQ(link->getDestination(), std::dynamic_pointer_cast<Bezier>(ui->selectedItems.front()));

    // Two selected curves, the first the source.
    check(std::list<BezierPtr> { b, open }, open);
    EXPECT_FALSE(duplicate->isEnabled(0));
    EXPECT_TRUE(linkButton->isEnabled(0));
    trigger("link");
    link = ctx->getLink(b);
    ASSERT_TRUE(bool(link));
    EXPECT_EQ(b, link->getSource());
    EXPECT_EQ(open, link->getDestination());

    // A refused action changes nothing.
    check(std::list<BezierPtr> { b }, b);
    const U64 hash = ctx->getContentHash();
    trigger("toggleBoundary");
    EXPECT_FALSE(ctx->isBoundary(b));
    EXPECT_EQ(hash, ctx->getContentHash());

    trigger("swapSourceAndDestination");
    link = ctx->getLink(b);
    ASSERT_TRUE(bool(link));
    EXPECT_EQ(open, link->getSource());
    trigger("unlink");
    EXPECT_FALSE(bool(ctx->getLink(b)));
}

TEST_F(SplineWarpToolsTest, TheViewerMenuOnAControlPointListsTheWarpActions)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);

    BezierPtr a = makeQuad(ctx, 10., 10., 10.);
    BezierPtr b = makeQuad(ctx, 30., 10., 10.);
    ASSERT_TRUE(a && b);

    // The point menu ends with the same entries as the curve menu, enabled by the same rules on
    // the selection, which the click on the point sets to the point's curve.
    const auto check = [&](const std::list<BezierPtr>& selection, const BezierPtr& clicked) {
        select(ui, selection);
        ui->showMenuForControlPoint(clicked->getControlPointAtIndex(0));
        KnobChoicePtr menu = ui->rightClickMenuKnob.lock();
        ASSERT_TRUE(bool(menu));
        std::vector<std::string> names;
        const std::vector<ChoiceOption> entries = menu->getEntries_mt_safe();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            names.push_back(entries[i].id);
        }
        const std::list<RotoItemPtr> items(selection.begin(), selection.end());
        const std::vector<RotoCurvePanelHook::MenuAction> actions = ui->getCurveMenuActions(items);
        ASSERT_EQ(std::size_t(8), actions.size());
        ASSERT_GE(names.size(), actions.size());
        EXPECT_NE(names.end(), std::find(names.begin(), names.end(), std::string("smoothSelectedItems")));
        const std::size_t first = names.size() - actions.size();
        for (std::size_t i = 0; i < actions.size(); ++i) {
            EXPECT_EQ(actions[i].id, names[first + i]);
            KnobButtonPtr button = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName(names[first + i]));
            ASSERT_TRUE(bool(button)) << names[first + i];
            EXPECT_EQ(actions[i].enabled, button->isEnabled(0)) << names[first + i];
        }
    };

    check(std::list<BezierPtr> { a }, a);
    KnobButtonPtr duplicate = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName("duplicateAndLink"));
    KnobButtonPtr linkButton = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName("link"));
    ASSERT_TRUE(duplicate && linkButton);
    EXPECT_TRUE(duplicate->isEnabled(0));
    EXPECT_FALSE(linkButton->isEnabled(0));

    check(std::list<BezierPtr> { a, b }, b);
    EXPECT_FALSE(duplicate->isEnabled(0));
    EXPECT_TRUE(linkButton->isEnabled(0));
    linkButton->trigger();
    SplineWarpLinkPtr link = ctx->getLink(a);
    ASSERT_TRUE(bool(link));
    EXPECT_EQ(a, link->getSource());
    EXPECT_EQ(b, link->getDestination());
}

TEST_F(SplineWarpToolsTest, EveryRightClickOpensTheMenuWithCurrentEnabledStates)
{
    NodePtr node = makeSplineWarp(NodePtr());
    ASSERT_TRUE(bool(node));
    SplineWarpInteractPtr ui = interactOf(node);
    SplineWarpContextPtr ctx = contextOf(node);
    ASSERT_TRUE(ui && ctx);

    BezierPtr a = makeQuad(ctx, 10., 10., 10.);
    BezierPtr b = makeQuad(ctx, 30., 10., 10.);
    ASSERT_TRUE(a && b);
    KnobButtonPtr duplicate = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName("duplicateAndLink"));
    KnobButtonPtr linkButton = std::dynamic_pointer_cast<KnobButton>(node->getKnobByName("link"));
    ASSERT_TRUE(duplicate && linkButton);

    int opened = 0;
    QObject receiver;
    QObject::connect(node.get(), &Node::rightClickMenuKnobPopulated, &receiver, [&opened]() { ++opened; });

    select(ui, std::list<BezierPtr> { a });
    ui->showMenuForCurve(a);
    EXPECT_EQ(1, opened);
    EXPECT_TRUE(duplicate->isEnabled(0));
    EXPECT_FALSE(linkButton->isEnabled(0));

    select(ui, std::list<BezierPtr> { a, b });
    ui->showMenuForCurve(b);
    EXPECT_EQ(2, opened);
    EXPECT_FALSE(duplicate->isEnabled(0));
    EXPECT_TRUE(linkButton->isEnabled(0));

    select(ui, std::list<BezierPtr> { a });
    ui->showMenuForControlPoint(a->getControlPointAtIndex(0));
    EXPECT_EQ(3, opened);
    EXPECT_TRUE(duplicate->isEnabled(0));
    EXPECT_FALSE(linkButton->isEnabled(0));

    select(ui, std::list<BezierPtr> { a, b });
    ui->showMenuForControlPoint(b->getControlPointAtIndex(0));
    EXPECT_EQ(4, opened);
    EXPECT_FALSE(duplicate->isEnabled(0));
    EXPECT_TRUE(linkButton->isEnabled(0));
}

TEST_F(SplineWarpToolsTest, SplineWarpIsListedInTheTransformMenu)
{
    const PluginsMap& plugins = appPTR->getPluginsList();
    const PluginsMap::const_iterator it = plugins.find(PLUGINID_NATRON_SPLINEWARP);

    ASSERT_TRUE(it != plugins.end());
    ASSERT_FALSE(it->second.empty());
    const Plugin* plugin = *it->second.begin();
    EXPECT_FALSE(plugin->getIsForInternalUseOnly());
    const QStringList grouping = plugin->getGrouping();
    ASSERT_FALSE(grouping.isEmpty());
    EXPECT_EQ(QString::fromUtf8(PLUGIN_GROUP_TRANSFORM), grouping.front());
    EXPECT_TRUE(plugin->getIconFilePath().endsWith(QString::fromUtf8("SplineWarp.png")));
}
