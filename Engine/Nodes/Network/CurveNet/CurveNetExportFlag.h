/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetExportFlag_h
#define Engine_Nodes_Network_CurveNet_CurveNetExportFlag_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/NetworkNode.h"

#define kCurveNetNodeParamExport "export"
#define kCurveNetNodeParamExportPrefix "exportPrefix"

NATRON_NAMESPACE_ENTER

/**
 * @brief The Export and Export Prefix knobs of a curve node's Curve page. While Export is on, every
 * curve the node publishes drives the dimension of the node Export Prefix names whose Fetch Knob
 * curve name it has (translate_x drives translate.x), and names that match none are warned of.
 * Neither knob counts towards the cook hash: they change what is driven, not what is cooked.
 *
 * What is driven is known once the node has published; until then a render does not wait for it.
 **/
namespace CurveNetExportFlag {
/// The two attributes, for a layout's Curve page.
std::vector<NetworkAttribute> attributes(const std::string& page);

/// The two knobs, for a node that makes its Curve page itself.
void createKnobs(KnobHolder* holder, const KnobPagePtr& page);

/**
 * @brief Keeps node's export current with its two knobs from now on: they are taken out of the
 * hash and their edits followed. Call from initializeKnobs(), and refresh() once loaded.
 **/
void watch(const NodePtr& node);

/// Registers or removes the node's export as its two knobs say. Main thread.
void refresh(const NodePtr& node);

/// What the export of node makes of published. Main thread.
CurveNetExports::Binding bind(const NodePtr& node, const CurveNetSampleSet* published);
} // namespace CurveNetExportFlag

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetExportFlag_h
