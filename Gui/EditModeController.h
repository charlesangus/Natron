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

#ifndef Gui_EditModeController_h
#define Gui_EditModeController_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <set>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QKeySequence>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPoint>
#include <QPointF>
#include <QPointer>
#include <QString>
#include <QWidget>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/ColorWheelMath.h"
#include "Engine/EditModeStroke.h"
#include "Engine/Settings.h"

#include "Gui/ColorEditModeHook.h"
#include "Gui/ColorTrackballTarget.h"
#include "Gui/EditModeTarget.h"
#include "Gui/GuiFwd.h"

class QEvent;
class QKeyEvent;
class QMouseEvent;
class QWheelEvent;

NATRON_NAMESPACE_ENTER

class EditModeControllerTestAccess;
class EditModePieTestAccess;
class EditModeHoldTracker;
class EditModePieMenu;
struct EditModePieEntry;
class ColorTrackballPointerHud;
struct ColorTrackballHudState;
struct ColorTrackballRevealLabels;
class ColorTrackballReveal;
class WindowHighlightFrame;

/**
 * @brief What a key press does while the Edit Mode is engaged. Everything that is
 * not one of the mode's own keys is swallowed, so a stray key never reaches the widget that
 * happens to have focus (the node graph, a viewer) and acts on it behind the mode's back.
 **/
enum ColorEditModeKeyActionEnum {
    eColorEditModeKeySwallow,
    eColorEditModeKeySetMode,
    eColorEditModeKeyAccept,
    eColorEditModeKeyPreviousKnob,
    eColorEditModeKeyNextKnob,
    eColorEditModeKeyUndo,
    eColorEditModeKeyRedo
};

struct ColorEditModeKeyAction {
    ColorEditModeKeyActionEnum action = eColorEditModeKeySwallow;
    ColorEditModeEnum mode = eColorEditModeC;
};

/**
 * @brief Maps one key press to its Edit Mode action. Undo and redo are only honoured
 * between strokes: mid-stroke the knob holds a value the stroke has not committed yet, and
 * undoing under it would leave the stroke's next move pushing from a stale start.
 **/
ColorEditModeKeyAction classifyColorEditModeKey(int key, Qt::KeyboardModifiers modifiers, bool strokeActive);

/**
 * @brief The modifiers held once this key event has taken effect. Platforms disagree on
 * whether a modifier key's own press or release event already reports the new state, so the
 * key's own flag is forced on (press) or off (release).
 **/
Qt::KeyboardModifiers colorEditModeModifiersAfterKey(int key, bool press, Qt::KeyboardModifiers reported);

/**
 * @brief Whether a ShortcutOverride event for key/modifiers is claimed by the Edit
 * Mode's event filter rather than left for the application's own shortcut on the same key,
 * given the sequences passThrough currently lets through. True for every key while engaged,
 * including bare S, which is what keeps the Project Settings shortcut from firing while the
 * mode is on; false only for a sequence named in passThrough, such as the shortcut that both
 * engages and leaves the mode.
 **/
bool colorEditModeShortcutOverrideAccepted(int key, Qt::KeyboardModifiers modifiers, const QList<QKeySequence>& passThrough);

/**
 * @brief The next legal knob (visible and enabled) from current in direction (+1 = down the
 * panel, -1 = up), or -1 when there is none before the end of the list. There is no wrap.
 **/
int stepColorKnobIndex(const std::vector<ColorKnobInfo>& knobs, int current, int direction);

/**
 * @brief Adds one wheel event's angle delta to accumulator and returns how many whole notches
 * (120 units each) it now holds, signed, leaving the remainder in accumulator so a
 * high-resolution touchpad steps once per notch's worth of scrolling rather than per event.
 * A delta against the accumulated direction discards the remainder first.
 **/
int takeColorEditModeWheelNotches(int* accumulator, int angleDelta);

/**
 * @brief Whether Edit Mode swaps the pointer for a crosshair from engage to exit.
 **/
bool colorEditModeFeedbackShowsCrosshair(Settings::EditModeFeedbackEnum feedback);

/**
 * @brief Whether the mode graphic stands in for the pointer from engage to exit, rather than
 * coming up at the press point for the stroke's length or never coming up at all.
 **/
bool colorEditModeFeedbackGraphicIsCursor(Settings::EditModeFeedbackEnum feedback);

/**
 * @brief What Edit Mode shows for a feedback at one moment. The crosshair stays pushed under
 * a blank cursor, which hides it while the mode graphic is the feedback; the graphic either
 * follows the pointer or stays where it was put.
 **/
struct ColorEditModeFeedbackState {
    bool crosshair = false;
    bool blankCursor = false;
    bool graphicShown = false;
    bool graphicFollowsPointer = false;
    /// The hint block has a window of its own by the pointer while engaged with no graphic up;
    /// with one up it sits under the graphic's disc.
    bool hudBlockFollowsPointer = false;
};

/**
 * @brief Moves the pointer to target, as a released stroke does to return it to where the
 * stroke began. False where the platform leaves it where it was (Wayland).
 **/
bool colorEditModeReturnPointer(const QPoint& target);

ColorEditModeFeedbackState colorEditModeFeedbackState(Settings::EditModeFeedbackEnum feedback, bool engaged, bool strokeActive);

/**
 * @brief Brings the pointer window in line with state: hidden unless the hint block follows
 * the pointer, otherwise showing the target's direction labels (none where they are empty, as
 * in C) and hudState, placed by the pointer at globalPointer.
 **/
void colorEditModeSyncPointerHud(ColorTrackballPointerHud& hud, const ColorEditModeFeedbackState& state, const ColorTrackballRevealLabels& labels, const ColorTrackballHudState& hudState, const QPoint& globalPointer);

/**
 * @brief The feedback Edit Mode works with. A change arriving mid-stroke is held until the
 * stroke ends, so one stroke never changes how it is shown halfway through.
 **/
class ColorEditModeFeedbackSwitch {
public:
    ColorEditModeFeedbackSwitch();

    /**
     * @brief Takes latest: at once outside a stroke, at strokeEnded() during one, except that
     * crosshairOnly, which only ever hides the graphic, always applies at once. True when the
     * value in effect changed.
     **/
    bool offer(Settings::EditModeFeedbackEnum latest, bool strokeActive);

    /**
     * @brief Puts a held change into effect. True when the value in effect changed.
     **/
    bool strokeEnded();

    Settings::EditModeFeedbackEnum getFeedback() const
    {
        return _feedback;
    }

private:
    Settings::EditModeFeedbackEnum _feedback;
    bool _pending;
    Settings::EditModeFeedbackEnum _pendingFeedback;
};

/**
 * @brief One entry on QApplication's override cursor stack, pushed the first time it is held
 * and popped the first time it is let go, so any number of exit paths asking to let go restore
 * the cursor exactly once. Let go on destruction.
 **/
class ColorEditModeOverrideCursor {
public:
    explicit ColorEditModeOverrideCursor(Qt::CursorShape shape);
    ~ColorEditModeOverrideCursor();

    void setHeld(bool held);

    bool isHeld() const
    {
        return _held;
    }

private:
    Qt::CursorShape _shape;
    bool _held;
};

/**
 * @brief Edit Mode's override cursors: the crosshair, the blank one above it and the pointing
 * hand shown over a knob label above both, kept in that order on QApplication's stack whatever
 * order they are asked for in. All are let go on destruction.
 **/
class ColorEditModeCursors {
public:
    ColorEditModeCursors();
    ~ColorEditModeCursors();

    void sync(bool crosshair, bool blank, bool hand = false);

    bool isHandHeld() const
    {
        return _hand.isHeld();
    }

    bool isCrosshairHeld() const
    {
        return _crosshair.isHeld();
    }

    bool isBlankHeld() const
    {
        return _blank.isHeld();
    }

private:
    ColorEditModeOverrideCursor _crosshair;
    ColorEditModeOverrideCursor _blank;
    ColorEditModeOverrideCursor _hand;
};

/**
 * @brief One click-drag stroke's accumulated pointer travel, applied to the value the stroke
 * started from rather than step by step, so a long stroke made of many small moves lands
 * exactly where one big move would and a drag back returns to the start. Each move's pixels
 * are scaled by the gear held during that move before being added, so a modifier pressed or
 * released mid-stroke changes the speed from the next move without rescaling the travel so far.
 **/
class ColorEditModeStroke {
public:
    ColorEditModeStroke();

    /**
     * @brief Starts accumulating from start. rememberedHueDegrees is the hue saturation grows
     * along if start is neutral and has no hue of its own.
     **/
    void begin(const KnobColorValue& start, double rememberedHueDegrees);
    void addMove(double dx, double dy, double gearFactor);

    /**
     * @brief Engages or releases the EditModeAxisLock on this stroke's travel.
     **/
    void setAxisLock(bool engaged);

    ChromaEditResult evaluate(ColorEditModeEnum mode, ColorKnobRoleEnum role, const LumaBasis& basis, const TrackballRates& rates) const;

    /**
     * @brief The hue to remember once the stroke has reached value: value's own hue when it
     * has one, or, for an S stroke still on neutral, the start hue advanced by the stroke's hue
     * travel, so the next stroke grows saturation the way this one was heading.
     **/
    double rememberedHueAfter(ColorEditModeEnum mode, ColorKnobRoleEnum role, const LumaBasis& basis, const KnobColorValue& value, const TrackballRates& rates) const;

    const KnobColorValue& getStart() const
    {
        return _start;
    }

    double getTotalDx() const
    {
        return _dx;
    }

    double getTotalDy() const
    {
        return _dy;
    }

private:
    double hueTravelDegrees(ColorEditModeEnum mode, const TrackballRates& rates) const;

    KnobColorValue _start;
    double _startHue;
    double _dx;
    double _dy;
    EditModeAxisLock _axisLock;
};

/**
 * @brief What is left of a right click after it has exited the mode: its release and the
 * context-menu request, which Qt raises on the press or the release depending on the platform
 * and which would otherwise open a menu under the pointer. Each is eaten once; a press or key
 * press that is not part of the click ends the wait.
 **/
class ColorEditModeRightClickTail {
public:
    ColorEditModeRightClickTail()
        : _release(false)
        , _menu(false)
    {
    }

    void arm()
    {
        _release = true;
        _menu = true;
    }

    bool isArmed() const
    {
        return _release || _menu;
    }

    /**
     * @brief True when the event belongs to the click and must be eaten.
     **/
    bool consume(QEvent::Type type,
                 Qt::MouseButton button);

private:
    bool _release;
    bool _menu;
};

/**
 * @brief Edit Mode on one colour: C, S, T and V strokes through the colour's hook (a colour
 * knob's own edit session, or a colour held in another knob's data), the four mode keys, the
 * trackball HUD legend and the wheel or mode disc on the reveal.
 **/
class ColorEditModeTarget
    : public EditModeTarget {
public:
    explicit ColorEditModeTarget(const KnobGuiColorPtr& knob);
    explicit ColorEditModeTarget(const std::shared_ptr<ColorEditModeHook>& hook);
    virtual ~ColorEditModeTarget() OVERRIDE;

    /**
     * @brief The colour knob the target drives, or null when it drives a hook of another kind.
     **/
    KnobGuiColor* getColorKnobGui() const;

    virtual KnobGui* getKnobGui() const OVERRIDE FINAL;
    virtual std::vector<KnobGui*> getKnobGuis() const OVERRIDE FINAL;
    virtual DockablePanel* getPanel() const OVERRIDE FINAL;
    virtual void attach() OVERRIDE FINAL;
    virtual void detach() OVERRIDE FINAL;
    virtual bool beginStroke() OVERRIDE FINAL;
    virtual void moveStroke(double dx, double dy, double gearFactor) OVERRIDE FINAL;
    virtual void setStrokeAxisLock(bool engaged) OVERRIDE FINAL;
    virtual void endStroke() OVERRIDE FINAL;
    virtual void abandonStroke() OVERRIDE FINAL;
    virtual bool handleKey(int key, Qt::KeyboardModifiers modifiers, bool strokeActive) OVERRIDE FINAL;
    virtual void fillHudState(ColorTrackballHudState* state) const OVERRIDE FINAL;
    virtual void syncReveal(ColorTrackballReveal* reveal, bool strokeActive) OVERRIDE FINAL;
    virtual ColorTrackballRevealLabels directionLabels() const OVERRIDE FINAL;
    virtual bool getEditState(EditModeEditState* state) const OVERRIDE FINAL;
    virtual void setEditState(const EditModeEditState& state) OVERRIDE FINAL;

    ColorEditModeEnum getMode() const
    {
        return _mode;
    }

    /**
     * @brief True when mode differs from the current one. Mid-stroke the travel so far is
     * folded into a new start, so the new mode accumulates from where the old one left the
     * value instead of reinterpreting the old mode's pixels.
     **/
    bool setMode(ColorEditModeEnum mode);

    double getRememberedHue() const
    {
        return _rememberedHue;
    }

    void setRememberedHue(double hueDegrees)
    {
        _rememberedHue = hueDegrees;
    }

    /**
     * @brief The stroke's latest value mid-stroke, else the knob's current value.
     **/
    KnobColorValue getLiveValue() const;

private:
    void syncStrokeAxisLock();

    QString strokeLabel() const;

    ColorEditModeHook* getHook() const;

    std::shared_ptr<ColorEditModeHook> _hook;
    ColorEditModeEnum _mode;
    TrackballRates _rates;
    double _rememberedHue;
    bool _strokeActive;
    ColorEditModeStroke _stroke;
    KnobColorValue _strokeValue;
    ColorKnobRoleEnum _strokeRole;
    LumaBasis _strokeBasis;
    ColorEditModeEnum _strokeMode;
    bool _axisLockHeld;
    QPointer<ColorTrackballReveal> _revealConfigured;
    ColorKnobRoleEnum _revealRole;
};

/**
 * @brief The Edit Mode: once engaged on a colour knob, a click-drag anywhere in
 * the application's windows adjusts that knob (C = a trackball translate of hue and
 * saturation together, S = hue on x and saturation on y, T = temperature and tint, V = value),
 * each stroke being one undo step. Esc and Enter accept and exit, Ctrl+Up/Down and Ctrl+scroll
 * move to the previous or next colour knob on the same panel, and Ctrl+Z / Ctrl+Shift+Z /
 * Ctrl+Y undo and redo strokes between them on the knob's own panel. Holding Alt keeps a
 * two-axis stroke (C, S, T, or a 2D value knob) on the axis it has moved further along. A modal dialog taking
 * over, or the application losing focus, ends any stroke; a modal dialog also leaves the mode.
 *
 * One controller exists per Gui, created when the Gui builds its actions and deleted with the
 * Gui. Its app-wide event filter is installed only while it is engaged.
 **/
class EditModeController
    : public QObject {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    static EditModeController* instanceFor(Gui* gui);

    /**
     * @brief As instanceFor(), without creating a controller gui does not have yet.
     **/
    static EditModeController* existingFor(Gui* gui);

    virtual ~EditModeController() OVERRIDE;

    Gui* getGui() const
    {
        return _gui;
    }

    /**
     * @brief Engages on target, or moves an engaged mode onto it. A knob visited before this
     * session comes back in the mode it was left in; otherwise a fresh engage starts in mode C
     * whatever mode the previous invocation left, and moving an already-engaged mode onto
     * another knob keeps the current mode. False, leaving the mode as it was, when target is
     * null or has no adjustment panel (simplified and viewer knobs).
     **/
    bool engage(const KnobGuiColorPtr& target);

    /**
     * @brief Engages on any target, or moves an engaged mode onto it. A colour target takes the
     * colour mode as engage(const KnobGuiColorPtr&) describes, and a value target the axis lock its
     * knob was last left with this session, or all axes. False for a null target.
     **/
    bool engage(const std::shared_ptr<EditModeTarget>& target);

    /**
     * @brief Accepts whatever the strokes did and leaves the mode. There is no cancel: every
     * stroke is already its own undo step.
     **/
    void exit();

    bool isEngaged() const
    {
        return _engaged;
    }

    /**
     * @brief The colour knob engaged on, or null when not engaged or on a non-colour target.
     **/
    KnobGuiColor* getTarget() const;

    EditModeTarget* getEditModeTarget() const;

    /**
     * @brief The target's 1-based position n among its panel's legal Edit Mode knobs and
     * their count N, for an "n/N" readout; both 0 when not engaged.
     **/
    void getTargetPosition(int* n, int* count) const;

    /**
     * @brief The current colour mode. Reset to C by every fresh engage() onto a knob with no
     * remembered mode, so it does not carry over between invocations or nodes; only retargeting
     * an engaged mode keeps it.
     **/
    ColorEditModeEnum getMode() const
    {
        return _colorMode;
    }

    void setMode(ColorEditModeEnum mode);

    /**
     * @brief The speed multiplier of the modifiers held at the latest key or pointer event.
     **/
    double getGear() const
    {
        return _gear;
    }

    bool isStrokeActive() const
    {
        return _strokeActive;
    }

    /**
     * @brief The value the user is looking at on a colour target: the stroke's latest value
     * mid-stroke, else the target knob's current value.
     **/
    KnobColorValue getLiveValue() const;

    /**
     * @brief The widget that grabs the mouse for the length of a stroke, so the stroke keeps
     * receiving moves wherever the pointer goes. Defaults to the Gui's main window when unset
     * or hidden.
     **/
    void setGrabWidget(QWidget* widget);

    /**
     * @brief Key sequences let through to the application untouched while engaged, so that,
     * for instance, the shortcut that engages the mode can also leave it.
     **/
    void setPassThroughShortcuts(const QList<QKeySequence>& shortcuts);

    /**
     * @brief Moves to the previous (-1) or next (+1) legal Edit Mode knob on the target's
     * panel, ending any running stroke first. False, with knobListEndReached emitted, at either
     * end.
     **/
    bool stepKnob(int direction);

    /**
     * @brief A click on knobGui's label while engaged: moves the mode onto that knob, with no
     * undo step. False, leaving the target, when the mode is off or knobGui is a knob the mode
     * cannot drive.
     **/
    bool moveToLabelKnob(KnobGui* knobGui);

    /**
     * @brief Whether watched is a knob label outside the viewer, whose presses, moves, releases
     * and menu the engaged mode lets through instead of starting a stroke.
     **/
    static bool isPassThroughLabel(QObject* watched);

    /**
     * @brief The tracker telling a tap of the Edit Mode shortcut from a hold, created on first
     * use and owned by the controller.
     **/
    EditModeHoldTracker* getHoldTracker();

    /**
     * @brief Opens the pie on the page the mode's target is on, or with the mode off on the
     * current page of the panel under the pointer, else of the topmost node panel. Does nothing
     * when that page has no eligible knob. Ends a stroke in progress. pointer is where the
     * pointer is now, which a hold by movement has already carried away from centre.
     **/
    bool openPie(const QPoint& centre, const QPoint& pointer);

    /**
     * @brief Opens the pie for root, closing it again when owner goes away or, for a panel,
     * closes. current is the knob to mark as the one the mode is on. A pointer away from centre
     * lights the box under it at once, so a release with no further move still picks it.
     **/
    bool openPie(const EditModePieEntry& root, QWidget* owner, const QPoint& centre, const QPoint& pointer, KnobGui* current);

    enum PieReleaseEnum {
        ePieReleaseHandled,
        /// Let go over the top grid's centre box: the caller engages the mode on the default target.
        ePieReleaseCentre
    };

    /**
     * @brief The held shortcut was let go: engages on, or moves the mode to, the lit knob. With
     * a group lit its grid opens and the pie stays up for a click. Over the top grid's centre
     * box the pie closes and ePieReleaseCentre asks the caller to engage the mode on the knob a tap
     * would target, or move an engaged mode onto it, and never to turn it off; over a nested grid's centre
     * the pie stays up for a click. Anywhere else with nothing lit the pie closes and the mode
     * is left as it was.
     **/
    PieReleaseEnum releasePie();

    /**
     * @brief Closes the pie without picking anything.
     **/
    void cancelPie();

    bool isPieOpen() const
    {
        return _pieOpen;
    }

    EditModePieMenu* getPieMenu() const;

    virtual bool eventFilter(QObject* watched, QEvent* event) OVERRIDE;

Q_SIGNALS:

    void engagedChanged(bool engaged);

    /**
     * @brief Anything a readout of the mode shows has changed: the target, mode, gear, stroke
     * state or the live value (including an undo or any other change to the knob).
     **/
    void stateChanged();

    /**
     * @brief A knob switch hit the top (-1) or bottom (+1) of the panel's Edit Mode knobs.
     **/
    void knobListEndReached(int direction);

private:
    friend class EditModeControllerTestAccess;
    friend class EditModePieTestAccess;

    explicit EditModeController(Gui* gui);

    void setTarget(const std::shared_ptr<EditModeTarget>& target);
    void clearTarget();
    void onTargetGone();

    /**
     * @brief Lets the target follow a knob that was just folded or broken apart.
     **/
    void onTargetFoldChanged();
    std::shared_ptr<EditModeTarget> pinTarget() const;
    DockablePanel* getTargetPanel() const;
    ColorEditModeTarget* getColorTarget() const;
    void setGear(double gearFactor);
    void setAxisLock(bool engaged);

    ColorTrackballPointerHud* ensurePointerHud();
    ColorTrackballReveal* ensureReveal();
    void syncReveal();
    void syncPointerHud(const ColorEditModeFeedbackState& state, const std::shared_ptr<EditModeTarget>& target);
    void followPointer(const QPoint& globalPos);
    void showChrome();
    void hideChrome();
    ColorTrackballHudState hudState() const;
    void updateHud();

    void beginStroke();
    void moveStroke(const QPointF& globalPos, Qt::KeyboardModifiers modifiers, bool spontaneous);
    void endStroke();
    void endStrokeWithoutRelease();
    bool warpNearScreenEdge(const QPointF& globalPos);
    void grabForStroke();
    void releaseStrokeGrab();
    void tearDown();

    bool passLabelEvent(QObject* watched, QEvent* event);
    bool decideLabelEvent(QObject* watched, QEvent* event);
    void setOverLabel(bool overLabel);
    bool handleMousePress(QObject* watched, QMouseEvent* e);
    bool handleMouseMove(QObject* watched, QMouseEvent* e);
    bool handleMouseRelease(QMouseEvent* e);
    bool handleWheel(QWheelEvent* e);
    bool leaveForModalWidget();
    bool isPassThrough(const QKeyEvent* e) const;
    bool handleShortcutOverride(QKeyEvent* e);
    bool handleKeyPress(QKeyEvent* e);
    bool handleKeyRelease(QKeyEvent* e);
    void undoOnTargetPanel(bool redo);
    bool offerFeedbackSetting();
    void applyFeedback();

    void rememberEditState(const EditModeTarget& target);
    bool findEditState(const EditModeTarget& target, EditModeEditState* state) const;

    void pickPieEntry(const EditModePieEntry& entry);
    bool handlePieEvent(QObject* watched, QEvent* event);

    EditModeKnobSelection* knobSelection() const;
    void carrySelection(KnobGui* knobGui);

    Gui* _gui;
    /// Used instead of the Gui's selection when set, for a controller that has no Gui.
    QPointer<EditModeKnobSelection> _knobSelection;
    bool _engaged;
    std::shared_ptr<EditModeTarget> _target;
    std::vector<QPointer<KnobGui>> _targetObjects;
    std::vector<QMetaObject::Connection> _targetConnections;
    // Carried from one colour target to the next, so a colour mode and hue survive stepping
    // through value knobs in between.
    ColorEditModeEnum _colorMode;
    double _rememberedHue;
    double _gear;
    // Alt held: a two-axis stroke moves along one axis only.
    bool _axisLock;
    std::map<KnobIWPtr, EditModeEditState, std::owner_less<KnobIWPtr>> _editStates;

    bool _strokeActive;

    Qt::MouseButtons _heldButtons;
    QPointF _lastPos;
    bool _warpPending;
    QPoint _warpTarget;
    int _warpSkips;
    QPointer<QWidget> _grabWidget;
    QPointer<QWidget> _grabbed;

    int _wheelAccumulator;
    std::set<int> _swallowedKeys;
    ColorEditModeRightClickTail _rightClickTail;
    QList<QKeySequence> _passThrough;
    /// A gesture begun by a press on a knob label, which sees the rest of it.
    bool _labelPassThrough;
    bool _overLabel;
    /// The last pointer or menu event a knob label saw, and whether it was let through.
    QPointer<QWidget> _labelEventWidget;
    QEvent::Type _labelEventType;
    QPoint _labelEventPos;
    Qt::MouseButtons _labelEventButtons;
    bool _labelEventPassed;

    ColorEditModeFeedbackSwitch _feedback;
    ColorEditModeCursors _cursors;
    QPoint _pointerPos;
    QPoint _strokeStartPos;

    QPointer<ColorTrackballPointerHud> _pointerHud;
    QPointer<ColorTrackballReveal> _reveal;
    bool _revealFollowing;
    std::vector<QPointer<WindowHighlightFrame>> _highlightFrames;
    QString _endOfListMessage;

    QPointer<EditModeHoldTracker> _holdTracker;
    QPointer<EditModePieMenu> _pieMenu;
    bool _pieOpen;
    /// Set once the held shortcut is let go with a group lit; the pie then waits for a click.
    bool _pieSticky;
    std::vector<QMetaObject::Connection> _pieConnections;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_EditModeController_h
