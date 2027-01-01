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

#include "RetouchInteract.h"

#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Filter/Retouch.h"
#include "Engine/OverlayDrawListPen.h"
#include "Engine/OverlaySupport.h"
#include "Engine/PluginActionShortcut.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoLayer.h"
#include "Engine/RotoPoint.h"
#include "Engine/RotoStrokeItem.h"
#include "Engine/UndoCommand.h"

NATRON_NAMESPACE_ENTER

namespace {
class RetouchAddBrushCommand
    : public UndoCommand {
public:
    RetouchAddBrushCommand(const RotoCurveInteractPtr& interact,
                           const RotoStrokeItemPtr& stroke)
        : _interact(interact)
        , _stroke(stroke)
        , _layer(stroke->getParentLayer())
        , _index(_layer ? _layer->getChildIndex(stroke) : 0)
    {
        setText("Brush");
    }

    virtual void undo() OVERRIDE FINAL
    {
        RotoCurveInteractPtr interact = _interact.lock();
        if (interact) {
            interact->removeCurve(_stroke);
            interact->evaluate(true);
        }
    }

    virtual void redo() OVERRIDE FINAL
    {
        RotoCurveInteractPtr interact = _interact.lock();
        // The pen stroke itself is the first redo.
        if (interact && _redone) {
            interact->getCurveContext()->addItem(_layer, _index, _stroke, RotoItem::eSelectionReasonOverlayInteract);
            interact->evaluate(true);
        }
        _redone = true;
    }

private:
    std::weak_ptr<RotoCurveInteract> _interact;
    RotoStrokeItemPtr _stroke;
    RotoLayerPtr _layer;
    int _index;
    bool _redone = false;
};
} // anon namespace

struct RetouchInteract::MakeSharedEnabler
    : public RetouchInteract {
    MakeSharedEnabler(EffectInstance* host)
        : RetouchInteract(host)
    {
    }
};

RetouchInteract::RetouchInteract(EffectInstance* host)
    : RotoCurveInteract(host)
{
}

RetouchInteract::~RetouchInteract()
{
}

RetouchInteractPtr
RetouchInteract::create(EffectInstance* host)
{
    return std::make_shared<RetouchInteract::MakeSharedEnabler>(host);
}

void
RetouchInteract::createBrushToolbarKnobs(const KnobPagePtr& toolbar)
{
    EffectInstance* host = getHost();
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(host, tr(kRetouchUIParamBrushToolButtonLabel));
    group->setName(kRetouchUIParamBrushToolButton);
    group->setAsToolButton(true);
    group->setEvaluateOnChange(false);
    group->setSecretByDefault(true);
    group->setInViewerContextCanHaveShortcut(true);
    group->setIsPersistent(false);
    toolbar->addKnob(group);
    brushToolGroup = group;

    KnobButtonPtr tool = AppManager::createKnob<KnobButton>(host, tr(kRetouchUIParamDrawBrushActionLabel));
    tool->setName(kRetouchUIParamDrawBrushAction);
    tool->setHintToolTip(tr(kRetouchUIParamDrawBrushActionHint));
    tool->setCheckable(true);
    tool->setDefaultValue(true);
    tool->setSecretByDefault(true);
    tool->setEvaluateOnChange(false);
    tool->setIconLabel(NATRON_ICONS_PATH "lucide/brush.svg");
    tool->setIsPersistent(false);
    group->addKnob(tool);
    drawBrushAction = tool;
}

void
RetouchInteract::getBrushToolbarShortcuts(std::list<PluginActionShortcut>* shortcuts)
{
    shortcuts->push_back(PluginActionShortcut(kRetouchUIParamBrushToolButton, kRetouchUIParamBrushToolButtonLabel, Key_N));
}

bool
RetouchInteract::getRoleForGroup(const KnobGroupPtr& group,
                                 RotoRoleEnum* role) const
{
    if (group && (group == brushToolGroup.lock())) {
        *role = eRotoRolePaintBrush;

        return true;
    }

    return RotoCurveInteract::getRoleForGroup(group, role);
}

bool
RetouchInteract::getToolForAction(const KnobButtonPtr& action,
                                  RotoToolEnum* tool) const
{
    if (action && (action == drawBrushAction.lock())) {
        *tool = eRotoToolSolidBrush;

        return true;
    }

    return RotoCurveInteract::getToolForAction(action, tool);
}

void
RetouchInteract::removeCurves(const std::list<RotoDrawableItemPtr>& curves)
{
    for (std::list<RotoDrawableItemPtr>::const_iterator it = curves.begin(); it != curves.end(); ++it) {
        if (*it == _stroke) {
            _stroke.reset();
            break;
        }
    }
    RotoCurveInteract::removeCurves(curves);
}

void
RetouchInteract::appendPaintToolOverlaySignature(ContentHasher* hasher) const
{
    OverlaySupport* viewport = getHost()->getCurrentViewportForOverlays();
    KnobDoublePtr size = brushSizeKnob.lock();
    const bool shown = (selectedTool == eRotoToolSolidBrush) && viewport && size;
    hasher->appendBool(shown);
    if (!shown) {
        return;
    }
    hasher->appendDouble(size->getValue());
    double x, y;
    viewport->getCursorPosition(x, y);
    hasher->appendDouble(x);
    hasher->appendDouble(y);
    hasher->appendBool(viewport->getViewportRect().contains(x, y));
    hasher->appendDouble(mouseCenterOnSizeChange.x());
    hasher->appendDouble(mouseCenterOnSizeChange.y());
    hasher->appendDouble(lastMousePos.x());
    hasher->appendDouble(lastMousePos.y());
    const bool building = (state == eEventStateBuildingStroke) && _stroke;
    hasher->appendBool(building);
    if (building) {
        const double time = getCurveContext()->getTimelineCurrentTime();
        hasher->appendDouble(time);
        hasher->appendU64(_stroke->getGeometryGeneration());
        Transform::Matrix3x3 transform;
        _stroke->getTransformAtTime(time, &transform);
        const double m[9] = { transform.a, transform.b, transform.c, transform.d, transform.e, transform.f, transform.g, transform.h, transform.i };
        for (int i = 0; i < 9; ++i) {
            hasher->appendDouble(m[i]);
        }
    }
}

void
RetouchInteract::buildPaintToolOverlay(OverlayDrawListPen& pen,
                                       const std::pair<double, double>& /*pixelScale*/)
{
    if (selectedTool != eRotoToolSolidBrush) {
        return;
    }
    OverlaySupport* viewport = getHost()->getCurrentViewportForOverlays();
    KnobDoublePtr size = brushSizeKnob.lock();
    if (!viewport || !size) {
        return;
    }
    const bool building = (state == eEventStateBuildingStroke) && _stroke;
    // While painting the footprint follows the pen, as RotoPaint's does, since the viewer may not
    // have moved its cursor yet.
    QPointF centre;
    if (state == eEventStateDraggingBrushSize) {
        centre = mouseCenterOnSizeChange;
    } else if (building || (state == eEventStateDraggingCloneOffset)) {
        centre = lastMousePos;
    } else {
        double x, y;
        viewport->getCursorPosition(x, y);
        if (!viewport->getViewportRect().contains(x, y)) {
            return;
        }
        viewport->getCursorPositionInOverlay(x, y);
        centre = QPointF(x, y);
    }
    const double radius = size->getValue() / 2.;
    std::list<std::list<std::pair<Point, double>>> strokes;
    if (building) {
        _stroke->evaluateStroke(0, getCurveContext()->getTimelineCurrentTime(), &strokes);
    }
    pen.setSmoothLines(true);
    pen.setShadow(true);
    pen.lineWidth(1.5);
    pen.color(1., 1., 1., 1.);
    buildEllipse(pen, centre.x(), centre.y(), radius, radius);
    pen.color(.5, .5, .5, 1.);
    for (std::list<std::list<std::pair<Point, double>>>::const_iterator it = strokes.begin(); it != strokes.end(); ++it) {
        pen.begin(OverlayDrawListPen::eModeLineStrip);
        for (std::list<std::pair<Point, double>>::const_iterator p = it->begin(); p != it->end(); ++p) {
            pen.vertex(p->first.x, p->first.y);
        }
        pen.end();
    }
    pen.setShadow(false);
}

bool
RetouchInteract::onPaintToolPenDown(double /*time*/,
                                    const QPointF& pos,
                                    double pressure,
                                    double timestamp)
{
    if (selectedTool != eRotoToolSolidBrush) {
        return false;
    }
    if (isBrushSizeDragModifier()) {
        startBrushSizeDrag(pos);

        return true;
    }
    RotoCurveContextPtr context = getCurveContext();
    if (!context) {
        return false;
    }
    const std::string name = context->generateUniqueName(kRetouchBrushBaseName);
    _stroke = std::make_shared<RotoStrokeItem>(eRotoStrokeTypeSolid, context, name, RotoLayerPtr());
    startLifeTimeAtCurrentFrame(_stroke);
    // The host gives the stroke its retouch knobs here, as for a loaded one.
    context->onItemCreated(_stroke, false);
    RotoLayerPtr layer = context->getDeepestSelectedLayer();
    if (!layer) {
        layer = context->getOrCreateBaseLayer();
    }
    context->addItem(layer, 0, _stroke, RotoItem::eSelectionReasonOther);
    _stroke->appendPoint(true, RotoPoint(pos.x(), pos.y(), pressure, timestamp));
    lastMousePos = pos;
    state = eEventStateBuildingStroke;
    getHost()->setCurrentCursor(eCursorBlank);
    Retouch* retouch = dynamic_cast<Retouch*>(getHost());
    if (retouch) {
        retouch->setInteractiveDraft(true);
        retouch->requestStrokeRender();
    } else {
        context->evaluateChange_noIncrement();
    }

    return true;
}

bool
RetouchInteract::setPaintToolCursor(bool* redraw)
{
    if (selectedTool != eRotoToolSolidBrush) {
        return false;
    }
    getHost()->setCurrentCursor((state == eEventStateBuildingStroke) ? eCursorBlank : eCursorCross);
    // The overlay draws the brush outline at the cursor.
    *redraw = true;

    return true;
}

bool
RetouchInteract::onPaintStatePenMotion(const QPointF& pos,
                                       double pressure,
                                       double timestamp,
                                       double dx,
                                       double dy)
{
    if (dragBrushSize(brushSizeKnob.lock(), dx, dy)) {
        return true;
    }
    if ((state != eEventStateBuildingStroke) || !_stroke) {
        return false;
    }
    if (_stroke->appendPoint(false, RotoPoint(pos.x(), pos.y(), pressure, timestamp))) {
        lastMousePos = pos;
        Retouch* retouch = dynamic_cast<Retouch*>(getHost());
        if (retouch) {
            retouch->requestStrokeRender();
        } else {
            getCurveContext()->evaluateChange_noIncrement();
        }
    }

    return true;
}

bool
RetouchInteract::onPaintStatePenUp()
{
    if ((state != eEventStateBuildingStroke) || !_stroke) {
        return false;
    }
    RotoStrokeItemPtr stroke = _stroke;
    _stroke.reset();
    stroke->setStrokeFinished();
    if (stroke->getParentLayer()) {
        pushUndoCommand(new RetouchAddBrushCommand(shared_from_this(), stroke));
    }
    getHost()->setCurrentCursor(eCursorCross);
    Retouch* retouch = dynamic_cast<Retouch*>(getHost());
    if (retouch) {
        retouch->setInteractiveDraft(false);
    }
    getCurveContext()->evaluateChange();

    return true;
}

NATRON_NAMESPACE_EXIT
