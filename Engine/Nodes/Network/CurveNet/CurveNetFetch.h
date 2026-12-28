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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetFetch_h
#define Engine_Nodes_Network_CurveNet_CurveNetFetch_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobDrivers.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetKnobPaths.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_FETCH "curve_Fetch"

#define kCurveNetFetchParamKnobs "knobs"
#define kCurveNetFetchParamCurveNames "curveNames"
#define kCurveNetFetchParamCustomNames "customNames"

NATRON_NAMESPACE_ENTER

// The choices of curveNames, in order.
enum class CurveNetFetchNaming {
    KnobName,
    NodeAndKnob,
    Custom,
};

/**
 * @brief Makes a curve of each parameter dimension that knobs names, holding the value the
 * parameter returns at each sample's frame.
 *
 * knobs is a list of paths separated by whitespace, each "Node.parameter" or
 * "Node.parameter.dimension", where Node may be a path through groups, "Group.Node". Without a
 * dimension all of them are fetched. The parameter part may hold the wildcards of
 * matchCurveNames(), which select among the node's numeric parameters that can be animated, in
 * the node's order. A path that names no numeric parameter fails the cook with an error naming it.
 *
 * A node path is looked up in the group that holds this node, where the name of a sibling is
 * enough, then in each group around it, and last in the project, where it is the full name. The
 * nearest group with a node of that path wins, whether or not that node has the parameter.
 * "app." in front looks in the project only.
 *
 * Curves are named after curveNames:
 *  - KnobName: "size", or "translate_x" for a parameter with several dimensions.
 *  - NodeAndKnob: the same after the node's own script name, "Transform1_translate_x".
 *  - Custom: the names customNames expands to, one per fetched dimension, in order.
 * Two curves of one name are an error.
 *
 * A path keeps the parameter it was resolved to for as long as that exists, and is rewritten in
 * knobs when the node, a group around it or the parameter is renamed. The exception is a knobs
 * that is linked to another parameter, which is not this node's to write. A missing parameter is
 * looked for again after any change in the project. A node created nearer than the one a path
 * already found is only considered at the next edit of knobs or load.
 *
 * knobs takes no expression: a knob depends either on what its expression reads or on what it is
 * told to, and this node needs the second.
 *
 * Cycles
 *  - A parameter that depends on this node fails the cook with an error naming it, and is not
 *    depended on, so that no hash or refresh goes round the cycle. The error goes with the cycle.
 *  - What counts is followed in the units a hash folds. A parameter is one dimension: it depends on
 *    the dimensions its expression and links read, and on what a Fetch Knob's knobs names. Another
 *    parameter of a node that depends on this one is therefore free to be fetched. A read of a
 *    node's metadata depends on all that node's hash does: its parameters and its inputs.
 *  - A dimension driven by a curve node (CurveNetKnobDrivers) depends on the whole network of that
 *    node, all its nodes included. Wiring a network differently, or disabling a node of it, then
 *    neither makes nor breaks a cycle.
 *  - Of the fetches in one cycle all are refused, not only the last made, so the outcome does not
 *    depend on the order in which a project is loaded or edited.
 *  - A refused parameter is still followed: a rename and a deletion of its node through the node's
 *    signals, the end of the cycle by looking again. That happens at once on a change of a driver of
 *    anything the last look reached, and otherwise with the next batch of hash marks if a link, an
 *    expression, a connection, a node or a Fetch Knob changed somewhere.
 *
 * Threads: names are resolved on the main thread and published as an immutable object. A cook
 * keeps the nodes it reads alive, and lets go of them on the main thread.
 **/
class CurveNetFetch
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetFetch(NodePtr node);

    virtual ~CurveNetFetch();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// Covers what the names of the curves and the resolution error come from, which the content
    /// of knobs alone does not say.
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;

    /// The dimensions knobs names, those it refuses included.
    virtual void appendToldReads(const KnobI& knob,
                                 std::vector<std::pair<KnobIPtr, int>>* dimensions,
                                 std::vector<NodePtr>* nodes) const OVERRIDE FINAL;

    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void onReadDependenciesChanged(const KnobIPtr& reader,
                                           int dimension,
                                           KnobReadDependencyChangeEnum change,
                                           const std::string& oldName,
                                           const std::string& newName) OVERRIDE FINAL;

    virtual void onNodesPasted(const std::map<std::string, std::string>& oldNewScriptNames,
                               const NodesList& pasted) OVERRIDE FINAL;

private:
    typedef CurveNetKnobPath Path;
    struct Resolved;
    struct Pins;

    // Moves with everything that can make or break a cycle, except the drivers of knobs.
    struct GraphStamp {
        U64 knobs = 0;
        U64 nodes = 0;
        U64 toldReads = 0;

        bool operator==(const GraphStamp& other) const
        {
            return (knobs == other.knobs) && (nodes == other.nodes) && (toldReads == other.toldReads);
        }
    };

    static GraphStamp currentGraphStamp();

    // Resolves the text of knobs again and publishes the result, leaving out ignored.
    void resolve(const std::set<const KnobI*>& ignored = std::set<const KnobI*>());

    // Looks for cycles again and publishes what _paths found, leaving out the paths in one.
    void publish();
    void followRefusedPaths();
    void onDriversChanged();
    void onRefusedNodeRenamed();
    void onRefusedNodeLinksChanged();
    bool isProjectOpen() const;

    // Whether the paths may name something else than what they were resolved to.
    bool isStale() const;

    // resolve(), if something that is not announced may have changed the result.
    void refresh();

    // Rewrites the paths that no longer name the parameter they were resolved to.
    void followRenames();
    void refreshCustomNamesEnabled();
    std::shared_ptr<const Resolved> getResolved() const;

    // Main thread only: what the published object was made from.
    std::string _text;
    std::vector<Path> _paths;
    std::string _textError;
    bool _hasExpression;
    GraphStamp _searchedAt;
    std::set<CurveNetKnobDrivers::Dimension> _searched; //< what the last look for cycles reached
    std::vector<QMetaObject::Connection> _refusedConnections;
    CurveNetKnobDrivers::Subscription _drivers;
    std::unique_ptr<Node::HashMarkObserver> _observer;

    mutable std::mutex _mutex;
    std::shared_ptr<const Resolved> _resolved;
    std::vector<std::weak_ptr<Pins>> _pins;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetFetchPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetFetch_h
