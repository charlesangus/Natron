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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetKnobPaths_h
#define Engine_Nodes_Network_CurveNet_CurveNetKnobPaths_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/KnobItemOwner.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief One path of a list of knob paths, as a curve node reading or writing other nodes'
 * parameters gives them, and what it was resolved to.
 **/
struct CurveNetKnobPath {
    /// Where it stands in the text.
    std::size_t begin = 0;
    std::string text;
    bool projectOnly = false;

    /// How the text was split when it was resolved. item is empty for a parameter of the node
    /// itself, and dimension when none was given.
    std::string node;
    std::string item;
    std::string knob;
    std::string dimension;

    /// Kept while the path resolves to nothing, so that undoing a deletion is still announced.
    NodeWPtr foundNode;
    std::weak_ptr<KnobItemOwner> foundItem;
    std::vector<std::pair<KnobIWPtr, int>> found;

    /// Empty when it is resolved to numeric knobs.
    std::string error;

    /// Why the node holding the path must not depend on found, empty when it may. The resolving
    /// functions leave it alone.
    std::string refusal;
};

/**
 * @brief Parsing and resolving lists of knob paths for a curve node, its reader.
 *
 * A list is separated by whitespace, each path "Node.parameter" or "Node.parameter.dimension",
 * where Node may be a path through groups, "Group.Node". Without a dimension all of them are
 * named. The parameter part may hold the wildcards of matchCurveNames(), which select among the
 * node's numeric parameters that can be animated, in the node's order.
 *
 * A parameter may also be one of an item of the node: "Roto1.Layer1.Bezier1.translate" names a
 * shape of a Roto, RotoPaint or SplineWarp node through its layers, where the outer layers may be
 * left out ("Roto1.Bezier1.translate"), and "Tracker1.track1.centerPoint" a track. A parameter of
 * the node itself wins over an item's that the same text could name. Wildcards apply to the
 * parameter part only.
 *
 * A node path is looked up in the group that holds the reader, where the name of a sibling is
 * enough, then in each group around it, and last in the project, where it is the full name. The
 * nearest group with a node of that path wins, whether or not that node has the parameter.
 * "app." in front looks in the project only.
 *
 * Main thread only, except enclosingGroup(), enclosingNetwork(), scopes(), findNode() and findNodeByPath(), which
 * curveNet() calls on render threads: they read the node graph under its own locks only.
 **/
namespace CurveNetKnobPaths {
/// Whether text holds * or ?.
bool hasWildcard(const std::string& text);

/// Whether knob holds numbers over time: buttons, pages and the like do not.
bool isNumber(KnobI* knob);

/// The index of the dimension of knob named name, or -1.
int findDimension(const KnobI& knob, const std::string& name);

/// Whether knob, or a knob it is linked to, has an expression on its first dimension.
bool hasExpressionInChain(KnobIPtr knob);

/// The node of the group node is in, or null in the project.
NodePtr enclosingGroup(const Node& node);

/// The outermost curve network node is in, or null.
NodePtr enclosingNetwork(NodePtr node);

/// "Node.parameter", with the dimension if the parameter has several, and "Node.item.parameter" for
/// a parameter of an item of the node.
std::string dimensionPath(const KnobI& knob, int dimension);

/// "size", or "translate_x" for a dimension of a parameter with several.
std::string curveName(const KnobI& knob, int dimension);

/// The collections a node path is looked for in, nearest first.
std::vector<NodeCollectionPtr> scopes(const NodePtr& reader, bool projectOnly);

/// The node of nodePath in the nearest scope holding one, or null.
NodePtr findNode(const NodePtr& reader, const std::string& nodePath, bool projectOnly);

/// The node a node path names, which may start with "app." as a knob path may, or null.
NodePtr findNodeByPath(const NodePtr& reader, const std::string& text);

/**
 * @brief Rewrites nodePath, and projectOnly, to name node again if it no longer does, keeping as
 * many names as it had unless the full name is needed. Returns whether it names node.
 **/
bool reachNode(const NodePtr& reader, const NodePtr& node, std::string* nodePath, bool* projectOnly);

/// Whether node, or a group around it, is deleted or being destroyed.
bool isDeleted(NodePtr node);

/// text, a node path as findNodeByPath() reads it, rewritten to name node again, or text when it cannot.
std::string followNodeRename(const NodePtr& reader, const std::string& text, const NodePtr& node);

/**
 * @brief text, a node path as findNodeByPath() reads it, rewritten after a paste to name the copy
 * of a node pasted alongside reader: by the name the node was copied with, oldNewScriptNames
 * mapping it to the pasted one, or through a group pasted with it. text when it names a pasted
 * node already, or when the rewritten text would name a node that is not in pasted.
 **/
std::string retargetPastedNode(const NodePtr& reader,
                               const std::string& text,
                               const std::map<std::string, std::string>& oldNewScriptNames,
                               const NodesList& pasted);

/// text, parameter paths as resolve() reads them, each rewritten as retargetPastedNode() does.
std::string retargetPastedPaths(const NodePtr& reader,
                                const std::string& text,
                                const std::map<std::string, std::string>& oldNewScriptNames,
                                const NodesList& pasted);

/**
 * @brief Resolves path->text, setting what it was split into, foundNode, found and error;
 * knobs in ignored are not found.
 **/
void locate(const NodePtr& reader, const std::set<const KnobI*>& ignored, CurveNetKnobPath* path, bool allowShapeParts = false);

/**
 * @brief Whether path names the points or feather of a shape (CurveNetShapeTarget), which
 * locate() finds only when allowed to: foundItem is the shape, knob the part name and found
 * stays empty.
 **/
bool isShapeParts(const CurveNetKnobPath& path);

/**
 * @brief Splits text at whitespace and locates each path. A path that finds nothing keeps what
 * the path of the same text in previous found, but for knobs gone or in ignored, with the new
 * error: a deletion that is undone is then still announced.
 **/
std::vector<CurveNetKnobPath> resolve(const NodePtr& reader,
                                      const std::string& text,
                                      const std::set<const KnobI*>& ignored,
                                      const std::vector<CurveNetKnobPath>& previous,
                                      bool allowShapeParts = false);

/// Whether two resolutions found the same dimensions in the same order.
bool sameReads(const std::vector<CurveNetKnobPath>& a, const std::vector<CurveNetKnobPath>& b);

/// Whether the paths may name something else than what they were resolved to.
bool isStale(const std::vector<CurveNetKnobPath>& paths);

/**
 * @brief text, which paths were resolved from, with each path that no longer names the parameter
 * it found rewritten to name it again, after a rename of the node, a group around it, an item or
 * a layer around it, or the parameter.
 **/
std::string followRenames(const NodePtr& reader,
                          const std::string& text,
                          const std::vector<CurveNetKnobPath>& paths);

/**
 * @brief text, which paths were resolved from, with each path found on a deleted node rewritten
 * to name the same parameter of the node standIns pairs it with, when that one is not deleted:
 * the copy Group From Selection or ungrouping puts in place of the node, or the original that
 * undoing it puts back.
 **/
std::string followStandIns(const NodePtr& reader,
                           const std::string& text,
                           const std::vector<CurveNetKnobPath>& paths,
                           const std::vector<std::pair<NodePtr, NodePtr>>& standIns);
} // namespace CurveNetKnobPaths

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetKnobPaths_h
