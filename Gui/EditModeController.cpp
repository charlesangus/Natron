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

#include "EditModeController.h"

#include <cmath>
#include <cstddef>
#include <list>
#include <map>
#include <memory>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QApplication>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QCursor>
#include <QEvent>
#include <QGuiApplication>
#include <QKeyCombination>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QRect>
#include <QScreen>
#include <QScrollArea>
#include <QStyle>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWindow>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppManager.h"
#include "Engine/EditModeKind.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"

#include "Gui/ClickableLabel.h"
#include "Gui/ColorAdjustPanel.h"
#include "Gui/ColorKnobEditSession.h"
#include "Gui/ColorTrackballHud.h"
#include "Gui/ColorTrackballReveal.h"
#include "Gui/ColorTrackballTarget.h"
#include "Gui/ColorWheelWidget.h"
#include "Gui/DockablePanel.h"
#include "Gui/EditModeHoldTracker.h"
#include "Gui/EditModePieMenu.h"
#include "Gui/EditModePieModel.h"
#include "Gui/FloatingWidget.h"
#include "Gui/Gui.h"
#include "Gui/KnobGuiColor.h"
#include "Gui/KnobGuiContainerHelper.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/PropertiesBinWrapper.h"
#include "Gui/ValueModeDiscWidget.h"
#include "Gui/ViewerTab.h"

NATRON_NAMESPACE_ENTER

namespace {

const double kNeutralSaturation = 1e-9;
const int kWheelNotch = 120;
const int kEdgeWarpMargin = 8;
const int kMaxWarpSkips = 8;
// Colour values read in thousandths whatever the gear, the precision the wheel can be aimed at.
const int kColorHudDecimals = 3;

double
wrapDegrees(double d)
{
    d = std::fmod(d, 360.0);
    if (d < 0.0) {
        d += 360.0;
    }

    return d >= 360.0 ? d - 360.0 : d;
}

Qt::KeyboardModifiers
withoutKeypad(Qt::KeyboardModifiers modifiers)
{
    return modifiers & ~Qt::KeypadModifier;
}

KnobColorValue
neutralValue()
{
    return neutralGainValue(false);
}

} // namespace

ColorEditModeKeyAction
classifyColorEditModeKey(int key,
                         Qt::KeyboardModifiers modifiers,
                         bool strokeActive)
{
    ColorEditModeKeyAction result;
    Qt::KeyboardModifiers mods = withoutKeypad(modifiers);
    const bool ctrl = mods.testFlag(Qt::ControlModifier);
    const bool shift = mods.testFlag(Qt::ShiftModifier);
    const bool other = mods.testFlag(Qt::AltModifier) || mods.testFlag(Qt::MetaModifier);

    switch (key) {
    case Qt::Key_Escape:
    case Qt::Key_Return:
    case Qt::Key_Enter:
        result.action = eColorEditModeKeyAccept;

        return result;

    case Qt::Key_C:
    case Qt::Key_S:
    case Qt::Key_T:
    case Qt::Key_V:
        // Shift is allowed through: the user may already be holding it for the gear.
        if (!ctrl && !other) {
            result.action = eColorEditModeKeySetMode;
            result.mode = (key == Qt::Key_C) ? eColorEditModeC : (key == Qt::Key_S) ? eColorEditModeS
                : (key == Qt::Key_T)                                                ? eColorEditModeT
                                                                                    : eColorEditModeV;
        }

        return result;

    case Qt::Key_Up:
    case Qt::Key_Down:
        if (ctrl && !other) {
            result.action = (key == Qt::Key_Up) ? eColorEditModeKeyPreviousKnob : eColorEditModeKeyNextKnob;
        }

        return result;

    case Qt::Key_Z:
        if (ctrl && !other && !strokeActive) {
            result.action = shift ? eColorEditModeKeyRedo : eColorEditModeKeyUndo;
        }

        return result;

    case Qt::Key_Y:
        if (ctrl && !shift && !other && !strokeActive) {
            result.action = eColorEditModeKeyRedo;
        }

        return result;

    default:
        return result;
    }
} // classifyColorEditModeKey

Qt::KeyboardModifiers
colorEditModeModifiersAfterKey(int key,
                               bool press,
                               Qt::KeyboardModifiers reported)
{
    Qt::KeyboardModifier flag;

    switch (key) {
    case Qt::Key_Control:
        flag = Qt::ControlModifier;
        break;
    case Qt::Key_Shift:
        flag = Qt::ShiftModifier;
        break;
    case Qt::Key_Alt:
        flag = Qt::AltModifier;
        break;
    case Qt::Key_Meta:
        flag = Qt::MetaModifier;
        break;
    default:
        return reported;
    }

    return press ? (reported | flag) : (reported & ~flag);
}

int
stepColorKnobIndex(const std::vector<ColorKnobInfo>& knobs,
                   int current,
                   int direction)
{
    if (direction == 0) {
        return -1;
    }

    const int step = (direction > 0) ? 1 : -1;

    for (int i = current + step; (i >= 0) && (i < (int)knobs.size()); i += step) {
        if (knobs[i].visible && knobs[i].enabled) {
            return i;
        }
    }

    return -1;
}

int
takeColorEditModeWheelNotches(int* accumulator,
                              int angleDelta)
{
    if (!accumulator) {
        return 0;
    }
    if (((*accumulator > 0) && (angleDelta < 0)) || ((*accumulator < 0) && (angleDelta > 0))) {
        *accumulator = 0;
    }
    *accumulator += angleDelta;

    const int notches = *accumulator / kWheelNotch;

    *accumulator -= notches * kWheelNotch;

    return notches;
}

bool
colorEditModeFeedbackShowsCrosshair(Settings::EditModeFeedbackEnum feedback)
{
    return (feedback == Settings::eEditModeFeedbackCrosshairReveal) || (feedback == Settings::eEditModeFeedbackCrosshairOnly);
}

bool
colorEditModeFeedbackGraphicIsCursor(Settings::EditModeFeedbackEnum feedback)
{
    return feedback == Settings::eEditModeFeedbackWidgetCursor;
}

bool
colorEditModeReturnPointer(const QPoint& target)
{
    QCursor::setPos(target);

    return (QCursor::pos() - target).manhattanLength() <= 1;
}

ColorEditModeFeedbackState
colorEditModeFeedbackState(Settings::EditModeFeedbackEnum feedback,
                           bool engaged,
                           bool strokeActive)
{
    ColorEditModeFeedbackState state;

    if (!engaged) {
        return state;
    }
    state.crosshair = colorEditModeFeedbackShowsCrosshair(feedback);
    if (colorEditModeFeedbackGraphicIsCursor(feedback)) {
        state.graphicShown = true;
        state.graphicFollowsPointer = !strokeActive;
    } else if (feedback == Settings::eEditModeFeedbackCrosshairReveal) {
        state.graphicShown = strokeActive;
    }
    state.blankCursor = state.graphicShown;
    state.hudBlockFollowsPointer = !state.graphicShown;

    return state;
}

void
colorEditModeSyncPointerHud(ColorTrackballPointerHud& hud,
                            const ColorEditModeFeedbackState& state,
                            const ColorTrackballRevealLabels& labels,
                            const ColorTrackballHudState& hudState,
                            const QPoint& globalPointer)
{
    if (!state.hudBlockFollowsPointer) {
        hud.hide();

        return;
    }
    hud.setContent(labels, hudState);
    hud.followCursorTo(globalPointer);
    if (!hud.isVisible()) {
        hud.show();
        hud.raise();
    }
}

ColorEditModeFeedbackSwitch::ColorEditModeFeedbackSwitch()
    : _feedback(Settings::eEditModeFeedbackCrosshairReveal)
    , _pending(false)
    , _pendingFeedback(Settings::eEditModeFeedbackCrosshairReveal)
{
}

bool
ColorEditModeFeedbackSwitch::offer(Settings::EditModeFeedbackEnum latest,
                                   bool strokeActive)
{
    _pending = true;
    _pendingFeedback = latest;
    if (strokeActive && (latest != Settings::eEditModeFeedbackCrosshairOnly)) {
        return false;
    }

    return strokeEnded();
}

bool
ColorEditModeFeedbackSwitch::strokeEnded()
{
    if (!_pending) {
        return false;
    }
    _pending = false;

    const bool changed = (_pendingFeedback != _feedback);

    _feedback = _pendingFeedback;

    return changed;
}

ColorEditModeOverrideCursor::ColorEditModeOverrideCursor(Qt::CursorShape shape)
    : _shape(shape)
    , _held(false)
{
}

ColorEditModeOverrideCursor::~ColorEditModeOverrideCursor()
{
    setHeld(false);
}

void
ColorEditModeOverrideCursor::setHeld(bool held)
{
    if (held == _held) {
        return;
    }
    // Without an application there is no stack left to restore.
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        _held = false;

        return;
    }
    _held = held;
    if (held) {
        QGuiApplication::setOverrideCursor(QCursor(_shape));
    } else {
        QGuiApplication::restoreOverrideCursor();
    }
}

ColorEditModeCursors::ColorEditModeCursors()
    : _crosshair(Qt::CrossCursor)
    , _blank(Qt::BlankCursor)
    , _hand(Qt::PointingHandCursor)
{
}

ColorEditModeCursors::~ColorEditModeCursors()
{
    sync(false, false, false);
}

void
ColorEditModeCursors::sync(bool crosshair,
                           bool blank,
                           bool hand)
{
    // Popping always takes the top entry, so whatever sits above a cursor that changes comes
    // off first and goes back on afterwards.
    const bool crosshairChanges = (crosshair != _crosshair.isHeld());
    const bool blankChanges = crosshairChanges || (blank != _blank.isHeld());

    if (blankChanges && _hand.isHeld()) {
        _hand.setHeld(false);
    }
    if (crosshairChanges && _blank.isHeld()) {
        _blank.setHeld(false);
    }
    _crosshair.setHeld(crosshair);
    _blank.setHeld(blank);
    _hand.setHeld(hand);
}

ColorEditModeStroke::ColorEditModeStroke()
    : _start(neutralValue())
    , _startHue(0.0)
    , _dx(0.0)
    , _dy(0.0)
    , _axisLock()
{
}

void
ColorEditModeStroke::begin(const KnobColorValue& start,
                           double rememberedHueDegrees)
{
    _start = start;
    _startHue = rememberedHueDegrees;
    _dx = 0.0;
    _dy = 0.0;
    _axisLock.restart();
}

void
ColorEditModeStroke::addMove(double dx,
                             double dy,
                             double gearFactor)
{
    _axisLock.filterMove(&dx, &dy);
    _dx += dx * gearFactor;
    _dy += dy * gearFactor;
}

void
ColorEditModeStroke::setAxisLock(bool engaged)
{
    _axisLock.setEngaged(engaged, &_dx, &_dy);
}

double
ColorEditModeStroke::hueTravelDegrees(ColorEditModeEnum mode,
                                      const TrackballRates& rates) const
{
    return (mode == eColorEditModeS) ? _dx * rates.hueDegreesPerPixel : 0.0;
}

ChromaEditResult
ColorEditModeStroke::evaluate(ColorEditModeEnum mode,
                              ColorKnobRoleEnum role,
                              const LumaBasis& basis,
                              const TrackballRates& rates) const
{
    // Rotating a neutral start does nothing, so on its own the hue travel would be lost for
    // the whole stroke; advancing the remembered hue by it makes the saturation the same
    // stroke grows point the way the hue axis has been dragged.
    const double hue = wrapDegrees(_startHue + hueTravelDegrees(mode, rates));

    return editModeEdit(mode, role, basis, _start, _dx, _dy, 1.0, rates, hue);
}

double
ColorEditModeStroke::rememberedHueAfter(ColorEditModeEnum mode,
                                        ColorKnobRoleEnum role,
                                        const LumaBasis& basis,
                                        const KnobColorValue& value,
                                        const TrackballRates& rates) const
{
    PlanePoint p = toPlane(role, basis, value);

    if (p.valid && (planeSaturation(p) > kNeutralSaturation)) {
        return planeHue(p);
    }

    return wrapDegrees(_startHue + hueTravelDegrees(mode, rates));
}

namespace {
std::map<Gui*, EditModeController*>&
editModeControllers()
{
    static std::map<Gui*, EditModeController*> controllers;

    return controllers;
}
} // namespace

namespace {
// dynamic_cast rather than QObject::findChild: PropertiesBinWrapper has no Q_OBJECT of its own,
// so it has no distinct meta-object for findChild to match against.
bool
windowHoldsPropertiesBinOrViewer(QWidget* window)
{
    if (!window) {
        return false;
    }

    const QList<QWidget*> children = window->findChildren<QWidget*>();

    for (QList<QWidget*>::const_iterator it = children.begin(); it != children.end(); ++it) {
        if (dynamic_cast<PropertiesBinWrapper*>(*it) || dynamic_cast<ViewerTab*>(*it)) {
            return true;
        }
    }

    return false;
}

bool
isOnAnyScreen(const QPoint& p)
{
    return QGuiApplication::screenAt(p) != 0;
}
} // namespace

// Created with no parent, as a window of its own that follows the cursor; deleted with the controller.
ColorTrackballPointerHud*
EditModeController::ensurePointerHud()
{
    if (!_pointerHud) {
        _pointerHud = new ColorTrackballPointerHud();
        _pointerHud->hide();
    }

    return _pointerHud.data();
}

void
EditModeController::showChrome()
{
    // The HUD's own visibility follows applyFeedback() and exit(); only the window border is
    // done here.
    if (!_gui) {
        return;
    }
    _highlightFrames.push_back(QPointer<WindowHighlightFrame>(new WindowHighlightFrame(_gui)));

    const std::list<FloatingWidget*> floatingWindows = _gui->getFloatingWindows();

    for (std::list<FloatingWidget*>::const_iterator it = floatingWindows.begin(); it != floatingWindows.end(); ++it) {
        if (windowHoldsPropertiesBinOrViewer(*it)) {
            _highlightFrames.push_back(QPointer<WindowHighlightFrame>(new WindowHighlightFrame(*it)));
        }
    }
}

void
EditModeController::hideChrome()
{
    for (std::size_t i = 0; i < _highlightFrames.size(); ++i) {
        delete _highlightFrames[i].data();
    }
    _highlightFrames.clear();
}

static ColorTrackballHudLevelEnum
hudLevelForHintDisplay(Settings::EditModeHintDisplayEnum display)
{
    switch (display) {
    case Settings::eEditModeHintDisplayBasic:
        return eColorTrackballHudLevelBasic;
    case Settings::eEditModeHintDisplayAdvanced:
        return eColorTrackballHudLevelAdvanced;
    case Settings::eEditModeHintDisplayExpert:
        return eColorTrackballHudLevelExpert;
    }

    return eColorTrackballHudLevelBasic;
}

ColorTrackballHudState
EditModeController::hudState() const
{
    ColorTrackballHudState state;

    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();

    state.mode = _colorMode;
    // Set before the target fills in, which formats its value for the gear.
    state.gear = _gear;
    state.strokeActive = _strokeActive;
    state.level = settings ? hudLevelForHintDisplay(settings->getEditModeHintDisplay()) : eColorTrackballHudLevelBasic;
    if (_target) {
        _target->fillHudState(&state);
    }
    state.endOfListMessage = _endOfListMessage;

    return state;
}

void
EditModeController::updateHud()
{
    if (!_engaged) {
        return;
    }

    const ColorTrackballHudState state = hudState();

    if (_pointerHud) {
        _pointerHud->setState(state);
    }
    if (_reveal) {
        _reveal->setHudState(state);
    }
}

EditModeController*
EditModeController::existingFor(Gui* gui)
{
    std::map<Gui*, EditModeController*>& controllers = editModeControllers();
    std::map<Gui*, EditModeController*>::iterator it = gui ? controllers.find(gui) : controllers.end();

    return (it != controllers.end()) ? it->second : 0;
}

EditModeController*
EditModeController::instanceFor(Gui* gui)
{
    if (!gui) {
        return 0;
    }

    std::map<Gui*, EditModeController*>& controllers = editModeControllers();
    std::map<Gui*, EditModeController*>::iterator it = controllers.find(gui);

    if (it != controllers.end()) {
        return it->second;
    }

    EditModeController* controller = new EditModeController(gui);

    controllers[gui] = controller;
    // Keyed on the Gui's address, so the entry must go before that address can be reused.
    QObject::connect(gui, &QObject::destroyed, [gui]() {
        std::map<Gui*, EditModeController*>& controllers = editModeControllers();
        std::map<Gui*, EditModeController*>::iterator it = controllers.find(gui);

        if (it != controllers.end()) {
            delete it->second;
            controllers.erase(it);
        }
    });

    return controller;
}

bool
ColorEditModeRightClickTail::consume(QEvent::Type type,
                                     Qt::MouseButton button)
{
    switch (type) {
    case QEvent::MouseButtonRelease:
        if (_release && (button == Qt::RightButton)) {
            _release = false;

            return true;
        }
        break;
    case QEvent::ContextMenu:
        if (_menu) {
            _menu = false;

            return true;
        }
        break;
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
    case QEvent::KeyPress:
        _release = false;
        _menu = false;
        break;
    default:
        break;
    }

    return false;
}

EditModeController::EditModeController(Gui* gui)
    : QObject(0)
    , _gui(gui)
    , _engaged(false)
    , _target()
    , _targetObjects()
    , _targetConnections()
    , _colorMode(eColorEditModeC)
    , _rememberedHue(0.0)
    , _gear(1.0)
    , _axisLock(false)
    , _editStates()
    , _strokeActive(false)
    , _heldButtons(Qt::NoButton)
    , _lastPos()
    , _warpPending(false)
    , _warpTarget()
    , _warpSkips(0)
    , _grabWidget()
    , _grabbed()
    , _wheelAccumulator(0)
    , _swallowedKeys()
    , _rightClickTail()
    , _passThrough()
    , _labelPassThrough(false)
    , _overLabel(false)
    , _labelEventWidget()
    , _labelEventType(QEvent::None)
    , _labelEventPos()
    , _labelEventButtons(Qt::NoButton)
    , _labelEventPassed(false)
    , _feedback()
    , _cursors()
    , _pointerPos()
    , _strokeStartPos()
    , _pointerHud()
    , _reveal()
    , _revealFollowing(false)
    , _highlightFrames()
    , _endOfListMessage()
    , _holdTracker()
    , _pieMenu()
    , _pieOpen(false)
    , _pieSticky(false)
    , _pieConnections()
{
    // Driven by the signals rather than called from each place that emits them, so every
    // emitter keeps the HUD and the highlight frames current without knowing about them.
    QObject::connect(this, &EditModeController::engagedChanged, this, [this](bool engaged) {
        if (engaged) {
            showChrome();
        } else {
            hideChrome();
        }
    });
    QObject::connect(this, &EditModeController::stateChanged, this, [this]() {
        syncReveal();
    });
    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();

    if (settings) {
        QObject::connect(settings.get(), &Settings::settingChanged, this, [this](KnobI*) {
            if (offerFeedbackSetting()) {
                applyFeedback();
            } else if (_engaged) {
                // The hint display level or the rotate direction may have changed; either
                // reshapes the block, the pills and the ruler.
                syncReveal();
            }
        });
    }
    QObject::connect(this, &EditModeController::knobListEndReached, this, [this](int direction) {
        _endOfListMessage = (direction < 0) ? tr("First knob.") : tr("Last knob.");
        updateHud();
    });
}

EditModeController::~EditModeController()
{
    // The Gui is going away, so its main window may already be half torn down: only the
    // filter is removed, nothing is pushed or repainted.
    QCoreApplication* app = QCoreApplication::instance();

    if ((_engaged || _pieOpen || _rightClickTail.isArmed()) && app) {
        app->removeEventFilter(this);
    }
    for (std::size_t i = 0; i < _targetConnections.size(); ++i) {
        QObject::disconnect(_targetConnections[i]);
    }
    for (std::size_t i = 0; i < _pieConnections.size(); ++i) {
        QObject::disconnect(_pieConnections[i]);
    }
    hideChrome();
    delete _pointerHud.data();
    delete _reveal.data();
    delete _pieMenu.data();
}

EditModeTarget*
EditModeController::getEditModeTarget() const
{
    if (!_target) {
        return 0;
    }
    for (std::size_t i = 0; i < _targetObjects.size(); ++i) {
        if (!_targetObjects[i]) {
            return 0;
        }
    }

    return _target.get();
}

// A knob change made from inside a target call can destroy one of the target's KnobGuis, and
// onTargetGone() then drops _target; every call into the target holds this copy so the target
// and its edit session outlive the call that is still running on them.
std::shared_ptr<EditModeTarget>
EditModeController::pinTarget() const
{
    return getEditModeTarget() ? _target : std::shared_ptr<EditModeTarget>();
}

ColorEditModeTarget*
EditModeController::getColorTarget() const
{
    return dynamic_cast<ColorEditModeTarget*>(getEditModeTarget());
}

KnobGuiColor*
EditModeController::getTarget() const
{
    ColorEditModeTarget* target = getColorTarget();

    return target ? target->getColorKnobGui() : 0;
}

DockablePanel*
EditModeController::getTargetPanel() const
{
    EditModeTarget* target = getEditModeTarget();

    return target ? target->getPanel() : 0;
}

void
EditModeController::setGrabWidget(QWidget* widget)
{
    _grabWidget = widget;
}

void
EditModeController::setPassThroughShortcuts(const QList<QKeySequence>& shortcuts)
{
    _passThrough = shortcuts;
}

KnobColorValue
EditModeController::getLiveValue() const
{
    ColorEditModeTarget* target = getColorTarget();

    return target ? target->getLiveValue() : neutralValue();
}

void
EditModeController::getTargetPosition(int* n,
                                      int* count) const
{
    if (n) {
        *n = 0;
    }
    if (count) {
        *count = 0;
    }

    EditModeTarget* target = getEditModeTarget();
    DockablePanel* panel = getTargetPanel();

    if (!_engaged || !target || !panel) {
        return;
    }

    KnobGui* current = target->getKnobGui();
    std::vector<KnobGui*> knobs = orderedEditModeKnobs(panel, current);
    int legal = 0;
    int position = 0;

    for (std::size_t i = 0; i < knobs.size(); ++i) {
        KnobIPtr knob = knobs[i]->getKnob();

        if (knobs[i] == current) {
            position = legal + 1;
        } else if (!isEditModeKnobEditable(knob) || knobs[i]->isSecretRecursive()) {
            continue;
        }
        ++legal;
    }
    if (n) {
        *n = position;
    }
    if (count) {
        *count = legal;
    }
}

void
EditModeController::setGear(double gearFactor)
{
    if (gearFactor == _gear) {
        return;
    }
    _gear = gearFactor;
    Q_EMIT stateChanged();
}

void
EditModeController::setAxisLock(bool engaged)
{
    if (engaged == _axisLock) {
        return;
    }
    _axisLock = engaged;
    if (std::shared_ptr<EditModeTarget> target = pinTarget()) {
        target->setStrokeAxisLock(engaged);
    }
    if (_strokeActive) {
        Q_EMIT stateChanged();
    }
}

void
EditModeController::setMode(ColorEditModeEnum mode)
{
    ColorEditModeTarget* target = getColorTarget();
    bool changed = (mode != _colorMode);

    _colorMode = mode;
    if (target && target->setMode(mode)) {
        changed = true;
    }
    if (target) {
        rememberEditState(*target);
    }
    if (changed) {
        Q_EMIT stateChanged();
    }
}

void
EditModeController::rememberEditState(const EditModeTarget& target)
{
    EditModeEditState state;

    if (!target.getEditState(&state)) {
        return;
    }
    for (std::map<KnobIWPtr, EditModeEditState, std::owner_less<KnobIWPtr>>::iterator it = _editStates.begin(); it != _editStates.end();) {
        if (it->first.expired()) {
            it = _editStates.erase(it);
        } else {
            ++it;
        }
    }

    const std::vector<KnobGui*> knobGuis = target.getEditStateKnobGuis();

    for (std::size_t i = 0; i < knobGuis.size(); ++i) {
        KnobIPtr knob = knobGuis[i] ? knobGuis[i]->getKnob() : KnobIPtr();

        if (knob) {
            _editStates[KnobIWPtr(knob)] = state;
        }
    }
}

bool
EditModeController::findEditState(const EditModeTarget& target,
                                  EditModeEditState* state) const
{
    const std::vector<KnobGui*> knobGuis = target.getEditStateKnobGuis();

    for (std::size_t i = 0; i < knobGuis.size(); ++i) {
        KnobIPtr knob = knobGuis[i] ? knobGuis[i]->getKnob() : KnobIPtr();

        if (!knob) {
            continue;
        }

        std::map<KnobIWPtr, EditModeEditState, std::owner_less<KnobIWPtr>>::const_iterator it = _editStates.find(KnobIWPtr(knob));

        if (it != _editStates.end()) {
            *state = it->second;

            return true;
        }
    }

    return false;
}

void
EditModeController::clearTarget()
{
    for (std::size_t i = 0; i < _targetConnections.size(); ++i) {
        QObject::disconnect(_targetConnections[i]);
    }
    _targetConnections.clear();

    EditModeTarget* target = getEditModeTarget();

    if (target) {
        if (ColorEditModeTarget* colour = dynamic_cast<ColorEditModeTarget*>(target)) {
            _colorMode = colour->getMode();
            _rememberedHue = colour->getRememberedHue();
        }
        target->detach();
    }
    _target.reset();
    _targetObjects.clear();
}

void
EditModeController::onTargetGone()
{
    // One of the target's KnobGuis or its panel is being destroyed: its edit session has
    // already ended the stroke or is about to, so nothing is pushed from here and nothing is
    // called on the target.
    for (std::size_t i = 0; i < _targetConnections.size(); ++i) {
        QObject::disconnect(_targetConnections[i]);
    }
    _targetConnections.clear();
    _target.reset();
    _targetObjects.clear();
    _strokeActive = false;
    exit();
}

void
EditModeController::setTarget(const std::shared_ptr<EditModeTarget>& target)
{
    // The outgoing knob is left exactly as it is, with nothing restored.
    clearTarget();
    // A successful switch reaches a real knob, so whatever end-of-list message the previous
    // step may have left standing no longer describes the HUD's new target.
    _endOfListMessage.clear();
    _target = target;

    ColorEditModeTarget* colour = dynamic_cast<ColorEditModeTarget*>(target.get());

    if (colour) {
        colour->setMode(_colorMode);
        colour->setRememberedHue(_rememberedHue);
    }

    EditModeEditState remembered;

    if (findEditState(*target, &remembered)) {
        target->setEditState(remembered);
        if (colour) {
            _colorMode = colour->getMode();
        }
    }

    const std::vector<KnobGui*> knobGuis = target->getKnobGuis();

    for (std::size_t i = 0; i < knobGuis.size(); ++i) {
        _targetObjects.push_back(QPointer<KnobGui>(knobGuis[i]));
        _targetConnections.push_back(QObject::connect(knobGuis[i], &QObject::destroyed, this, [this]() {
            onTargetGone();
        }));

        KnobIPtr knob = knobGuis[i]->getKnob();
        KnobSignalSlotHandlerPtr handler = knob ? knob->getSignalSlotHandler() : KnobSignalSlotHandlerPtr();

        if (handler) {
            // A stroke's own pushes are reported by moveStroke() already; this covers every
            // other change to the knob, such as an undo or an edit from elsewhere.
            _targetConnections.push_back(QObject::connect(handler.get(), &KnobSignalSlotHandler::valueChanged, this, [this](ViewSpec, int, int) {
                if (!_strokeActive) {
                    Q_EMIT stateChanged();
                }
            }));
        }
        _targetConnections.push_back(QObject::connect(knobGuis[i], &KnobGui::dimensionsFoldedChanged, this, [this](bool) {
            onTargetFoldChanged();
        }));
    }

    DockablePanel* panel = target->getPanel();

    if (panel) {
        _targetConnections.push_back(QObject::connect(panel, &QObject::destroyed, this, [this]() {
            onTargetGone();
        }));
        _targetConnections.push_back(QObject::connect(panel, &DockablePanel::closeChanged, this, [this](bool closed) {
            if (closed) {
                exit();
            }
        }));
    }

    // Brings the knob into view without unfolding it or opening its adjust panel, which
    // reshuffles the panel under the user; dimension locks work on a folded knob too.
    target->attach();
    target->syncFoldState();
}

void
EditModeController::onTargetFoldChanged()
{
    std::shared_ptr<EditModeTarget> target = _target;

    if (!target || !target->syncFoldState()) {
        return;
    }
    Q_EMIT stateChanged();
}

bool
EditModeController::engage(const KnobGuiColorPtr& target)
{
    if (!target || !target->hasAdjustPanel()) {
        return false;
    }
    if (_engaged && (getTarget() == target.get())) {
        return true;
    }

    return engage(std::make_shared<ColorEditModeTarget>(target));
}

bool
EditModeController::engage(const std::shared_ptr<EditModeTarget>& target)
{
    if (!target || !target->getKnobGui()) {
        return false;
    }

    endStroke();
    if (!_engaged) {
        offerFeedbackSetting();
        _colorMode = eColorEditModeC;
    }
    setTarget(target);
    if (!_engaged) {
        _engaged = true;
        _pointerPos = QCursor::pos();
        applyFeedback();
        _heldButtons = Qt::NoButton;
        _wheelAccumulator = 0;
        _swallowedKeys.clear();
        _warpPending = false;
        QCoreApplication* app = QCoreApplication::instance();

        if (app) {
            app->installEventFilter(this);
        }
        Q_EMIT engagedChanged(true);
    }
    Q_EMIT stateChanged();

    return true;
}

void
EditModeController::exit()
{
    if (!_engaged) {
        return;
    }
    endStroke();
    _engaged = false;
    _labelPassThrough = false;
    _overLabel = false;
    _labelEventWidget.clear();
    clearTarget();
    tearDown();
    Q_EMIT engagedChanged(false);
    Q_EMIT stateChanged();
}

// Gives back everything the mode holds on the application, so no way out of it can leave the
// pointer grabbed, the app-wide filter eating keys or an override cursor pushed. A right-click
// exit keeps the filter until its release and menu request are eaten.
void
EditModeController::tearDown()
{
    _heldButtons = Qt::NoButton;
    releaseStrokeGrab();

    // The touched knob is left exactly as the user left it; only the hints go away.
    if (_pointerHud) {
        _pointerHud->hide();
    }
    if (!_rightClickTail.isArmed() && !_pieOpen) {
        if (QCoreApplication* app = QCoreApplication::instance()) {
            app->removeEventFilter(this);
        }
    }
    applyFeedback();
}

EditModeKnobSelection*
EditModeController::knobSelection() const
{
    if (_knobSelection) {
        return _knobSelection.data();
    }

    ColorKnobTouchTracker* tracker = _gui ? ColorKnobTouchTracker::instanceFor(_gui) : 0;

    return tracker ? tracker->getSelection() : 0;
}

// A selection left behind would pull the next Ctrl+E back to the knob the user stepped away from.
void
EditModeController::carrySelection(KnobGui* knobGui)
{
    EditModeKnobSelection* selection = knobSelection();

    if (selection && selection->selectedKnob() && !selection->selectKnob(knobGui)) {
        selection->clear();
    }
}

bool
EditModeController::stepKnob(int direction)
{
    std::shared_ptr<EditModeTarget> target = pinTarget();

    if (!_engaged || !target || !getTargetPanel()) {
        return false;
    }
    endStroke();
    if (_target != target) {
        return false;
    }

    DockablePanel* panel = getTargetPanel();

    if (!panel) {
        return false;
    }

    KnobGui* currentKnob = target->getKnobGui();
    std::vector<KnobGui*> knobs = orderedEditModeKnobs(panel, currentKnob);
    std::vector<ColorKnobInfo> infos;
    int current = -1;

    infos.reserve(knobs.size());
    for (std::size_t i = 0; i < knobs.size(); ++i) {
        KnobIPtr knob = knobs[i]->getKnob();
        ColorKnobInfo info;

        info.scriptName = knob ? knob->getName() : std::string();
        info.enabled = isEditModeKnobEditable(knob);
        info.visible = !knobs[i]->isSecretRecursive();
        infos.push_back(info);
        if (knobs[i] == currentKnob) {
            current = (int)i;
        }
    }

    {
        const int part = nextAvailableEditModeKnobPart(currentKnob, target->getEditModePart() + direction, direction);

        if (part >= 0) {
            if (std::shared_ptr<EditModeTarget> partTarget = makeEditModePartTarget(currentKnob, part)) {
                setTarget(partTarget);
                carrySelection(partTarget->getKnobGui());
                Q_EMIT stateChanged();

                return true;
            }
        }
    }

    int next = stepColorKnobIndex(infos, current, direction);

    if (next < 0) {
        Q_EMIT knobListEndReached(direction > 0 ? 1 : -1);

        return false;
    }

    std::shared_ptr<EditModeTarget> nextTarget;

    const int nextParts = editModeKnobPartCount(knobs[next]);

    // A parts provider is entered whole going forward; only a broken knob starts on its first axis.
    if ((nextParts > 0) && ((direction < 0) || !dynamic_cast<EditModePartsProvider*>(knobs[next]))) {
        nextTarget = makeEditModePartTarget(knobs[next], nextAvailableEditModeKnobPart(knobs[next], (direction < 0) ? (nextParts - 1) : 0, direction));
    }
    if (!nextTarget) {
        nextTarget = makeEditModeTarget(knobs[next]);
    }

    if (!nextTarget) {
        return false;
    }
    setTarget(nextTarget);
    carrySelection(nextTarget->getKnobGui());
    Q_EMIT stateChanged();

    return true;
}

void
EditModeController::grabForStroke()
{
    QWidget* grabber = _grabWidget.data();

    if (!grabber || !grabber->isVisible()) {
        grabber = _gui;
    }
    if (!grabber || !grabber->isVisible()) {
        return;
    }
    grabber->grabMouse();
    _grabbed = grabber;
}

void
EditModeController::releaseStrokeGrab()
{
    QPointer<QWidget> grabbed = _grabbed;

    // Cleared first, so the UngrabMouse this release may send is not read as a lost grab.
    _grabbed = 0;
    if (grabbed && (QWidget::mouseGrabber() == grabbed.data())) {
        grabbed->releaseMouse();
    }
}

void
EditModeController::beginStroke()
{
    std::shared_ptr<EditModeTarget> target = pinTarget();

    if (!target || !target->beginStroke() || (_target != target)) {
        return;
    }
    target->setStrokeAxisLock(_axisLock);
    _strokeActive = true;
    Q_EMIT stateChanged();
}

bool
EditModeController::warpNearScreenEdge(const QPointF& globalPos)
{
    QPoint p = globalPos.toPoint();
    QScreen* screen = QGuiApplication::screenAt(p);

    if (!screen) {
        return false;
    }

    // Only an edge with no other screen beyond it stops the pointer; across a border between
    // two monitors it carries on by itself.
    const int m = kEdgeWarpMargin;

    if (isOnAnyScreen(p + QPoint(-m, 0)) && isOnAnyScreen(p + QPoint(m, 0)) && isOnAnyScreen(p + QPoint(0, -m)) && isOnAnyScreen(p + QPoint(0, m))) {
        return false;
    }

    QPoint centre = screen->geometry().center();

    QCursor::setPos(screen, centre);
    // Where the platform refuses to move the pointer (Wayland), pos() still reports where it
    // was, and waiting for a move that lands on the centre would stall the stroke.
    if ((QCursor::pos(screen) - centre).manhattanLength() > 1) {
        return false;
    }
    _warpPending = true;
    _warpTarget = centre;
    _warpSkips = 0;
    _lastPos = QPointF(centre);
    followPointer(centre);

    return true;
}

void
EditModeController::moveStroke(const QPointF& globalPos,
                               Qt::KeyboardModifiers modifiers,
                               bool spontaneous)
{
    if (spontaneous && _warpPending) {
        // Moves queued before the warp still carry pre-warp positions; measured against the
        // centre they would read as a jump back across the screen.
        if ((globalPos.toPoint() - _warpTarget).manhattanLength() > 2) {
            if (++_warpSkips < kMaxWarpSkips) {
                return;
            }
        }
        _warpPending = false;
        _lastPos = globalPos;

        return;
    }

    const double dx = globalPos.x() - _lastPos.x();
    const double dy = globalPos.y() - _lastPos.y();

    _lastPos = globalPos;
    setGear(gear(modifiers.testFlag(Qt::ControlModifier), modifiers.testFlag(Qt::ShiftModifier)));
    setAxisLock(modifiers.testFlag(Qt::AltModifier));
    if (!_strokeActive || ((dx == 0.0) && (dy == 0.0))) {
        return;
    }

    std::shared_ptr<EditModeTarget> target = pinTarget();

    if (!target) {
        return;
    }
    target->moveStroke(dx, dy, _gear);
    if (spontaneous) {
        warpNearScreenEdge(globalPos);
    }
    Q_EMIT stateChanged();
}

void
EditModeController::endStroke()
{
    if (!_strokeActive) {
        return;
    }
    _strokeActive = false;
    _warpPending = false;

    std::shared_ptr<EditModeTarget> target = pinTarget();

    if (target) {
        target->endStroke();
    }
    if (_feedback.strokeEnded()) {
        applyFeedback();
    }
    Q_EMIT stateChanged();
}

// For a stroke whose release went somewhere this filter never saw. The stroke so far is kept as
// its own undo step and the mode stays engaged.
void
EditModeController::endStrokeWithoutRelease()
{
    if (_heldButtons == Qt::NoButton) {
        return;
    }
    _heldButtons = Qt::NoButton;
    endStroke();
    releaseStrokeGrab();
}

// Offers the feedback preference to the switch. True when the feedback in effect changed.
bool
EditModeController::offerFeedbackSetting()
{
    SettingsPtr settings = appPTR ? appPTR->getCurrentSettings() : SettingsPtr();

    if (!settings) {
        return false;
    }

    return _feedback.offer(settings->getEditModeFeedback(), _strokeActive);
}

// Brings the cursor, the graphic and the hints in line with the feedback in effect. The
// override cursors are held or let go to match the wanted state rather than pushed per call,
// so calling this any number of times, from any path, leaves their stack balanced.
void
EditModeController::applyFeedback()
{
    syncReveal();
}

// Created with no parent, as a window of its own; deleted with the controller.
ColorTrackballReveal*
EditModeController::ensureReveal()
{
    if (!_reveal) {
        _reveal = new ColorTrackballReveal();
        _reveal->hide();
    }

    return _reveal.data();
}

// Brings the override cursors and the mode graphic in line with the feedback, the engaged and
// stroke state, the mode and the live value. Runs on every stateChanged and from
// applyFeedback(), so the stroke's start and end and every exit path pass through it.
void
EditModeController::syncReveal()
{
    // The pie stands in for the crosshair, the hints and the graphic while it is up.
    const ColorEditModeFeedbackState state = _pieOpen ? ColorEditModeFeedbackState() : colorEditModeFeedbackState(_feedback.getFeedback(), _engaged, _strokeActive);
    std::shared_ptr<EditModeTarget> target = pinTarget();

    _cursors.sync(state.crosshair, state.blankCursor, _overLabel && _engaged && !_strokeActive && !_pieOpen);
    syncPointerHud(state, target);
    if (!state.graphicShown || !target) {
        if (_reveal) {
            _reveal->hide();
        }
        _revealFollowing = false;

        return;
    }

    ColorTrackballReveal* reveal = ensureReveal();

    reveal->setGear(_gear);
    reveal->setRulerCompact(colorEditModeFeedbackGraphicIsCursor(_feedback.getFeedback()));
    target->syncReveal(reveal, _strokeActive);
    reveal->getValueDisc()->setCompact(state.graphicFollowsPointer);
    reveal->setHudState(hudState());

    // Placed on the press point when a stroke brings it up, and on the pointer whenever it
    // starts following; frozen in between.
    const bool wasShown = reveal->isVisible();

    if (!wasShown || (state.graphicFollowsPointer && !_revealFollowing)) {
        reveal->centreOn(_pointerPos);
    }
    _revealFollowing = state.graphicFollowsPointer;
    if (!wasShown) {
        reveal->show();
        reveal->raise();
    }
}

void
EditModeController::syncPointerHud(const ColorEditModeFeedbackState& state,
                                   const std::shared_ptr<EditModeTarget>& target)
{
    if (!state.hudBlockFollowsPointer) {
        if (_pointerHud) {
            _pointerHud->hide();
        }

        return;
    }

    const ColorTrackballRevealLabels labels = target ? target->directionLabels() : ColorTrackballRevealLabels();

    colorEditModeSyncPointerHud(*ensurePointerHud(), state, labels, hudState(), _pointerPos);
}

void
EditModeController::followPointer(const QPoint& globalPos)
{
    _pointerPos = globalPos;
    if (_pointerHud && _pointerHud->isVisible()) {
        _pointerHud->followCursorTo(_pointerPos);
    }
    if (_reveal && _revealFollowing && _reveal->isVisible()) {
        _reveal->centreOn(_pointerPos);
    }
}

bool
EditModeController::leaveForModalWidget()
{
    if (!QApplication::activeModalWidget()) {
        return false;
    }
    exit();

    return true;
}

bool
EditModeController::isPassThroughLabel(QObject* watched)
{
    KnobClickableLabel* label = qobject_cast<KnobClickableLabel*>(watched);
    KnobGuiPtr knobGui = label ? label->getKnobGui() : KnobGuiPtr();

    return knobGui && !knobGui->isViewerUIKnob();
}

bool
EditModeController::moveToLabelKnob(KnobGui* knobGui)
{
    if (!_engaged || !EditModeKnobSelection::canSelect(knobGui)) {
        return false;
    }

    std::shared_ptr<EditModeTarget> current = pinTarget();

    if (current && (current->getKnobGui() == knobGui)) {
        return true;
    }
    if (KnobGuiColor* color = dynamic_cast<KnobGuiColor*>(knobGui)) {
        return engage(std::dynamic_pointer_cast<KnobGuiColor>(color->shared_from_this()));
    }

    return engage(makeEditModeTarget(knobGui));
}

void
EditModeController::setOverLabel(bool overLabel)
{
    if (overLabel == _overLabel) {
        return;
    }
    _overLabel = overLabel;
    syncReveal();
}

static bool
getLabelEventSignature(QObject* watched,
                       QEvent* event,
                       QPoint* globalPos,
                       Qt::MouseButtons* buttons)
{
    if (!watched || !watched->isWidgetType()) {
        return false;
    }
    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
    case QEvent::MouseMove:
    case QEvent::MouseButtonRelease: {
        QMouseEvent* e = static_cast<QMouseEvent*>(event);

        *globalPos = editModeEventGlobalPosition(watched, e).toPoint();
        *buttons = e->buttons();

        return true;
    }
    case QEvent::ContextMenu:
        *globalPos = static_cast<QWidget*>(watched)->mapToGlobal(static_cast<QContextMenuEvent*>(event)->pos());
        *buttons = Qt::NoButton;

        return true;
    default:
        return false;
    }
}

// Qt hands a pointer or menu event a widget ignores on to each of its ancestors in turn, as a
// copy. A label ignores most of its presses, so a copy reaching its row or panel is still the
// label's, and must neither start a stroke nor take the hand cursor away.
bool
EditModeController::passLabelEvent(QObject* watched,
                                   QEvent* event)
{
    QPoint globalPos;
    Qt::MouseButtons buttons = Qt::NoButton;
    QWidget* widget = getLabelEventSignature(watched, event, &globalPos, &buttons) ? static_cast<QWidget*>(watched) : 0;
    QWidget* label = _labelEventWidget.data();

    if (widget && label && (widget != label) && widget->isAncestorOf(label) && (event->type() == _labelEventType) && (globalPos == _labelEventPos) && (buttons == _labelEventButtons)) {
        return _labelEventPassed;
    }

    const bool passed = decideLabelEvent(watched, event);

    // Only the copies Qt makes straight after the label's event count, never a later event.
    if (widget && isPassThroughLabel(watched)) {
        _labelEventWidget = widget;
        _labelEventType = event->type();
        _labelEventPos = globalPos;
        _labelEventButtons = buttons;
        _labelEventPassed = passed;
    } else if (widget) {
        _labelEventWidget.clear();
    }

    return passed;
}

// Lets a gesture begun on a knob label run as it does with the mode off, so the label's click,
// drag and menu keep working; every other press is still a stroke.
bool
EditModeController::decideLabelEvent(QObject* watched,
                                     QEvent* event)
{
    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick: {
        QMouseEvent* e = static_cast<QMouseEvent*>(event);

        // A first button decides afresh: a drag's release goes to the drag, never here.
        if (e->buttons() == e->button()) {
            _labelPassThrough = (_heldButtons == Qt::NoButton) && !_strokeActive && isPassThroughLabel(watched);
        }

        return _labelPassThrough;
    }
    case QEvent::MouseMove: {
        QMouseEvent* e = static_cast<QMouseEvent*>(event);

        if (_labelPassThrough && (e->buttons() == Qt::NoButton)) {
            _labelPassThrough = false;
        }
        if (_heldButtons == Qt::NoButton) {
            setOverLabel(isPassThroughLabel(watched));
        }

        return _labelPassThrough;
    }
    case QEvent::MouseButtonRelease: {
        if (!_labelPassThrough) {
            return false;
        }
        if (static_cast<QMouseEvent*>(event)->buttons() == Qt::NoButton) {
            _labelPassThrough = false;
        }

        return true;
    }
    case QEvent::Enter:
        if (isPassThroughLabel(watched)) {
            setOverLabel(true);
        }

        return false;
    case QEvent::Leave:
        if (isPassThroughLabel(watched)) {
            setOverLabel(false);
        }

        return false;
    case QEvent::ContextMenu:
        return isPassThroughLabel(watched);
    // A drag's release ends inside the drag manager and never reaches this filter.
    case QEvent::Drop:
        _labelPassThrough = false;

        return false;
    // A label drag runs its own event loop and may take the pointer from the application
    // for a while; that is not the user leaving. Once no button is held, the drag is over.
    case QEvent::UngrabMouse:
    case QEvent::ApplicationDeactivate:
    case QEvent::ApplicationStateChange:
        if (QGuiApplication::mouseButtons() == Qt::NoButton) {
            _labelPassThrough = false;
        }

        return _labelPassThrough;
    default:
        return false;
    }
} // EditModeController::decideLabelEvent

bool
EditModeController::handleMousePress(QObject* watched,
                                     QMouseEvent* e)
{
    const bool first = (_heldButtons == Qt::NoButton);

    if (first && (e->button() == Qt::RightButton)) {
        _rightClickTail.arm();
        exit();

        return true;
    }
    _heldButtons |= e->button();
    if (!first) {
        return true;
    }
    _lastPos = editModeEventGlobalPosition(watched, e);
    _pointerPos = _lastPos.toPoint();
    _strokeStartPos = _pointerPos;
    _warpPending = false;
    setGear(gear(e->modifiers().testFlag(Qt::ControlModifier), e->modifiers().testFlag(Qt::ShiftModifier)));
    setAxisLock(e->modifiers().testFlag(Qt::AltModifier));
    grabForStroke();
    beginStroke();

    return true;
}

bool
EditModeController::handleMouseMove(QObject* watched,
                                    QMouseEvent* e)
{
    const QPoint pos = editModeEventGlobalPosition(watched, e).toPoint();

    if (_warpPending && (_heldButtons == Qt::NoButton) && e->spontaneous()) {
        // Moves queued before the release's warp back still carry the drag's end.
        if (((pos - _warpTarget).manhattanLength() > 2) && (++_warpSkips < kMaxWarpSkips)) {
            return true;
        }
        _warpPending = false;
    }
    // Mid-stroke, moves queued before an edge warp still carry pre-warp positions; the stroke
    // drops them, and following them would pull the pointer windows back to the edge.
    if (!(_warpPending && e->spontaneous() && ((pos - _warpTarget).manhattanLength() > 2))) {
        followPointer(pos);
    }
    if (_heldButtons == Qt::NoButton) {
        // Buttons held since before the mode was engaged belong to a drag some widget started;
        // it must still see the rest of it, or it is left stuck mid-drag.
        return e->buttons() == Qt::NoButton;
    }
    if (e->spontaneous() && (e->buttons() == Qt::NoButton)) {
        // The release went somewhere this filter never saw it.
        endStrokeWithoutRelease();

        return true;
    }
    moveStroke(editModeEventGlobalPosition(watched, e), e->modifiers(), e->spontaneous());

    return true;
}

bool
EditModeController::handleMouseRelease(QMouseEvent* e)
{
    if (!(_heldButtons & e->button())) {
        return false;
    }
    _heldButtons &= ~e->button();
    if (_heldButtons == Qt::NoButton) {
        const bool stroked = _strokeActive;

        endStroke();
        releaseStrokeGrab();
        // The pointer goes back to where the stroke began, so the next stroke starts on the
        // graphic it just used. Where the platform refuses (Wayland) it stays where it is.
        if (stroked && (QCursor::pos() != _strokeStartPos) && colorEditModeReturnPointer(_strokeStartPos)) {
            _lastPos = QPointF(_strokeStartPos);
            _warpPending = true;
            _warpTarget = _strokeStartPos;
            _warpSkips = 0;
            followPointer(_strokeStartPos);
        }
    }

    return true;
}

bool
EditModeController::handleWheel(QWheelEvent* e)
{
    if (!withoutKeypad(e->modifiers()).testFlag(Qt::ControlModifier)) {
        return true;
    }

    QPoint delta = e->angleDelta();
    int notches = takeColorEditModeWheelNotches(&_wheelAccumulator, (delta.y() != 0) ? delta.y() : delta.x());

    // Scrolling up moves up the panel, to the previous knob.
    while (notches != 0) {
        if (!stepKnob(notches > 0 ? -1 : 1)) {
            _wheelAccumulator = 0;
            break;
        }
        notches += (notches > 0) ? -1 : 1;
    }

    return true;
}

bool
colorEditModeShortcutOverrideAccepted(int key,
                                      Qt::KeyboardModifiers modifiers,
                                      const QList<QKeySequence>& passThrough)
{
    QKeyCombination combination(withoutKeypad(modifiers), Qt::Key(key));

    for (QList<QKeySequence>::const_iterator it = passThrough.begin(); it != passThrough.end(); ++it) {
        if ((it->count() == 1) && ((*it)[0] == combination)) {
            return false;
        }
    }

    return true;
}

bool
EditModeController::isPassThrough(const QKeyEvent* e) const
{
    return !colorEditModeShortcutOverrideAccepted(e->key(), e->modifiers(), _passThrough);
}

bool
EditModeController::handleShortcutOverride(QKeyEvent* e)
{
    if (isPassThrough(e)) {
        return false;
    }
    // Accepting the override is what keeps an application shortcut on the same key (Undo in
    // the Edit menu, a node graph action) from firing; the key press that follows is then
    // delivered as a plain key event for handleKeyPress to act on.
    e->accept();

    return true;
}

void
undoOnEditModePanel(DockablePanel* panel,
                    bool redo)
{
    if (!panel) {
        return;
    }
    if (redo) {
        panel->onRedoPressed();
    } else {
        panel->onUndoClicked();
    }
}

void
EditModeController::undoOnTargetPanel(bool redo)
{
    // Straight to the target's own panel stack: the Edit menu's Undo follows whichever stack
    // was last made active, which hovering the node graph or a viewer quietly changes.
    std::shared_ptr<EditModeTarget> target = pinTarget();

    if (!target) {
        return;
    }
    target->undoBetweenStrokes(redo);
    Q_EMIT stateChanged();
}

bool
EditModeController::handleKeyPress(QKeyEvent* e)
{
    if (isPassThrough(e)) {
        return false;
    }

    const int key = e->key();
    Qt::KeyboardModifiers mods = colorEditModeModifiersAfterKey(key, true, e->modifiers());

    setGear(gear(mods.testFlag(Qt::ControlModifier), mods.testFlag(Qt::ShiftModifier)));
    setAxisLock(mods.testFlag(Qt::AltModifier));
    _swallowedKeys.insert(key);

    ColorEditModeKeyAction action = classifyColorEditModeKey(key, mods, _strokeActive);

    switch (action.action) {
    case eColorEditModeKeySwallow:
    case eColorEditModeKeySetMode:
        // The mode keys and the dimension or member keys belong to the target: C, S, T, V on a
        // colour knob, Q/W/E/R/A on a lone value knob, Q/W/E/R/T and 1/2/A in a transform group.
        if (std::shared_ptr<EditModeTarget> target = pinTarget()) {
            KnobGui* before = target->getKnobGui();

            if (target->handleKey(key, mods, _strokeActive)) {
                EditModeEditState remembered;

                // A transform group's member switch lands on a knob of its own, which keeps
                // its own lock.
                if ((target->getKnobGui() != before) && findEditState(*target, &remembered)) {
                    target->setEditState(remembered);
                }
                rememberEditState(*target);
                if (ColorEditModeTarget* colour = dynamic_cast<ColorEditModeTarget*>(target.get())) {
                    _colorMode = colour->getMode();
                }
                Q_EMIT stateChanged();
            }
        }
        break;
    case eColorEditModeKeyAccept:
        if (!e->isAutoRepeat()) {
            exit();
        }
        break;
    case eColorEditModeKeyPreviousKnob:
        stepKnob(-1);
        break;
    case eColorEditModeKeyNextKnob:
        stepKnob(1);
        break;
    case eColorEditModeKeyUndo:
        undoOnTargetPanel(false);
        break;
    case eColorEditModeKeyRedo:
        undoOnTargetPanel(true);
        break;
    }

    return true;
}

bool
EditModeController::handleKeyRelease(QKeyEvent* e)
{
    const int key = e->key();
    Qt::KeyboardModifiers mods = colorEditModeModifiersAfterKey(key, false, e->modifiers());

    setGear(gear(mods.testFlag(Qt::ControlModifier), mods.testFlag(Qt::ShiftModifier)));
    setAxisLock(mods.testFlag(Qt::AltModifier));
    if (e->isAutoRepeat()) {
        return _swallowedKeys.count(key) > 0;
    }

    // A key pressed before the mode was engaged (the engaging shortcut's own keys) still gets
    // its release, so no widget is left believing it is held.
    return _swallowedKeys.erase(key) > 0;
}

EditModeHoldTracker*
EditModeController::getHoldTracker()
{
    if (!_holdTracker) {
        _holdTracker = new EditModeHoldTracker(this);
    }

    return _holdTracker.data();
}

EditModePieMenu*
EditModeController::getPieMenu() const
{
    return _pieMenu.data();
}

bool
EditModeController::openPie(const QPoint& centre,
                            const QPoint& pointer)
{
    if (_pieOpen) {
        return true;
    }

    DockablePanel* panel = 0;
    KnobPagePtr page;
    KnobGui* current = 0;

    if (_engaged) {
        std::shared_ptr<EditModeTarget> target = pinTarget();

        if (!target) {
            return false;
        }
        panel = target->getPanel();
        current = target->getKnobGui();

        KnobIPtr knob = current ? current->getKnob() : KnobIPtr();

        page = knob ? knob->getTopLevelPage() : KnobPagePtr();
    } else {
        for (QWidget* w = QApplication::widgetAt(centre); w && !panel; w = w->parentWidget()) {
            panel = qobject_cast<DockablePanel*>(w);
        }
        if (!panel) {
            panel = topmostNodePanel(_gui);
        }
        if (panel) {
            KnobPageGuiPtr pageGui = panel->getCurrentPage();

            page = pageGui ? pageGui->pageKnob.lock() : KnobPagePtr();
        }
    }
    if (!panel) {
        return false;
    }

    return openPie(buildEditModePie(panel, page), panel, centre, pointer, current);
}

bool
EditModeController::openPie(const EditModePieEntry& root,
                            QWidget* owner,
                            const QPoint& centre,
                            const QPoint& pointer,
                            KnobGui* current)
{
    if (_pieOpen) {
        return true;
    }
    if (!root.hasChildren()) {
        return false;
    }
    endStrokeWithoutRelease();
    endStroke();
    if (!_pieMenu) {
        _pieMenu = new EditModePieMenu();
        QObject::connect(_pieMenu.data(), &HotboxMenu::picked, this, [this](int id) {
            const EditModePieEntry* entry = _pieMenu ? _pieMenu->getPieEntry(id) : 0;

            if (!entry) {
                cancelPie();

                return;
            }

            const EditModePieEntry picked = *entry;

            cancelPie();
            pickPieEntry(picked);
        });
        QObject::connect(_pieMenu.data(), &HotboxMenu::cancelled, this, [this]() {
            cancelPie();
        });
    }
    _pieOpen = true;
    _pieSticky = false;
    _pointerPos = centre;
    if (!_engaged) {
        if (QCoreApplication* app = QCoreApplication::instance()) {
            app->installEventFilter(this);
        }
    }
    if (owner) {
        _pieConnections.push_back(QObject::connect(owner, &QObject::destroyed, this, [this]() {
            cancelPie();
        }));
        if (DockablePanel* panel = qobject_cast<DockablePanel*>(owner)) {
            _pieConnections.push_back(QObject::connect(panel, &DockablePanel::closeChanged, this, [this](bool closed) {
                if (closed) {
                    cancelPie();
                }
            }));
        }
    }
    const int currentPart = (_target && current && (_target->getKnobGui() == current)) ? _target->getEditModePart() : -1;

    _pieMenu->open(root, centre, current, currentPart);
    if (pointer != centre) {
        _pointerPos = pointer;
        _pieMenu->trackPointer(pointer);
    }
    Q_EMIT stateChanged();

    return true;
} // EditModeController::openPie

void
EditModeController::cancelPie()
{
    if (!_pieOpen) {
        return;
    }
    _pieOpen = false;
    _pieSticky = false;
    for (std::size_t i = 0; i < _pieConnections.size(); ++i) {
        QObject::disconnect(_pieConnections[i]);
    }
    _pieConnections.clear();
    if (_pieMenu) {
        _pieMenu->hide();
    }
    if (!_engaged && !_rightClickTail.isArmed()) {
        if (QCoreApplication* app = QCoreApplication::instance()) {
            app->removeEventFilter(this);
        }
    }
    Q_EMIT stateChanged();
}

void
EditModeController::pickPieEntry(const EditModePieEntry& entry)
{
    KnobGuiPtr knob = entry.knob.lock();

    if (!knob) {
        return;
    }
    if (_engaged) {
        EditModeTarget* target = getEditModeTarget();

        if (target && entry.holds(target->getKnobGui(), target->getEditModePart())) {
            return;
        }
    }

    std::shared_ptr<EditModeTarget> target = (entry.part >= 0) ? makeEditModePartTarget(knob.get(), entry.part) : makeEditModeTarget(knob.get());

    if (target && engage(target)) {
        carrySelection(target->getKnobGui());
    }
}

EditModeController::PieReleaseEnum
EditModeController::releasePie()
{
    if (!_pieOpen || _pieSticky || !_pieMenu) {
        return ePieReleaseHandled;
    }
    if (!_pieMenu->getLitEntry() && _pieMenu->isPointerOnCentre()) {
        if (_pieMenu->getDepth() > 0) {
            _pieSticky = true;

            return ePieReleaseHandled;
        }
        cancelPie();

        return ePieReleaseCentre;
    }
    if (_pieMenu->activateLit() == HotboxMenu::eActivateDescended) {
        _pieSticky = true;
    }

    return ePieReleaseHandled;
}

bool
EditModeController::handlePieEvent(QObject* watched,
                                   QEvent* event)
{
    switch (event->type()) {
    case QEvent::MouseMove: {
        const QPoint globalPos = editModeEventGlobalPosition(watched, static_cast<QMouseEvent*>(event)).toPoint();

        _pointerPos = globalPos;
        if (_pieMenu) {
            _pieMenu->trackPointer(globalPos);
        }

        return true;
    }
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick: {
        if (QApplication::activeModalWidget()) {
            cancelPie();

            return false;
        }

        QMouseEvent* e = static_cast<QMouseEvent*>(event);

        if (e->button() != Qt::LeftButton) {
            // The right button's release and the menu request it brings must not reach the
            // widget under the pie once it is gone.
            if ((e->button() == Qt::RightButton) && !_engaged) {
                _rightClickTail.arm();
            }
            cancelPie();

            return true;
        }

        const QPoint globalPos = editModeEventGlobalPosition(watched, e).toPoint();

        _pointerPos = globalPos;
        _pieMenu->trackPointer(globalPos);
        _pieMenu->activateLit();

        return true;
    }
    case QEvent::MouseButtonRelease:
    case QEvent::Wheel:
    case QEvent::ContextMenu:
        return true;

    case QEvent::TabletPress:
    case QEvent::TabletMove:
    case QEvent::TabletRelease:
        event->ignore();

        return true;

    case QEvent::ShortcutOverride:
        event->accept();

        return true;

    case QEvent::KeyPress: {
        if (QApplication::activeModalWidget()) {
            cancelPie();

            return false;
        }

        QKeyEvent* e = static_cast<QKeyEvent*>(event);

        if ((e->key() == Qt::Key_Escape) && !e->isAutoRepeat()) {
            cancelPie();
        }

        return true;
    }
    case QEvent::ApplicationDeactivate:
        cancelPie();
        break;

    case QEvent::ApplicationStateChange:
        if (static_cast<QApplicationStateChangeEvent*>(event)->applicationState() != Qt::ApplicationActive) {
            cancelPie();
        }
        break;

    case QEvent::WindowActivate:
    case QEvent::WindowBlocked:
        if (QApplication::activeModalWidget()) {
            cancelPie();
        }
        break;

    default:
        break;
    }

    return false;
} // EditModeController::handlePieEvent

bool
EditModeController::eventFilter(QObject* watched,
                                QEvent* event)
{
    // The tracker's own filter may run after this one, which eats most key and pointer events,
    // so it sees each event here first.
    if (_holdTracker && _holdTracker->handleEvent(watched, event)) {
        return true;
    }
    if (_pieOpen && handlePieEvent(watched, event)) {
        return true;
    }
    if (!_engaged) {
        if (_rightClickTail.isArmed()) {
            const Qt::MouseButton button = (event->type() == QEvent::MouseButtonRelease) ? static_cast<QMouseEvent*>(event)->button() : Qt::NoButton;
            const bool eaten = _rightClickTail.consume(event->type(), button);

            if (!_rightClickTail.isArmed()) {
                if (QCoreApplication* app = QCoreApplication::instance()) {
                    app->removeEventFilter(this);
                }
            }
            if (eaten) {
                return true;
            }
        }

        return QObject::eventFilter(watched, event);
    }

    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
    case QEvent::KeyPress:
    case QEvent::WindowActivate:
        // Every press would otherwise be swallowed, leaving a modal dialog impossible to use.
        if (leaveForModalWidget()) {
            return QObject::eventFilter(watched, event);
        }
        break;
    default:
        break;
    }

    // A popup opened from a label, its menu say, runs as it does with the mode off.
    if (QApplication::activePopupWidget() && !_strokeActive) {
        return QObject::eventFilter(watched, event);
    }
    if (passLabelEvent(watched, event)) {
        return QObject::eventFilter(watched, event);
    }

    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
        return handleMousePress(watched, static_cast<QMouseEvent*>(event));

    // A grab taken by another of the application's widgets, a popup say, ends only the stroke.
    // Losing it to another application, like losing the focus, ends the mode as well: the user
    // is elsewhere, and keys pressed on return must reach the widget under the pointer.
    case QEvent::UngrabMouse:
        if (watched == _grabbed.data()) {
            endStrokeWithoutRelease();
            releaseStrokeGrab();
            if (QGuiApplication::applicationState() != Qt::ApplicationActive) {
                exit();
            }
        }
        break;

    case QEvent::ApplicationDeactivate:
        exit();
        break;

    case QEvent::ApplicationStateChange:
        if (static_cast<QApplicationStateChangeEvent*>(event)->applicationState() != Qt::ApplicationActive) {
            exit();
        }
        break;

    case QEvent::MouseMove:
        return handleMouseMove(watched, static_cast<QMouseEvent*>(event));

    case QEvent::MouseButtonRelease:
        return handleMouseRelease(static_cast<QMouseEvent*>(event));

    case QEvent::Wheel:
        return handleWheel(static_cast<QWheelEvent*>(event));

    case QEvent::ContextMenu:
        return true;

    case QEvent::TabletPress:
    case QEvent::TabletMove:
    case QEvent::TabletRelease:
        // Left unaccepted, Qt replays a tablet event as a mouse event, which the stroke code
        // then handles like any other pointer.
        event->ignore();

        return true;

    case QEvent::ShortcutOverride:
        return handleShortcutOverride(static_cast<QKeyEvent*>(event));

    case QEvent::KeyPress:
        return handleKeyPress(static_cast<QKeyEvent*>(event));

    case QEvent::KeyRelease:
        return handleKeyRelease(static_cast<QKeyEvent*>(event));

    default:
        break;
    }

    return QObject::eventFilter(watched, event);
} // EditModeController::eventFilter

namespace {

class KnobGuiColorEditModeHook
    : public ColorEditModeHook {
public:
    explicit KnobGuiColorEditModeHook(const KnobGuiColorPtr& knob)
        : _knob(knob)
        , _knobObject(knob.get())
    {
    }

    KnobGuiColor* getColorKnobGui() const
    {
        KnobGuiColorPtr knob = _knob.lock();

        return (knob && _knobObject) ? knob.get() : 0;
    }

    virtual KnobGui* getKnobGui() const OVERRIDE FINAL
    {
        return getColorKnobGui();
    }

    virtual QString getLabel() const OVERRIDE FINAL
    {
        KnobGuiColor* knob = getColorKnobGui();
        KnobIPtr k = knob ? knob->getKnob() : KnobIPtr();

        return k ? QString::fromUtf8(k->getLabel().c_str()) : QString();
    }

    virtual bool isColorEditable() const OVERRIDE FINAL
    {
        KnobGuiColor* knob = getColorKnobGui();

        return knob && knob->isColorEditable();
    }

    virtual ColorKnobRoleEnum getColorRole() const OVERRIDE FINAL
    {
        KnobGuiColor* knob = getColorKnobGui();

        return knob ? knob->getColorRole() : eColorKnobRoleGain;
    }

    virtual LumaBasis getEditBasis() const OVERRIDE FINAL
    {
        KnobGuiColor* knob = getColorKnobGui();

        return knob ? knob->getEditBasis() : ColorKnobEditSession::basisFor(ProjectColorManagementPtr());
    }

    virtual DisplayConverter getDisplayConverter() const OVERRIDE FINAL
    {
        KnobGuiColor* knob = getColorKnobGui();

        return knob ? knob->getDisplayConverter() : DisplayConverter();
    }

    virtual KnobColorValue getCurrentColorValue() const OVERRIDE FINAL
    {
        KnobGuiColor* knob = getColorKnobGui();

        return knob ? knob->getCurrentColorValue() : neutralValue();
    }

    virtual void attach() OVERRIDE FINAL
    {
        KnobGuiColor* knob = getColorKnobGui();

        if (!knob) {
            return;
        }
        revealKnobInPanel(dynamic_cast<DockablePanel*>(knob->getContainer()), knob->getKnob());
        knob->setEditModeHighlighted(true);
        knob->touchColorKnob();
        // The whole column, not just the row, so an adjust panel the user has open lands in view
        // together with it.
        scrollWidgetIntoView(knob->getEditModeColumnWidget());
    }

    virtual void detach() OVERRIDE FINAL
    {
        if (KnobGuiColor* knob = getColorKnobGui()) {
            knob->setEditModeHighlighted(false);
        }
    }

    virtual void touch() OVERRIDE FINAL
    {
        if (KnobGuiColor* knob = getColorKnobGui()) {
            knob->touchColorKnob();
        }
    }

    virtual void beginEdit(const QString& label) OVERRIDE FINAL
    {
        if (KnobGuiColor* knob = getColorKnobGui()) {
            knob->getEditSession()->begin(label);
        }
    }

    virtual void moveEdit(const KnobColorValue& value,
                          const QString& label) OVERRIDE FINAL
    {
        if (KnobGuiColor* knob = getColorKnobGui()) {
            knob->getEditSession()->move(value, label);
        }
    }

    virtual void endEdit(const KnobColorValue& value,
                         const QString& label) OVERRIDE FINAL
    {
        if (KnobGuiColor* knob = getColorKnobGui()) {
            knob->getEditSession()->end(value, label);
        }
    }

    virtual void abandonEdit() OVERRIDE FINAL
    {
        if (KnobGuiColor* knob = getColorKnobGui()) {
            knob->getEditSession()->abandon();
        }
    }

private:
    std::weak_ptr<KnobGuiColor> _knob;
    QPointer<KnobGuiColor> _knobObject;
};

} // namespace

ColorEditModeTarget::ColorEditModeTarget(const KnobGuiColorPtr& knob)
    : ColorEditModeTarget(std::shared_ptr<ColorEditModeHook>(new KnobGuiColorEditModeHook(knob)))
{
}

ColorEditModeTarget::ColorEditModeTarget(const std::shared_ptr<ColorEditModeHook>& hook)
    : _hook(hook)
    , _mode(eColorEditModeC)
    , _rates()
    , _rememberedHue(0.0)
    , _strokeActive(false)
    , _stroke()
    , _strokeValue(neutralValue())
    , _strokeRole(eColorKnobRoleGain)
    , _strokeBasis(ColorKnobEditSession::basisFor(ProjectColorManagementPtr()))
    , _strokeMode(eColorEditModeC)
    , _axisLockHeld(false)
    , _revealConfigured()
    , _revealRole(eColorKnobRoleGain)
{
}

ColorEditModeTarget::~ColorEditModeTarget()
{
}

ColorEditModeHook*
ColorEditModeTarget::getHook() const
{
    return (_hook && _hook->getKnobGui()) ? _hook.get() : 0;
}

KnobGuiColor*
ColorEditModeTarget::getColorKnobGui() const
{
    KnobGuiColorEditModeHook* hook = dynamic_cast<KnobGuiColorEditModeHook*>(_hook.get());

    return hook ? hook->getColorKnobGui() : 0;
}

KnobGui*
ColorEditModeTarget::getKnobGui() const
{
    ColorEditModeHook* hook = getHook();

    return hook ? hook->getKnobGui() : 0;
}

std::vector<KnobGui*>
ColorEditModeTarget::getKnobGuis() const
{
    std::vector<KnobGui*> knobs;

    if (KnobGui* knob = getKnobGui()) {
        knobs.push_back(knob);
    }

    return knobs;
}

DockablePanel*
ColorEditModeTarget::getPanel() const
{
    KnobGui* knob = getKnobGui();

    return knob ? dynamic_cast<DockablePanel*>(knob->getContainer()) : 0;
}

void
ColorEditModeTarget::attach()
{
    if (ColorEditModeHook* hook = getHook()) {
        hook->attach();
    }
}

void
ColorEditModeTarget::detach()
{
    if (ColorEditModeHook* hook = getHook()) {
        hook->detach();
    }
}

QString
ColorEditModeTarget::strokeLabel() const
{
    return EditModeController::tr("Edit Mode %1").arg(colorEditModeKeyName(_strokeActive ? _strokeMode : _mode));
}

KnobColorValue
ColorEditModeTarget::getLiveValue() const
{
    if (_strokeActive) {
        return _strokeValue;
    }

    ColorEditModeHook* hook = getHook();

    return hook ? hook->getCurrentColorValue() : neutralValue();
}

ColorTrackballRevealLabels
ColorEditModeTarget::directionLabels() const
{
    return colorTrackballRevealDirectionLabels(_strokeActive ? _strokeMode : _mode);
}

bool
ColorEditModeTarget::setMode(ColorEditModeEnum mode)
{
    if (mode == _mode) {
        return false;
    }
    if (_strokeActive) {
        _rememberedHue = _stroke.rememberedHueAfter(_strokeMode, _strokeRole, _strokeBasis, _strokeValue, _rates);
        _stroke.begin(_strokeValue, _rememberedHue);
        _strokeMode = mode;
    }
    _mode = mode;

    return true;
}

bool
ColorEditModeTarget::getEditState(EditModeEditState* state) const
{
    state->hasColorMode = true;
    state->colorMode = _mode;

    return true;
}

void
ColorEditModeTarget::setEditState(const EditModeEditState& state)
{
    if (state.hasColorMode) {
        setMode(state.colorMode);
    }
}

bool
ColorEditModeTarget::beginStroke()
{
    ColorEditModeHook* hook = getHook();

    if (!hook || !hook->isColorEditable()) {
        return false;
    }
    hook->touch();
    _strokeRole = hook->getColorRole();
    _strokeBasis = hook->getEditBasis();
    _strokeMode = _mode;
    _strokeValue = hook->getCurrentColorValue();
    _stroke.begin(_strokeValue, _rememberedHue);
    _strokeActive = true;
    hook->beginEdit(strokeLabel());

    return true;
}

void
ColorEditModeTarget::moveStroke(double dx,
                                double dy,
                                double gearFactor)
{
    ColorEditModeHook* hook = getHook();

    if (!_strokeActive || !hook) {
        return;
    }
    syncStrokeAxisLock();
    _stroke.addMove(dx, dy, gearFactor);

    ChromaEditResult r = _stroke.evaluate(_strokeMode, _strokeRole, _strokeBasis, _rates);

    if (r.valid) {
        _strokeValue = r.value;
    }
    hook->moveEdit(_strokeValue, strokeLabel());
}

void
ColorEditModeTarget::setStrokeAxisLock(bool engaged)
{
    ColorEditModeHook* hook = getHook();

    _axisLockHeld = engaged;
    if (!_strokeActive || !hook) {
        return;
    }
    syncStrokeAxisLock();

    ChromaEditResult r = _stroke.evaluate(_strokeMode, _strokeRole, _strokeBasis, _rates);

    if (r.valid) {
        _strokeValue = r.value;
    }
    hook->moveEdit(_strokeValue, strokeLabel());
}

void
ColorEditModeTarget::syncStrokeAxisLock()
{
    // V reads the two axes as one direction, so a lock would only cut its travel in half.
    _stroke.setAxisLock(_axisLockHeld && (_strokeMode != eColorEditModeV));
}

void
ColorEditModeTarget::endStroke()
{
    if (!_strokeActive) {
        return;
    }
    _strokeActive = false;
    _rememberedHue = _stroke.rememberedHueAfter(_strokeMode, _strokeRole, _strokeBasis, _strokeValue, _rates);

    if (ColorEditModeHook* hook = getHook()) {
        hook->endEdit(_strokeValue, EditModeController::tr("Edit Mode %1").arg(colorEditModeKeyName(_strokeMode)));
    }
}

void
ColorEditModeTarget::abandonStroke()
{
    if (!_strokeActive) {
        return;
    }
    _strokeActive = false;
    if (ColorEditModeHook* hook = getHook()) {
        hook->abandonEdit();
    }
}

bool
ColorEditModeTarget::handleKey(int key,
                               Qt::KeyboardModifiers modifiers,
                               bool strokeActive)
{
    ColorEditModeKeyAction action = classifyColorEditModeKey(key, modifiers, strokeActive);

    if (action.action != eColorEditModeKeySetMode) {
        return false;
    }

    return setMode(action.mode);
}

void
ColorEditModeTarget::fillHudState(ColorTrackballHudState* state) const
{
    ColorEditModeHook* hook = getHook();

    state->knobLabel = hook ? hook->getLabel() : QString();
    state->mode = _mode;
    if (!hook) {
        return;
    }

    const KnobColorValue live = getLiveValue();
    const char* names[4] = { "R", "G", "B", "A" };

    for (int c = 0; c < (live.hasAlpha ? 4 : 3); ++c) {
        ColorTrackballHudValue value;

        value.name = QString::fromUtf8(names[c]);
        value.text = colorTrackballHudFormatValue((c < 3) ? live.rgb[c] : live.a, kColorHudDecimals);
        state->values.push_back(value);
    }
}

void
ColorEditModeTarget::syncReveal(ColorTrackballReveal* reveal,
                                bool strokeActive)
{
    ColorEditModeHook* hook = getHook();

    if (!hook || !reveal) {
        return;
    }

    const ColorKnobRoleEnum role = hook->getColorRole();

    // Configured once per target and role: setKnob() makes the mode disc forget the hue it
    // remembered, which a re-read on every refresh would do mid-stroke.
    if ((_revealConfigured.data() != reveal) || (_revealRole != role) || reveal->isShowingValueKind()) {
        reveal->setKnob(role, hook->getEditBasis(), hook->getDisplayConverter(), _rates.wheelRim);
        _revealConfigured = reveal;
        _revealRole = role;
    }
    reveal->setMode((strokeActive && _strokeActive) ? _strokeMode : _mode);
    reveal->setPillTexts(directionLabels());
    if (strokeActive && _strokeActive) {
        reveal->setStroke(_stroke.getStart(), _strokeValue, _stroke.getTotalDx(), _stroke.getTotalDy(), _rates);
    } else {
        const KnobColorValue value = hook->getCurrentColorValue();

        reveal->setStroke(value, value, 0.0, 0.0, _rates);
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_EditModeController.cpp"
