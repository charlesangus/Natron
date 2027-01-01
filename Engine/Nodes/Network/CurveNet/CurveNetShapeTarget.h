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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetShapeTarget_h
#define Engine_Nodes_Network_CurveNet_CurveNetShapeTarget_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExportTarget.h"

#define kCurveNetShapeTargetPoints "points"
#define kCurveNetShapeTargetFeather "featherPoints"

NATRON_NAMESPACE_ENTER

class CurveNetExports;

/**
 * @brief The points or the feather of a shape as export targets: "Roto1.Bezier1.points" names
 * p0_x, p0_y, p1_x... of every control point, "Roto1.Bezier1.featherPoints" the same of the
 * feather points, and "Roto1.Bezier1.points.p2_y" a single one. The feather points are not named
 * feather, which is the shape's feather distance parameter. Each installs a live override of the
 * point through Bezier::setPointOverride().
 *
 * A target is a slot of the shape, the point at its index, and not a point object: undo replaces
 * the points of a shape, and its override stays on the slot.
 *
 * Main thread only.
 **/
namespace CurveNetShapeTarget {
/// Whether name is one of the parameters a shape's points are named through.
bool isPartName(const std::string& name);

/// Whether shape has the parts name names; false for the feather of a shape without one.
bool hasParts(const Bezier& shape, const std::string& name);

/// Whether dimension, "p2_y", names a part of shape; every part does when it is empty.
bool hasPart(const Bezier& shape, const std::string& dimension);

/**
 * @brief The targets name gives on shape, in point order with x before y; only the one dimension
 * names when it is not empty.
 **/
std::vector<CurveNetExportTargetPtr> targetsOf(const BezierPtr& shape, const std::string& name, const std::string& dimension);

/// The identity driver change notices give for any point of shape.
CurveNetExportTarget::Identity groupIdentity(const Bezier* shape);

/// One part: x (component 0) or y (component 1) of the control or feather point at index.
CurveNetExportTargetPtr target(const BezierPtr& shape, bool feather, int index, int component);

/**
 * @brief Clears every override of shape and has exports install them again, for after its points
 * were added, removed or replaced: an override sits on a point, while a target names an index.
 **/
void reinstall(CurveNetExports& exports, const BezierPtr& shape);

/// The node exporting to either coordinate of point, a control or feather point of a shape, or null.
NodePtr exporterOf(const CurveNetExports& exports, const BezierCPPtr& point);
} // namespace CurveNetShapeTarget

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetShapeTarget_h
