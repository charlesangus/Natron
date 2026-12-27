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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetReadPins_h
#define Engine_Nodes_Network_CurveNet_CurveNetReadPins_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

class CurveNetCookScheduler;

/**
 * @brief The sets that knobs read from curve nodes, one pinned set for each node somebody reads.
 * An AppInstance owns one.
 *
 * A knob reading a node, through an export or an expression, takes the set it reads and the hash
 * it folds into its own content hash from one immutable Pin, so that both always come from the same
 * cook: a render running while a newer cook is on its way never caches the value of one set under
 * the hash of another.
 *
 * The pins are swapped on the main thread, when the scheduler publishes a set for a cook hash the
 * pin does not hold yet, and each reader of the node is then told to invalidate. A failed cook keeps
 * the last good set, as the scheduler does, and is noted on the pin for waitFor(), and so is a
 * user cancel that stands. Before the first publish the pin holds no set.
 *
 * Main thread only, but for pin() and waitFor().
 **/
class CurveNetReadPins {
public:
    struct Pin {
        /// The last good set, null before the first.
        CurveNetSampleSetConstPtr set;

        /// The content hash of the node that set was cooked for, 0 without a set.
        U64 cookHash = 0;

        /// Never the same for two pins with different sets, even across nodes and across a node
        /// read again after nobody read it; 0 only for a node nobody reads.
        U64 serial = 0;

        /// Why the last cook failed, empty when it did not; set stays the last good one.
        std::string error;

        /// The content hash of the node that failed, 0 without an error.
        U64 errorHash = 0;

        /// Names the node whose cook the user cancelled, this one or one it reads or depends on,
        /// while that cancel stands; empty otherwise. set stays the last good one.
        std::string cancelError;

        /// The content hash of the node the cancel stands for, 0 without one.
        U64 cancelledHash = 0;
    };

    typedef std::shared_ptr<const Pin> PinConstPtr;

    /// Told on the main thread, from the event loop, that the pin of the node it reads changed set.
    typedef std::function<void()> Reader;
    typedef std::shared_ptr<Reader> ReaderPtr;

    enum class WaitResult {
        eReady, //< the pin holds the set cooked for the hash
        eFailed, //< the node failed to cook for the hash
        eCancelled, //< the user cancelled the cook for the hash, of the node or one it needs
        eAborted, //< the caller aborted first
        eUnread, //< nobody reads the node, or the pins are being destroyed
    };

private:
    struct Implementation;
    struct Entry;

public:
    /**
     * @brief Keeps a reader of a node, and the node cooking, alive. Destroy it on the main thread;
     * it may outlive the node and the pins.
     **/
    class Handle {
    public:
        ~Handle();

        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;

    private:
        friend class CurveNetReadPins;

        Handle(const std::shared_ptr<Implementation>& pins,
               const std::shared_ptr<Entry>& entry,
               U64 id);

        std::weak_ptr<Implementation> _pins;
        std::weak_ptr<Entry> _entry;
        U64 _id;
    };

    /**
     * @brief scheduler cooks the nodes read, and outlives the pins. Main thread.
     **/
    explicit CurveNetReadPins(CurveNetCookScheduler* scheduler);

    /**
     * @brief Drops every subscription and ends every waitFor() with eUnread. Main thread.
     **/
    ~CurveNetReadPins();

    CurveNetReadPins(const CurveNetReadPins&) = delete;
    CurveNetReadPins& operator=(const CurveNetReadPins&) = delete;

    /**
     * @brief Makes reader read node until the handle dies. reader is held weakly, and called each
     * time the pin of node takes a new set. The node is cooked for the project range and for the
     * extra demand of all its readers together, which should be the frames they read outside that
     * range at a step of 1: the pin holds the set cooked with the project range, never one cooked
     * apart from it (CurveNetCookScheduler::isCookedApart()). Main thread.
     **/
    std::unique_ptr<Handle> acquire(const NodePtr& node,
                                    const ReaderPtr& reader,
                                    const CurveNetDemand& extraDemand = CurveNetDemand()) WARN_UNUSED_RETURN;

    /**
     * @brief The pin of node now, never null; one holding no set when nobody reads the node or
     * before its first publish. It never cooks and never waits. Any thread.
     **/
    PinConstPtr pin(const NodePtr& node) const WARN_UNUSED_RETURN;

    /**
     * @brief Every node somebody reads. Main thread.
     **/
    std::vector<NodePtr> readNodes() const WARN_UNUSED_RETURN;

    /**
     * @brief Waits until the pin of node holds the set cooked for hash, or the node failed to cook
     * for it or its cook was cancelled by the user, polling isAborted every few milliseconds
     * meanwhile. A failure's message, or the one naming the cancelled node, goes to error. A
     * cancelled cook never yields the previous set: it is not what the node gives for hash.
     * Any thread but the main one, which publishes the pins; called there it only checks once and
     * returns eAborted rather than wait.
     **/
    WaitResult waitFor(const NodePtr& node,
                       U64 hash,
                       const std::function<bool()>& isAborted,
                       std::string* error = nullptr) const WARN_UNUSED_RETURN;

    /**
     * @brief On a render thread, the pin of node holding the set cooked for the node's current
     * content hash, waited for with Python released until it is published or the render is
     * aborted. The hash is read again while waiting, so an edit of the node meanwhile makes it
     * wait for the set of the edited node. A failed cook aborts the render: a frame made of
     * values the node would not give is wrong, and so does a cook the user cancelled. Null when the
     * calling thread renders nothing, or the render is aborted first, or the cook failed or was
     * cancelled, or nobody reads the node. Any thread.
     **/
    PinConstPtr pinForRender(const NodePtr& node) const WARN_UNUSED_RETURN;

private:
    WaitResult waitUntilCooked(const NodePtr& node,
                               const std::function<U64()>& hashNow,
                               const std::function<bool()>& isAborted,
                               std::string* error = nullptr) const;

    const std::shared_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetReadPins_h
