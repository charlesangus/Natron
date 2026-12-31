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

#include <list>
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

/// Frames from first to last; unbounded for a drive that holds at every frame.
struct VectorFollowDrivenFrames {
    bool driven = false;
    bool unbounded = false;
    double first = 0.;
    double last = 0.;
};

enum class VectorFollowLayerRole {
    ePoint,
    eFeather,
    eTranslate,
    eMatrix,
};

/// A curve of a follow layer and what of its item it drives.
struct VectorFollowLayerCurve {
    std::string name;
    KnobDoublePtr knob;
    VectorFollowLayerRole role = VectorFollowLayerRole::ePoint;
    // The point's index for a point or feather curve, the matrix entry for a matrix curve.
    int index = 0;
    // 0 for x, 1 for y.
    int component = 0;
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

/**
 * @brief The item name the point and feather curves of item's layer start with: the prefix its
 * existing curves carry, which differs from item's name after a rename, or else its name.
 * A second set of curves under the current name would drive the same point, adding to it twice.
 **/
std::string pointCurvePrefix(const RotoDrawableItemPtr& item);

std::string translateCurveName(int component);

std::string matrixCurveName(int index);

/// The network holding the layers of host's items, or null.
NodePtr networkOf(const NodePtr& host);

/**
 * @brief Removes the layers of items, and of the items inside the Roto layers among them, before
 * the items are deleted: a layer left behind would be found again by the next item of the same
 * name. The network stays, to hold the next layer. Returns the command that has removed them,
 * whose undo puts them back and whose redo removes them again, or null when no item had a layer.
 * Destroying the command while they are removed destroys them.
 **/
UndoCommandPtr removeLayersOf(const std::list<RotoItemPtr>& items) WARN_UNUSED_RETURN;

/**
 * @brief Moves the point and feather curves of bezier's layer with its points when points are
 * inserted or deleted: newIndexOf[i] maps an old point index to its new one, or to -1 for a
 * deleted point, whose curves are dropped. The layer drives points by index, so without this each curve
 * would drive whichever point took its index. Returns the command that has moved them, whose undo
 * puts them back and whose redo moves them again, or null when none moved.
 **/
UndoCommandPtr movePointCurves(const BezierPtr& bezier,
                               const std::vector<int>& newIndexOf) WARN_UNUSED_RETURN;

/// The Keyed Curves node of item's layer, or null when it has none.
NodePtr layerOf(const RotoDrawableItemPtr& item);

/// The Keyed Curves node of item's layer, made with the network when missing. Null, with *error set, when item has no host.
NodePtr ensureLayer(const RotoDrawableItemPtr& item,
                    std::string* error);

/// What item's layer adds to it at time, read from the Keyed Curves knobs: all zero without a layer.
VectorFollowLayerOffsets offsetsAt(const RotoDrawableItemPtr& item,
                                   double time);

/**
 * @brief Sets keys on curves of item's layer, made with the layer when missing, points the Exports
 * at what the layer's curves drive and turns the layer on. False, with *error set, for a curve name the layer
 * cannot hold or that drives nothing of item, such as a point curve of a stroke.
 **/
bool setKeys(const RotoDrawableItemPtr& item,
             const CurveNetKeyed::CurveKeys& keys,
             std::string* error);

/**
 * @brief Points item's Exports at what its layer's curves drive, turning each off while it drives
 * nothing, and every one off unless enabled.
 **/
void syncExports(const RotoDrawableItemPtr& item, bool enabled = true);

/// The curves of item's layer that drive something of it, in the order they were made.
std::vector<VectorFollowLayerCurve> curvesOf(const RotoDrawableItemPtr& item);

/**
 * @brief The frames over which curve networks drive item, its layer or any other export onto its
 * points or knobs. The layer counts from the first to the last key of its curves; another export
 * over the range of the curve it gives. Main thread only.
 **/
VectorFollowDrivenFrames drivenFrames(const RotoDrawableItemPtr& item);

/// Whether item has a layer holding a curve that drives something of it.
bool hasCurves(const RotoDrawableItemPtr& item);

/// Whether item's layer shows on it: false without curves, or once turned off.
bool isEnabled(const RotoDrawableItemPtr& item);

/**
 * @brief Removes every curve of the layers of items, which then show their own keys alone.
 * Returns the items that had curves. One undo command takes it back: handed over through undo
 * when given, otherwise pushed on the context's node; with nothing changed there is none.
 **/
std::list<RotoDrawableItemPtr> clearLayers(const RotoCurveContextPtr& context,
                                           const std::list<RotoDrawableItemPtr>& items,
                                           UndoCommandPtr* undo = 0);

/**
 * @brief Moves what the layers of items hold into their own keys, then clears the layers. Each
 * value a layer drives is keyed, on the item, at every key of the layer's curves and of its own
 * for that value, with its own value plus the layer's; a matrix layer's extraMatrix is keyed
 * with the layer's. This is what the item shows with its layer on, whether the layer is on or
 * not. Returns the items that had curves, and undoes as clearLayers() does.
 **/
std::list<RotoDrawableItemPtr> bakeLayers(const RotoCurveContextPtr& context,
                                          const std::list<RotoDrawableItemPtr>& items,
                                          UndoCommandPtr* undo = 0);

/**
 * @brief Turns the layers of items on or off: off, an item shows its own keys alone and its layer
 * keeps its curves. Returns the items whose layer changed, and undoes as clearLayers() does.
 **/
std::list<RotoDrawableItemPtr> setLayersEnabled(const RotoCurveContextPtr& context,
                                                const std::list<RotoDrawableItemPtr>& items,
                                                bool enabled,
                                                UndoCommandPtr* undo = 0);
} // namespace VectorFollowLayer

NATRON_NAMESPACE_EXIT

#endif // Engine_VectorFollowLayer_h
