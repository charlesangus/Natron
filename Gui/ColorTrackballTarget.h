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

#ifndef Gui_ColorTrackballTarget_h
#define Gui_ColorTrackballTarget_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QObject>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EngineFwd.h"

#include "Gui/GuiFwd.h"

class QEvent;
class QWidget;

NATRON_NAMESPACE_ENTER

class EditModeTarget;

/**
 * @brief One colour knob candidate for Edit Mode targeting: its script name (to match the
 * Grade/ColorCorrect fallback knobs by name) and whether it is currently a legal target
 * (not secret, recursively, and not disabled on its first dimension).
 **/
struct ColorKnobInfo {
    std::string scriptName;
    bool enabled;
    bool visible;
};

/**
 * @brief The dynamic property name KnobGuiColor sets, with a QPointer to itself as the value,
 * on its own per-knob container and adjustment panel widgets. ColorKnobTouchTracker's app-wide filter
 * walks a touched widget's parent chain looking for this property to find which colour knob,
 * if any, the touch belongs to.
 **/
const char* colorKnobTouchTagPropertyName();

/**
 * @brief The same for every KnobGuiValue's row, with a QPointer<KnobGui> as the value. A
 * colour knob carries both; its colour tag wins.
 **/
const char* editModeKnobTouchTagPropertyName();

/**
 * @brief The fallback chain from the Design notes: the last-touched knob if it is still a
 * legal target, else the node's canonical gain knob by plugin ID and script name if it is
 * legal, else the first legal colour knob, else none (-1). Legal means visible and enabled. Pure and Qt-free so it can be exercised without a
 * Gui, a node or any widget.
 **/
int pickTargetIndex(const std::string& pluginID,
                    const std::vector<ColorKnobInfo>& knobs,
                    int lastTouchedIndex);

/**
 * @brief The panel's colour knobs in declaration order, limited to the ones that can host the
 * trackball (a below-row adjustment panel): simplified and viewer colour knobs keep the old
 * popup and are never a target.
 **/
std::vector<KnobGuiColor*> orderedColorKnobs(DockablePanel* panel);

/**
 * @brief The first docked node panel in Gui::getVisiblePanels(), which keeps the front entry as
 * the one last brought to the top of the properties bin.
 **/
NodeSettingsPanel* topmostNodePanel(Gui* gui);

/**
 * @brief The one knob the user picked as the Edit Mode target by clicking its label. It outranks
 * the hovered and last-touched knobs, so it is dropped as soon as it stops being a target the
 * user would expect: its panel closes, the knob goes away, is hidden or disabled, or another
 * eligible knob's field is edited.
 **/
class EditModeKnobSelection
    : public QObject {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit EditModeKnobSelection(QObject* parent = 0);

    virtual ~EditModeKnobSelection() OVERRIDE;

    /**
     * @brief Selects knobGui and highlights its label. False, changing nothing, for a knob that
     * cannot be selected (see canSelect()).
     **/
    bool selectKnob(KnobGui* knobGui);

    void clear();

    /**
     * @brief The selected knob, or null. A selection that can no longer be selected is dropped
     * rather than returned.
     **/
    KnobGui* selectedKnob();

    /**
     * @brief A click on knobGui's label. While its panel is in Knob Edit Mode the click belongs to
     * that editor and the selection is left alone. A click on the selected knob's label deselects
     * it unless keepSelected is set. Returns whether knobGui is now selected.
     **/
    bool handleLabelClick(KnobGui* knobGui, bool panelInKnobEditMode, bool keepSelected = false);

    /**
     * @brief The user edited knobGui's value: another eligible knob drops the selection, except in
     * a panel in Knob Edit Mode.
     **/
    void handleFieldEdit(KnobGui* knobGui, bool panelInKnobEditMode);

    /**
     * @brief Passes a user edit of knobGui's value to every selection on knobGui's Gui. An edit
     * made while that Gui's Edit Mode is engaged is the mode's own stroke and drops nothing.
     **/
    static void handleUserEdit(KnobGui* knobGui);

    /**
     * @brief A panel was opened or brought to the front: a selection in any other panel is
     * dropped, so that Edit Mode follows the panel the user just asked for.
     **/
    void handlePanelOpened(KnobGuiContainerI* opened);

    /**
     * @brief Passes a node settings panel's opening to every selection on gui. Other panels,
     * such as the project settings, leave the selection alone.
     **/
    static void handlePanelOpened(Gui* gui, DockablePanel* opened);

    /**
     * @brief Whether knobGui could be selected: an eligible Edit Mode knob outside the viewer,
     * in a node's settings panel that is open. A knob in a folded group still counts, as it does
     * in the pie.
     **/
    static bool canSelect(KnobGui* knobGui);

Q_SIGNALS:
    void selectionChanged();

private:
    void revalidate();
    void disconnectSelected();

    KnobGuiWPtr _selected;
    std::vector<QMetaObject::Connection> _connections;
};

/**
 * @brief Whether knobGui's panel is in Knob Edit Mode, where a label click selects the user knob
 * for editing.
 **/
bool isKnobPanelInKnobEditMode(KnobGui* knobGui);

/**
 * @brief Tracks, per properties-bin panel, which colour knob was last touched there: a wheel or
 * swatch gesture's Start, or a press, scroll or focus landing anywhere inside a tagged
 * container. One tracker is lazily created per Gui and outlives individual node panels, so
 * switching back to a node recalls what was last touched on it.
 **/
class ColorKnobTouchTracker
    : public QObject {
public:
    /**
     * @brief The tracker for this Gui, created on first use and kept alive for the Gui's
     * lifetime without the Gui itself needing to hold a pointer to it.
     **/
    static ColorKnobTouchTracker* instanceFor(Gui* gui);

    Gui* getGui() const
    {
        return _gui;
    }

    /**
     * @brief Records knobGui as the panel's last-touched knob of any kind, and as its
     * last-touched colour knob when it is one.
     **/
    void touch(KnobGui* knobGui);

    /**
     * @brief The last-touched colour knob recorded for this panel, or null. A recorded knob
     * that no longer exists is dropped rather than returned.
     **/
    KnobGui* lastTouched(KnobGuiContainerI* panel);

    /**
     * @brief As lastTouched(), for a knob of any kind.
     **/
    KnobGui* lastTouchedAnyKind(KnobGuiContainerI* panel);

    virtual bool eventFilter(QObject* watched, QEvent* event) OVERRIDE;

    virtual ~ColorKnobTouchTracker();

    EditModeKnobSelection* getSelection()
    {
        return &_selection;
    }

private:
    explicit ColorKnobTouchTracker(Gui* gui);

    Gui* _gui;
    EditModeKnobSelection _selection;
    std::map<KnobGuiContainerI*, KnobGuiWPtr> _lastTouched;
    std::map<KnobGuiContainerI*, KnobGuiWPtr> _lastTouchedAnyKind;
};

/**
 * @brief The current Edit Mode target on this Gui: the topmost node panel's last-touched
 * colour knob, falling back through pickTargetIndex, or null when the topmost node has no
 * usable colour knob.
 **/
KnobGuiColor* resolveColorTrackballTarget(Gui* gui);

/**
 * @brief Pages the panel to knob, opens any closed group holding it, and builds its row if it was
 * left unbuilt.
 **/
void revealKnobInPanel(DockablePanel* panel, const KnobIPtr& knob);

/**
 * @brief Scrolls the panel's scroll area holding widget so widget is in view.
 **/
void scrollWidgetIntoView(QWidget* widget);

/**
 * @brief Whether knobGui can take Edit Mode: a colour knob with an adjustment panel, or a
 * numeric value knob of an eligible kind, in either case visible and enabled.
 **/
bool isEditModeKnob(KnobGui* knobGui);

/**
 * @brief As isEditModeKnob, except that a knob inside a folded group still counts: only a knob
 * that is itself hidden, or sits in a hidden group, is left out.
 **/
bool isEditModeKnobIgnoringFolds(KnobGui* knobGui);

/**
 * @brief Every knob in the panel that can take Edit Mode, colour or numeric, in declaration
 * order, which is the order Ctrl+Up and Ctrl+Down step through. When samePageAs is given, only the
 * knobs on its settings page are returned, so stepping stays on the page of the engaged knob.
 **/
std::vector<KnobGui*> orderedEditModeKnobs(DockablePanel* panel, KnobGui* samePageAs = 0);

/**
 * @brief The entries of knobs that sit on the same top-level settings page as reference, in
 * order. Knobs with no page match only a reference with no page.
 **/
std::vector<KnobGui*> restrictToPageOf(const std::vector<KnobGui*>& knobs, KnobGui* reference);

/**
 * @brief The target that drives knobGui: the colour target for a colour knob, the transform
 * group with knobGui's member active for one of its node's transform interact knobs, or a lone
 * value target. Null for anything else.
 **/
std::shared_ptr<EditModeTarget> makeEditModeTarget(KnobGui* knobGui);

/**
 * @brief Whether knobGui is a multi-dimension value knob, not a colour, whose dimension-switch
 * button has its dimensions broken apart. Builds a deferred row to find out.
 **/
bool isEditModeKnobBroken(KnobGui* knobGui);

/**
 * @brief Links a broken knobGui's dimensions again the way its dimension-switch button does:
 * one undoable step that gives every dimension dimension 0's value. False when knobGui is not
 * broken, and so nothing changed.
 **/
bool linkEditModeKnobDimensions(KnobGui* knobGui);

/**
 * @brief How many separate targets knobGui offers: its EditModePartsProvider parts, one per
 * dimension while it is broken, or 0 when one target drives the whole knob.
 **/
int editModeKnobPartCount(KnobGui* knobGui);

/**
 * @brief The target for one of the editModeKnobPartCount() parts of knobGui, null when there is
 * no such part.
 **/
std::shared_ptr<EditModeTarget> makeEditModePartTarget(KnobGui* knobGui, int part);

/**
 * @brief Whether part is one of knobGui's editModeKnobPartCount() parts that can take a target. A
 * broken knob's disabled, expression-driven or linked dimension keeps its index but cannot.
 **/
bool isEditModeKnobPartAvailable(KnobGui* knobGui, int part);

/**
 * @brief The first available part of knobGui from part from on, stepping towards direction's
 * sign, or -1 when there is none.
 **/
int nextAvailableEditModeKnobPart(KnobGui* knobGui, int from, int direction);

/**
 * @brief The Edit Mode knob whose row holds widget, found through the touch tags, or null.
 **/
KnobGui* editModeKnobAt(QWidget* widget);

/**
 * @brief Records knobGui as last touched on its Gui's tracker.
 **/
void touchEditModeKnob(KnobGui* knobGui);

/**
 * @brief The selection of knobGui's Gui, or null without one.
 **/
EditModeKnobSelection* editModeKnobSelectionFor(KnobGui* knobGui);

/**
 * @brief A click on knobGui's label, passed on to its Gui's selection. finishesDoubleClick marks
 * the second click of a double-click, which engages Edit Mode on the knob and so must keep it
 * selected rather than toggle it off.
 **/
void selectEditModeKnobFromLabel(KnobGui* knobGui, bool finishesDoubleClick = false);

/**
 * @brief A double-click on knobGui's label: selects it and engages Edit Mode on it as Ctrl+E
 * does. Nothing for a knob that cannot be selected, or in a panel in Knob Edit Mode.
 **/
void engageEditModeFromLabel(KnobGui* knobGui);

/**
 * @brief Engages Edit Mode on target, or moves an engaged mode onto it. False when target cannot
 * take it.
 **/
bool engageEditModeOn(Gui* gui, KnobGui* target);

/**
 * @brief The first of selected, hovered and lastTouched that is an eligible knob, or null. The
 * selection is taken as it is: EditModeKnobSelection::selectedKnob() has already dropped a stale one.
 **/
KnobGui* rankEditModeKnobs(KnobGui* selected, KnobGui* hovered, KnobGui* lastTouched);

/**
 * @brief The knob Ctrl+E engages: the selected knob, else the eligible knob under the pointer when
 * it sits in a node panel, else the topmost node panel's last-touched eligible knob of any kind,
 * else the colour fallback of resolveColorTrackballTarget, else the panel's first eligible knob.
 **/
KnobGui* resolveEditModeKnob(Gui* gui, QWidget* hovered);

NATRON_NAMESPACE_EXIT

#endif // Gui_ColorTrackballTarget_h
