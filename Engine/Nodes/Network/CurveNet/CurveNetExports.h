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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetExports_h
#define Engine_Nodes_Network_CurveNet_CurveNetExports_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QObject>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetExportTarget.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetReadPins.h"
#include "Global/Enums.h"

NATRON_NAMESPACE_ENTER

class CurveNetKnobDrivers;

/**
 * @brief The exports of a project: which curve of which curve node overrides which knob dimension
 * (KnobHelper::setValueOverride()), or other CurveNetExportTarget. AppInstance owns one.
 *
 * Exporters
 *  - A node exports through a binder, which the registry calls with the set the node last
 *    published, null before the first, and which says which of its curves go to which dimensions.
 *    The node calls refresh() whenever what the binder returns may have changed; the registry calls
 *    it again itself each time the node publishes a set.
 *  - The bindings are recomputed together from the event loop, never while the project loads:
 *    flush() does it at once.
 *
 * Rules
 *  - Two exports to one dimension: the one later in board order wins, and both are warned of the
 *    other. Board order is the project's nodes in their order, depth first through groups.
 *  - A dimension of a node inside the exporting network, or one that depends on that network
 *    through a link, an expression, the metadata it reads or the curves it reads through
 *    curveNet(), is refused with an error naming it.
 *  - The dimensions an exporter wins are declared to CurveNetKnobDrivers before their overrides are
 *    installed.
 *  - Deleting an exporter, or the network it is in, clears its overrides and says how many
 *    parameters it stopped driving; undoing the deletion installs them again.
 *  - Nothing is saved: the exporters register again after a load.
 *  - Subscribers are told, once the overrides are installed or cleared, whenever a dimension
 *    starts or stops being driven or changes exporter.
 *
 * Renders
 *  - A dimension driven by an export reads the last set its exporter published, the one its hash
 *    folds, and takes the next one when the main thread swaps the pin. A render thread reading it
 *    before the first set is published waits for the set of the exporter's current hash, giving
 *    up as soon as the render is aborted, and a failed or cancelled cook aborts the render. Elsewhere it reads
 *    the knob's own value before the first set.
 *  - waitForDrivenValues() makes the main thread wait for every exporter, and every node read
 *    through curveNet(), before a render that it then blocks on starts.
 *
 * Main thread only.
 **/
class CurveNetExports {
public:
    struct Target {
        /// The curve read: by its name, or the order-th curve matching pattern when order >= 0.
        std::string curve;
        int order = -1;
        std::string pattern;

        /// What it drives: target, or the dimension of knob when target is null.
        KnobIPtr knob;
        int dimension = 0;
        CurveNetExportTargetPtr target;

        /// Whether the curve is added to what it drives (KnobValueOverride::isAdditive()) instead
        /// of replacing it.
        bool additive = false;
    };

    struct Binding {
        std::vector<Target> targets;

        /// Shown on the exporter with what the registry adds; an error wins over warnings.
        std::string error;
        std::string warning;
    };

    typedef std::function<Binding(const CurveNetSampleSet* published)> Binder;

    /// A target an override of this registry gives, and the node exporting to it.
    struct Driven {
        KnobIPtr knob; //< null for a target that is not a knob dimension, a shape's point for instance
        int dimension = 0;
        NodePtr exporter;
        NodePtr owner; //< CurveNetExportTarget::getOwnerNode()
        CurveNetExportTargetPtr target;
    };

    /// May call back into the registry, subscribe and drop subscriptions.
    typedef std::function<void()> Callback;

    /// Keeps a callback registered. It may outlive the registry.
    typedef std::shared_ptr<const Callback> Subscription;

    /// app owns the drivers and pins this uses, and outlives this.
    explicit CurveNetExports(AppInstance* app);

    /// Clears every override it installed.
    ~CurveNetExports();

    CurveNetExports(const CurveNetExports&) = delete;
    CurveNetExports& operator=(const CurveNetExports&) = delete;

    /**
     * @brief Makes node export through binder, replacing what it exported before.
     **/
    void setExporter(const NodePtr& node, const Binder& binder);

    /**
     * @brief Stops node exporting. The dimensions it drives give their own values on return.
     **/
    void removeExporter(const NodePtr& node);

    /**
     * @brief Asks for a recompute because what the binder of node returns may have changed.
     **/
    void refresh(const NodePtr& node);

    /**
     * @brief Forgets the overrides installed on the targets of group, which their owner has
     * already cleared, and asks for a recompute that installs them again. For a group whose
     * targets are addressed by an index that now names other parts.
     **/
    void reinstallGroup(const CurveNetExportTarget::Identity& group);

    /// Recomputes now if one is due, unless the project loads or closes.
    void flush();

    /**
     * @brief Drops every exporter and override without a message, for a project that closes.
     **/
    void clear();

    /**
     * @brief Asks for a recompute because a dimension may have come to depend on a network, for
     * a refusal to show as soon as an exported dimension depends on its own exporter.
     **/
    void refreshAll();

    /**
     * @brief Runs the event loop, with Python released and user input held off, until the set of every
     * node read, by an exporter or through curveNet(), is published for its current hash or
     * failed or had its cook cancelled by the user, or isAborted. False when one failed, with its
     * message in *error, or when a cancel stands for it, with a message naming the cancelled node,
     * or when aborted.
     * A wait of several seconds logs the nodes still cooking.
     **/
    bool waitForDrivenValues(const std::function<bool()>& isAborted,
                             std::string* error = nullptr);

    /**
     * @brief The exporter whose override gives a dimension, or null.
     **/
    NodePtr getExporter(const KnobI& knob, int dimension) const WARN_UNUSED_RETURN;

    /// The exporter whose override a target takes, or null.
    NodePtr getExporter(const CurveNetExportTarget::Identity& target) const WARN_UNUSED_RETURN;

    /**
     * @brief The message the registry last showed on node, error or warning, empty for none.
     **/
    std::string getMessage(const NodePtr& node) const WARN_UNUSED_RETURN;

    /**
     * @brief Every target an override gives whose object is still alive.
     **/
    std::vector<Driven> getDriven() const WARN_UNUSED_RETURN;

    /**
     * @brief Calls callback on every change of getDriven()'s dimensions or exporters, for as long
     * as the returned object is kept. Not for a new set published to the same binding.
     **/
    Subscription subscribe(const Callback& callback) WARN_UNUSED_RETURN;

    /// Pairs of a node and the node that now stands in for it, each pair both ways.
    typedef std::vector<std::pair<NodePtr, NodePtr>> StandIns;

    /// May call back into the registry, subscribe and drop subscriptions.
    typedef std::function<void(const StandIns& standIns)> NodesCallback;

    /// Keeps a nodes callback registered. It may outlive the registry.
    typedef std::shared_ptr<const NodesCallback> NodesSubscription;

    /**
     * @brief Calls callback, on the next turn of the event loop, after any node was made, put
     * back or renamed, or swapped identities, for as long as the returned object is kept. An
     * export naming nodes by text then finds them again: a deleted target's name may have been
     * given to a new node. standIns holds the pairs onIdentitySwapped() was told of since the
     * last call.
     **/
    NodesSubscription subscribeNodes(const NodesCallback& callback) WARN_UNUSED_RETURN;

    /// A node was made, put back or renamed.
    void onNodesChanged();

    /**
     * @brief a and b swapped identities (Node::swapIdentity()): a copy that Group From Selection
     * or ungrouping makes stands in for its original, and the original for it on undo.
     **/
    void onIdentitySwapped(const NodePtr& a, const NodePtr& b);

private:
    typedef CurveNetExportTarget::Identity Dimension;

    struct Exporter {
        NodeWPtr node;
        Binder binder;
        CurveNetReadPins::ReaderPtr reader;
        std::unique_ptr<CurveNetReadPins::Handle> handle;
        std::vector<QMetaObject::Connection> connections;
        bool wasLive = false;
        std::size_t drivenCount = 0;
        std::string message; //< as shown on the node, empty for none
    };

    struct Installed {
        CurveNetExportTargetPtr target;
        NodeWPtr exporter;
        KnobValueOverridePtr valueOverride;
        std::string curve;
        int order = -1;
        std::string pattern;
        bool additive = false;
        CurveNetReadPins::PinConstPtr pin;
    };

    CurveNetKnobDrivers* drivers() const;
    CurveNetReadPins* pins() const;
    void schedule();
    void recompute();
    void watch(Exporter* exporter);
    void showMessage(Exporter* exporter, MessageTypeEnum type, const std::string& message);
    void clearOverride(const Installed& installed);
    void notify();
    void notifyNodes();

    AppInstance* const _app;
    std::map<const Node*, std::unique_ptr<Exporter>> _exporters;
    std::map<Dimension, Installed> _installed;
    bool _scheduled = false;
    bool _due = false;
    bool _drivenChanged = false;
    std::vector<std::weak_ptr<const Callback>> _callbacks;
    std::vector<std::weak_ptr<const NodesCallback>> _nodesCallbacks;
    std::vector<std::pair<NodeWPtr, NodeWPtr>> _swapped;
    bool _nodesScheduled = false;

    // Receives what is connected and queued, so that nothing arrives once this is destroyed.
    QObject _context;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetExports_h
