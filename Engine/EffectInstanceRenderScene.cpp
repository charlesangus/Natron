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

#include "EffectInstance.h"
#include "EffectInstancePrivate.h"

#include <atomic>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/ParallelRenderArgs.h"

NATRON_NAMESPACE_ENTER

ScenePayload
EffectInstance::SceneRenderActionArgs::getInputScene(int inputNb) const
{
    std::map<int, ScenePayload>::const_iterator found = inputScenes.find(inputNb);

    return (found == inputScenes.end()) ? ScenePayload() : found->second;
}

const SceneEvaluationContext&
EffectInstance::SceneRenderActionArgs::getInputContext(int inputNb) const
{
    std::map<int, SceneEvaluationContext>::const_iterator found = inputContexts.find(inputNb);

    return (found == inputContexts.end()) ? context : found->second;
}

namespace {

void
setSceneError(std::string* errorMessage,
              const std::string& message)
{
    if (errorMessage) {
        *errorMessage = message;
    }
}

std::atomic<int> scenePreparerCount { 0 };

// Every node upstream of root and root itself, inputs before the nodes reading them. Iterative,
// as graphs can be deeper than the stack.
std::vector<EffectInstancePtr>
upstreamInputsFirst(const EffectInstancePtr& root)
{
    std::vector<EffectInstancePtr> order;
    std::unordered_set<const EffectInstance*> visited;
    std::vector<std::pair<EffectInstancePtr, int>> stack;

    visited.insert(root.get());
    stack.emplace_back(root, 0);
    while (!stack.empty()) {
        std::pair<EffectInstancePtr, int>& top = stack.back();
        if (top.second >= top.first->getNInputs()) {
            order.push_back(top.first);
            stack.pop_back();
            continue;
        }
        const EffectInstancePtr input = top.first->getInput(top.second);
        ++top.second;
        if (input && visited.insert(input.get()).second) {
            stack.emplace_back(input, 0);
        }
    }

    return order;
}

/**
 * The id evaluateScene() gives a scene input it maps onto another load set, by the id of the
 * context mapped from, the node (its main instance) and the input number. An entry lives as long
 * as both the context id it was mapped from and its node: it is erased when the id's owner
 * retires it (EffectInstance::retireSceneContextId()) or the node is destroyed, and the id it
 * handed out is retired with it. Never destroyed: a node may be destroyed during static teardown.
 **/
struct SceneInputContextIds {
    typedef std::tuple<U64, const EffectInstance*, int> Key;

    std::mutex lock;
    std::map<Key, U64> ids;
    std::map<const EffectInstance*, std::set<Key>> byNode;

    static SceneInputContextIds& instance()
    {
        static SceneInputContextIds* ids = new SceneInputContextIds;

        return *ids;
    }

    // Erases the entries mapped from the ids in retired, and from the ids those handed out. Call with lock held.
    void retire(std::vector<U64> retired)
    {
        while (!retired.empty()) {
            const U64 id = retired.back();
            retired.pop_back();
            std::map<Key, U64>::iterator it = ids.lower_bound(Key(id, nullptr, std::numeric_limits<int>::min()));
            while ((it != ids.end()) && (std::get<0>(it->first) == id)) {
                retired.push_back(it->second);
                std::map<const EffectInstance*, std::set<Key>>::iterator node = byNode.find(std::get<1>(it->first));
                if (node != byNode.end()) {
                    node->second.erase(it->first);
                    if (node->second.empty()) {
                        byNode.erase(node);
                    }
                }
                it = ids.erase(it);
            }
        }
    }
};
} // anonymous namespace

void
EffectInstance::setPreparesSceneSources(bool prepares)
{
    scenePreparerCount.fetch_add(prepares ? 1 : -1);
}

bool
EffectInstance::producesSceneData() const
{
    NodePtr node = getNode();

    if (!node) {
        return false;
    }

    bool isAmbiguous = false;

    return node->getEffectiveOutputDataKind(&isAmbiguous) == eDataKindScene && !isAmbiguous;
}

bool
EffectInstance::getSceneDisplaySource(double /*time*/,
                                      ViewIdx /*view*/,
                                      SceneDisplaySource* /*source*/) const
{
    return false;
}

EffectInstance::RenderRoIRetCode
EffectInstance::evaluateScene(const EvaluateSceneArgs& args,
                              ScenePayload* outputScene,
                              std::string* errorMessage)
{
    assert(outputScene);
    if (!outputScene) {
        return eRenderRoIRetCodeFailed;
    }
    *outputScene = ScenePayload();

    // Same guard as renderDeepRoI(): a render clone forwards to the main instance, which owns
    // the node's memoized layer and the TLS.
    if (_imp->mainInstance) {
        return _imp->mainInstance->evaluateScene(args, outputScene, errorMessage);
    }

    PullFreshRecorder freshRecorder;

    // A scene worker's job outlives the destruction of the nodes it evaluates, which leaves their
    // effects without a node, or a node whose effect destroyNode() takes away; held, the node
    // stays valid until this evaluation ends.
    const NodePtr node = getNode();
    if (!node || node->isBeingDestroyed()) {
        return eRenderRoIRetCodeAborted;
    }
    // Spans nest as the evaluation recurses upstream: a node's own time is its span less its inputs'.
    const utilityProfile::Span timed(args.context.includesEverything() ? "scene_evaluate" : "scene_evaluate_subset", [&node]() { return node->getScriptName_mt_safe(); });
    utilityProfile::count(utilityProfile::Counter::SceneEvaluation);

    ParallelRenderArgsPtr frameArgs = getFrameArgs();
    // Popped when the call returns, so a later direct call does not find this call's hash on the thread.
    FrameArgsToken fallbackFrameArgs;
    if (!frameArgs) {
        // A direct call (a test, a script, the viewer asking for a stage): give the hash the
        // identity cache keys on and the abort flag somewhere to live, as renderDeepRoI() does.
        frameArgs = std::make_shared<ParallelRenderArgs>();
        {
            NodesWList outputs;
            node->getOutputs_mt_safe(outputs);
            frameArgs->visitsCount = (int)outputs.size();
        }
        frameArgs->time = args.time;
        frameArgs->nodeHash = getHash();
        frameArgs->view = args.view;
        frameArgs->isSequentialRender = false;
        frameArgs->isRenderResponseToUserInteraction = true;
        // The viewer's scene path sets up no frame args, but its render is on the thread, and is
        // the one an edit aborts: nodes reading the abort flag from these args must see it.
        adoptThreadAbortState(frameArgs.get());
        if (args.abortInfo) {
            frameArgs->abortInfo = args.abortInfo;
        }
        fallbackFrameArgs = FrameArgsToken(this, frameArgs);
    }

    if (aborted()) {
        return eRenderRoIRetCodeAborted;
    }

    if (!SceneWriteBarrier::isReadingOnThisThread() && (scenePreparerCount.load() > 0)) {
        const std::vector<EffectInstancePtr> upstream = upstreamInputsFirst(shared_from_this());
        for (const EffectInstancePtr& effect : upstream) {
            const RenderRoIRetCode code = effect->prepareSceneSources(args, errorMessage);
            if (code != eRenderRoIRetCodeOk) {
                return code;
            }
            if (aborted()) {
                return eRenderRoIRetCodeAborted;
            }
        }
    }

    // An evaluation reads layers and opens files from start to end: a layer reload waits for it,
    // and one waiting holds new evaluations off. Re-entrant, so only the outermost one counts.
    SceneWriteBarrier::ReadScope read;

    const U64 nodeHash = frameArgs->nodeHash;

    ////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// Check if effect is identity /////////////////////////////////

    {
        double identityTime = args.time;
        ViewIdx identityView(args.view);
        int identityInputNb = -1;
        bool identity;

        try {
            const utilityProfile::Span identityTimed("scene_identity", [&node]() { return node->getScriptName_mt_safe(); });
            identity = isIdentity_public(true, nodeHash, args.time, RenderScale(), RectI(), args.view, &identityTime, &identityView, &identityInputNb);
        } catch (const std::exception& e) {
            setSceneError(errorMessage, getScriptName_mt_safe() + ": " + e.what());

            return eRenderRoIRetCodeFailed;
        } catch (...) {
            setSceneError(errorMessage, getScriptName_mt_safe() + ": could not tell whether the node passes its input through");

            return eRenderRoIRetCodeFailed;
        }

        if (identity) {
            if (identityInputNb == -1) {
                return eRenderRoIRetCodeOk;
            }
            if (identityInputNb == -2) {
                // An identity of itself at another time: guard against the degenerate answer
                // that would recurse forever.
                if (identityTime == args.time) {
                    setSceneError(errorMessage, getScriptName_mt_safe() + ": the node is an identity of itself");

                    return eRenderRoIRetCodeFailed;
                }

                takeLastPullFresh();
                const RenderRoIRetCode selfCode = evaluateScene(EvaluateSceneArgs(identityTime, identityView, args.context, args.abortInfo), outputScene, errorMessage);
                freshRecorder.setFresh(takeLastPullFresh());

                return selfCode;
            }

            EffectInstancePtr identityInput = getIdentitySource(identityInputNb);
            if (!identityInput || !identityInput->producesSceneData()) {
                return eRenderRoIRetCodeOk;
            }

            takeLastPullFresh();
            const RenderRoIRetCode identityCode = identityInput->evaluateScene(EvaluateSceneArgs(identityTime, identityView, args.context, args.abortInfo), outputScene, errorMessage);
            if (takeLastPullFresh()) {
                freshRecorder.setFresh(true);
                node->noteInputExecution(identityInputNb);
            }

            return identityCode;
        }
    }

    ////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// Pull the scene inputs ///////////////////////////////////////

    SceneRenderActionArgs actionArgs;
    actionArgs.time = args.time;
    actionArgs.view = args.view;
    actionArgs.isRenderResponseToUserInteraction = frameArgs->isRenderResponseToUserInteraction;
    actionArgs.context = args.context;

    // The reach each input evaluated on a load set of its own gathered, on that input's paths.
    std::vector<std::pair<int, SceneLoadReachPtr>> inputReaches;
    const auto addInputReaches = [this, &args, &inputReaches]() {
        SceneEvaluationContext::Scope contextScope(args.context);

        for (const std::pair<int, SceneLoadReachPtr>& inputReach : inputReaches) {
            const std::vector<std::string> prefixes = inputReach.second->getPrefixes();
            if (prefixes.empty()) {
                continue;
            }
            std::vector<std::string> mapped;
            try {
                mapSceneInputReach(inputReach.first, args.time, args.view, prefixes, &mapped);
            } catch (...) {
                // Unmapped, a load anywhere has to re-evaluate the node.
                mapped.assign(1, std::string("/"));
            }
            args.context.reach->add(mapped);
        }
    };
    // Whatever way the evaluation ends, a load in what its inputs read has to re-evaluate it.
    struct InputReachesGuard {
        const std::function<void()> add;

        ~InputReachesGuard()
        {
            try {
                add();
            } catch (...) {
            }
        }
    } inputReachesGuard { addInputReaches };

    // The inputs' draw rules in input order, kept from the action: what it sets on its output
    // are its own rules, and a payload it passes on from an input would otherwise bring that
    // input's rules twice.
    SceneDrawRules drawRules;
    // The output stacks this node's layer on its inputs' layers, so it is fresh when one of them is.
    bool anyInputFresh = false;
    const int nInputs = getNInputs();
    for (int i = 0; i < nInputs; ++i) {
        EffectInstancePtr input = getInput(i);

        if (!input || !input->producesSceneData()) {
            continue;
        }

        SceneEvaluationContext inputContext;
        try {
            inputContext = getSceneInputContext(i, args.context, args.time, args.view);
        } catch (const std::exception& e) {
            setSceneError(errorMessage, getScriptName_mt_safe() + ": " + e.what());

            return eRenderRoIRetCodeFailed;
        } catch (...) {
            setSceneError(errorMessage, getScriptName_mt_safe() + ": could not tell which payloads input " + std::to_string(i) + " needs");

            return eRenderRoIRetCodeFailed;
        }

        ScenePayload inputScene;
        takeLastPullFresh();
        RenderRoIRetCode inputCode;
        if (inputContext.hasSameLoadSet(args.context) && (inputContext.reach == args.context.reach)) {
            inputCode = input->evaluateScene(args, &inputScene, errorMessage);
        } else {
            inputContext.id = getSceneInputContextId(args.context.id, i, true);
            inputContext.reach.reset();
            if (args.context.reach) {
                inputContext.reach = std::make_shared<SceneLoadReach>();
                inputReaches.push_back(std::make_pair(i, inputContext.reach));
            }
            actionArgs.inputContexts[i] = inputContext;
            inputCode = input->evaluateScene(EvaluateSceneArgs(args.time, args.view, inputContext, args.abortInfo), &inputScene, errorMessage);
        }
        const bool inputFresh = takeLastPullFresh();
        if (inputCode != eRenderRoIRetCodeOk) {
            return inputCode;
        }
        // An input that re-emitted the layers it authored before lights no edge.
        if (inputFresh) {
            node->noteInputExecution(i);
            anyInputFresh = true;
        }
        appendSceneDrawRules(inputScene.getDrawRules(), &drawRules);
        actionArgs.inputScenes[i] = inputScene.getDrawRules().empty() ? inputScene : inputScene.withDrawRules(SceneDrawRules());
    }

    if (aborted()) {
        return eRenderRoIRetCodeAborted;
    }

    ////////////////////////////////////////////////////////////////////////////////////////////
    ////////////////////////////// Render //////////////////////////////////////////////////////

    ScenePayload renderedScene;
    std::string renderError;
    StatusEnum st;
    // The inputs were evaluated above, so the layers authored from here on are this node's.
    const U64 authoredBefore = SceneLayerMemo::getLayersAuthoredOnThread();
    try {
        // What the node's memoized layer is kept for, without every node passing it on.
        SceneEvaluationContext::Scope contextScope(args.context);
        const utilityProfile::Span timedAction("scene_render_action", [&node]() { return node->getScriptName_mt_safe(); });
        st = renderScene(actionArgs, &renderedScene, &renderError);
    } catch (const std::exception& e) {
        st = eStatusFailed;
        renderError = e.what();
    } catch (...) {
        st = eStatusFailed;
    }

    if (aborted()) {
        // A failure that cancelled the render is still the reason the caller sees; a pure abort
        // leaves whatever message is already there.
        if (st != eStatusOK && !renderError.empty()) {
            setSceneError(errorMessage, renderError);
        }

        return eRenderRoIRetCodeAborted;
    }

    if (st != eStatusOK) {
        if (st == eStatusReplyDefault) {
            setSceneError(errorMessage, getScriptName_mt_safe() + " does not produce a scene");
        } else if (renderError.empty()) {
            setSceneError(errorMessage, getScriptName_mt_safe() + ": scene evaluation failed");
        } else {
            setSceneError(errorMessage, renderError);
        }

        return eRenderRoIRetCodeFailed;
    }

    if (drawRules.empty()) {
        *outputScene = renderedScene;
    } else {
        appendSceneDrawRules(renderedScene.getDrawRules(), &drawRules);
        *outputScene = renderedScene.withDrawRules(drawRules);
    }
    const bool authored = SceneLayerMemo::getLayersAuthoredOnThread() != authoredBefore;
    if (authored) {
        node->noteExecution(Node::eExecutionDeviceCpu);
    }
    freshRecorder.setFresh(authored || anyInputFresh);

    return eRenderRoIRetCodeOk;
} // EffectInstance::evaluateScene

U64
EffectInstance::getSceneInputContextId(U64 ctxId,
                                       int inputNb,
                                       bool registerMiss) const
{
    const EffectInstance* owner = _imp->mainInstance ? _imp->mainInstance : this;
    const SceneInputContextIds::Key key(ctxId, owner, inputNb);
    SceneInputContextIds& registry = SceneInputContextIds::instance();
    std::lock_guard<std::mutex> locker(registry.lock);

    std::map<SceneInputContextIds::Key, U64>::const_iterator found = registry.ids.find(key);
    if (found != registry.ids.end()) {
        return found->second;
    }
    const U64 id = SceneEvaluationContext::makeId();
    if (registerMiss) {
        registry.ids[key] = id;
        registry.byNode[owner].insert(key);
    }

    return id;
}

void
EffectInstance::retireSceneContextId(U64 id)
{
    SceneInputContextIds& registry = SceneInputContextIds::instance();
    std::lock_guard<std::mutex> locker(registry.lock);

    registry.retire(std::vector<U64>(1, id));
}

void
EffectInstance::retireSceneInputContextIds()
{
    if (_imp->mainInstance) {
        return;
    }
    SceneInputContextIds& registry = SceneInputContextIds::instance();
    std::lock_guard<std::mutex> locker(registry.lock);

    std::map<const EffectInstance*, std::set<SceneInputContextIds::Key>>::iterator node = registry.byNode.find(this);
    if (node == registry.byNode.end()) {
        return;
    }
    std::vector<U64> retired;
    for (const SceneInputContextIds::Key& key : node->second) {
        std::map<SceneInputContextIds::Key, U64>::iterator it = registry.ids.find(key);
        if (it != registry.ids.end()) {
            retired.push_back(it->second);
            registry.ids.erase(it);
        }
    }
    registry.byNode.erase(node);
    registry.retire(retired);
}

bool
EffectInstance::getSceneIdentity(double time,
                                 ViewIdx view,
                                 double* identityTime,
                                 ViewIdx* identityView,
                                 int* identityInputNb) const
{
    const EffectInstance* owner = _imp->mainInstance ? _imp->mainInstance : this;
    *identityTime = time;
    *identityView = view;
    *identityInputNb = -1;
    try {
        return const_cast<EffectInstance*>(owner)->isIdentity_public(true, owner->getHash(), time, RenderScale(), RectI(), view, identityTime, identityView, identityInputNb);
    } catch (...) {
        // evaluateScene() fails on it, which maps nothing either way.
        return false;
    }
}

SceneEvaluationContext
EffectInstance::getEvaluatedSceneInputContext(int inputNb,
                                              const SceneEvaluationContext& ctx,
                                              double time,
                                              ViewIdx view) const
{
    double identityTime = time;
    ViewIdx identityView = view;
    int identityInputNb = -1;
    if (getSceneIdentity(time, view, &identityTime, &identityView, &identityInputNb)) {
        // evaluateScene() hands ctx itself to what it passes through.
        if ((identityInputNb == -2) && (identityTime != time)) {
            return getEvaluatedSceneInputContext(inputNb, ctx, identityTime, identityView);
        }

        return ctx;
    }
    // evaluateScene() always has a reach to compare, so one stands in when ctx has none.
    SceneEvaluationContext asked = ctx;
    if (!asked.reach) {
        asked.reach = std::make_shared<SceneLoadReach>();
    }
    SceneEvaluationContext mapped = getSceneInputContext(inputNb, asked, time, view);
    if (mapped.hasSameLoadSet(asked) && (mapped.reach == asked.reach)) {
        return ctx;
    }
    // Only an evaluation registers an id: one not yet made is not one anything is stored under.
    mapped.id = getSceneInputContextId(ctx.id, inputNb, false);
    mapped.reach.reset();

    return mapped;
}

NATRON_NAMESPACE_EXIT
