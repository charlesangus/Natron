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

#ifndef Engine_VectorFollowLayer_h
#define Engine_VectorFollowLayer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKeyed.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What the follow layer of a curve item adds to it at one time. A point or feather point with
 * no layer curve on a component has 0 there.
 **/
struct VectorFollowLayerOffsets {
    std::vector<std::pair<double, double>> points;
    std::vector<std::pair<double, double>> feathers;
    double translateX = 0.;
    double translateY = 0.;
    // The layer gives the item's extraMatrix in place of its own when it has all nine curves.
    bool hasMatrix = false;
    double matrix[9] = { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
};

/**
 * @brief The follow layer of the curve items of a Roto, RotoPaint or SplineWarp node: animation a
 * follow writes on top of the items' own keys rather than into them.
 *
 * The layer of a host node is a Curve Network beside it, made by the first item given a layer. In
 * it each item with a layer has a Keyed Curves node holding its curves, which feeds two Export
 * nodes, both matching In Order. One, in Add mode, adds the point, feather and translate curves to
 * the item's own values; the other, in Replace mode, gives the item's extraMatrix the nine
 * extraMatrix curves when there are all nine. Each Export is off while it has nothing to drive.
 *
 * The curves are named as Curve Shape names them, after the item's name when the curve was made:
 * Blob_p0_x and Blob_f0_y for a point and a feather point of Blob, translate_x, and extraMatrix_0 to
 * extraMatrix_8. Only the part after the item's name says what a curve drives, so a renamed item
 * keeps its layer. The Exports' target paths follow renames of the host and the item, which is how
 * an item's layer is found again.
 *
 * Main thread only. Every edit is undoable, inside the undo step of its caller or one of its own.
 **/
namespace VectorFollowLayer {
std::string pointCurveName(const std::string& itemName,
                           int index,
                           bool feather,
                           int component);

std::string translateCurveName(int component);

std::string matrixCurveName(int index);

/// The network holding the layers of host's items, or null.
NodePtr networkOf(const NodePtr& host);

/// The Keyed Curves node of item's layer, or null when it has none.
NodePtr layerOf(const RotoDrawableItemPtr& item);

/// The Keyed Curves node of item's layer, made with the network when missing. Null, with *error set, when item has no host.
NodePtr ensureLayer(const RotoDrawableItemPtr& item,
                    std::string* error);

/// What item's layer adds to it at time, read from the Keyed Curves knobs: all zero without a layer.
VectorFollowLayerOffsets offsetsAt(const RotoDrawableItemPtr& item,
                                   double time);

/**
 * @brief Sets keys on curves of item's layer, made with the layer when missing, and points the
 * Exports at what the layer's curves drive. False, with *error set, for a curve name the layer
 * cannot hold or that drives nothing of item, such as a point curve of a stroke.
 **/
bool setKeys(const RotoDrawableItemPtr& item,
             const CurveNetKeyed::CurveKeys& keys,
             std::string* error);

/// Points item's Exports at what its layer's curves drive, turning each off while it drives nothing.
void syncExports(const RotoDrawableItemPtr& item);
} // namespace VectorFollowLayer

NATRON_NAMESPACE_EXIT

#endif // Engine_VectorFollowLayer_h
