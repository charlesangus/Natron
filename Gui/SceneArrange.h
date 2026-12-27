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

#ifndef NATRON_GUI_SCENEARRANGE_H
#define NATRON_GUI_SCENEARRANGE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

/**
 * Arranging a multi-selection: each function returns one world delta per item, in item order,
 * to be applied as W -> W * delta with W a row-vector (v * W) local-to-world matrix, the
 * convention of SceneTransformDrag::primDeltas. A delta is a world-space change, so a pure
 * translation by t is the identity with t in elements 12..14.
 **/
namespace SceneArrange {
struct Item {
    // Stable across edits; randomize seeds from it. For an instance, instancer plus id, never a
    // path that renumbers.
    std::string key;
    double boundsMin[3] = { 0., 0., 0. };
    double boundsMax[3] = { 0., 0., 0. };
    double world[16] = { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1. };
};

typedef std::array<double, 16> Matrix;

enum KindEnum {
    eKindAlign = 0,
    eKindDistribute,
    eKindRandomize
};

enum ReferenceEnum {
    eReferenceSelectionBounds = 0,
    eReferenceLastSelected
};

enum AlignEdgeEnum {
    eAlignMin = 0,
    eAlignCentre,
    eAlignMax
};

enum DistributeByEnum {
    eDistributeCentres = 0,
    eDistributeGaps
};

struct Command {
    KindEnum kind = eKindAlign;
    int axis = 0; // 0, 1, 2 for X, Y, Z
    AlignEdgeEnum edge = eAlignMin;
    ReferenceEnum reference = eReferenceSelectionBounds;
    DistributeByEnum distributeBy = eDistributeCentres;

    // Randomize: each amount is drawn from [-range, range], scale from [scaleMin, scaleMax].
    double translateRange[3] = { 0., 0., 0. };
    double rotateRange[3] = { 0., 0., 0. }; // degrees
    bool upAxisOnly = false;
    int upAxis = 1;
    double scaleMin = 1.;
    double scaleMax = 1.;
    std::uint64_t seed = 1;
};

/**
 * @brief Moves every item so its min, centre or max along axis meets the reference: the combined
 * bounds of all items, or the last item's bounds (which then stays put).
 **/
std::vector<Matrix> align(const std::vector<Item>& items,
                          int axis,
                          AlignEdgeEnum edge,
                          ReferenceEnum reference);

/**
 * @brief Spaces the items along axis, ordered by their centres, with the first and last fixed:
 * equal centre spacing, or equal gaps between bounds. Fewer than three items do not move.
 **/
std::vector<Matrix> distribute(const std::vector<Item>& items,
                               int axis,
                               DistributeByEnum by);

/**
 * @brief A reproducible random translate, rotate and uniform scale per item, relative to its
 * current transform and turning about the centre of its bounds. The same seed and keys give the
 * same deltas on every build.
 **/
std::vector<Matrix> randomize(const std::vector<Item>& items,
                              const Command& command);

/// Runs the function command.kind names.
std::vector<Matrix> arrange(const std::vector<Item>& items,
                            const Command& command);

std::uint64_t hashKey(const std::string& key);
} // namespace SceneArrange

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENEARRANGE_H
