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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "GpuPlacement.h"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <chrono>
#include <list>
#include <queue>
#include <tuple>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/FrameRenderContext.h"
#include "Engine/GpuContext.h"
#include "Engine/GpuRegionStrips.h"
#include "Engine/GpuTransferModel.h"
#include "Engine/Image.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/RenderScale.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

std::atomic<GpuPlacementAvailableFunc> gAvailableFunc(nullptr);

// An edge that is not an input read, or a task without an effect, counts as read, as placement cannot tell otherwise.
bool
continuationReadsDependencyByEffect(const FrameGraph::Task& task,
                                    int depIndex)
{
    if ((depIndex < 0) || (depIndex >= (int)task.dependencyInputNbs.size())) {
        return true;
    }
    const int inputNb = task.dependencyInputNbs[depIndex];
    const EffectInstancePtr effect = task.key.node ? task.key.node->getEffectInstance() : EffectInstancePtr();
    if ((inputNb < 0) || !effect) {
        return true;
    }

    return effect->renderContinuationReadsInput(inputNb);
}

/**
 * @brief The tasks in an order where each comes after its dependencies; lower dfsPostOrder, then lower index, first
 * among the ready ones. Empty when the dependencies have a cycle.
 **/
std::vector<int>
topologicalOrder(const FrameGraph& graph)
{
    const int n = (int)graph.tasks.size();
    std::vector<int> pending(n, 0);
    std::vector<std::vector<int>> consumers(n);

    for (int i = 0; i < n; ++i) {
        std::vector<int> deps = graph.tasks[i].dependencies;
        std::sort(deps.begin(), deps.end());
        deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
        for (int d : deps) {
            if ((d < 0) || (d >= n)) {
                return std::vector<int>();
            }
            ++pending[i];
            consumers[d].push_back(i);
        }
    }

    typedef std::pair<int, int> ReadyKey;
    std::priority_queue<ReadyKey, std::vector<ReadyKey>, std::greater<ReadyKey>> ready;
    for (int i = 0; i < n; ++i) {
        if (pending[i] == 0) {
            ready.push(ReadyKey(graph.tasks[i].dfsPostOrder, i));
        }
    }
    std::vector<int> order;
    order.reserve(n);
    while (!ready.empty()) {
        const int i = ready.top().second;
        ready.pop();
        order.push_back(i);
        for (int c : consumers[i]) {
            if (--pending[c] == 0) {
                ready.push(ReadyKey(graph.tasks[c].dfsPostOrder, c));
            }
        }
    }
    if ((int)order.size() != n) {
        return std::vector<int>();
    }

    return order;
}

/**
 * @brief Whether the graph is acyclic once the tasks sharing a non-negative label are contracted to one node.
 **/
bool
isContractionAcyclic(const FrameGraph& graph,
                     const std::vector<int>& label)
{
    const int n = (int)graph.tasks.size();

    // Node n + l stands for label l, so that a task and a region never share a node.
    const auto nodeOf = [&](int task) {
        return (label[task] >= 0) ? n + label[task] : task;
    };
    int maxLabel = -1;
    for (int l : label) {
        maxLabel = std::max(maxLabel, l);
    }
    const int nNodes = n + maxLabel + 1;
    std::vector<std::vector<int>> out(nNodes);
    std::vector<int> indegree(nNodes, 0);
    std::vector<bool> present(nNodes, false);

    for (int i = 0; i < n; ++i) {
        const int v = nodeOf(i);
        present[v] = true;
        for (int d : graph.tasks[i].dependencies) {
            const int u = nodeOf(d);
            if (u != v) {
                out[u].push_back(v);
                ++indegree[v];
            }
        }
    }

    std::vector<int> stack;
    int nPresent = 0;
    for (int v = 0; v < nNodes; ++v) {
        if (present[v]) {
            ++nPresent;
            if (indegree[v] == 0) {
                stack.push_back(v);
            }
        }
    }
    int visited = 0;
    while (!stack.empty()) {
        const int u = stack.back();
        stack.pop_back();
        ++visited;
        for (int v : out[u]) {
            if (--indegree[v] == 0) {
                stack.push_back(v);
            }
        }
    }

    return visited == nPresent;
}

int
readsOutsideGraph(const FrameGraph::Task& task)
{
    return std::max(0, task.consumers - (int)task.consumerTasks.size());
}

FrameGraph::Region
describeRegion(const FrameGraph& graph,
               const std::vector<int>& members,
               const std::vector<int>& label,
               int regionLabel,
               const std::vector<bool>& identity)
{
    FrameGraph::Region region;

    region.members = members;
    for (int m : members) {
        const FrameGraph::Task& task = graph.tasks[m];
        for (int d : task.dependencies) {
            if (label[d] != regionLabel) {
                region.externalInputs.push_back(d);
            }
        }
        if (!identity[m]) {
            region.workingSetBytes += task.estimatedBytes;
        }

        FrameGraph::Region::Output output;
        output.task = m;
        const int outsideReads = readsOutsideGraph(task);
        output.isRoot = task.consumerTasks.empty() && (outsideReads == 0);
        output.externalConsumers = outsideReads;
        for (int c : task.consumerTasks) {
            if (label[c] == regionLabel) {
                ++output.internalConsumers;
            } else {
                ++output.externalConsumers;
            }
        }
        region.outputs.push_back(output);
    }
    std::sort(region.externalInputs.begin(), region.externalInputs.end());
    region.externalInputs.erase(std::unique(region.externalInputs.begin(), region.externalInputs.end()), region.externalInputs.end());
    for (int e : region.externalInputs) {
        region.workingSetBytes += graph.tasks[e].estimatedBytes;
    }

    return region;
}

/**
 * @brief Clears candidate for every task of a raw run that holds a task left on the CPU: neither a candidate, nor
 * cached, nor an identity.
 **/
void
dropIncompleteRawRuns(const FrameGraph& graph,
                      const std::function<bool(const FrameGraph::Task&)>& readsRaw,
                      const std::vector<bool>& identity,
                      const std::vector<bool>& cached,
                      std::vector<bool>* candidate)
{
    const int n = (int)graph.tasks.size();
    std::vector<bool> raw(n, false);
    for (int i = 0; i < n; ++i) {
        raw[i] = readsRaw(graph.tasks[i]);
    }

    std::vector<int> run(n, -1);
    int nRuns = 0;
    for (int seed = 0; seed < n; ++seed) {
        if (!raw[seed] || (run[seed] >= 0)) {
            continue;
        }
        std::vector<int> stack(1, seed);
        run[seed] = nRuns;
        while (!stack.empty()) {
            const int t = stack.back();
            stack.pop_back();
            const FrameGraph::Task& task = graph.tasks[t];
            for (const std::vector<int>* links : { &task.dependencies, &task.consumerTasks }) {
                for (int u : *links) {
                    if ((u >= 0) && (u < n) && raw[u] && (run[u] < 0)) {
                        run[u] = nRuns;
                        stack.push_back(u);
                    }
                }
            }
        }
        ++nRuns;
    }

    std::vector<bool> incomplete(nRuns, false);
    for (int i = 0; i < n; ++i) {
        if ((run[i] >= 0) && !identity[i] && !cached[i] && !(*candidate)[i]) {
            incomplete[run[i]] = true;
        }
    }
    for (int i = 0; i < n; ++i) {
        if ((run[i] >= 0) && incomplete[run[i]]) {
            (*candidate)[i] = false;
        }
    }
} // dropIncompleteRawRuns

double
judgeByWeight(const FrameGraph& graph,
              const FrameGraph::Region& region,
              const std::function<bool(int)>& isIdentity,
              const std::function<GpuWeight(const FrameGraph::Task&)>& taskWeight,
              bool rootOnDevice)
{
    double pixels = 0.;
    double weight = 0.;
    bool heavy = false;
    bool resident = false;
    for (int m : region.members) {
        if (isIdentity(m)) {
            continue;
        }
        const FrameGraph::Task& task = graph.tasks[m];
        pixels = std::max(pixels, taskPixelCount(task));
        const GpuWeight w = taskWeight(task);
        heavy = heavy || w.isHeavy();
        resident = resident || w.isResident();
        if (!w.isHeavy() && !w.isResident()) {
            weight += w.weight;
        }
    }
    if (resident) {
        return 1.;
    }
    if (pixels < kGpuRegionMinPixels) {
        return -1.;
    }
    const bool accepted = gpuWeightAccepts(pixels, weight, heavy) || regionTransfersAreFree(graph, region, rootOnDevice);

    return accepted ? 1. : -1.;
}

// A region downscales a full-scale render on the device only where the request pass put the task's inputs at level 0,
// which it does for an effect pulling them at scale one; any other one would read inputs at the task's own level.
bool
isDownscaleUnsupported(const FrameGraph::Task& task,
                       const NativeEffectBase& native)
{
    return gpuRendersFullScale(task, native) && !native.pullsInputsAtScaleOne();
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

bool
gpuRendersFullScale(const FrameGraph::Task& task,
                    const EffectInstance& effect)
{
    return (task.key.mipmapLevel != 0) && (effect.supportsRenderScaleMaybe() != EffectInstance::eSupportsYes);
}

double
taskPixelCount(const FrameGraph::Task& task)
{
    const RectI& rect = task.renderedRoI.isNull() ? task.roi : task.renderedRoI;

    return rect.isNull() ? 0. : (double)rect.area();
}

bool
regionTransfersAreFree(const FrameGraph& graph,
                       const FrameGraph::Region& region,
                       bool rootOnDevice)
{
    for (int e : region.externalInputs) {
        const FrameGraph::Task& input = graph.tasks[e];
        const bool servedFromDevice = input.servedFromCache && (input.servedTier == EffectInstance::OutputCacheTier::Device) && input.deviceMissingRoI.isNull();
        if ((input.device != FrameGraph::Device::Gpu) && !servedFromDevice) {
            return false;
        }
    }
    for (const FrameGraph::Region::Output& output : region.outputs) {
        if ((output.isRoot || (readsOutsideGraph(graph.tasks[output.task]) > 0)) && !rootOnDevice) {
            return false;
        }
        for (int c : graph.tasks[output.task].consumerTasks) {
            const bool member = std::find(region.members.begin(), region.members.end(), c) != region.members.end();
            if (!member && (graph.tasks[c].device == FrameGraph::Device::Cpu)) {
                return false;
            }
        }
    }

    return true;
}

double
regionWeightGain(const FrameGraph& graph,
                 const FrameGraph::Region& region,
                 const std::function<GpuWeight(const FrameGraph::Task&)>& taskWeight,
                 bool rootOnDevice)
{
    return judgeByWeight(graph, region, [&graph](int m) { return graph.tasks[m].isIdentity; }, taskWeight, rootOnDevice);
}

void
placeGraph(FrameGraph& graph,
           const PlacementInputs& inputs)
{
    graph.regions.clear();
    for (FrameGraph::Task& task : graph.tasks) {
        task.device = FrameGraph::Device::Cpu;
        task.storage = eStorageModeRAM;
        task.regionId = -1;
        task.placementReason = FrameGraph::PlacementReason::None;
        task.placementDetail.clear();
    }

    const int n = (int)graph.tasks.size();
    std::vector<FrameGraph::UserPlacement> user(n, FrameGraph::UserPlacement::Auto);
    for (int i = 0; i < n; ++i) {
        if (inputs.userPlacement) {
            user[i] = inputs.userPlacement(graph.tasks[i]);
        }
        graph.tasks[i].userPlacement = user[i];
    }

    const std::vector<int> order = topologicalOrder(graph);
    if (order.empty()) {
        for (FrameGraph::Task& task : graph.tasks) {
            task.placementReason = FrameGraph::PlacementReason::InvalidGraph;
        }

        return;
    }

    std::vector<bool> identity(n, false);
    for (int i = 0; i < n; ++i) {
        identity[i] = inputs.isIdentity ? inputs.isIdentity(graph.tasks[i]) : graph.tasks[i].isIdentity;
    }

    std::vector<bool> candidate(n, false);
    std::vector<bool> cached(n, false);
    std::vector<bool> continuation(n, false);
    for (int t : order) {
        FrameGraph::Task& task = graph.tasks[t];
        if (identity[t]) {
            task.placementReason = (user[t] == FrameGraph::UserPlacement::Cpu)
                ? FrameGraph::PlacementReason::UserCpu
                : FrameGraph::PlacementReason::Identity;
            continue;
        }
        cached[t] = inputs.isCached && inputs.isCached(task);
        if (cached[t]) {
            task.placementReason = FrameGraph::PlacementReason::Cached;
            continue;
        }
        if (user[t] == FrameGraph::UserPlacement::Cpu) {
            task.placementReason = FrameGraph::PlacementReason::UserCpu;
            continue;
        }
        GpuRefusal refusal;
        candidate[t] = inputs.canRenderOnGpu && inputs.canRenderOnGpu(task, &refusal);
        if (!candidate[t]) {
            task.placementReason = refusal.reason;
            task.placementDetail = std::move(refusal.detail);
        } else if (inputs.offersContinuation) {
            continuation[t] = inputs.offersContinuation(task);
        } else {
            const EffectInstancePtr effect = task.key.node ? task.key.node->getEffectInstance() : EffectInstancePtr();
            continuation[t] = effect && effect->offersRenderContinuation();
        }
    }
    // The dependencies the probe of each continuation task reads, which its region must never hold.
    std::vector<std::vector<int>> readDeps(n);
    for (int t = 0; t < n; ++t) {
        if (!continuation[t]) {
            continue;
        }
        const FrameGraph::Task& task = graph.tasks[t];
        for (int i = 0; i < (int)task.dependencies.size(); ++i) {
            const int d = task.dependencies[i];
            const bool reads = inputs.continuationReadsDependency ? inputs.continuationReadsDependency(task, i) : continuationReadsDependencyByEffect(task, i);
            if (reads && (std::find(readDeps[t].begin(), readDeps[t].end(), d) == readDeps[t].end())) {
                readDeps[t].push_back(d);
            }
        }
    }
    if (inputs.readsRaw) {
        const std::vector<bool> candidateBeforeRuns = candidate;
        dropIncompleteRawRuns(graph, inputs.readsRaw, identity, cached, &candidate);
        for (int i = 0; i < n; ++i) {
            if (candidateBeforeRuns[i] && !candidate[i]) {
                graph.tasks[i].placementReason = FrameGraph::PlacementReason::RawRunAllOrNothing;
            }
        }
    }
    std::function<double(const FrameGraph&, const FrameGraph::Region&)> regionGain = inputs.regionGain;
    if (!regionGain && inputs.taskWeight) {
        const std::function<bool(int)> isIdentity = [&identity](int m) {
            return identity[m];
        };
        regionGain = [isIdentity, &inputs](const FrameGraph& g, const FrameGraph::Region& region) {
            return judgeByWeight(g, region, isIdentity, inputs.taskWeight, inputs.rootOnDevice);
        };
    }
    if (regionGain) {
        // Judged before the pixel floor and any gain, so that the shrink loop, which only runs on a refused region,
        // never takes a forced member or its region apart.
        const std::function<double(const FrameGraph&, const FrameGraph::Region&)> judged = regionGain;
        regionGain = [judged, &identity, &user](const FrameGraph& g, const FrameGraph::Region& region) {
            for (int m : region.members) {
                if (!identity[m] && (user[m] == FrameGraph::UserPlacement::Gpu)) {
                    return 1.;
                }
            }

            return judged(g, region);
        };
    }

    // Labels are working region ids; a merge empties the regions it absorbs.
    std::vector<int> label(n, -1);
    std::vector<std::vector<int>> regionMembers;
    std::vector<bool> holdsContinuation;
    // The tasks a region may never absorb: what the probe of the continuation it holds reads.
    std::vector<std::vector<int>> regionForbidden;

    const auto holdsAny = [&](const std::vector<int>& tasks, const std::vector<int>& regions) {
        for (int f : tasks) {
            if ((label[f] >= 0) && (std::find(regions.begin(), regions.end(), label[f]) != regions.end())) {
                return true;
            }
        }

        return false;
    };

    // Whether the merge would put a task a continuation's probe reads in that continuation's region, which renders only
    // after the probe.
    const auto absorbsRead = [&](int task, const std::vector<int>& regions) {
        if (holdsAny(readDeps[task], regions)) {
            return true;
        }
        for (int r : regions) {
            if (holdsAny(regionForbidden[r], regions)) {
                return true;
            }
        }

        return false;
    };

    // One region probes at most one continuation, before any of its members renders.
    const auto mayMerge = [&](int task, const std::vector<int>& regions) {
        int continuations = continuation[task] ? 1 : 0;
        for (int r : regions) {
            continuations += holdsContinuation[r] ? 1 : 0;
        }

        return (continuations <= 1) && !absorbsRead(task, regions);
    };

    const auto tryAssign = [&](int task, const std::vector<int>& absorbed, int into) -> bool {
        std::vector<int> trial = label;
        for (int i = 0; i < n; ++i) {
            if ((trial[i] >= 0) && std::find(absorbed.begin(), absorbed.end(), trial[i]) != absorbed.end()) {
                trial[i] = into;
            }
        }
        trial[task] = into;
        if (!isContractionAcyclic(graph, trial)) {
            return false;
        }
        for (int r : absorbed) {
            if (r != into) {
                regionMembers[into].insert(regionMembers[into].end(), regionMembers[r].begin(), regionMembers[r].end());
                regionMembers[r].clear();
                holdsContinuation[into] = holdsContinuation[into] || holdsContinuation[r];
                regionForbidden[into].insert(regionForbidden[into].end(), regionForbidden[r].begin(), regionForbidden[r].end());
                regionForbidden[r].clear();
            }
        }
        regionMembers[into].push_back(task);
        holdsContinuation[into] = holdsContinuation[into] || continuation[task];
        regionForbidden[into].insert(regionForbidden[into].end(), readDeps[task].begin(), readDeps[task].end());
        label.swap(trial);

        return true;
    };

    for (int t : order) {
        FrameGraph::Task& task = graph.tasks[t];
        std::vector<int> depRegions;
        for (int d : task.dependencies) {
            if ((label[d] >= 0) && (std::find(depRegions.begin(), depRegions.end(), label[d]) == depRegions.end())) {
                depRegions.push_back(label[d]);
            }
        }

        if (identity[t]) {
            if (user[t] == FrameGraph::UserPlacement::Cpu) {
                continue;
            }
            std::vector<int> deps = task.dependencies;
            std::sort(deps.begin(), deps.end());
            deps.erase(std::unique(deps.begin(), deps.end()), deps.end());
            if ((deps.size() == 1) && (label[deps.front()] >= 0)) {
                task.placementReason = tryAssign(t, std::vector<int>(1, label[deps.front()]), label[deps.front()])
                    ? FrameGraph::PlacementReason::None
                    : FrameGraph::PlacementReason::WouldFormCycle;
            }
            continue;
        }

        if (!candidate[t]) {
            continue;
        }

        if (!depRegions.empty()) {
            bool readsMember = false;
            if (mayMerge(t, depRegions)) {
                if (tryAssign(t, depRegions, depRegions.front())) {
                    continue;
                }
                task.placementReason = FrameGraph::PlacementReason::WouldFormCycle;
            } else {
                readsMember = absorbsRead(t, depRegions);
            }
            std::stable_sort(depRegions.begin(), depRegions.end(), [&](int a, int b) {
                return regionMembers[a].size() > regionMembers[b].size();
            });
            bool joined = false;
            for (int r : depRegions) {
                const std::vector<int> single(1, r);
                if (!mayMerge(t, single)) {
                    readsMember = readsMember || absorbsRead(t, single);
                    continue;
                }
                if (tryAssign(t, single, r)) {
                    joined = true;
                    break;
                }
            }
            if (readsMember) {
                task.placementReason = FrameGraph::PlacementReason::ContinuationReadsRegionMember;
            }
            if (joined) {
                continue;
            }
        }
        regionMembers.push_back(std::vector<int>());
        holdsContinuation.push_back(continuation[t]);
        regionForbidden.push_back(readDeps[t]);
        const int fresh = (int)regionMembers.size() - 1;
        label[t] = fresh;
        regionMembers[fresh].push_back(t);
    }

    std::vector<int> position(n, 0);
    for (int i = 0; i < n; ++i) {
        position[order[i]] = i;
    }
    std::vector<int> formed;
    for (int r = 0; r < (int)regionMembers.size(); ++r) {
        if (!regionMembers[r].empty()) {
            std::sort(regionMembers[r].begin(), regionMembers[r].end(), [&](int a, int b) {
                return position[a] < position[b];
            });
            formed.push_back(r);
        }
    }
    std::sort(formed.begin(), formed.end(), [&](int a, int b) {
        return position[regionMembers[a].front()] < position[regionMembers[b].front()];
    });

    const auto accept = [&](int l) {
        FrameGraph::Region region = describeRegion(graph, regionMembers[l], label, l, identity);
        const int regionId = (int)graph.regions.size();
        for (int m : region.members) {
            graph.tasks[m].device = FrameGraph::Device::Gpu;
            graph.tasks[m].regionId = regionId;
        }
        graph.regions.push_back(std::move(region));
    };

    const auto isOnBoundary = [&](int m, int l) {
        const FrameGraph::Task& task = graph.tasks[m];
        if (task.consumerTasks.empty()) {
            return true;
        }
        for (int d : task.dependencies) {
            if (label[d] != l) {
                return true;
            }
        }
        for (int c : task.consumerTasks) {
            if (label[c] != l) {
                return true;
            }
        }

        return false;
    };

    // Each part keeps the order of members, and the parts are ordered by their first member.
    const auto connectedParts = [&](const std::vector<int>& members, int l) {
        std::vector<int> part(n, -1);
        int nParts = 0;
        for (int seed : members) {
            if (part[seed] >= 0) {
                continue;
            }
            std::vector<int> stack(1, seed);
            part[seed] = nParts;
            while (!stack.empty()) {
                const int t = stack.back();
                stack.pop_back();
                for (const std::vector<int>* edges : { &graph.tasks[t].dependencies, &graph.tasks[t].consumerTasks }) {
                    for (int u : *edges) {
                        if ((label[u] == l) && (part[u] < 0)) {
                            part[u] = nParts;
                            stack.push_back(u);
                        }
                    }
                }
            }
            ++nParts;
        }
        std::vector<std::vector<int>> parts(nParts);
        for (int m : members) {
            parts[part[m]].push_back(m);
        }

        return parts;
    };

    // Dropping a whole region keeps the contraction acyclic: a cycle through its members, now separate nodes, would
    // have been one through the region. So does splitting a region into parts with no edge between them. Dropping a
    // single member does not, hence the check.
    for (int r : formed) {
        if (!regionGain) {
            accept(r);
            continue;
        }
        std::vector<int> queue(1, r);
        int steps = 0;
        while (!queue.empty()) {
            const int q = queue.front();
            queue.erase(queue.begin());
            const std::vector<int> members = regionMembers[q];
            if (regionGain(graph, describeRegion(graph, members, label, q, identity)) > 0.) {
                accept(q);
                continue;
            }

            int drop = -1;
            double dropGain = 0.;
            if ((members.size() > 1) && (steps < kMaxRegionShrinkSteps)) {
                for (int m : members) {
                    if (!isOnBoundary(m, q)) {
                        continue;
                    }
                    label[m] = -1;
                    if (isContractionAcyclic(graph, label)) {
                        std::vector<int> rest;
                        for (int other : members) {
                            if (other != m) {
                                rest.push_back(other);
                            }
                        }
                        const double gain = regionGain(graph, describeRegion(graph, rest, label, q, identity));
                        if ((drop < 0) || (gain > dropGain)) {
                            drop = m;
                            dropGain = gain;
                        }
                    }
                    label[m] = q;
                }
            }
            if (drop < 0) {
                for (int m : members) {
                    label[m] = -1;
                    graph.tasks[m].placementReason = FrameGraph::PlacementReason::CostModel;
                }
                regionMembers[q].clear();
                continue;
            }

            ++steps;
            label[drop] = -1;
            graph.tasks[drop].placementReason = FrameGraph::PlacementReason::CostModel;
            std::vector<int> rest;
            for (int m : members) {
                if (m != drop) {
                    rest.push_back(m);
                }
            }
            std::vector<std::vector<int>> parts = connectedParts(rest, q);
            regionMembers[q] = parts.front();
            queue.push_back(q);
            for (std::size_t i = 1; i < parts.size(); ++i) {
                const int fresh = (int)regionMembers.size();
                for (int m : parts[i]) {
                    label[m] = fresh;
                }
                regionMembers.push_back(parts[i]);
                queue.push_back(fresh);
            }
            std::sort(queue.begin(), queue.end(), [&](int a, int b) {
                return position[regionMembers[a].front()] < position[regionMembers[b].front()];
            });
        }
    }
} // placeGraph

std::vector<ForcedGpuFallback>
forcedGpuFallbacks(const FrameGraph& graph)
{
    std::vector<ForcedGpuFallback> fallbacks;

    for (int i = 0; i < (int)graph.tasks.size(); ++i) {
        const FrameGraph::Task& task = graph.tasks[i];
        if ((task.userPlacement != FrameGraph::UserPlacement::Gpu) || (task.device != FrameGraph::Device::Cpu)) {
            continue;
        }
        if (task.isIdentity || (task.placementReason == FrameGraph::PlacementReason::Identity) || (task.placementReason == FrameGraph::PlacementReason::Cached)) {
            continue;
        }
        ForcedGpuFallback fallback;
        fallback.task = i;
        fallback.reason = task.placementReason;
        fallback.detail = task.placementDetail;
        fallbacks.push_back(std::move(fallback));
    }

    return fallbacks;
}

const char*
placementReasonText(FrameGraph::PlacementReason reason)
{
    switch (reason) {
    case FrameGraph::PlacementReason::None:
        // Also what a task keeps when placement did not run, GPU placement being unavailable.
        return "not placed";
    case FrameGraph::PlacementReason::InvalidGraph:
        return "graph has a cycle";
    case FrameGraph::PlacementReason::NoGpuPath:
        return "no GPU path";
    case FrameGraph::PlacementReason::DownscaleUnsupported:
        return "no downscale";
    case FrameGraph::PlacementReason::Cached:
        return "cached";
    case FrameGraph::PlacementReason::Identity:
        return "identity";
    case FrameGraph::PlacementReason::RawRunAllOrNothing:
        return "raw run on the CPU";
    case FrameGraph::PlacementReason::WouldFormCycle:
        return "would form a cycle";
    case FrameGraph::PlacementReason::ContinuationReadsRegionMember:
        return "continuation reads region member";
    case FrameGraph::PlacementReason::CostModel:
        return "cost model";
    case FrameGraph::PlacementReason::UserCpu:
        return "forced CPU";
    case FrameGraph::PlacementReason::NoGpuDevice:
        return "no GPU device";
    }

    return "unknown";
}

GpuPlacementAvailableFunc
setGpuPlacementAvailableFunc(GpuPlacementAvailableFunc func)
{
    return gAvailableFunc.exchange(func);
}

bool
isGpuPlacementAvailable()
{
    const GpuPlacementAvailableFunc func = gAvailableFunc.load();

    return func && func();
}

ParallelRenderArgsPtr
gpuTaskContextArgs(const FrameGraph::Task& task,
                   const FrameRenderContext& context)
{
    if (!task.key.node || (task.key.contextKey == 0)) {
        return ParallelRenderArgsPtr();
    }

    return context.getArgs(NodeCtxKey(task.key.node, task.key.contextKey));
}

bool
makeGpuQueryForTask(const FrameGraph::Task& task,
                    const FrameRenderContext& context,
                    GpuQuery* query)
{
    return (task.components.size() == 1) && makeGpuQueryForTaskPlane(task, task.components.front(), context, query);
}

bool
makeGpuQueryForTaskPlane(const FrameGraph::Task& task,
                         const ImageLayerDesc& plane,
                         const FrameRenderContext& context,
                         GpuQuery* query)
{
    const NodePtr& node = task.key.node;
    if (!node || !context.getRequest()) {
        return false;
    }
    EffectInstancePtr effect = node->getEffectInstance();
    NativeEffectBase* native = dynamic_cast<NativeEffectBase*>(effect.get());
    if (!native || !native->opKind()) {
        return false;
    }
    const NodeCtxKey nodeKey(node, task.key.contextKey);
    const ParallelRenderArgsPtr contextArgs = gpuTaskContextArgs(task, context);
    if ((task.key.contextKey != 0) && !contextArgs) {
        return false;
    }
    const ContextFrameArgsScope contextScope(effect, contextArgs);
    FrameRequestMap::const_iterator nodeRequest = context.getRequest()->find(nodeKey);
    if ((nodeRequest == context.getRequest()->end()) || !nodeRequest->second) {
        return false;
    }

    if (isDownscaleUnsupported(task, *native)) {
        return false;
    }

    query->time = task.key.time;
    query->view = task.key.view;
    query->mappedScale = RenderScale::fromMipmapLevel(gpuRendersFullScale(task, *native) ? 0 : task.key.mipmapLevel);
    query->plane = plane;
    query->nComps = plane.getNumComponents();
    query->bitDepth = task.bitdepth;

    const GpuStageSummary stages = native->getGpuStageSummary(task.key.time, task.key.view);
    query->hasMask = stages.applyMask;
    query->maskInPlane = stages.applyMask && ((stages.maskChannel < 0) || (Node::getUnPremultSkipChannel(plane, stages.maskLayer, stages.maskChannel) >= 0));
    query->mix = stages.mix;

    const std::bitset<4> channels = native->getProcessChannelsForPlane(nodeRequest->second->nodeHash, task.key.time, task.key.view, plane);
    for (int i = 0; i < 4; ++i) {
        query->processChannels[i] = channels[i];
    }

    // The same redirections renderRoI() hands getImage().
    query->hasConcatenatedInput = false;
    query->concatenatedSteps.clear();
    const FrameViewRequest* frameView = nodeRequest->second->getFrameViewRequest(task.key.time, task.key.view);
    if (frameView && frameView->globalData.transforms) {
        for (InputMatrixMap::const_iterator it = frameView->globalData.transforms->begin(); it != frameView->globalData.transforms->end(); ++it) {
            if (!it->second.newInputEffect || (it->first < 0)) {
                continue;
            }
            query->hasConcatenatedInput = true;
            if ((int)query->concatenatedSteps.size() <= it->first) {
                query->concatenatedSteps.resize(it->first + 1, 0u);
            }
            query->concatenatedSteps[it->first] = it->second.warpChain ? it->second.warpChain->getGpuSteps() : (unsigned)InverseWarpChain::eGpuStepMatrix;
        }
    }
    // The chains are in pixels at the scale the request pass concatenated them at.
    if (query->hasConcatenatedInput && !(nodeRequest->second->mappedScale == query->mappedScale)) {
        return false;
    }
    const ParallelRenderArgsPtr frameArgs = context.getArgs(nodeKey);
    query->draftMode = frameArgs && frameArgs->draftMode;
#ifdef NATRON_HAVE_GPU
    GpuContext* gpuContext = appPTR ? appPTR->getGpuContext() : nullptr;
    if (gpuContext && gpuContext->runtime()) {
        query->maxScratchBytes = gpu::GpuRecordContext::maxScratchBytesFor(gpuContext->maxStorageBufferRange());
    }
#endif

    query->inputTimes.clear();
    if (frameView) {
        int nOtherViews = 0;
        for (FramesNeededMap::const_iterator input = frameView->globalData.frameViewsNeeded.begin(); input != frameView->globalData.frameViewsNeeded.end(); ++input) {
            const FrameRangesMap::const_iterator ranges = input->second.find(task.key.view);
            if ((input->first < 0) || (ranges == input->second.end()) || !native->getInput(input->first)) {
                continue;
            }
            GpuInputTimes entry;
            entry.inputNb = input->first;
            for (const RangeD& range : ranges->second) {
                if ((range.min == task.key.time) && (range.max == task.key.time)) {
                    entry.times.push_back(task.key.time);
                    continue;
                }
                // Regions take whole-frame input times only. A range with fractional bounds is either read anywhere
                // within it, with no edge planned, or a single fractional time, which is planned but renders on the CPU.
                if ((range.min != (int)range.min) || (range.max != (int)range.max)) {
                    return false;
                }
                for (double f = range.min; f <= range.max; f += 1.) {
                    entry.times.push_back(f);
                }
            }
            std::sort(entry.times.begin(), entry.times.end());
            entry.times.erase(std::unique(entry.times.begin(), entry.times.end()), entry.times.end());
            if (entry.times.empty() || ((entry.times.size() == 1) && (entry.times.front() == task.key.time))) {
                continue;
            }
            for (double t : entry.times) {
                nOtherViews += (t == task.key.time) ? 0 : 1;
            }
            query->inputTimes.push_back(entry);
        }
        if (nOtherViews > kGpuMaxInputTimes) {
            return false;
        }
    }

    query->unPremultChannel = stages.divisorChannel;
    query->unPremultInPlane = (stages.divisorChannel >= 0) && (Node::getUnPremultSkipChannel(plane, stages.divisorLayer, stages.divisorChannel) >= 0);

    return true;
} // makeGpuQueryForTaskPlane

NATRON_NAMESPACE_ANONYMOUS_ENTER

bool
containsSameLayer(const std::list<ImageLayerDesc>& layers,
                  const ImageLayerDesc& layer)
{
    for (const ImageLayerDesc& other : layers) {
        if ((other == layer) && (other.getChannels() == layer.getChannels())) {
            return true;
        }
    }

    return false;
}

// Whether the request asks the dependency of edge for layer and the dependency renders it or passes it through, so
// that its task stores an image of that layer.
bool
inputCarriesLayer(const FrameRenderContext& context,
                  const FrameViewRequest::TaskEdge& edge,
                  const ImageLayerDesc& layer)
{
    const FrameRequestMap& request = *context.getRequest();
    const NodePtr input = edge.node.lock();
    const EffectInstancePtr effect = input ? input->getEffectInstance() : EffectInstancePtr();
    const NodeCtxKey inputKey(input, edge.contextKey);
    const FrameRequestMap::const_iterator inputRequest = input ? request.find(inputKey) : request.end();
    const FrameViewRequest* fvRequest = input ? request.findFrameViewRequest(inputKey, edge.time, edge.view) : 0;
    if (!effect || (inputRequest == request.end()) || !inputRequest->second || !fvRequest || !containsSameLayer(fvRequest->componentsRequested, layer)) {
        return false;
    }
    const ContextFrameArgsScope contextScope(effect, (edge.contextKey != 0) ? context.getArgs(inputKey) : ParallelRenderArgsPtr());
    EffectInstance::ComponentsNeededMap comps;
    std::list<ImageLayerDesc> passThroughLayers;
    double passThroughTime = 0.;
    int passThroughView = 0;
    std::bitset<4> processChannels;
    EffectInstance::ProcessChannelsPerPlaneMap processChannelsPerPlane;
    int passThroughInput = -1;
    effect->getComponentsNeededAndProduced_public(inputRequest->second->nodeHash, edge.time, edge.view, &comps, &passThroughLayers, &passThroughTime,
                                                  &passThroughView, &processChannels, &processChannelsPerPlane, &passThroughInput);
    const EffectInstance::ComponentsNeededMap::const_iterator produced = comps.find(-1);

    return ((produced != comps.end()) && containsSameLayer(produced->second, layer)) || containsSameLayer(passThroughLayers, layer);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

bool
makeGpuTaskPlanes(const FrameGraph::Task& task,
                  const FrameRenderContext& context,
                  std::vector<GpuTaskPlane>* planes,
                  std::string* refusal)
{
    planes->clear();
    if (refusal) {
        refusal->clear();
    }
    const NodePtr& node = task.key.node;
    const std::shared_ptr<FrameRequestMap>& request = context.getRequest();
    if (!node || task.components.empty() || !request) {
        return false;
    }
    const EffectInstancePtr effect = node->getEffectInstance();
    NativeEffectBase* native = dynamic_cast<NativeEffectBase*>(effect.get());
    const NodeCtxKey nodeKey(node, task.key.contextKey);
    FrameRequestMap::const_iterator nodeRequest = request->find(nodeKey);
    const FrameViewRequest* fvRequest = request->findFrameViewRequest(nodeKey, task.key.time, task.key.view);
    if (!native || !native->opKind() || (nodeRequest == request->end()) || !nodeRequest->second || !fvRequest) {
        return false;
    }
    const ParallelRenderArgsPtr contextArgs = gpuTaskContextArgs(task, context);
    if ((task.key.contextKey != 0) && !contextArgs) {
        return false;
    }
    const ContextFrameArgsScope contextScope(effect, contextArgs);

    // renderRoI() fails such a task and posts the missing channel; the GPU would render it without a word.
    if (!node->checkSelectedChannelsPresent(task.key.time, task.key.view, nullptr)) {
        if (refusal) {
            *refusal = "a channel the node selects is missing from its input";
        }

        return false;
    }

    // What renderRoI() renders and passes through.
    EffectInstance::ComponentsNeededMap comps;
    std::list<ImageLayerDesc> passThroughLayers;
    double passThroughTime = 0.;
    int passThroughView = 0;
    std::bitset<4> processChannels;
    EffectInstance::ProcessChannelsPerPlaneMap processChannelsPerPlane;
    int passThroughInput = -1;
    native->getComponentsNeededAndProduced_public(nodeRequest->second->nodeHash, task.key.time, task.key.view, &comps, &passThroughLayers, &passThroughTime,
                                                  &passThroughView, &processChannels, &processChannelsPerPlane, &passThroughInput);
    const EffectInstance::ComponentsNeededMap::const_iterator produced = comps.find(-1);
    const std::list<ImageLayerDesc> outputLayers = (produced == comps.end()) ? std::list<ImageLayerDesc>() : produced->second;
    const int nInputs = native->getNInputs();

    for (const ImageLayerDesc& plane : task.components) {
        GpuTaskPlane entry;
        entry.plane = plane;
        if (ImageLayerDesc::findEquivalentLayer(plane, outputLayers.begin(), outputLayers.end()) != outputLayers.end()) {
            if (!makeGpuQueryForTaskPlane(task, plane, context, &entry.query) || !native->canRenderOnGpu(entry.query)) {
                return false;
            }
            // A time past the request pass's pre-fetch cap has no edge, so no task would put it on the device.
            for (const GpuInputTimes& input : entry.query.inputTimes) {
                for (double time : input.times) {
                    bool planned = false;
                    for (const FrameViewRequest::TaskEdge& edge : fvRequest->dependencies) {
                        planned = planned || ((edge.inputNb == input.inputNb) && (edge.time == time) && (edge.view == task.key.view) && edge.node.lock());
                    }
                    if (!planned) {
                        return false;
                    }
                }
            }
            for (const FrameViewRequest::TaskEdge& edge : fvRequest->dependencies) {
                if (!edge.node.lock() || (edge.inputNb < 0) || (edge.inputNb >= nInputs)) {
                    continue;
                }
                std::vector<ImageLayerDesc> extraLayers;
                if (!native->getGpuExtraInputLayers(edge.inputNb, plane, task.key.time, task.key.view, &extraLayers)) {
                    return false;
                }
                for (const ImageLayerDesc& layer : extraLayers) {
                    if (!inputCarriesLayer(context, edge, layer)) {
                        return false;
                    }
                }
            }
            // An output requested under a context, which renderGpu() reads from GpuRenderArgs::contextInputs.
            for (const FrameViewRequest::TaskEdge& edge : fvRequest->dependencies) {
                if (!edge.node.lock() || (edge.inputNb != FrameViewRequest::TaskEdge::kContextRequestInputNb) || !native->readsGpuInput(edge.inputNb, plane, task.key.time, task.key.view)) {
                    continue;
                }
                ImageLayerDesc layer;
                if (!native->getGpuInputLayer(edge.inputNb, plane, task.key.time, task.key.view, &layer) || !inputCarriesLayer(context, edge, layer)) {
                    return false;
                }
            }
            planes->push_back(entry);
            continue;
        }
        const std::list<ImageLayerDesc>::const_iterator passed = ImageLayerDesc::findEquivalentLayer(plane, passThroughLayers.begin(), passThroughLayers.end());
        if (passed == passThroughLayers.end()) {
            continue;
        }
        entry.passThrough = true;
        entry.passThroughInput = passThroughInput;
        entry.passThroughLayer = *passed;
        entry.passThroughTime = passThroughTime;
        entry.passThroughView = ViewIdx(passThroughView);
        bool resolved = false;
        for (const FrameViewRequest::TaskEdge& edge : fvRequest->dependencies) {
            if ((edge.inputNb == passThroughInput) && (edge.time == passThroughTime) && (edge.view == entry.passThroughView) && edge.node.lock()) {
                const NodePtr input = edge.node.lock();
                const FrameViewRequest* inputRequest = request->findFrameViewRequest(NodeCtxKey(input, edge.contextKey), edge.time, edge.view);
                resolved = inputRequest && containsSameLayer(inputRequest->componentsRequested, entry.passThroughLayer);
                break;
            }
        }
        if (!resolved) {
            return false;
        }
        planes->push_back(entry);
    }

    return !planes->empty();
} // makeGpuTaskPlanes

bool
taskReadsRaw(const FrameGraph::Task& task)
{
    if (!task.key.node) {
        return false;
    }
    EffectInstancePtr effect = task.key.node->getEffectInstance();
    if (!effect) {
        return false;
    }
    const int nInputs = effect->getNInputs();
    for (int i = 0; i < nInputs; ++i) {
        if (effect->getInputDataKind(i) == eDataKindRaw) {
            return true;
        }
    }

    return false;
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

GpuWeight
taskGpuWeight(const FrameGraph::Task& task)
{
    const EffectInstancePtr effect = task.key.node ? task.key.node->getEffectInstance() : EffectInstancePtr();
    const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(effect.get());
    if (!native) {
        return GpuWeight::filter();
    }

    return native->gpuWeight(task.key.time, task.key.view, task.key.mipmapLevel);
}

// taskGpuWeight(task) with the weights of the map providers concatenated into the task's inputs,
// which have no task of their own once the task samples through them.
GpuWeight
taskGpuWeightWithChains(const FrameGraph::Task& task,
                        const FrameRenderContextPtr& context)
{
    GpuWeight weight = taskGpuWeight(task);
    if (!task.key.node || !context || !context->getRequest()) {
        return weight;
    }
    FrameRequestMap::const_iterator nodeRequest = context->getRequest()->find(NodeCtxKey(task.key.node, task.key.contextKey));
    if ((nodeRequest == context->getRequest()->end()) || !nodeRequest->second) {
        return weight;
    }
    const FrameViewRequest* frameView = nodeRequest->second->getFrameViewRequest(task.key.time, task.key.view);
    if (!frameView || !frameView->globalData.transforms) {
        return weight;
    }
    for (InputMatrixMap::const_iterator it = frameView->globalData.transforms->begin(); it != frameView->globalData.transforms->end(); ++it) {
        if (it->second.newInputEffect && (it->first >= 0) && it->second.warpChain) {
            weight = it->second.warpChain->addMapGpuWeights(weight);
        }
    }

    return weight;
}

// Long enough for any driver to come up; past it, a context still initializing is presumed stuck.
const std::chrono::seconds kGpuInitWaitLimit(10);

void
waitForGpuInitIfWorthIt(const GpuContext& gpu,
                        const FrameGraph& graph,
                        const FrameRenderContextPtr& context)
{
    if (!gpu.isInitializing() || graph.tasks.empty() || !context) {
        return;
    }
    const std::chrono::steady_clock::duration left = gpu.createdAt() + kGpuInitWaitLimit - std::chrono::steady_clock::now();
    if (left <= std::chrono::steady_clock::duration::zero()) {
        return;
    }

    FrameGraph trial = graph;
    placeGraph(trial, makeRenderPlacementInputs(context));
    if (trial.regions.empty()) {
        return;
    }
    gpu.waitForInit(std::chrono::ceil<std::chrono::milliseconds>(left));
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

PlacementInputs
makeRenderPlacementInputs(const FrameRenderContextPtr& context)
{
    PlacementInputs inputs;

    inputs.canRenderOnGpu = [context](const FrameGraph::Task& task, GpuRefusal* refusal) -> bool {
        std::vector<GpuTaskPlane> planes;

        if (!context) {
            return false;
        }
        const EffectInstancePtr effect = task.key.node ? task.key.node->getEffectInstance() : EffectInstancePtr();
        if (effect && effect->offersRenderContinuation() && !effect->supportsRenderContinuationOnGpu()) {
            refusal->reason = FrameGraph::PlacementReason::NoGpuPath;
            refusal->detail = "the node offers a render continuation its GPU path cannot render after";

            return false;
        }
        if (makeGpuTaskPlanes(task, *context, &planes, &refusal->detail)) {
            return true;
        }
        const NativeEffectBase* native = dynamic_cast<const NativeEffectBase*>(effect.get());
        if (refusal->detail.empty() && native && native->opKind() && isDownscaleUnsupported(task, *native)) {
            refusal->reason = FrameGraph::PlacementReason::DownscaleUnsupported;
        }

        return false;
    };
    inputs.readsRaw = taskReadsRaw;
    inputs.taskWeight = [context](const FrameGraph::Task& task) {
        return taskGpuWeightWithChains(task, context);
    };
#ifdef NATRON_HAVE_GPU
    inputs.rootOnDevice = context && context->wantsRootOnDevice();
#endif

    // GpuRegionTask sizes its strips from the session model's transfer rates.
    GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;
    if (gpu && gpu->isAvailable()) {
        GpuTransferRates rates = GpuTransferRates::fromCalibration(gpu->calibration());
#ifdef NATRON_HAVE_GPU
        rates.pipelinedStrips = gpuStripPipeliningAllowed(gpu->pushDescriptor(), gpu->transferSharesComputeQueue());
#endif
        GpuTransferModel::session().setTransferRates(rates);
    }

    inputs.userPlacement = [](const FrameGraph::Task& task) {
        switch (task.key.node ? task.key.node->getEffectiveExecution() : Node::eExecutionAuto) {
        case Node::eExecutionCpu:
            return FrameGraph::UserPlacement::Cpu;
        case Node::eExecutionGpu:
            return FrameGraph::UserPlacement::Gpu;
        case Node::eExecutionAuto:
            break;
        }

        return FrameGraph::UserPlacement::Auto;
    };

    // A partial hit of the device tier stays a GPU candidate: a region renders what is missing into the cached image.
    inputs.isCached = [](const FrameGraph::Task& task) {
        return task.reusesStore || (task.servedFromCache && task.deviceMissingRoI.isNull());
    };

    return inputs;
} // makeRenderPlacementInputs

namespace {

struct ForcedGpuNodeOutcome {
    NodePtr node;
    bool fellBack = false;
    bool ranOnGpu = false;
    std::string text;
};

ForcedGpuNodeOutcome&
outcomeOf(std::vector<ForcedGpuNodeOutcome>& outcomes,
          const NodePtr& node)
{
    for (ForcedGpuNodeOutcome& outcome : outcomes) {
        if (outcome.node == node) {
            return outcome;
        }
    }
    outcomes.emplace_back();
    outcomes.back().node = node;

    return outcomes.back();
}

// Tells each forced-GPU node of a real graph whether placement kept it on the CPU. A node several tasks of the graph
// belong to falls back when any of them does. noGpuDevice: the graph was not placed because no GPU is usable, so
// Task::userPlacement is stamped here; otherwise placeGraph() stamped it, and reading the setting again could disagree
// with the device it chose if Execution changed in between.
void
recordForcedGpuFallbacks(FrameGraph& graph,
                         const PlacementInputs& inputs,
                         bool noGpuDevice)
{
    std::vector<ForcedGpuNodeOutcome> outcomes;
    if (noGpuDevice) {
        for (FrameGraph::Task& task : graph.tasks) {
            task.userPlacement = inputs.userPlacement ? inputs.userPlacement(task) : FrameGraph::UserPlacement::Auto;
        }
        for (const FrameGraph::Task& task : graph.tasks) {
            if (!task.key.node || (task.userPlacement != FrameGraph::UserPlacement::Gpu)) {
                continue;
            }
            if (task.isIdentity || task.reusesStore || task.servedFromCache) {
                continue;
            }
            ForcedGpuNodeOutcome& outcome = outcomeOf(outcomes, task.key.node);
            if (!outcome.fellBack) {
                outcome.fellBack = true;
                outcome.text = placementReasonText(FrameGraph::PlacementReason::NoGpuDevice);
            }
        }
    } else {
        for (const FrameGraph::Task& task : graph.tasks) {
            if (task.key.node && (task.userPlacement == FrameGraph::UserPlacement::Gpu) && (task.device == FrameGraph::Device::Gpu)) {
                outcomeOf(outcomes, task.key.node).ranOnGpu = true;
            }
        }
        for (const ForcedGpuFallback& fallback : forcedGpuFallbacks(graph)) {
            const FrameGraph::Task& task = graph.tasks[fallback.task];
            if (!task.key.node) {
                continue;
            }
            ForcedGpuNodeOutcome& outcome = outcomeOf(outcomes, task.key.node);
            if (!outcome.fellBack) {
                outcome.fellBack = true;
                outcome.text = placementReasonText(fallback.reason);
                if (!fallback.detail.empty()) {
                    outcome.text += ": " + fallback.detail;
                }
            }
        }
    }

    for (const ForcedGpuNodeOutcome& outcome : outcomes) {
        if (outcome.fellBack) {
            outcome.node->setForcedGpuPlacementFallback(outcome.text);
        } else if (outcome.ranOnGpu) {
            outcome.node->setForcedGpuPlacementFallback(std::string());
        }
    }
}

} // namespace

bool
placeRenderGraph(FrameGraph& graph,
                 const FrameRenderContextPtr& context,
                 ShadowPlacement* shadow,
                 bool recordsForcedFallbacks)
{
    GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;
    if (gpu) {
        waitForGpuInitIfWorthIt(*gpu, graph, context);
        gpu->recoverIfLost();
    }
    if (graph.tasks.empty() || !context) {
        return false;
    }
    const PlacementInputs inputs = makeRenderPlacementInputs(context);
    if (!isGpuPlacementAvailable()) {
        if (recordsForcedFallbacks) {
            recordForcedGpuFallbacks(graph, inputs, true);
        }

        return false;
    }
    if (shadow) {
        *shadow = placeGraphWithShadow(graph, inputs);
    } else {
        placeGraph(graph, inputs);
    }
    if (recordsForcedFallbacks) {
        recordForcedGpuFallbacks(graph, inputs, false);
    }

    return true;
}

bool
placeExtensionGraph(FrameGraph& graph,
                    const FrameRenderContextPtr& context,
                    bool rootsReadOnDevice)
{
    if (graph.tasks.empty() || !context) {
        return false;
    }
    PlacementInputs inputs = makeRenderPlacementInputs(context);
    inputs.rootOnDevice = rootsReadOnDevice;
    if (!isGpuPlacementAvailable()) {
        recordForcedGpuFallbacks(graph, inputs, true);

        return false;
    }
    placeGraph(graph, inputs);
    recordForcedGpuFallbacks(graph, inputs, false);

    return true;
}

ShadowPlacement
placeGraphWithShadow(FrameGraph& graph,
                     const PlacementInputs& inputs)
{
    ShadowPlacement result;

    result.graph = graph;
    placeGraph(graph, inputs);

    result.servedFromCache.resize(graph.tasks.size(), false);
    for (std::size_t i = 0; i < graph.tasks.size(); ++i) {
        result.servedFromCache[i] = graph.tasks[i].placementReason == FrameGraph::PlacementReason::Cached;
    }

    PlacementInputs shadowInputs = inputs;
    shadowInputs.isCached = nullptr;
    placeGraph(result.graph, shadowInputs);

    return result;
}

NATRON_NAMESPACE_EXIT
