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

#ifndef Engine_Nodes_NodeBackgroundJobs_h
#define Engine_Nodes_NodeBackgroundJobs_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "Engine/EngineFwd.h"
#include "Global/Enums.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A node's background jobs, keyed by the knob that started each, used from the main thread
 * only: starting a job cancels the job of its key still running, only the latest job of a key may
 * end, and every job is cancelled when this is destroyed. Workers hold weak references only, so a
 * job neither keeps its node alive nor touches it once the node is gone.
 **/
class NodeBackgroundJobs {
public:
    typedef std::shared_ptr<std::atomic<bool>> Job;
    // Fills range and returns true when found, giving up once *cancelled turns true.
    typedef std::function<bool(const std::atomic<bool>* cancelled, std::array<double, 2>& range)> RangeCompute;
    // As RangeCompute, and may set *missing to say why nothing was found in place of the fixed message.
    typedef std::function<bool(const std::atomic<bool>* cancelled, std::array<double, 2>& range, std::string* missing)> ExplainedRangeCompute;
    // Shows message on the node; an empty message takes back what the owner posted last.
    typedef std::function<void(MessageTypeEnum type, const std::string& message)> MessagePost;

    explicit NodeBackgroundJobs(EffectInstance* owner);
    ~NodeBackgroundJobs();

    NodeBackgroundJobs(const NodeBackgroundJobs&) = delete;
    NodeBackgroundJobs& operator=(const NodeBackgroundJobs&) = delete;

    void cancel(const KnobI* key);
    void cancelAll();
    Job start(const KnobI* key) WARN_UNUSED_RETURN;
    // False, and nothing ended, unless job is still the latest job of key.
    bool end(const KnobI* key,
             const Job& job) WARN_UNUSED_RETURN;

    /**
     * @brief Runs @p compute on a worker thread, superseding the job last started from @p button,
     * and sets the two dimensions of @p rangeKnob from it on the main thread. Posts @p computing
     * meanwhile unless a warning or error shows, and takes it back when done. Posts @p missing and
     * keeps the range when @p compute is empty, finds nothing, or no application runs an event
     * loop. Setting the range is one undo entry named after @p button.
     **/
    void startRangeJob(const KnobButtonPtr& button,
                       const KnobDoubleWPtr& rangeKnob,
                       const RangeCompute& compute,
                       const std::string& computing,
                       const std::string& missing,
                       const MessagePost& post);

    /** @brief As above; a non-empty message @p compute leaves in its missing argument is posted instead of @p missing. */
    void startRangeJob(const KnobButtonPtr& button,
                       const KnobDoubleWPtr& rangeKnob,
                       const ExplainedRangeCompute& compute,
                       const std::string& computing,
                       const std::string& missing,
                       const MessagePost& post);

    /** @brief As above, setting the range's low end on @p minKnob and its high end on @p maxKnob, both in one undo entry. */
    void startRangeJob(const KnobButtonPtr& button,
                       const KnobDoubleWPtr& minKnob,
                       const KnobDoubleWPtr& maxKnob,
                       const ExplainedRangeCompute& compute,
                       const std::string& computing,
                       const std::string& missing,
                       const MessagePost& post);

private:
    void startJob(const KnobButtonPtr& button,
                  const KnobDoubleWPtr& lowKnob,
                  int lowDimension,
                  const KnobDoubleWPtr& highKnob,
                  int highDimension,
                  const ExplainedRangeCompute& compute,
                  const std::string& computing,
                  const std::string& missing,
                  const MessagePost& post);

    struct State {
        std::map<const KnobI*, Job> jobs;
    };

    static void finishRangeJob(const EffectInstancePtr& owner,
                               State* state,
                               const KnobI* button,
                               const std::string& label,
                               const Job& job,
                               const KnobDoubleWPtr& lowKnob,
                               int lowDimension,
                               const KnobDoubleWPtr& highKnob,
                               int highDimension,
                               bool found,
                               const std::array<double, 2>& range,
                               const std::string& computing,
                               const std::string& missing,
                               const MessagePost& post);

    EffectInstance* _owner;
    std::shared_ptr<State> _state;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_NodeBackgroundJobs_h
