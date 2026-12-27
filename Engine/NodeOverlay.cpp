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

#include "NodePrivate.h"

#include <QThread>

#include "Engine/EffectInstance.h"
#include "Engine/GraphEditRecorder.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeGuiI.h"

NATRON_NAMESPACE_ENTER


bool
Node::canHandleRenderScaleForOverlays() const
{
    return _imp->effect->canHandleRenderScaleForOverlays();
}


bool
Node::shouldDrawOverlay() const
{
    if (!hasOverlay() && !getCurveContext()) {
        return false;
    }

    if (!_imp->isPartOfProject) {
        return false;
    }

    if ( !isActivated() ) {
        return false;
    }

    if ( isNodeDisabled() ) {
        return false;
    }

    if ( getParentMultiInstance() ) {
        return false;
    }

    if ( !isSettingsPanelVisible() ) {
        return false;
    }

    if ( isSettingsPanelMinimized() ) {
        return false;
    }


    return true;
}


void
Node::setCurrentCursor(CursorEnum defaultCursor)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        nodeGui->setCurrentCursor(defaultCursor);
    }
}


bool
Node::setCurrentCursor(const QString& customCursorFilePath)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        return nodeGui->setCurrentCursor(customCursorFilePath);
    }

    return false;
}


bool
Node::getOverlayColor(double* r,
                      double* g,
                      double* b) const
{
    NodeGuiIPtr gui_i = getNodeGui();

    if (gui_i && gui_i->getOverlayColor(r, g, b)) {
        return true;
    }
    QMutexLocker k(&_imp->layoutMutex);
    if (!_imp->overlayColorSet) {
        return false;
    }
    *r = _imp->overlayColor[0];
    *g = _imp->overlayColor[1];
    *b = _imp->overlayColor[2];

    return true;
}

void
Node::setOverlayColor(double r,
                      double g,
                      double b)
{
    setLayoutFromGuiOverlayColor(true, r, g, b);
    NodeGuiIPtr gui_i = getNodeGui();
    if (gui_i) {
        gui_i->setOverlayColor(r, g, b);
    }
}

bool
Node::hasOverlayColor() const
{
    QMutexLocker k(&_imp->layoutMutex);

    return _imp->overlayColorSet;
}

void
Node::getStoredOverlayColor(double* r,
                            double* g,
                            double* b) const
{
    QMutexLocker k(&_imp->layoutMutex);

    *r = _imp->overlayColor[0];
    *g = _imp->overlayColor[1];
    *b = _imp->overlayColor[2];
}

void
Node::setLayoutFromGuiOverlayColor(bool hasColor,
                                   double r,
                                   double g,
                                   double b)
{
    {
        QMutexLocker k(&_imp->layoutMutex);

        _imp->overlayColorSet = hasColor;
        _imp->overlayColor[0] = hasColor ? r : 0.;
        _imp->overlayColor[1] = hasColor ? g : 0.;
        _imp->overlayColor[2] = hasColor ? b : 0.;
    }
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onNodeLayoutChanged(this);
    }
}

int
Node::getKnobGuiHeight(const std::string& knobName) const
{
    QMutexLocker k(&_imp->layoutMutex);
    const std::map<std::string, int>::const_iterator it = _imp->knobGuiHeights.find(knobName);

    return it == _imp->knobGuiHeights.end() ? 0 : it->second;
}

void
Node::setKnobGuiHeight(const std::string& knobName,
                       int height)
{
    {
        QMutexLocker k(&_imp->layoutMutex);
        if (height > 0) {
            _imp->knobGuiHeights[knobName] = height;
        } else {
            _imp->knobGuiHeights.erase(knobName);
        }
    }
    if (GraphEditRecorder::isActive()) {
        GraphEditRecorder::onNodeLayoutChanged(this);
    }
}

std::map<std::string, int>
Node::getKnobGuiHeights() const
{
    QMutexLocker k(&_imp->layoutMutex);

    return _imp->knobGuiHeights;
}

void
Node::setKnobGuiHeights(const std::map<std::string, int>& heights)
{
    QMutexLocker k(&_imp->layoutMutex);

    _imp->knobGuiHeights = heights;
}

void
Node::drawHostOverlay(double time,
                      const RenderScale& renderScale,
                      ViewIdx view)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        nodeGui->drawHostOverlay(time, renderScale, view);
    }
}


bool
Node::onOverlayPenDownDefault(double time,
                              const RenderScale& renderScale,
                              ViewIdx view,
                              const QPointF & viewportPos,
                              const QPointF & pos,
                              double pressure)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        return nodeGui->onOverlayPenDownDefault(time, renderScale, view, viewportPos, pos, pressure);
    }

    return false;
}


bool
Node::onOverlayPenDoubleClickedDefault(double time,
                                       const RenderScale& renderScale,
                                       ViewIdx view,
                                       const QPointF & viewportPos,
                                       const QPointF & pos)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        return nodeGui->onOverlayPenDoubleClickedDefault(time, renderScale, view, viewportPos, pos);
    }

    return false;
}


bool
Node::onOverlayPenMotionDefault(double time,
                                const RenderScale& renderScale,
                                ViewIdx view,
                                const QPointF & viewportPos,
                                const QPointF & pos,
                                double pressure)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        return nodeGui->onOverlayPenMotionDefault(time, renderScale, view, viewportPos, pos, pressure);
    }

    return false;
}


bool
Node::onOverlayPenUpDefault(double time,
                            const RenderScale& renderScale,
                            ViewIdx view,
                            const QPointF & viewportPos,
                            const QPointF & pos,
                            double pressure)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        return nodeGui->onOverlayPenUpDefault(time, renderScale, view, viewportPos, pos, pressure);
    }

    return false;
}


bool
Node::onOverlayKeyDownDefault(double time,
                              const RenderScale& renderScale,
                              ViewIdx view,
                              Key key,
                              KeyboardModifiers modifiers)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        return nodeGui->onOverlayKeyDownDefault(time, renderScale, view, key, modifiers);
    }

    return false;
}


bool
Node::onOverlayKeyUpDefault(double time,
                            const RenderScale& renderScale,
                            ViewIdx view,
                            Key key,
                            KeyboardModifiers modifiers)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        return nodeGui->onOverlayKeyUpDefault(time, renderScale, view, key, modifiers);
    }

    return false;
}


bool
Node::onOverlayKeyRepeatDefault(double time,
                                const RenderScale& renderScale,
                                ViewIdx view,
                                Key key,
                                KeyboardModifiers modifiers)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        return nodeGui->onOverlayKeyRepeatDefault(time, renderScale, view, key, modifiers);
    }

    return false;
}


bool
Node::onOverlayFocusGainedDefault(double time,
                                  const RenderScale& renderScale,
                                  ViewIdx view)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        return nodeGui->onOverlayFocusGainedDefault(time, renderScale, view);
    }

    return false;
}


bool
Node::onOverlayFocusLostDefault(double time,
                                const RenderScale& renderScale,
                                ViewIdx view)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        return nodeGui->onOverlayFocusLostDefault(time, renderScale, view);
    }

    return false;
}

void
Node::removePositionHostOverlay(KnobI* knob)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (nodeGui) {
        nodeGui->removePositionHostOverlay(knob);
    }
}


void
Node::addPositionInteract(const KnobDoublePtr& position,
                          const KnobBoolPtr& interactive)
{
    assert( QThread::currentThread() == qApp->thread() );
    if ( appPTR->isBackground() ) {
        return;
    }

    HostOverlayKnobsPositionPtr knobs = std::make_shared<HostOverlayKnobsPosition>();
    knobs->addKnob(position, HostOverlayKnobsPosition::eKnobsEnumerationPosition);
    if (interactive) {
        knobs->addKnob(interactive, HostOverlayKnobsPosition::eKnobsEnumerationInteractive);
    }
    NodeGuiIPtr nodeGui = getNodeGui();
    if (!nodeGui) {
        _imp->nativeOverlays.push_back(knobs);
    } else {
        nodeGui->addDefaultInteract(knobs);
    }
}

void
Node::addRectangleInteract(const KnobDoublePtr& bottomLeft,
                           const KnobDoublePtr& size,
                           const KnobBoolPtr& enable)
{
    assert(QThread::currentThread() == qApp->thread());

    HostOverlayKnobsRectanglePtr knobs = std::make_shared<HostOverlayKnobsRectangle>();
    knobs->addKnob(bottomLeft, HostOverlayKnobsRectangle::eKnobsEnumerationBottomLeft);
    knobs->addKnob(size, HostOverlayKnobsRectangle::eKnobsEnumerationSize);
    if (enable) {
        knobs->addKnob(enable, HostOverlayKnobsRectangle::eKnobsEnumerationEnable);
    }
    // Unlike the other host overlays this is kept in background mode too, so the declaration
    // can be checked without a GUI; it is never drawn there.
    NodeGuiIPtr nodeGui = getNodeGui();
    if (!nodeGui) {
        _imp->nativeOverlays.push_back(knobs);
    } else {
        nodeGui->addDefaultInteract(knobs);
    }
}

void
Node::addRampInteract(const KnobDoublePtr& point0,
                      const KnobDoublePtr& point1,
                      const KnobBoolPtr& interactive)
{
    assert(QThread::currentThread() == qApp->thread());

    HostOverlayKnobsRampPtr knobs = std::make_shared<HostOverlayKnobsRamp>();
    knobs->addKnob(point0, HostOverlayKnobsRamp::eKnobsEnumerationPoint0);
    knobs->addKnob(point1, HostOverlayKnobsRamp::eKnobsEnumerationPoint1);
    if (interactive) {
        knobs->addKnob(interactive, HostOverlayKnobsRamp::eKnobsEnumerationInteractive);
    }
    // Kept in background mode too, like the rectangle, so the declaration can be checked without
    // a GUI.
    NodeGuiIPtr nodeGui = getNodeGui();
    if (!nodeGui) {
        _imp->nativeOverlays.push_back(knobs);
    } else {
        nodeGui->addDefaultInteract(knobs);
    }
}

std::list<HostOverlayKnobsPtr>
Node::getPendingHostOverlays() const
{
    return _imp->nativeOverlays;
}

void
Node::addTransformInteract(const KnobDoublePtr& translate,
                           const KnobDoublePtr& scale,
                           const KnobBoolPtr& scaleUniform,
                           const KnobDoublePtr& rotate,
                           const KnobDoublePtr& skewX,
                           const KnobDoublePtr& skewY,
                           const KnobChoicePtr& skewOrder,
                           const KnobDoublePtr& center,
                           const KnobBoolPtr& invert,
                           const std::function<bool(double, Transform::Matrix3x3*)>& frame)
{
    assert( QThread::currentThread() == qApp->thread() );

    // Recorded before the background check: the roles and the knob set describe the node, and
    // a background run classifies the knobs the same way the GUI does.
    const std::pair<KnobDoublePtr, ValueRoleEnum> roles[] = {
        std::make_pair(translate, eValueRoleTranslate),
        std::make_pair(rotate, eValueRoleRotate),
        std::make_pair(scale, eValueRoleScale),
        std::make_pair(skewX, eValueRoleSkew),
        std::make_pair(skewY, eValueRoleSkew),
    };
    for (const std::pair<KnobDoublePtr, ValueRoleEnum>& role : roles) {
        if (role.first) {
            role.first->setValueRole(role.second);
        }
    }
    TransformInteractWeakKnobs interactKnobs;
    interactKnobs.translate = translate;
    interactKnobs.rotate = rotate;
    interactKnobs.scale = scale;
    interactKnobs.skewX = skewX;
    interactKnobs.skewY = skewY;
    interactKnobs.center = center;
    _imp->transformInteracts.push_back(interactKnobs);

    if ( appPTR->isBackground() ) {
        return;
    }

    HostOverlayKnobsTransformPtr knobs = std::make_shared<HostOverlayKnobsTransform>();
    knobs->addKnob(translate, HostOverlayKnobsTransform::eKnobsEnumerationTranslate);
    knobs->addKnob(scale, HostOverlayKnobsTransform::eKnobsEnumerationScale);
    if (scaleUniform) {
        knobs->addKnob(scaleUniform, HostOverlayKnobsTransform::eKnobsEnumerationUniform);
    }
    knobs->addKnob(rotate, HostOverlayKnobsTransform::eKnobsEnumerationRotate);
    knobs->addKnob(center, HostOverlayKnobsTransform::eKnobsEnumerationCenter);
    knobs->addKnob(skewX, HostOverlayKnobsTransform::eKnobsEnumerationSkewx);
    knobs->addKnob(skewY, HostOverlayKnobsTransform::eKnobsEnumerationSkewy);
    knobs->addKnob(skewOrder, HostOverlayKnobsTransform::eKnobsEnumerationSkewOrder);
    if (invert) {
        knobs->addKnob(invert, HostOverlayKnobsTransform::eKnobsEnumerationInvert);
    }
    knobs->setFrameGetter(frame);
    NodeGuiIPtr nodeGui = getNodeGui();
    if (!nodeGui) {
        _imp->nativeOverlays.push_back(knobs);
    } else {
        nodeGui->addDefaultInteract(knobs);
    }
}

bool
TransformInteractKnobs::isEmpty() const
{
    return !translate && !rotate && !scale && !skewX && !skewY && !center;
}

bool
TransformInteractKnobs::contains(const KnobI* knob) const
{
    return knob && ((translate.get() == knob) || (rotate.get() == knob) || (scale.get() == knob) || (skewX.get() == knob) || (skewY.get() == knob) || (center.get() == knob));
}

TransformInteractKnobs
Node::getTransformInteractKnobs(const KnobI* member) const
{
    for (const TransformInteractWeakKnobs& weak : _imp->transformInteracts) {
        TransformInteractKnobs knobs;
        knobs.translate = weak.translate.lock();
        knobs.rotate = weak.rotate.lock();
        knobs.scale = weak.scale.lock();
        knobs.skewX = weak.skewX.lock();
        knobs.skewY = weak.skewY.lock();
        knobs.center = weak.center.lock();
        if (!member || knobs.contains(member)) {
            return knobs;
        }
    }

    return TransformInteractKnobs();
}

void
Node::addCornerPinInteract(const KnobDoublePtr& from1,
                           const KnobDoublePtr& from2,
                           const KnobDoublePtr& from3,
                           const KnobDoublePtr& from4,
                           const KnobDoublePtr& to1,
                           const KnobDoublePtr& to2,
                           const KnobDoublePtr& to3,
                           const KnobDoublePtr& to4,
                           const KnobBoolPtr& enable1,
                           const KnobBoolPtr& enable2,
                           const KnobBoolPtr& enable3,
                           const KnobBoolPtr& enable4,
                           const KnobChoicePtr& overlayPoints,
                           const KnobBoolPtr& invert)
{
    assert( QThread::currentThread() == qApp->thread() );
    if ( appPTR->isBackground() ) {
        return;
    }
    HostOverlayKnobsCornerPinPtr knobs = std::make_shared<HostOverlayKnobsCornerPin>();
    knobs->addKnob(from1, HostOverlayKnobsCornerPin::eKnobsEnumerationFrom1);
    knobs->addKnob(from2, HostOverlayKnobsCornerPin::eKnobsEnumerationFrom2);
    knobs->addKnob(from3, HostOverlayKnobsCornerPin::eKnobsEnumerationFrom3);
    knobs->addKnob(from4, HostOverlayKnobsCornerPin::eKnobsEnumerationFrom4);

    knobs->addKnob(to1, HostOverlayKnobsCornerPin::eKnobsEnumerationTo1);
    knobs->addKnob(to2, HostOverlayKnobsCornerPin::eKnobsEnumerationTo2);
    knobs->addKnob(to3, HostOverlayKnobsCornerPin::eKnobsEnumerationTo3);
    knobs->addKnob(to4, HostOverlayKnobsCornerPin::eKnobsEnumerationTo4);

    knobs->addKnob(enable1, HostOverlayKnobsCornerPin::eKnobsEnumerationEnable1);
    knobs->addKnob(enable2, HostOverlayKnobsCornerPin::eKnobsEnumerationEnable2);
    knobs->addKnob(enable3, HostOverlayKnobsCornerPin::eKnobsEnumerationEnable3);
    knobs->addKnob(enable4, HostOverlayKnobsCornerPin::eKnobsEnumerationEnable4);

    knobs->addKnob(overlayPoints, HostOverlayKnobsCornerPin::eKnobsEnumerationOverlayPoints);

    if (invert) {
        knobs->addKnob(invert, HostOverlayKnobsCornerPin::eKnobsEnumerationInvert);
    }
    NodeGuiIPtr nodeGui = getNodeGui();
    if (!nodeGui) {
        _imp->nativeOverlays.push_back(knobs);
    } else {
        nodeGui->addDefaultInteract(knobs);
    }
}


void
Node::initializeHostOverlays()
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if (!nodeGui) {
        return;
    }
    for (std::list<HostOverlayKnobsPtr> ::iterator it = _imp->nativeOverlays.begin(); it != _imp->nativeOverlays.end(); ++it) {
        nodeGui->addDefaultInteract(*it);
    }
    _imp->nativeOverlays.clear();
}


bool
Node::hasOverlay() const
{
    if (!_imp->effect) {
        return false;
    }

    NodeGuiIPtr nodeGui = getNodeGui();
    if (nodeGui) {
        if ( nodeGui->hasHostOverlay() ) {
            return true;
        }
    }

    return _imp->effect->hasOverlay() || _imp->effect->hasOverlayDrawList();
}


bool
Node::hasHostOverlayForParam(const KnobI* knob) const
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if ( nodeGui && nodeGui->hasHostOverlayForParam(knob) ) {
        return true;
    }

    return false;
}


bool
Node::hasHostOverlay() const
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if ( nodeGui && nodeGui->hasHostOverlay() ) {
        return true;
    }

    return false;
}


void
Node::setCurrentViewportForHostOverlays(OverlaySupport* viewPort)
{
    NodeGuiIPtr nodeGui = getNodeGui();

    if ( nodeGui && nodeGui->hasHostOverlay() ) {
        nodeGui->setCurrentViewportForHostOverlays(viewPort);
    }
}

NATRON_NAMESPACE_EXIT

