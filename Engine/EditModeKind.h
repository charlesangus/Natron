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

#ifndef NATRON_ENGINE_EDITMODEKIND_H
#define NATRON_ENGINE_EDITMODEKIND_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief How Edit Mode drags a knob, which also picks its reveal glyph and key legend.
 **/
enum EditModeKindEnum {
    eEditModeKindIneligible,
    eEditModeKindColor,
    eEditModeKindTranslate,
    eEditModeKindRotate,
    eEditModeKindScale,
    eEditModeKindSize,
    eEditModeKindSkew,
    eEditModeKindGenericSpatial2D,
    eEditModeKindGeneric
};

/**
 * @brief Whether an Edit Mode gesture may write this dimension: it must be enabled, and one
 * driven by an expression or a link is left to its driver.
 **/
bool isEditModeDimensionWritable(const KnobIPtr& knob, int dimension);

/**
 * @brief Whether isEditModeDimensionWritable() holds for at least one of knob's dimensions.
 **/
bool hasEditModeWritableDimension(const KnobIPtr& knob);

/**
 * @brief Whether Edit Mode may target knob at all: a colour knob, whose gesture writes every
 * channel at once, when its first dimension is enabled; any other knob when
 * hasEditModeWritableDimension() holds.
 **/
bool isEditModeKnobEditable(const KnobIPtr& knob);

/**
 * @brief The role a knob's script name or label suggests, matched case-insensitively against
 * whole words (camelCase humps, digits and punctuation split words): translate, position or
 * offset → translate; rotate, rotation or angle → rotate; scale → scale; size → size;
 * skew → skew. The name is tried before the label, and within each the first matching word
 * wins. None when nothing matches.
 **/
ValueRoleEnum valueRoleFromName(const std::string& scriptName, const std::string& label);

/**
 * @brief The Edit Mode kind of knob. Colour knobs are always colour. Otherwise a knob that is
 * neither a KnobDouble nor a KnobInt, or with no writable dimension, is ineligible; an
 * explicit value role wins; then the name/label heuristic; then a 2D spatial double is
 * genericSpatial2D; any other numeric knob is generic. A role from the name/label heuristic
 * falls back to generic where it does not fit the knob: translate unless the knob is 2D and
 * an int or a spatial double, skew on a 1D knob whose script name does not end in X or Y (no
 * partner axis), and scale on an int.
 **/
EditModeKindEnum classifyEditModeKind(const KnobIPtr& knob);

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_EDITMODEKIND_H
