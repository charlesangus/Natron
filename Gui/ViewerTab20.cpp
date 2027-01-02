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

#include "ViewerTab.h"
#include "ViewerTabPrivate.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include "Global/GLIncludes.h" //!<must be included before QGlWidget because of gl.h and glew.h

#include <QDebug>

GCC_DIAG_UNUSED_PRIVATE_FIELD_OFF
// /opt/local/include/QtGui/qmime.h:119:10: warning: private field 'type' is not used [-Wunused-private-field]
#include <QKeyEvent>
GCC_DIAG_UNUSED_PRIVATE_FIELD_ON

#include "Engine/Bezier.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOverlayPrepare.h"
#include "Engine/OfxEffectInstance.h"
#include "Engine/OverlayDrawProbe.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/Transform.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

#include "Gui/Gui.h"
#include "Gui/GuiApplicationManager.h" // isKeybind
#include "Gui/GuiAppInstance.h"
#include "Gui/NodeGui.h"
#include "Gui/QtEnumConvert.h"
#include "Gui/SpinBox.h"
#include "Gui/TimeLineGui.h"
#include "Gui/ViewerGL.h"


NATRON_NAMESPACE_ENTER

namespace {

// The gesture's undo step ends on every way out of a release, early returns included, and after
// the owner's own release handler has made its last edits.
class OverlayEditStepCloser {
public:
    OverlayEditStepCloser() = default;
    OverlayEditStepCloser(const OverlayEditStepCloser&) = delete;
    OverlayEditStepCloser& operator=(const OverlayEditStepCloser&) = delete;

    ~OverlayEditStepCloser()
    {
        EffectInstance::closeOverlayEditStep();
    }
};

} // anonymous namespace

struct HeldOverlayTimeScope::Scope {
    Scope(EffectInstance* effect,
          double time,
          ViewIdx view)
        : scope(effect, time, view)
    {
    }

    EffectInstance::ActionTimeViewScope scope;
};

HeldOverlayTimeScope::HeldOverlayTimeScope(EffectInstance* effect,
                                           bool held,
                                           double time,
                                           ViewIdx view)
{
    if (held) {
        _scope.reset(new Scope(effect, time, view));
    }
}

HeldOverlayTimeScope::~HeldOverlayTimeScope() = default;

// OpenGL is column-major for matrixes
static void
transformToOpenGLMatrix(const Transform::Matrix3x3& mat,
                        GLdouble* oglMat)
{
    oglMat[0] = mat.a; oglMat[4] = mat.b; oglMat[8]  = 0; oglMat[12] = mat.c;
    oglMat[1] = mat.d; oglMat[5] = mat.e; oglMat[9]  = 0; oglMat[13] = mat.f;
    oglMat[2] = 0;     oglMat[6] = 0;     oglMat[10] = 1; oglMat[14] = 0;
    oglMat[3] = mat.g; oglMat[7] = mat.h; oglMat[11] = 0; oglMat[15] = mat.i;
}

namespace {
class OverlayPlacementScope {
public:
    OverlayPlacementScope(ViewerGL* viewer,
                          const GLdouble* matrix)
        : _viewer(viewer)
    {
        _viewer->setOverlayPlacementMatrix(matrix);
    }

    ~OverlayPlacementScope()
    {
        _viewer->clearOverlayPlacementMatrix();
    }

private:
    ViewerGL* _viewer;
};
} // anon namespace

void
ViewerTab::drawOverlays(double time,
                        const RenderScale & renderScale) const
{
    NodePtr rotoPaintNode;
    RotoStrokeItemPtr curStroke;
    bool isDrawing;

    getGui()->getApp()->getActiveRotoDrawingStroke(&rotoPaintNode, &curStroke, &isDrawing);

    if ( !getGui() ||
         !getGui()->getApp() ||
         !_imp->viewer ||
         getGui()->getApp()->isClosing() ||
         isFileDialogViewer() ||
         (getGui()->isGUIFrozen() && !isDrawing) ) {
        return;
    }

    if ( getGui()->getApp()->isShowingDialog() ) {
        /*
           We may enter a situation where a plug-in called EffectInstance::message to show a dialog
           and would block the main thread until the user would click OK but Qt would request a paintGL() on the viewer
           because of focus changes. This would end-up in the interact draw action being called whilst the message() function
           did not yet return and may in some plug-ins cause deadlocks (happens in all Genarts Sapphire plug-ins).
         */
        return;
    }

    ViewIdx view = getCurrentView();
    NodesList nodes;
    getGui()->getNodesEntitledForOverlays(nodes);

    ///Draw overlays in reverse order of appearance so that the first (top) panel is drawn on top of everything else
    for (NodesList::reverse_iterator it = nodes.rbegin(); it != nodes.rend(); ++it) {
        NodeGuiPtr nodeUi = std::dynamic_pointer_cast<NodeGui>((*it)->getNodeGui());
        if (!nodeUi) {
            continue;
        }
        const OverlayPathResult placement = _imp->resolveOverlay(time, view, *it);
        if (OverlayDrawProbe* drawProbe = OverlayDrawProbe::instance()) {
            OverlayDrawProbe::OverlayRecord record;
            record.node = (*it)->getScriptName_mt_safe();
            switch (placement.relation) {
            case OverlayPathRelation::eDownstream:
                record.relation = "downstream";
                break;
            case OverlayPathRelation::eUpstream:
                record.relation = "upstream";
                break;
            case OverlayPathRelation::eSibling:
                record.relation = "sibling";
                break;
            case OverlayPathRelation::eUnrelated:
                record.relation = "unrelated";
                break;
            }
            record.visible = placement.visible;
            record.path = !placement.visible ? "failed" : (placement.chain.empty() ? "matrix" : "chain");
            record.legs = (int)placement.chain.legs().size();
            for (const OverlayPointMap::Leg& leg : placement.chain.legs()) {
                if (!leg.effect.lock()) {
                    ++record.legsGone;
                }
            }
            drawProbe->noteOverlay(record);
        }
        if (!placement.visible) {
            continue;
        }
        // A retimed overlay is drawn dimmed: it shows another frame of its node, which cannot be
        // edited from here. A held one is the frame the render reads, so it stays editable.
        nodeUi->setOverlayLocked((placement.time != time) && !placement.held);

        EffectInstancePtr effect = (*it)->getEffectInstance();
        assert(effect);
        const bool hidden = _imp->isOverlayHiddenByViewerSlot(*it);
        const auto drawEffect = [&]() {
            if (!hidden) {
                effect->setCurrentViewportForOverlays_public(_imp->viewer);
                effect->setDrawingPassiveOverlay(_imp->hasInactiveNodeViewerContext(*it));
                HeldOverlayTimeScope heldTime(effect.get(), placement.held, placement.time, view);
                effect->drawOverlay_public(placement.time, renderScale, view);
                effect->setDrawingPassiveOverlay(false);
            }
        };

        if (placement.surface) {
            // The 3D view draws overlays on the surfaces themselves; raw GL cannot be put on them.
            const bool rawGL = effect->hasOverlay() && !effect->hasOverlayDrawList() && std::dynamic_pointer_cast<OfxEffectInstance>(effect);
            if (placement.surface->render.expired() || hidden || rawGL) {
                continue;
            }
            for (const EffectInstanceWPtr& weak : { placement.surface->consumer, placement.surface->render }) {
                EffectInstancePtr legEffect = weak.lock();
                NodePtr legNode = legEffect ? legEffect->getNode() : NodePtr();
                if (legNode) {
                    QObject::connect(legNode.get(), SIGNAL(overlayMapChanged()), _imp->viewer, SLOT(onOverlayMapChanged()), Qt::UniqueConnection);
                }
            }
            _imp->viewer->setOverlaySurfaceMapping(_imp->surfacePathOf(*it, *placement.surface, view), it->get());
            drawEffect();
            _imp->viewer->clearOverlayMapping();
            continue;
        }

        // An OFX overlay draws with raw GL, so no point of it can be mapped: it is drawn into a
        // texture that is bent through the chain.
        if (!placement.chain.empty() && effect->hasOverlay() && !effect->hasOverlayDrawList() && std::dynamic_pointer_cast<OfxEffectInstance>(effect)) {
            if (!hidden) {
                _imp->viewer->drawOverlayThroughTexture(placement.chain, time, view, placement.matrix, *it, drawEffect);
            }
            continue;
        }

        // Draw lists go through the whole chain with the modelview as it is now; the matrix legs
        // still apply below to overlays that draw with raw GL.
        const bool mapped = !placement.chain.empty();
        if (mapped) {
            _imp->viewer->setOverlayMapping(placement.chain, time, view, it->get());
        }
        const bool transformed = !placement.matrix.isIdentity();
        GLfloat oldMat[16];
        GLdouble oglMat[16];
        std::unique_ptr<OverlayPlacementScope> placementScope;
        if (transformed) {
            transformToOpenGLMatrix(placement.matrix, oglMat);
            glMatrixMode(GL_MODELVIEW);
            glGetFloatv(GL_MODELVIEW_MATRIX, oldMat);
            glMultMatrixd(oglMat);
            // A mapped draw list is drawn under the modelview from before this multiply, so the
            // matrix does not scale it; the chain's mappers size their own sampling.
            if (!mapped) {
                placementScope.reset(new OverlayPlacementScope(_imp->viewer, oglMat));
            }
        }

        drawEffect();
        placementScope.reset();

        if (transformed) {
            glMatrixMode(GL_MODELVIEW);
            glLoadMatrixf(oldMat);
        }
        if (mapped) {
            _imp->viewer->clearOverlayMapping();
        }
    }
} // ViewerTab::drawOverlays

namespace {
// An event's override of the viewer's pixel scale ends with the event, before any paint reads it.
class PixelScaleOverrideScope {
public:
    explicit PixelScaleOverrideScope(ViewerGL* viewer)
        : _viewer(viewer)
    {
    }

    ~PixelScaleOverrideScope()
    {
        if (_viewer) {
            _viewer->clearPixelScaleOverride();
        }
    }

private:
    ViewerGL* _viewer;
};
} // anon namespace

bool
ViewerTab::overlayTimeAndPosition(const NodePtr& node,
                                  const QPointF& pos,
                                  double* time,
                                  bool* held,
                                  QPointF* transformPos,
                                  bool keepBehind,
                                  bool* pending)
{
    if (pending) {
        *pending = false;
    }
    _imp->penPlacedBy = OverlayPressPath::Direct;
    const double viewerTime = getGui()->getApp()->getTimeLine()->currentFrame();
    const OverlayPathResult placement = _imp->resolveOverlay(viewerTime, getCurrentView(), node);

    /*
     * A retimed overlay takes no edits: they would key its node at a frame other than the one shown,
     * possibly a fractional one. Its dimmed colour says so. A held overlay takes them at the held
     * frame, the one the render reads.
     */
    _imp->viewer->clearPixelScaleOverride();
    if (!placement.visible || ((placement.time != viewerTime) && !placement.held)) {
        return false;
    }
    double x = 0., y = 0.;
    if (placement.surface) {
        QPointF mapped;
        if (placement.surface->render.expired() || !_imp->mapPenThroughSurface(node, placement, viewerTime, getCurrentView(), pos, &mapped, pending)) {
            return false;
        }
        x = mapped.x();
        y = mapped.y();
    } else if (!placement.chain.empty()) {
        QPointF mapped;
        if (!_imp->mapPenThroughChain(node, placement, viewerTime, getCurrentView(), pos, &mapped, pending)) {
            return false;
        }
        x = mapped.x();
        y = mapped.y();
    } else if (!mapToOverlaySpace(placement, pos.x(), pos.y(), keepBehind, &x, &y)) {
        return false;
    }
    *time = placement.time;
    *held = placement.held;
    transformPos->rx() = x;
    transformPos->ry() = y;

    return true;
}

bool
ViewerTab::overlayTime(const NodePtr& node,
                       bool editable,
                       double* time,
                       bool* held)
{
    const double viewerTime = getGui()->getApp()->getTimeLine()->currentFrame();
    const OverlayPathResult placement = _imp->resolveOverlay(viewerTime, getCurrentView(), node);

    _imp->viewer->clearPixelScaleOverride();
    if (!placement.visible || (editable && (placement.time != viewerTime) && !placement.held)) {
        return false;
    }
    if (!placement.chain.empty() || placement.surface) {
        // A key acts where the pen last was, so it gets the pixel scale the pen had there.
        const ViewerTabPrivate::PenInverse* pen = _imp->penInverseOf(node);
        if (pen && pen->valid && pen->hasPixelScale && (pen->time == viewerTime) && (pen->view == (int)getCurrentView())) {
            _imp->viewer->setPixelScaleOverride(pen->pixelScaleX, pen->pixelScaleY);
        }
    }
    *time = placement.time;
    *held = placement.held;

    return true;
}

bool
ViewerTab::heldOverlayTimeOf(const NodePtr& node,
                             double* time)
{
    if (!node) {
        return false;
    }
    const double viewerTime = getGui()->getApp()->getTimeLine()->currentFrame();
    const OverlayPathResult placement = _imp->resolveOverlay(viewerTime, getCurrentView(), node);
    if (!placement.visible || !placement.held) {
        return false;
    }
    *time = placement.time;

    return true;
}

const ViewerTabPrivate::PenInverse*
ViewerTabPrivate::penInverseOf(const NodePtr& node) const
{
    std::map<NodeWPtr, PenInverse, std::owner_less<NodeWPtr>>::const_iterator found = penInverses.find(NodeWPtr(node));

    return (found != penInverses.end()) ? &found->second : 0;
}

void
ViewerTabPrivate::beginPenGesture()
{
    for (auto& entry : penInverses) {
        entry.second.dragMapped = false;
    }
}

void
ViewerTabPrivate::endPenGesture()
{
    beginPenGesture();
}

bool
ViewerTabPrivate::mapPenThroughChain(const NodePtr& node,
                                     const OverlayPathResult& placement,
                                     double time,
                                     ViewIdx view,
                                     const QPointF& pos,
                                     QPointF* overlayPos,
                                     bool* pending)
{
    // How near a drawn handle the pen must be for that handle to pick the preimage at a fold.
    const double kHandleSeedRadiusPx = 10.;

    for (auto it = penInverses.begin(); it != penInverses.end();) {
        if (it->first.expired()) {
            it = penInverses.erase(it);
        } else {
            ++it;
        }
    }
    PenInverse& state = penInverses[NodeWPtr(node)];
    if (state.valid && ((state.time != time) || (state.view != (int)view) || !state.preparedChain.sameLegs(placement.chain))) {
        // Seeds and positions of another frame, view or chain say nothing about this one.
        state.valid = false;
        state.dragMapped = false;
        state.hasPixelScale = false;
        state.seeds.clear();
    }
    Point target;

    target.x = pos.x();
    target.y = pos.y();

    /*
     * Preparing may build a warp field or wait for another thread building one, so the pen only
     * uses legs already prepared: those of this chain, else the newest the pen asked for before at
     * this time, which lag an edit by at most an event. Missing legs are prepared on the pool.
     */
    OverlayPointMap::PreparedOverlayMapChainConstPtr forward = placement.chain.preparedIfReady(time, view);
    OverlayPointMap::PreparedOverlayMapChainConstPtr inverse;
    bool currentMap = false;
    if (forward) {
        inverse = placement.chain.inverted().preparedIfReady(time, view);
        currentMap = (bool)inverse;
        state.preparedChain = placement.chain;
    } else {
        const bool sameRequest = state.requested.sameLegs(placement.chain);
        if (sameRequest) {
            forward = state.requested.preparedIfReady(time, view, true);
            inverse = forward ? state.requested.inverted().preparedIfReady(time, view, true) : inverse;
            if (forward && inverse) {
                state.preparedChain = state.requested;
            }
        }
        // One prepare at a time per overlay, as a drag makes a new chain every event.
        if (!sameRequest || !state.requested.isPreparing()) {
            placement.chain.prepareInBackground(time, view);
            state.requested = placement.chain;
        }
    }
    if (!forward || !inverse) {
        if (state.forward && state.inverse && state.preparedChain.sameLegs(placement.chain) && (state.preparedTime == time) && (state.preparedView == (int)view)) {
            forward = state.forward;
            inverse = state.inverse;
        } else {
            forward.reset();
            inverse.reset();
        }
    }
    state.forward = forward;
    state.inverse = inverse;
    state.preparedTime = time;
    state.preparedView = (int)view;

    std::vector<std::vector<Point>> seedSets;
    Point reference;
    bool hasReference = false;
    double handleX = 0., handleY = 0.;
    if (forward && viewer->nearestMappedOverlayAnchor(node.get(), pos.x(), pos.y(), kHandleSeedRadiusPx, &handleX, &handleY)) {
        reference.x = handleX;
        reference.y = handleY;
        hasReference = true;
        std::vector<Point> handleSeeds;
        if (OverlayPointMap::inverseSeedsFrom(*forward, reference, &handleSeeds)) {
            seedSets.push_back(handleSeeds);
        }
    }
    if (state.valid) {
        seedSets.push_back(state.seeds);
        if (!hasReference) {
            reference = state.position;
            hasReference = true;
        }
    }

    Point mapped = target;
    std::vector<Point> seeds;
    bool pendingLegs = false;
    const bool usable = inverse && OverlayPointMap::isUsable(OverlayPointMap::invertPoint(*inverse, target, seedSets, hasReference ? &reference : 0, &mapped, &seeds, &pendingLegs));
    if (usable) {
        penPlacedBy = currentMap ? OverlayPressPath::CurrentMap : OverlayPressPath::EarlierMap;
        state.valid = true;
        state.time = time;
        state.view = (int)view;
        state.position = mapped;
        state.seeds = seeds;
        state.dragMapped = hasPenDown;
        double pixelX = 1., pixelY = 1.;
        viewer->getPixelScale(pixelX, pixelY);
        double scaleX = 1., scaleY = 1.;
        if (OverlayPointMap::inversePixelScale(*inverse, target, seeds, pixelX, pixelY, &scaleX, &scaleY)) {
            state.hasPixelScale = true;
            state.pixelScaleX = scaleX;
            state.pixelScaleY = scaleY;
        }
    } else if (!(hasPenDown && state.dragMapped && state.valid)) {
        if (pending) {
            *pending = !forward || !inverse || pendingLegs;
        }

        return false;
    } else {
        // The drag's last position stands in, placed by an earlier map.
        penPlacedBy = OverlayPressPath::EarlierMap;
    }
    if (state.hasPixelScale) {
        viewer->setPixelScaleOverride(state.pixelScaleX, state.pixelScaleY);
    }
    overlayPos->setX(state.position.x);
    overlayPos->setY(state.position.y);

    return true;
} // ViewerTabPrivate::mapPenThroughChain

OverlayPointMap::PreparedSurfacePathConstPtr
ViewerTabPrivate::surfacePathOf(const NodePtr& node,
                                const OverlaySurfaceRoute& route,
                                ViewIdx view) const
{
    for (auto it = heldSurfacePaths.begin(); it != heldSurfacePaths.end();) {
        if (it->first.expired()) {
            it = heldSurfacePaths.erase(it);
        } else {
            ++it;
        }
    }
    HeldSurfacePath& held = heldSurfacePaths[NodeWPtr(node)];
    OverlayPointMap::PreparedSurfacePathConstPtr path = SceneOverlayMaps::preparedIfReady(route, view);
    if (path) {
        held.path = path;
        held.consumer = route.consumer;
        held.render = route.render;
        held.consumerTime = route.consumerTime;
        held.renderTime = route.renderTime;
        held.view = (int)view;

        return path;
    }
    SceneOverlayMaps::prepareInBackground(route, view);
    const bool same = held.path && (held.consumer.lock() == route.consumer.lock()) && (held.render.lock() == route.render.lock()) && (held.consumerTime == route.consumerTime) && (held.renderTime == route.renderTime) && (held.view == (int)view);

    return same ? held.path : OverlayPointMap::PreparedSurfacePathConstPtr();
}

void
ViewerTabPrivate::notePenMapped(const NodePtr& node,
                                double time,
                                ViewIdx view,
                                const Point& position,
                                bool hasScale,
                                double scaleX,
                                double scaleY)
{
    PenInverse& state = penInverses[NodeWPtr(node)];

    state.valid = true;
    state.time = time;
    state.view = (int)view;
    state.position = position;
    state.seeds.clear();
    state.dragMapped = hasPenDown;
    state.hasPixelScale = hasScale;
    if (hasScale) {
        state.pixelScaleX = scaleX;
        state.pixelScaleY = scaleY;
    }
}

bool
ViewerTabPrivate::mapPenThroughSurface(const NodePtr& node,
                                       const OverlayPathResult& placement,
                                       double time,
                                       ViewIdx view,
                                       const QPointF& pos,
                                       QPointF* overlayPos,
                                       bool* pending)
{
    for (auto it = penInverses.begin(); it != penInverses.end();) {
        if (it->first.expired()) {
            it = penInverses.erase(it);
        } else {
            ++it;
        }
    }
    PenInverse& state = penInverses[NodeWPtr(node)];
    if (state.valid && ((state.time != time) || (state.view != (int)view))) {
        state.valid = false;
        state.dragMapped = false;
        state.hasPixelScale = false;
    }
    const OverlayPointMap::PreparedSurfacePathConstPtr path = surfacePathOf(node, *placement.surface, view);
    Point target;
    target.x = pos.x();
    target.y = pos.y();
    Point mapped;
    const OverlayPointMap::Result result = path ? path->invertPoint(target, &mapped) : OverlayPointMap::ePending;
    if (OverlayPointMap::isUsable(result)) {
        // The overlay units a screen pixel spans there, from the inverse one pixel along each axis.
        double pixelX = 1., pixelY = 1.;
        viewer->getPixelScale(pixelX, pixelY);
        double scales[2] = { 0., 0. };
        bool hasScale = true;
        for (int axis = 0; axis < 2; ++axis) {
            bool found = false;
            for (double sign : { 1., -1. }) {
                Point offset = target;
                (axis == 0 ? offset.x : offset.y) += sign * (axis == 0 ? pixelX : pixelY);
                Point moved;
                if (OverlayPointMap::isUsable(path->invertPoint(offset, &moved))) {
                    scales[axis] = std::hypot(moved.x - mapped.x, moved.y - mapped.y);
                    found = scales[axis] > 0.;
                    break;
                }
            }
            hasScale = hasScale && found;
        }
        notePenMapped(node, time, view, mapped, hasScale, scales[0], scales[1]);
    } else if (!(hasPenDown && state.dragMapped && state.valid)) {
        if (pending) {
            *pending = (result == OverlayPointMap::ePending);
        }

        return false;
    }
    if (state.hasPixelScale) {
        viewer->setPixelScaleOverride(state.pixelScaleX, state.pixelScaleY);
    }
    overlayPos->setX(state.position.x);
    overlayPos->setY(state.position.y);

    return true;
} // ViewerTabPrivate::mapPenThroughSurface

bool
ViewerTab::notifyOverlaysPenDown_internal(const NodePtr& node,
                                          const RenderScale& renderScale,
                                          PenType pen,
                                          const QPointF& viewportPos,
                                          const QPointF& pos,
                                          double pressure,
                                          double timestamp,
                                          bool* pending)
{
    QPointF transformPos;
    double time;
    bool held = false;
    ViewIdx view = getCurrentView();
    bool mapPending = false;
    *pending = false;
    if (!overlayTimeAndPosition(node, pos, &time, &held, &transformPos, false, &mapPending)) {
        *pending = mapPending && !_imp->hasInactiveNodeViewerContext(node);

        return false;
    }

    bool isInActiveViewerUI = _imp->hasInactiveNodeViewerContext(node);
    if (!isInActiveViewerUI) {
        EffectInstancePtr effect = node->getEffectInstance();
        assert(effect);
        effect->setCurrentViewportForOverlays_public(_imp->viewer);
        const OverlayPathResult placement = _imp->resolveOverlay(getGui()->getApp()->getTimeLine()->currentFrame(), view, node);
        HeldOverlayTimeScope heldTime(effect.get(), held, time, view);
        bool didSmthing = effect->onOverlayPenDown_public(time, renderScale, view, viewportPos, transformPos, pressure, timestamp, pen);
        if (didSmthing) {
            _imp->penDownOverlay = node;
            _imp->penDownPlacement = placement;
            //http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html
            // if the instance returns kOfxStatOK, the host should not pass the pen motion
            // to any other interactive object it may own that shares the same view.

            return true;
        }
    }


    return false;
} // ViewerTab::notifyOverlaysPenDown_internal

bool
ViewerTab::notifyFallThroughOverlayPenDown(const NodePtr& node,
                                           const RenderScale& renderScale,
                                           PenType pen,
                                           const QPointF& viewportPos,
                                           const QPointF& pos,
                                           double pressure,
                                           double timestamp,
                                           Qt::KeyboardModifiers modifiers,
                                           bool* pending)
{
    QPointF transformPos;
    double time;
    bool held = false;
    const ViewIdx view = getCurrentView();
    *pending = false;
    if (!overlayTimeAndPosition(node, pos, &time, &held, &transformPos, false, pending)) {
        return false;
    }
    EffectInstancePtr effect = node->getEffectInstance();
    assert(effect);
    effect->setCurrentViewportForOverlays_public(_imp->viewer);
    const OverlayPathResult placement = _imp->resolveOverlay(getGui()->getApp()->getTimeLine()->currentFrame(), view, node);
    HeldOverlayTimeScope heldTime(effect.get(), held, time, view);
    // Key events reach only the overlays taking pen events, so this one's modifiers may be stale.
    effect->onOverlayPenDownModifiers(QtEnumConvert::fromQtModifiers(modifiers));
    if (!effect->onOverlayPressPicksDrawnItem(time, transformPos)) {
        return false;
    }
    if (!effect->onOverlayPenDown_public(time, renderScale, view, viewportPos, transformPos, pressure, timestamp, pen)) {
        return false;
    }
    _imp->penDownOverlay = node;
    _imp->penDownPlacement = placement;
    _imp->penDownFellThrough = true;

    return true;
} // ViewerTab::notifyFallThroughOverlayPenDown

bool
ViewerTab::notifyOverlaysPenDown(const RenderScale& renderScale,
                                 PenType pen,
                                 const QPointF& viewportPos,
                                 const QPointF& pos,
                                 double pressure,
                                 double timestamp,
                                 Qt::KeyboardModifiers modifiers,
                                 bool* held)
{
    bool isHeld = false;
    const bool taken = dispatchOverlaysPenDown(renderScale, pen, viewportPos, pos, pressure, timestamp, modifiers, false, NodePtr(), &isHeld, nullptr);
    if (held) {
        *held = isHeld;
    }

    return taken;
}

bool
ViewerTab::dispatchOverlaysPenDown(const RenderScale& renderScale,
                                   PenType pen,
                                   const QPointF& viewportPos,
                                   const QPointF& pos,
                                   double pressure,
                                   double timestamp,
                                   Qt::KeyboardModifiers modifiers,
                                   bool replaying,
                                   const NodePtr& passOnAfter,
                                   bool* held,
                                   NodePtr* pendingNode)
{
    *held = false;
    if (pendingNode) {
        pendingNode->reset();
    }
    if (!replaying) {
        _imp->lastPressPath = OverlayPressPath::None;
    }
    PixelScaleOverrideScope pixelScaleScope(_imp->viewer);
    if ( !getGui()->getApp() || getGui()->getApp()->isClosing() ) {
        return false;
    }

    if ( getGui()->getApp()->isShowingDialog() ) {
        /*
           We may enter a situation where a plug-in called EffectInstance::message to show a dialog
           and would block the main thread until the user would click OK but Qt would request a paintGL() on the viewer
           because of focus changes. This would end-up in the interact draw action being called whilst the message() function
           did not yet return and may in some plug-ins cause deadlocks (happens in all Genarts Sapphire plug-ins).
         */
        return false;
    }


    _imp->hasPenDown = true;
    _imp->hasCaughtPenMotionWhileDragging = false;
    _imp->penDownOverlay.reset();
    _imp->penDownFellThrough = false;
    _imp->beginPenGesture();

    NodesList nodes;
    getGui()->getNodesEntitledForOverlays(nodes);

    /*
     * The overlays taking pen events come first, so a viewer slot's holder keeps first claim. A
     * press they all decline falls through to the overlays drawn behind another node's slot,
     * topmost first as drawn, each mapped through its own path; the first to take it has the
     * whole gesture, so two overlays never act on one press.
     */
    std::vector<std::pair<NodePtr, bool>> candidates;
    candidates.reserve(nodes.size());
    for (const NodePtr& node : nodes) {
        if (!_imp->hasInactiveNodeViewerContext(node)) {
            candidates.emplace_back(node, false);
        }
    }
    for (const NodePtr& node : nodes) {
        if (_imp->hasInactiveNodeViewerContext(node) && !_imp->isOverlayHiddenByViewerSlot(node)) {
            candidates.emplace_back(node, true);
        }
    }

    bool reachedPassOn = !passOnAfter;
    for (std::vector<std::pair<NodePtr, bool>>::const_iterator it = candidates.begin(); it != candidates.end(); ++it) {
        if (!reachedPassOn) {
            reachedPassOn = (it->first == passOnAfter);
            continue;
        }
        bool pending = false;
        bool taken = false;
        if (it->second) {
            taken = notifyFallThroughOverlayPenDown(it->first, renderScale, pen, viewportPos, pos, pressure, timestamp, modifiers, &pending);
        } else {
            taken = notifyOverlaysPenDown_internal(it->first, renderScale, pen, viewportPos, pos, pressure, timestamp, &pending);
        }
        if (taken) {
            if (!replaying) {
                _imp->lastPressPath = _imp->penPlacedBy;
            }

            return true;
        }
        if (pending && !passOnAfter) {
            /*
             * The press would reach this overlay but its map is still preparing: rather than let
             * the press fall through to the overlays below or to the viewer's own selection, it
             * waits for the map, and the whole gesture is replayed once it is ready. An overlay
             * the press would fall through to waits too: only its map tells whether the press
             * lands on something it draws.
             */
            *held = true;
            if (pendingNode) {
                *pendingNode = it->first;
            }
            if (replaying) {
                return false;
            }
            _imp->lastPressPath = OverlayPressPath::Held;
            holdOverlayPress(it->first, pen, viewportPos, pos, pressure, timestamp, modifiers);

            return true;
        }
    }

    if (getGui()->getApp()->getOverlayRedrawRequestsCount() > 0) {
        getGui()->getApp()->redrawAllViewers();
    }
    getGui()->getApp()->clearOverlayRedrawRequests();

    return false;
} // ViewerTab::dispatchOverlaysPenDown

namespace {
std::int64_t
heldPressNowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

HeldOverlayPress::PenEvent
heldPenEvent(HeldOverlayPress::PenEvent::Kind kind,
             const QPointF& viewportPos,
             const QPointF& pos,
             double pressure,
             double timestamp)
{
    HeldOverlayPress::PenEvent event;

    event.kind = kind;
    event.viewportX = viewportPos.x();
    event.viewportY = viewportPos.y();
    event.x = pos.x();
    event.y = pos.y();
    event.pressure = pressure;
    event.timestamp = timestamp;

    return event;
}
} // anon namespace

void
ViewerTab::holdOverlayPress(const NodePtr& node,
                            PenType pen,
                            const QPointF& viewportPos,
                            const QPointF& pos,
                            double pressure,
                            double timestamp,
                            Qt::KeyboardModifiers modifiers)
{
    endHeldPenPress(false);
    _imp->heldPress.hold(heldPenEvent(HeldOverlayPress::PenEvent::Kind::Press, viewportPos, pos, pressure, timestamp), heldPressNowMs());
    _imp->heldPressTime = getGui()->getApp()->getTimeLine()->currentFrame();
    _imp->heldPressView = (int)getCurrentView();
    _imp->heldPressPen = pen;
    _imp->heldPressModifiers = modifiers;
    watchHeldPressNode(node);
    if (!_imp->heldPressTimer) {
        _imp->heldPressTimer = new QTimer(this);
        _imp->heldPressTimer->setSingleShot(true);
        QObject::connect(_imp->heldPressTimer, &QTimer::timeout, this, [this]() {
            recheckHeldPenPress();
        });
    }
    _imp->heldPressTimer->start((int)HeldOverlayPress::kRecheckMs);
}

void
ViewerTab::watchHeldPressNode(const NodePtr& node)
{
    for (const QMetaObject::Connection& connection : _imp->heldPressConnections) {
        QObject::disconnect(connection);
    }
    _imp->heldPressConnections.clear();
    _imp->heldPressNode = node;

    // A leg whose map waits on an image says so when the image arrives.
    const OverlayPathResult placement = _imp->resolveOverlay(_imp->heldPressTime, ViewIdx(_imp->heldPressView), node);
    for (const OverlayPointMap::Leg& leg : placement.chain.legs()) {
        EffectInstancePtr effect = leg.effect.lock();
        NodePtr legNode = effect ? effect->getNode() : NodePtr();
        if (legNode) {
            _imp->heldPressConnections.push_back(QObject::connect(legNode.get(), &Node::overlayMapChanged, this, [this]() { recheckHeldPenPress(); }, Qt::QueuedConnection));
        }
    }
}

void
ViewerTab::endHeldPenPress(bool endPenDown)
{
    for (const QMetaObject::Connection& connection : _imp->heldPressConnections) {
        QObject::disconnect(connection);
    }
    _imp->heldPressConnections.clear();
    if (_imp->heldPressTimer) {
        _imp->heldPressTimer->stop();
    }
    _imp->heldPressNode.reset();
    if (endPenDown) {
        if (getGui() && getGui()->isDraftRenderEnabled()) {
            getGui()->setDraftRenderEnabled(false);
            if (_imp->hasCaughtPenMotionWhileDragging && getGui()->getApp()) {
                getGui()->getApp()->renderAllViewers(true);
            }
        }
        _imp->hasPenDown = false;
        _imp->hasCaughtPenMotionWhileDragging = false;
        _imp->penDownOverlay.reset();
        _imp->penDownFellThrough = false;
        _imp->endPenGesture();
    }
}

void
ViewerTab::recheckHeldPenPress()
{
    if (!_imp->heldPress.waiting()) {
        return;
    }
    const std::int64_t nowMs = heldPressNowMs();
    GuiAppInstancePtr app = getGui() ? getGui()->getApp() : GuiAppInstancePtr();
    NodePtr node = _imp->heldPressNode.lock();
    HeldOverlayPress::MapState state = HeldOverlayPress::MapState::Invalid;
    if (app && !app->isClosing() && node && node->isActivated() && (app->getTimeLine()->currentFrame() == _imp->heldPressTime) && ((int)getCurrentView() == _imp->heldPressView)) {
        // Re-resolved at the current state, so an edit made while the press waits is waited for.
        PixelScaleOverrideScope pixelScaleScope(_imp->viewer);
        const HeldOverlayPress::PenEvent& press = _imp->heldPress.press();
        double time;
        bool held = false;
        bool pending = false;
        QPointF transformPos;
        overlayTimeAndPosition(node, QPointF(press.x, press.y), &time, &held, &transformPos, false, &pending);
        state = pending ? HeldOverlayPress::MapState::Pending : HeldOverlayPress::MapState::Ready;
    }

    HeldOverlayPress::Action action = _imp->heldPress.advance(nowMs, state);
    switch (action.kind) {
    case HeldOverlayPress::Action::Kind::KeepWaiting: {
        std::optional<std::int64_t> next = _imp->heldPress.nextCheckMs(nowMs);
        if (next && _imp->heldPressTimer && !_imp->heldPressTimer->isActive()) {
            _imp->heldPressTimer->start((int)std::max<std::int64_t>(0, *next - nowMs));
        }

        return;
    }
    case HeldOverlayPress::Action::Kind::Drop:
        endHeldPenPress(true);

        return;
    case HeldOverlayPress::Action::Kind::None:
        return;
    case HeldOverlayPress::Action::Kind::Replay:
    case HeldOverlayPress::Action::Kind::PassOn:
        break;
    }

    // Replays the gesture as it came: the modifiers, the press, then the motions and release.
    const RenderScale renderScale = RenderScale::fromMipmapLevel(_imp->viewer->getCurrentMipmapLevel());
    const PenType pen = _imp->heldPressPen;
    notifyOverlaysPenDownModifiers(_imp->heldPressModifiers);
    while (true) {
        // Past the deadline, the overlays after the held one get the press it was waiting for.
        const NodePtr passOnAfter = (action.kind == HeldOverlayPress::Action::Kind::PassOn) ? _imp->heldPressNode.lock() : NodePtr();
        bool pendingAgain = false;
        NodePtr pendingNode;
        const HeldOverlayPress::PenEvent& press = action.press;
        bool taken = false;
        if ((action.kind == HeldOverlayPress::Action::Kind::Replay) || passOnAfter) {
            taken = dispatchOverlaysPenDown(renderScale, pen, QPointF(press.viewportX, press.viewportY), QPointF(press.x, press.y), press.pressure, press.timestamp, _imp->heldPressModifiers, true, passOnAfter, &pendingAgain, &pendingNode);
        }
        const HeldOverlayPress::ReplayOutcome outcome = taken ? HeldOverlayPress::ReplayOutcome::Taken : (pendingAgain ? HeldOverlayPress::ReplayOutcome::PendingAgain : HeldOverlayPress::ReplayOutcome::Declined);
        HeldOverlayPress::Action after = _imp->heldPress.finishReplay(outcome, heldPressNowMs());
        if (after.kind == HeldOverlayPress::Action::Kind::PassOn) {
            if (pendingNode) {
                watchHeldPressNode(pendingNode);
            }
            action = std::move(after);
            continue;
        }
        if (after.kind == HeldOverlayPress::Action::Kind::KeepWaiting) {
            // The overlay that is still pending may lie before the one the press was held for.
            if (pendingNode && (pendingNode != _imp->heldPressNode.lock())) {
                watchHeldPressNode(pendingNode);
            }
            if (_imp->heldPressTimer) {
                _imp->heldPressTimer->start((int)HeldOverlayPress::kRecheckMs);
            }

            return;
        }
        if (after.kind == HeldOverlayPress::Action::Kind::Drop) {
            endHeldPenPress(true);
            _imp->viewer->update();

            return;
        }
        break;
    }
    endHeldPenPress(false);
    for (const HeldOverlayPress::PenEvent& event : action.events) {
        const QPointF viewportPos(event.viewportX, event.viewportY);
        const QPointF pos(event.x, event.y);
        if (event.kind == HeldOverlayPress::PenEvent::Kind::Release) {
            notifyOverlaysPenUp(renderScale, viewportPos, pos, event.pressure, event.timestamp);
        } else {
            notifyOverlaysPenMotion(renderScale, viewportPos, pos, event.pressure, event.timestamp);
        }
    }
    _imp->viewer->update();
} // ViewerTab::recheckHeldPenPress

bool
ViewerTab::queueHeldPenEvent(bool release,
                             const QPointF& viewportPos,
                             const QPointF& pos,
                             double pressure,
                             double timestamp)
{
    const bool wasSwallowing = _imp->heldPress.swallowing();
    const bool queued = _imp->heldPress.queue(heldPenEvent(release ? HeldOverlayPress::PenEvent::Kind::Release : HeldOverlayPress::PenEvent::Kind::Motion, viewportPos, pos, pressure, timestamp));
    if (queued && release && wasSwallowing) {
        // The dropped gesture ends here; no overlay took its press, so none gets its release.
        endHeldPenPress(true);
    }

    return queued;
}

void
ViewerTab::cancelHeldPenForPress()
{
    _imp->lastPressPath = OverlayPressPath::None;
    if (_imp->heldPress.secondPress().kind == HeldOverlayPress::Action::Kind::Drop) {
        endHeldPenPress(true);
    } else {
        endHeldPenPress(false);
    }
}

void
ViewerTab::cancelHeldPenForKeyEvent(const QKeyEvent* e)
{
    // A modifier alone does not cancel: the replayed press keeps the modifiers it was made with.
    switch (e->key()) {
    case Qt::Key_Shift:
    case Qt::Key_Control:
    case Qt::Key_Alt:
    case Qt::Key_Meta:
    case Qt::Key_AltGr:
        return;
    default:
        break;
    }
    if (!e->isAutoRepeat()) {
        cancelHeldPenForKey();
    }
}

void
ViewerTab::cancelHeldPenForKey()
{
    if (_imp->heldPress.keyPress().kind == HeldOverlayPress::Action::Kind::Drop) {
        endHeldPenPress(true);
    }
}

bool
ViewerTab::hasHeldOverlayPress() const
{
    return _imp->heldPress.waiting();
}

OverlayPressPath
ViewerTab::lastOverlayPressPath() const
{
    return _imp->lastPressPath;
}

bool
ViewerTab::isOverlayPenMapReady()
{
    GuiAppInstancePtr app = getGui() ? getGui()->getApp() : GuiAppInstancePtr();
    if (!app || app->isClosing()) {
        return true;
    }
    const double viewerTime = app->getTimeLine()->currentFrame();
    const ViewIdx view = getCurrentView();
    NodesList nodes;
    getGui()->getNodesEntitledForOverlays(nodes);
    bool ready = true;
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (_imp->isOverlayHiddenByViewerSlot(*it)) {
            continue;
        }
        const OverlayPathResult placement = _imp->resolveOverlay(viewerTime, view, *it);
        if (!placement.visible || placement.surface || placement.chain.empty() || ((placement.time != viewerTime) && !placement.held)) {
            continue;
        }
        if (!placement.chain.preparedIfReady(viewerTime, view) || !placement.chain.inverted().preparedIfReady(viewerTime, view)) {
            placement.chain.prepareInBackground(viewerTime, view);
            ready = false;
        }
    }
    _imp->viewer->clearPixelScaleOverride();

    return ready;
} // ViewerTab::isOverlayPenMapReady

bool
ViewerTab::overlayTakesPenEvents(const NodePtr& node)
{
    return node && !_imp->hasInactiveNodeViewerContext(node);
}

std::optional<ViewportSelection>
ViewerTab::overlayViewportSelection(const NodePtr& node,
                                    const RectD& rect)
{
    GuiAppInstancePtr app = getGui() ? getGui()->getApp() : GuiAppInstancePtr();
    if (!app || app->isClosing() || !overlayTakesPenEvents(node)) {
        return std::nullopt;
    }
    const double viewerTime = app->getTimeLine()->currentFrame();
    const ViewIdx view = getCurrentView();
    const OverlayPathResult placement = _imp->resolveOverlay(viewerTime, view, node);
    _imp->viewer->clearPixelScaleOverride();
    if (!placement.visible || ((placement.time != viewerTime) && !placement.held)) {
        return std::nullopt;
    }

    if (placement.surface) {
        if (placement.surface->render.expired()) {
            return std::nullopt;
        }
        const OverlayPointMap::PreparedSurfacePathConstPtr path = _imp->surfacePathOf(node, *placement.surface, view);
        if (!path) {
            return std::nullopt;
        }

        // A point is selected where the pen would pick it: on the surface nearest the view.
        return ViewportSelection(rect, [path](double x, double y, double* viewerX, double* viewerY) {
            Point in;
            in.x = x;
            in.y = y;
            std::vector<OverlayPointMap::ViewPoint> images;
            if (!OverlayPointMap::isUsable(path->mapPoint(in, &images))) {
                return false;
            }
            for (const OverlayPointMap::ViewPoint& image : images) {
                if (!image.hidden && image.nearest) {
                    *viewerX = image.point.x;
                    *viewerY = image.point.y;

                    return true;
                }
            }

            return false;
        });
    }

    if (!placement.chain.empty()) {
        const OverlayPointMap::PreparedOverlayMapChainConstPtr forward = placement.chain.preparedIfReady(viewerTime, view);
        if (!forward) {
            placement.chain.prepareInBackground(viewerTime, view);

            return std::nullopt;
        }

        return ViewportSelection(rect, [forward](double x, double y, double* viewerX, double* viewerY) {
            Point in;
            in.x = x;
            in.y = y;
            Point out;
            if (!OverlayPointMap::isUsable(forward->mapPoint(in, &out))) {
                return false;
            }
            *viewerX = out.x;
            *viewerY = out.y;

            return true;
        });
    }

    if (placement.matrix.isIdentity()) {
        return ViewportSelection(rect);
    }
    const Transform::Matrix3x3 matrix = placement.matrix;

    return ViewportSelection(rect, [matrix](double x, double y, double* viewerX, double* viewerY) {
        Point in;
        in.x = x;
        in.y = y;
        Point out;
        if (!OverlayPointMap::isUsable(OverlayPointMap::applyMatrix(matrix, in, &out))) {
            return false;
        }
        *viewerX = out.x;
        *viewerY = out.y;

        return true;
    });
} // ViewerTab::overlayViewportSelection

bool
ViewerTab::overlaysClaimAltPenDown(const QPointF& pos,
                                   double timestamp)
{
    PixelScaleOverrideScope pixelScaleScope(_imp->viewer);
    if (!getGui()->getApp() || getGui()->getApp()->isClosing() || getGui()->getApp()->isShowingDialog()) {
        return false;
    }

    NodesList nodes;
    getGui()->getNodesEntitledForOverlays(nodes);

    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (_imp->hasInactiveNodeViewerContext(*it)) {
            continue;
        }
        double time;
        bool held = false;
        QPointF transformPos;
        if (!overlayTimeAndPosition(*it, pos, &time, &held, &transformPos)) {
            continue;
        }
        EffectInstancePtr effect = (*it)->getEffectInstance();
        assert(effect);
        effect->setCurrentViewportForOverlays_public(_imp->viewer);
        // Its hit test reads the shapes at the current time, the held frame for a held overlay.
        HeldOverlayTimeScope heldTime(effect.get(), held, time, getCurrentView());
        if (effect->onOverlayClaimsAltPenDown(time, transformPos)) {
            return true;
        }
    }

    return false;
}

void
ViewerTab::notifyOverlaysPenDownModifiers(Qt::KeyboardModifiers modifiers)
{
    if (!getGui()->getApp() || getGui()->getApp()->isClosing()) {
        return;
    }

    const KeyboardModifiers natronMods = QtEnumConvert::fromQtModifiers(modifiers);
    NodesList nodes;
    getGui()->getNodesEntitledForOverlays(nodes);
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (_imp->hasInactiveNodeViewerContext(*it)) {
            continue;
        }
        EffectInstancePtr effect = (*it)->getEffectInstance();
        assert(effect);
        effect->onOverlayPenDownModifiers(natronMods);
    }
}

bool
ViewerTab::notifyOverlaysPenDoubleClick(const RenderScale & renderScale,
                                        const QPointF & viewportPos,
                                        const QPointF & pos)
{
    PixelScaleOverrideScope pixelScaleScope(_imp->viewer);
    if ( !getGui()->getApp() || getGui()->getApp()->isClosing() ) {
        return false;
    }

    NodesList nodes;
    getGui()->getNodesEntitledForOverlays(nodes);


    ViewIdx view = getCurrentView();
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        QPointF transformPos;
        double time;
        bool held = false;
        if (!overlayTimeAndPosition(*it, pos, &time, &held, &transformPos)) {
            continue;
        }

        bool isInActiveViewerUI = _imp->hasInactiveNodeViewerContext(*it);
        if (!isInActiveViewerUI) {
            EffectInstancePtr effect = (*it)->getEffectInstance();
            assert(effect);
            effect->setCurrentViewportForOverlays_public(_imp->viewer);

            HeldOverlayTimeScope heldTime(effect.get(), held, time, view);
            bool didSmthing = effect->onOverlayPenDoubleClicked_public(time, renderScale, view, viewportPos, transformPos);
            if (didSmthing) {
                //http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html
                // if the instance returns kOfxStatOK, the host should not pass the pen motion
                // to any other interactive object it may own that shares the same view.

                return true;
            }
        }
    }

    return false;
} // ViewerTab::notifyOverlaysPenDoubleClick

namespace {
// Main thread only: the time Roto nodes' pen motion handlers took in the pen motion being probed.
double s_penRotoHoverMs = 0.;

// Logs the pen motion that owns it, when the draw probe runs, as it ends by any return.
class PenMotionProbe {
public:
    PenMotionProbe()
        : _probe(OverlayDrawProbe::instance())
        , _startMs(_probe ? OverlayDrawProbe::nowMs() : 0.)
        , _startLookups(Bezier::getOverlayHitLookupCount())
    {
        s_penRotoHoverMs = 0.;
    }

    ~PenMotionProbe()
    {
        if (_probe) {
            _probe->notePen(_startMs, OverlayDrawProbe::nowMs(), s_penRotoHoverMs, Bezier::getOverlayHitLookupCount() - _startLookups);
        }
    }

private:
    OverlayDrawProbe* _probe;
    double _startMs;
    U64 _startLookups;
};
}

bool
ViewerTab::notifyOverlaysPenMotion_internal(const NodePtr& node,
                                            const RenderScale& renderScale,
                                            const QPointF& viewportPos,
                                            const QPointF& pos,
                                            double pressure,
                                            double timestamp,
                                            bool fellThrough)
{
    ViewIdx view = getCurrentView();
    double time;
    bool held = false;
    QPointF transformPos;
    if (!overlayTimeAndPosition(node, pos, &time, &held, &transformPos)) {
        return false;
    }

    if (fellThrough || !_imp->hasInactiveNodeViewerContext(node)) {
        ///If we are dragging with mouse, set draft mode (not for roto though)
        if ( _imp->hasPenDown && !getGui()->isDraftRenderEnabled() ) {
            getGui()->setDraftRenderEnabled(true);
        }

        EffectInstancePtr effect = node->getEffectInstance();
        assert(effect);
        effect->setCurrentViewportForOverlays_public(_imp->viewer);
        HeldOverlayTimeScope heldTime(effect.get(), held, time, view);
        const bool probing = OverlayDrawProbe::instance() && (node->isRotoNode() || node->isRotoPaintingNode());
        const double penStartMs = probing ? OverlayDrawProbe::nowMs() : 0.;
        bool didSmthing = effect->onOverlayPenMotion_public(time, renderScale, view, viewportPos, transformPos, pressure, timestamp);
        if (probing) {
            s_penRotoHoverMs += OverlayDrawProbe::nowMs() - penStartMs;
        }
        if (didSmthing) {
            if (_imp->hasPenDown) {
                _imp->hasCaughtPenMotionWhileDragging = true;
            }

            //http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html
            // if the instance returns kOfxStatOK, the host should not pass the pen motion
            // to any other interactive object it may own that shares the same view.

            return true;
        }
    }

    return false;
} // ViewerTab::notifyOverlaysPenMotion_internal

bool
ViewerTab::notifyOverlaysPenMotion(const RenderScale & renderScale,
                                   const QPointF & viewportPos,
                                   const QPointF & pos,
                                   double pressure,
                                   double timestamp)
{
    const PenMotionProbe penProbe;
    PixelScaleOverrideScope pixelScaleScope(_imp->viewer);
    bool didSomething = false;

    if ( !getGui()->getApp() || getGui()->getApp()->isClosing() ) {
        return false;
    }

    if ( getGui()->getApp()->isShowingDialog() ) {
        /*
           We may enter a situation where a plug-in called EffectInstance::message to show a dialog
           and would block the main thread until the user would click OK but Qt would request a paintGL() on the viewer
           because of focus changes. This would end-up in the interact draw action being called whilst the message() function
           did not yet return and may in some plug-ins cause deadlocks (happens in all Genarts Sapphire plug-ins).
         */
        return false;
    }

    NodesList nodes;
    getGui()->getNodesEntitledForOverlays(nodes);

    // The overlay a press fell through to drags first, through the same map that took the press.
    const NodePtr fellThrough = (_imp->hasPenDown && _imp->penDownFellThrough) ? _imp->penDownOverlay.lock() : NodePtr();
    if (fellThrough && notifyOverlaysPenMotion_internal(fellThrough, renderScale, viewportPos, pos, pressure, timestamp, true)) {
        return true;
    }
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if ((*it != fellThrough) && notifyOverlaysPenMotion_internal(*it, renderScale, viewportPos, pos, pressure, timestamp)) {
            return true;
        }
    }

    if ( !didSomething && (getGui()->getApp()->getOverlayRedrawRequestsCount() > 0) ) {
        getGui()->getApp()->redrawAllViewers();
    }
    getGui()->getApp()->clearOverlayRedrawRequests();

    return didSomething;
}

bool
ViewerTab::notifyOverlaysWheel(const RenderScale& renderScale,
                               const QPointF& viewportPos,
                               const QPointF& pos,
                               double delta,
                               const Qt::KeyboardModifiers& mods)
{
    PixelScaleOverrideScope pixelScaleScope(_imp->viewer);
    if (!getGui()->getApp() || getGui()->getApp()->isClosing()) {
        return false;
    }

    if (getGui()->getApp()->isShowingDialog()) {
        // See notifyOverlaysPenMotion.
        return false;
    }

    NodesList nodes;
    getGui()->getNodesEntitledForOverlays(nodes);

    const ViewIdx view = getCurrentView();
    const KeyboardModifiers natronMods = QtEnumConvert::fromQtModifiers(mods);
    bool didSomething = false;

    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        double time;
        bool held = false;
        QPointF transformPos;
        if (!overlayTimeAndPosition(*it, pos, &time, &held, &transformPos)) {
            continue;
        }

        if (!_imp->hasInactiveNodeViewerContext(*it)) {
            EffectInstancePtr effect = (*it)->getEffectInstance();
            assert(effect);
            effect->setCurrentViewportForOverlays_public(_imp->viewer);
            HeldOverlayTimeScope heldTime(effect.get(), held, time, view);
            if (effect->onOverlayWheel_public(time, renderScale, view, viewportPos, transformPos, delta, natronMods)) {
                didSomething = true;
                break;
            }
        }
    }

    if (getGui()->getApp()->getOverlayRedrawRequestsCount() > 0) {
        getGui()->getApp()->redrawAllViewers();
    }
    getGui()->getApp()->clearOverlayRedrawRequests();

    return didSomething;
} // ViewerTab::notifyOverlaysWheel

bool
ViewerTab::notifyOverlaysPenUp(const RenderScale & renderScale,
                               const QPointF & viewportPos,
                               const QPointF & pos,
                               double pressure,
                               double timestamp)
{
    PixelScaleOverrideScope pixelScaleScope(_imp->viewer);
    OverlayEditStepCloser stepCloser;
    bool didSomething = false;

    if ( !getGui()->getApp() || getGui()->getApp()->isClosing() ) {
        return false;
    }

    if ( getGui()->getApp()->isShowingDialog() ) {
        /*
           We may enter a situation where a plug-in called EffectInstance::message to show a dialog
           and would block the main thread until the user would click OK but Qt would request a paintGL() on the viewer
           because of focus changes. This would end-up in the interact draw action being called whilst the message() function
           did not yet return and may in some plug-ins cause deadlocks (happens in all Genarts Sapphire plug-ins).
         */
        return false;
    }


    ///Reset draft
    bool mustTriggerRender = false;
    if ( getGui()->isDraftRenderEnabled() ) {
        getGui()->setDraftRenderEnabled(false);
        mustTriggerRender = _imp->hasCaughtPenMotionWhileDragging;
    }

    _imp->hasPenDown = false;
    _imp->hasCaughtPenMotionWhileDragging = false;
    NodePtr penDownOverlay = _imp->penDownOverlay.lock();
    const bool penDownFellThrough = _imp->penDownFellThrough;
    _imp->penDownOverlay.reset();
    _imp->penDownFellThrough = false;

    NodesList nodes;
    getGui()->getNodesEntitledForOverlays(nodes);

    ViewIdx view = getCurrentView();

    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (*it == penDownOverlay) {
            continue;
        }
        double time;
        bool held = false;
        QPointF transformPos;
        // A release behind the projection still reaches the overlay, which may need it to end its gesture.
        if (!overlayTimeAndPosition(*it, pos, &time, &held, &transformPos, true)) {
            continue;
        }

        bool isInActiveViewerUI = _imp->hasInactiveNodeViewerContext(*it);
        if (!isInActiveViewerUI) {
            EffectInstancePtr effect = (*it)->getEffectInstance();
            assert(effect);
            effect->setCurrentViewportForOverlays_public(_imp->viewer);
            HeldOverlayTimeScope heldTime(effect.get(), held, time, view);
            didSomething |= effect->onOverlayPenUp_public(time, renderScale, view, viewportPos, transformPos, pressure, timestamp);
        }
    }

    // The overlay that took the pen-down ends its gesture even if the drag hid it or locked it,
    // at the placement it had when the gesture began.
    if (penDownOverlay) {
        double time;
        bool held = false;
        QPointF transformPos;
        if (!overlayTimeAndPosition(penDownOverlay, pos, &time, &held, &transformPos, true)) {
            double x = pos.x();
            double y = pos.y();
            const ViewerTabPrivate::PenInverse* inverse = _imp->penInverseOf(penDownOverlay);
            if ((!_imp->penDownPlacement.chain.empty() || _imp->penDownPlacement.surface) && inverse && inverse->valid && inverse->dragMapped) {
                x = inverse->position.x;
                y = inverse->position.y;
            } else {
                mapToOverlaySpace(_imp->penDownPlacement, pos.x(), pos.y(), true, &x, &y);
            }
            time = _imp->penDownPlacement.time;
            held = _imp->penDownPlacement.held;
            transformPos = QPointF(x, y);
        }
        EffectInstancePtr effect = penDownOverlay->getEffectInstance();
        if (effect) {
            effect->setCurrentViewportForOverlays_public(_imp->viewer);
            HeldOverlayTimeScope heldTime(effect.get(), held, time, view);
            didSomething |= effect->onOverlayPenUp_public(time, renderScale, view, viewportPos, transformPos, pressure, timestamp);
        }
    }
    _imp->endPenGesture();

    /*
     * The overlay a press fell through to takes its viewer slot, as opening its panel last would,
     * so its tools and the next presses go to it. Only once the gesture is over: the slot's holder
     * declined the press but still gets its pen up above.
     */
    if (penDownFellThrough && penDownOverlay) {
        NodeGuiPtr nodeUi = std::dynamic_pointer_cast<NodeGui>(penDownOverlay->getNodeGui());
        if (nodeUi && nodeUi->isSettingsPanelVisible()) {
            getGui()->setNodeViewerInterface(nodeUi);
        }
    }

    if ( !mustTriggerRender && !didSomething && (getGui()->getApp()->getOverlayRedrawRequestsCount() > 0) ) {
        getGui()->getApp()->redrawAllViewers();
    }
    getGui()->getApp()->clearOverlayRedrawRequests();

    if (mustTriggerRender) {
        //We had draft enabled but penRelease didn't trigger any render, trigger one to refresh the viewer
        getGui()->getApp()->renderAllViewers(true);
    }


    return didSomething;
} // ViewerTab::notifyOverlaysPenUp

KnobIPtr
ViewerTab::findNodeViewerContextShortcut(const NodePtr& node,
                                         Qt::Key qKey,
                                         const Qt::KeyboardModifiers& mods,
                                         NodeViewerContextPtr* contextOut)
{
    // Intercept plug-in defined shortcuts
    NodeViewerContextPtr context;

    for (std::list<ViewerTabPrivate::PluginViewerContext>::const_iterator it = _imp->currentNodeContext.begin(); it != _imp->currentNodeContext.end(); ++it) {
        NodeGuiPtr n = it->currentNode.lock();
        if (!n) {
            continue;
        }
        if (n->getNode() == node) {
            context = it->currentContext;
            break;
        }
    }

    // This is not an active node on the viewer ui, don't trigger any shortcuts
    if (!context) {
        return KnobIPtr();
    }

    EffectInstancePtr effect = node->getEffectInstance();
    assert(effect);
    const KnobsVec& knobs = effect->getKnobs();
    std::string pluginShortcutGroup;
    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if ( (*it)->getInViewerContextHasShortcut() && !(*it)->getInViewerContextSecret() ) {
            if ( pluginShortcutGroup.empty() ) {
                pluginShortcutGroup = effect->getNode()->getPlugin()->getPluginShortcutGroup().toStdString();
            }
            if ( isKeybind(pluginShortcutGroup, (*it)->getName(), mods, qKey) ) {
                // This only works for groups and buttons, as defined in the spec
                if (!dynamic_cast<KnobButton*>(it->get()) && !dynamic_cast<KnobGroup*>(it->get())) {
                    return KnobIPtr();
                }
                if (contextOut) {
                    *contextOut = context;
                }

                return *it;
            }
        }
    }

    return KnobIPtr();
}

bool
ViewerTab::checkNodeViewerContextShortcuts(const NodePtr& node,
                                           Qt::Key qKey,
                                           const Qt::KeyboardModifiers& mods)
{
    NodeViewerContextPtr context;
    KnobIPtr knob = findNodeViewerContextShortcut(node, qKey, mods, &context);

    if (!knob) {
        return false;
    }
    KnobButton* isButton = dynamic_cast<KnobButton*>(knob.get());
    KnobGroup* isGrp = dynamic_cast<KnobGroup*>(knob.get());
    bool ret = false;

    if (isButton) {
        if (isButton->getIsCheckable()) {
            isButton->setValue(!isButton->getValue(), ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);

            // Refresh the button state, because the setValue with reason eValueChangedReasonUserEdited will skip refreshing the UI
            isButton->getSignalSlotHandler()->s_valueChanged(ViewSpec::all(), 0, eValueChangedReasonNatronGuiEdited);
            ret = true;
        } else {
            ret = isButton->trigger();
        }
    } else if (isGrp) {
        // This can only be a toolbutton, notify the NodeViewerContext
        context->onToolButtonShortcutPressed(QString::fromUtf8(isGrp->getName().c_str()));
        ret = true;
    }

    return ret;
} // ViewerTab::checkNodeViewerContextShortcuts

bool
ViewerTab::claimShortcutOverride(QKeyEvent* e)
{
    Gui* gui = getGui();
    if (!gui) {
        return false;
    }
    GuiAppInstancePtr app = gui->getApp();
    if (!app || app->isClosing()) {
        return false;
    }
    // A key bound to an active interact (Roto's V picks its drawing tools) goes to the viewer's
    // keyPressEvent rather than to a global action on the same key.
    Qt::Key qKey = (Qt::Key)e->key();
    Qt::KeyboardModifiers qMods = e->modifiers();
    NodesList nodes;
    gui->getNodesEntitledForOverlays(nodes);
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (_imp->hasInactiveNodeViewerContext(*it)) {
            continue;
        }
        if (findNodeViewerContextShortcut(*it, qKey, qMods, 0)) {
            e->accept();

            return true;
        }
    }

    return false;
}

bool
ViewerTab::notifyOverlaysKeyDown_internal(const NodePtr& node,
                                          const RenderScale & renderScale,
                                          Key k,
                                          KeyboardModifiers km,
                                          Qt::Key qKey,
                                          const Qt::KeyboardModifiers& mods)
{
    ViewIdx view = getCurrentView();
    double time;
    bool held = false;
    if (!overlayTime(node, true, &time, &held)) {
        return false;
    }

    bool isInActiveViewerUI = _imp->hasInactiveNodeViewerContext(node);
    if (!isInActiveViewerUI) {
        EffectInstancePtr effect = node->getEffectInstance();
        assert(effect);
        effect->setCurrentViewportForOverlays_public(_imp->viewer);

        // A shortcut's button, such as Roto's add keyframe, edits at the held frame too.
        HeldOverlayTimeScope heldTime(effect.get(), held, time, view);
        bool didSmthing = checkNodeViewerContextShortcuts(node, qKey, mods);

        if (!didSmthing) {
            didSmthing = effect->onOverlayKeyDown_public(time, renderScale, view, k, km);
        }
        if (didSmthing) {
            //http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html
            // if the instance returns kOfxStatOK, the host should not pass the pen motion
            // to any other interactive object it may own that shares the same view.

            return true;
        }
    }

    return false;
} // ViewerTab::notifyOverlaysKeyDown_internal

bool
ViewerTab::notifyOverlaysKeyDown(const RenderScale & renderScale,
                                 QKeyEvent* e)
{
    PixelScaleOverrideScope pixelScaleScope(_imp->viewer);
    bool didSomething = false;
    GuiAppInstancePtr app = getGui()->getApp();

    if ( !app  || app->isClosing() ) {
        return false;
    }


    /*
       Modifiers key down/up should be passed to all active interacts always so that they can properly figure out
       whether they are up or down
     */
    bool isModifier = e->key() == Qt::Key_Control || e->key() == Qt::Key_Shift || e->key() == Qt::Key_Alt ||
                      e->key() == Qt::Key_Meta;
    Qt::Key qKey = (Qt::Key)e->key();
    Qt::KeyboardModifiers qMods = e->modifiers();
    Key natronKey = QtEnumConvert::fromQtKey(qKey );
    KeyboardModifiers natronMod = QtEnumConvert::fromQtModifiers(qMods);
    NodesList nodes;
    getGui()->getNodesEntitledForOverlays(nodes);

    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if ( notifyOverlaysKeyDown_internal(*it, renderScale, natronKey, natronMod, qKey, qMods) ) {
            if (isModifier) {
                continue;
            }

            return true;
        }
    }

    if (isModifier) {
        //Modifiers may not necessarily return true for plug-ins but may require a redraw
        app->queueRedrawForAllViewers();
    }

    if (app->getOverlayRedrawRequestsCount() > 0) {
        app->redrawAllViewers();
    }
    app->clearOverlayRedrawRequests();

    return didSomething;
} // ViewerTab::notifyOverlaysKeyDown

bool
ViewerTab::notifyOverlaysKeyUp(const RenderScale & renderScale,
                               QKeyEvent* e)
{
    PixelScaleOverrideScope pixelScaleScope(_imp->viewer);
    bool didSomething = false;
    GuiAppInstancePtr app = getGui()->getApp();

    if ( !app || app->isClosing() ) {
        return false;
    }

    ViewIdx view = getCurrentView();
    NodesList nodes;
    getGui()->getNodesEntitledForOverlays(nodes);
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        EffectInstancePtr effect = (*it)->getEffectInstance();
        assert(effect);

        double time;
        bool held = false;
        if (!overlayTime(*it, true, &time, &held)) {
            continue;
        }

        bool isInActiveViewerUI = _imp->hasInactiveNodeViewerContext(*it);
        if (!isInActiveViewerUI) {
            effect->setCurrentViewportForOverlays_public(_imp->viewer);
            HeldOverlayTimeScope heldTime(effect.get(), held, time, view);
            didSomething |= effect->onOverlayKeyUp_public( time, renderScale, view,
                                                           QtEnumConvert::fromQtKey( (Qt::Key)e->key() ), QtEnumConvert::fromQtModifiers( e->modifiers() ) );
        }
    }

    /*
       Do not catch the event if this is a modifier, let it propagate to the Gui
     */
    bool isModifier = e->key() == Qt::Key_Control || e->key() == Qt::Key_Shift || e->key() == Qt::Key_Alt ||
                      e->key() == Qt::Key_Meta;

    if (isModifier) {
        //Modifiers may not necessarily return true for plug-ins but may require a redraw
        app->queueRedrawForAllViewers();
    }

    if (app->getOverlayRedrawRequestsCount() > 0) {
        app->redrawAllViewers();
    }

    app->clearOverlayRedrawRequests();


    return didSomething;
} // ViewerTab::notifyOverlaysKeyUp

bool
ViewerTab::notifyOverlaysKeyRepeat_internal(const NodePtr& node,
                                            const RenderScale & renderScale,
                                            Key k,
                                            KeyboardModifiers km,
                                            Qt::Key qKey,
                                            const Qt::KeyboardModifiers& mods)
{
    ViewIdx view = getCurrentView();
    double time;
    bool held = false;
    if (!overlayTime(node, true, &time, &held)) {
        return false;
    }

    bool isInActiveViewerUI = _imp->hasInactiveNodeViewerContext(node);
    if (!isInActiveViewerUI) {
        EffectInstancePtr effect = node->getEffectInstance();
        assert(effect);
        effect->setCurrentViewportForOverlays_public(_imp->viewer);

        // A shortcut's button, such as Roto's add keyframe, edits at the held frame too.
        HeldOverlayTimeScope heldTime(effect.get(), held, time, view);
        bool didSmthing = checkNodeViewerContextShortcuts(node, qKey, mods);

        if (!didSmthing) {
            didSmthing = effect->onOverlayKeyRepeat_public(time, renderScale, view, k, km);
        }
        if (didSmthing) {
            //http://openfx.sourceforge.net/Documentation/1.3/ofxProgrammingReference.html
            // if the instance returns kOfxStatOK, the host should not pass the pen motion
            // to any other interactive object it may own that shares the same view.

            return true;
        }
    }


    return false;
}

bool
ViewerTab::notifyOverlaysKeyRepeat(const RenderScale & renderScale,
                                   QKeyEvent* e)
{
    PixelScaleOverrideScope pixelScaleScope(_imp->viewer);
    if ( !getGui()->getApp() || getGui()->getApp()->isClosing() ) {
        return false;
    }

    Qt::Key qKey = (Qt::Key)e->key();
    Qt::KeyboardModifiers qMods = e->modifiers();
    Key natronKey = QtEnumConvert::fromQtKey( qKey);
    KeyboardModifiers natronMod = QtEnumConvert::fromQtModifiers( qMods );
    NodesList nodes;

    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if ( notifyOverlaysKeyRepeat_internal(*it, renderScale, natronKey, natronMod, qKey, qMods) ) {
            return true;
        }
    }

    if (getGui()->getApp()->getOverlayRedrawRequestsCount() > 0) {
        getGui()->getApp()->redrawAllViewers();
    }
    getGui()->getApp()->clearOverlayRedrawRequests();


    return false;
}

bool
ViewerTab::notifyOverlaysFocusGained(const RenderScale & renderScale)
{
    PixelScaleOverrideScope pixelScaleScope(_imp->viewer);
    if ( !getGui()->getApp() || getGui()->getApp()->isClosing() ) {
        return false;
    }

    if ( getGui()->getApp()->isShowingDialog() ) {
        /*
           We may enter a situation where a plug-in called EffectInstance::message to show a dialog
           and would block the main thread until the user would click OK but Qt would request a paintGL() on the viewer
           because of focus changes. This would end-up in the interact draw action being called whilst the message() function
           did not yet return and may in some plug-ins cause deadlocks (happens in all Genarts Sapphire plug-ins).
         */
        return false;
    }

    ViewIdx view = getCurrentView();
    bool ret = false;
    NodesList nodes;
    getGui()->getNodesEntitledForOverlays(nodes);
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        EffectInstancePtr effect = (*it)->getEffectInstance();
        assert(effect);

        double time;
        bool held = false;
        if (!overlayTime(*it, false, &time, &held)) {
            continue;
        }

        bool isInActiveViewerUI = _imp->hasInactiveNodeViewerContext(*it);
        if (!isInActiveViewerUI) {
            effect->setCurrentViewportForOverlays_public(_imp->viewer);
            HeldOverlayTimeScope heldTime(effect.get(), held, time, view);
            bool didSmthing = effect->onOverlayFocusGained_public(time, renderScale, view);
            if (didSmthing) {
                ret = true;
            }
        }
    }

    if ( !ret && (getGui()->getApp()->getOverlayRedrawRequestsCount() > 0) ) {
        getGui()->getApp()->redrawAllViewers();
    }
    getGui()->getApp()->clearOverlayRedrawRequests();

    return ret;
} // ViewerTab::notifyOverlaysFocusGained

bool
ViewerTab::notifyOverlaysFocusLost(const RenderScale & renderScale)
{
    PixelScaleOverrideScope pixelScaleScope(_imp->viewer);
    OverlayEditStepCloser stepCloser;

    if ( !getGui()->getApp() || getGui()->getApp()->isClosing() ) {
        return false;
    }

    if ( getGui()->getApp()->isShowingDialog() ) {
        /*
           We may enter a situation where a plug-in called EffectInstance::message to show a dialog
           and would block the main thread until the user would click OK but Qt would request a paintGL() on the viewer
           because of focus changes. This would end-up in the interact draw action being called whilst the message() function
           did not yet return and may in some plug-ins cause deadlocks (happens in all Genarts Sapphire plug-ins).
         */
        return false;
    }

    ViewIdx view = getCurrentView();
    bool ret = false;
    NodesList nodes;
    getGui()->getNodesEntitledForOverlays(nodes);
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        double time;
        bool held = false;
        if (!overlayTime(*it, false, &time, &held)) {
            continue;
        }
        bool isInActiveViewerUI = _imp->hasInactiveNodeViewerContext(*it);
        if (!isInActiveViewerUI) {
            EffectInstancePtr effect = (*it)->getEffectInstance();
            assert(effect);

            effect->setCurrentViewportForOverlays_public(_imp->viewer);
            HeldOverlayTimeScope heldTime(effect.get(), held, time, view);
            bool didSmthing = effect->onOverlayFocusLost_public(time, renderScale, view);
            if (didSmthing) {
                ret = true;
            }
        }
    }


    if ( !ret && (getGui()->getApp()->getOverlayRedrawRequestsCount() > 0) ) {
        getGui()->getApp()->redrawAllViewers();
    }
    getGui()->getApp()->clearOverlayRedrawRequests();

    return ret;
} // ViewerTab::notifyOverlaysFocusLost

NATRON_NAMESPACE_EXIT
