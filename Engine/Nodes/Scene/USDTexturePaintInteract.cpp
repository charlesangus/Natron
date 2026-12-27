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

#include "USDTexturePaintInteract.h"

#include <algorithm>
#include <cmath>
#include <list>

#include <QPointF>

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/PaintThrough.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/TexturePaintBase.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoPaintInteract.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace {
// The stroke's Transform: p' = center + translate + R(rotate) S(scale) (p - center).
struct StrokeTransform {
    double translate[2] = { 0., 0. };
    double rotateDegrees = 0.;
    double scale[2] = { 1., 1. };
    double center[2] = { 0., 0. };
};

// The Transform that takes the input as the paint-through view draws it, placed by identity, to
// where placed puts it. Both matrices are affine; the placement never skews, so the linear part
// is a rotation after a scale.
StrokeTransform
strokeTransformBetween(const PaintThrough::Matrix3& identityPlaced,
                       const PaintThrough::Matrix3& placed)
{
    const PaintThrough::Matrix3& a = identityPlaced;
    const double det = a[0] * a[4] - a[1] * a[3];
    PaintThrough::Matrix3 inv = { a[4] / det, -a[1] / det, 0., -a[3] / det, a[0] / det, 0., 0., 0., 1. };
    inv[2] = -(inv[0] * a[2] + inv[1] * a[5]);
    inv[5] = -(inv[3] * a[2] + inv[4] * a[5]);

    PaintThrough::Matrix3 t;
    for (int r = 0; r < 2; ++r) {
        for (int c = 0; c < 3; ++c) {
            t[r * 3 + c] = placed[r * 3] * inv[c] + placed[r * 3 + 1] * inv[3 + c] + placed[r * 3 + 2] * inv[6 + c];
        }
    }
    StrokeTransform out;
    PaintThrough::applyMatrix(identityPlaced, 0.5, 0.5, &out.center[0], &out.center[1]);
    out.translate[0] = t[0] * out.center[0] + t[1] * out.center[1] + t[2] - out.center[0];
    out.translate[1] = t[3] * out.center[0] + t[4] * out.center[1] + t[5] - out.center[1];
    const double tdet = t[0] * t[4] - t[1] * t[3];
    out.scale[0] = std::sqrt(t[0] * t[0] + t[3] * t[3]);
    out.scale[1] = (out.scale[0] > 0.) ? tdet / out.scale[0] : 0.;
    out.rotateDegrees = std::atan2(t[3], t[0]) * 180. / M_PI;

    return out;
}

// How a Reveal or Clone stroke whose Source is a paint-through input reads it: the placement and,
// in Static texture mode, the frame its Time Offset gives from the frame it is painted at, made
// absolute so that later edits and frame changes do not move it. A Clone from the Base takes that
// frame too, except at a zero relative offset: that reads the texture's own base, so restoring it
// matches what is under the paint.
RotoPaintInteract::SourceOverride
paintThroughSourceFor(const TexturePaintBase& node,
                      const RotoPaintInteractPtr& paint,
                      double sessionAspect,
                      double time)
{
    RotoPaintInteract::SourceOverride over;

    if ((paint->selectedTool != eRotoToolReveal) && (paint->selectedTool != eRotoToolClone)) {
        return over;
    }
    const KnobChoicePtr source = paint->sourceTypeChoice.lock();
    const int entry = source ? source->getValue() : 0;
    const int input = source ? node.sourceEntryToInput(entry) : -1;
    const bool readsBase = (paint->selectedTool == eRotoToolClone) && (entry == 1);
    if ((node.getTextureMode() == TexturePaintBase::eTextureModeStatic) && ((input >= 0) || readsBase)) {
        const KnobIntPtr offsetKnob = paint->timeOffsetSpinBox.lock();
        const KnobChoicePtr modeKnob = paint->timeOffsetModeChoice.lock();
        const int offset = offsetKnob ? offsetKnob->getValue() : 0;
        const bool absolute = modeKnob && (modeKnob->getValue() == 1);
        if ((input >= 0) || absolute || (offset != 0)) {
            over.timed = true;
            over.timeOffsetMode = 1;
            over.timeOffset = absolute ? offset : (int)std::floor(time + 0.5) - offset;
        }
    }
    if (input < 0) {
        return over;
    }

    const PaintThrough::Knobs through = node.getPaintThroughKnobs(input);
    over.placed = true;
    if (through.getProjection() == PaintThrough::eProjectionViewport) {
        const NodePtr bg = node.getNode()->getInput(input);
        const EffectInstancePtr effect = bg ? bg->getEffectInstance() : EffectInstancePtr();
        double inputAspect = PaintThrough::inputAspect(effect, time, ViewIdx(0));
        if (!(inputAspect > 0.)) {
            inputAspect = PaintThrough::projectFormatAspect(effect ? effect : node.getNode()->getEffectInstance());
        }
        if (!(inputAspect > 0.)) {
            inputAspect = sessionAspect;
        }
        const PaintThrough::Matrix3 identityPlaced = PaintThrough::placementToPaintSpace(PaintThrough::Placement(), inputAspect, sessionAspect);
        const PaintThrough::Matrix3 placed = PaintThrough::placementToPaintSpace(through.getPlacement(time), inputAspect, sessionAspect);
        const StrokeTransform transform = strokeTransformBetween(identityPlaced, placed);
        std::copy_n(transform.translate, 2, over.translate);
        std::copy_n(transform.scale, 2, over.scale);
        std::copy_n(transform.center, 2, over.center);
        over.rotateDegrees = transform.rotateDegrees;
    } else {
        const RectD bounds = USDTexturePaintView::paintSpaceBounds(sessionAspect);
        over.center[0] = (bounds.x1 + bounds.x2) / 2.;
        over.center[1] = (bounds.y1 + bounds.y2) / 2.;
    }

    return over;
}

bool
usesCloneOffset(int tool)
{
    return (tool == eRotoToolClone) || (tool == eRotoToolReveal);
}

bool
isBrushTool(RotoToolEnum tool)
{
    switch (tool) {
    case eRotoToolSolidBrush:
    case eRotoToolEraserBrush:
    case eRotoToolClone:
    case eRotoToolReveal:
    case eRotoToolBlur:
    case eRotoToolSharpen:
    case eRotoToolSmear:
    case eRotoToolDodge:
    case eRotoToolBurn:

        return true;
    default:

        return false;
    }
}

// The session knobs hold what they are given; the tolerance only absorbs a pose recomputed through
// another order of operations.
bool
nearlyEqual(double a,
            double b)
{
    return std::abs(a - b) <= 1e-9 * std::max(1., std::max(std::abs(a), std::abs(b)));
}

} // anonymous namespace

bool
USDTexturePaintInteract::sameCamera(const SceneRaster::ExplicitCamera& a,
                                    const SceneRaster::ExplicitCamera& b)
{
    for (int i = 0; i < 16; ++i) {
        if (!nearlyEqual(a.cameraToWorld[i], b.cameraToWorld[i])) {
            return false;
        }
    }

    return nearlyEqual(a.viewHeight, b.viewHeight) && nearlyEqual(a.aspect, b.aspect) && (a.orthographic == b.orthographic)
        && nearlyEqual(a.nearClip, b.nearClip) && nearlyEqual(a.farClip, b.farClip);
}

bool
USDTexturePaintInteract::isPaintBrushTool(int tool)
{
    return isBrushTool((RotoToolEnum)tool);
}

RotoLayerPtr
USDTexturePaintInteract::wouldReuseSession(const SceneRaster::ExplicitCamera& camera) const
{
    const RotoLayerPtr session = _session.lock();
    const RotoPaintInteractPtr paint = _node->getPaintInteract();
    if (!session || !paint) {
        return RotoLayerPtr();
    }
    SceneRaster::ExplicitCamera sessionCamera;
    const bool sameView = TexturePaintBase::getSessionCamera(session, &sessionCamera) && sameCamera(sessionCamera, camera);
    const bool sameModel = TexturePaintBase::getSessionPaintModel(session) == _node->getPaintModel();
    if (!sameView || !sameModel || ((int)paint->selectedTool != _sessionTool) || !acceptsStrokes(session)) {
        return RotoLayerPtr();
    }

    return session;
}

USDTexturePaintInteract::USDTexturePaintInteract(TexturePaintBase* node)
    : _node(node)
    , _session()
    , _sessionTool((int)eRotoToolSolidBrush)
    , _sessionPainted(false)
    , _penDown(false)
    , _strokeAspect(1.)
    , _strokeTime(0.)
{
}

USDTexturePaintInteract::~USDTexturePaintInteract()
{
}

double
USDTexturePaintInteract::brushSizeScale(int viewWidth,
                                        int viewHeight)
{
    const int longer = std::max(1, std::max(viewWidth, viewHeight));

    return (double)USDTexturePaintView::kPaintSpaceSize / (double)longer;
}

RotoLayerPtr
USDTexturePaintInteract::getCurrentSession() const
{
    const RotoLayerPtr session = _session.lock();

    return acceptsStrokes(session) ? session : RotoLayerPtr();
}

bool
USDTexturePaintInteract::isPainting() const
{
    if (_penDown) {
        return true;
    }
    const RotoPaintInteractPtr paint = _node->getPaintInteract();

    return paint && paint->isPaintStrokePending();
}

bool
USDTexturePaintInteract::acceptsStrokes(const RotoLayerPtr& session) const
{
    if (!session || TexturePaintBase::isSessionFrozen(session)) {
        return false;
    }
    const std::list<RotoLayerPtr> sessions = _node->getSessions();

    return std::find(sessions.begin(), sessions.end(), session) != sessions.end();
}

void
USDTexturePaintInteract::toPaintSpace(double u,
                                      double v,
                                      double* x,
                                      double* y) const
{
    USDTexturePaintView::viewToPaintSpace(_strokeAspect, u, v, x, y);
}

bool
USDTexturePaintInteract::penDown(const SceneRaster::ExplicitCamera& camera,
                                 int viewWidth,
                                 int viewHeight,
                                 double u,
                                 double v,
                                 double pressure,
                                 double timestamp,
                                 double time)
{
    if (_penDown) {
        (void)penUp();
    }
    const RotoPaintInteractPtr paint = _node->getPaintInteract();
    if (!paint || !isBrushTool(paint->selectedTool)) {
        return false;
    }

    // Before anything changes the node's hash, a new session included: the textures keep the
    // address renderers loaded.
    const bool froze = _node->freezeStroke();
    RotoLayerPtr session = wouldReuseSession(camera);
    if (!session && _session.lock()) {
        (void)closeSession(time);
    }
    if (!session) {
        session = _node->addSession(camera);
        if (!session) {
            if (froze) {
                _node->abandonStroke();
            }

            return false;
        }
        _session = session;
        _node->setOpenSession(session);
        _sessionTool = (int)paint->selectedTool;
        _sessionPainted = false;
    }

    _strokeAspect = camera.aspect;
    double x = 0.;
    double y = 0.;
    toPaintSpace(u, v, &x, &y);
    if (paint->hasPendingCloneSource && usesCloneOffset(paint->selectedTool)) {
        double sourceX = 0.;
        double sourceY = 0.;
        toPaintSpace(paint->pendingCloneSource.first, paint->pendingCloneSource.second, &sourceX, &sourceY);
        paint->cloneOffset = std::make_pair(sourceX - x, sourceY - y);
    }
    paint->hasPendingCloneSource = false;
    // The stroke's paint lands as it is painted, and the whole stroke once at pen-up.
    paint->strokeBeginEvaluates = false;
    const bool begun = paint->beginPaintStroke(session, QPointF(x, y), pressure, time, timestamp, brushSizeScale(viewWidth, viewHeight), paintThroughSourceFor(*_node, paint, camera.aspect, time));
    paint->strokeBeginEvaluates = true;
    if (!begun) {
        if (froze) {
            _node->abandonStroke();
        }

        return false;
    }
    _penDown = true;
    _sessionPainted = true;
    _strokeTime = time;
    _node->requestDirectPaint(session, time, ViewIdx(0), false);

    return true;
} // USDTexturePaintInteract::penDown

bool
USDTexturePaintInteract::setCloneSource(double u,
                                        double v)
{
    const RotoPaintInteractPtr paint = _node->getPaintInteract();
    if (_penDown || !paint || !usesCloneOffset(paint->selectedTool)) {
        return false;
    }
    paint->hasPendingCloneSource = true;
    paint->pendingCloneSource = std::make_pair(u, v);

    return true;
}

bool
USDTexturePaintInteract::getPendingCloneSource(double* u,
                                               double* v) const
{
    const RotoPaintInteractPtr paint = _node->getPaintInteract();
    if (!paint || !paint->hasPendingCloneSource || !usesCloneOffset(paint->selectedTool)) {
        return false;
    }
    *u = paint->pendingCloneSource.first;
    *v = paint->pendingCloneSource.second;

    return true;
}

bool
USDTexturePaintInteract::getCloneOffset(double* x,
                                        double* y) const
{
    const RotoPaintInteractPtr paint = _node->getPaintInteract();
    if (!paint || !usesCloneOffset(paint->selectedTool) || ((paint->cloneOffset.first == 0.) && (paint->cloneOffset.second == 0.))) {
        return false;
    }
    *x = paint->cloneOffset.first;
    *y = paint->cloneOffset.second;

    return true;
}

bool
USDTexturePaintInteract::penMotion(double u,
                                   double v,
                                   double pressure,
                                   double timestamp)
{
    const RotoPaintInteractPtr paint = _node->getPaintInteract();
    if (!_penDown || !paint) {
        return false;
    }
    double x = 0.;
    double y = 0.;
    toPaintSpace(u, v, &x, &y);
    if (!paint->continuePaintStroke(QPointF(x, y), pressure, timestamp)) {
        return false;
    }
    _node->requestDirectPaint(_session.lock(), _strokeTime, ViewIdx(0), false);

    return true;
}

bool
USDTexturePaintInteract::penUp()
{
    if (!_penDown) {
        return false;
    }
    _penDown = false;
    const RotoLayerPtr session = _session.lock();
    // A Direct stroke lands with its last paint; a Buffer one with the render its end evaluates.
    if (!session || (TexturePaintBase::getSessionPaintModel(session) != TexturePaintBase::ePaintModelDirect)) {
        _node->commitStroke(false);
    }
    if (const RotoPaintInteractPtr paint = _node->getPaintInteract()) {
        (void)paint->finishPaintStroke();
    }
    _node->requestDirectPaint(session, _strokeTime, ViewIdx(0), true);

    return true;
}

bool
USDTexturePaintInteract::closeSession(double time)
{
    (void)penUp();
    const RotoLayerPtr session = _session.lock();
    const bool painted = _sessionPainted;
    _session.reset();
    _node->setOpenSession(RotoLayerPtr());
    _sessionPainted = false;
    // A stroke still waiting for the previous one's render lands in the session later: the bake
    // only fills the tile cache, which the session's next render rebuilds if that stroke misses it.
    if (!painted || !acceptsStrokes(session)) {
        return false;
    }
    // Direct strokes are already in the texels, so closing leaves nothing to project.
    if (TexturePaintBase::getSessionPaintModel(session) == TexturePaintBase::ePaintModelDirect) {
        _node->releaseDirectPaintThrough(session, time, ViewIdx(0));

        return false;
    }

    return _node->enqueueSessionBake(session, time, ViewIdx(0));
}

void
USDTexturePaintInteract::onToolChanged(double time)
{
    const RotoPaintInteractPtr paint = _node->getPaintInteract();
    if (paint && _session.lock() && ((int)paint->selectedTool != _sessionTool)) {
        (void)closeSession(time);
    }
}

NATRON_NAMESPACE_EXIT
