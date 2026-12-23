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

#include "USDPrune.h"

#include <algorithm>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/InstanceAuthoring.h"
#include "Engine/Nodes/Scene/InstanceSelector.h"
#include "Engine/Nodes/Scene/SceneKindWalk.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"

#include <pxr/usd/usdLux/boundableLightBase.h>
#include <pxr/usd/usdLux/lightFilter.h>
#include <pxr/usd/usdLux/nonboundableLightBase.h>
#include <pxr/usd/usdRender/pass.h>
#include <pxr/usd/usdRender/product.h>
#include <pxr/usd/usdRender/var.h>

NATRON_NAMESPACE_ENTER

namespace {
typedef std::unordered_set<PXR_NS::SdfPath, PXR_NS::SdfPath::Hash> PathSet;

struct IsolateKeeps {
    bool lights = true;
    bool cameras = true;
    bool materials = true;
    bool renderSettings = true;

    bool any() const
    {
        return lights || cameras || materials || renderSettings;
    }
};

// The prims an isolate walks: what is on the stage, unloaded payloads included, since a viewer
// draws those.
const PXR_NS::Usd_PrimFlagsPredicate&
isolatePredicate()
{
    static const PXR_NS::Usd_PrimFlagsPredicate predicate = PXR_NS::UsdPrimIsActive && PXR_NS::UsdPrimIsDefined && !PXR_NS::UsdPrimIsAbstract;

    return predicate;
}

bool
isKeptType(const PXR_NS::UsdPrim& prim,
           const IsolateKeeps& keeps)
{
    if (keeps.lights && (prim.IsA<PXR_NS::UsdLuxBoundableLightBase>() || prim.IsA<PXR_NS::UsdLuxNonboundableLightBase>() || prim.IsA<PXR_NS::UsdLuxLightFilter>())) {
        return true;
    }
    if (keeps.cameras && prim.IsA<PXR_NS::UsdGeomCamera>()) {
        return true;
    }
    if (keeps.materials && prim.IsA<PXR_NS::UsdShadeMaterial>()) {
        return true;
    }

    return keeps.renderSettings && (prim.IsA<PXR_NS::UsdRenderSettings>() || prim.IsA<PXR_NS::UsdRenderProduct>() || prim.IsA<PXR_NS::UsdRenderVar>() || prim.IsA<PXR_NS::UsdRenderPass>());
}

// Whether a pattern reaching below prefixes can select path or a prim below or above it.
bool
reachTouches(const PXR_NS::SdfPath& path,
             const std::vector<PXR_NS::SdfPath>& prefixes)
{
    for (const PXR_NS::SdfPath& prefix : prefixes) {
        if (prefix.HasPrefix(path) || path.HasPrefix(prefix)) {
            return true;
        }
    }

    return false;
}

class AbortPoll {
public:
    explicit AbortPoll(const std::function<bool()>& aborted)
        : _aborted(aborted)
        , _count(0)
    {
    }

    bool operator()()
    {
        return ((++_count & 1023) == 0) && _aborted();
    }

private:
    const std::function<bool()>& _aborted;
    U64 _count;
};

struct IsolateFrame {
    PXR_NS::SdfPath path;
    // In the kept set: left alone with everything below it.
    bool kept = false;
    // A prim below is kept.
    bool holdsKept = false;
    // Its children cannot be authored on: an instance, or an unloaded payload.
    bool leaf = false;
    // Hiding it hides something: it can be drawn, or it is a leaf, which can hold what can.
    bool hideable = false;
    // The prune roots found below it, when it holds a kept prim.
    std::vector<PXR_NS::SdfPath> roots;
    // What pruning each child holding no kept prim authors on.
    std::vector<PXR_NS::SdfPath> candidates;
};

/**
 * The highest prims of stage off every path to matches and to the prims keeps names: what
 * isolating matches prunes, sorted. In a partial evaluation an unloaded payload stays when the
 * pattern can reach it (reach). An instance is kept whole when it holds a kept prim, since USD
 * cannot author inside it. Hide replaces a root that cannot be drawn by the highest prims below
 * it that can, or that hold what an instance or an unloaded payload draws. False when aborted
 * turned true.
 **/
bool
findIsolateRoots(const PXR_NS::UsdStageRefPtr& stage,
                 const std::vector<PXR_NS::SdfPath>& matches,
                 const std::vector<PXR_NS::SdfPath>& reach,
                 bool partial,
                 const IsolateKeeps& keeps,
                 bool hide,
                 const std::function<bool()>& aborted,
                 std::vector<PXR_NS::SdfPath>* roots)
{
    AbortPoll poll(aborted);
    const PathSet matched(matches.begin(), matches.end());
    PathSet aboveMatches;
    for (const PXR_NS::SdfPath& path : matches) {
        for (PXR_NS::SdfPath parent = path.GetParentPath(); !parent.IsEmpty() && !parent.IsAbsoluteRootPath(); parent = parent.GetParentPath()) {
            if (!aboveMatches.insert(parent).second) {
                break;
            }
        }
    }
    // Only kept types and reachable unloaded payloads are found by looking below a prim.
    const bool searchBelow = partial || keeps.any();

    std::vector<IsolateFrame> stack(1);
    stack.front().holdsKept = true;
    PXR_NS::UsdPrimRange range = PXR_NS::UsdPrimRange::PreAndPostVisit(stage->GetPseudoRoot(), PXR_NS::UsdTraverseInstanceProxies(isolatePredicate()));
    for (PXR_NS::UsdPrimRange::iterator it = range.begin(); it != range.end(); ++it) {
        if (poll()) {
            return false;
        }
        const PXR_NS::UsdPrim& prim = *it;
        if (prim.IsPseudoRoot()) {
            continue;
        }
        if (!it.IsPostVisit()) {
            IsolateFrame frame;
            frame.path = prim.GetPath();
            const bool unloaded = partial && isUnloadedPayload(prim);
            frame.leaf = prim.IsInstance() || unloaded;
            frame.hideable = frame.leaf || prim.IsA<PXR_NS::UsdGeomImageable>();
            if (matched.count(frame.path) || (frame.leaf && aboveMatches.count(frame.path))) {
                frame.kept = true;
            } else if (unloaded) {
                frame.kept = reachTouches(frame.path, reach);
            } else if (isKeptType(prim, keeps)) {
                frame.kept = true;
            }
            const bool descend = !frame.kept && (searchBelow || aboveMatches.count(frame.path) || (hide && !frame.hideable));
            if (!descend) {
                it.PruneChildren();
            }
            stack.push_back(frame);
            continue;
        }

        if (stack.size() < 2) {
            continue;
        }
        IsolateFrame frame = std::move(stack.back());
        stack.pop_back();
        IsolateFrame& parent = stack.back();
        if (frame.leaf && frame.holdsKept) {
            frame.kept = true;
        }
        if (frame.kept) {
            parent.holdsKept = true;
        } else if (frame.holdsKept) {
            parent.holdsKept = true;
            parent.roots.insert(parent.roots.end(), frame.roots.begin(), frame.roots.end());
            parent.roots.insert(parent.roots.end(), frame.candidates.begin(), frame.candidates.end());
        } else if (!hide || frame.hideable) {
            parent.candidates.push_back(frame.path);
        } else {
            // Hiding a prim that cannot be drawn hides nothing below it.
            parent.candidates.insert(parent.candidates.end(), frame.candidates.begin(), frame.candidates.end());
        }
    }
    IsolateFrame& top = stack.front();
    top.roots.insert(top.roots.end(), top.candidates.begin(), top.candidates.end());
    std::sort(top.roots.begin(), top.roots.end());
    *roots = std::move(top.roots);

    return true;
} // findIsolateRoots

// What the instance entries of a pattern prune. It holds nothing of the stage it was read from.
struct InstancePrune {
    // One per instancer some instances are pruned from.
    std::vector<InstanceAuthoring::Removal> removals;
    // Isolating only: the instancers with a selected instance, and their prototypes.
    std::vector<PXR_NS::SdfPath> kept;
    std::vector<std::string> warnings;
    // The prims whose loading can change the above.
    std::vector<std::string> loadReach;
};

typedef std::shared_ptr<const InstancePrune> InstancePrunePtr;

struct InstancePruneRequest {
    std::vector<InstanceSelector::Entry> entries;
    InstanceAuthoring::RemovalModeEnum mode = InstanceAuthoring::eRemovalDeactivate;
    bool isolate = false;
    std::vector<double> frames;
    double framesPerSecond = 0.;
};

// Adds to kept the prototypes of every point instancer at or below a path of work, then those of the
// instancers found there, until nothing is new. A walk never enters a prim twice, which also ends a
// cycle, and does not enter an unloaded payload. Each followed prim is added to reach as well, so
// that loading a payload there is noticed. False when aborted.
bool
followPrototypes(const PXR_NS::UsdStageRefPtr& stage,
                 std::vector<PXR_NS::SdfPath> work,
                 const std::function<bool()>& aborted,
                 std::vector<PXR_NS::SdfPath>* kept,
                 std::vector<std::string>* reach)
{
    AbortPoll poll(aborted);
    std::set<PXR_NS::SdfPath> walked;
    while (!work.empty()) {
        const PXR_NS::SdfPath root = work.back();
        work.pop_back();
        if (aborted()) {
            return false;
        }
        const PXR_NS::UsdPrim rootPrim = stage->GetPrimAtPath(root);
        if (!rootPrim) {
            continue;
        }
        bool inside = false;
        for (PXR_NS::SdfPath above = root; !inside && !above.IsAbsoluteRootPath(); above = above.GetParentPath()) {
            inside = walked.count(above) != 0;
        }
        if (inside) {
            continue;
        }
        walked.insert(root);
        reach->push_back(root.GetString());
        PXR_NS::UsdPrimRange range(rootPrim, PXR_NS::UsdTraverseInstanceProxies());
        for (auto it = range.begin(); it != range.end(); ++it) {
            if (poll()) {
                return false;
            }
            const PXR_NS::SdfPath path = it->GetPath();
            if ((path != root) && walked.count(path)) {
                it.PruneChildren();
                continue;
            }
            if (!it->IsA<PXR_NS::UsdGeomPointInstancer>()) {
                continue;
            }
            reach->push_back(path.GetString());
            PXR_NS::SdfPathVector prototypes;
            PXR_NS::UsdGeomPointInstancer(*it).GetPrototypesRel().GetForwardedTargets(&prototypes);
            for (const PXR_NS::SdfPath& prototype : prototypes) {
                if (prototype.IsPrimPath() && !walked.count(prototype)) {
                    kept->push_back(prototype);
                    work.push_back(prototype);
                }
            }
        }
    }

    return true;
} // followPrototypes

// Returns false with *errorMessage set when an entry cannot be read, and with it empty when aborted
// turned true.
bool
readInstancePrune(const PXR_NS::UsdStageRefPtr& stage,
                  const ScenePayload& upstream,
                  const InstancePruneRequest& request,
                  const std::function<bool()>& aborted,
                  InstancePrune* result,
                  std::string* errorMessage)
{
    const auto frameToTime = [&upstream, &request](double frame) {
        return SceneOps::frameToTimeCode(upstream, frame, request.framesPerSecond);
    };
    std::vector<PXR_NS::UsdTimeCode> times;
    for (double frame : request.frames) {
        times.push_back(PXR_NS::UsdTimeCode(frameToTime(frame)));
    }
    std::vector<std::string> paths;
    std::vector<PXR_NS::SdfPath> prototypeRoots;
    for (const InstanceSelector::Entry& entry : request.entries) {
        paths.push_back(entry.path);
        // Isolating around every instance prunes none, but still has to know that there are some.
        const bool pruneOthers = request.isolate && !entry.all;
        const bool perTime = request.mode == InstanceAuthoring::eRemovalHide;
        InstanceSelector::Selection selection;
        InstanceSelector::TimedIds ids;
        if (!InstanceSelector::resolveOverTime(stage, entry, pruneOthers ? InstanceSelector::eInstanceSetUnselected : InstanceSelector::eInstanceSetSelected, times,
                                               perTime, aborted, &selection, &ids, errorMessage)) {
            return false;
        }
        result->warnings.insert(result->warnings.end(), selection.warnings.begin(), selection.warnings.end());
        const bool selects = pruneOthers ? !selection.indices.empty() : !ids.all.empty();
        if (!selects) {
            continue;
        }
        if (request.isolate) {
            result->kept.push_back(selection.path);
            PXR_NS::SdfPathVector prototypes;
            PXR_NS::UsdGeomPointInstancer(stage->GetPrimAtPath(selection.path)).GetPrototypesRel().GetForwardedTargets(&prototypes);
            for (const PXR_NS::SdfPath& prototype : prototypes) {
                if (prototype.IsPrimPath()) {
                    result->kept.push_back(prototype);
                    prototypeRoots.push_back(prototype);
                }
            }
        }
        if ((request.isolate && entry.all) || ids.all.empty()) {
            continue;
        }
        InstanceAuthoring::Removal removal;
        if (!InstanceAuthoring::readRemovalOverTime(stage, selection.path, request.mode, ids, request.frames, frameToTime, aborted, &removal, errorMessage)) {
            return false;
        }
        result->removals.push_back(std::move(removal));
    }
    if (!prototypeRoots.empty() && !followPrototypes(stage, std::move(prototypeRoots), aborted, &result->kept, &paths)) {
        return false;
    }
    result->loadReach = SceneOps::getLoadReach(stage, paths);

    return true;
} // readInstancePrune

struct IsolateResult {
    std::vector<PXR_NS::SdfPath> targets;
    // The instancers among the instance entries that a plain match keeps whole.
    std::vector<PXR_NS::SdfPath> wholeInstancers;
};

std::string
joinLines(const std::vector<std::string>& lines)
{
    std::string text;
    for (const std::string& line : lines) {
        if (!text.empty()) {
            text += '\n';
        }
        text += line;
    }

    return text;
}

// Evaluation contexts a ResultCache remembers results for at once.
const std::size_t kResultCacheEntries = 4;

// What evaluations of a pattern on an input gave, the last one of each context.
template <typename RESULT>
class ResultCache {
public:
    // The result for these, when an evaluation remembered it. settings is all it depends on besides.
    bool find(const ScenePayload& upstream,
              const SceneEvaluationContext& context,
              const std::string& pattern,
              U64 settings,
              RESULT* result)
    {
        std::lock_guard<std::mutex> lock(_mutex);

        for (typename std::list<Entry>::iterator it = _entries.begin(); it != _entries.end(); ++it) {
            if ((it->pattern != pattern) || (it->settings != settings) || !it->upstream.isSameStack(upstream)
                || (it->upstream.getStackHash() != upstream.getStackHash()) || !SceneEvaluationContext(0, it->loadSet).hasSameLoadSet(context)) {
                continue;
            }
            *result = it->result;
            Entry entry = *it;
            entry.context = context.id;
            entry.upstream = upstream;
            entry.loadSet = context.loadSet;
            _entries.erase(it);
            removeContext(context.id);
            _entries.push_front(entry);

            return true;
        }

        return false;
    }

    void store(const ScenePayload& upstream,
               const SceneEvaluationContext& context,
               const std::string& pattern,
               U64 settings,
               const RESULT& result)
    {
        std::lock_guard<std::mutex> lock(_mutex);

        removeContext(context.id);
        Entry entry;
        entry.context = context.id;
        entry.upstream = upstream;
        entry.loadSet = context.loadSet;
        entry.pattern = pattern;
        entry.settings = settings;
        entry.result = result;
        _entries.push_front(entry);
        if (_entries.size() > kResultCacheEntries) {
            _entries.pop_back();
        }
    }

private:
    struct Entry {
        U64 context = 0;
        ScenePayload upstream;
        SceneLoadSetPtr loadSet;
        std::string pattern;
        U64 settings = 0;
        RESULT result;
    };

    void removeContext(U64 id)
    {
        for (typename std::list<Entry>::iterator it = _entries.begin(); it != _entries.end(); ++it) {
            if (it->context == id) {
                _entries.erase(it);

                return;
            }
        }
    }

    std::mutex _mutex;
    // Most recently used first.
    std::list<Entry> _entries;
};
} // anonymous namespace

struct USDPrune::Caches {
    ResultCache<IsolateResult> isolate;
    ResultCache<InstancePrunePtr> instances;
};

USDPrune::USDPrune(NodePtr node)
    : NativeEffectBase(node)
    , _caches(new Caches)
{
}

USDPrune::~USDPrune()
{
}

U64
USDPrune::getPatternQueryCount() const
{
    return _matches.getQueryCount();
}

const NodeSpec*
USDPrune::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDPrune::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _primPattern.create(this, page, kUSDPruneParamPrimPattern, tr("Prim Pattern"),
                        tr("The prims to remove, or with Prune Unselected on, the prims to keep. Indices in angle brackets after "
                           "the path of a point instancer name single instances of it, separated by spaces: "
                           "/World/Trees<1 3 5-7>, or /World/Trees<*> for every instance. The path has to be written in "
                           "full, without wildcards. An index counts from 0 at the first frame of the project's frame "
                           "range, and names the same instance at every other frame."));
    _primPattern.getKnob()->setInstanceSelectorHint(true);

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Mode"));
    mode->setName(kUSDPruneParamMode);
    mode->setHintToolTip(tr("How the pruned prims are removed: the matches, or with Prune Unselected on, the highest prims "
                            "off every kept path. Single instances of a point instancer are removed from the instancer, "
                            "which stays."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("deactivate", tr("Deactivate").toStdString(),
                                       tr("Makes each match inactive: it and its descendants are no longer on the stage, for "
                                          "drawing, rendering or later patterns. A point instance is made inactive at every "
                                          "frame, and later nodes cannot show it.")
                                           .toStdString()));
        options.push_back(ChoiceOption("hide", tr("Hide").toStdString(),
                                       tr("Makes each match that can be drawn invisible, and so its descendants: they stay on "
                                          "the stage, and later nodes can still match and show them. A point instance is added "
                                          "to those its instancer hides already.")
                                           .toStdString()));
        mode->populateChoices(options);
    }
    mode->setDefaultValue((int)eModeDeactivate);
    mode->setAnimationEnabled(false);
    page->addKnob(mode);
    _mode = mode;

    const auto addBool = [this, &page](const QString& label,
                                       const char* name,
                                       bool defaultValue,
                                       const QString& toolTip) {
        KnobBoolPtr knob = createKnob<KnobBool>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    _pruneUnselected = addBool(tr("Prune Unselected"), kUSDPruneParamPruneUnselected, false,
                               tr("Keeps what Prim Pattern selects, with its ancestors and descendants, and prunes the rest "
                                  "of the scene by Mode, authoring only on the highest prims off every kept path; a pattern "
                                  "that matches nothing prunes all but what the Keep checkboxes keep. Selected point "
                                  "instances are kept with their instancer and its prototypes, and the instancer's other "
                                  "instances are pruned, those that appear at later frames included. In a viewer that leaves "
                                  "payloads unloaded, only loaded prims match, and an unloaded branch is kept only when a "
                                  "loaded prim matched and the pattern could match inside the branch; renders load "
                                  "everything and are exact."));
    _keepLights = addBool(tr("Keep Lights"), kUSDPruneParamKeepLights, true,
                          tr("With Prune Unselected on, also keeps every light and light filter, and their ancestors."));
    _keepCameras = addBool(tr("Keep Cameras"), kUSDPruneParamKeepCameras, true,
                           tr("With Prune Unselected on, also keeps every camera, and its ancestors."));
    _keepMaterials = addBool(tr("Keep Materials"), kUSDPruneParamKeepMaterials, true,
                             tr("With Prune Unselected on, also keeps every material with the shaders and node graphs "
                                "inside it, and its ancestors, so kept prims still resolve their bindings."));
    _keepRenderSettings = addBool(tr("Keep Render Settings"), kUSDPruneParamKeepRenderSettings, true,
                                  tr("With Prune Unselected on, also keeps every render settings, render product, render "
                                     "var and render pass prim, and its ancestors."));
    refreshKeepKnobs();
} // USDPrune::initializeKnobs

void
USDPrune::refreshKeepKnobs()
{
    KnobBoolPtr pruneUnselected = _pruneUnselected.lock();
    const bool enabled = pruneUnselected && pruneUnselected->getValue();
    const KnobBoolPtr keeps[] = { _keepLights.lock(), _keepCameras.lock(), _keepMaterials.lock(), _keepRenderSettings.lock() };

    for (const KnobBoolPtr& knob : keeps) {
        if (knob) {
            knob->setAllDimensionsEnabled(enabled);
        }
    }
}

void
USDPrune::onKnobsLoaded()
{
    refreshKeepKnobs();
}

bool
USDPrune::knobChanged(KnobI* k,
                      ValueChangedReasonEnum /*reason*/,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    KnobBoolPtr pruneUnselected = _pruneUnselected.lock();

    if (pruneUnselected && (k == pruneUnselected.get())) {
        refreshKeepKnobs();

        return true;
    }

    return false;
}

StatusEnum
USDPrune::renderScene(const SceneRenderActionArgs& args,
                      ScenePayload* outputScene,
                      std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    std::string pattern;
    std::string plainPattern;
    std::vector<InstanceSelector::Entry> instanceEntries;
    const auto readPattern = [&]() {
        pattern = _primPattern.getExpression();
        if (InstanceSelector::split(pattern, &plainPattern, &instanceEntries, errorMessage)) {
            return true;
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return false;
    };
    if (!readPattern()) {
        return eStatusFailed;
    }
    SceneLayerMemo::Key layerKey;
    if (!instanceEntries.empty()) {
        // Taken before the knobs the instances are read by, so that an edit landing during the reads
        // moves the key emitSceneLayer() takes past this one.
        if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage) || !readPattern()) {
            return eStatusFailed;
        }
    }
    const bool hasInstances = !instanceEntries.empty() && !upstream.isEmpty();
    KnobChoicePtr modeKnob = _mode.lock();
    const ModeEnum mode = (modeKnob && (modeKnob->getValue() == (int)eModeHide)) ? eModeHide : eModeDeactivate;
    const auto boolValue = [](const KnobBoolWPtr& weak) {
        KnobBoolPtr knob = weak.lock();

        return knob && knob->getValue();
    };
    const bool isolate = boolValue(_pruneUnselected);
    IsolateKeeps keeps;
    keeps.lights = boolValue(_keepLights);
    keeps.cameras = boolValue(_keepCameras);
    keeps.materials = boolValue(_keepMaterials);
    keeps.renderSettings = boolValue(_keepRenderSettings);

    const bool blank = PrimSelector::isBlank(pattern);
    const bool isolating = isolate && !blank && !upstream.isEmpty();
    const U64 isolateSettings = (U64)mode | (keeps.lights ? 2 : 0) | (keeps.cameras ? 4 : 0) | (keeps.materials ? 8 : 0) | (keeps.renderSettings ? 16 : 0);
    const std::function<bool()> abortedFunc = [this]() {
        return aborted();
    };
    SceneQueryPool::Lease lease;
    const auto borrowStage = [&]() {
        if (!lease.isValid()) {
            lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
        }
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);
        }

        return stage;
    };

    InstancePrunePtr instances;
    std::vector<std::string> warnings;
    if (hasInstances) {
        ContentHasher settings;
        settings.appendU64((U64)mode);
        settings.appendBool(isolate);
        settings.appendDouble(layerKey.firstFrame);
        settings.appendDouble(layerKey.lastFrame);
        settings.appendDouble(layerKey.framesPerSecond);
        const U64 instanceSettings = settings.finalize();
        if (!_caches->instances.find(upstream, args.context, pattern, instanceSettings, &instances)) {
            const PXR_NS::UsdStageRefPtr stage = borrowStage();
            if (!stage) {
                return eStatusFailed;
            }
            InstancePruneRequest request;
            request.entries = instanceEntries;
            request.mode = (mode == eModeHide) ? InstanceAuthoring::eRemovalHide : InstanceAuthoring::eRemovalDeactivate;
            request.isolate = isolate;
            SceneLayerEdit range;
            range.firstFrame = layerKey.firstFrame;
            range.lastFrame = layerKey.lastFrame;
            request.frames = SceneNodeAuthoring::getSampleFrames(range);
            request.framesPerSecond = layerKey.framesPerSecond;
            const std::shared_ptr<InstancePrune> read = std::make_shared<InstancePrune>();
            if (!readInstancePrune(stage, upstream, request, abortedFunc, read.get(), errorMessage)) {
                if (!errorMessage->empty()) {
                    setPersistentMessage(eMessageTypeError, *errorMessage);
                }

                return eStatusFailed;
            }
            instances = read;
            // What was read across a knob or project edit must not serve the new key.
            SceneLayerMemo::Key keyNow;
            if (getSceneLayerKey(SceneLayerReads(), &keyNow, 0) && (keyNow == layerKey)) {
                _caches->instances.store(upstream, args.context, pattern, instanceSettings, instances);
            }
        }
        if (args.context.reach) {
            args.context.reach->add(instances->loadReach);
        }
        warnings = instances->warnings;
    }

    IsolateResult pruned;
    std::vector<PXR_NS::SdfPath>& targets = pruned.targets;
    U64 isolateKey = isolateSettings;
    if (instances) {
        ContentHasher key;
        key.appendU64(isolateSettings);
        key.appendU64(instances->kept.size());
        for (const PXR_NS::SdfPath& path : instances->kept) {
            key.appendString(path.GetString());
        }
        for (const InstanceAuthoring::Removal& removal : instances->removals) {
            key.appendString(removal.instancer.GetString());
        }
        isolateKey = key.finalize();
    }
    bool remembered = false;
    if (isolating) {
        // What isolating prunes depends on every loaded prim, not only on where the pattern reaches.
        if (args.context.reach) {
            args.context.reach->add({ std::string("/") });
        }
        remembered = _caches->isolate.find(upstream, args.context, pattern, isolateKey, &pruned);
    }

    if (!remembered) {
        SceneNodeAuthoring::PatternFilter filter;
        if ((mode == eModeHide) && !isolate) {
            filter = [](const PXR_NS::UsdPrim& prim) {
                return prim.IsA<PXR_NS::UsdGeomImageable>();
            };
        }
        const U64 filterKey = isolate ? (U64)eModeDeactivate : (U64)mode;
        SceneNodeAuthoring::PatternMatches found;
        if (!SceneNodeAuthoring::matchPattern(&_matches, upstream, plainPattern, args.context, filterKey, filter, &lease, &found, errorMessage, isolate)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (!isolating) {
            if (found.paths.empty() && !isolate && !upstream.isEmpty() && !blank) {
                const bool prunesInstances = instances && !instances->removals.empty();
                if (!PrimSelector::isBlank(plainPattern)) {
                    const QString consequence = prunesInstances ? tr("only the instances are pruned") : tr("the scene is passed through unchanged");
                    warnings.insert(warnings.begin(), SceneNodeAuthoring::describeNoMatch(plainPattern, found, consequence.toStdString()));
                } else if (!prunesInstances) {
                    warnings.push_back(tr("The scene is passed through unchanged.").toStdString());
                }
                if (!prunesInstances) {
                    *outputScene = upstream;
                    setPersistentMessage(eMessageTypeWarning, joinLines(warnings));

                    return eStatusOK;
                }
            }
            targets = found.paths;
        } else {
            const PXR_NS::UsdStageRefPtr stage = borrowStage();
            if (!stage) {
                return eStatusFailed;
            }
            // A plain path below an unloaded payload is found without its prim; the viewer never
            // looks into the payload, so it is no loaded match.
            std::vector<PXR_NS::SdfPath> matches;
            for (const PXR_NS::SdfPath& path : found.paths) {
                if (stage->GetPrimAtPath(path)) {
                    matches.push_back(path);
                }
            }
            if (instances) {
                for (const InstanceAuthoring::Removal& removal : instances->removals) {
                    const bool whole = std::any_of(matches.begin(), matches.end(), [&removal](const PXR_NS::SdfPath& match) {
                        return removal.instancer.HasPrefix(match);
                    });
                    if (whole) {
                        pruned.wholeInstancers.push_back(removal.instancer);
                    }
                }
                for (const PXR_NS::SdfPath& path : instances->kept) {
                    if (stage->GetPrimAtPath(path)) {
                        matches.push_back(path);
                    }
                }
            }
            // With no loaded match the pattern keeps nothing, and every unloaded branch is pruned
            // with the rest.
            std::vector<PXR_NS::SdfPath> reachPaths;
            if (!matches.empty()) {
                PrimSelector::Reach reach;
                if (!PrimSelector::getReach(plainPattern, &reach, errorMessage)) {
                    setPersistentMessage(eMessageTypeError, *errorMessage);

                    return eStatusFailed;
                }
                for (const std::string& prefix : reach.prefixes) {
                    reachPaths.push_back(PXR_NS::SdfPath(prefix));
                }
                for (const InstanceSelector::Entry& entry : instanceEntries) {
                    reachPaths.push_back(PXR_NS::SdfPath(entry.path));
                }
                if (instances) {
                    reachPaths.insert(reachPaths.end(), instances->kept.begin(), instances->kept.end());
                }
            }
            if (!findIsolateRoots(stage, matches, reachPaths, !args.context.includesEverything(), keeps, mode == eModeHide, abortedFunc, &targets)) {
                return eStatusFailed;
            }
            _caches->isolate.store(upstream, args.context, pattern, isolateKey, pruned);
        }
    }
    lease.release();
    const auto showWarnings = [this, &warnings]() {
        if (warnings.empty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, joinLines(warnings));
        }
    };
    if (instances && !pruned.wholeInstancers.empty()) {
        const std::vector<PXR_NS::SdfPath>& whole = pruned.wholeInstancers;
        const std::shared_ptr<InstancePrune> partial = std::make_shared<InstancePrune>(*instances);
        partial->removals.erase(std::remove_if(partial->removals.begin(), partial->removals.end(),
                                               [&whole](const InstanceAuthoring::Removal& removal) {
                                                   return std::find(whole.begin(), whole.end(), removal.instancer) != whole.end();
                                               }),
                                partial->removals.end());
        instances = partial;
    }
    const bool prunesInstances = instances && !instances->removals.empty();
    if (targets.empty() && !prunesInstances) {
        *outputScene = upstream;
        showWarnings();

        return eStatusOK;
    }

    SceneLayerMemo::AuthorFunc author = [this, targets, mode, instances](const SceneLayerEdit& edit,
                                                                         std::string* error) {
        PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!stage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        for (const PXR_NS::SdfPath& path : targets) {
            PXR_NS::UsdPrim prim = stage->OverridePrim(path);
            bool ok = bool(prim);
            if (ok) {
                if (mode == eModeDeactivate) {
                    ok = prim.SetActive(false);
                } else {
                    const PXR_NS::UsdAttribute visibility = prim.CreateAttribute(PXR_NS::UsdGeomTokens->visibility, PXR_NS::SdfValueTypeNames->Token, false);
                    ok = visibility && visibility.Set(PXR_NS::UsdGeomTokens->invisible);
                }
            }
            if (!ok) {
                *error = tr("USD could not author over %1.").arg(QString::fromStdString(path.GetString())).toStdString();

                return false;
            }
        }

        return !instances || InstanceAuthoring::authorRemovals(edit, instances->removals, error);
    };

    // Of the input, the layer reads only the prims it authors on, the instances it removes and the
    // metadata: an edit upstream that keeps them re-stacks the layer without authoring it again.
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(targets.size());
    for (const PXR_NS::SdfPath& path : targets) {
        facts.appendString(path.GetString());
    }
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    if (prunesInstances) {
        facts.appendU64(instances->removals.size());
        for (const InstanceAuthoring::Removal& removal : instances->removals) {
            facts.appendU64(removal.digest);
        }
    }
    reads.factsDigest = facts.finalize();
    if (instances) {
        reads.valuesRead = true;
        reads.valuesReadUnder = layerKey;
    }
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    showWarnings();

    return eStatusOK;
} // USDPrune::renderScene

NATRON_NAMESPACE_EXIT
