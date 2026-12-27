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

#ifndef NATRON_ENGINE_EDITMODESTROKE_H
#define NATRON_ENGINE_EDITMODESTROKE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

#include "Engine/EditModeKind.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Stroke rates at gear 1 (no modifier held), gathered here so tuning them is not a hunt
 * through widget code. Kinds not listed move by the knob's own increment per pixel.
 **/
struct EditModeValueRates {
    double translateUnitsPerPixel = 1.0;
    double rotateDegreesPerPixel = 0.25;
    double scaleFractionPerPixel = 0.005;
};

/**
 * @brief Every dimension moves together, rather than one locked dimension.
 **/
const int kEditModeLockAll = -1;

/**
 * @brief What a stroke edits: the values it starts from, one per dimension (skewX then skewY for
 * a skew stroke, which spans both knobs), each dimension's increment, whether the knob holds
 * integers, and the locked dimension or kEditModeLockAll. A lock at or beyond the dimension
 * count is ignored and every dimension moves.
 **/
struct EditModeValueStrokeSpec {
    EditModeKindEnum kind = eEditModeKindGeneric;
    std::vector<double> increments;
    bool isInt = false;
    int lockDimension = kEditModeLockAll;
    // A rotate knob whose positive angles turn clockwise, so that right-or-up travel still turns
    // the image the way turnClockwise asks.
    bool clockwisePositive = false;
    // Right-or-up travel turns a rotate stroke clockwise; the Edit Mode Rotate Clockwise preference.
    bool turnClockwise = true;
};

/**
 * @brief Holds a two-axis stroke to one axis while a modifier is down. Engaging keeps the axis
 * the pointer has travelled further along, in screen pixels whatever the gear was on the way,
 * and drops the other axis's travel, so the value lands back on the kept axis at once; engaged
 * before any travel, the first move picks the axis.
 * Releasing lets both axes move again from where they are.
 **/
class EditModeAxisLock {
public:
    EditModeAxisLock();

    /**
     * @brief totalDx and totalDy are the stroke's gear-weighted travel so far; engaging zeroes
     * the one not kept.
     **/
    void setEngaged(bool engaged, double* totalDx, double* totalDy);

    /**
     * @brief Zeroes the locked-out component of one move, given in unweighted pointer pixels.
     **/
    void filterMove(double* dx, double* dy);

    /**
     * @brief A fresh stroke: still engaged if it was, with the axis picked by the next move.
     **/
    void restart();

    bool isEngaged() const
    {
        return _axis != eAxisFree;
    }

private:
    enum AxisEnum {
        eAxisFree,
        eAxisUndecided,
        eAxisX,
        eAxisY
    };

    AxisEnum _axis;
    double _travelX;
    double _travelY;
};

/**
 * @brief Whether a stroke under spec moves the first dimension with x and the second with y, the
 * strokes an axis lock applies to.
 **/
bool editModeStrokeUsesBothAxes(const EditModeValueStrokeSpec& spec, int dimensionCount);

/**
 * @brief One click-drag stroke on a numeric knob, as ColorEditModeStroke is for colour: the
 * accumulated pointer travel is applied to the values the stroke started from rather than step
 * by step, so many small moves land where one big move would and a drag back returns to the
 * start; an integer knob therefore steps by whole units once enough travel has built up. Each
 * move's pixels are scaled by the gear held during that move (gear() in ColorWheelMath.h).
 *
 * dx and dy are screen pixels, y pointing down. Translate, skew and genericSpatial2D map x to
 * the first dimension and up to the second, and any later dimension to right-or-up travel. The
 * other kinds move with right-or-up travel on either axis: rotate turns clockwise, lowering the
 * angle (counter-clockwise when turnClockwise is off; the other way for a clockwisePositive
 * angle), scale grows by scaleFractionPerPixel compounded per
 * pixel, and size and generic add their increment per pixel. Colour and ineligible kinds leave the start untouched.
 **/
class EditModeValueStroke {
public:
    EditModeValueStroke();

    void begin(const std::vector<double>& start);
    void addMove(double dx, double dy, double gearFactor);

    /**
     * @brief Engages or releases the EditModeAxisLock on this stroke's travel.
     **/
    void setAxisLock(bool engaged);

    std::vector<double> evaluate(const EditModeValueStrokeSpec& spec, const EditModeValueRates& rates) const;

    const std::vector<double>& getStart() const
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
    std::vector<double> _start;
    double _dx;
    double _dy;
    EditModeAxisLock _axisLock;
};

/**
 * @brief The transform-group knob a key switches to. Center drags as translate does.
 **/
enum EditModeGroupMemberEnum {
    eEditModeGroupMemberTranslate,
    eEditModeGroupMemberRotate,
    eEditModeGroupMemberScale,
    eEditModeGroupMemberSkew,
    eEditModeGroupMemberCenter
};

enum EditModeValueKeyActionEnum {
    eEditModeValueKeyNone,
    eEditModeValueKeyLockAll,
    eEditModeValueKeyLockDimension,
    eEditModeValueKeySwitchMember
};

struct EditModeValueKeyAction {
    EditModeValueKeyActionEnum action = eEditModeValueKeyNone;
    int dimension = kEditModeLockAll;
    EditModeGroupMemberEnum member = eEditModeGroupMemberTranslate;
};

/**
 * @brief Maps an unmodified key press (a Qt::Key) to its value-knob action. On a lone knob
 * Q/W/E/R lock dimensions 1 to 4 and A moves them all. In a transform group Q/W/E/R/T switch to
 * translate/rotate/scale/skew/center, 1/2 lock x/y and A moves both. dimensionCount is the
 * active knob's (2 for skew); a lock at or beyond it maps to none, as does any other key.
 **/
EditModeValueKeyAction classifyEditModeValueKey(int key, bool inGroup, int dimensionCount);

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_EDITMODESTROKE_H
