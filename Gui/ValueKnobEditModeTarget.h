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

#ifndef Gui_ValueKnobEditModeTarget_h
#define Gui_ValueKnobEditModeTarget_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QPointer>
#include <QString>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EditModeKind.h"
#include "Engine/EditModeStroke.h"
#include "Engine/EngineFwd.h"

#include "Gui/EditModeTarget.h"
#include "Gui/GuiFwd.h"
#include "Gui/ValueKnobEditSession.h"

NATRON_NAMESPACE_ENTER

struct ColorTrackballHudChip;
struct ColorTrackballHudState;
class EditModeRowHighlight;

/**
 * @brief "<node label>: <knob script name>", the hint block's title for a value target.
 **/
QString editModeValueTitle(const KnobIPtr& knob);

/**
 * @brief The hint block's rate line for a lone knob of kind (the knob's own increment for size
 * and generic knobs, its label for a 2D spatial one).
 **/
QString editModeValueRateLine(EditModeKindEnum kind, const KnobIPtr& knob);

/**
 * @brief What value targets share: one stroke at a time over one or two numeric knobs, written
 * through a ValueKnobEditSession so each stroke is one undo step, the edited rows outlined, and
 * the kind's glyph on the reveal.
 **/
class ValueEditModeTargetBase
    : public EditModeTarget {
public:
    ValueEditModeTargetBase();
    virtual ~ValueEditModeTargetBase() OVERRIDE;

    virtual DockablePanel* getPanel() const OVERRIDE;
    virtual void attach() OVERRIDE;
    virtual void detach() OVERRIDE;
    virtual bool beginStroke() OVERRIDE;
    virtual void moveStroke(double dx, double dy, double gearFactor) OVERRIDE;
    virtual void setStrokeAxisLock(bool engaged) OVERRIDE;
    virtual void endStroke() OVERRIDE;
    virtual void abandonStroke() OVERRIDE;
    virtual void syncReveal(ColorTrackballReveal* reveal, bool strokeActive) OVERRIDE;
    virtual ColorTrackballRevealLabels directionLabels() const OVERRIDE;

    bool isStroking() const
    {
        return _session.isActive();
    }

    /**
     * @brief The kind the reveal and the stroke maths use right now.
     **/
    EditModeKindEnum getStrokeKind() const
    {
        return getStrokeSpec().kind;
    }

protected:
    /**
     * @brief The knobs a stroke started now would edit, in slot order.
     **/
    virtual std::vector<KnobGuiPtr> getStrokeKnobGuis() const = 0;

    /**
     * @brief The stroke maths' kind and lock; increments and isInt are filled in from the
     * knobs.
     **/
    virtual EditModeValueStrokeSpec getStrokeSpec() const = 0;

    virtual QString getStrokeLabel() const = 0;

    /**
     * @brief Folds the travel so far into a new start, so a lock changed mid-stroke applies
     * from where the value is now instead of reinterpreting the earlier pixels.
     **/
    void restartStrokeTravel();

    /**
     * @brief Applies change, which swaps the knobs being edited, so that a running stroke
     * carries on with the new ones and still ends as one undo step covering every knob it
     * edited.
     **/
    void switchStrokeKnobs(const std::function<void()>& change);

    /**
     * @brief Moves the row outline onto the current knobs.
     **/
    void refreshHighlight();

    /**
     * @brief Puts the stroke knobs' live value in state, formatted for state's gear: the
     * stroke's latest values while one runs and the knobs' own otherwise. A knob with one
     * dimension, or folded, shows one number, named from knobNames when the stroke edits more
     * than one knob; an unfolded one shows each dimension by its name, and a lock dims every
     * slot but its own.
     **/
    void fillHudValues(ColorTrackballHudState* state, const std::vector<QString>& knobNames) const;

private:
    EditModeValueStrokeSpec fullSpec() const;
    void syncStrokeAxisLock(const EditModeValueStrokeSpec& spec);

    EditModeValueRates _rates;
    ValueKnobEditSession _session;
    EditModeValueStroke _stroke;
    std::vector<QPointer<EditModeRowHighlight>> _highlights;
    bool _attached;
    // The rotate direction a stroke began with: the travel is re-evaluated from the start on
    // every move, so a preference change mid-stroke would mirror the value about the start.
    bool _strokeTurnClockwise;
    bool _axisLockHeld;
};

/**
 * @brief Edit Mode on one KnobDouble or KnobInt outside a transform group. Q/W/E/R lock the
 * stroke to dimension 1-4 and A frees it again; a lock past the knob's dimensions is ignored. A
 * lone skew knob edits its X/Y sibling with it when the node has one, x drag on skew X and y on
 * skew Y.
 **/
class ValueKnobEditModeTarget
    : public ValueEditModeTargetBase {
public:
    explicit ValueKnobEditModeTarget(const KnobGuiPtr& knobGui);
    virtual ~ValueKnobEditModeTarget() OVERRIDE;

    virtual KnobGui* getKnobGui() const OVERRIDE FINAL;
    virtual std::vector<KnobGui*> getKnobGuis() const OVERRIDE FINAL;
    virtual bool handleKey(int key, Qt::KeyboardModifiers modifiers, bool strokeActive) OVERRIDE FINAL;
    virtual void fillHudState(ColorTrackballHudState* state) const OVERRIDE FINAL;
    virtual bool getEditState(EditModeEditState* state) const OVERRIDE FINAL;
    virtual void setEditState(const EditModeEditState& state) OVERRIDE FINAL;
    virtual std::vector<KnobGui*> getEditStateKnobGuis() const OVERRIDE FINAL;
    virtual int getEditModePart() const OVERRIDE FINAL;
    virtual bool pinEditModePart(int part) OVERRIDE FINAL;
    virtual bool syncFoldState() OVERRIDE FINAL;

    EditModeKindEnum getKind() const
    {
        return _kind;
    }

    /**
     * @brief The dimension the target is pinned to while its knob is broken, -1 otherwise.
     **/
    int getPinnedPart() const
    {
        return _pinnedPart;
    }

    /**
     * @brief The locked slot, or kEditModeLockAll.
     **/
    int getLockDimension() const
    {
        return _lock;
    }

protected:
    virtual std::vector<KnobGuiPtr> getStrokeKnobGuis() const OVERRIDE FINAL;
    virtual EditModeValueStrokeSpec getStrokeSpec() const OVERRIDE FINAL;
    virtual QString getStrokeLabel() const OVERRIDE FINAL;

private:
    int slotCount() const;

    KnobGuiWPtr _knobGui;
    KnobGuiWPtr _skewSibling;
    bool _siblingFirst;
    EditModeKindEnum _kind;
    int _lock;
    int _pinnedPart;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_ValueKnobEditModeTarget_h
