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

#ifndef Engine_Nodes_Deep_DeepReadWorker_h
#define Engine_Nodes_Deep_DeepReadWorker_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A worker thread that reads upstream of a node off the main thread, one read at a time,
 * for a node that must not stall the UI while it samples its inputs.
 *
 * A new request aborts the read still running and replaces any read not started yet. The worker
 * holds the node only weakly while a read waits; while one runs it holds the node strongly and
 * hands that reference back to the main thread with the result, so the node, and with it this
 * worker, is only ever destroyed on the main thread and shutdown() can always join.
 **/
class DeepReadWorker {
public:
    /**
     * @brief Runs on the main thread once a read has finished unaborted, while the node is still
     * alive and still holds the effect the read ran on.
     **/
    typedef std::function<void()> Delivery;

    /**
     * @brief Runs on the worker thread with the node's effect. It reads, checking abortInfo, and
     * returns true with *deliver set to what shows the result, or false when there is nothing to
     * show. It must not own a reference to the node: it is destroyed on the worker thread.
     **/
    typedef std::function<bool(EffectInstance* effect, const AbortableRenderInfoPtr& abortInfo, Delivery* deliver)> Read;

    DeepReadWorker();

    /**
     * @brief Calls shutdown().
     **/
    ~DeepReadWorker();

    /**
     * @brief Queues read for node, aborting the read still running. Does nothing after shutdown().
     **/
    void request(const NodeWPtr& node,
                 const Read& read);

    /**
     * @brief Aborts the running read and drops the one not started yet. When blocking, waits for
     * the running read to return, unless called from the worker thread.
     **/
    void cancel(bool blocking);

    /**
     * @brief Aborts every read and joins the worker thread. No read is accepted afterwards.
     **/
    void shutdown();

private:
    DeepReadWorker(const DeepReadWorker&) = delete;
    DeepReadWorker& operator=(const DeepReadWorker&) = delete;

    struct Imp;
    std::unique_ptr<Imp> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepReadWorker_h
