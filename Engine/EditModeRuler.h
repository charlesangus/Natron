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

#ifndef NATRON_ENGINE_EDITMODERULER_H
#define NATRON_ENGINE_EDITMODERULER_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EditModeKind.h"
#include "Engine/EditModeStroke.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Whether a value kind is edited on the horizontal ruler rather than a disc: the kinds
 * whose stroke moves one value along a single direction.
 **/
bool editModeKindUsesRuler(EditModeKindEnum kind);

/**
 * @brief The gears the ruler and the gear indicators show, finest first: Ctrl+Shift, Ctrl, no
 * modifier, Shift.
 **/
const int kEditModeGearCount = 4;
double editModeGearValue(int index);
// The index of the nearest of the four gears.
int editModeGearIndex(double gear);

/**
 * @brief What a ruler shows. The tape moves one pixel per pointer pixel, so its scale is the
 * stroke's rate at the held gear: valuePerPixel for a linear tape (negative when values fall
 * to the right), and for a scale knob, logPerPixel, the natural log of the factor one pixel
 * applies. current is the value under the needle, start the value the stroke began at.
 **/
struct EditModeRulerInput {
    EditModeKindEnum kind = eEditModeKindGeneric;
    double current = 0.;
    double start = 0.;
    double valuePerPixel = 1.;
    double logPerPixel = 0.;
    double gear = 1.;
    bool isInt = false;
    double width = 440.;
    bool compact = false;
};

enum EditModeRulerTickLevelEnum {
    eEditModeRulerTickMajor = 0,
    eEditModeRulerTickMid = 1,
    eEditModeRulerTickMinor = 2
};

/**
 * @brief One tick, x in pixels from the needle (positive right). label is UTF-8 and only set
 * on labelled ticks; whether it fits is the painter's call, since only it knows the font.
 **/
struct EditModeRulerTick {
    double x = 0.;
    double value = 0.;
    EditModeRulerTickLevelEnum level = eEditModeRulerTickMinor;
    std::string label;
};

/**
 * @brief The ticks covering the whole width on both sides of the needle, sorted by x, and the
 * start mark: startX is its offset from the needle clamped inside the tape, startOffTape -1 or
 * +1 when it was clamped to the left or right end. A scale tape on a zero value cannot move and
 * is drawn as a still linear tape (frozen).
 **/
struct EditModeRulerLayout {
    std::vector<EditModeRulerTick> ticks;
    bool logarithmic = false;
    bool frozen = false;
    bool reversed = false;
    double startX = 0.;
    int startOffTape = 0;
};

EditModeRulerLayout layoutEditModeRuler(const EditModeRulerInput& input);

/**
 * @brief The offset in pixels from the needle at which value sits on the tape.
 **/
double editModeRulerOffset(const EditModeRulerInput& input, double value);

/**
 * @brief The ruler input for one dimension of a stroke. travel is the gear-weighted
 * right-or-up travel so far (EditModeValueStroke::getTotalDx() - getTotalDy()), zero when idle.
 * The needle value is the unrounded one, so an integer knob's tape still glides with the
 * pointer while the knob steps.
 **/
EditModeRulerInput makeEditModeRulerInput(const EditModeValueStrokeSpec& spec,
                                          const EditModeValueRates& rates,
                                          int dimension,
                                          double start,
                                          double travel,
                                          double gear);

/**
 * @brief The dimension a ruler follows: the locked one, else the first writable one (0 when
 * none is).
 **/
int editModeRulerDimension(int lockDimension, const std::vector<bool>& writable);

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_EDITMODERULER_H
