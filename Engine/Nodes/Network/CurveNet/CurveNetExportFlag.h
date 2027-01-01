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

#include <map>
#include <memory>
#include <string>
#include <vector>

#include <QObject>

#include "Engine/EngineFwd.h"
#include "Engine/Knob.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExports.h"
#include "Engine/Nodes/Network/NetworkNode.h"

#define kCurveNetNodeParamExport "export"
#define kCurveNetNodeParamExportPrefix "exportPrefix"
#define kCurveNetNodeParamExportMode "exportMode"

// The choices of Export Mode, in order. Add drives a dimension with its own value plus the curve.
enum class CurveNetExportMode {
    Replace,
    Add,
};

NATRON_NAMESPACE_ENTER

/**
 * @brief The Export, Export Mode and Export Prefix knobs of a curve node's Curve page. While Export
 * is on, every curve the node publishes drives the dimension of the node Export Prefix names whose
 * Fetch Knob curve name it has (translate_x drives translate.x), and names that match none are
 * warned of. Export Mode says whether the curve replaces the dimension's own value or is added to
 * it. None of the knobs counts towards the cook hash: they change what is driven, not what is
 * cooked.
 *
 * What is driven is known once the node has published; until then a render does not wait for it.
 *
 * Export Prefix follows renames of the node it names and of the groups around that node, whether
 * Export is on or off, unless it is linked or has an expression. It is not rewritten while it
 * names nothing, and a deleted node is followed again when its deletion is undone. A node later
 * made, pasted or renamed under the name it holds is bound with no edit. Group From Selection or
 * ungrouping of the node it names rewrites it to name the copy that stands in for that node. A
 * paste or a duplicate of the node with the node it names makes the copy name the pasted copy.
 **/
namespace CurveNetExportFlag {
/// The three attributes, for a layout's Curve page.
std::vector<NetworkAttribute> attributes(const std::string& page);

/// The three knobs, for a node that makes its Curve page itself.
void createKnobs(KnobHolder* holder, const KnobPagePtr& page);

/**
 * @brief Keeps a node's export current with its knobs, and Export Prefix with the node it
 * names, for as long as it lives. The node holds it; a node without the knobs gets one that does
 * nothing. Main thread.
 **/
class Follower {
public:
    /// Takes the knobs out of the hash and follows their edits. Call from initializeKnobs().
    explicit Follower(const NodePtr& node);

    ~Follower();

    Follower(const Follower&) = delete;
    Follower& operator=(const Follower&) = delete;

    /// Finds the node Export Prefix names, and registers or removes the export as the knobs say.
    void refresh();

    /// For the holder's KnobHolder::onReadDependenciesChanged(): other knobs are left alone.
    void onReadDependenciesChanged(const KnobIPtr& reader, KnobReadDependencyChangeEnum change);

    /**
     * @brief For the holder's KnobHolder::onNodesPasted(): a prefix naming a node pasted alongside
     * this one, by the name it was copied with or through a group pasted with it, is rewritten to
     * name the pasted copy, as the paste rewrote expressions. Text naming any other node, or a
     * linked prefix or one with an expression, is left alone.
     **/
    void retargetPasted(const std::map<std::string, std::string>& oldNewScriptNames, const NodesList& pasted);

private:
    void resolve();
    void follow(const NodePtr& target);
    void followRename(const NodePtr& found);
    void onTargetChanged(bool renamed);
    void onNodesChanged(const CurveNetExports::StandIns& standIns);

    NodeWPtr _node;
    KnobIWPtr _prefix;
    std::unique_ptr<QObject> _context;
    std::vector<QMetaObject::Connection> _knobConnections;
    std::vector<QMetaObject::Connection> _targetConnections;
    CurveNetExports::NodesSubscription _nodesSubscription;

    // The node found, kept while the text it was found from finds nothing.
    NodeWPtr _found;
    std::string _text;
};

/// A Follower of node. Call from initializeKnobs(), and refresh() it once loaded.
std::unique_ptr<Follower> watch(const NodePtr& node);

/// What the export of node makes of published. Main thread.
CurveNetExports::Binding bind(const NodePtr& node, const CurveNetSampleSet* published);
} // namespace CurveNetExportFlag

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetExportFlag_h
