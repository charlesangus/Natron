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

#include "RotoCurveInteract.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <map>
#include <unordered_set>

#include <QLineF>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Bezier.h"
#include "Engine/BezierCP.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetShapeTarget.h"
#include "Engine/OutputSchedulerThread.h"
#include "Engine/OverlayDrawListPen.h"
#include "Engine/OverlayDrawProbe.h"
#include "Engine/OverlaySupport.h"
#include "Engine/PluginActionShortcut.h"
#include "Engine/Project.h"
#include "Engine/RotoContext.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoObjectSelect.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/RotoUndoCommand.h"
#include "Engine/Settings.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/Transform.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_ENTER
RotoCurveInteract::RotoCurveInteract(EffectInstance* host)
    : selectedItems()
    , selectedCps()
    , selectedCpsBbox()
    , showCpsBbox(false)
    , cpsPivot()
    , cpsPivotSet(false)
    , cpsPivotSelection()
    , sketchSamples()
    , closingTangentDrag(false)
    , smoothingInsertedPoint(false)
    , transformMode()
    , builtBezier()
    , bezierBeingDragged()
    , cpBeingDragged()
    , tangentBeingDragged()
    , featherBarBeingDragged()
    , featherBarBeingHovered()
    , click()
    , selectedTool(eRotoToolSelectAll)
    , selectedRole(eRotoRoleSelection)
    , state(eEventStateNone)
    , hoverState(eHoverStateNothing)
    , lastClickPos()
    , lastMousePos()
    , evaluateOnPenUp(false)
    , evaluateOnKeyUp(false)
    , iSelectingwithCtrlA(false)
    , shiftDown(0)
    , ctrlDown(0)
    , ctrlSwitchedMode(false)
    , altDown(0)
    , altPressClaimed(false)
    , featherBarKeepsTangents(false)
    , cloneOffset(0., 0.)
    , mouseCenterOnSizeChange()
    , _host(host)
    , _curvesOverlay()
    , _curvesExtrasOverlay()
    , _curvesOverlayRebuilds(0)
    , _hoverCursor(eCursorDefault)
    , _hoverTangentTests(0)
    , _selectedCpsBoxKey()
    , _selectedCpsBoxWalkPolygons()
    , _selectedCpsBoxPassPolygons()
    , _selectedCpsBoxPassTransformIds()
    , _selectedCpsBoxPassTime(0.)
    , _selectedCpsBoxPassKeyed(false)
    , _selectedCpsBoxPassCurrent(false)
    , _selectedCpsBoxComputes(0)
    , _toolsOverlay()
    , _toolsViewportOverlay()
    , _cloneSourceOverlay()
    , _dragRender()
    , _dragRenderWatch()
    , _dragRenderGesture(0)
    , _curvesOverlaySelection()
    , _curvesOverlaySelectionValid(false)
    , _curvesOverlaySelectionItemsGeneration(0)
    , _curvesOverlaySelectionCpsGeneration(0)
    , _curvesOverlaySelectionShapes()
    , _curvesOverlaySelectionBuilds(0)
{
}

RotoCurveInteract::~RotoCurveInteract()
{
}

// make_shared enabler (because make_shared needs access to the private constructor)
// see https://stackoverflow.com/a/20961251/2607517
struct RotoCurveInteract::MakeSharedEnabler : public RotoCurveInteract {
    MakeSharedEnabler(EffectInstance* host)
        : RotoCurveInteract(host)
    {
    }
};

RotoCurveInteractPtr
RotoCurveInteract::create(EffectInstance* host)
{
    return std::make_shared<RotoCurveInteract::MakeSharedEnabler>(host);
}

NodePtr
RotoCurveInteract::getNode() const
{
    return _host->getNode();
}

RotoCurveContextPtr
RotoCurveInteract::getCurveContext() const
{
    return _host->getNode()->getCurveContext();
}

double
RotoCurveInteract::getCurrentTime() const
{
    return _host->getCurrentTime();
}

std::pair<double, double>
RotoCurveInteract::getPixelScale() const
{
    std::pair<double, double> pixelScale(1., 1.);
    // Scripts and tests drive the pen without a viewer.
    OverlaySupport* viewport = _host->getCurrentViewportForOverlays();
    if (viewport) {
        viewport->getPixelScale(pixelScale.first, pixelScale.second);
    }

    return pixelScale;
}

void
RotoCurveInteract::pushUndoCommand(UndoCommand* command)
{
    _host->pushUndoCommand(command);
}

template <class Cmd>
std::shared_ptr<Cmd>
RotoCurveInteract::getOpenDragCommand(double time) const
{
    std::shared_ptr<Cmd> command = std::dynamic_pointer_cast<Cmd>(_openDragCommand);

    if (!command || !command->isOpenIn(undoGesture.key()) || (command->getTime() != time)) {
        return std::shared_ptr<Cmd>();
    }

    return command;
}

void
RotoCurveInteract::pushDragCommand(const std::shared_ptr<RotoDragUndoCommand>& command)
{
    _openDragCommand = command;
    _host->pushUndoCommand(command);
}

void
RotoCurveInteract::evaluate(bool redraw)
{
    if (redraw) {
        _host->redrawOverlayInteract();
    }
    getCurveContext()->evaluateChange();
    _host->getApp()->triggerAutoSave();
}

void
RotoCurveInteract::autoSaveAndRedraw()
{
    _host->redrawOverlayInteract();
    _host->getApp()->triggerAutoSave();
}

void
RotoCurveInteract::redrawOverlays()
{
    _host->redrawOverlayInteract();
}

namespace {
// A render slower than this stops live renders for the rest of an adaptive drag: the real render must converge within
// 100 ms of the pen.
const double kDragRenderAdaptiveThresholdMs = 100.;

double
dragRenderNowMs()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool
isLiveRenderedDragState(EventStateEnum state)
{
    switch (state) {
    case eEventStateDraggingSelectedControlPoints:
    case eEventStateDraggingControlPoint:
    case eEventStateDraggingLeftTangent:
    case eEventStateDraggingRightTangent:
    case eEventStateDraggingFeatherBar:
    case eEventStateDraggingBBoxTopLeft:
    case eEventStateDraggingBBoxTopRight:
    case eEventStateDraggingBBoxBtmRight:
    case eEventStateDraggingBBoxBtmLeft:
    case eEventStateDraggingBBoxMidTop:
    case eEventStateDraggingBBoxMidBtm:
    case eEventStateDraggingBBoxMidLeft:
    case eEventStateDraggingBBoxMidRight:
        return true;
    default:
        return false;
    }
}
} // anonymous namespace

void
RotoCurveInteract::beginDragRender()
{
    endDragRender();

    RotoDragRenderThrottle::ModeEnum mode = RotoDragRenderThrottle::eModeOnRelease;
    switch (appPTR->getCurrentSettings()->getRotoShapeDragRender()) {
    case Settings::eRotoShapeDragRenderAdaptive:
        mode = RotoDragRenderThrottle::eModeAdaptive;
        break;
    case Settings::eRotoShapeDragRenderAlwaysLive:
        mode = RotoDragRenderThrottle::eModeAlwaysLive;
        break;
    case Settings::eRotoShapeDragRenderOnRelease:
        mode = RotoDragRenderThrottle::eModeOnRelease;
        break;
    }

    // Playback renders the edit as it goes.
    NodePtr node = getNode();
    if (node) {
        std::list<ViewerInstance*> viewers;
        node->hasViewersConnected(&viewers);
        for (std::list<ViewerInstance*>::const_iterator it = viewers.begin(); it != viewers.end(); ++it) {
            if ((*it)->getRenderEngine()->isDoingSequentialRender()) {
                mode = RotoDragRenderThrottle::eModeOnRelease;
                break;
            }
        }
    }

    ++_dragRenderGesture;
    _dragRender.beginGesture(mode, kDragRenderAdaptiveThresholdMs);
}

void
RotoCurveInteract::requestDragRender()
{
    if (!_dragRender.isLive()) {
        return;
    }
    if (!_dragRenderWatch) {
        // From the first edit of a shape drag to pen up, every viewer render requested on this thread is tracked, the
        // ones the GUI copy of the shapes issues as a render ends included: a render started after an edit shows it,
        // so the edit needs no render of its own. Paint strokes never arm it.
        std::weak_ptr<RotoCurveInteract> weakThis = shared_from_this();
        const U64 gesture = _dragRenderGesture;
        _dragRenderWatch = std::make_shared<RenderEndWatch>(
            [weakThis]() {
                RotoCurveInteractPtr self = weakThis.lock();
                if (self) {
                    self->_dragRender.renderStarted(dragRenderNowMs());
                }
            },
            [weakThis, gesture](double elapsedMs) {
                if (!qApp) {
                    return;
                }
                QMetaObject::invokeMethod(qApp, [weakThis, gesture, elapsedMs]() {
                    RotoCurveInteractPtr self = weakThis.lock();
                    if (self) {
                        self->onDragRenderEnded(gesture, elapsedMs);
                    } }, Qt::QueuedConnection);
            });
        RenderEndWatch::setActiveOnThisThread(_dragRenderWatch);
    }
    applyDragRenderAction(_dragRender.edited(dragRenderNowMs()));
}

void
RotoCurveInteract::onDragRenderEnded(U64 gesture,
                                     double elapsedMs)
{
    if ((gesture != _dragRenderGesture) || !_dragRender.isGestureOpen()) {
        return;
    }
    applyDragRenderAction(_dragRender.renderEnded(elapsedMs, dragRenderNowMs()));
}

void
RotoCurveInteract::applyDragRenderAction(RotoDragRenderThrottle::ActionEnum action)
{
    switch (action) {
    case RotoDragRenderThrottle::eActionNone:
        break;
    case RotoDragRenderThrottle::eActionRender: {
        RotoCurveContextPtr context = getCurveContext();
        if (context) {
            context->evaluateChange();
        }
        break;
    }
    case RotoDragRenderThrottle::eActionAbort:
        abortDragRenders();
        break;
    }
}

void
RotoCurveInteract::abortDragRenders()
{
    NodePtr node = getNode();
    if (!node) {
        return;
    }
    // A RotoPaint's neat stroke render lands asynchronously after its pen up and must not be lost to a shape drag.
    RotoContextPtr paintContext = node->getRotoContext();
    if (paintContext && (paintContext->isDoingNeatRender() || paintContext->mustDoNeatRender())) {
        return;
    }
    std::list<ViewerInstance*> viewers;
    node->hasViewersConnected(&viewers);
    for (std::list<ViewerInstance*>::const_iterator it = viewers.begin(); it != viewers.end(); ++it) {
        (*it)->markAllOnGoingRendersAsAborted(false);
    }
}

void
RotoCurveInteract::endDragRender()
{
    if (_dragRenderWatch) {
        RenderEndWatch::setActiveOnThisThread(RenderEndWatchPtr());
        _dragRenderWatch.reset();
    }
    // The renders still running show an older state than the final render that follows.
    if ((_dragRender.endGesture() == RotoDragRenderThrottle::eActionAbort) && evaluateOnPenUp) {
        abortDragRenders();
    }
}

void
RotoCurveInteract::getCurveOverlayColor(const RotoDrawableItemPtr& item,
                                        double color[4]) const
{
    item->getOverlayColor(color);
}

BezierPtr
RotoCurveInteract::nearbyShownBezier(const QPointF& pos,
                                     double tolerance,
                                     int* index,
                                     double* t,
                                     bool* feather,
                                     OverlayHitLookups* lookups) const
{
    return getCurveContext()->isNearbyBezier(
        pos.x(), pos.y(), tolerance, index, t, feather, [this](const BezierPtr& curve) {
            return isCurveShown(curve);
        },
        lookups);
}

bool
RotoCurveInteract::isFeatherVisible() const
{
    KnobButtonPtr b = displayFeatherEnabledButton.lock();

    if (b) {
        return b->getValue();
    } else {
        return true;
    }
}

bool
RotoCurveInteract::isStickySelectionEnabled() const
{
    KnobButtonPtr b = stickySelectionEnabledButton.lock();

    if (b) {
        return b->getValue();
    } else {
        return false;
    }
}

bool
RotoCurveInteract::isBboxClickAnywhereEnabled() const
{
    KnobButtonPtr b = bboxClickAnywhereButton.lock();

    return b ? b->getValue() : false;
}

void
RotoCurveInteract::buildSelectedCp(OverlayDrawListPen& pen,
                                   double time,
                                   const BezierCPPtr& cp,
                                   double x,
                                   double y,
                                   const Transform::Matrix3x3& transform)
{
    /// if the tangent is being dragged, color it
    bool colorLeftTangent = false;
    bool colorRightTangent = false;

    if ((cp == tangentBeingDragged) && ((state == eEventStateDraggingLeftTangent) || (state == eEventStateDraggingRightTangent))) {
        colorLeftTangent = state == eEventStateDraggingLeftTangent ? true : false;
        colorRightTangent = !colorLeftTangent;
    }

    Transform::Point3D leftDeriv, rightDeriv;
    leftDeriv.z = rightDeriv.z = 1.;
    cp->getLeftBezierPointAtTime(true, time, ViewIdx(0), &leftDeriv.x, &leftDeriv.y);
    cp->getRightBezierPointAtTime(true, time, ViewIdx(0), &rightDeriv.x, &rightDeriv.y);
    leftDeriv = Transform::matApplyProjected(transform, leftDeriv);
    rightDeriv = Transform::matApplyProjected(transform, rightDeriv);

    bool drawLeftHandle = leftDeriv.x != x || leftDeriv.y != y;
    bool drawRightHandle = rightDeriv.x != x || rightDeriv.y != y;
    pen.begin(OverlayDrawListPen::eModePoints);
    if (drawLeftHandle) {
        if (colorLeftTangent) {
            pen.color(0.2, 1., 0.);
        }
        pen.vertex(leftDeriv.x, leftDeriv.y);
        if (colorLeftTangent) {
            pen.color(0.85, 0.67, 0.);
        }
    }
    if (drawRightHandle) {
        if (colorRightTangent) {
            pen.color(0.2, 1., 0.);
        }
        pen.vertex(rightDeriv.x, rightDeriv.y);
        if (colorRightTangent) {
            pen.color(0.85, 0.67, 0.);
        }
    }
    pen.end();

    pen.begin(OverlayDrawListPen::eModeLineStrip);
    if (drawLeftHandle) {
        pen.vertex(leftDeriv.x, leftDeriv.y);
    }
    pen.vertex(x, y);
    if (drawRightHandle) {
        pen.vertex(rightDeriv.x, rightDeriv.y);
    }
    pen.end();
} // buildSelectedCp

void
RotoCurveInteract::buildEllipse(OverlayDrawListPen& pen,
                                double x,
                                double y,
                                double radiusX,
                                double radiusY)
{
    // we don't need to be pixel-perfect here, it's just an interact!
    // 40 segments is enough.
    pen.begin(OverlayDrawListPen::eModeLineLoop);
    double m = 2 * 3.14159265358979323846264338327950288419717 / 40.;
    for (int i = 0; i < 40; ++i) {
        double theta = i * m;
        pen.vertex(x + radiusX * std::cos(theta), y + radiusY * std::sin(theta));
    }
    pen.end();
}

KnobButtonPtr
RotoCurveInteract::createResetCloneOffsetKnob(const KnobPagePtr& page)
{
    KnobButtonPtr resetCloneOffset = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamResetCloneOffsetLabel));
    resetCloneOffset->setName(kRotoUIParamResetCloneOffset);
    resetCloneOffset->setHintToolTip(tr(kRotoUIParamResetCloneOffsetHint));
    resetCloneOffset->setEvaluateOnChange(false);
    resetCloneOffset->setSecretByDefault(true);
    resetCloneOffset->setInViewerContextCanHaveShortcut(true);
    resetCloneOffset->setInViewerContextNewLineActivated(true);
    page->addKnob(resetCloneOffset);
    _host->addOverlaySlaveParam(resetCloneOffset);
    resetCloneOffsetButton = resetCloneOffset;

    return resetCloneOffset;
}

bool
RotoCurveInteract::isCloneOffsetDragModifier() const
{
    return ctrlDown && !shiftDown && !altDown;
}

void
RotoCurveInteract::startCloneOffsetDrag(const QPointF& pos)
{
    state = eEventStateDraggingCloneOffset;
    lastClickPos = pos;
    lastMousePos = pos;
}

bool
RotoCurveInteract::dragCloneOffset(double dx,
                                   double dy)
{
    if (state != eEventStateDraggingCloneOffset) {
        return false;
    }
    cloneOffset.first -= dx;
    cloneOffset.second -= dy;

    return true;
}

bool
RotoCurveInteract::isBrushSizeDragModifier() const
{
    return shiftDown && !ctrlDown && !altDown;
}

void
RotoCurveInteract::startBrushSizeDrag(const QPointF& pos)
{
    state = eEventStateDraggingBrushSize;
    mouseCenterOnSizeChange = pos;
}

bool
RotoCurveInteract::dragBrushSize(const KnobDoublePtr& size,
                                 double dx,
                                 double dy)
{
    if (state != eEventStateDraggingBrushSize) {
        return false;
    }
    if (!size) {
        return true;
    }
    double value = size->getValue() + ((dx + dy) / 2.);
    const double step = 0.01;
    value = std::floor(value / step + 0.5) * step;
    size->setValue(std::max(1., value));

    return true;
}

void
RotoCurveInteract::buildCloneSource(OverlayDrawListPen& pen,
                                    const QPointF& centre,
                                    const std::pair<double, double>& offset,
                                    double radius,
                                    double opacity)
{
    const double sourceX = centre.x() + offset.first;
    const double sourceY = centre.y() + offset.second;
    const bool shadow = pen.shadow();

    pen.setShadow(true);
    pen.color(.5 * opacity, .5 * opacity, .5 * opacity);
    pen.lineWidth(1.5);
    pen.begin(OverlayDrawListPen::eModeLines);
    if (state == eEventStateDraggingCloneOffset) {
        pen.vertex(centre.x(), centre.y());
        pen.vertex(sourceX, sourceY);
    }
    pen.vertex(sourceX, sourceY - radius);
    pen.vertex(sourceX, sourceY + radius);
    pen.vertex(sourceX - radius, sourceY);
    pen.vertex(sourceX + radius, sourceY);
    pen.end();

    pen.color(opacity / 2., opacity / 2., opacity / 2.);
    buildEllipse(pen, sourceX, sourceY, radius, radius);
    pen.setShadow(shadow);
}

void
RotoCurveInteract::drawCloneSource(const QPointF& centre,
                                   const std::pair<double, double>& offset,
                                   double radius,
                                   double opacity)
{
    OverlaySupport* overlay = _host->getCurrentViewportForOverlays();
    if (!overlay) {
        return;
    }
    ContentHasher signature;
    signature.appendDouble(centre.x());
    signature.appendDouble(centre.y());
    signature.appendDouble(offset.first);
    signature.appendDouble(offset.second);
    signature.appendDouble(radius);
    signature.appendDouble(opacity);
    signature.appendBool(state == eEventStateDraggingCloneOffset);
    if (OverlayDrawList* list = _cloneSourceOverlay.rebuildFor(signature.finalize())) {
        OverlayDrawListPen pen(list);
        pen.setDeformable(false);
        buildCloneSource(pen, centre, offset, radius, opacity);
    }
    overlay->drawOverlayDrawList(_cloneSourceOverlay.list(), OverlayDrawState());
}

void
RotoCurveInteract::startLifeTimeAtCurrentFrame(const RotoDrawableItemPtr& item)
{
    KnobIntPtr frame = item ? item->getLifeTimeFrameKnob() : KnobIntPtr();
    RotoCurveContextPtr context = getCurveContext();
    if (frame && context) {
        frame->setValue(context->getTimelineCurrentTime());
    }
}

namespace {

// Adds a glyph about (centerX, centerY) from vertices in canonical units at that centre, turned by
// rotate degrees the way glRotatef turns the canonical frame.
void
addRotatedGlyph(OverlayDrawListPen& pen,
                OverlayDrawListPen::ModeEnum mode,
                double centerX,
                double centerY,
                double rotate,
                const std::pair<double, double>& pixelScale,
                std::initializer_list<QPointF> points)
{
    const double a = rotate * 3.14159265358979323846 / 180.;
    const double c = std::cos(a);
    const double s = std::sin(a);

    pen.beginGlyph(mode, centerX, centerY);
    for (const QPointF& p : points) {
        pen.vertex((c * p.x() - s * p.y()) / pixelScale.first, (s * p.x() + c * p.y()) / pixelScale.second);
    }
    pen.end();
}

} // anonymous namespace

void
RotoCurveInteract::buildArrow(OverlayDrawListPen& pen,
                              double centerX,
                              double centerY,
                              double rotate,
                              bool hovered,
                              const std::pair<double, double>& pixelScale)
{
    if (hovered) {
        pen.color(0., 1., 0.);
    } else {
        pen.color(1., 1., 1.);
    }

    double arrowLenght = kTransformArrowLenght * pixelScale.second;
    double arrowWidth = kTransformArrowWidth * pixelScale.second;
    double arrowHeadHeight = 4 * pixelScale.second;

    QPointF bottom(0., -arrowLenght);
    QPointF top(0, arrowLenght);
    /// the arrow head is 4 pixels long and kTransformArrowWidth * 2 large
    pen.lineWidth(1.);
    addRotatedGlyph(pen, OverlayDrawListPen::eModeLines, centerX, centerY, rotate, pixelScale, { top, bottom });
    addRotatedGlyph(pen, OverlayDrawListPen::eModePolygon, centerX, centerY, rotate, pixelScale,
                    { bottom, QPointF(bottom.x() + arrowWidth, bottom.y() + arrowHeadHeight), QPointF(bottom.x() - arrowWidth, bottom.y() + arrowHeadHeight) });
    addRotatedGlyph(pen, OverlayDrawListPen::eModePolygon, centerX, centerY, rotate, pixelScale,
                    { top, QPointF(top.x() - arrowWidth, top.y() - arrowHeadHeight), QPointF(top.x() + arrowWidth, top.y() - arrowHeadHeight) });
}

void
RotoCurveInteract::buildBendedArrow(OverlayDrawListPen& pen,
                                    double centerX,
                                    double centerY,
                                    double rotate,
                                    bool hovered,
                                    const std::pair<double, double>& pixelScale)
{
    if (hovered) {
        pen.color(0., 1., 0.);
    } else {
        pen.color(1., 1., 1.);
    }

    double arrowLenght = kTransformArrowLenght * pixelScale.second;
    double arrowWidth = kTransformArrowWidth * pixelScale.second;
    double arrowHeadHeight = 4 * pixelScale.second;

    /// by default we draw the top left
    QPointF bottom(0., -arrowLenght / 2.);
    QPointF right(arrowLenght / 2., 0.);
    addRotatedGlyph(pen, OverlayDrawListPen::eModeLineStrip, centerX, centerY, rotate, pixelScale, { bottom, QPointF(0., 0.), right });
    addRotatedGlyph(pen, OverlayDrawListPen::eModePolygon, centerX, centerY, rotate, pixelScale,
                    { QPointF(bottom.x(), bottom.y() - arrowHeadHeight), QPointF(bottom.x() - arrowWidth, bottom.y()), QPointF(bottom.x() + arrowWidth, bottom.y()) });
    addRotatedGlyph(pen, OverlayDrawListPen::eModePolygon, centerX, centerY, rotate, pixelScale,
                    { QPointF(right.x() + arrowHeadHeight, right.y()), QPointF(right.x(), right.y() - arrowWidth), QPointF(right.x(), right.y() + arrowWidth) });
}

void
RotoCurveInteract::buildSelectedCpsBBOX(OverlayDrawListPen& pen,
                                        const std::pair<double, double>& pixelScale)
{
    {
        pen.setSmoothLines(true);
        pen.setSmoothPoints(false);

        QPointF topLeft = selectedCpsBbox.topLeft();
        QPointF btmRight = selectedCpsBbox.bottomRight();

        if (hoverState == eHoverStateBbox) {
            pen.color(0.9, 0.5, 0, 1.);
        } else {
            pen.color(0.8, 0.8, 0.8, 1.);
        }
        pen.lineWidth(1.5);
        pen.begin(OverlayDrawListPen::eModeLineLoop);
        pen.vertex(topLeft.x(), btmRight.y());
        pen.vertex(topLeft.x(), topLeft.y());
        pen.vertex(btmRight.x(), topLeft.y());
        pen.vertex(btmRight.x(), btmRight.y());
        pen.end();

        const QPointF pivot = getSelectedCpsPivot();
        const bool pivotMoved = pivot != selectedCpsBbox.center();
        double midX = pivot.x();
        double midY = pivot.y();
        double xHairMidSizeX = kXHairSelectedCpsBox * pixelScale.first;
        double xHairMidSizeY = kXHairSelectedCpsBox * pixelScale.second;
        QLineF selectedCpsCrossHorizLine;
        selectedCpsCrossHorizLine.setLine(midX - xHairMidSizeX, midY, midX + xHairMidSizeX, midY);
        QLineF selectedCpsCrossVertLine;
        selectedCpsCrossVertLine.setLine(midX, midY - xHairMidSizeY, midX, midY + xHairMidSizeY);

        if (pivotMoved) {
            pen.color(0.9, 0.5, 0, 1.);
        }
        pen.lineWidth(1.5);
        pen.begin(OverlayDrawListPen::eModeLines);
        if (pivotMoved) {
            // A placed pivot may sit outside the box, so its cross is not clipped to it.
            pen.vertex(selectedCpsCrossHorizLine.p1().x(), selectedCpsCrossHorizLine.p1().y());
            pen.vertex(selectedCpsCrossHorizLine.p2().x(), selectedCpsCrossHorizLine.p2().y());
            pen.vertex(selectedCpsCrossVertLine.p1().x(), selectedCpsCrossVertLine.p1().y());
            pen.vertex(selectedCpsCrossVertLine.p2().x(), selectedCpsCrossVertLine.p2().y());
        } else {
            pen.vertex(std::max(selectedCpsCrossHorizLine.p1().x(), topLeft.x()), selectedCpsCrossHorizLine.p1().y());
            pen.vertex(std::min(selectedCpsCrossHorizLine.p2().x(), btmRight.x()), selectedCpsCrossHorizLine.p2().y());
            pen.vertex(selectedCpsCrossVertLine.p1().x(), std::max(selectedCpsCrossVertLine.p1().y(), btmRight.y()));
            pen.vertex(selectedCpsCrossVertLine.p2().x(), std::min(selectedCpsCrossVertLine.p2().y(), topLeft.y()));
        }
        pen.end();
        if (pivotMoved) {
            if (hoverState == eHoverStateBbox) {
                pen.color(0.9, 0.5, 0, 1.);
            } else {
                pen.color(0.8, 0.8, 0.8, 1.);
            }
        }

        QPointF midTop((topLeft.x() + btmRight.x()) / 2., topLeft.y());
        QPointF midRight(btmRight.x(), (topLeft.y() + btmRight.y()) / 2.);
        QPointF midBtm((topLeft.x() + btmRight.x()) / 2., btmRight.y());
        QPointF midLeft(topLeft.x(), (topLeft.y() + btmRight.y()) / 2.);

        /// draw the 4 corners points and the 4 mid points
        pen.pointSize(5.);
        pen.begin(OverlayDrawListPen::eModePoints);
        pen.vertex(topLeft.x(), topLeft.y());
        pen.vertex(btmRight.x(), topLeft.y());
        pen.vertex(btmRight.x(), btmRight.y());
        pen.vertex(topLeft.x(), btmRight.y());

        pen.vertex(midTop.x(), midTop.y());
        pen.vertex(midRight.x(), midRight.y());
        pen.vertex(midBtm.x(), midBtm.y());
        pen.vertex(midLeft.x(), midLeft.y());
        pen.end();

        /// now draw the handles to indicate the user he/she can transform the selection rectangle
        /// draw it only if it is not dragged
        bool drawHandles = state != eEventStateDraggingBBoxBtmLeft && state != eEventStateDraggingBBoxBtmRight && state != eEventStateDraggingBBoxTopLeft && state != eEventStateDraggingBBoxTopRight && state != eEventStateDraggingBBoxMidTop
            && state != eEventStateDraggingBBoxMidRight && state != eEventStateDraggingBBoxMidLeft && state != eEventStateDraggingBBoxMidBtm;

        if (drawHandles) {
            double offset = kTransformArrowOffsetFromPoint * pixelScale.first;
            double halfOffset = offset / 2.;
            if (transformMode == eSelectedCpsTransformModeTranslateAndScale) {
                /// draw mid top arrow vertical
                buildArrow(pen, midTop.x(), midTop.y() + offset, 0., hoverState == eHoverStateBboxMidTop, pixelScale);
                /// draw mid right arrow horizontal
                buildArrow(pen, midRight.x() + offset, midRight.y(), 90., hoverState == eHoverStateBboxMidRight, pixelScale);
                /// draw mid btm arrow vertical
                buildArrow(pen, midBtm.x(), midBtm.y() - offset, 0., hoverState == eHoverStateBboxMidBtm, pixelScale);
                /// draw mid left arrow horizontal
                buildArrow(pen, midLeft.x() - offset, midLeft.y(), 90., hoverState == eHoverStateBboxMidLeft, pixelScale);
                /// draw top left arrow rotated
                buildArrow(pen, topLeft.x() - offset, topLeft.y() + offset, 45., hoverState == eHoverStateBboxTopLeft, pixelScale);
                /// draw top right arrow rotated
                buildArrow(pen, btmRight.x() + offset, topLeft.y() + offset, -45., hoverState == eHoverStateBboxTopRight, pixelScale);
                /// draw btm right arrow rotated
                buildArrow(pen, btmRight.x() + offset, btmRight.y() - offset, 45., hoverState == eHoverStateBboxBtmRight, pixelScale);
                /// draw btm left arrow rotated
                buildArrow(pen, topLeft.x() - offset, btmRight.y() - offset, -45., hoverState == eHoverStateBboxBtmLeft, pixelScale);
            } else {
                /// draw mid top arrow horizontal
                buildArrow(pen, midTop.x(), midTop.y() + offset, 90., hoverState == eHoverStateBboxMidTop, pixelScale);
                /// draw mid right arrow vertical
                buildArrow(pen, midRight.x() + offset, midRight.y(), 0., hoverState == eHoverStateBboxMidRight, pixelScale);
                /// draw mid btm arrow horizontal
                buildArrow(pen, midBtm.x(), midBtm.y() - offset, 90., hoverState == eHoverStateBboxMidBtm, pixelScale);
                /// draw mid left arrow vertical
                buildArrow(pen, midLeft.x() - offset, midLeft.y(), 0., hoverState == eHoverStateBboxMidLeft, pixelScale);
                /// draw the top left bended
                buildBendedArrow(pen, topLeft.x() - halfOffset, topLeft.y() + halfOffset, 0., hoverState == eHoverStateBboxTopLeft, pixelScale);
                /// draw the top right bended
                buildBendedArrow(pen, btmRight.x() + halfOffset, topLeft.y() + halfOffset, -90, hoverState == eHoverStateBboxTopRight, pixelScale);
                /// draw the btm right bended
                buildBendedArrow(pen, btmRight.x() + halfOffset, btmRight.y() - halfOffset, -180, hoverState == eHoverStateBboxBtmRight, pixelScale);
                /// draw the btm left bended
                buildBendedArrow(pen, topLeft.x() - halfOffset, btmRight.y() - halfOffset, 90, hoverState == eHoverStateBboxBtmLeft, pixelScale);
            }
        }
    }
} // buildSelectedCpsBBOX

void
RotoCurveInteract::clearSelection()
{
    clearBeziersSelection();
    clearCPSSelection();
}

bool
RotoCurveInteract::hasSelection() const
{
    return !selectedItems.empty() || !selectedCps.empty();
}

void
RotoCurveInteract::clearCPSSelection()
{
    selectedCps.clear();
    showCpsBbox = false;
    transformMode = eSelectedCpsTransformModeTranslateAndScale;
    ctrlSwitchedMode = false;
    selectedCpsBbox.setTopLeft(QPointF(0, 0));
    selectedCpsBbox.setTopRight(QPointF(0, 0));
    _selectedCpsBoxKey.valid = false;
    _selectedCpsBoxPassCurrent = false;
}

void
RotoCurveInteract::clearBeziersSelection()
{
    RotoCurveContextPtr ctx = getCurveContext();

    assert(ctx);
    ctx->clearSelection(RotoItem::eSelectionReasonOverlayInteract);
    selectedItems.clear();
}

bool
RotoCurveInteract::removeItemFromSelection(const RotoDrawableItemPtr& b)
{
    RotoCurveContextPtr ctx = getCurveContext();

    assert(ctx);
    for (SelectedItems::const_iterator fb = selectedItems.begin(); fb != selectedItems.end(); ++fb) {
        if (fb->get() == b.get()) {
            ctx->deselect(*fb, RotoItem::eSelectionReasonOverlayInteract);
            selectedItems.erase(fb);

            return true;
        }
    }

    return false;
}

static void
handleControlPointMaximum(double time,
                          const BezierCP& p,
                          const Transform::Matrix3x3& transform,
                          double* l,
                          double* b,
                          double* r,
                          double* t)
{
    Transform::Point3D pos(0., 0., 1.), left(0., 0., 1.), right(0., 0., 1.);

    p.getPositionAtTime(true, time, ViewIdx(0), &pos.x, &pos.y);
    p.getLeftBezierPointAtTime(true, time, ViewIdx(0), &left.x, &left.y);
    p.getRightBezierPointAtTime(true, time, ViewIdx(0), &right.x, &right.y);
    pos = Transform::matApplyProjected(transform, pos);
    left = Transform::matApplyProjected(transform, left);
    right = Transform::matApplyProjected(transform, right);

    const double x = pos.x, y = pos.y;
    const double xLeft = left.x, yLeft = left.y;
    const double xRight = right.x, yRight = right.y;

    *r = std::max(x, *r);
    *l = std::min(x, *l);

    *r = std::max(xLeft, *r);
    *l = std::min(xLeft, *l);

    *r = std::max(xRight, *r);
    *l = std::min(xRight, *l);

    *t = std::max(y, *t);
    *b = std::min(y, *b);

    *t = std::max(yLeft, *t);
    *b = std::min(yLeft, *b);

    *t = std::max(yRight, *t);
    *b = std::min(yRight, *b);
}

bool
RotoCurveInteract::getRoleForGroup(const KnobGroupPtr& k,
                                   RotoRoleEnum* role) const
{
    bool ret = true;

    if (k == selectToolGroup.lock()) {
        *role = eRotoRoleSelection;
    } else if (k == pointsEditionToolGroup.lock()) {
        *role = eRotoRolePointsEdition;
    } else if (k == bezierEditionToolGroup.lock()) {
        *role = eRotoRoleBezierEdition;
    } else if (objectSelect && (k == objectSelectToolGroup.lock())) {
        *role = eRotoRoleObjectSelect;
    } else {
        ret = false;
    }

    return ret;
}

bool
RotoCurveInteract::getToolForAction(const KnobButtonPtr& k,
                                    RotoToolEnum* tool) const
{
    bool ret = true;

    if (k == selectAllAction.lock()) {
        *tool = eRotoToolSelectAll;
    } else if (k == selectPointsAction.lock()) {
        *tool = eRotoToolSelectPoints;
    } else if (k == selectCurvesAction.lock()) {
        *tool = eRotoToolSelectCurves;
    } else if (k == selectFeatherPointsAction.lock()) {
        *tool = eRotoToolSelectFeatherPoints;
    } else if (k == addPointsAction.lock()) {
        *tool = eRotoToolAddPoints;
    } else if (k == removePointsAction.lock()) {
        *tool = eRotoToolRemovePoints;
    } else if (k == cuspPointsAction.lock()) {
        *tool = eRotoToolCuspPoints;
    } else if (k == smoothPointsAction.lock()) {
        *tool = eRotoToolSmoothPoints;
    } else if (k == openCloseCurveAction.lock()) {
        *tool = eRotoToolOpenCloseCurve;
    } else if (k == removeFeatherAction.lock()) {
        *tool = eRotoToolRemoveFeatherPoints;
    } else if (k == drawBezierAction.lock()) {
        *tool = eRotoToolDrawBezier;
    } else if (k == drawEllipseAction.lock()) {
        *tool = eRotoToolDrawEllipse;
    } else if (k == drawRectangleAction.lock()) {
        *tool = eRotoToolDrawRectangle;
    } else if (k == drawOpenBezierAction.lock()) {
        *tool = eRotoToolOpenBezier;
    } else if (k == drawPointAction.lock()) {
        *tool = eRotoToolDrawPoint;
    } else if (objectSelect && (k == objectSelectAction.lock())) {
        *tool = eRotoToolObjectSelect;
    } else {
        ret = false;
    }

    return ret;
} // RotoCurveInteract::getToolForAction

bool
RotoCurveInteract::onRoleChangedInternal(const KnobGroupPtr& roleGroup)
{
    RotoRoleEnum role;

    if (!getRoleForGroup(roleGroup, &role)) {
        return false;
    }

    // The gui just deactivated this action
    if (!roleGroup->getValue()) {
        return true;
    }

    // Reset the selected control points
    selectedCps.clear();
    showCpsBbox = false;
    transformMode = eSelectedCpsTransformModeTranslateAndScale;
    ctrlSwitchedMode = false;
    selectedCpsBbox.setTopLeft(QPointF(0, 0));
    selectedCpsBbox.setTopRight(QPointF(0, 0));
    _selectedCpsBoxKey.valid = false;
    _selectedCpsBoxPassCurrent = false;

    // Roto action bar
    bool isPaintRole = (role == eRotoRolePaintBrush) || (role == eRotoRoleCloneBrush) || (role == eRotoRoleMergeBrush) || (role == eRotoRoleEffectBrush);
    const bool isObjectRole = (role == eRotoRoleObjectSelect);
    const KnobButtonWPtr rotoButtons[] = {
        autoKeyingEnabledButton, featherLinkEnabledButton, displayFeatherEnabledButton, stickySelectionEnabledButton,
        bboxClickAnywhereButton, rippleEditEnabledButton, addKeyframeButton, removeKeyframeButton, showTransformHandle
    };
    for (const KnobButtonWPtr& button : rotoButtons) {
        if (KnobButtonPtr b = button.lock()) {
            b->setInViewerContextSecret(isPaintRole || isObjectRole);
        }
    }
    refreshRippleEditKnobsVisibility(isPaintRole || isObjectRole);
    if (objectSelect) {
        objectSelect->setActive(isObjectRole);
    }

    selectedRole = role;
    onRoleSelected(role);

    return true;
} // RotoCurveInteract::onRoleChangedInternal

bool
RotoCurveInteract::onToolChangedInternal(const KnobButtonPtr& actionButton)
{
    RotoToolEnum tool;

    if (!getToolForAction(actionButton, &tool)) {
        return false;
    }

    // The gui just deactivated this action
    if (!actionButton->getValue()) {
        return true;
    }

    // Leaving the tool ends the shape it was making: a later click with a drawing tool must start
    // a new shape, not continue or hit this one.
    if (builtBezier && (tool != selectedTool)) {
        if (!builtBezier->isCurveFinished()) {
            builtBezier->setCurveFinished(true);
            clearSelection();
        }
        builtBezier.reset();
    }
    selectedToolAction = actionButton;
    {
        KnobIPtr parentKnob = actionButton->getParentKnob();
        KnobGroupPtr parentGroup = std::dynamic_pointer_cast<KnobGroup>(parentKnob);
        assert(parentGroup);
        selectedToolRole = parentGroup;
        if (parentGroup && (parentGroup == selectToolGroup.lock())) {
            lastSelectToolAction = actionButton;
        }
    }
    selectedTool = tool;
    onToolSelected(actionButton, tool);

    return true;
} // RotoCurveInteract::onToolChangedInternal

KnobPagePtr
RotoCurveInteract::createToolbarKnobs(int toolSet)
{
    KnobPagePtr toolbar = AppManager::createKnob<KnobPage>(_host, std::string(kRotoUIParamToolbar));
    toolbar->setAsToolBar(true);
    toolbar->setEvaluateOnChange(false);
    toolbar->setSecretByDefault(true);
    toolbarPage = toolbar;

    if (toolSet & eRotoCurveToolSetSelection) {
        KnobGroupPtr selectionToolButton = AppManager::createKnob<KnobGroup>(_host, tr(kRotoUIParamSelectionToolButtonLabel));
        selectionToolButton->setName(kRotoUIParamSelectionToolButton);
        selectionToolButton->setAsToolButton(true);
        selectionToolButton->setEvaluateOnChange(false);
        selectionToolButton->setSecretByDefault(true);
        selectionToolButton->setInViewerContextCanHaveShortcut(true);
        selectionToolButton->setIsPersistent(false);
        toolbar->addKnob(selectionToolButton);
        selectToolGroup = selectionToolButton;

        {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamSelectAllToolButtonActionLabel));
            tool->setName(kRotoUIParamSelectAllToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamSelectAllToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(true);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "lucide/mouse-pointer-2.svg");
            tool->setIsPersistent(false);
            selectionToolButton->addKnob(tool);
            selectAllAction = tool;
        }
        {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamSelectPointsToolButtonActionLabel));
            tool->setName(kRotoUIParamSelectPointsToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamSelectPointsToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(false);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "natron/select-points.svg");
            tool->setIsPersistent(false);
            selectionToolButton->addKnob(tool);
            selectPointsAction = tool;
        }
        {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamSelectShapesToolButtonActionLabel));
            tool->setName(kRotoUIParamSelectShapesToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamSelectShapesToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(false);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "natron/select-curves.svg");
            tool->setIsPersistent(false);
            selectionToolButton->addKnob(tool);
            selectCurvesAction = tool;
        }
        {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamSelectFeatherPointsToolButtonActionLabel));
            tool->setName(kRotoUIParamSelectFeatherPointsToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamSelectFeatherPointsToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(false);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "natron/select-feather.svg");
            tool->setIsPersistent(false);
            selectionToolButton->addKnob(tool);
            selectFeatherPointsAction = tool;
        }
    }

    if (toolSet & eRotoCurveToolSetPointsEdition) {
        KnobGroupPtr editPointsToolButton = AppManager::createKnob<KnobGroup>(_host, tr(kRotoUIParamEditPointsToolButtonLabel));
        editPointsToolButton->setName(kRotoUIParamEditPointsToolButton);
        editPointsToolButton->setAsToolButton(true);
        editPointsToolButton->setEvaluateOnChange(false);
        editPointsToolButton->setSecretByDefault(true);
        editPointsToolButton->setInViewerContextCanHaveShortcut(true);
        editPointsToolButton->setIsPersistent(false);
        toolbar->addKnob(editPointsToolButton);
        pointsEditionToolGroup = editPointsToolButton;

        {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamAddPointsToolButtonActionLabel));
            tool->setName(kRotoUIParamAddPointsToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamAddPointsToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(true);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "natron/add-points.svg");
            tool->setIsPersistent(false);
            editPointsToolButton->addKnob(tool);
            addPointsAction = tool;
        }
        {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRemovePointsToolButtonActionLabel));
            tool->setName(kRotoUIParamRemovePointsToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamRemovePointsToolButtonAction));
            tool->setCheckable(true);
            tool->setDefaultValue(false);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "natron/remove-points.svg");
            tool->setIsPersistent(false);
            editPointsToolButton->addKnob(tool);
            removePointsAction = tool;
        }
        {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamCuspPointsToolButtonActionLabel));
            tool->setName(kRotoUIParamCuspPointsToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamCuspPointsToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(false);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "natron/cusp-point.svg");
            tool->setIsPersistent(false);
            editPointsToolButton->addKnob(tool);
            cuspPointsAction = tool;
        }
        {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamSmoothPointsToolButtonActionLabel));
            tool->setName(kRotoUIParamSmoothPointsToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamSmoothPointsToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(false);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "lucide/tangent.svg");
            tool->setIsPersistent(false);
            editPointsToolButton->addKnob(tool);
            smoothPointsAction = tool;
        }
        {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamOpenCloseCurveToolButtonActionLabel));
            tool->setName(kRotoUIParamOpenCloseCurveToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamOpenCloseCurveToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(false);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "natron/open-close-curve.svg");
            tool->setIsPersistent(false);
            editPointsToolButton->addKnob(tool);
            openCloseCurveAction = tool;
        }

        {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRemoveFeatherToolButtonActionLabel));
            tool->setName(kRotoUIParamRemoveFeatherToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamRemoveFeatherToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(false);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "natron/remove-feather.svg");
            tool->setIsPersistent(false);
            editPointsToolButton->addKnob(tool);
            removeFeatherAction = tool;
        }
    }

    if (toolSet & eRotoCurveToolSetShapesDrawing) {
        KnobGroupPtr editBezierToolButton = AppManager::createKnob<KnobGroup>(_host, tr(kRotoUIParamBezierEditionToolButtonLabel));
        editBezierToolButton->setName(kRotoUIParamBezierEditionToolButton);
        editBezierToolButton->setAsToolButton(true);
        editBezierToolButton->setEvaluateOnChange(false);
        editBezierToolButton->setSecretByDefault(true);
        editBezierToolButton->setInViewerContextCanHaveShortcut(true);
        editBezierToolButton->setIsPersistent(false);
        toolbar->addKnob(editBezierToolButton);
        bezierEditionToolGroup = editBezierToolButton;

        {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamDrawBezierToolButtonActionLabel));
            tool->setName(kRotoUIParamDrawBezierToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamDrawBezierToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(true);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "lucide/pen-tool.svg");
            tool->setIsPersistent(false);
            editBezierToolButton->addKnob(tool);
            drawBezierAction = tool;
        }

        {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamDrawEllipseToolButtonActionLabel));
            tool->setName(kRotoUIParamDrawEllipseToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamDrawEllipseToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(false);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "natron/ellipse-handles.svg");
            tool->setIsPersistent(false);
            editBezierToolButton->addKnob(tool);
            drawEllipseAction = tool;
        }

        {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamDrawRectangleToolButtonActionLabel));
            tool->setName(kRotoUIParamDrawRectangleToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamDrawRectangleToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(false);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "natron/rectangle-handles.svg");
            tool->setIsPersistent(false);
            editBezierToolButton->addKnob(tool);
            drawRectangleAction = tool;
        }

        if (toolSet & eRotoCurveToolSetOpenBezier) {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamOpenBezierToolButtonActionLabel));
            tool->setName(kRotoUIParamOpenBezierToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamOpenBezierToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(false);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "lucide/spline.svg");
            tool->setIsPersistent(false);
            editBezierToolButton->addKnob(tool);
            drawOpenBezierAction = tool;
        }

        if (toolSet & eRotoCurveToolSetPoint) {
            KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamPointToolButtonActionLabel));
            tool->setName(kRotoUIParamPointToolButtonAction);
            tool->setHintToolTip(tr(kRotoUIParamPointToolButtonActionHint));
            tool->setCheckable(true);
            tool->setDefaultValue(false);
            tool->setSecretByDefault(true);
            tool->setEvaluateOnChange(false);
            tool->setIconLabel(NATRON_ICONS_PATH "lucide/locate-fixed.svg");
            tool->setIsPersistent(false);
            editBezierToolButton->addKnob(tool);
            drawPointAction = tool;
        }
    }

    if (toolSet & eRotoCurveToolSetObjectSelect) {
        KnobGroupPtr objectToolButton = AppManager::createKnob<KnobGroup>(_host, tr(kRotoUIParamObjectSelectToolButtonLabel));
        objectToolButton->setName(kRotoUIParamObjectSelectToolButton);
        objectToolButton->setAsToolButton(true);
        objectToolButton->setEvaluateOnChange(false);
        objectToolButton->setSecretByDefault(true);
        objectToolButton->setInViewerContextCanHaveShortcut(true);
        objectToolButton->setIsPersistent(false);
        toolbar->addKnob(objectToolButton);
        objectSelectToolGroup = objectToolButton;

        KnobButtonPtr tool = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamObjectSelectToolButtonActionLabel));
        tool->setName(kRotoUIParamObjectSelectToolButtonAction);
        tool->setHintToolTip(tr(kRotoUIParamObjectSelectToolButtonActionHint));
        tool->setCheckable(true);
        tool->setDefaultValue(true);
        tool->setSecretByDefault(true);
        tool->setEvaluateOnChange(false);
        tool->setIconLabel(NATRON_ICONS_PATH "lucide/scan-search.svg");
        tool->setIsPersistent(false);
        objectToolButton->addKnob(tool);
        objectSelectAction = tool;

        objectSelect.reset(new RotoObjectSelect(this));
        objectSelect->setToolButton(tool);
    }

    return toolbar;
} // RotoCurveInteract::createToolbarKnobs

void
RotoCurveInteract::createViewerButtonKnobs(const KnobPagePtr& page)
{
    KnobButtonPtr autoKeyingEnabled = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamAutoKeyingEnabledLabel));
    autoKeyingEnabled->setName(kRotoUIParamAutoKeyingEnabled);
    autoKeyingEnabled->setHintToolTip(tr(kRotoUIParamAutoKeyingEnabledHint));
    autoKeyingEnabled->setEvaluateOnChange(false);
    autoKeyingEnabled->setCheckable(true);
    autoKeyingEnabled->setDefaultValue(true);
    autoKeyingEnabled->setSecretByDefault(true);
    autoKeyingEnabled->setInViewerContextCanHaveShortcut(true);
    autoKeyingEnabled->setIconLabel(NATRON_ICONS_PATH "lucide/timer.svg");
    page->addKnob(autoKeyingEnabled);
    autoKeyingEnabledButton = autoKeyingEnabled;

    KnobButtonPtr featherLinkEnabled = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamFeatherLinkEnabledLabel));
    featherLinkEnabled->setName(kRotoUIParamFeatherLinkEnabled);
    featherLinkEnabled->setCheckable(true);
    featherLinkEnabled->setEvaluateOnChange(false);
    featherLinkEnabled->setDefaultValue(true);
    featherLinkEnabled->setSecretByDefault(true);
    featherLinkEnabled->setInViewerContextCanHaveShortcut(true);
    featherLinkEnabled->setHintToolTip(tr(kRotoUIParamFeatherLinkEnabledHint));
    featherLinkEnabled->setIconLabel(NATRON_ICONS_PATH "lucide/link.svg");
    page->addKnob(featherLinkEnabled);
    featherLinkEnabledButton = featherLinkEnabled;

    KnobButtonPtr displayFeatherEnabled = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamDisplayFeatherLabel));
    displayFeatherEnabled->setName(kRotoUIParamDisplayFeather);
    displayFeatherEnabled->setHintToolTip(tr(kRotoUIParamDisplayFeatherHint));
    displayFeatherEnabled->setEvaluateOnChange(false);
    displayFeatherEnabled->setCheckable(true);
    displayFeatherEnabled->setDefaultValue(true);
    displayFeatherEnabled->setSecretByDefault(true);
    displayFeatherEnabled->setInViewerContextCanHaveShortcut(true);
    _host->addOverlaySlaveParam(displayFeatherEnabled);
    displayFeatherEnabled->setIconLabel(NATRON_ICONS_PATH "lucide/feather.svg");
    page->addKnob(displayFeatherEnabled);
    displayFeatherEnabledButton = displayFeatherEnabled;

    KnobButtonPtr stickySelection = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamStickySelectionEnabledLabel));
    stickySelection->setName(kRotoUIParamStickySelectionEnabled);
    stickySelection->setHintToolTip(tr(kRotoUIParamStickySelectionEnabledHint));
    stickySelection->setEvaluateOnChange(false);
    stickySelection->setCheckable(true);
    stickySelection->setDefaultValue(false);
    stickySelection->setSecretByDefault(true);
    stickySelection->setInViewerContextCanHaveShortcut(true);
    stickySelection->setIconLabel(NATRON_ICONS_PATH "lucide/pin.svg");
    page->addKnob(stickySelection);
    stickySelectionEnabledButton = stickySelection;

    KnobButtonPtr bboxClickAnywhere = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamStickyBboxLabel));
    bboxClickAnywhere->setName(kRotoUIParamStickyBbox);
    bboxClickAnywhere->setHintToolTip(tr(kRotoUIParamStickyBboxHint));
    bboxClickAnywhere->setEvaluateOnChange(false);
    bboxClickAnywhere->setCheckable(true);
    bboxClickAnywhere->setDefaultValue(false);
    bboxClickAnywhere->setSecretByDefault(true);
    bboxClickAnywhere->setInViewerContextCanHaveShortcut(true);
    bboxClickAnywhere->setIconLabel(NATRON_ICONS_PATH "lucide/square-mouse-pointer.svg");
    page->addKnob(bboxClickAnywhere);
    bboxClickAnywhereButton = bboxClickAnywhere;

    KnobButtonPtr rippleEditEnabled = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRippleEditLabel));
    rippleEditEnabled->setName(kRotoUIParamRippleEdit);
    rippleEditEnabled->setHintToolTip(tr(kRotoUIParamRippleEditLabelHint));
    rippleEditEnabled->setEvaluateOnChange(false);
    rippleEditEnabled->setCheckable(true);
    rippleEditEnabled->setDefaultValue(false);
    rippleEditEnabled->setSecretByDefault(true);
    rippleEditEnabled->setInViewerContextCanHaveShortcut(true);
    rippleEditEnabled->setIconLabel(NATRON_ICONS_PATH "lucide/waves-horizontal.svg");
    page->addKnob(rippleEditEnabled);
    rippleEditEnabledButton = rippleEditEnabled;

    KnobChoicePtr rippleEditMode = AppManager::createKnob<KnobChoice>(_host, tr(kRotoUIParamRippleEditModeLabel));
    rippleEditMode->setName(kRotoUIParamRippleEditMode);
    rippleEditMode->setHintToolTip(tr(kRotoUIParamRippleEditModeHint));
    rippleEditMode->setEvaluateOnChange(false);
    rippleEditMode->setSecretByDefault(true);
    {
        std::vector<ChoiceOption> choices;
        choices.push_back(ChoiceOption("all", tr("All").toStdString(), tr("Ripple to every keyframe").toStdString()));
        choices.push_back(ChoiceOption("fromStart", tr("From Start").toStdString(), tr("Ripple to the keyframes from the first one to the current frame").toStdString()));
        choices.push_back(ChoiceOption("toEnd", tr("To End").toStdString(), tr("Ripple to the keyframes from the current frame to the last one").toStdString()));
        choices.push_back(ChoiceOption("range", tr("Range").toStdString(), tr("Ripple to the keyframes inside the ripple range").toStdString()));
        rippleEditMode->populateChoices(choices);
    }
    rippleEditMode->setDefaultValue(0);
    page->addKnob(rippleEditMode);
    rippleEditModeChoice = rippleEditMode;

    KnobIntPtr rippleRangeStart = AppManager::createKnob<KnobInt>(_host, tr(kRotoUIParamRippleRangeStartLabel));
    rippleRangeStart->setName(kRotoUIParamRippleRangeStart);
    rippleRangeStart->setInViewerContextLabel(tr("Start"));
    rippleRangeStart->setHintToolTip(tr(kRotoUIParamRippleRangeStartHint));
    rippleRangeStart->setEvaluateOnChange(false);
    rippleRangeStart->setSecretByDefault(true);
    rippleRangeStart->setDefaultValue(1);
    rippleRangeStart->disableSlider();
    page->addKnob(rippleRangeStart);
    rippleRangeStartSpinBox = rippleRangeStart;

    KnobIntPtr rippleRangeEnd = AppManager::createKnob<KnobInt>(_host, tr(kRotoUIParamRippleRangeEndLabel));
    rippleRangeEnd->setName(kRotoUIParamRippleRangeEnd);
    rippleRangeEnd->setInViewerContextLabel(tr("End"));
    rippleRangeEnd->setHintToolTip(tr(kRotoUIParamRippleRangeEndHint));
    rippleRangeEnd->setEvaluateOnChange(false);
    rippleRangeEnd->setSecretByDefault(true);
    rippleRangeEnd->setDefaultValue(100);
    rippleRangeEnd->disableSlider();
    page->addKnob(rippleRangeEnd);
    rippleRangeEndSpinBox = rippleRangeEnd;

    KnobButtonPtr addKeyframe = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamAddKeyFrameLabel));
    addKeyframe->setName(kRotoUIParamAddKeyFrame);
    addKeyframe->setEvaluateOnChange(false);
    addKeyframe->setHintToolTip(tr(kRotoUIParamAddKeyFrameHint));
    addKeyframe->setSecretByDefault(true);
    addKeyframe->setInViewerContextCanHaveShortcut(true);
    addKeyframe->setIconLabel(NATRON_ICONS_PATH "lucide/diamond-plus.svg");
    page->addKnob(addKeyframe);
    addKeyframeButton = addKeyframe;

    KnobButtonPtr removeKeyframe = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRemoveKeyframeLabel));
    removeKeyframe->setName(kRotoUIParamRemoveKeyframe);
    removeKeyframe->setHintToolTip(tr(kRotoUIParamRemoveKeyframeHint));
    removeKeyframe->setEvaluateOnChange(false);
    removeKeyframe->setSecretByDefault(true);
    removeKeyframe->setInViewerContextCanHaveShortcut(true);
    removeKeyframe->setIconLabel(NATRON_ICONS_PATH "lucide/diamond-minus.svg");
    page->addKnob(removeKeyframe);
    removeKeyframeButton = removeKeyframe;

    KnobButtonPtr showTransform = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamShowTransformLabel));
    showTransform->setName(kRotoUIParamShowTransform);
    showTransform->setHintToolTip(tr(kRotoUIParamShowTransformHint));
    showTransform->setEvaluateOnChange(false);
    showTransform->setSecretByDefault(true);
    showTransform->setCheckable(true);
    showTransform->setDefaultValue(true);
    showTransform->setInViewerContextCanHaveShortcut(true);
    showTransform->setInViewerContextNewLineActivated(true);
    showTransform->setIconLabel(NATRON_ICONS_PATH "lucide/move.svg");
    page->addKnob(showTransform);
    _host->addOverlaySlaveParam(showTransform);
    showTransformHandle = showTransform;

    _host->addKnobToViewerUI(autoKeyingEnabled);
    _host->addKnobToViewerUI(featherLinkEnabled);
    _host->addKnobToViewerUI(displayFeatherEnabled);
    _host->addKnobToViewerUI(stickySelection);
    _host->addKnobToViewerUI(bboxClickAnywhere);
    _host->addKnobToViewerUI(rippleEditEnabled);
    _host->addKnobToViewerUI(rippleEditMode);
    _host->addKnobToViewerUI(rippleRangeStart);
    _host->addKnobToViewerUI(rippleRangeEnd);
    _host->addKnobToViewerUI(addKeyframe);
    _host->addKnobToViewerUI(removeKeyframe);
    _host->addKnobToViewerUI(showTransform);
} // RotoCurveInteract::createViewerButtonKnobs

void
RotoCurveInteract::createObjectSelectKnobs(const KnobPagePtr& page)
{
    if (objectSelect) {
        objectSelect->createKnobs(page);
    }
}

void
RotoCurveInteract::onHostInputChanged()
{
    if (objectSelect) {
        objectSelect->refreshSourceState();
    }
}

void
RotoCurveInteract::onHostEffectCreated(const CreateNodeArgs& args)
{
    if (objectSelect) {
        objectSelect->onEffectCreated(args);
    }
}

void
RotoCurveInteract::createRightClickMenuKnobs(const KnobPagePtr& page)
{
    KnobChoicePtr rightClickMenu = AppManager::createKnob<KnobChoice>(_host, tr(kRotoUIParamRightClickMenuLabel));
    rightClickMenu->setName(kRotoUIParamRightClickMenu);
    rightClickMenu->setSecretByDefault(true);
    rightClickMenu->setEvaluateOnChange(false);
    page->addKnob(rightClickMenu);
    rightClickMenuKnob = rightClickMenu;
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionRemoveItemsLabel));
        action->setName(kRotoUIParamRightClickMenuActionRemoveItems);
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        removeItemsMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionCuspItemsLabel));
        action->setName(kRotoUIParamRightClickMenuActionCuspItems);
        action->setEvaluateOnChange(false);
        action->setSecretByDefault(true);
        action->setInViewerContextCanHaveShortcut(true);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        cuspItemMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionSmoothItemsLabel));
        action->setName(kRotoUIParamRightClickMenuActionSmoothItems);
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        smoothItemMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionRemoveItemsFeatherLabel));
        action->setName(kRotoUIParamRightClickMenuActionRemoveItemsFeather);
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        removeItemFeatherMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionIncreaseFeatherLabel));
        action->setName(kRotoUIParamRightClickMenuActionIncreaseFeather);
        action->setHintToolTip(tr(kRotoUIParamRightClickMenuActionIncreaseFeatherHint));
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        increaseFeatherMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionIncreaseFeatherKeepTangentsLabel));
        action->setName(kRotoUIParamRightClickMenuActionIncreaseFeatherKeepTangents);
        action->setHintToolTip(tr(kRotoUIParamRightClickMenuActionIncreaseFeatherKeepTangentsHint));
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        increaseFeatherKeepTangentsMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionNudgeBottomLabel));
        action->setName(kRotoUIParamRightClickMenuActionNudgeBottom);
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        nudgeBottomMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionNudgeLeftLabel));
        action->setName(kRotoUIParamRightClickMenuActionNudgeLeft);
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        nudgeLeftMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionNudgeTopLabel));
        action->setName(kRotoUIParamRightClickMenuActionNudgeTop);
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        nudgeTopMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionNudgeRightLabel));
        action->setName(kRotoUIParamRightClickMenuActionNudgeRight);
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        nudgeRightMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionShowInCurveEditorLabel));
        action->setName(kRotoUIParamRightClickMenuActionShowInCurveEditor);
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        page->addKnob(action);
        showInCurveEditorMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionRemoveFromCurveEditorLabel));
        action->setName(kRotoUIParamRightClickMenuActionRemoveFromCurveEditor);
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        page->addKnob(action);
        removeFromCurveEditorMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionSelectAllLabel));
        action->setName(kRotoUIParamRightClickMenuActionSelectAll);
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        page->addKnob(action);
        selectAllMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionOpenCloseLabel));
        action->setName(kRotoUIParamRightClickMenuActionOpenClose);
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        openCloseMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionLockShapesLabel));
        action->setName(kRotoUIParamRightClickMenuActionLockShapes);
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setInViewerContextCanHaveShortcut(true);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        lockShapeMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionLinkToTrackLabel));
        action->setName(kRotoUIParamRightClickMenuActionLinkToTrack);
        action->setHintToolTip(tr(kRotoUIParamRightClickMenuActionLinkToTrackHint));
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        linkToTrackMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionUnlinkTrackLabel));
        action->setName(kRotoUIParamRightClickMenuActionUnlinkTrack);
        action->setHintToolTip(tr(kRotoUIParamRightClickMenuActionUnlinkTrackHint));
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        unlinkTrackMenuAction = action;
    }
    {
        KnobButtonPtr action = AppManager::createKnob<KnobButton>(_host, tr(kRotoUIParamRightClickMenuActionUnlinkTrackAndBakeLabel));
        action->setName(kRotoUIParamRightClickMenuActionUnlinkTrackAndBake);
        action->setHintToolTip(tr(kRotoUIParamRightClickMenuActionUnlinkTrackAndBakeHint));
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        _host->addOverlaySlaveParam(action);
        page->addKnob(action);
        unlinkTrackAndBakeMenuAction = action;
    }
} // RotoCurveInteract::createRightClickMenuKnobs

void
RotoCurveInteract::connectToCurveContext()
{
    RotoCurveContextPtr ctx = getCurveContext();
    assert(ctx);
    std::weak_ptr<RotoCurveInteract> weakThis = shared_from_this();

    QObject::connect(ctx.get(), &RotoCurveContext::refreshViewerOverlays, _host, [weakThis]() {
        if (RotoCurveInteractPtr ui = weakThis.lock()) {
            ui->redrawOverlays();
        }
    });
    QObject::connect(ctx.get(), &RotoCurveContext::selectionChanged, _host, [weakThis](int reason) {
        if (RotoCurveInteractPtr ui = weakThis.lock()) {
            ui->onCurveSelectionChanged(reason);
        }
    });
    QObject::connect(ctx.get(), &RotoCurveContext::itemLockedChanged, _host, [weakThis](int reason) {
        if (RotoCurveInteractPtr ui = weakThis.lock()) {
            ui->onCurveLockedChanged(reason);
        }
    });
}

void
RotoCurveInteract::onCurveSelectionChanged(int reason)
{
    if ((RotoItem::SelectionReasonEnum)reason != RotoItem::eSelectionReasonOverlayInteract) {
        selectedItems = getCurveContext()->getSelectedCurves();
        // A point stays selected only with its shape: a viewer pick of a point selects its shape too,
        // so once the panel deselects the shape its points would otherwise still drive point actions.
        bool cpsChanged = false;
        std::unordered_set<const RotoDrawableItem*> selectedShapes;
        for (const RotoDrawableItemPtr& item : selectedItems) {
            selectedShapes.insert(item.get());
        }
        for (auto it = selectedCps.begin(); it != selectedCps.end();) {
            const BezierCPPtr& point = it->first->isFeatherPoint() ? it->second : it->first;
            const BezierPtr bezier = point ? point->getBezier() : BezierPtr();
            if (!bezier || (selectedShapes.count(bezier.get()) == 0)) {
                it = selectedCps.erase(it);
                cpsChanged = true;
            } else {
                ++it;
            }
        }
        if (cpsChanged) {
            computeSelectedCpsBBOX();
        }
        redrawOverlays();
    }
}

void
RotoCurveInteract::onCurveLockedChanged(int reason)
{
    RotoItemPtr item = getCurveContext()->getLastItemLocked();

    if (item && ((RotoItem::SelectionReasonEnum)reason != RotoItem::eSelectionReasonOverlayInteract)) {
        bool changed = false;
        onCurveLockedChangedRecursive(item, &changed);
        if (changed) {
            redrawOverlays();
        }
    }
}

void
RotoCurveInteract::refreshAfterTimeChanged(double time)
{
    computeSelectedCpsBBOX();
    if (objectSelect) {
        objectSelect->onTimeChanged(time);
    }
}

void
RotoCurveInteract::getViewerButtonShortcuts(std::list<PluginActionShortcut>* shortcuts)
{
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamAutoKeyingEnabled, kRotoUIParamAutoKeyingEnabledLabel));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamFeatherLinkEnabled, kRotoUIParamFeatherLinkEnabledLabel));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamDisplayFeather, kRotoUIParamDisplayFeatherLabel));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamStickySelectionEnabled, kRotoUIParamStickySelectionEnabledLabel));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamStickyBbox, kRotoUIParamStickyBboxLabel));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRippleEdit, kRotoUIParamRippleEditLabel));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamAddKeyFrame, kRotoUIParamAddKeyFrameLabel));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRemoveKeyframe, kRotoUIParamRemoveKeyframeLabel));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamShowTransform, kRotoUIParamShowTransformLabel, Key_T));
}

void
RotoCurveInteract::getToolbarShortcuts(int toolSet,
                                       std::list<PluginActionShortcut>* shortcuts)
{
    if (toolSet & eRotoCurveToolSetSelection) {
        shortcuts->push_back(PluginActionShortcut(kRotoUIParamSelectionToolButton, kRotoUIParamSelectionToolButtonLabel, Key_Q));
    }
    if (toolSet & eRotoCurveToolSetPointsEdition) {
        // D belongs to the dodge/burn group; this group has no default key.
        shortcuts->push_back(PluginActionShortcut(kRotoUIParamEditPointsToolButton, kRotoUIParamEditPointsToolButtonLabel));
    }
    if (toolSet & eRotoCurveToolSetShapesDrawing) {
        shortcuts->push_back(PluginActionShortcut(kRotoUIParamBezierEditionToolButton, kRotoUIParamBezierEditionToolButtonLabel, Key_V));
    }
    if (toolSet & eRotoCurveToolSetObjectSelect) {
        shortcuts->push_back(PluginActionShortcut(kRotoUIParamObjectSelectToolButton, kRotoUIParamObjectSelectToolButtonLabel, Key_O));
    }
}

void
RotoCurveInteract::getRightClickMenuShortcuts(std::list<PluginActionShortcut>* shortcuts)
{
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionRemoveItems, kRotoUIParamRightClickMenuActionRemoveItemsLabel, Key_BackSpace));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionCuspItems, kRotoUIParamRightClickMenuActionCuspItemsLabel, Key_Z, eKeyboardModifierShift));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionSmoothItems, kRotoUIParamRightClickMenuActionSmoothItemsLabel, Key_Z));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionRemoveItemsFeather, kRotoUIParamRightClickMenuActionRemoveItemsFeatherLabel, Key_E, eKeyboardModifierShift));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionIncreaseFeather, kRotoUIParamRightClickMenuActionIncreaseFeatherLabel, Key_E));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionIncreaseFeatherKeepTangents, kRotoUIParamRightClickMenuActionIncreaseFeatherKeepTangentsLabel, Key_E, eKeyboardModifierAlt));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionNudgeLeft, kRotoUIParamRightClickMenuActionNudgeLeftLabel, Key_4, eKeyboardModifierKeypad));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionNudgeBottom, kRotoUIParamRightClickMenuActionNudgeBottomLabel, Key_2, eKeyboardModifierKeypad));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionNudgeTop, kRotoUIParamRightClickMenuActionNudgeTopLabel, Key_8, eKeyboardModifierKeypad));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionNudgeRight, kRotoUIParamRightClickMenuActionNudgeRightLabel, Key_6, eKeyboardModifierKeypad));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionSelectAll, kRotoUIParamRightClickMenuActionSelectAllLabel, Key_A, eKeyboardModifierControl));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionOpenClose, kRotoUIParamRightClickMenuActionOpenCloseLabel, Key_Return));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionLockShapes, kRotoUIParamRightClickMenuActionLockShapesLabel, Key_L, eKeyboardModifierShift));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionShowInCurveEditor, kRotoUIParamRightClickMenuActionShowInCurveEditorLabel));
    shortcuts->push_back(PluginActionShortcut(kRotoUIParamRightClickMenuActionRemoveFromCurveEditor, kRotoUIParamRightClickMenuActionRemoveFromCurveEditorLabel));
}

void
RotoCurveInteract::refreshRippleEditKnobsVisibility(bool isPaintRole)
{
    KnobChoicePtr mode = rippleEditModeChoice.lock();
    if (!mode) {
        return;
    }
    mode->setInViewerContextSecret(isPaintRole);
    bool showRange = !isPaintRole && (mode->getValue() == eRippleEditModeRange);
    if (KnobIntPtr start = rippleRangeStartSpinBox.lock()) {
        start->setInViewerContextSecret(!showRange);
    }
    if (KnobIntPtr end = rippleRangeEndSpinBox.lock()) {
        end->setInViewerContextSecret(!showRange);
    }
}

bool
RotoCurveInteract::onKnobChanged(KnobI* k,
                                 double time,
                                 bool* ret)
{
    RotoCurveContextPtr ctx = getCurveContext();

    *ret = true;
    KnobIPtr kShared = k->shared_from_this();
    KnobButtonPtr isBtn = std::dynamic_pointer_cast<KnobButton>(kShared);
    KnobGroupPtr isGrp = std::dynamic_pointer_cast<KnobGroup>(kShared);
    if (objectSelect && objectSelect->onKnobChanged(k)) {
        return true;
    }
    // Backspace and Enter reach the tool as these menu actions' shortcuts.
    if (objectSelect && (selectedTool == eRotoToolObjectSelect)) {
        if (k == removeItemsMenuAction.lock().get()) {
            *ret = objectSelect->removeLastPrompt();

            return true;
        } else if (k == openCloseMenuAction.lock().get()) {
            *ret = objectSelect->commit();

            return true;
        }
    }
    if (isBtn && onToolChangedInternal(isBtn)) {
        return true;
    } else if (isGrp && onRoleChangedInternal(isGrp)) {
        return true;
    } else if (k == featherLinkEnabledButton.lock().get()) {
        ctx->onFeatherLinkChanged(featherLinkEnabledButton.lock()->getValue());
    } else if (k == autoKeyingEnabledButton.lock().get()) {
        ctx->onAutoKeyingChanged(autoKeyingEnabledButton.lock()->getValue());
    } else if (k == rippleEditEnabledButton.lock().get()) {
        ctx->onRippleEditChanged(rippleEditEnabledButton.lock()->getValue());
        redrawOverlays();
    } else if (k == rippleEditModeChoice.lock().get()) {
        int mode = rippleEditModeChoice.lock()->getValue();
        ctx->setRippleEditMode((mode >= eRippleEditModeAll && mode <= eRippleEditModeRange) ? (RippleEditModeEnum)mode : eRippleEditModeAll);
        bool isPaintRole = (selectedRole == eRotoRolePaintBrush) || (selectedRole == eRotoRoleCloneBrush) || (selectedRole == eRotoRoleMergeBrush) || (selectedRole == eRotoRoleEffectBrush);
        refreshRippleEditKnobsVisibility(isPaintRole || (selectedRole == eRotoRoleObjectSelect));
    } else if ((k == rippleRangeStartSpinBox.lock().get()) || (k == rippleRangeEndSpinBox.lock().get())) {
        ctx->setRippleEditRange(rippleRangeStartSpinBox.lock()->getValue(), rippleRangeEndSpinBox.lock()->getValue());
    } else if (k == addKeyframeButton.lock().get()) {
        for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
            Bezier* isBezier = dynamic_cast<Bezier*>(it->get());
            if (!isBezier) {
                continue;
            }
            isBezier->setKeyframe(time);
        }
        getCurveContext()->evaluateChange();
    } else if (k == removeKeyframeButton.lock().get()) {
        for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
            Bezier* isBezier = dynamic_cast<Bezier*>(it->get());
            if (!isBezier) {
                continue;
            }
            isBezier->removeKeyframe(time);
        }
        getCurveContext()->evaluateChange();
    } else if (k == removeItemsMenuAction.lock().get()) {
        /// if control points are selected, delete them, otherwise delete the selected beziers
        if (!selectedCps.empty()) {
            pushUndoCommand(new RemovePointUndoCommand(shared_from_this(), selectedCps.list()));
        } else if (!selectedItems.empty()) {
            pushUndoCommand(new RemoveCurveUndoCommand(shared_from_this(), selectedItems.list()));
        }
    } else if (k == smoothItemMenuAction.lock().get()) {
        if (!smoothSelectedCurve()) {
            *ret = false;
        }
    } else if (k == cuspItemMenuAction.lock().get()) {
        if (!cuspSelectedCurve()) {
            *ret = false;
        }
    } else if (k == removeItemFeatherMenuAction.lock().get()) {
        if (!removeFeatherForSelectedCurve()) {
            *ret = false;
        }
    } else if (k == increaseFeatherMenuAction.lock().get()) {
        if (!increaseFeatherForSelection(false)) {
            *ret = false;
        }
    } else if (k == increaseFeatherKeepTangentsMenuAction.lock().get()) {
        if (!increaseFeatherForSelection(true)) {
            *ret = false;
        }
    } else if (k == linkToTrackMenuAction.lock().get()) {
        if (!linkSelectedPointsToTrack(time)) {
            *ret = false;
        }
    } else if (k == unlinkTrackMenuAction.lock().get()) {
        if (!unlinkSelectedPoints(false)) {
            *ret = false;
        }
    } else if (k == unlinkTrackAndBakeMenuAction.lock().get()) {
        if (!unlinkSelectedPoints(true)) {
            *ret = false;
        }
    } else if (k == nudgeLeftMenuAction.lock().get()) {
        if (!moveSelectedCpsWithKeyArrows(-1, 0)) {
            *ret = false;
        }
    } else if (k == nudgeRightMenuAction.lock().get()) {
        if (!moveSelectedCpsWithKeyArrows(1, 0)) {
            *ret = false;
        }
    } else if (k == nudgeBottomMenuAction.lock().get()) {
        if (!moveSelectedCpsWithKeyArrows(0, -1)) {
            *ret = false;
        }
    } else if (k == nudgeTopMenuAction.lock().get()) {
        if (!moveSelectedCpsWithKeyArrows(0, 1)) {
            *ret = false;
        }
    } else if (k == selectAllMenuAction.lock().get()) {
        iSelectingwithCtrlA = true;
        /// if no bezier are selected, select all beziers
        if (selectedItems.empty()) {
            std::list<RotoDrawableItemPtr> bez = ctx->getCurvesByRenderOrder();
            for (std::list<RotoDrawableItemPtr>::const_iterator it = bez.begin(); it != bez.end(); ++it) {
                BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
                if (isBezier && !isCurveShown(isBezier)) {
                    continue;
                }
                ctx->select(*it, RotoItem::eSelectionReasonOverlayInteract);
                selectedItems.push_back(*it);
            }
        } else {
            /// select all the control points of all selected beziers
            selectedCps.clear();
            for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
                Bezier* isBezier = dynamic_cast<Bezier*>(it->get());
                if (!isBezier) {
                    continue;
                }
                const std::list<BezierCPPtr>& cps = isBezier->getControlPoints();
                const std::list<BezierCPPtr>& fps = isBezier->getFeatherPoints();
                assert(cps.size() == fps.size());

                std::list<BezierCPPtr>::const_iterator cpIT = cps.begin();
                for (std::list<BezierCPPtr>::const_iterator fpIT = fps.begin(); fpIT != fps.end(); ++fpIT, ++cpIT) {
                    selectedCps.push_back(std::make_pair(*cpIT, *fpIT));
                }
            }
            computeSelectedCpsBBOX();
        }
    } else if (k == openCloseMenuAction.lock().get()) {
        if (((selectedTool == eRotoToolDrawBezier) || (selectedTool == eRotoToolOpenBezier)) && builtBezier && !builtBezier->isCurveFinished()) {
            pushUndoCommand(new OpenCloseUndoCommand(shared_from_this(), builtBezier));

            builtBezier.reset();
            selectedCps.clear();
            setCurrentTool(selectAllAction.lock());
            getCurveContext()->evaluateChange();
        }
    } else if (k == lockShapeMenuAction.lock().get()) {
        lockSelectedCurves();
    } else if ((k == showInCurveEditorMenuAction.lock().get()) || (k == removeFromCurveEditorMenuAction.lock().get())) {
        const bool show = (k == showInCurveEditorMenuAction.lock().get());
        std::map<BezierPtr, std::list<BezierCPPtr>> pointsPerShape;
        for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end(); ++it) {
            // A selected feather point stands for its control point.
            const BezierCPPtr& cp = (it->first && it->first->isFeatherPoint()) ? it->second : it->first;
            BezierPtr shape = cp ? cp->getBezier() : BezierPtr();
            if (shape) {
                pointsPerShape[shape].push_back(cp);
            }
        }
        for (std::map<BezierPtr, std::list<BezierCPPtr>>::iterator it = pointsPerShape.begin(); it != pointsPerShape.end(); ++it) {
            it->first->requestPointsInCurveEditor(it->second, show);
        }
    } else {
        return false;
    }

    return true;
} // RotoCurveInteract::onKnobChanged

void
RotoCurveInteract::setCurrentTool(const KnobButtonPtr& tool)
{
    if (!tool) {
        return;
    }
    KnobIPtr parentKnob = tool->getParentKnob();
    KnobGroupPtr parentGroup = std::dynamic_pointer_cast<KnobGroup>(parentKnob);
    assert(parentGroup);
    if (!parentGroup) {
        return;
    }

    RotoToolEnum toolEnum;
    getToolForAction(tool, &toolEnum);

    RotoRoleEnum roleEnum;
    getRoleForGroup(parentGroup, &roleEnum);

    KnobGroupPtr curGroup = selectedToolRole.lock();
    KnobButtonPtr curToolButton = selectedToolAction.lock();
    if (curGroup && (curGroup != parentGroup)) {
        curGroup->setValue(false);
    }

    // If we changed group, just keep this action on
    if (curToolButton && (curGroup == parentGroup)) {
        curToolButton->setValue(false);
    }
    selectedToolAction = tool;
    selectedToolRole = parentGroup;
    if (parentGroup != curGroup) {
        if (parentGroup->getValue() != true) {
            parentGroup->setValue(true);
        } else {
            onRoleChangedInternal(parentGroup);
        }
    }
    if (tool->getValue() != true) {
        tool->setValue(true);
    } else {
        // We must notify of the change
        onToolChangedInternal(tool);
    }
}

void
RotoCurveInteract::computeSelectedCpsBBOX()
{
    NodePtr n = _host->getNode();

    if (!n || !n->isActivated()) {
        return;
    }
    ++_selectedCpsBoxComputes;
    // Every caller but drawOverlay() computes after changing what the box is computed from.
    _selectedCpsBoxKey.valid = false;
    _selectedCpsBoxPassCurrent = false;

    double time = _host->getCurrentTime();

    double l = std::numeric_limits<int>::max(), r = std::numeric_limits<int>::min();
    double b = std::numeric_limits<int>::max(), t = std::numeric_limits<int>::min();
    // The box is drawn and dragged where the points are drawn, through their shape's transform.
    const Bezier* lastCurve = 0;
    Transform::Matrix3x3 transform;
    for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end(); ++it) {
        const BezierPtr curve = it->first->getBezier();
        if (curve.get() != lastCurve) {
            curve->getTransformAtTime(time, &transform);
            lastCurve = curve.get();
        }
        handleControlPointMaximum(time, *(it->first), transform, &l, &b, &r, &t);
        if (it->second) {
            handleControlPointMaximum(time, *(it->second), transform, &l, &b, &r, &t);
        }
    }
    selectedCpsBbox.setCoords(l, t, r, b);
    if (selectedCps.size() > 1) {
        showCpsBbox = true;
    } else {
        showCpsBbox = false;
    }
}

QPointF
RotoCurveInteract::getSelectedCpsBBOXCenter()
{
    if (cpsPivotSet && (cpsPivotSelection != selectedCps.list())) {
        cpsPivotSet = false;
        cpsPivotSelection.clear();
    }

    return getSelectedCpsPivot();
}

QPointF
RotoCurveInteract::getSelectedCpsPivot() const
{
    if (cpsPivotSet && (cpsPivotSelection == selectedCps.list())) {
        return cpsPivot;
    }

    return selectedCpsBbox.center();
}

void
RotoCurveInteract::handleBezierSelection(const BezierPtr& curve)
{
    handleItemSelection(curve);
}

void
RotoCurveInteract::handleItemSelection(const RotoDrawableItemPtr& curve)
{
    /// find out if the bezier is already selected.
    bool found = false;

    for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
        if (it->get() == curve.get()) {
            found = true;
            break;
        }
    }

    if (!found) {
        /// clear previous selection if the SHIFT modifier isn't held
        if (!shiftDown) {
            clearBeziersSelection();
        }
        selectedItems.push_back(curve);

        RotoCurveContextPtr ctx = getCurveContext();
        assert(ctx);
        ctx->select(curve, RotoItem::eSelectionReasonOverlayInteract);
    }
}

void
RotoCurveInteract::handleControlPointSelection(const std::pair<BezierCPPtr,
                                                               BezierCPPtr>& p)
{
    /// find out if the cp is already selected.
    SelectedCPs::const_iterator foundCP = selectedCps.end();

    for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end(); ++it) {
        if (p.first == it->first) {
            foundCP = it;
            break;
        }
    }

    if (foundCP == selectedCps.end()) {
        /// clear previous selection if the SHIFT modifier isn't held
        if (!shiftDown) {
            selectedCps.clear();
        }
        selectedCps.push_back(p);
        computeSelectedCpsBBOX();
    } else {
        /// Erase the point from the selection to allow the user to toggle the selection
        if (shiftDown) {
            selectedCps.erase(foundCP);
            computeSelectedCpsBBOX();
        }
    }

    cpBeingDragged = p;
    state = eEventStateDraggingControlPoint;
    evaluateOnPenUp = true; // so that color is restored to normal on pen up, even if there's no motion
}

void
RotoCurveInteract::insertPointAndDrag(const BezierPtr& curve,
                                      int index,
                                      double t)
{
    const int countBefore = curve->getControlPointsCount();
    pushUndoCommand(new AddPointUndoCommand(shared_from_this(), curve, index, t));
    evaluateOnPenUp = true;

    BezierCPPtr cp = curve->getControlPointAtIndex(index + 1);
    if (!cp || (curve->getControlPointsCount() != countBefore + 1)) {
        return;
    }
    cpBeingDragged = std::make_pair(cp, curve->getFeatherPointAtIndex(index + 1));
    smoothingInsertedPoint = true;
    state = eEventStateDraggingControlPoint;
}

void
RotoCurveInteract::closeDragGesture()
{
    smoothingInsertedPoint = false;
    undoGesture.end();
    _openDragCommand.reset();
    endDragRender();
}

bool
RotoCurveInteract::abandonInsertedPointDrag()
{
    if (!smoothingInsertedPoint || (state != eEventStateDraggingControlPoint)) {
        return false;
    }
    closeDragGesture();
    if (evaluateOnPenUp) {
        getCurveContext()->evaluateChange();
        _host->getApp()->triggerAutoSave();
        redrawOverlays();
        evaluateOnPenUp = false;
    }
    cpBeingDragged.first.reset();
    cpBeingDragged.second.reset();
    state = eEventStateNone;

    return true;
}

void
RotoCurveInteract::showMenuForControlPoint(const BezierCPPtr& cp)
{
    KnobChoicePtr menu = rightClickMenuKnob.lock();

    if (!menu) {
        return;
    }
    std::vector<KnobButtonPtr> menuKnobs;

    menuKnobs.push_back(removeItemsMenuAction.lock());
    menuKnobs.push_back(smoothItemMenuAction.lock());
    menuKnobs.push_back(cuspItemMenuAction.lock());
    menuKnobs.push_back(removeItemFeatherMenuAction.lock());
    menuKnobs.push_back(increaseFeatherMenuAction.lock());
    menuKnobs.push_back(increaseFeatherKeepTangentsMenuAction.lock());
    menuKnobs.push_back(nudgeLeftMenuAction.lock());
    menuKnobs.push_back(nudgeBottomMenuAction.lock());
    menuKnobs.push_back(nudgeRightMenuAction.lock());
    menuKnobs.push_back(nudgeTopMenuAction.lock());
    menuKnobs.push_back(linkToTrackMenuAction.lock());
    bool anyLinked = cp && cp->isLinkedToTrack();
    for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end() && !anyLinked; ++it) {
        anyLinked = it->first->isLinkedToTrack();
    }
    if (anyLinked) {
        menuKnobs.push_back(unlinkTrackMenuAction.lock());
        menuKnobs.push_back(unlinkTrackAndBakeMenuAction.lock());
    }
    menuKnobs.push_back(showInCurveEditorMenuAction.lock());
    menuKnobs.push_back(removeFromCurveEditorMenuAction.lock());
    // The click selected the point's curve, which the host's actions work on.
    appendCurveMenuActions(&menuKnobs);

    std::vector<ChoiceOption> choices(menuKnobs.size());
    for (std::size_t i = 0; i < menuKnobs.size(); ++i) {
        choices[i].id = menuKnobs[i]->getName();
        choices[i].tooltip = menuKnobs[i]->getHintToolTip();
    }
    menu->populateChoices(choices, true);
} // showMenuForControlPoint

void
RotoCurveInteract::showMenuForCurve(const BezierPtr& curve)
{
    KnobChoicePtr menu = rightClickMenuKnob.lock();

    if (!menu) {
        return;
    }
    std::vector<KnobButtonPtr> menuKnobs;

    menuKnobs.push_back(selectAllMenuAction.lock());
    menuKnobs.push_back(removeItemsMenuAction.lock());
    if (!curve->isOpenBezier()) {
        menuKnobs.push_back(openCloseCurveAction.lock());
    }

    menuKnobs.push_back(smoothItemMenuAction.lock());
    menuKnobs.push_back(cuspItemMenuAction.lock());
    if (!curve->isOpenBezier()) {
        menuKnobs.push_back(removeItemFeatherMenuAction.lock());
        menuKnobs.push_back(increaseFeatherMenuAction.lock());
        menuKnobs.push_back(increaseFeatherKeepTangentsMenuAction.lock());
    }
    menuKnobs.push_back(lockShapeMenuAction.lock());
    appendCurveMenuActions(&menuKnobs);

    std::vector<ChoiceOption> choices(menuKnobs.size());
    for (std::size_t i = 0; i < menuKnobs.size(); ++i) {
        choices[i].id = menuKnobs[i]->getName();
        choices[i].tooltip = menuKnobs[i]->getHintToolTip();
    }

    menu->populateChoices(choices, true);
} // showMenuForCurve

bool
RotoCurveInteract::isNearbySelectedCpsCrossHair(const QPointF& pos) const
{
    std::pair<double, double> pixelScale;

    pixelScale = getPixelScale();

    double xHairMidSizeX = kXHairSelectedCpsBox * pixelScale.first;
    double xHairMidSizeY = kXHairSelectedCpsBox * pixelScale.second;
    double toleranceX = kXHairSelectedCpsTolerance * pixelScale.first;
    double toleranceY = kXHairSelectedCpsTolerance * pixelScale.second;
    const QPointF pivot = getSelectedCpsPivot();
    double midX = pivot.x();
    double midY = pivot.y();
    double lCross = midX - xHairMidSizeX;
    double rCross = midX + xHairMidSizeX;
    double bCross = midY - xHairMidSizeY;
    double tCross = midY + xHairMidSizeY;

    if ((pos.x() >= (lCross - toleranceX)) && (pos.x() <= (rCross + toleranceX)) && (pos.y() <= (tCross + toleranceY)) && (pos.y() >= (bCross - toleranceY))) {
        return true;
    } else {
        return false;
    }
}

bool
RotoCurveInteract::isWithinSelectedCpsBBox(const QPointF& pos) const
{
    //   std::pair<double, double> pixelScale;
    //    viewer->getPixelScale(pixelScale.first,pixelScale.second);

    double l = selectedCpsBbox.topLeft().x();
    double r = selectedCpsBbox.bottomRight().x();
    double b = selectedCpsBbox.bottomRight().y();
    double t = selectedCpsBbox.topLeft().y();
    double toleranceX = 0; // kXHairSelectedCpsTolerance * pixelScale.first;
    double toleranceY = 0; // kXHairSelectedCpsTolerance * pixelScale.second;

    return pos.x() > (l - toleranceX) && pos.x() < (r + toleranceX) && pos.y() > (b - toleranceY) && pos.y() < (t + toleranceY);
}

bool
RotoCurveInteract::isNearbyBBoxTopLeft(const QPointF& p,
                                       double tolerance,
                                       const std::pair<double, double>& pixelScale) const
{
    QPointF corner = selectedCpsBbox.topLeft();

    if ((p.x() >= (corner.x() - tolerance)) && (p.x() <= (corner.x() + tolerance)) && (p.y() >= (corner.y() - tolerance)) && (p.y() <= (corner.y() + tolerance))) {
        return true;
    } else {
        double halfOffset = kTransformArrowOffsetFromPoint * pixelScale.first / 2.;
        double length = kTransformArrowLenght * pixelScale.first;
        double halfLength = length / 2.;
        ;
        /// test if pos is within the arrow bounding box
        QPointF center(corner.x() - halfOffset, corner.y() + halfOffset);
        RectD arrowBbox(center.x() - halfLength, center.y() - halfLength, center.x() + halfLength, center.y() + halfLength);

        return arrowBbox.contains(p.x(), p.y());
    }
}

bool
RotoCurveInteract::isNearbyBBoxTopRight(const QPointF& p,
                                        double tolerance,
                                        const std::pair<double, double>& pixelScale) const
{
    QPointF topLeft = selectedCpsBbox.topLeft();
    QPointF btmRight = selectedCpsBbox.bottomRight();
    QPointF corner(btmRight.x(), topLeft.y());

    if ((p.x() >= (corner.x() - tolerance)) && (p.x() <= (corner.x() + tolerance)) && (p.y() >= (corner.y() - tolerance)) && (p.y() <= (corner.y() + tolerance))) {
        return true;
    } else {
        double halfOffset = kTransformArrowOffsetFromPoint * pixelScale.first / 2.;
        double length = kTransformArrowLenght * pixelScale.first;
        double halfLength = length / 2.;
        ;
        /// test if pos is within the arrow bounding box
        QPointF center(corner.x() + halfOffset, corner.y() + halfOffset);
        RectD arrowBbox(center.x() - halfLength, center.y() - halfLength, center.x() + halfLength, center.y() + halfLength);

        return arrowBbox.contains(p.x(), p.y());
    }
}

bool
RotoCurveInteract::isNearbyBBoxBtmLeft(const QPointF& p,
                                       double tolerance,
                                       const std::pair<double, double>& pixelScale) const
{
    QPointF topLeft = selectedCpsBbox.topLeft();
    QPointF btmRight = selectedCpsBbox.bottomRight();
    QPointF corner(topLeft.x(), btmRight.y());

    if ((p.x() >= (corner.x() - tolerance)) && (p.x() <= (corner.x() + tolerance)) && (p.y() >= (corner.y() - tolerance)) && (p.y() <= (corner.y() + tolerance))) {
        return true;
    } else {
        double halfOffset = kTransformArrowOffsetFromPoint * pixelScale.first / 2.;
        double length = kTransformArrowLenght * pixelScale.first;
        double halfLength = length / 2.;
        ;
        /// test if pos is within the arrow bounding box
        QPointF center(corner.x() - halfOffset, corner.y() - halfOffset);
        RectD arrowBbox(center.x() - halfLength, center.y() - halfLength, center.x() + halfLength, center.y() + halfLength);

        return arrowBbox.contains(p.x(), p.y());
    }
}

bool
RotoCurveInteract::isNearbyBBoxBtmRight(const QPointF& p,
                                        double tolerance,
                                        const std::pair<double, double>& pixelScale) const
{
    QPointF corner = selectedCpsBbox.bottomRight();

    if ((p.x() >= (corner.x() - tolerance)) && (p.x() <= (corner.x() + tolerance)) && (p.y() >= (corner.y() - tolerance)) && (p.y() <= (corner.y() + tolerance))) {
        return true;
    } else {
        double halfOffset = kTransformArrowOffsetFromPoint * pixelScale.first / 2.;
        double length = kTransformArrowLenght * pixelScale.first;
        double halfLength = length / 2.;
        ;
        /// test if pos is within the arrow bounding box
        QPointF center(corner.x() + halfOffset, corner.y() - halfOffset);
        RectD arrowBbox(center.x() - halfLength, center.y() - halfLength, center.x() + halfLength, center.y() + halfLength);

        return arrowBbox.contains(p.x(), p.y());
    }
}

bool
RotoCurveInteract::isNearbyBBoxMidTop(const QPointF& p,
                                      double tolerance,
                                      const std::pair<double, double>& pixelScale) const
{
    QPointF topLeft = selectedCpsBbox.topLeft();
    QPointF btmRight = selectedCpsBbox.bottomRight();
    QPointF topRight(btmRight.x(), topLeft.y());
    QPointF mid = (topLeft + topRight) / 2.;

    if ((p.x() >= (mid.x() - tolerance)) && (p.x() <= (mid.x() + tolerance)) && (p.y() >= (mid.y() - tolerance)) && (p.y() <= (mid.y() + tolerance))) {
        return true;
    } else {
        double offset = kTransformArrowOffsetFromPoint * pixelScale.first;
        double length = kTransformArrowLenght * pixelScale.first;
        double halfLength = length / 2.;
        /// test if pos is within the arrow bounding box
        QPointF center(mid.x(), mid.y() + offset);
        RectD arrowBbox(center.x() - halfLength, center.y() - halfLength, center.x() + halfLength, center.y() + halfLength);

        return arrowBbox.contains(p.x(), p.y());
    }
}

bool
RotoCurveInteract::isNearbyBBoxMidRight(const QPointF& p,
                                        double tolerance,
                                        const std::pair<double, double>& pixelScale) const
{
    QPointF topLeft = selectedCpsBbox.topLeft();
    QPointF btmRight = selectedCpsBbox.bottomRight();
    QPointF topRight(btmRight.x(), topLeft.y());
    QPointF mid = (btmRight + topRight) / 2.;

    if ((p.x() >= (mid.x() - tolerance)) && (p.x() <= (mid.x() + tolerance)) && (p.y() >= (mid.y() - tolerance)) && (p.y() <= (mid.y() + tolerance))) {
        return true;
    } else {
        double offset = kTransformArrowOffsetFromPoint * pixelScale.first;
        double length = kTransformArrowLenght * pixelScale.first;
        double halfLength = length / 2.;
        ;
        /// test if pos is within the arrow bounding box
        QPointF center(mid.x() + offset, mid.y());
        RectD arrowBbox(center.x() - halfLength, center.y() - halfLength, center.x() + halfLength, center.y() + halfLength);

        return arrowBbox.contains(p.x(), p.y());
    }
}

bool
RotoCurveInteract::isNearbyBBoxMidBtm(const QPointF& p,
                                      double tolerance,
                                      const std::pair<double, double>& pixelScale) const
{
    QPointF topLeft = selectedCpsBbox.topLeft();
    QPointF btmRight = selectedCpsBbox.bottomRight();
    QPointF btmLeft(topLeft.x(), btmRight.y());
    QPointF mid = (btmRight + btmLeft) / 2.;

    if ((p.x() >= (mid.x() - tolerance)) && (p.x() <= (mid.x() + tolerance)) && (p.y() >= (mid.y() - tolerance)) && (p.y() <= (mid.y() + tolerance))) {
        return true;
    } else {
        double offset = kTransformArrowOffsetFromPoint * pixelScale.first;
        double length = kTransformArrowLenght * pixelScale.first;
        double halfLength = length / 2.;
        ;
        /// test if pos is within the arrow bounding box
        QPointF center(mid.x(), mid.y() - offset);
        RectD arrowBbox(center.x() - halfLength, center.y() - halfLength, center.x() + halfLength, center.y() + halfLength);

        return arrowBbox.contains(p.x(), p.y());
    }
}

EventStateEnum
RotoCurveInteract::isMouseInteractingWithCPSBbox(const QPointF& pos,
                                                 double cpSelectionTolerance,
                                                 const std::pair<double, double>& pixelScale) const
{
    bool clickAnywhere = isBboxClickAnywhereEnabled();
    EventStateEnum state = eEventStateNone;

    if (showCpsBbox && ctrlDown && !shiftDown && !altDown && isNearbySelectedCpsCrossHair(pos)) {
        state = eEventStateDraggingCpsPivot;
    } else if (showCpsBbox && isNearbyBBoxTopLeft(pos, cpSelectionTolerance, pixelScale)) {
        state = eEventStateDraggingBBoxTopLeft;
    } else if (showCpsBbox && isNearbyBBoxTopRight(pos, cpSelectionTolerance, pixelScale)) {
        state = eEventStateDraggingBBoxTopRight;
    } else if (showCpsBbox && isNearbyBBoxBtmLeft(pos, cpSelectionTolerance, pixelScale)) {
        state = eEventStateDraggingBBoxBtmLeft;
    } else if (showCpsBbox && isNearbyBBoxBtmRight(pos, cpSelectionTolerance, pixelScale)) {
        state = eEventStateDraggingBBoxBtmRight;
    } else if (showCpsBbox && isNearbyBBoxMidTop(pos, cpSelectionTolerance, pixelScale)) {
        state = eEventStateDraggingBBoxMidTop;
    } else if (showCpsBbox && isNearbyBBoxMidRight(pos, cpSelectionTolerance, pixelScale)) {
        state = eEventStateDraggingBBoxMidRight;
    } else if (showCpsBbox && isNearbyBBoxMidBtm(pos, cpSelectionTolerance, pixelScale)) {
        state = eEventStateDraggingBBoxMidBtm;
    } else if (showCpsBbox && isNearbyBBoxMidLeft(pos, cpSelectionTolerance, pixelScale)) {
        state = eEventStateDraggingBBoxMidLeft;
    } else if (clickAnywhere && showCpsBbox && isWithinSelectedCpsBBox(pos)) {
        state = eEventStateDraggingSelectedControlPoints;
    } else if (!clickAnywhere && showCpsBbox && isNearbySelectedCpsCrossHair(pos)) {
        state = eEventStateDraggingSelectedControlPoints;
    }

    return state;
}

bool
RotoCurveInteract::isNearbyBBoxMidLeft(const QPointF& p,
                                       double tolerance,
                                       const std::pair<double, double>& pixelScale) const
{
    QPointF topLeft = selectedCpsBbox.topLeft();
    QPointF btmRight = selectedCpsBbox.bottomRight();
    QPointF btmLeft(topLeft.x(), btmRight.y());
    QPointF mid = (topLeft + btmLeft) / 2.;

    if ((p.x() >= (mid.x() - tolerance)) && (p.x() <= (mid.x() + tolerance)) && (p.y() >= (mid.y() - tolerance)) && (p.y() <= (mid.y() + tolerance))) {
        return true;
    } else {
        double offset = kTransformArrowOffsetFromPoint * pixelScale.first;
        double length = kTransformArrowLenght * pixelScale.first;
        double halfLength = length / 2.;
        ;
        /// test if pos is within the arrow bounding box
        QPointF center(mid.x() - offset, mid.y());
        RectD arrowBbox(center.x() - halfLength, center.y() - halfLength, center.x() + halfLength, center.y() + halfLength);

        return arrowBbox.contains(p.x(), p.y());
    }
}

bool
RotoCurveInteract::isNearbySelectedCpsBoundingBox(const QPointF& pos,
                                                  double tolerance) const
{
    QPointF topLeft = selectedCpsBbox.topLeft();
    QPointF btmRight = selectedCpsBbox.bottomRight();
    QPointF btmLeft(topLeft.x(), btmRight.y());
    QPointF topRight(btmRight.x(), topLeft.y());

    /// check if it is nearby top edge
    if ((pos.x() >= (topLeft.x() - tolerance)) && (pos.x() <= (topRight.x() + tolerance)) && (pos.y() >= (topLeft.y() - tolerance)) && (pos.y() <= (topLeft.y() + tolerance))) {
        return true;
    }

    /// right edge
    if ((pos.x() >= (topRight.x() - tolerance)) && (pos.x() <= (topRight.x() + tolerance)) && (pos.y() >= (btmRight.y() - tolerance)) && (pos.y() <= (topRight.y() + tolerance))) {
        return true;
    }

    /// btm edge
    if ((pos.x() >= (btmLeft.x() - tolerance)) && (pos.x() <= (btmRight.x() + tolerance)) && (pos.y() >= (btmLeft.y() - tolerance)) && (pos.y() <= (btmLeft.y() + tolerance))) {
        return true;
    }

    /// left edge
    if ((pos.x() >= (btmLeft.x() - tolerance)) && (pos.x() <= (btmLeft.x() + tolerance)) && (pos.y() >= (btmLeft.y() - tolerance)) && (pos.y() <= (topLeft.y() + tolerance))) {
        return true;
    }

    return false;
}

std::pair<BezierCPPtr, BezierCPPtr>
RotoCurveInteract::isNearbyFeatherBar(double time,
                                      const std::pair<double, double>& pixelScale,
                                      const QPointF& pos,
                                      OverlayHitLookups* lookups) const
{
    double distFeatherX = 20. * pixelScale.first;
    double acceptance = 10 * pixelScale.second;

    for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
        Bezier* isBezier = dynamic_cast<Bezier*>(it->get());
        RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(it->get());
        assert(isStroke || isBezier);
        if (isStroke || !isBezier || (isBezier && isBezier->isOpenBezier())) {
            continue;
        }

        /*
           For each selected bezier, we compute the extent of the feather bars and check if the mouse would be nearby one of these bars.
           The feather bar of a control point is only displayed is the feather point is equal to the bezier control point.
           In order to give it the  correc direction we use the derivative of the bezier curve at the control point and then use
           the pointInPolygon function to make sure the feather bar is always oriented on the outer part of the polygon.
           The pointInPolygon function needs the polygon of the bezier to test whether the point is inside or outside the polygon
           hence in this loop we compute the polygon for each bezier.
         */

        // A bar runs from its control point to at most distFeatherX past the feather point, or
        // past the control point when they coincide, and is hit within acceptance of that.
        Transform::Matrix3x3 transform;
        RectD bbox;
        if (isBezier->getCachedOverlayBBox(time, &transform, &bbox, lookups) && Bezier::overlayBBoxMisses(bbox, pos.x(), pos.y(), distFeatherX + acceptance)) {
            continue;
        }

        const std::list<BezierCPPtr>& fps = isBezier->getFeatherPoints();
        const std::list<BezierCPPtr>& cps = isBezier->getControlPoints();
        assert(cps.size() == fps.size());

        int cpCount = (int)cps.size();
        if (cpCount <= 1) {
            continue;
        }

        std::list<BezierCPPtr>::const_iterator itF = fps.begin();
        std::list<BezierCPPtr>::const_iterator nextF = itF;
        if (nextF != fps.end()) {
            ++nextF;
        }
        std::list<BezierCPPtr>::const_iterator prevF = fps.end();
        if (prevF != fps.begin()) {
            --prevF;
        }
        bool isClockWiseOriented = isBezier->isFeatherPolygonClockwiseOriented(true, time);

        for (std::list<BezierCPPtr>::const_iterator itCp = cps.begin();
             itCp != cps.end();
             ++itCp) {
            if (prevF == fps.end()) {
                prevF = fps.begin();
            }
            if (nextF == fps.end()) {
                nextF = fps.begin();
            }
            assert(itF != fps.end()); // because cps.size() == fps.size()
            if (itF == fps.end()) {
                itF = fps.begin();
            }

            Transform::Point3D controlPoint, featherPoint;
            controlPoint.z = featherPoint.z = 1;
            (*itCp)->getPositionAtTime(true, time, ViewIdx(0), &controlPoint.x, &controlPoint.y);
            (*itF)->getPositionAtTime(true, time, ViewIdx(0), &featherPoint.x, &featherPoint.y);

            controlPoint = Transform::matApplyProjected(transform, controlPoint);
            featherPoint = Transform::matApplyProjected(transform, featherPoint);
            {
                Point cp, fp;
                cp.x = controlPoint.x;
                cp.y = controlPoint.y;
                fp.x = featherPoint.x;
                fp.y = featherPoint.y;
                Bezier::expandToFeatherDistance(true, cp, &fp, distFeatherX, time, isClockWiseOriented, transform, prevF, itF, nextF);
                featherPoint.x = fp.x;
                featherPoint.y = fp.y;
            }
            assert(featherPoint.x != controlPoint.x || featherPoint.y != controlPoint.y);

            /// Now test if the user mouse click is on the line using bounding box and cross product.
            if ((((pos.y() >= (controlPoint.y - acceptance)) && (pos.y() <= (featherPoint.y + acceptance))) || ((pos.y() >= (featherPoint.y - acceptance)) && (pos.y() <= (controlPoint.y + acceptance)))) && (((pos.x() >= (controlPoint.x - acceptance)) && (pos.x() <= (featherPoint.x + acceptance))) || ((pos.x() >= (featherPoint.x - acceptance)) && (pos.x() <= (controlPoint.x + acceptance))))) {
                Point a;
                a.x = (featherPoint.x - controlPoint.x);
                a.y = (featherPoint.y - controlPoint.y);
                double norm = sqrt(a.x * a.x + a.y * a.y);

                /// The point is in the bounding box of the segment, if it is vertical it must be on the segment anyway
                if (norm == 0) {
                    return std::make_pair(*itCp, *itF);
                }

                a.x /= norm;
                a.y /= norm;
                Point b;
                b.x = (pos.x() - controlPoint.x);
                b.y = (pos.y() - controlPoint.y);
                norm = sqrt(b.x * b.x + b.y * b.y);

                /// This vector is not vertical
                if (norm != 0) {
                    b.x /= norm;
                    b.y /= norm;

                    double crossProduct = b.y * a.x - b.x * a.y;
                    if (std::abs(crossProduct) < 0.3) {
                        return std::make_pair(*itCp, *itF);
                    }
                }
            }

            // increment for next iteration
            // ++itF, ++nextF, ++prevF
            if (itF != fps.end()) {
                ++itF;
            }
            if (nextF != fps.end()) {
                ++nextF;
            }
            if (prevF != fps.end()) {
                ++prevF;
            }
        } // for(itCp)
    }

    return std::make_pair(BezierCPPtr(), BezierCPPtr());
} // isNearbyFeatherBar

void
RotoCurveInteract::setSelection(const std::list<RotoDrawableItemPtr>& drawables,
                                const std::list<std::pair<BezierCPPtr, BezierCPPtr>>& points)
{
    selectedItems.clear();
    for (std::list<RotoDrawableItemPtr>::const_iterator it = drawables.begin(); it != drawables.end(); ++it) {
        if (*it) {
            selectedItems.push_back(*it);
        }
    }
    selectedCps.clear();
    for (SelectedCPs::const_iterator it = points.begin(); it != points.end(); ++it) {
        if (it->first && it->second) {
            selectedCps.push_back(*it);
        }
    }
    getCurveContext()->select(selectedItems.list(), RotoItem::eSelectionReasonOverlayInteract);
    computeSelectedCpsBBOX();
}

void
RotoCurveInteract::setSelection(const BezierPtr& curve,
                                const std::pair<BezierCPPtr, BezierCPPtr>& point)
{
    selectedItems.clear();
    if (curve) {
        selectedItems.push_back(curve);
    }
    selectedCps.clear();
    if (point.first && point.second) {
        selectedCps.push_back(point);
    }
    if (curve) {
        getCurveContext()->select(curve, RotoItem::eSelectionReasonOverlayInteract);
    }
    computeSelectedCpsBBOX();
}

void
RotoCurveInteract::getSelection(std::list<RotoDrawableItemPtr>* beziers,
                                std::list<std::pair<BezierCPPtr, BezierCPPtr>>* points)
{
    *beziers = selectedItems.list();
    *points = selectedCps.list();
}

void
RotoCurveInteract::setBuiltBezier(const BezierPtr& curve)
{
    assert(curve);
    builtBezier = curve;
}

BezierPtr
RotoCurveInteract::getBezierBeingBuild() const
{
    return builtBezier;
}

BezierPtr
RotoCurveInteract::makePointCurve(double x,
                                  double y,
                                  double time)
{
    // Held here: without a GUI the push runs redo() and drops the command.
    std::shared_ptr<MakePointCurveUndoCommand> cmd = std::make_shared<MakePointCurveUndoCommand>(shared_from_this(), x, y, time);
    _host->pushUndoCommand(cmd);

    return cmd->getCurve();
}

bool
RotoCurveInteract::smoothSelectedCurve()
{
    std::pair<double, double> pixelScale;

    pixelScale = getPixelScale();
    RotoCurveContextPtr context = getCurveContext();
    double time = context->getTimelineCurrentTime();
    std::list<SmoothCuspUndoCommand::SmoothCuspCurveData> datas;

    if (!selectedCps.empty()) {
        for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end(); ++it) {
            SmoothCuspUndoCommand::SmoothCuspCurveData data;
            data.curve = it->first->getBezier();
            data.newPoints.push_back(*it);
            datas.push_back(data);
        }
    } else {
        for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
            BezierPtr bezier = std::dynamic_pointer_cast<Bezier>(*it);
            if (bezier) {
                SmoothCuspUndoCommand::SmoothCuspCurveData data;
                data.curve = bezier;
                const std::list<BezierCPPtr>& cps = bezier->getControlPoints();
                const std::list<BezierCPPtr>& fps = bezier->getFeatherPoints();
                std::list<BezierCPPtr>::const_iterator itFp = fps.begin();
                for (std::list<BezierCPPtr>::const_iterator it = cps.begin(); it != cps.end(); ++it, ++itFp) {
                    data.newPoints.push_back(std::make_pair(*it, *itFp));
                }
                datas.push_back(data);
            }
        }
    }
    if (!datas.empty()) {
        SmoothCuspUndoCommand* cmd = new SmoothCuspUndoCommand(shared_from_this(), datas, time, false, pixelScale);
        // A shortcut or menu action is one undo step per trigger: the knob action that runs this
        // cannot tell a held key's auto-repeat from a separate press.
        cmd->setGestureKey(0);
        _host->pushUndoCommand(cmd);

        return true;
    }

    return false;
}

bool
RotoCurveInteract::cuspSelectedCurve()
{
    std::pair<double, double> pixelScale;

    pixelScale = getPixelScale();
    RotoCurveContextPtr context = getCurveContext();
    double time = context->getTimelineCurrentTime();
    std::list<SmoothCuspUndoCommand::SmoothCuspCurveData> datas;

    if (!selectedCps.empty()) {
        for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end(); ++it) {
            SmoothCuspUndoCommand::SmoothCuspCurveData data;
            data.curve = it->first->getBezier();
            data.newPoints.push_back(*it);
            datas.push_back(data);
        }
    } else {
        for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
            BezierPtr bezier = std::dynamic_pointer_cast<Bezier>(*it);
            if (bezier) {
                SmoothCuspUndoCommand::SmoothCuspCurveData data;
                data.curve = bezier;
                const std::list<BezierCPPtr>& cps = bezier->getControlPoints();
                const std::list<BezierCPPtr>& fps = bezier->getFeatherPoints();
                std::list<BezierCPPtr>::const_iterator itFp = fps.begin();
                for (std::list<BezierCPPtr>::const_iterator it = cps.begin(); it != cps.end(); ++it, ++itFp) {
                    data.newPoints.push_back(std::make_pair(*it, *itFp));
                }
                datas.push_back(data);
            }
        }
    }
    if (!datas.empty()) {
        SmoothCuspUndoCommand* cmd = new SmoothCuspUndoCommand(shared_from_this(), datas, time, true, pixelScale);
        // A shortcut or menu action is one undo step per trigger: the knob action that runs this
        // cannot tell a held key's auto-repeat from a separate press.
        cmd->setGestureKey(0);
        _host->pushUndoCommand(cmd);

        return true;
    }

    return false;
}

std::list<std::pair<BezierPtr, int>>
RotoCurveInteract::getSelectedPointRefs() const
{
    std::list<std::pair<BezierPtr, int>> ret;
    for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end(); ++it) {
        const BezierCPPtr& point = it->first;
        BezierPtr curve = point ? point->getBezier() : BezierPtr();
        if (!curve) {
            continue;
        }
        const int index = point->isFeatherPoint() ? curve->getFeatherPointIndex(point) : curve->getControlPointIndex(point);
        if (index < 0) {
            continue;
        }
        std::pair<BezierPtr, int> ref(curve, index);
        if (std::find(ret.begin(), ret.end(), ref) == ret.end()) {
            ret.push_back(ref);
        }
    }

    return ret;
}

bool
RotoCurveInteract::linkSelectedPointsToTrack(double time)
{
    std::list<std::pair<BezierPtr, int>> points = getSelectedPointRefs();
    if (points.empty()) {
        return false;
    }

    // Every track of every tracker in the project, as "tracker / track".
    AppInstancePtr app = _host->getApp();
    NodesList nodes;
    app->getProject()->getNodes_recursive(nodes, true);
    std::vector<std::string> labels;
    std::vector<TrackMarkerPtr> markers;
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        TrackerContextPtr tracker = (*it)->getTrackerContext();
        if (!tracker) {
            continue;
        }
        std::vector<TrackMarkerPtr> all;
        tracker->getAllMarkers(&all);
        for (std::vector<TrackMarkerPtr>::const_iterator itM = all.begin(); itM != all.end(); ++itM) {
            labels.push_back((*it)->getFullyQualifiedName() + " / " + (*itM)->getScriptName_mt_safe());
            markers.push_back(*itM);
        }
    }
    if (markers.empty()) {
        Notifications::warning(tr("Link To Track").toStdString(), tr("There is no track in the project to link to.").toStdString());

        return false;
    }
    const int chosen = app->chooseItemDialog(tr("Link To Track").toStdString(), tr("Track:").toStdString(), labels);
    if ((chosen < 0) || (chosen >= (int)markers.size())) {
        return false;
    }
    pushUndoCommand(new TrackLinkUndoCommand(shared_from_this(), points, TrackLinkUndoCommand::eActionLink, markers[chosen], time));

    return true;
}

bool
RotoCurveInteract::unlinkSelectedPoints(bool bake)
{
    std::list<std::pair<BezierPtr, int>> points;
    std::list<std::pair<BezierPtr, int>> all = getSelectedPointRefs();
    for (std::list<std::pair<BezierPtr, int>>::const_iterator it = all.begin(); it != all.end(); ++it) {
        BezierCPPtr cp = it->first->getControlPointAtIndex(it->second);
        BezierCPPtr fp = it->first->getFeatherPointAtIndex(it->second);
        if ((cp && cp->isLinkedToTrack()) || (fp && fp->isLinkedToTrack())) {
            points.push_back(*it);
        }
    }
    if (points.empty()) {
        return false;
    }
    pushUndoCommand(new TrackLinkUndoCommand(shared_from_this(), points, bake ? TrackLinkUndoCommand::eActionUnlinkAndBake : TrackLinkUndoCommand::eActionUnlink, TrackMarkerPtr(), 0.));

    return true;
}

bool
RotoCurveInteract::removeFeatherForSelectedCurve()
{
    std::list<RemoveFeatherUndoCommand::RemoveFeatherData> datas;

    if (!selectedCps.empty()) {
        // One entry per curve, each feather point once: the command saves a point's state when it
        // reaches it, so a point listed twice would be saved already reset and undo would keep it reset.
        for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end(); ++it) {
            const BezierCPPtr fp = it->first->isFeatherPoint() ? it->first : it->second;
            if (!fp) {
                continue;
            }
            BezierPtr curve = fp->getBezier();
            if (!curve) {
                continue;
            }
            std::list<RemoveFeatherUndoCommand::RemoveFeatherData>::iterator found = datas.begin();
            for (; found != datas.end(); ++found) {
                if (found->curve == curve) {
                    break;
                }
            }
            if (found == datas.end()) {
                RemoveFeatherUndoCommand::RemoveFeatherData data;
                data.curve = curve;
                datas.push_back(data);
                found = --datas.end();
            }
            if (std::find(found->newPoints.begin(), found->newPoints.end(), fp) == found->newPoints.end()) {
                found->newPoints.push_back(fp);
            }
        }
    } else {
        for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
            BezierPtr bezier = std::dynamic_pointer_cast<Bezier>(*it);
            if (bezier) {
                RemoveFeatherUndoCommand::RemoveFeatherData data;
                data.curve = bezier;
                data.newPoints = bezier->getFeatherPoints();
                datas.push_back(data);
            }
        }
    }
    if (!datas.empty()) {
        _host->pushUndoCommand(new RemoveFeatherUndoCommand(shared_from_this(), datas));

        return true;
    }

    return false;
}

bool
RotoCurveInteract::increaseFeatherForSelection(bool keepTangents)
{
    std::list<std::pair<BezierCPPtr, BezierCPPtr>> points = selectedCps.list();
    if (points.empty()) {
        for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
            BezierPtr bezier = std::dynamic_pointer_cast<Bezier>(*it);
            if (!bezier) {
                continue;
            }
            const std::list<BezierCPPtr>& cps = bezier->getControlPoints();
            const std::list<BezierCPPtr>& fps = bezier->getFeatherPoints();
            if (fps.size() != cps.size()) {
                continue;
            }
            std::list<BezierCPPtr>::const_iterator fpIt = fps.begin();
            for (std::list<BezierCPPtr>::const_iterator cpIt = cps.begin(); cpIt != cps.end(); ++cpIt, ++fpIt) {
                points.push_back(std::make_pair(*cpIt, *fpIt));
            }
        }
    }
    if (points.empty()) {
        return false;
    }

    std::pair<double, double> pixelScale;
    _host->getCurrentViewportForOverlays()->getPixelScale(pixelScale.first, pixelScale.second);
    const double step = 10. * pixelScale.first;
    pushUndoCommand(new MoveFeatherBarUndoCommand(shared_from_this(), step, points, _host->getCurrentTime(), keepTangents));
    getCurveContext()->evaluateChange();

    return true;
}

KnobButtonPtr
RotoCurveInteract::getLastSelectTool() const
{
    KnobButtonPtr last = lastSelectToolAction.lock();

    return last ? last : selectAllAction.lock();
}

bool
RotoCurveInteract::lockSelectedCurves()
{
    /// Make a copy because setLocked will change the selection internally and invalidate the iterator
    SelectedItems selection = selectedItems.list();

    if (selection.empty()) {
        return false;
    }
    for (SelectedItems::const_iterator it = selection.begin(); it != selection.end(); ++it) {
        (*it)->setLocked(true, false, RotoItem::eSelectionReasonOverlayInteract);
    }
    clearSelection();

    return true;
}

bool
RotoCurveInteract::moveSelectedCpsWithKeyArrows(int x,
                                                int y)
{
    std::list<std::pair<BezierCPPtr, BezierCPPtr>> points;

    if (!selectedCps.empty()) {
        points = selectedCps.list();
    } else {
        for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
            BezierPtr bezier = std::dynamic_pointer_cast<Bezier>(*it);
            if (bezier) {
                const std::list<BezierCPPtr>& cps = bezier->getControlPoints();
                const std::list<BezierCPPtr>& fps = bezier->getFeatherPoints();
                std::list<BezierCPPtr>::const_iterator fpIt = fps.begin();
                assert(fps.empty() || fps.size() == cps.size());
                for (std::list<BezierCPPtr>::const_iterator it = cps.begin(); it != cps.end(); ++it) {
                    points.push_back(std::make_pair(*it, *fpIt));
                    if (!fps.empty()) {
                        ++fpIt;
                    }
                }
            }
        }
    }

    if (!points.empty()) {
        std::pair<double, double> pixelScale;
        pixelScale = getPixelScale();
        double time = _host->getCurrentTime();

        if (refusesDrivenMove(points)) {
            return true;
        }
        MoveControlPointsUndoCommand* cmd = new MoveControlPointsUndoCommand(shared_from_this(), points, (double)x * pixelScale.first,
                                                                             (double)y * pixelScale.second, time);
        _host->pushUndoCommand(cmd);
        computeSelectedCpsBBOX();
        getCurveContext()->evaluateChange();

        return true;
    }

    return false;
}

bool
RotoCurveInteract::refusesDrivenMove(const std::list<SelectedCP>& points) const
{
    for (const SelectedCP& point : points) {
        for (const BezierCPPtr& cp : { point.first, point.second }) {
            if (!cp || !cp->hasReplacingPositionOverride(true)) {
                continue;
            }
            const AppInstancePtr app = _host->getApp();
            const CurveNetExports* const exports = app ? app->getCurveNetExports() : nullptr;
            const NodePtr exporter = exports ? CurveNetShapeTarget::exporterOf(*exports, cp) : NodePtr();
            const BezierPtr shape = cp->getBezier();
            const std::string shapeName = shape ? shape->getScriptName() : std::string("the shape");
            const std::string exporterName = exporter ? exporter->getFullyQualifiedName() : std::string("an export");
            if (app) {
                app->showStatusMessage(QString::fromUtf8(("Cannot move this point of " + shapeName + ": " + exporterName + " drives it.").c_str()));
            }

            return true;
        }
    }

    return false;
}

std::list<SelectedCP>
RotoCurveInteract::getPointsDragMoves() const
{
    std::list<SelectedCP> points;
    switch (state) {
    case eEventStateDraggingControlPoint:
        points.push_back(cpBeingDragged);
        break;
    case eEventStateDraggingFeatherBar:
        points.push_back(featherBarBeingDragged);
        break;
    // The override moves the handles with the point, so a dragged handle would land off the cursor.
    case eEventStateDraggingLeftTangent:
    case eEventStateDraggingRightTangent:
        points.push_back(std::make_pair(tangentBeingDragged, BezierCPPtr()));
        break;
    case eEventStateDraggingSelectedControlPoints:
        if (bezierBeingDragged) {
            for (const BezierCPPtr& cp : bezierBeingDragged->getControlPoints()) {
                points.push_back(std::make_pair(cp, BezierCPPtr()));
            }
            for (const BezierCPPtr& fp : bezierBeingDragged->getFeatherPoints()) {
                points.push_back(std::make_pair(fp, BezierCPPtr()));
            }
        } else {
            points = selectedCps.list();
        }
        break;
    case eEventStateDraggingBBoxTopLeft:
    case eEventStateDraggingBBoxTopRight:
    case eEventStateDraggingBBoxBtmRight:
    case eEventStateDraggingBBoxBtmLeft:
    case eEventStateDraggingBBoxMidTop:
    case eEventStateDraggingBBoxMidBtm:
    case eEventStateDraggingBBoxMidLeft:
    case eEventStateDraggingBBoxMidRight:
        points = selectedCps.list();
        break;
    default:
        break;
    }

    return points;
}

void
RotoCurveInteract::onCurveLockedChangedRecursive(const RotoItemPtr& item,
                                                 bool* ret)
{
    BezierPtr b = std::dynamic_pointer_cast<Bezier>(item);
    RotoLayerPtr layer = std::dynamic_pointer_cast<RotoLayer>(item);

    if (b) {
        if (item->isLockedRecursive()) {
            for (SelectedItems::const_iterator fb = selectedItems.begin(); fb != selectedItems.end(); ++fb) {
                if (fb->get() == b.get()) {
                    /// if the curve was selected, wipe the selection CP bbox
                    clearCPSSelection();
                    selectedItems.erase(fb);
                    *ret = true;
                    break;
                }
            }
        } else {
            /// Explanation: This change has been made in result to a user click on the settings panel.
            /// We have to reselect the bezier overlay hence put a reason different of eSelectionReasonOverlayInteract
            SelectedItems::const_iterator found = std::find(selectedItems.begin(), selectedItems.end(), b);
            if (found == selectedItems.end()) {
                selectedItems.push_back(b);
                getCurveContext()->select(b, RotoItem::eSelectionReasonSettingsPanel);
                *ret = true;
            }
        }
    } else if (layer) {
        const std::list<RotoItemPtr>& items = layer->getItems();
        for (std::list<RotoItemPtr>::const_iterator it = items.begin(); it != items.end(); ++it) {
            onCurveLockedChangedRecursive(*it, ret);
        }
    }
}

void
RotoCurveInteract::removeCurve(const RotoDrawableItemPtr& curve)
{
    removeCurves(std::list<RotoDrawableItemPtr>(1, curve));
}

void
RotoCurveInteract::removeCurves(const std::list<RotoDrawableItemPtr>& curves)
{
    std::list<RotoItemPtr> items;
    for (std::list<RotoDrawableItemPtr>::const_iterator it = curves.begin(); it != curves.end(); ++it) {
        if (*it == builtBezier) {
            builtBezier.reset();
        }
        items.push_back(*it);
    }
    getCurveContext()->removeItems(items, RotoItem::eSelectionReasonOther);
}

namespace {

void
addCurveVertices(OverlayDrawListPen& pen,
                 const std::vector<float>& vertices,
                 bool loop)
{
    if (vertices.empty()) {
        return;
    }
    pen.begin(loop ? OverlayDrawListPen::eModeLineLoop : OverlayDrawListPen::eModeLineStrip);
    for (std::size_t i = 0; i + 1 < vertices.size(); i += 2) {
        pen.vertex(vertices[i], vertices[i + 1]);
    }
    pen.end();
}

const Bezier*
bezierOf(const SelectedCP& points)
{
    const BezierCPPtr& point = points.first ? points.first : points.second;

    return point ? point->getBezier().get() : nullptr;
}

// The finer axis, so neither axis gets fewer curve points than it needs.
double
overlayPixelSize(const std::pair<double, double>& pixelScale)
{
    return std::min(pixelScale.first, pixelScale.second);
}

void
appendPointer(ContentHasher& hasher,
              const void* p)
{
    hasher.appendU64((U64) reinterpret_cast<std::uintptr_t>(p));
}

} // anonymous namespace

const RotoCurveInteract::CurvesOverlaySelection&
RotoCurveInteract::getCurvesOverlaySelection()
{
    CurvesOverlaySelection& selection = _curvesOverlaySelection;
    bool current = _curvesOverlaySelectionValid && (_curvesOverlaySelectionItemsGeneration == selectedItems.generation()) && (_curvesOverlaySelectionCpsGeneration == selectedCps.generation());
    for (std::size_t i = 0; current && (i < _curvesOverlaySelectionShapes.size()); ++i) {
        current = !_curvesOverlaySelectionShapes[i].expired();
    }
    if (!current) {
        ++_curvesOverlaySelectionBuilds;
        selection.items.clear();
        selection.cps.clear();
        _curvesOverlaySelectionShapes.clear();
        for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
            selection.items.insert(it->get());
        }
        for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end(); ++it) {
            const BezierPtr first = it->first ? it->first->getBezier() : BezierPtr();
            const BezierPtr second = it->second ? it->second->getBezier() : BezierPtr();
            if (first) {
                std::vector<const SelectedCP*>& cps = selection.cps[first.get()];
                if (cps.empty()) {
                    _curvesOverlaySelectionShapes.push_back(first);
                }
                cps.push_back(&*it);
            }
            if (second && (second != first)) {
                std::vector<const SelectedCP*>& cps = selection.cps[second.get()];
                if (cps.empty()) {
                    _curvesOverlaySelectionShapes.push_back(second);
                }
                cps.push_back(&*it);
            }
        }
        _curvesOverlaySelectionItemsGeneration = selectedItems.generation();
        _curvesOverlaySelectionCpsGeneration = selectedCps.generation();
        _curvesOverlaySelectionValid = true;
    }
    selection.hoveredFeatherBar = bezierOf(featherBarBeingHovered);
    selection.draggedFeatherBar = bezierOf(featherBarBeingDragged);
    selection.draggedTangent = tangentBeingDragged ? tangentBeingDragged->getBezier().get() : nullptr;

    return selection;
}

void
RotoCurveInteract::appendCurveItemSignature(double time,
                                            bool featherVisible,
                                            const RotoDrawableItemPtr& item,
                                            const CurvesOverlaySelection& selection,
                                            const std::pair<double, double>& pixelScale,
                                            std::vector<BezierOverlayPolygonsConstPtr>* polygons,
                                            std::unordered_map<const Bezier*, SelectedCpsWalkShape>* selectedCpsShapes,
                                            ContentHasher* hasherOut) const
{
    ContentHasher& hasher = *hasherOut;

    appendPointer(hasher, item.get());
    const bool active = item->isGloballyActivated();
    hasher.appendBool(active);
    if (!active) {
        return;
    }
    const bool locked = item->isLockedRecursive();
    hasher.appendBool(locked);
    double curveColor[4];
    getCurveOverlayColor(item, curveColor);
    for (int c = 0; c < 4; ++c) {
        hasher.appendDouble(curveColor[c]);
    }
    const bool selected = selection.isSelected(item.get());
    hasher.appendBool(selected);

    Bezier* isBezier = dynamic_cast<Bezier*>(item.get());
    RotoStrokeItem* isStroke = isBezier ? nullptr : dynamic_cast<RotoStrokeItem*>(item.get());
    if (isStroke) {
        const bool drawn = (selectedTool == eRotoToolSelectAll) && selected;
        hasher.appendBool(drawn);
        if (drawn) {
            // The stroke's points move only with its geometry generation; its knobs move them
            // only through the transform.
            hasher.appendU64(isStroke->getGeometryGeneration());
            Transform::Matrix3x3 transform;
            isStroke->getOverlayTransformAtTime(time, &transform);
            const double m[9] = { transform.a, transform.b, transform.c, transform.d, transform.e, transform.f, transform.g, transform.h, transform.i };
            for (int i = 0; i < 9; ++i) {
                hasher.appendDouble(m[i]);
            }
        }
    } else if (isBezier) {
        const bool shown = isCurveShown(std::static_pointer_cast<Bezier>(item));
        hasher.appendBool(shown);
        if (!shown) {
            return;
        }
        hasher.appendBool(isBezier->isOpenBezier());
        hasher.appendBool(isBezier->isCurveFinished());
        Transform::Matrix3x3 transform;
        const U64 transformId = isBezier->getOverlayTransformAtTime(time, &transform);
        bool trackLinked = false;
        BezierOverlayPolygonsConstPtr p = isBezier->getOverlayPolygons(time, featherVisible, transform, &trackLinked, overlayPixelSize(pixelScale));
        appendPointer(hasher, p.get());
        polygons->push_back(p);
        if (selection.cpsOf(isBezier)) {
            SelectedCpsWalkShape& walked = (*selectedCpsShapes)[isBezier];
            walked.polygons = p;
            walked.transformId = transformId;
        }
        if (!locked && selected) {
            // The interact state only shows on the selected shapes' points, tangents and feather bars.
            // The feather hint lines are as long on screen as the canonical direction they follow.
            hasher.appendI64(std::llround(1e6 * pixelScale.first / pixelScale.second));
            hasher.appendI64((int)selectedTool);
            const std::vector<const SelectedCP*>* ownCps = selection.cpsOf(isBezier);
            hasher.appendU64(ownCps ? ownCps->size() : 0);
            if (ownCps) {
                for (std::vector<const SelectedCP*>::const_iterator it = ownCps->begin(); it != ownCps->end(); ++it) {
                    appendPointer(hasher, (*it)->first.get());
                    appendPointer(hasher, (*it)->second.get());
                }
            }
            hasher.appendBool(ownCps && isDraggingOnePoint());
            const bool tangentDragged = (selection.draggedTangent == isBezier) && ((state == eEventStateDraggingLeftTangent) || (state == eEventStateDraggingRightTangent));
            hasher.appendBool(tangentDragged);
            if (tangentDragged) {
                hasher.appendI64((int)state);
                appendPointer(hasher, tangentBeingDragged.get());
            }
            const bool hovered = (selection.hoveredFeatherBar == isBezier);
            hasher.appendBool(hovered);
            if (hovered) {
                appendPointer(hasher, featherBarBeingHovered.first.get());
                appendPointer(hasher, featherBarBeingHovered.second.get());
            }
            const bool featherBarDragged = (state == eEventStateDraggingFeatherBar) && (selection.draggedFeatherBar == isBezier);
            hasher.appendBool(featherBarDragged);
            if (featherBarDragged) {
                appendPointer(hasher, featherBarBeingDragged.first.get());
                appendPointer(hasher, featherBarBeingDragged.second.get());
            }
            const std::list<BezierCPPtr>& cps = isBezier->getControlPoints();
            hasher.appendU64(cps.size());
            for (std::list<BezierCPPtr>::const_iterator itCp = cps.begin(); itCp != cps.end(); ++itCp) {
                appendPointer(hasher, itCp->get());
                const bool linked = trackLinked && (*itCp)->isLinkedToTrack();
                hasher.appendBool(linked);
                if (linked) {
                    hasher.appendBool((bool)(*itCp)->getResolvedTrack());
                }
            }
        }
    }
} // RotoCurveInteract::appendCurveItemSignature

void
RotoCurveInteract::buildCurveItemOverlay(double time,
                                         bool featherVisible,
                                         const RotoDrawableItemPtr& item,
                                         const CurvesOverlaySelection& selection,
                                         const std::pair<double, double>& pixelScale,
                                         OverlayDrawListPen& pen)
{
    double cpWidth = kControlPointMidSize * 2;
    if (!item->isGloballyActivated()) {
        return;
    }

    Bezier* isBezier = dynamic_cast<Bezier*>(item.get());
    RotoStrokeItem* isStroke = dynamic_cast<RotoStrokeItem*>(item.get());
    if (isStroke) {
        if (selectedTool != eRotoToolSelectAll) {
            return;
        }
        if (!selection.isSelected(isStroke)) {
            return;
        }

        std::list<std::list<std::pair<Point, double>>> strokes;
        isStroke->evaluateStroke(0, time, &strokes);
        bool locked = item->isLockedRecursive();
        double curveColor[4];
        if (!locked) {
            getCurveOverlayColor(item, curveColor);
        } else {
            curveColor[0] = 0.8;
            curveColor[1] = 0.8;
            curveColor[2] = 0.8;
            curveColor[3] = 1.;
        }
        pen.color(curveColor[0], curveColor[1], curveColor[2], curveColor[3]);

        for (std::list<std::list<std::pair<Point, double>>>::iterator itStroke = strokes.begin(); itStroke != strokes.end(); ++itStroke) {
            pen.lineWidth(1.5);
            pen.begin(OverlayDrawListPen::eModeLineStrip);
            for (std::list<std::pair<Point, double>>::const_iterator it2 = itStroke->begin(); it2 != itStroke->end(); ++it2) {
                pen.vertex(it2->first.x, it2->first.y);
            }
            pen.end();
        }
    } else if (isBezier) {
        if (!isCurveShown(std::static_pointer_cast<Bezier>(item))) {
            return;
        }
        // Is the Bezier a closed curve? Only if not an open Bezier, and it's finished.
        const bool isLoop = !isBezier->isOpenBezier() && isBezier->isCurveFinished();

        /// draw the control points if the bezier is selected
        const bool selected = selection.isSelected(isBezier);

        BezierOverlayPolygonsConstPtr polygons = isBezier->getOverlayPolygons(time, featherVisible, overlayPixelSize(pixelScale));

        bool locked = item->isLockedRecursive();
        double curveColor[4];
        if (!locked) {
            getCurveOverlayColor(item, curveColor);
        } else {
            curveColor[0] = 0.8;
            curveColor[1] = 0.8;
            curveColor[2] = 0.8;
            curveColor[3] = 1.;
        }
        const OverlayColor curveOverlayColor = OverlayColor::fromRGBA((float)curveColor[0], (float)curveColor[1], (float)curveColor[2], (float)curveColor[3]);
        pen.color(curveOverlayColor);
        pen.lineWidth(1.5);
        addCurveVertices(pen, polygons->curve, isLoop);

        /// draw the feather points
        bool clockWise = isBezier->isFeatherPolygonClockwiseOriented(true, time);

        if (featherVisible && !polygons->feather.empty()) {
            /// Draw feather only if visible (button is toggled in the user interface)
            pen.setDash(2., 2.);
            pen.lineWidth(1.5);
            addCurveVertices(pen, polygons->feather, isLoop);
            pen.setDash(0., 0.);
        }

        if (selected && !locked) {
            Transform::Matrix3x3 transform;
            isBezier->getTransformAtTime(time, &transform);

            const std::list<BezierCPPtr>& cps = isBezier->getControlPoints();
            const std::list<BezierCPPtr>& featherPts = isBezier->getFeatherPoints();
            assert(cps.size() == featherPts.size());

            if (cps.empty()) {
                return;
            }

            pen.color(0.85, 0.67, 0.);

            std::list<BezierCPPtr>::const_iterator itF = featherPts.begin();
            std::list<BezierCPPtr>::const_iterator prevCp = cps.end();
            if (prevCp != cps.begin()) {
                --prevCp;
            }
            std::list<BezierCPPtr>::const_iterator nextCp = cps.begin();
            if (nextCp != cps.end()) {
                ++nextCp;
            }
            const bool draggingOnePoint = isDraggingOnePoint();
            double drivenColor[3] = { 0., 0., 0. };
            if (isBezier->hasPointOverrides()) {
                appPTR->getCurrentSettings()->getDrivenColor(&drivenColor[0], &drivenColor[1], &drivenColor[2]);
            }
            static const std::vector<const SelectedCP*> noCps;
            const std::vector<const SelectedCP*>* ownCps = selection.cpsOf(isBezier);
            const std::vector<const SelectedCP*>& shapeCps = ownCps ? *ownCps : noCps;
            for (std::list<BezierCPPtr>::const_iterator it2 = cps.begin(); it2 != cps.end();
                 ++it2) {
                if (nextCp == cps.end()) {
                    nextCp = cps.begin();
                }
                if (prevCp == cps.end()) {
                    prevCp = cps.begin();
                }
                assert(itF != featherPts.end()); // because cps.size() == featherPts.size()
                if (itF == featherPts.end()) {
                    break;
                }
                double x, y;
                Transform::Point3D p, pF;
                (*it2)->getPositionAtTime(true, time, ViewIdx(0), &p.x, &p.y);
                p.z = 1.;

                double xF, yF;
                (*itF)->getPositionAtTime(true, time, ViewIdx(0), &pF.x, &pF.y);
                pF.z = 1.;

                p = Transform::matApplyProjected(transform, p);
                pF = Transform::matApplyProjected(transform, pF);

                x = p.x;
                y = p.y;
                xF = pF.x;
                yF = pF.y;

                /// draw the feather point only if it is distinct from the associated point
                bool drawFeather = featherVisible;
                if (featherVisible) {
                    drawFeather = !(*it2)->equalsAtTime(true, time, ViewIdx(0), **itF);
                }

                /// if the control point is the only control point being dragged, color it to identify it to the user
                bool colorChanged = false;
                SelectedCPs::const_iterator firstSelectedCP = selectedCps.begin();
                if (draggingOnePoint && ((firstSelectedCP->first == *it2) || (firstSelectedCP->second == *it2))) {
                    pen.color(0., 1., 1.);
                    colorChanged = true;
                }

                pen.setSmoothPoints(true);
                pen.pointSize(cpWidth);
                for (std::vector<const SelectedCP*>::const_iterator itSel = shapeCps.begin(); itSel != shapeCps.end(); ++itSel) {
                    const SelectedCP* cpIt = *itSel;
                    /// if the control point is selected, draw its tangent handles
                    if (cpIt->first == *it2) {
                        buildSelectedCp(pen, time, cpIt->first, x, y, transform);
                        if (drawFeather) {
                            buildSelectedCp(pen, time, cpIt->second, xF, yF, transform);
                        }
                        pen.color(0.2, 1., 0.);
                        colorChanged = true;
                        break;
                    } else if (cpIt->second == *it2) {
                        buildSelectedCp(pen, time, cpIt->second, x, y, transform);
                        if (drawFeather) {
                            buildSelectedCp(pen, time, cpIt->first, xF, yF, transform);
                        }
                        pen.color(0.2, 1., 0.);
                        colorChanged = true;
                        break;
                    }
                } // for(cpIt)

                pen.point(x, y);

                // A point following a track gets a square around it: magenta while the
                // track resolves, red when it is lost.
                // A point an export drives gets a square in the driven colour, over a track's.
                if ((*it2)->hasPositionOverride(true)) {
                    pen.color(drivenColor[0], drivenColor[1], drivenColor[2]);
                    pen.lineWidth(1.5);
                    pen.anchoredShape(x, y, OverlayDrawList::AnchoredShape::box(cpWidth * 1.5, cpWidth * 1.5));
                    colorChanged = true;
                } else if ((*it2)->isLinkedToTrack()) {
                    if ((*it2)->getResolvedTrack()) {
                        pen.color(1., 0.3, 1.);
                    } else {
                        pen.color(1., 0.15, 0.15);
                    }
                    pen.lineWidth(1.5);
                    pen.anchoredShape(x, y, OverlayDrawList::AnchoredShape::box(cpWidth * 1.5, cpWidth * 1.5));
                    colorChanged = true;
                }

                if (colorChanged) {
                    pen.color(0.85, 0.67, 0.);
                }

                if (draggingOnePoint && (firstSelectedCP->first == *itF) && !colorChanged) {
                    pen.color(0.2, 1., 0.);
                    colorChanged = true;
                }

                const double distFeather = 20.;
                bool isHovered = false;
                if (featherBarBeingHovered.first) {
                    assert(featherBarBeingHovered.second);
                    if (featherBarBeingHovered.first->isFeatherPoint()) {
                        isHovered = featherBarBeingHovered.first == *itF;
                    } else if (featherBarBeingHovered.second->isFeatherPoint()) {
                        isHovered = featherBarBeingHovered.second == *itF;
                    }
                }

                if (drawFeather) {
                    pen.setSmoothPoints(true);
                    pen.pointSize(cpWidth);
                    pen.point(xF, yF);
                    if ((*itF)->hasPositionOverride(true)) {
                        pen.color(drivenColor[0], drivenColor[1], drivenColor[2]);
                        pen.lineWidth(1.5);
                        pen.anchoredShape(xF, yF, OverlayDrawList::AnchoredShape::box(cpWidth * 1.5, cpWidth * 1.5));
                        pen.color(0.85, 0.67, 0.);
                    }

                    if (((state == eEventStateDraggingFeatherBar) && ((*itF == featherBarBeingDragged.first) || (*itF == featherBarBeingDragged.second))) || isHovered) {
                        pen.color(0.2, 1., 0.);
                        colorChanged = true;
                    } else {
                        pen.color(curveOverlayColor);
                    }

                    double dx = (xF - x);
                    double dy = (yF - y);
                    double dist = sqrt(dx * dx + dy * dy);

                    /// draw a link between the feather point and the control point.
                    /// Also extend that link of 20 pixels beyond the feather point.
                    pen.lineWidth(1.5);
                    pen.begin(OverlayDrawListPen::eModeLineStrip);
                    pen.vertex(x, y);
                    pen.vertex(xF, yF);
                    pen.end();
                    pen.beginGlyph(OverlayDrawListPen::eModeLines, xF, yF);
                    pen.vertex(0., 0.);
                    pen.vertex(dx * distFeather / dist, dy * distFeather / dist);
                    pen.end();

                    pen.color(0.85, 0.67, 0.);
                } else if (featherVisible) {
                    /// if the feather point is identical to the control point
                    /// draw a small hint line that the user can drag to move the feather point
                    if (!isBezier->isOpenBezier() && ((selectedTool == eRotoToolSelectAll) || (selectedTool == eRotoToolSelectFeatherPoints))) {
                        int cpCount = (*it2)->getBezier()->getControlPointsCount();
                        if (cpCount > 1) {
                            Point controlPoint;
                            controlPoint.x = x;
                            controlPoint.y = y;
                            Point featherPoint;
                            featherPoint.x = xF;
                            featherPoint.y = yF;

                            // A unit direction, so that the hint keeps its length on screen
                            // at any zoom: distFeather pixels, measured along x.
                            Bezier::expandToFeatherDistance(true, controlPoint, &featherPoint, 1., time, clockWise, transform, prevCp, it2, nextCp);

                            if (((state == eEventStateDraggingFeatherBar) && ((*itF == featherBarBeingDragged.first) || (*itF == featherBarBeingDragged.second))) || isHovered) {
                                pen.color(0.2, 1., 0.);
                                colorChanged = true;
                            } else {
                                pen.color(curveOverlayColor);
                            }

                            pen.lineWidth(1.5);
                            pen.beginGlyph(OverlayDrawListPen::eModeLines, x, y);
                            pen.vertex(0., 0.);
                            pen.vertex(distFeather * (featherPoint.x - x), distFeather * (featherPoint.y - y) * pixelScale.first / pixelScale.second);
                            pen.end();

                            pen.color(0.85, 0.67, 0.);
                        }
                    }
                } // isFeatherVisible()

                if (colorChanged) {
                    pen.color(0.85, 0.67, 0.);
                }

                // increment for next iteration
                if (itF != featherPts.end()) {
                    ++itF;
                }
                if (nextCp != cps.end()) {
                    ++nextCp;
                }
                if (prevCp != cps.end()) {
                    ++prevCp;
                }
            } // for(it2)
        } // if ( ( selected != selectedBeziers.end() ) && !locked ) {
    } // if (isBezier)
} // RotoCurveInteract::buildCurveItemOverlay

void
RotoCurveInteract::buildToolsOverlay(const std::pair<double, double>& pixelScale,
                                     OverlayDrawList* list,
                                     OverlayDrawList* viewportList)
{
    OverlayDrawListPen pen(list);
    OverlayDrawListPen viewportPen(viewportList);

    pen.lineWidth(1.5);
    pen.setDeformable(false);
    viewportPen.setDeformable(false);
    if (!_host->isDrawingPassiveOverlay()) {
        buildPaintToolOverlay(pen, pixelScale);
        if (objectSelect && (selectedTool == eRotoToolObjectSelect)) {
            objectSelect->buildOverlay(pen, viewportPen);
            pen.setDeformable(false);
        }
    }

    if (showCpsBbox) {
        buildSelectedCpsBBOX(pen, pixelScale);
    }
    if ((state == eEventStateSketchingBezier) && !sketchSamples.empty()) {
        pen.setSmoothLines(true);
        pen.lineWidth(1.5);
        pen.color(0.9, 0.5, 0.);
        pen.setDeformable(true);
        pen.begin(OverlayDrawListPen::eModeLineStrip);
        for (std::list<std::pair<double, double>>::const_iterator it = sketchSamples.begin(); it != sketchSamples.end(); ++it) {
            pen.vertex(it->first, it->second);
        }
        pen.vertex(lastMousePos.x(), lastMousePos.y());
        pen.end();
        pen.setDeformable(false);
    }
    buildRippleEditBorder(viewportPen, pixelScale);
} // RotoCurveInteract::buildToolsOverlay

void
RotoCurveInteract::appendToolsOverlaySignature(const std::pair<double, double>& pixelScale,
                                               ContentHasher* hasher) const
{
    OverlaySupport* overlay = _host->getCurrentViewportForOverlays();
    const bool passive = _host->isDrawingPassiveOverlay();
    hasher->appendBool(passive);
    hasher->appendDouble(pixelScale.first);
    hasher->appendDouble(pixelScale.second);
    hasher->appendI64((int)selectedRole);
    hasher->appendI64((int)selectedTool);
    hasher->appendI64((int)state);
    if (!passive) {
        appendPaintToolOverlaySignature(hasher);
        const bool objectSelectShown = objectSelect && (selectedTool == eRotoToolObjectSelect);
        hasher->appendBool(objectSelectShown);
        if (objectSelectShown) {
            objectSelect->appendOverlaySignature(hasher);
        }
    }

    hasher->appendBool(showCpsBbox);
    if (showCpsBbox) {
        hasher->appendDouble(selectedCpsBbox.left());
        hasher->appendDouble(selectedCpsBbox.top());
        hasher->appendDouble(selectedCpsBbox.right());
        hasher->appendDouble(selectedCpsBbox.bottom());
        const QPointF pivot = getSelectedCpsPivot();
        hasher->appendDouble(pivot.x());
        hasher->appendDouble(pivot.y());
        hasher->appendI64((int)hoverState);
        hasher->appendI64((int)transformMode);
    }

    // Samples are only ever appended to, or all cleared.
    const bool sketching = (state == eEventStateSketchingBezier) && !sketchSamples.empty();
    hasher->appendBool(sketching);
    if (sketching) {
        hasher->appendU64(sketchSamples.size());
        hasher->appendDouble(sketchSamples.front().first);
        hasher->appendDouble(sketchSamples.front().second);
        hasher->appendDouble(sketchSamples.back().first);
        hasher->appendDouble(sketchSamples.back().second);
        hasher->appendDouble(lastMousePos.x());
        hasher->appendDouble(lastMousePos.y());
    }

    const bool rippleBorder = !passive && overlay && getCurveContext()->isRippleEditEnabled();
    hasher->appendBool(rippleBorder);
    if (rippleBorder) {
        const RectD view = overlay->getViewportRect();
        hasher->appendDouble(view.x1);
        hasher->appendDouble(view.y1);
        hasher->appendDouble(view.x2);
        hasher->appendDouble(view.y2);
        hasher->appendDouble(overlay->getScreenPixelRatio());
    }
} // RotoCurveInteract::appendToolsOverlaySignature

void
RotoCurveInteract::drawCurvesOverlayRun(double time,
                                        bool featherVisible,
                                        const CurvesOverlaySelection& selection,
                                        const std::pair<double, double>& pixelScale,
                                        std::list<RotoDrawableItemPtr>::const_iterator first,
                                        std::list<RotoDrawableItemPtr>::const_iterator last,
                                        OverlaySupport* overlay,
                                        const OverlayDrawState& drawState)
{
    ContentHasher hasher;
    std::vector<BezierOverlayPolygonsConstPtr> polygons;

    hasher.appendDouble(time);
    hasher.appendBool(featherVisible);
    OverlayDrawProbe* drawProbe = OverlayDrawProbe::instance();
    const double signatureStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    OverlayDrawListRunKey key;
    key.first = first->get();
    for (std::list<RotoDrawableItemPtr>::const_iterator it = first; it != last; ++it) {
        appendCurveItemSignature(time, featherVisible, *it, selection, pixelScale, &polygons, &_selectedCpsBoxWalkPolygons, &hasher);
        key.last = it->get();
        ++key.count;
    }
    if (drawProbe) {
        drawProbe->noteWalkPart(OverlayDrawProbe::eWalkPartSignature, OverlayDrawProbe::nowMs() - signatureStartMs);
    }

    OverlayDrawListRunCaches<CurvesOverlayRunHold>::Entry& entry = _curvesOverlay.find(key);
    OverlayDrawListCache& cache = entry.cache;
    CurvesOverlayRunHold& hold = entry.hold;
    for (std::vector<RotoDrawableItemWPtr>::const_iterator it = hold.items.begin(); it != hold.items.end(); ++it) {
        if (it->expired()) {
            cache.invalidate();
            break;
        }
    }
    if (OverlayDrawList* list = cache.rebuildFor(hasher.finalize())) {
        ++_curvesOverlayRebuilds;
        OverlayDrawListPen pen(list);
        pen.setSmoothLines(true);
        pen.setSmoothPoints(false);
        hold.items.clear();
        for (std::list<RotoDrawableItemPtr>::const_iterator it = first; it != last; ++it) {
            hold.items.push_back(*it);
            buildCurveItemOverlay(time, featherVisible, *it, selection, pixelScale, pen);
        }
        hold.polygons.swap(polygons);
    }
    if (!cache.list().empty()) {
        overlay->drawOverlayDrawList(cache.list(), drawState);
    }
} // RotoCurveInteract::drawCurvesOverlayRun

void
RotoCurveInteract::keySelectedCpsBox(double time)
{
    _selectedCpsBoxPassKeyed = false;
    _selectedCpsBoxPassCurrent = false;
    _selectedCpsBoxPassPolygons.clear();
    _selectedCpsBoxPassTransformIds.clear();
    // computeSelectedCpsBBOX() reads the points at the host's time, the walk read them at time.
    if (selectedCps.empty() || (_host->getCurrentTime() != time)) {
        return;
    }
    const Bezier* lastCurve = nullptr;
    for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end(); ++it) {
        if (!it->first) {
            return;
        }
        const BezierPtr curve = it->first->getBezier();
        if (!curve) {
            return;
        }
        if (curve.get() == lastCurve) {
            continue;
        }
        lastCurve = curve.get();
        // A shape the walk did not read (hidden or inactive) has no polygons to stand for its points.
        std::unordered_map<const Bezier*, SelectedCpsWalkShape>::const_iterator found = _selectedCpsBoxWalkPolygons.find(lastCurve);
        if ((found == _selectedCpsBoxWalkPolygons.end()) || !found->second.polygons) {
            return;
        }
        _selectedCpsBoxPassPolygons.push_back(found->second.polygons);
        _selectedCpsBoxPassTransformIds.push_back(found->second.transformId);
    }
    _selectedCpsBoxPassKeyed = true;
    _selectedCpsBoxPassTime = time;
    _selectedCpsBoxPassCurrent = _selectedCpsBoxKey.valid && (_selectedCpsBoxKey.time == time) && (_selectedCpsBoxKey.polygons == _selectedCpsBoxPassPolygons) && (_selectedCpsBoxKey.transformIds == _selectedCpsBoxPassTransformIds) && (_selectedCpsBoxKey.cpsGeneration == selectedCps.generation());
} // RotoCurveInteract::keySelectedCpsBox

void
RotoCurveInteract::drawCurvesOverlay(double time)
{
    OverlaySupport* overlay = _host->getCurrentViewportForOverlays();
    if (!overlay) {
        return;
    }
    OverlayDrawProbe* drawProbe = OverlayDrawProbe::instance();
    const double walkStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    const double rendererBeforeMs = drawProbe ? drawProbe->rendererMs() : 0.;
    if (drawProbe) {
        drawProbe->noteGpuListsBegin();
    }
    std::pair<double, double> pixelScale(1., 1.);
    overlay->getPixelScale(pixelScale.first, pixelScale.second);
    const bool featherVisible = isFeatherVisible();
    const double orderStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    const std::list<RotoDrawableItemPtr> drawables = getCurveContext()->getCurvesByRenderOrder();

    const double stateStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    if (drawProbe) {
        drawProbe->noteWalkPart(OverlayDrawProbe::eWalkPartOrder, stateStartMs - orderStartMs);
    }
    const OverlayDrawState drawState = _host->getOverlayDrawState();
    const double selectStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    if (drawProbe) {
        drawProbe->noteWalkPart(OverlayDrawProbe::eWalkPartState, selectStartMs - stateStartMs);
    }
    const CurvesOverlaySelection& selection = getCurvesOverlaySelection();
    const double restartStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    if (drawProbe) {
        drawProbe->noteWalkPart(OverlayDrawProbe::eWalkPartSelect, restartStartMs - selectStartMs);
    }
    _curvesOverlay.restart();
    _selectedCpsBoxWalkPolygons.clear();
    if (drawProbe) {
        drawProbe->noteWalkPart(OverlayDrawProbe::eWalkPartRestart, OverlayDrawProbe::nowMs() - restartStartMs);
    }
    OverlayDrawListBatch batch(overlay);
    std::list<RotoDrawableItemPtr>::const_iterator first = drawables.begin();
    while (first != drawables.end()) {
        std::list<RotoDrawableItemPtr>::const_iterator last = first;
        ++last;
        if (!selection.isSelected(first->get())) {
            while ((last != drawables.end()) && !selection.isSelected(last->get())) {
                ++last;
            }
        }
        drawCurvesOverlayRun(time, featherVisible, selection, pixelScale, first, last, overlay, drawState);
        first = last;
    }
    const double trimStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    _curvesOverlay.trim();
    const double keyStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    if (drawProbe) {
        drawProbe->noteWalkPart(OverlayDrawProbe::eWalkPartRestart, keyStartMs - trimStartMs);
    }
    keySelectedCpsBox(time);
    _selectedCpsBoxWalkPolygons.clear();

    const double extrasStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    const double extrasRendererBeforeMs = drawProbe ? drawProbe->rendererMs() : 0.;
    if (drawProbe) {
        drawProbe->noteWalkPart(OverlayDrawProbe::eWalkPartKey, extrasStartMs - keyStartMs);
    }
    ContentHasher extrasHasher;
    extrasHasher.appendDouble(time);
    appendOverlayExtrasSignature(time, &extrasHasher);
    if (OverlayDrawList* list = _curvesExtrasOverlay.rebuildFor(extrasHasher.finalize())) {
        OverlayDrawListPen pen(list);
        pen.setSmoothLines(true);
        pen.setSmoothPoints(false);
        buildOverlayExtras(time, pen);
    }
    if (!_curvesExtrasOverlay.list().empty()) {
        overlay->drawOverlayDrawList(_curvesExtrasOverlay.list(), drawState);
    }
    const double batchEndStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    const double batchEndRendererBeforeMs = drawProbe ? drawProbe->rendererMs() : 0.;
    if (drawProbe) {
        drawProbe->noteWalkPart(OverlayDrawProbe::eWalkPartExtras, batchEndStartMs - extrasStartMs - (batchEndRendererBeforeMs - extrasRendererBeforeMs));
    }
    batch.end();
    if (drawProbe) {
        drawProbe->noteWalkPart(OverlayDrawProbe::eWalkPartBatchEnd, OverlayDrawProbe::nowMs() - batchEndStartMs - (drawProbe->rendererMs() - batchEndRendererBeforeMs));
        drawProbe->noteWalk(OverlayDrawProbe::nowMs() - walkStartMs - (drawProbe->rendererMs() - rendererBeforeMs));
        drawProbe->noteGpuListsEnd();
    }
} // RotoCurveInteract::drawCurvesOverlay

void
RotoCurveInteract::drawOverlay(double /*time*/)
{
    OverlaySupport* overlay = _host->getCurrentViewportForOverlays();
    if (!overlay) {
        return;
    }
    OverlayDrawProbe* drawProbe = OverlayDrawProbe::instance();
    const double toolsStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
    const double rendererBeforeMs = drawProbe ? drawProbe->rendererMs() : 0.;
    double bboxMs = 0.;
    std::pair<double, double> pixelScale;

    overlay->getPixelScale(pixelScale.first, pixelScale.second);

    if (!_host->isDrawingPassiveOverlay()) {
        drawPaintToolPreview();
    }

    // A follow, a transform knob or an expression moves the points without passing through the
    // interact, so the box is taken from where they are drawn now, before the signature reads it.
    // It is computed again only when the curve walk just before found a change in what it reads.
    const bool boxCurrent = _selectedCpsBoxPassCurrent;
    const bool boxKeyed = _selectedCpsBoxPassKeyed;
    _selectedCpsBoxPassCurrent = false;
    _selectedCpsBoxPassKeyed = false;
    if (!selectedCps.empty() && !boxCurrent) {
        const double bboxStartMs = drawProbe ? OverlayDrawProbe::nowMs() : 0.;
        const unsigned long long computesBefore = _selectedCpsBoxComputes;
        computeSelectedCpsBBOX();
        if (boxKeyed && (_selectedCpsBoxComputes != computesBefore)) {
            _selectedCpsBoxKey.valid = true;
            _selectedCpsBoxKey.time = _selectedCpsBoxPassTime;
            _selectedCpsBoxKey.cpsGeneration = selectedCps.generation();
            _selectedCpsBoxKey.polygons.swap(_selectedCpsBoxPassPolygons);
            _selectedCpsBoxKey.transformIds.swap(_selectedCpsBoxPassTransformIds);
        }
        if (drawProbe) {
            bboxMs = OverlayDrawProbe::nowMs() - bboxStartMs;
        }
    }

    ContentHasher signature;
    appendToolsOverlaySignature(pixelScale, &signature);
    const U64 toolsSignature = signature.finalize();
    // Both lists are built from the one signature, so they are rebuilt together.
    OverlayDrawList* list = _toolsOverlay.rebuildFor(toolsSignature);
    OverlayDrawList* viewportList = _toolsViewportOverlay.rebuildFor(toolsSignature);
    if (list && viewportList) {
        buildToolsOverlay(pixelScale, list, viewportList);
    }
    if (!_toolsOverlay.list().empty()) {
        overlay->drawOverlayDrawList(_toolsOverlay.list(), OverlayDrawState());
    }
    if (!_toolsViewportOverlay.list().empty()) {
        overlay->drawInViewportSpace([&]() {
            overlay->drawOverlayDrawList(_toolsViewportOverlay.list(), OverlayDrawState());
        });
    }
    if (drawProbe) {
        drawProbe->noteBBox(bboxMs);
        drawProbe->noteTools(OverlayDrawProbe::nowMs() - toolsStartMs - bboxMs - (drawProbe->rendererMs() - rendererBeforeMs));
    }
} // drawOverlay

void
RotoCurveInteract::buildRippleEditBorder(OverlayDrawListPen& pen,
                                         const std::pair<double, double>& pixelScale)
{
    bool isPaintRole = (selectedRole == eRotoRolePaintBrush) || (selectedRole == eRotoRoleCloneBrush) || (selectedRole == eRotoRoleMergeBrush) || (selectedRole == eRotoRoleEffectBrush);
    if (isPaintRole || _host->isDrawingPassiveOverlay() || !getCurveContext()->isRippleEditEnabled()) {
        return;
    }
    RectD view = _host->getCurrentViewportForOverlays()->getViewportRect();
    double screenPixelRatio = _host->getCurrentViewportForOverlays()->getScreenPixelRatio();
    // Inset by half the line width so the whole line stays inside the viewport.
    const double lineWidth = 3.;
    double insetX = 0.5 * lineWidth * screenPixelRatio * pixelScale.first;
    double insetY = 0.5 * lineWidth * screenPixelRatio * pixelScale.second;

    pen.setSmoothLines(false);
    pen.lineWidth(lineWidth);
    pen.color(0.9, 0.1, 0.1);
    pen.begin(OverlayDrawListPen::eModeLineLoop);
    pen.vertex(view.x1 + insetX, view.y1 + insetY);
    pen.vertex(view.x2 - insetX, view.y1 + insetY);
    pen.vertex(view.x2 - insetX, view.y2 - insetY);
    pen.vertex(view.x1 + insetX, view.y2 - insetY);
    pen.end();
    pen.setSmoothLines(true);
}

void
RotoCurveInteract::onViewportSelectionCleared()
{
    if (!isStickySelectionEnabled() && !shiftDown) {
        clearSelection();
    }

    if ((selectedTool == eRotoToolDrawBezier) || (selectedTool == eRotoToolOpenBezier)) {
        if (((selectedTool == eRotoToolDrawBezier) || (selectedTool == eRotoToolOpenBezier)) && builtBezier && !builtBezier->isCurveFinished()) {
            pushUndoCommand(new OpenCloseUndoCommand(shared_from_this(), builtBezier));

            builtBezier.reset();
            selectedCps.clear();
            setCurrentTool(selectAllAction.lock());
            getCurveContext()->evaluateChange();
        }
    }
}

void
RotoCurveInteract::onViewportSelectionUpdated(const ViewportSelection& selection,
                                              bool onRelease)
{
    if (!onRelease || !getNode()->isSettingsPanelVisible()) {
        return;
    }

    bool stickySel = isStickySelectionEnabled();
    if (!stickySel && !shiftDown) {
        clearCPSSelection();
        selectedItems.clear();
    }

    int selectionMode = -1;
    if (selectedTool == eRotoToolSelectAll) {
        selectionMode = 0;
    } else if (selectedTool == eRotoToolSelectPoints) {
        selectionMode = 1;
    } else if ((selectedTool == eRotoToolSelectFeatherPoints) || (selectedTool == eRotoToolSelectCurves)) {
        selectionMode = 2;
    }

    bool featherVisible = isFeatherVisible();
    RotoCurveContextPtr ctx = getCurveContext();
    assert(ctx);
    std::list<RotoDrawableItemPtr> curves = ctx->getCurvesByRenderOrder();
    for (std::list<RotoDrawableItemPtr>::const_iterator it = curves.begin(); it != curves.end(); ++it) {
        BezierPtr isBezier = std::dynamic_pointer_cast<Bezier>(*it);
        if ((*it)->isLockedRecursive() || (isBezier && !isCurveShown(isBezier))) {
            continue;
        }

        if (isBezier) {
            SelectedCPs points = isBezier->controlPointsWhere([&selection](double x, double y) {
                return selection.contains(x, y);
            },
                                                              selectionMode);
            if (selectedTool != eRotoToolSelectCurves) {
                for (SelectedCPs::iterator ptIt = points.begin(); ptIt != points.end(); ++ptIt) {
                    if (!featherVisible && ptIt->first->isFeatherPoint()) {
                        continue;
                    }
                    SelectedCPs::const_iterator foundCP = std::find(selectedCps.begin(), selectedCps.end(), *ptIt);
                    if (foundCP == selectedCps.end()) {
                        if (!shiftDown || !ctrlDown) {
                            selectedCps.push_back(*ptIt);
                        }
                    } else {
                        if (shiftDown && ctrlDown) {
                            selectedCps.erase(foundCP);
                        }
                    }
                }
            }
            if (!points.empty()) {
                selectedItems.push_back(isBezier);
            }
        }
    }

    if (!selectedItems.empty()) {
        ctx->select(selectedItems.list(), RotoItem::eSelectionReasonOverlayInteract);
    } else if (!stickySel && !shiftDown) {
        ctx->clearSelection(RotoItem::eSelectionReasonOverlayInteract);
    }

    computeSelectedCpsBBOX();
} // RotoCurveInteract::onViewportSelectionUpdated

bool
RotoCurveInteract::onOverlayPenDoubleClicked(const QPointF& pos)
{
    bool didSomething = false;
    std::pair<double, double> pixelScale;

    pixelScale = getPixelScale();

    if (selectedTool == eRotoToolSelectAll) {
        double bezierSelectionTolerance = kBezierSelectionTolerance * pixelScale.first;
        double nearbyBezierT;
        int nearbyBezierCPIndex;
        bool isFeather;
        BezierPtr nearbyBezier = nearbyShownBezier(pos, bezierSelectionTolerance, &nearbyBezierCPIndex, &nearbyBezierT, &isFeather);

        if (nearbyBezier) {
            /// If the bezier is already selected and we re-click on it, change the transform mode
            handleBezierSelection(nearbyBezier);
            clearCPSSelection();
            const std::list<BezierCPPtr>& cps = nearbyBezier->getControlPoints();
            const std::list<BezierCPPtr>& fps = nearbyBezier->getFeatherPoints();
            assert(cps.size() == fps.size());
            std::list<BezierCPPtr>::const_iterator itCp = cps.begin();
            std::list<BezierCPPtr>::const_iterator itFp = fps.begin();
            for (; itCp != cps.end(); ++itCp, ++itFp) {
                selectedCps.push_back(std::make_pair(*itCp, *itFp));
            }
            if (selectedCps.size() > 1) {
                computeSelectedCpsBBOX();
            }
            didSomething = true;
        }
    }

    return didSomething;
} // onOverlayPenDoubleClicked

bool
RotoCurveInteract::claimsAltPenDown(double time,
                                    const QPointF& pos)
{
    altPressClaimed = false;
    if ((selectedTool != eRotoToolSelectAll) && (selectedTool != eRotoToolSelectFeatherPoints)) {
        return false;
    }
    if (!isFeatherVisible()) {
        return false;
    }
    std::pair<double, double> pixelScale;
    _host->getCurrentViewportForOverlays()->getPixelScale(pixelScale.first, pixelScale.second);

    // Same precedence as onOverlayPenDown (a point, then a tangent handle, then a feather bar), so
    // the press is claimed exactly when onOverlayPenDown would grab a feather handle with it.
    RotoCurveContextPtr context = getCurveContext();
    assert(context);
    double nearbyBezierT;
    int nearbyBezierCPIndex;
    bool isFeather;
    BezierPtr nearbyBezier = context->isNearbyBezier(pos.x(), pos.y(), kBezierSelectionTolerance * pixelScale.first, &nearbyBezierCPIndex, &nearbyBezierT, &isFeather);
    if (nearbyBezier) {
        const Bezier::ControlPointSelectionPrefEnum pref = (selectedTool == eRotoToolSelectFeatherPoints) ? Bezier::eControlPointSelectionPrefFeatherFirst : Bezier::eControlPointSelectionPrefWhateverFirst;
        int nearbyCpIndex = -1;
        std::pair<BezierCPPtr, BezierCPPtr> nearbyCP = nearbyBezier->isNearbyControlPoint(pos.x(), pos.y(), kControlPointSelectionTolerance * pixelScale.first, pref, &nearbyCpIndex);
        if (nearbyCP.first) {
            altPressClaimed = nearbyCP.first->isFeatherPoint();

            return altPressClaimed;
        }
    }
    const double tangentSelectionTol = kTangentHandleSelectionTolerance * pixelScale.first;
    for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end(); ++it) {
        BezierCPPtr tangentOf;
        if (selectedTool == eRotoToolSelectAll) {
            if (it->first->isNearbyTangent(true, time, ViewIdx(0), pos.x(), pos.y(), tangentSelectionTol) >= 0) {
                tangentOf = it->first;
            } else if (it->second && (it->second->isNearbyTangent(true, time, ViewIdx(0), pos.x(), pos.y(), tangentSelectionTol) >= 0)) {
                tangentOf = it->second;
            }
        } else {
            const BezierCPPtr& fp = it->first->isFeatherPoint() ? it->first : it->second;
            if (fp && (fp->isNearbyTangent(true, time, ViewIdx(0), pos.x(), pos.y(), tangentSelectionTol) >= 0)) {
                tangentOf = fp;
            }
        }
        if (tangentOf) {
            altPressClaimed = tangentOf->isFeatherPoint();

            return altPressClaimed;
        }
    }
    if (isNearbyFeatherBar(time, pixelScale, pos).first) {
        altPressClaimed = true;

        return true;
    }

    return false;
}

bool
RotoCurveInteract::pressPicksDrawnItem(double time,
                                       const QPointF& pos) const
{
    // Every other tool makes or changes something wherever it is pressed.
    switch (selectedTool) {
    case eRotoToolSelectAll:
    case eRotoToolSelectPoints:
    case eRotoToolSelectFeatherPoints:
    case eRotoToolSelectCurves:
        break;
    default:

        return false;
    }
    const bool featherVisible = isFeatherVisible();
    if ((selectedTool == eRotoToolSelectFeatherPoints) && !featherVisible) {
        return false;
    }
    const std::pair<double, double> pixelScale = getPixelScale();

    // The same tests, tolerances and tools as onOverlayPenDown.
    int nearbyBezierCPIndex;
    double nearbyBezierT;
    bool isFeather;
    if (nearbyShownBezier(pos, kBezierSelectionTolerance * pixelScale.first, &nearbyBezierCPIndex, &nearbyBezierT, &isFeather)) {
        return true;
    }
    if (selectedTool != eRotoToolSelectCurves) {
        const double tangentSelectionTol = kTangentHandleSelectionTolerance * pixelScale.first;
        for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end(); ++it) {
            for (const BezierCPPtr& cp : { it->first, it->second }) {
                if (!cp || (cp->isFeatherPoint() && !featherVisible)) {
                    continue;
                }
                const bool toolTakes = (selectedTool == eRotoToolSelectAll) || ((selectedTool == eRotoToolSelectFeatherPoints) == cp->isFeatherPoint());
                if (toolTakes && (cp->isNearbyTangent(true, time, ViewIdx(0), pos.x(), pos.y(), tangentSelectionTol) >= 0)) {
                    return true;
                }
            }
        }
        if ((selectedTool != eRotoToolSelectPoints) && featherVisible && isNearbyFeatherBar(time, pixelScale, pos).first) {
            return true;
        }
    }

    return isMouseInteractingWithCPSBbox(pos, kControlPointSelectionTolerance * pixelScale.first, pixelScale) != eEventStateNone;
}

void
RotoCurveInteract::syncModifiers(KeyboardModifiers modifiers)
{
    const std::pair<int*, KeyboardModifierEnum> held[] = {
        std::make_pair(&shiftDown, eKeyboardModifierShift),
        std::make_pair(&ctrlDown, eKeyboardModifierControl),
        std::make_pair(&altDown, eKeyboardModifierAlt),
    };
    for (const std::pair<int*, KeyboardModifierEnum>& h : held) {
        if (!modifiers.testFlag(h.second)) {
            *h.first = 0;
        } else if (*h.first == 0) {
            *h.first = 1;
        }
    }
    if (!modifiers.testFlag(eKeyboardModifierAlt)) {
        altPressClaimed = false;
    }
}

bool
RotoCurveInteract::onOverlayPenDown(double time,
                                    const QPointF& pos,
                                    double pressure,
                                    double timestamp,
                                    PenType pen)
{
    // A drag's first motion measures from here. The last hover cannot stand in: a pen may not report
    // one, and a viewer pan or a modal dialog moves the cursor over the canvas with no motion sent here.
    lastClickPos = pos;
    lastMousePos = pos;

    const bool altPress = altPressClaimed;
    altPressClaimed = false;
    featherBarKeepsTangents = false;
    smoothingInsertedPoint = false;

    // Every command this press and the drag after it push is one undo step, closed at pen up.
    undoGesture.begin();
    beginDragRender();

    if (objectSelect && (selectedTool == eRotoToolObjectSelect)) {
        return objectSelect->penDown(time, pos, shiftDown > 0);
    }

    std::pair<double, double> pixelScale;
    pixelScale = getPixelScale();

    bool didSomething = false;
    double tangentSelectionTol = kTangentHandleSelectionTolerance * pixelScale.first;
    double cpSelectionTolerance = kControlPointSelectionTolerance * pixelScale.first;

    onPenDownStarted(pen);

    RotoCurveContextPtr context = getCurveContext();
    assert(context);

    const bool featherVisible = isFeatherVisible();

    //////////////////BEZIER SELECTION
    /////Check if the point is nearby a bezier
    /// tolerance for bezier selection
    double bezierSelectionTolerance = kBezierSelectionTolerance * pixelScale.first;
    double nearbyBezierT;
    int nearbyBezierCPIndex;
    bool isFeather;
    BezierPtr nearbyBezier = nearbyShownBezier(pos, bezierSelectionTolerance, &nearbyBezierCPIndex, &nearbyBezierT, &isFeather);
    std::pair<BezierCPPtr, BezierCPPtr> nearbyCP;
    int nearbyCpIndex = -1;
    if (nearbyBezier) {
        /////////////////CONTROL POINT SELECTION
        //////Check if the point is nearby a control point of a selected bezier
        /// Find out if the user selected a control point

        Bezier::ControlPointSelectionPrefEnum pref = Bezier::eControlPointSelectionPrefWhateverFirst;
        if ((selectedTool == eRotoToolSelectFeatherPoints) && featherVisible) {
            pref = Bezier::eControlPointSelectionPrefFeatherFirst;
        }

        nearbyCP = nearbyBezier->isNearbyControlPoint(pos.x(), pos.y(), cpSelectionTolerance, pref, &nearbyCpIndex);
    }

    ////////////////// TANGENT SELECTION
    /// in all cases except cusp/smooth if a control point is selected, check if the user clicked on a tangent handle
    /// in which case we go into eEventStateDraggingTangent mode
    if (!nearbyCP.first && (selectedTool != eRotoToolCuspPoints) && (selectedTool != eRotoToolSmoothPoints) && (selectedTool != eRotoToolSelectCurves)) {
        for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end(); ++it) {
            if ((selectedTool == eRotoToolSelectAll) || (selectedTool == eRotoToolDrawBezier)) {
                int ret = it->first->isNearbyTangent(true, time, ViewIdx(0), pos.x(), pos.y(), tangentSelectionTol);
                if (ret >= 0) {
                    tangentBeingDragged = it->first;
                    state = ret == 0 ? eEventStateDraggingLeftTangent : eEventStateDraggingRightTangent;
                    didSomething = true;
                } else {
                    /// try with the counter part point
                    if (it->second) {
                        ret = it->second->isNearbyTangent(true, time, ViewIdx(0), pos.x(), pos.y(), tangentSelectionTol);
                    }
                    if (ret >= 0) {
                        tangentBeingDragged = it->second;
                        state = ret == 0 ? eEventStateDraggingLeftTangent : eEventStateDraggingRightTangent;
                        didSomething = true;
                    }
                }
            } else if (selectedTool == eRotoToolSelectFeatherPoints) {
                const BezierCPPtr& fp = it->first->isFeatherPoint() ? it->first : it->second;
                int ret = fp->isNearbyTangent(true, time, ViewIdx(0), pos.x(), pos.y(), tangentSelectionTol);
                if (ret >= 0) {
                    tangentBeingDragged = fp;
                    state = ret == 0 ? eEventStateDraggingLeftTangent : eEventStateDraggingRightTangent;
                    didSomething = true;
                }
            } else if (selectedTool == eRotoToolSelectPoints) {
                const BezierCPPtr& cp = it->first->isFeatherPoint() ? it->second : it->first;
                int ret = cp->isNearbyTangent(true, time, ViewIdx(0), pos.x(), pos.y(), tangentSelectionTol);
                if (ret >= 0) {
                    tangentBeingDragged = cp;
                    state = ret == 0 ? eEventStateDraggingLeftTangent : eEventStateDraggingRightTangent;
                    didSomething = true;
                }
            }

            /// check in case this is a feather tangent
            if (tangentBeingDragged && tangentBeingDragged->isFeatherPoint() && !featherVisible) {
                tangentBeingDragged.reset();
                state = eEventStateNone;
                didSomething = false;
            }

            if (didSomething) {
                return didSomething;
            }
        }
    }

    switch (selectedTool) {
    case eRotoToolSelectAll:
    case eRotoToolSelectPoints:
    case eRotoToolSelectFeatherPoints: {
        if ((selectedTool == eRotoToolSelectFeatherPoints) && !featherVisible) {
            /// nothing to do
            break;
        }
        std::pair<BezierCPPtr, BezierCPPtr> featherBarSel;
        if (((selectedTool == eRotoToolSelectAll) || (selectedTool == eRotoToolSelectFeatherPoints))) {
            featherBarSel = isNearbyFeatherBar(time, pixelScale, pos);
            if (featherBarSel.first && !featherVisible) {
                featherBarSel.first.reset();
                featherBarSel.second.reset();
            }
        }
        // Grabbing the bar of an already selected point keeps the selection, so the drag moves
        // every selected feather; handleControlPointSelection would drop it on Shift.
        bool featherBarIsSelected = false;
        if (featherBarSel.first) {
            for (SelectedCPs::const_iterator it = selectedCps.begin(); it != selectedCps.end(); ++it) {
                if ((it->first == featherBarSel.first) || (it->second == featherBarSel.first)) {
                    featherBarIsSelected = true;
                    break;
                }
            }
        }

        if (nearbyBezier) {
            /// check if the user clicked nearby the cross hair of the selection rectangle in which case
            /// we drag all the control points selected
            if (nearbyCP.first) {
                handleControlPointSelection(nearbyCP);
                handleBezierSelection(nearbyBezier);
                if (pen == ePenTypeRMB) {
                    state = eEventStateNone;
                    showMenuForControlPoint(nearbyCP.first);
                } else if ((pen == ePenTypeLMB) && ctrlDown && !shiftDown && !altDown) {
                    // Ctrl+click breaks the point's handles rather than starting a drag.
                    state = eEventStateNone;
                    cpBeingDragged.first.reset();
                    cpBeingDragged.second.reset();
                    std::list<SelectedCP> toBreak;
                    toBreak.push_back(nearbyCP);
                    pushUndoCommand(new BreakTangentsUndoCommand(shared_from_this(), toBreak, time));
                }
                didSomething = true;
            } else if (featherBarSel.first) {
                if (!featherBarIsSelected) {
                    clearCPSSelection();
                }
                featherBarBeingDragged = featherBarSel;

                /// Also select the point only if the curve is the same!
                if (featherBarSel.first->getBezier() == nearbyBezier) {
                    if (!featherBarIsSelected) {
                        handleControlPointSelection(featherBarBeingDragged);
                    }
                    handleBezierSelection(nearbyBezier);
                }
                state = eEventStateDraggingFeatherBar;
                featherBarKeepsTangents = altPress;
                evaluateOnPenUp = true;
                didSomething = true;
            } else {
                bool found = false;
                for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
                    if (it->get() == nearbyBezier.get()) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    handleBezierSelection(nearbyBezier);
                }
                if (pen == ePenTypeLMB || pen == ePenTypeMMB) {
                    if (ctrlDown && altDown && !shiftDown) {
                        insertPointAndDrag(nearbyBezier, nearbyBezierCPIndex, nearbyBezierT);
                    } else {
                        state = eEventStateDraggingSelectedControlPoints;
                        bezierBeingDragged = nearbyBezier;
                    }
                } else if (pen == ePenTypeRMB) {
                    showMenuForCurve(nearbyBezier);
                }
                didSomething = true;
            }
        } else {
            if (featherBarSel.first) {
                featherBarBeingDragged = featherBarSel;
                if (!featherBarIsSelected) {
                    clearCPSSelection();
                    handleControlPointSelection(featherBarBeingDragged);
                }
                state = eEventStateDraggingFeatherBar;
                featherBarKeepsTangents = altPress;
                evaluateOnPenUp = true;
                didSomething = true;
            }
            if (state == eEventStateNone) {
                state = isMouseInteractingWithCPSBbox(pos, cpSelectionTolerance, pixelScale);
                if (state != eEventStateNone) {
                    didSomething = true;
                }
            }
        }
        break;
    }
    case eRotoToolSelectCurves:

        if (nearbyBezier) {
            /// If the bezier is already selected and we re-click on it, change the transform mode
            bool found = false;
            for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
                if (it->get() == nearbyBezier.get()) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                handleBezierSelection(nearbyBezier);
            }
            if (pen == ePenTypeRMB) {
                showMenuForCurve(nearbyBezier);
            } else {
                if (ctrlDown && altDown && !shiftDown) {
                    insertPointAndDrag(nearbyBezier, nearbyBezierCPIndex, nearbyBezierT);
                }
            }
            didSomething = true;
        } else {
            if (state == eEventStateNone) {
                state = isMouseInteractingWithCPSBbox(pos, cpSelectionTolerance, pixelScale);
                if (state != eEventStateNone) {
                    didSomething = true;
                }
            }
        }
        break;
    case eRotoToolAddPoints:
        /// If the user clicked on a bezier and this bezier is selected add a control point by
        /// splitting up the targeted segment
        if (nearbyBezier) {
            bool found = false;
            for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
                if (it->get() == nearbyBezier.get()) {
                    found = true;
                    break;
                }
            }
            if (found) {
                /// check that the point is not too close to an existing point
                if (nearbyCP.first) {
                    handleControlPointSelection(nearbyCP);
                } else {
                    insertPointAndDrag(nearbyBezier, nearbyBezierCPIndex, nearbyBezierT);
                }
                didSomething = true;
            }
        }
        break;
    case eRotoToolRemovePoints:
        if (nearbyCP.first) {
            assert(nearbyBezier && nearbyBezier == nearbyCP.first->getBezier());
            if (nearbyCP.first->isFeatherPoint()) {
                pushUndoCommand(new RemovePointUndoCommand(shared_from_this(), nearbyBezier, nearbyCP.second));
            } else {
                pushUndoCommand(new RemovePointUndoCommand(shared_from_this(), nearbyBezier, nearbyCP.first));
            }
            didSomething = true;
        }
        break;
    case eRotoToolRemoveFeatherPoints:
        if (nearbyCP.first) {
            assert(nearbyBezier);
            std::list<RemoveFeatherUndoCommand::RemoveFeatherData> datas;
            RemoveFeatherUndoCommand::RemoveFeatherData data;
            data.curve = nearbyBezier;
            data.newPoints.push_back(nearbyCP.first->isFeatherPoint() ? nearbyCP.first : nearbyCP.second);
            datas.push_back(data);
            pushUndoCommand(new RemoveFeatherUndoCommand(shared_from_this(), datas));
            didSomething = true;
        }
        break;
    case eRotoToolOpenCloseCurve:
        if (nearbyBezier) {
            pushUndoCommand(new OpenCloseUndoCommand(shared_from_this(), nearbyBezier));
            didSomething = true;
        }
        break;
    case eRotoToolSmoothPoints:

        if (nearbyCP.first) {
            std::list<SmoothCuspUndoCommand::SmoothCuspCurveData> datas;
            SmoothCuspUndoCommand::SmoothCuspCurveData data;
            data.curve = nearbyBezier;
            data.newPoints.push_back(nearbyCP);
            datas.push_back(data);
            pushUndoCommand(new SmoothCuspUndoCommand(shared_from_this(), datas, time, false, pixelScale));
            didSomething = true;
        }
        break;
    case eRotoToolCuspPoints:
        if (nearbyCP.first && getCurveContext()->isAutoKeyingEnabled()) {
            std::list<SmoothCuspUndoCommand::SmoothCuspCurveData> datas;
            SmoothCuspUndoCommand::SmoothCuspCurveData data;
            data.curve = nearbyBezier;
            data.newPoints.push_back(nearbyCP);
            datas.push_back(data);
            pushUndoCommand(new SmoothCuspUndoCommand(shared_from_this(), datas, time, true, pixelScale));
            didSomething = true;
        }
        break;
    case eRotoToolDrawBezier:
    case eRotoToolOpenBezier: {
        if (builtBezier && builtBezier->isCurveFinished()) {
            builtBezier.reset();
        }
        if (builtBezier) {
            /// if the user clicked on a control point of the bezier, select the point instead.
            /// if that point is the starting point of the curve, close the curve
            const std::list<BezierCPPtr>& cps = builtBezier->getControlPoints();
            int i = 0;
            for (std::list<BezierCPPtr>::const_iterator it = cps.begin(); it != cps.end(); ++it, ++i) {
                double x, y;
                (*it)->getPositionAtTime(true, time, ViewIdx(0), &x, &y);
                if ((x >= (pos.x() - cpSelectionTolerance)) && (x <= (pos.x() + cpSelectionTolerance)) && (y >= (pos.y() - cpSelectionTolerance)) && (y <= (pos.y() + cpSelectionTolerance))) {
                    if (it == cps.begin()) {
                        BezierPtr closed = builtBezier;
                        OpenCloseUndoCommand* closeCommand = new OpenCloseUndoCommand(shared_from_this(), builtBezier);
                        closeCommand->setGestureKey(undoGesture.key());
                        pushUndoCommand(closeCommand);

                        builtBezier.reset();

                        selectedCps.clear();
                        setCurrentTool(getLastSelectTool());

                        // Dragging on from the click pulls out the first point's handles.
                        BezierCPPtr fp = closed->getFeatherPointAtIndex(0);
                        selectedCps.push_back(std::make_pair(*it, fp));
                        tangentBeingDragged = *it;
                        closingTangentDrag = true;
                        state = eEventStateDraggingRightTangent;
                    } else {
                        BezierCPPtr fp = builtBezier->getFeatherPointAtIndex(i);
                        assert(fp);
                        handleControlPointSelection(std::make_pair(*it, fp));
                    }

                    return true;
                }
            }
        }

        bool isOpenBezier = selectedTool == eRotoToolOpenBezier;
        if ((pen == ePenTypeLMB) && ctrlDown && !shiftDown && !altDown) {
            sketchSamples.clear();
            sketchSamples.push_back(std::make_pair(pos.x(), pos.y()));
            state = eEventStateSketchingBezier;
            didSomething = true;
            break;
        }
        const bool sharpenPrevious = shiftDown && !ctrlDown && !altDown && builtBezier;
        MakeBezierUndoCommand* cmd = new MakeBezierUndoCommand(shared_from_this(), builtBezier, isOpenBezier, true, pos.x(), pos.y(), time,
                                                               false, sharpenPrevious);
        pushUndoCommand(cmd);
        builtBezier = cmd->getCurve();
        assert(builtBezier);
        state = eEventStateBuildingBezierControlPointTangent;
        didSomething = true;
        break;
    }
    case eRotoToolDrawBSpline:

        break;
    case eRotoToolDrawPoint:
        makePointCurve(pos.x(), pos.y(), time);
        evaluateOnPenUp = true;
        didSomething = true;
        break;
    case eRotoToolDrawEllipse: {
        click = pos;
        pushUndoCommand(new MakeEllipseUndoCommand(shared_from_this(), true, false, false, pos.x(), pos.y(), pos.x(), pos.y(), time));
        state = eEventStateBuildingEllipse;
        didSomething = true;
        break;
    }
    case eRotoToolDrawRectangle: {
        click = pos;
        pushUndoCommand(new MakeRectangleUndoCommand(shared_from_this(), true, false, false, pos.x(), pos.y(), pos.x(), pos.y(), time));
        evaluateOnPenUp = true;
        state = eEventStateBuildingRectangle;
        didSomething = true;
        break;
    }
    default:
        didSomething = onPaintToolPenDown(time, pos, pressure, timestamp);
        break;
    } // switch

    return didSomething;
} // penDown

void
RotoCurveInteract::setHoverCursor(CursorEnum cursor)
{
    _hoverCursor = cursor;
    _host->setCurrentCursor(cursor);
}

bool
RotoCurveInteract::onOverlayPenMotion(double time,
                                      const QPointF& pos,
                                      double pressure,
                                      double timestamp)
{
    if (objectSelect && (selectedTool == eRotoToolObjectSelect)) {
        return objectSelect->penMotion(pos);
    }

    std::pair<double, double> pixelScale;

    pixelScale = getPixelScale();

    RotoCurveContextPtr context = getCurveContext();
    assert(context);
    if (!context) {
        return false;
    }
    bool didSomething = false; // Set if an actual action was performed based on mouse motion.
    bool redraw = false; // Set if we just need a redraw (e.g., hover state changed).
    HoverStateEnum lastHoverState = hoverState;
    /// Set the cursor to the appropriate case
    bool cursorSet = setPaintToolCursor(&redraw);
    double cpTol = kControlPointSelectionTolerance * pixelScale.first;

    if (!cursorSet && showCpsBbox && (state != eEventStateDraggingControlPoint) && (state != eEventStateDraggingSelectedControlPoints)
        && (state != eEventStateDraggingLeftTangent) && (state != eEventStateDraggingRightTangent)) {
        double bboxTol = cpTol;
        HoverStateEnum newState = hoverState;
        if (isNearbyBBoxBtmLeft(pos, bboxTol, pixelScale)) {
            newState = eHoverStateBboxBtmLeft;
        } else if (isNearbyBBoxBtmRight(pos, bboxTol, pixelScale)) {
            newState = eHoverStateBboxBtmRight;
        } else if (isNearbyBBoxTopRight(pos, bboxTol, pixelScale)) {
            newState = eHoverStateBboxTopRight;
        } else if (isNearbyBBoxTopLeft(pos, bboxTol, pixelScale)) {
            newState = eHoverStateBboxTopLeft;
        } else if (isNearbyBBoxMidTop(pos, bboxTol, pixelScale)) {
            newState = eHoverStateBboxMidTop;
        } else if (isNearbyBBoxMidRight(pos, bboxTol, pixelScale)) {
            newState = eHoverStateBboxMidRight;
        } else if (isNearbyBBoxMidBtm(pos, bboxTol, pixelScale)) {
            newState = eHoverStateBboxMidBtm;
        } else if (isNearbyBBoxMidLeft(pos, bboxTol, pixelScale)) {
            newState = eHoverStateBboxMidLeft;
        } else if (lastHoverState != eHoverStateNothing) {
            newState = eHoverStateNothing;
        }
        if (hoverState != newState) {
            redraw = true;
            hoverState = newState;
        }
    }
    const bool featherVisible = isFeatherVisible();

    if ((state == eEventStateNone) && (hoverState == eHoverStateNothing)) {
        // Nothing below edits a shape or its transform, so each shape is looked up once for all
        // the hit tests.
        OverlayHitLookups lookups;
        if ((state != eEventStateDraggingControlPoint) && (state != eEventStateDraggingSelectedControlPoints)) {
            for (SelectedItems::const_iterator it = selectedItems.begin(); it != selectedItems.end(); ++it) {
                int index = -1;
                Bezier* isBezier = dynamic_cast<Bezier*>(it->get());
                if (isBezier) {
                    std::pair<BezierCPPtr, BezierCPPtr> nb = isBezier->isNearbyControlPoint(pos.x(), pos.y(), cpTol, Bezier::eControlPointSelectionPrefWhateverFirst, &index, &lookups);
                    if ((index != -1) && ((!nb.first->isFeatherPoint() && !featherVisible) || featherVisible)) {
                        setHoverCursor(eCursorCross);
                        cursorSet = true;
                        break;
                    }
                }
            }
        }
        if (!cursorSet && (state != eEventStateDraggingLeftTangent) && (state != eEventStateDraggingRightTangent)) {
            /// find a nearby tangent
            // A hit only sets the cursor, so the points can be visited shape by shape. Every
            // point is listed under the shape of its first, the one tested; one listed under
            // another shape as well is tested there too, to the same result.
            const CurvesOverlaySelection& selection = getCurvesOverlaySelection();
            for (std::unordered_map<const Bezier*, std::vector<const SelectedCP*>>::const_iterator shape = selection.cps.begin(); !cursorSet && (shape != selection.cps.end()); ++shape) {
                Transform::Matrix3x3 transform;
                RectD handles;
                if (shape->first->getCachedOverlayHandleBBox(time, &transform, &handles, &lookups) && Bezier::overlayBBoxMisses(handles, pos.x(), pos.y(), cpTol)) {
                    continue;
                }
                for (std::vector<const SelectedCP*>::const_iterator it = shape->second.begin(); it != shape->second.end(); ++it) {
                    ++_hoverTangentTests;
                    if ((*it)->first->isNearbyTangent(true, time, ViewIdx(0), pos.x(), pos.y(), cpTol) != -1) {
                        setHoverCursor(eCursorCross);
                        cursorSet = true;
                        break;
                    }
                }
            }
        }
        if (!cursorSet && (state != eEventStateDraggingControlPoint) && (state != eEventStateDraggingSelectedControlPoints) && (state != eEventStateDraggingLeftTangent) && (state != eEventStateDraggingRightTangent)) {
            double bezierSelectionTolerance = kBezierSelectionTolerance * pixelScale.first;
            double nearbyBezierT;
            int nearbyBezierCPIndex;
            bool isFeather;
            BezierPtr nearbyBezier = nearbyShownBezier(pos, bezierSelectionTolerance, &nearbyBezierCPIndex, &nearbyBezierT, &isFeather, &lookups);
            if (isFeather && !featherVisible) {
                nearbyBezier.reset();
            }
            if (nearbyBezier) {
                setHoverCursor(eCursorPointingHand);
                cursorSet = true;
            }
        }

        bool clickAnywhere = isBboxClickAnywhereEnabled();

        if (!cursorSet && (selectedCps.size() > 1)) {
            if ((clickAnywhere && isWithinSelectedCpsBBox(pos)) || (!clickAnywhere && isNearbySelectedCpsCrossHair(pos))) {
                setHoverCursor(eCursorSizeAll);
                cursorSet = true;
            }
        }

        SelectedCP nearbyFeatherBar;
        if (!cursorSet && featherVisible) {
            nearbyFeatherBar = isNearbyFeatherBar(time, pixelScale, pos, &lookups);
            if (nearbyFeatherBar.first && nearbyFeatherBar.second) {
                featherBarBeingHovered = nearbyFeatherBar;
                redraw = true;
            }
        }
        if (!nearbyFeatherBar.first || !nearbyFeatherBar.second) {
            if (featherBarBeingHovered.first || featherBarBeingHovered.second) {
                featherBarBeingHovered.first.reset();
                featherBarBeingHovered.second.reset();
                redraw = true;
            }
        }

        if ((state != eEventStateNone) || featherBarBeingHovered.first || (lastHoverState != hoverState)) {
            redraw = true;
        }
        if (!cursorSet) {
            setHoverCursor(eCursorDefault);
        }
    }

    double dx = pos.x() - lastMousePos.x();
    double dy = pos.y() - lastMousePos.y();
    TangentDragModeEnum tangentDragMode = eTangentDragModeAligned;
    if (shiftDown && !ctrlDown && !altDown) {
        tangentDragMode = eTangentDragModeTogether;
    } else if (closingTangentDrag && !ctrlDown) {
        // As when drawing a point: the handles grow mirrored from the closing click.
        tangentDragMode = eTangentDragModeMirrored;
    }
    if (refusesDrivenMove(getPointsDragMoves())) {
        state = eEventStateNone;

        return true;
    }
    switch (state) {
    case eEventStateDraggingSelectedControlPoints: {
        if (std::shared_ptr<MoveControlPointsUndoCommand> open = getOpenDragCommand<MoveControlPointsUndoCommand>(time)) {
            open->addDelta(dx, dy);
        } else if (bezierBeingDragged) {
            SelectedCPs cps;
            const std::list<BezierCPPtr>& c = bezierBeingDragged->getControlPoints();
            const std::list<BezierCPPtr>& f = bezierBeingDragged->getFeatherPoints();
            assert(c.size() == f.size() || !bezierBeingDragged->useFeatherPoints());
            bool useFeather = bezierBeingDragged->useFeatherPoints();
            std::list<BezierCPPtr>::const_iterator itFp = f.begin();
            for (std::list<BezierCPPtr>::const_iterator itCp = c.begin(); itCp != c.end(); ++itCp) {
                if (useFeather) {
                    cps.push_back(std::make_pair(*itCp, *itFp));
                    ++itFp;
                } else {
                    cps.push_back(std::make_pair(*itCp, BezierCPPtr()));
                }
            }
            pushDragCommand(std::make_shared<MoveControlPointsUndoCommand>(shared_from_this(), cps, dx, dy, time));
        } else {
            pushDragCommand(std::make_shared<MoveControlPointsUndoCommand>(shared_from_this(), selectedCps.list(), dx, dy, time));
        }
        if (cpsPivotSet && (cpsPivotSelection == selectedCps.list())) {
            cpsPivot += QPointF(dx, dy);
        }
        evaluateOnPenUp = true;
        computeSelectedCpsBBOX();
        didSomething = true;
        break;
    }
    case eEventStateDraggingCpsPivot: {
        cpsPivot = getSelectedCpsPivot() + QPointF(dx, dy);
        cpsPivotSet = true;
        cpsPivotSelection = selectedCps.list();
        redraw = true;
        didSomething = true;
        break;
    }
    case eEventStateSketchingBezier: {
        // Samples closer than this on screen add points without adding shape.
        const double spacing = 12. * pixelScale.first;
        const std::pair<double, double>& lastSample = sketchSamples.back();
        double sx = pos.x() - lastSample.first;
        double sy = pos.y() - lastSample.second;
        if ((sx * sx + sy * sy) >= (spacing * spacing)) {
            sketchSamples.push_back(std::make_pair(pos.x(), pos.y()));
        }
        redraw = true;
        didSomething = true;
        break;
    }
    case eEventStateDraggingControlPoint: {
        assert(cpBeingDragged.first);
        if (std::shared_ptr<MoveControlPointsUndoCommand> open = getOpenDragCommand<MoveControlPointsUndoCommand>(time)) {
            open->addDelta(dx, dy);
        } else {
            std::list<SelectedCP> toDrag;
            toDrag.push_back(cpBeingDragged);
            std::shared_ptr<MoveControlPointsUndoCommand> move = std::make_shared<MoveControlPointsUndoCommand>(shared_from_this(), toDrag, dx, dy, time);
            if (smoothingInsertedPoint) {
                move->setSmoothsMovedPoints(pixelScale);
            }
            pushDragCommand(move);
        }
        evaluateOnPenUp = true;
        computeSelectedCpsBBOX();
        didSomething = true;
    }; break;
    case eEventStateBuildingBezierControlPointTangent: {
        assert(builtBezier);
        bool isOpenBezier = selectedTool == eRotoToolOpenBezier;
        pushUndoCommand(new MakeBezierUndoCommand(shared_from_this(), builtBezier, isOpenBezier, false, dx, dy, time,
                                                  ctrlDown && !shiftDown && !altDown));
        didSomething = true;
        break;
    }
    case eEventStateBuildingEllipse: {
        bool fromCenter = (ctrlDown > 0) && (shiftDown > 0);
        bool constrained = (shiftDown > 0) && !ctrlDown;
        pushUndoCommand(new MakeEllipseUndoCommand(shared_from_this(), false, fromCenter, constrained, click.x(), click.y(), pos.x(), pos.y(), time));

        didSomething = true;
        evaluateOnPenUp = true;
        break;
    }
    case eEventStateBuildingRectangle: {
        bool fromCenter = (ctrlDown > 0) && (shiftDown > 0);
        bool constrained = (shiftDown > 0) && !ctrlDown;
        pushUndoCommand(new MakeRectangleUndoCommand(shared_from_this(), false, fromCenter, constrained, click.x(), click.y(), pos.x(), pos.y(), time));
        didSomething = true;
        evaluateOnPenUp = true;
        break;
    }
    case eEventStateDraggingLeftTangent: {
        assert(tangentBeingDragged);
        if (std::shared_ptr<MoveTangentUndoCommand> open = getOpenDragCommand<MoveTangentUndoCommand>(time)) {
            open->addDelta(dx, dy, ctrlDown && !shiftDown && !altDown, tangentDragMode);
        } else {
            pushDragCommand(std::make_shared<MoveTangentUndoCommand>(shared_from_this(), dx, dy, time, tangentBeingDragged, true,
                                                                     ctrlDown && !shiftDown && !altDown, tangentDragMode));
        }
        evaluateOnPenUp = true;
        didSomething = true;
        break;
    }
    case eEventStateDraggingRightTangent: {
        assert(tangentBeingDragged);
        if (std::shared_ptr<MoveTangentUndoCommand> open = getOpenDragCommand<MoveTangentUndoCommand>(time)) {
            open->addDelta(dx, dy, ctrlDown && !shiftDown && !altDown, tangentDragMode);
        } else {
            pushDragCommand(std::make_shared<MoveTangentUndoCommand>(shared_from_this(), dx, dy, time, tangentBeingDragged, false,
                                                                     ctrlDown && !shiftDown && !altDown, tangentDragMode));
        }
        evaluateOnPenUp = true;
        didSomething = true;
        break;
    }
    case eEventStateDraggingFeatherBar: {
        if (std::shared_ptr<MoveFeatherBarUndoCommand> open = getOpenDragCommand<MoveFeatherBarUndoCommand>(time)) {
            open->addDelta(dx, dy, featherBarKeepsTangents || (altDown != 0));
        } else {
            pushDragCommand(std::make_shared<MoveFeatherBarUndoCommand>(shared_from_this(), dx, dy, featherBarBeingDragged, selectedCps.list(), time,
                                                                        featherBarKeepsTangents || (altDown != 0)));
        }
        evaluateOnPenUp = true;
        didSomething = true;
        break;
    }
    case eEventStateDraggingBBoxTopLeft:
    case eEventStateDraggingBBoxTopRight:
    case eEventStateDraggingBBoxBtmRight:
    case eEventStateDraggingBBoxBtmLeft: {
        QPointF center = getSelectedCpsBBOXCenter();
        double rot = 0;
        double sx = 1., sy = 1.;

        if (transformMode == eSelectedCpsTransformModeRotateAndSkew) {
            double angle = std::atan2(pos.y() - center.y(), pos.x() - center.x());
            double prevAngle = std::atan2(lastMousePos.y() - center.y(), lastMousePos.x() - center.x());
            rot = angle - prevAngle;
        } else {
            // the scale ratio is the ratio of distances to the center
            double prevDist = (lastMousePos.x() - center.x()) * (lastMousePos.x() - center.x()) + (lastMousePos.y() - center.y()) * (lastMousePos.y() - center.y());
            if (prevDist != 0) {
                double dist = (pos.x() - center.x()) * (pos.x() - center.x()) + (pos.y() - center.y()) * (pos.y() - center.y());
                double ratio = std::sqrt(dist / prevDist);
                sx *= ratio;
                sy *= ratio;
            }
        }

        double tx = 0., ty = 0.;
        double skewX = 0., skewY = 0.;
        if (std::shared_ptr<TransformUndoCommand> open = getOpenDragCommand<TransformUndoCommand>(time)) {
            open->addTransform(center.x(), center.y(), rot, skewX, skewY, tx, ty, sx, sy);
        } else {
            pushDragCommand(std::make_shared<TransformUndoCommand>(shared_from_this(), center.x(), center.y(), rot, skewX, skewY, tx, ty, sx, sy, time));
        }
        evaluateOnPenUp = true;
        didSomething = true;
        break;
    }
    case eEventStateDraggingBBoxMidTop:
    case eEventStateDraggingBBoxMidBtm:
    case eEventStateDraggingBBoxMidLeft:
    case eEventStateDraggingBBoxMidRight: {
        QPointF center = getSelectedCpsBBOXCenter();
        double rot = 0;
        double sx = 1., sy = 1.;
        double skewX = 0., skewY = 0.;
        double tx = 0., ty = 0.;
        TransformUndoCommand::TransformPointsSelectionEnum type = TransformUndoCommand::eTransformAllPoints;
        if (!shiftDown) {
            type = TransformUndoCommand::eTransformAllPoints;
        } else {
            if (state == eEventStateDraggingBBoxMidTop) {
                type = TransformUndoCommand::eTransformMidTop;
            } else if (state == eEventStateDraggingBBoxMidBtm) {
                type = TransformUndoCommand::eTransformMidBottom;
            } else if (state == eEventStateDraggingBBoxMidLeft) {
                type = TransformUndoCommand::eTransformMidLeft;
            } else if (state == eEventStateDraggingBBoxMidRight) {
                type = TransformUndoCommand::eTransformMidRight;
            }
        }

        const QRectF& bbox = selectedCpsBbox;

        switch (type) {
        case TransformUndoCommand::eTransformMidBottom:
            center.rx() = bbox.center().x();
            center.ry() = bbox.top();
            break;
        case TransformUndoCommand::eTransformMidTop:
            center.rx() = bbox.center().x();
            center.ry() = bbox.bottom();
            break;
        case TransformUndoCommand::eTransformMidRight:
            center.rx() = bbox.left();
            center.ry() = bbox.center().y();
            break;
        case TransformUndoCommand::eTransformMidLeft:
            center.rx() = bbox.right();
            center.ry() = bbox.center().y();
            break;
        default:
            break;
        }

        bool processX = state == eEventStateDraggingBBoxMidRight || state == eEventStateDraggingBBoxMidLeft;

        if (transformMode == eSelectedCpsTransformModeRotateAndSkew) {
            if (!processX) {
                const double addSkew = (pos.x() - lastMousePos.x()) / (pos.y() - center.y());
                skewX += addSkew;
            } else {
                const double addSkew = (pos.y() - lastMousePos.y()) / (pos.x() - center.x());
                skewY += addSkew;
            }
        } else {
            // the scale ratio is the ratio of distances to the center
            double prevDist = (lastMousePos.x() - center.x()) * (lastMousePos.x() - center.x()) + (lastMousePos.y() - center.y()) * (lastMousePos.y() - center.y());
            if (prevDist != 0) {
                double dist = (pos.x() - center.x()) * (pos.x() - center.x()) + (pos.y() - center.y()) * (pos.y() - center.y());
                double ratio = std::sqrt(dist / prevDist);
                if (processX) {
                    sx *= ratio;
                } else {
                    sy *= ratio;
                }
            }
        }

        if (std::shared_ptr<TransformUndoCommand> open = getOpenDragCommand<TransformUndoCommand>(time)) {
            open->addTransform(center.x(), center.y(), rot, skewX, skewY, tx, ty, sx, sy);
        } else {
            pushDragCommand(std::make_shared<TransformUndoCommand>(shared_from_this(), center.x(), center.y(), rot, skewX, skewY, tx, ty, sx, sy, time));
        }
        evaluateOnPenUp = true;
        didSomething = true;
        break;
    }
    case eEventStateNone:
        break;
    default:
        if (onPaintStatePenMotion(pos, pressure, timestamp, dx, dy)) {
            didSomething = true;
        }
        break;
    } // switch
    lastMousePos = pos;

    if (didSomething && isLiveRenderedDragState(state)) {
        requestDragRender();
    }

    if (redraw) {
        redrawOverlays();
    }

    return didSomething;
} // onOverlayPenMotion

bool
RotoCurveInteract::onOverlayPenUp()
{
    if ((state == eEventStateSketchingBezier) && !sketchSamples.empty()) {
        // Pushed before the gesture closes so the sketch undoes in one step.
        const std::pair<double, double>& lastSample = sketchSamples.back();
        if ((lastSample.first != lastMousePos.x()) || (lastSample.second != lastMousePos.y())) {
            sketchSamples.push_back(std::make_pair(lastMousePos.x(), lastMousePos.y()));
        }
        std::pair<double, double> pixelScale;
        _host->getCurrentViewportForOverlays()->getPixelScale(pixelScale.first, pixelScale.second);
        SketchBezierUndoCommand* cmd = new SketchBezierUndoCommand(shared_from_this(), builtBezier, selectedTool == eRotoToolOpenBezier,
                                                                   sketchSamples, _host->getCurrentTime(), pixelScale);
        pushUndoCommand(cmd);
        builtBezier = cmd->getCurve();
        evaluateOnPenUp = true;
    }
    sketchSamples.clear();
    closingTangentDrag = false;
    // A claimed Alt press that another overlay took first must not make the next press an Alt one.
    altPressClaimed = false;

    closeDragGesture();

    if (objectSelect && (selectedTool == eRotoToolObjectSelect)) {
        return objectSelect->penUp();
    }

    RotoCurveContextPtr context = getCurveContext();

    assert(context);
    if (!context) {
        return false;
    }

    if (evaluateOnPenUp) {
        context->evaluateChange();
        _host->getApp()->triggerAutoSave();

        // sync other viewers linked to this roto
        redrawOverlays();
        evaluateOnPenUp = false;
    }

    bool ret = false;
    tangentBeingDragged.reset();
    bezierBeingDragged.reset();
    cpBeingDragged.first.reset();
    cpBeingDragged.second.reset();
    featherBarBeingDragged.first.reset();
    featherBarBeingDragged.second.reset();

    if ((state == eEventStateDraggingBBoxMidLeft) || (state == eEventStateDraggingBBoxMidLeft) || (state == eEventStateDraggingBBoxMidTop) || (state == eEventStateDraggingBBoxMidBtm) || (state == eEventStateDraggingBBoxTopLeft) || (state == eEventStateDraggingBBoxTopRight) || (state == eEventStateDraggingBBoxBtmRight) || (state == eEventStateDraggingBBoxBtmLeft)) {
        computeSelectedCpsBBOX();
    }

    if (onPaintStatePenUp()) {
        ret = true;
    }

    state = eEventStateNone;

    if ((selectedTool == eRotoToolDrawEllipse) || (selectedTool == eRotoToolDrawRectangle)) {
        selectedCps.clear();
        builtBezier.reset();
        setCurrentTool(selectAllAction.lock());
        ret = true;
    }

    if (onPenUpFinished()) {
        ret = true;
    }

    return ret;
} // onOverlayPenUp

bool
RotoCurveInteract::onOverlayKeyDown(Key key)
{
    bool didSomething = false;

    if ((key == Key_Shift_L) || (key == Key_Shift_R)) {
        ++shiftDown;
    } else if ((key == Key_Control_L) || (key == Key_Control_R)) {
        ++ctrlDown;
    } else if ((key == Key_Alt_L) || (key == Key_Alt_R)) {
        ++altDown;
    }

    // The point stays where the last motion put it; undo removes it.
    if ((key == Key_Escape) && abandonInsertedPointDrag()) {
        return true;
    }

    if (objectSelect && (selectedTool == eRotoToolObjectSelect)) {
        if (key == Key_Escape) {
            return objectSelect->clearPrompts();
        } else if ((key == Key_BackSpace) || (key == Key_Delete)) {
            return objectSelect->removeLastPrompt();
        } else if ((key == Key_Return) || (key == Key_KP_Enter)) {
            return objectSelect->commit();
        }
    }

    if (ctrlDown && !shiftDown && !altDown) {
        if (!iSelectingwithCtrlA && showCpsBbox && ((key == Key_Control_L) || (key == Key_Control_R))) {
            transformMode = transformMode == eSelectedCpsTransformModeTranslateAndScale ? eSelectedCpsTransformModeRotateAndSkew : eSelectedCpsTransformModeTranslateAndScale;
            ctrlSwitchedMode = true;
            didSomething = true;
        }
    }

    if ((key == Key_Escape) && ((selectedTool == eRotoToolDrawBezier) || (selectedTool == eRotoToolOpenBezier))) {
        if (builtBezier && !builtBezier->isCurveFinished()) {
            pushUndoCommand(new OpenCloseUndoCommand(shared_from_this(), builtBezier));

            builtBezier.reset();
            selectedCps.clear();
            getCurveContext()->evaluateChange();
        }
        setCurrentTool(getLastSelectTool());
        didSomething = true;
    } else if ((key == Key_Escape) && (state == eEventStateNone) && (selectedToolRole.lock() != selectToolGroup.lock())) {
        setCurrentTool(getLastSelectTool());
        didSomething = true;
    }

    return didSomething;
} // onOverlayKeyDown

bool
RotoCurveInteract::onOverlayKeyUp(Key key)
{
    bool didSomething = false;

    if ((key == Key_Shift_L) || (key == Key_Shift_R)) {
        if (shiftDown) {
            --shiftDown;
        }
    } else if ((key == Key_Control_L) || (key == Key_Control_R)) {
        if (ctrlDown) {
            --ctrlDown;
        }
    } else if ((key == Key_Alt_L) || (key == Key_Alt_R)) {
        if (altDown) {
            --altDown;
        }
    }

    if (!ctrlDown) {
        if (ctrlSwitchedMode && ((key == Key_Control_L) || (key == Key_Control_R))) {
            ctrlSwitchedMode = false;
            if (showCpsBbox) {
                transformMode = (transformMode == eSelectedCpsTransformModeTranslateAndScale ? eSelectedCpsTransformModeRotateAndSkew : eSelectedCpsTransformModeTranslateAndScale);
                didSomething = true;
            }
        }
    }

    if (((key == Key_Control_L) || (key == Key_Control_R)) && iSelectingwithCtrlA) {
        iSelectingwithCtrlA = false;
    }

    if (evaluateOnKeyUp) {
        getCurveContext()->evaluateChange();
        _host->getApp()->triggerAutoSave();
        redrawOverlays();
        evaluateOnKeyUp = false;
    }

    return didSomething;
} // onOverlayKeyUp

bool
RotoCurveInteract::onOverlayFocusLost()
{
    shiftDown = 0;
    ctrlDown = 0;
    altDown = 0;
    ctrlSwitchedMode = false;
    abandonInsertedPointDrag();

    return true;
} // onOverlayFocusLost

NATRON_NAMESPACE_EXIT
