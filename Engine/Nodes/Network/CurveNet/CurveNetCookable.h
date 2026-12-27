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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetCookable_h
#define Engine_Nodes_Network_CurveNet_CurveNetCookable_h

#include "Global/Macros.h"

#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What a node knows, on the main thread, when it says which frames of an input it reads
 * (CurveNetCookable::inputDemand()).
 **/
struct CurveNetDemandContext {
    /// The node's resolved settings; null when they could not be resolved.
    const CurveNetCookSettings* settings = nullptr;

    /// The project frame rate and frame range.
    double fps = 24.;
    double projectStartFrame = 1.;
    double projectEndFrame = 1.;

    /// The lowest and highest sample rates the curves of the input may have.
    double inputMinimumRate = 24.;
    double inputMaximumRate = 24.;

    /// The most frames n samples of the input cover.
    double framesOfSamples(double n) const
    {
        return (inputMinimumRate > 0.) ? n * fps / inputMinimumRate : n;
    }

    /// The fewest frames n samples of the input cover.
    double fewestFramesOfSamples(double n) const
    {
        return (inputMaximumRate > 0.) ? n * fps / inputMaximumRate : n;
    }

    CurveNetDemand projectRange() const
    {
        return CurveNetDemand::frames(projectStartFrame, projectEndFrame);
    }
};

/**
 * @brief An effect of a curve network that cooks a CurveNetSampleSet over a range of frames: every
 * CurveNetNode, and the builders a curve network hosts. CurveNetCookScheduler cooks whatever
 * effect implements it.
 *
 * A cook has two steps, run by whoever schedules it:
 *  1. Main thread: note Node::getHashMarkCount(), then call resolveCookSettings(). It resolves
 *     what comes from the project (range, frame rate) and from the Curve page, all of which is
 *     one value for the whole cook.
 *  2. Any one worker thread, never a render thread: cook() with a CurveNetCookContext made of those
 *     settings and the upstream sets.
 * The result is good only if the hash mark count, read again on the main thread, has not moved.
 * The content hash covers all a cook reads: the knobs, the inputs, the project frame rate, and the
 * project range when dependsOnProjectFrameRange().
 *
 * What cook() may read of the effect, live, from the worker:
 *  - Its knobs, through CurveNetNode::sampleKnob() and the readers a CurveNetNode has. Each read is
 *    safe while the user edits, but two reads may fall on either side of an edit. A cook must
 *    therefore cope with any combination of values without crashing or looping forever; the wrong
 *    result it may give is dropped, since an edit moves the hash mark count.
 *  - Nothing else that the main thread changes. An effect with state beyond its knobs, such as a
 *    list of knobs that grows, a resolved target or code made from inner nodes, must publish it
 *    from the main thread as an immutable object swapped atomically, and take one copy of the
 *    pointer in cook().
 * Knob::getValue() is not allowed in a cook: it reads at the timeline's current frame, which the
 * content hash does not cover. Expressions take the Python lock, so nothing may wait for a cook
 * while holding it.
 *
 * An effect that passesFirstInputThrough() is not cooked: its set is its first input's, shared.
 *
 * A cook may also need other curve nodes cooked first without reading their sets, such as the
 * networks that drive knobs an image it renders reads: a render inside a cook must never wait for
 * another cook. It lists them in appendCookDependencies(). For an edit of one to cook it again,
 * its hash must move once that one publishes. A driven knob or a curveNet() read moves when it
 * takes the published set, so a hash that folds the knob's holder needs nothing more. Otherwise
 * it folds their stored hashes in through EffectInstance::appendNodeContentHash(), lists them in
 * appendExtraHashSources(), and must be among their hash dependents, or its stored hash goes stale
 * when they are edited.
 *
 * Before cooking, the scheduler asks every effect, from the curves it is asked for down to the
 * generators, which frames of each input it reads (inputDemand()). A generator whose curves are
 * unbounded is cooked over the frames asked of it, and a cook is kept per content hash and frames
 * asked whenever those frames change what it makes.
 *
 * An expression that fails at some frames only changes its validity, which the content hash covers,
 * during every cook. Whoever schedules cooks must not start over for that alone: a failed cook
 * whose effect was not edited stands.
 *
 * cook() sets no knob, posts no message and keeps nothing on the effect; it reports through its
 * return value, *error and CurveNetCookContext::addWarning() only. Two cooks of an effect may
 * overlap when a cancelled one is still winding down.
 **/
class CurveNetCookable {
public:
    CurveNetCookable() = default;

    CurveNetCookable(const CurveNetCookable&) = delete;
    CurveNetCookable& operator=(const CurveNetCookable&) = delete;

    virtual ~CurveNetCookable() { }

    /**
     * @brief Resolves the settings of a cook. False, with *error (may be null) set, when they
     * cannot be. Main thread.
     **/
    virtual bool resolveCookSettings(CurveNetCookSettings* settings,
                                     std::string* error) const
        = 0;

    /**
     * @brief True when the effect's set is the one its first input reads, or an empty one with
     * nothing connected there, whatever its other knobs and inputs hold, such as when it is
     * disabled. Main thread.
     **/
    virtual bool passesFirstInputThrough() const = 0;

    /**
     * @brief Computes the curves into *out, an empty set. False when it failed, with *error set,
     * or when it stopped because context.isCancelled(), whatever *error holds; *out is then to be
     * dropped. It polls for cancelling at least every kCurveNetCookCancelInterval samples. Memory
     * running out throws std::bad_alloc, which the caller reports. Neither pointer is null.
     **/
    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error)
        = 0;

    /**
     * @brief Whether the cook reads the project frame range. Any thread; it evaluates no
     * expression.
     **/
    virtual bool dependsOnProjectFrameRange() const = 0;

    /**
     * @brief The frames of input the cook reads when it is asked for the frames of output, which
     * is never empty. The default reads the same frames, as a node that works frame by frame does.
     * Main thread.
     **/
    virtual CurveNetDemand inputDemand(const CurveNetDemand& output,
                                       int input,
                                       const CurveNetDemandContext& context) const
    {
        (void)input;
        (void)context;

        return output;
    }

    /**
     * @brief Appends the curve nodes to cook before this one besides its inputs. They are cooked
     * as inputs are, and a failure of one fails this cook, but their sets are not passed to cook().
     * Main thread.
     **/
    virtual void appendCookDependencies(std::vector<NodePtr>* nodes) const
    {
        (void)nodes;
    }

    /**
     * @brief Appends what knob, one of this effect's, is told to read, whether or not the effect
     * refused to: parameter dimensions (-1 for all) and nodes whose output it reads. The cycle
     * searches follow these, so that every node of a cycle refuses it whatever order the nodes
     * were told in. Main thread.
     **/
    virtual void appendToldReads(const KnobI& knob,
                                 std::vector<std::pair<KnobIPtr, int>>* dimensions,
                                 std::vector<NodePtr>* nodes) const
    {
        (void)knob;
        (void)dimensions;
        (void)nodes;
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetCookable_h
