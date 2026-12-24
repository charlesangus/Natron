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

#ifndef Engine_GpuPlacement_h
#define Engine_GpuPlacement_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GpuWeight.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/RenderScheduler.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief What PlacementInputs::canRenderOnGpu may say about a task it refuses. detail stays empty when the refusal has
 * nothing more specific to say than its reason.
 **/
struct GpuRefusal {
    FrameGraph::PlacementReason reason = FrameGraph::PlacementReason::NoGpuPath;
    std::string detail;
};

/**
 * @brief What placeGraph() asks about the tasks of a graph. Every callback is optional.
 **/
struct PlacementInputs {
    // Whether the task's effect can render it on the GPU. Unset: no task can. The refusal it is given is never null, and
    // is ignored when it answers true.
    std::function<bool(const FrameGraph::Task&, GpuRefusal*)> canRenderOnGpu;

    // Whether the task's output is already in the image cache, so rendering it costs nothing on the CPU. Unset: none is.
    std::function<bool(const FrameGraph::Task&)> isCached;

    // Whether the task passes its single dependency's images through. Unset: Task::isIdentity.
    std::function<bool(const FrameGraph::Task&)> isIdentity;

    // Whether the task's effect reads raw-kind data from an input. Unset: none does.
    std::function<bool(const FrameGraph::Task&)> readsRaw;

    // Whether the task's effect offers a render continuation, whose probe the scheduler runs before the task's region.
    // Unset: EffectInstance::offersRenderContinuation().
    std::function<bool(const FrameGraph::Task&)> offersContinuation;

    // Whether the probe of a task that offers a render continuation reads the dependency at depIndex in
    // Task::dependencies. Unset: EffectInstance::renderContinuationReadsInput() of the input the edge feeds
    // (Task::dependencyInputNbs), true for an edge that is not an input read or a task without an effect.
    std::function<bool(const FrameGraph::Task&, int depIndex)> continuationReadsDependency;

    // How much a candidate weighs. When set and regionGain is not, regions are judged by regionWeightGain() with it.
    std::function<GpuWeight(const FrameGraph::Task&)> taskWeight;

    // Whether the consumer of the root takes it in device memory, so that a region holding it need not download it. In
    // an extension's graph, the roots are the tasks read from the store by the task the extension resumes.
    bool rootOnDevice = false;

    // What running a region on the GPU gains over the CPU; it is accepted when positive, else shrunk. The graph it is
    // given has the members of the regions accepted so far on the GPU and every other task on the CPU. Unset, with
    // taskWeight unset too: every region is accepted.
    std::function<double(const FrameGraph&, const FrameGraph::Region&)> regionGain;

    // Where the user asked the task to render. Unset: Auto for every task.
    std::function<FrameGraph::UserPlacement(const FrameGraph::Task&)> userPlacement;
};

/**
 * @brief The pixel count of the task's images: its renderedRoI, or its roi when that is null.
 **/
double taskPixelCount(const FrameGraph::Task& task);

/**
 * @brief Whether region moves no image between the devices: every external input is already on the GPU, or served from
 * the device tier, and no output is consumed on the CPU, the root, and a task read from outside the graph
 * (Task::consumers counting more reads than Task::consumerTasks), counting as consumed on the CPU unless rootOnDevice.
 **/
bool regionTransfersAreFree(const FrameGraph& graph,
                            const FrameGraph::Region& region,
                            bool rootOnDevice);

/**
 * @brief The weight rule's judgment of region: 1 when it goes to the GPU, -1 when it stays on the CPU. It goes when a
 * member is Resident, or when its largest member image holds at least kGpuRegionMinPixels and either its transfers are
 * free, a member is Heavy, or its members weigh kGpuRegionMinWeight together. Identity members weigh nothing, as they alias their dependency's image.
 **/
double regionWeightGain(const FrameGraph& graph,
                        const FrameGraph::Region& region,
                        const std::function<GpuWeight(const FrameGraph::Task&)>& taskWeight,
                        bool rootOnDevice);

const int kMaxRegionShrinkSteps = 16;

/**
 * @brief Places the tasks of graph on the CPU or the GPU and groups the GPU ones into graph.regions, replacing any
 * previous placement.
 *
 * A task is a candidate when it is not cached, the user did not force it onto the CPU, and its effect can render it on
 * the GPU. An identity task is never asked: it joins the region of its dependency, whose device image it aliases, or
 * stays on the CPU, as it always does when forced onto the CPU. Task::userPlacement records what
 * PlacementInputs::userPlacement said about every task, even in a graph with a cycle.
 *
 * Tasks that read raw data form runs: those joined by a dependency between two of them. A run is all or nothing: when
 * one of its tasks is neither a candidate, nor cached, nor an identity, none of them is a candidate, since a mosaic
 * crossing between the devices in the middle of a develop chain costs more transfer than its cheap point ops save.
 *
 * Regions are grown greedily in topological order: a candidate joins the regions of all its candidate dependencies at
 * once when that keeps the graph with each region contracted to one node acyclic, else the largest one of them that
 * does, else starts a region of its own. The invariant holds after every step, so each region is convex: no path leaves
 * it, through a CPU task or another region, and comes back, which is what lets a region run as one task. Each region is
 * then evaluated with regionGain, or by regionWeightGain() with taskWeight when only that is set, in topological order.
 * A region holding a non-identity task forced onto the GPU is accepted without asking either, whatever its pixel count
 * and weight, so it is never shrunk. Its Auto neighbours join it as they would join any region; forced-CPU ones are not
 * candidates.
 *
 * A candidate that offers a render continuation joins the regions of its dependencies like any other, except that its
 * probe runs before the region and reads the dependencies it declares read (continuationReadsDependency) from the frame
 * store: a region holding one of them is never joined, nor ever merged with the continuation's region later, and a
 * candidate kept out of a region for that records ContinuationReadsRegionMember. A region holding something upstream of a read
 * dependency is refused too, as joining it would form a cycle. The scheduler probes one continuation per region, so two
 * regions holding one each never merge. Without a region to join, the candidate starts its own, which its consumers may
 * still join.
 *
 * A region that gains nothing is shrunk greedily: each step drops the member on its boundary (with a dependency or a
 * consumer outside it, or the root) whose removal leaves the most gain, among those whose removal keeps the
 * contraction acyclic, and splits what is left into its connected parts. After kMaxRegionShrinkSteps steps, or when
 * no member can go, what is left stays on the CPU, as do the dropped members.
 *
 * Each task records why it was kept out of a region in Task::placementReason and Task::placementDetail. A region exit is
 * an edge from a member to a consumer outside that region; the exit's reason is the consumer's.
 **/
void placeGraph(FrameGraph& graph, const PlacementInputs& inputs);

/**
 * @brief A task forced onto the GPU that placement left on the CPU, with the reason and detail placement recorded.
 **/
struct ForcedGpuFallback {
    int task = -1;
    FrameGraph::PlacementReason reason = FrameGraph::PlacementReason::None;
    std::string detail;
};

/**
 * @brief The tasks of a placed graph whose Task::userPlacement is Gpu and that are on the CPU, in index order, except
 * for an identity task (Task::isIdentity, or one placement recorded as Identity), which only follows its dependency,
 * and a Cached one, which renders nothing.
 **/
std::vector<ForcedGpuFallback> forcedGpuFallbacks(const FrameGraph& graph);

/**
 * @brief A short English text for reason, as the node badge and the log show it.
 **/
const char* placementReasonText(FrameGraph::PlacementReason reason);

/**
 * @brief What placeGraphWithShadow() adds to the placement of the graph it is given.
 **/
struct ShadowPlacement {
    // The graph placed again as if no task were cached. Same tasks in the same order, so it is indexed like the graph.
    FrameGraph graph;

    // Per task, whether the real placement kept it out of every region because its output is cached.
    std::vector<bool> servedFromCache;
};

/**
 * @brief Places graph as placeGraph() does and returns the placement of a copy of it with inputs.isCached overridden to
 * false, so that a member served from cache in the real plan can be seen on the GPU in the shadow one. The callbacks of
 * inputs other than isCached are shared by both runs, and are called on tasks of the copy as well.
 **/
ShadowPlacement placeGraphWithShadow(FrameGraph& graph, const PlacementInputs& inputs);

/**
 * @brief Whether a GPU is ready for placement. Null, the default, means there is none.
 **/
typedef bool (*GpuPlacementAvailableFunc)();

/**
 * @brief Installs func and returns the one it replaces.
 **/
GpuPlacementAvailableFunc setGpuPlacementAvailableFunc(GpuPlacementAvailableFunc func);

bool isGpuPlacementAvailable();

/**
 * @brief The frame args the request pass planned for task's node under its context key, which every call asking the
 * effect about the task or recording it installs with a ContextFrameArgsScope, as renderTaskOnCpu() does around
 * renderRoI(), so that knobs driven by the context read it. Null for a task under no context, and for one whose args
 * were not planned, which cannot go to the GPU.
 **/
ParallelRenderArgsPtr gpuTaskContextArgs(const FrameGraph::Task& task,
                                         const FrameRenderContext& context);

/**
 * @brief Whether a region renders task at level 0, as renderRoI() does, and box-downscales the result on the device to
 * the task's level: the task is downscaled and its effect does not support render scale.
 **/
bool gpuRendersFullScale(const FrameGraph::Task& task,
                         const EffectInstance& effect);

/**
 * @brief The query the effect of task is asked through canRenderOnGpu() for its single plane, at scale one for a task
 * gpuRendersFullScale(). False when the task cannot go to the GPU whatever the effect answers: it is not a native
 * image effect, renders more than one plane, or renders at full scale from inputs the request pass did not put at
 * level 0.
 **/
bool makeGpuQueryForTask(const FrameGraph::Task& task,
                         const FrameRenderContext& context,
                         GpuQuery* query);

/**
 * @brief Whether the effect of task declares an input of eDataKindRaw: the PlacementInputs::readsRaw a render uses.
 **/
bool taskReadsRaw(const FrameGraph::Task& task);

/**
 * @brief Like makeGpuQueryForTask(), for plane, one of the planes of task.
 **/
bool makeGpuQueryForTaskPlane(const FrameGraph::Task& task,
                              const ImageLayerDesc& plane,
                              const FrameRenderContext& context,
                              GpuQuery* query);

/**
 * @brief How a GPU region produces one plane of a task: the effect renders it with query, or, for a plane the node
 * passes through, it is the image of input passThroughInput in passThroughLayer, read at passThroughTime and
 * passThroughView.
 **/
struct GpuTaskPlane {
    ImageLayerDesc plane;
    bool passThrough = false;
    GpuQuery query;
    int passThroughInput = -1;
    ImageLayerDesc passThroughLayer;
    double passThroughTime = 0.;
    ViewIdx passThroughView;
};

/**
 * @brief The planes of task a GPU region produces, in task.components order. A plane the node neither produces nor
 * passes through has no entry, as renderRoI() leaves it out of its output. False when the task cannot go to the GPU:
 * it is not a native image effect, the effect refuses the query of a plane it produces, or cannot say which layers it
 * reads, a layer it reads beyond getGpuInputLayer()'s is not one its input is asked for and carries, an output it
 * requests under a context and reads is not one that output carries in the layer getGpuInputLayer() names for
 * FrameViewRequest::TaskEdge::kContextRequestInputNb, a plane it passes through is not asked of the pass-through
 * input at the time and view it is read at, or a channel the node selects is missing from its input. Placement and
 * the region engine both ask it, so they agree. When given, `refusal` names the reason a refusal has a specific one
 * for, and is left empty otherwise.
 **/
bool makeGpuTaskPlanes(const FrameGraph::Task& task,
                       const FrameRenderContext& context,
                       std::vector<GpuTaskPlane>* planes,
                       std::string* refusal = nullptr);

/**
 * @brief The inputs placeGraph() takes in a render: the effects and the image cache are asked, each task weighs what
 * its effect's gpuWeight() says (an effect that is not native weighs as a Filter), and the root stays on the device
 * when the context wants it there. Must be called on the thread that built the graph, which has the frame args of the
 * render installed.
 **/
PlacementInputs makeRenderPlacementInputs(const FrameRenderContextPtr& context);

/**
 * @brief Places graph with makeRenderPlacementInputs() when isGpuPlacementAvailable(), and otherwise only stamps
 * Task::userPlacement. Returns whether it placed. Unless recordsForcedFallbacks is false, as for a graph planned only to
 * preview placement, it then tells each node forced onto the GPU whether it ran there: Node::setForcedGpuPlacementFallback()
 * gets the reason it stayed on the CPU, or no GPU device when none was usable. A render starts here, so a GPU runtime lost by an earlier one is recreated
 * first when nothing holds it any more. While the GPU context is still initializing, it first waits for it when the
 * weight rule sends some region of the graph to the GPU, so that the first frame of a process is placed as a later one
 * would be. Same thread requirement as makeRenderPlacementInputs(). When given, shadow receives what
 * placeGraphWithShadow() returns, and is left untouched when this returns false.
 **/
bool placeRenderGraph(FrameGraph& graph, const FrameRenderContextPtr& context, ShadowPlacement* shadow = nullptr, bool recordsForcedFallbacks = true);

/**
 * @brief Places the graph of a render continuation's extension as placeRenderGraph() places a frame's, under the
 * extension's context: the weight rule decides, a task that reuses the store counts as cached, and the roots, which the
 * task the extension resumes reads from the store, count as read on the device when rootsReadOnDevice. A region holding
 * a root then leaves it in the store on the device. Returns whether it placed. Same thread requirement as
 * makeRenderPlacementInputs().
 **/
bool placeExtensionGraph(FrameGraph& graph, const FrameRenderContextPtr& context, bool rootsReadOnDevice);

NATRON_NAMESPACE_EXIT

#endif // Engine_GpuPlacement_h
