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

#include "Engine/Nodes/Scene/SceneDrawStates.h"

#include <algorithm>
#include <list>
#include <set>

#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {
using StateMap = std::map<std::string, SceneDrawStates::Stored, SceneDrawStates::PathLess>;
using PolicyMap = SceneDrawStates::PolicyStates;

enum FrameKindEnum {
    eFrameDrawn,
    eFramePassThrough,
    eFrameBlocked
};

const int kNoRequest = -1;

struct Frame {
    std::string path;
    FrameKindEnum kind;
    // A Geometry (Load Payloads) above wants what is drawn here. Only a drawn frame is covered by a load with
    // descendants; a Pass Through row has left that load, so what its rows draw must be asked for anew.
    bool loading;
    // The row in this walk whose load covers this frame, or kNoRequest if that row is above the root.
    int request;
};

bool
coveredByLoad(const Frame& frame)
{
    return frame.loading && (frame.kind == eFrameDrawn);
}

bool
isBelow(const std::string& path,
        const std::string& ancestor)
{
    if (ancestor == "/") {
        return path.size() > 1;
    }

    return (path.size() > ancestor.size()) && (path[ancestor.size()] == '/') && (path.compare(0, ancestor.size(), ancestor) == 0);
}

std::string
parentOf(const std::string& path)
{
    if (path == "/") {
        return std::string();
    }
    const std::size_t slash = path.rfind('/');

    return (slash == 0) ? std::string("/") : path.substr(0, slash);
}

std::vector<std::string>
ancestorsOf(const std::string& path)
{
    std::vector<std::string> ancestors;
    if (path == "/") {
        return ancestors;
    }
    ancestors.push_back("/");
    for (std::size_t slash = path.find('/', 1); slash != std::string::npos; slash = path.find('/', slash + 1)) {
        ancestors.push_back(path.substr(0, slash));
    }

    return ancestors;
}

// Sorts after everything below `path` and before its next sibling: PathLess ranks '/' under every
// other character.
std::string
pastSubtree(const std::string& path)
{
    return path + '\x01';
}

std::string
childTowards(const std::string& ancestor,
             const std::string& path)
{
    const std::size_t start = (ancestor == "/") ? 1 : (ancestor.size() + 1);
    const std::size_t slash = path.find('/', start);

    return (slash == std::string::npos) ? path : path.substr(0, slash);
}

bool
stops(SceneDrawStateEnum state)
{
    return (state == eSceneDrawStateBBox) || (state == eSceneDrawStateHidden);
}

bool
lookUp(const StateMap& states,
       const PolicyMap& policy,
       const std::string& path,
       SceneDrawStateEnum* state)
{
    const StateMap::const_iterator set = states.find(path);
    if (set != states.end()) {
        *state = set->second.state;

        return true;
    }
    const PolicyMap::const_iterator policed = policy.find(path);
    if (policed != policy.end()) {
        *state = policed->second.state;

        return true;
    }

    return false;
}

// The frame a row's children live in, or for an unset row (`found` false) the frame it passes on.
Frame
descend(const Frame& parent,
        const std::string& path,
        bool found,
        SceneDrawStateEnum state)
{
    if (parent.kind == eFrameBlocked) {
        return parent;
    }
    Frame frame { path, parent.kind, parent.loading, parent.request };
    if (!found) {
        if (parent.kind == eFramePassThrough) {
            frame.kind = eFrameBlocked;
        }

        return frame;
    }
    switch (state) {
    case eSceneDrawStateBBox:
    case eSceneDrawStateHidden:
        frame.kind = eFrameBlocked;
        break;
    case eSceneDrawStatePassThrough:
        frame.kind = eFramePassThrough;
        break;
    case eSceneDrawStateFull:
    case eSceneDrawStateFullForced:
        frame.kind = eFrameDrawn;
        break;
    case eSceneDrawStateLoadAll:
    case eSceneDrawStateLoadAllForced:
        frame.kind = eFrameDrawn;
        frame.loading = true;
        break;
    }

    return frame;
}

void
appendRule(SceneDrawDelta* delta,
           const SceneDrawStates::Effect& effect)
{
    switch (effect.rule) {
    case SceneDrawStates::eRuleNone:
        delta->cleared.push_back(effect.path);
        break;
    case SceneDrawStates::eRuleDrawn:
        delta->drawn.push_back(effect.path);
        break;
    case SceneDrawStates::eRulePassThrough:
        delta->passThrough.push_back(effect.path);
        break;
    case SceneDrawStates::eRuleBoxed:
        delta->boxed.push_back(effect.path);
        break;
    case SceneDrawStates::eRuleHidden:
        delta->hidden.push_back(effect.path);
        break;
    }
}

void
appendLoad(SceneDrawDelta* delta,
           const SceneDrawStates::Effect& effect)
{
    if (effect.load != SceneDrawStates::eLoadNone) {
        delta->loads.push_back(SceneDrawLoadRequest { effect.path, effect.load == SceneDrawStates::eLoadWithDescendants, effect.excluded });
    }
}
} // anon namespace

const char*
sceneDrawStateName(SceneDrawStateEnum state)
{
    switch (state) {
    case eSceneDrawStateBBox:
        return "bbox";
    case eSceneDrawStatePassThrough:
        return "passThrough";
    case eSceneDrawStateFull:
        return "geometry";
    case eSceneDrawStateLoadAll:
        return "geometryLoad";
    case eSceneDrawStateHidden:
        return "hide";
    case eSceneDrawStateFullForced:
        return "geometryForced";
    case eSceneDrawStateLoadAllForced:
        return "geometryLoadForced";
    }

    return "";
}

const std::vector<SceneDrawStateEnum>&
sceneDrawStateList()
{
    static const std::vector<SceneDrawStateEnum> states { eSceneDrawStateBBox, eSceneDrawStatePassThrough, eSceneDrawStateFull, eSceneDrawStateLoadAll,
                                                          eSceneDrawStateHidden, eSceneDrawStateFullForced, eSceneDrawStateLoadAllForced };

    return states;
}

bool
sceneDrawStateIsGeometry(SceneDrawStateEnum state)
{
    const SceneDrawStateEnum unforced = sceneDrawStateUnforced(state);

    return (unforced == eSceneDrawStateFull) || (unforced == eSceneDrawStateLoadAll);
}

bool
sceneDrawStateLoadsPayloads(SceneDrawStateEnum state)
{
    return sceneDrawStateUnforced(state) == eSceneDrawStateLoadAll;
}

bool
sceneDrawStateIsForced(SceneDrawStateEnum state)
{
    return (state == eSceneDrawStateFullForced) || (state == eSceneDrawStateLoadAllForced);
}

SceneDrawStateEnum
sceneDrawStateUnforced(SceneDrawStateEnum state)
{
    switch (state) {
    case eSceneDrawStateFullForced:
        return eSceneDrawStateFull;
    case eSceneDrawStateLoadAllForced:
        return eSceneDrawStateLoadAll;
    default:
        return state;
    }
}

bool
sceneDrawStateFromName(const std::string& name,
                       SceneDrawStateEnum* state)
{
    for (SceneDrawStateEnum candidate : sceneDrawStateList()) {
        if (name == sceneDrawStateName(candidate)) {
            *state = candidate;

            return true;
        }
    }

    return false;
}

// Keeps a subtree contiguous, right after its root: in plain byte order "/a.b" or "/a-b" would land
// between "/a" and "/a/b". Walking a subtree then costs its own size and no more.
bool
SceneDrawStates::PathLess::operator()(const std::string& a,
                                      const std::string& b) const
{
    const std::size_t common = (std::min)(a.size(), b.size());
    for (std::size_t i = 0; i < common; ++i) {
        const unsigned char ca = (a[i] == '/') ? 0 : static_cast<unsigned char>(a[i]);
        const unsigned char cb = (b[i] == '/') ? 0 : static_cast<unsigned char>(b[i]);
        if (ca != cb) {
            return ca < cb;
        }
    }

    return a.size() < b.size();
}

SceneDrawStates::Effects
SceneDrawStates::effectsUnder(const std::string& root,
                              std::size_t* visited) const
{
    Effects effects;
    Frame base { std::string(), eFrameDrawn, false, kNoRequest };
    for (const std::string& ancestor : ancestorsOf(root)) {
        SceneDrawStateEnum state = eSceneDrawStateFull;
        const bool found = lookUp(_states, _policy, ancestor, &state);
        base = descend(base, ancestor, found, state);
    }
    if (base.kind == eFrameBlocked) {
        return effects;
    }
    base.path = parentOf(root);
    {
        SceneDrawStateEnum state = eSceneDrawStateFull;
        const bool found = lookUp(_states, _policy, root, &state);
        effects.rootCovered = coveredByLoad(base) && coveredByLoad(descend(base, root, found, state));
    }

    StateMap::const_iterator set = _states.lower_bound(root);
    PolicyMap::const_iterator policed = _policy.lower_bound(root);
    const PathLess less;
    std::vector<Frame> stack(1, base);
    for (;;) {
        const bool hasSet = (set != _states.end()) && ((set->first == root) || isBelow(set->first, root));
        const bool hasPolicy = (policed != _policy.end()) && ((policed->first == root) || isBelow(policed->first, root));
        if (!hasSet && !hasPolicy) {
            break;
        }
        const bool takeSet = hasSet && (!hasPolicy || !less(policed->first, set->first));
        const std::string path = takeSet ? set->first : policed->first;
        const SceneDrawStateEnum state = takeSet ? set->second.state : policed->second.state;
        const bool direct = takeSet && set->second.direct;
        ++*visited;

        while ((stack.size() > 1) && !isBelow(path, stack.back().path)) {
            stack.pop_back();
        }
        const Frame parent = stack.back();
        std::string skip;
        if ((parent.kind == eFramePassThrough) && (parentOf(path) != parent.path)) {
            // An unset child of a Pass Through row is a box, which stops this row and its neighbours.
            skip = pastSubtree(childTowards(parent.path, path));
        } else {
            const bool covered = coveredByLoad(parent);
            Effect effect { path, eRuleNone, eLoadNone, std::vector<std::string>() };
            switch (state) {
            case eSceneDrawStateBBox:
                // A box is what a Pass Through row's child is already.
                effect.rule = (parent.kind == eFramePassThrough) ? eRuleNone : eRuleBoxed;
                break;
            case eSceneDrawStateHidden:
                effect.rule = eRuleHidden;
                break;
            case eSceneDrawStatePassThrough:
                effect.rule = eRulePassThrough;
                effect.load = (direct || parent.loading) ? eLoadOwn : eLoadNone;
                break;
            case eSceneDrawStateFull:
            case eSceneDrawStateFullForced:
                effect.rule = (parent.kind == eFrameDrawn) ? eRuleNone : eRuleDrawn;
                effect.load = (parent.loading && !covered) ? eLoadWithDescendants : eLoadNone;
                break;
            case eSceneDrawStateLoadAll:
            case eSceneDrawStateLoadAllForced:
                effect.rule = (parent.kind == eFrameDrawn) ? eRuleNone : eRuleDrawn;
                effect.load = covered ? eLoadNone : eLoadWithDescendants;
                break;
            }
            if (covered && (stops(state) || (state == eSceneDrawStatePassThrough))) {
                std::vector<std::string>& excluded = (parent.request == kNoRequest) ? effects.excludedBelowRoot : effects.rows[parent.request].excluded;
                excluded.push_back(path);
            }
            if ((effect.rule != eRuleNone) || (effect.load != eLoadNone)) {
                effects.rows.push_back(effect);
            }
            if (stops(state)) {
                skip = pastSubtree(path);
            } else {
                Frame frame = descend(parent, path, true, state);
                if (effect.load == eLoadWithDescendants) {
                    frame.request = static_cast<int>(effects.rows.size()) - 1;
                }
                stack.push_back(frame);
            }
        }

        if (skip.empty()) {
            if (takeSet) {
                ++set;
            }
            if (hasPolicy && (!takeSet || (policed->first == path))) {
                ++policed;
            }
        } else if (path == "/") {
            break;
        } else {
            set = _states.lower_bound(skip);
            policed = _policy.lower_bound(skip);
        }
    }

    return effects;
}

SceneDrawDelta
SceneDrawStates::applyEdit(const std::string& root,
                           const std::vector<std::string>& retryLoads,
                           const Effects& before,
                           std::size_t visited) const
{
    SceneDrawDelta delta;
    delta.visited = visited;
    delta.roots.push_back(root);
    const std::set<std::string> retried(retryLoads.begin(), retryLoads.end());
    const Effects afterEffects = effectsUnder(root, &delta.visited);
    const std::vector<Effect>& was = before.rows;
    const std::vector<Effect>& after = afterEffects.rows;
    // The load above the root will not come back for what it had left out, so this edit asks for it.
    if (afterEffects.rootCovered && (!before.rootCovered || (before.excludedBelowRoot != afterEffects.excludedBelowRoot))) {
        delta.loads.push_back(SceneDrawLoadRequest { root, true, afterEffects.excludedBelowRoot });
    }
    const PathLess less;
    std::size_t b = 0;
    std::size_t a = 0;
    // The retried load with descendants whose subtree the walk is in, if any; rows come in path order.
    std::string retryBelow;
    const auto noteRetry = [&retried, &retryBelow](const Effect& effect) {
        if ((effect.load == eLoadWithDescendants) && (retried.count(effect.path) != 0) && (retryBelow.empty() || !isBelow(effect.path, retryBelow))) {
            retryBelow = effect.path;
        }
    };
    while ((b < was.size()) || (a < after.size())) {
        if ((a == after.size()) || ((b < was.size()) && less(was[b].path, after[a].path))) {
            if (was[b].rule != eRuleNone) {
                delta.cleared.push_back(was[b].path);
            }
            ++b;
        } else if ((b == was.size()) || less(after[a].path, was[b].path)) {
            if (after[a].rule != eRuleNone) {
                appendRule(&delta, after[a]);
            }
            appendLoad(&delta, after[a]);
            noteRetry(after[a]);
            ++a;
        } else {
            if (was[b].rule != after[a].rule) {
                appendRule(&delta, after[a]);
            }
            // Setting the row again asks again: an earlier load of it may have been cancelled. A load
            // with descendants asks for its whole subtree, and what it excludes it no longer covers.
            const bool again = (retried.count(after[a].path) != 0) || (!retryBelow.empty() && isBelow(after[a].path, retryBelow));
            if ((was[b].load != after[a].load) || (was[b].excluded != after[a].excluded) || again) {
                appendLoad(&delta, after[a]);
            }
            noteRetry(after[a]);
            ++b;
            ++a;
        }
    }

    return delta;
}

std::string
SceneDrawStates::rootOf(const SceneDrawRowEdit& edit,
                        bool switchAncestors) const
{
    if ((edit.kind != SceneDrawRowEdit::eKindSet) || !switchAncestors) {
        return edit.path;
    }
    // Setting the row switches the ancestors that block it to Pass Through: the topmost one is the root.
    Frame frame { std::string(), eFrameDrawn, false, kNoRequest };
    for (const std::string& ancestor : ancestorsOf(edit.path)) {
        SceneDrawStateEnum ancestorState = eSceneDrawStateFull;
        const bool found = lookUp(_states, _policy, ancestor, &ancestorState);
        if (found ? stops(ancestorState) : (frame.kind == eFramePassThrough)) {
            return ancestor;
        }
        frame = descend(frame, ancestor, found, ancestorState);
    }

    return edit.path;
}

void
SceneDrawStates::applyRowEdit(const SceneDrawRowEdit& edit,
                              bool switchAncestors)
{
    switch (edit.kind) {
    case SceneDrawRowEdit::eKindSet: {
        if (switchAncestors) {
            Frame frame { std::string(), eFrameDrawn, false, kNoRequest };
            for (const std::string& ancestor : ancestorsOf(edit.path)) {
                SceneDrawStateEnum ancestorState = eSceneDrawStateFull;
                const bool found = lookUp(_states, _policy, ancestor, &ancestorState);
                if (found ? stops(ancestorState) : (frame.kind == eFramePassThrough)) {
                    putState(ancestor, Stored { eSceneDrawStatePassThrough, false });
                    ancestorState = eSceneDrawStatePassThrough;
                    frame = descend(frame, ancestor, true, ancestorState);
                } else {
                    frame = descend(frame, ancestor, found, ancestorState);
                }
            }
        }
        putState(edit.path, Stored { edit.state, true });
        break;
    }
    case SceneDrawRowEdit::eKindClear:
        eraseState(edit.path);
        break;
    case SceneDrawRowEdit::eKindClearBelow: {
        const StateMap::iterator first = _states.upper_bound(edit.path);
        StateMap::iterator last = first;
        while ((last != _states.end()) && isBelow(last->first, edit.path)) {
            if (sceneDrawStateIsForced(last->second.state)) {
                --_forcedSet;
            }
            ++last;
        }
        _states.erase(first, last);
        break;
    }
    }
}

SceneDrawDelta
SceneDrawStates::editRows(const std::vector<SceneDrawRowEdit>& edits)
{
    // States change only inside each edit's root, so an edit's root as the states stand before the
    // first is the same as, or holds, its root once the edits before it are made.
    std::set<std::string, PathLess> stopping;
    for (const SceneDrawRowEdit& edit : edits) {
        if ((edit.kind == SceneDrawRowEdit::eKindSet) && stops(edit.state)) {
            stopping.insert(edit.path);
        }
    }
    std::vector<char> switches;
    switches.reserve(edits.size());
    for (const SceneDrawRowEdit& edit : edits) {
        bool switchAncestors = true;
        if ((edit.kind == SceneDrawRowEdit::eKindSet) && stops(edit.state) && !stopping.empty()) {
            for (const std::string& ancestor : ancestorsOf(edit.path)) {
                if (stopping.count(ancestor) != 0) {
                    switchAncestors = false;
                    break;
                }
            }
        }
        switches.push_back(switchAncestors);
    }
    std::vector<std::string> roots;
    roots.reserve(edits.size());
    for (std::size_t i = 0; i < edits.size(); ++i) {
        roots.push_back(rootOf(edits[i], switches[i] != 0));
    }
    std::vector<std::string> retryLoads;
    for (const SceneDrawRowEdit& edit : edits) {
        if (edit.kind == SceneDrawRowEdit::eKindSet) {
            retryLoads.push_back(edit.path);
        }
    }

    return editUnder(roots, retryLoads, [this, &edits, &switches]() {
        for (std::size_t i = 0; i < edits.size(); ++i) {
            applyRowEdit(edits[i], switches[i] != 0);
        }
    });
}

SceneDrawDelta
SceneDrawStates::editUnder(std::vector<std::string> roots,
                           const std::vector<std::string>& retryLoads,
                           const std::function<void()>& change)
{
    const PathLess less;
    std::sort(roots.begin(), roots.end(), less);
    std::vector<std::string> covering;
    for (const std::string& root : roots) {
        if (covering.empty() || ((root != covering.back()) && !isBelow(root, covering.back()))) {
            covering.push_back(root);
        }
    }
    std::size_t visited = 0;
    std::vector<Effects> before;
    before.reserve(covering.size());
    for (const std::string& root : covering) {
        before.push_back(effectsUnder(root, &visited));
    }
    change();
    SceneDrawDelta delta;
    for (std::size_t i = 0; i < covering.size(); ++i) {
        SceneDrawDelta part = applyEdit(covering[i], retryLoads, before[i], 0);
        delta.drawn.insert(delta.drawn.end(), part.drawn.begin(), part.drawn.end());
        delta.passThrough.insert(delta.passThrough.end(), part.passThrough.begin(), part.passThrough.end());
        delta.boxed.insert(delta.boxed.end(), part.boxed.begin(), part.boxed.end());
        delta.hidden.insert(delta.hidden.end(), part.hidden.begin(), part.hidden.end());
        delta.cleared.insert(delta.cleared.end(), part.cleared.begin(), part.cleared.end());
        delta.loads.insert(delta.loads.end(), part.loads.begin(), part.loads.end());
        delta.roots.push_back(covering[i]);
        visited += part.visited;
    }
    delta.visited = visited;

    return delta;
}

SceneDrawDelta
SceneDrawStates::setState(const std::string& path,
                          SceneDrawStateEnum state)
{
    return editRows(std::vector<SceneDrawRowEdit>(1, SceneDrawRowEdit { SceneDrawRowEdit::eKindSet, path, state }));
}

SceneDrawDelta
SceneDrawStates::clearState(const std::string& path)
{
    return editRows(std::vector<SceneDrawRowEdit>(1, SceneDrawRowEdit { SceneDrawRowEdit::eKindClear, path, eSceneDrawStateFull }));
}

SceneDrawDelta
SceneDrawStates::clearStatesBelow(const std::string& path)
{
    return editRows(std::vector<SceneDrawRowEdit>(1, SceneDrawRowEdit { SceneDrawRowEdit::eKindClearBelow, path, eSceneDrawStateFull }));
}

SceneDrawDelta
SceneDrawStates::clearAllStates()
{
    std::size_t visited = 0;
    const Effects before = effectsUnder("/", &visited);
    _states.clear();
    _forcedSet = 0;

    return applyEdit("/", std::vector<std::string>(), before, visited);
}

SceneDrawDelta
SceneDrawStates::setPolicyState(const std::string& path,
                                SceneDrawStateEnum state)
{
    std::size_t visited = 0;
    const Effects before = effectsUnder(path, &visited);
    PolicyMap::iterator found = _policy.find(path);
    if (found == _policy.end()) {
        found = _policy.emplace(path, Policy { state, std::string() }).first;
    } else {
        if (sceneDrawStateIsForced(found->second.state)) {
            --_forcedPolicy;
        }
        found->second = Policy { state, std::string() };
    }
    if (sceneDrawStateIsForced(state)) {
        ++_forcedPolicy;
    }

    return applyEdit(path, std::vector<std::string>(), before, visited);
}

SceneDrawDelta
SceneDrawStates::clearPolicyState(const std::string& path)
{
    std::size_t visited = 0;
    const Effects before = effectsUnder(path, &visited);
    const PolicyMap::iterator found = _policy.find(path);
    if (found != _policy.end()) {
        if (sceneDrawStateIsForced(found->second.state)) {
            --_forcedPolicy;
        }
        _policy.erase(found);
    }

    return applyEdit(path, std::vector<std::string>(), before, visited);
}

SceneDrawDelta
SceneDrawStates::replacePolicyStates(const PolicyStates& policy)
{
    // Both maps are in path order: one walk finds every path whose policy changed.
    std::vector<std::string> changed;
    const PathLess less;
    PolicyStates::const_iterator was = _policy.begin();
    PolicyStates::const_iterator now = policy.begin();
    while ((was != _policy.end()) || (now != policy.end())) {
        if ((now == policy.end()) || ((was != _policy.end()) && less(was->first, now->first))) {
            changed.push_back(was->first);
            ++was;
        } else if ((was == _policy.end()) || less(now->first, was->first)) {
            changed.push_back(now->first);
            ++now;
        } else {
            // The origin alone changing still changes what the row shows of where its state comes from.
            if (was->second != now->second) {
                changed.push_back(now->first);
            }
            ++was;
            ++now;
        }
    }
    if (changed.empty()) {
        _policy = policy;

        return SceneDrawDelta();
    }

    return editUnder(changed, std::vector<std::string>(), [this, &policy]() {
        _policy = policy;
        _forcedPolicy = 0;
        for (const PolicyMap::value_type& row : _policy) {
            if (sceneDrawStateIsForced(row.second.state)) {
                ++_forcedPolicy;
            }
        }
    });
}

bool
SceneDrawStates::getPolicyState(const std::string& path,
                                Policy* policy) const
{
    const PolicyStates::const_iterator it = _policy.find(path);
    if (it == _policy.end()) {
        return false;
    }
    *policy = it->second;

    return true;
}

void
sceneAddDrawRuleMatch(const std::string& path,
                      SceneDrawStateEnum state,
                      const std::string& origin,
                      SceneDrawStates::PolicyStates* policy)
{
    if (sceneDrawStateIsGeometry(state)) {
        // Whether the row above is a Pass Through row, whose unset children are boxes.
        bool passingThrough = false;
        for (const std::string& ancestor : ancestorsOf(path)) {
            const SceneDrawStates::PolicyStates::iterator found = policy->find(ancestor);
            const bool isSet = (found != policy->end());
            if (isSet ? stops(found->second.state) : passingThrough) {
                (*policy)[ancestor] = SceneDrawStates::Policy { eSceneDrawStatePassThrough, origin };
                passingThrough = true;
            } else if (isSet) {
                passingThrough = (found->second.state == eSceneDrawStatePassThrough);
            }
        }
    }
    (*policy)[path] = SceneDrawStates::Policy { state, origin };
}

bool
SceneDrawStates::getSetState(const std::string& path,
                             SceneDrawStateEnum* state) const
{
    const StateMap::const_iterator it = _states.find(path);
    if (it == _states.end()) {
        return false;
    }
    *state = it->second.state;

    return true;
}

SceneDrawResolved
SceneDrawStates::resolve(const std::string& path) const
{
    SceneDrawResolved resolved { eSceneDrawStateFull, eSceneDrawOriginDefault, false };
    Frame frame { std::string(), eFrameDrawn, false, kNoRequest };
    std::vector<std::string> levels = ancestorsOf(path);
    levels.push_back(path);
    for (const std::string& level : levels) {
        if (frame.kind == eFrameBlocked) {
            resolved.origin = eSceneDrawOriginInherited;
            resolved.blocked = true;

            return resolved;
        }
        const StateMap::const_iterator set = _states.find(level);
        const PolicyMap::const_iterator policed = _policy.find(level);
        const bool found = (set != _states.end()) || (policed != _policy.end());
        if (found) {
            resolved.state = (set != _states.end()) ? set->second.state : policed->second.state;
            resolved.origin = (set != _states.end()) ? eSceneDrawOriginViewer : eSceneDrawOriginGraphPolicy;
        } else if (frame.kind == eFramePassThrough) {
            resolved.state = eSceneDrawStateBBox;
            resolved.origin = eSceneDrawOriginInherited;
        } else if (resolved.origin != eSceneDrawOriginDefault) {
            resolved.origin = eSceneDrawOriginInherited;
        }
        frame = descend(frame, level, found, resolved.state);
    }

    return resolved;
}

SceneDrawStates::ForcedRows
SceneDrawStates::forcedRows() const
{
    ForcedRows forced;
    const PathLess less;
    // The rows above the current one, each with whether it is forced.
    std::vector<std::pair<std::string, bool>> above;
    StateMap::const_iterator set = _states.begin();
    PolicyMap::const_iterator policed = _policy.begin();
    while ((set != _states.end()) || (policed != _policy.end())) {
        const bool takeSet = (set != _states.end()) && ((policed == _policy.end()) || !less(policed->first, set->first));
        const std::string& path = takeSet ? set->first : policed->first;
        const bool isForced = sceneDrawStateIsForced(takeSet ? set->second.state : policed->second.state);
        while (!above.empty() && !isBelow(path, above.back().first)) {
            above.pop_back();
        }
        const bool parentForced = !above.empty() && above.back().second;
        if (isForced != parentForced) {
            forced[path] = isForced;
        }
        above.push_back(std::make_pair(path, isForced));
        if (takeSet) {
            if ((policed != _policy.end()) && (policed->first == path)) {
                ++policed;
            }
            ++set;
        } else {
            ++policed;
        }
    }

    return forced;
}

std::size_t
SceneDrawStates::storedCount() const
{
    return _states.size();
}

std::size_t
SceneDrawStates::forcedCount() const
{
    return _forcedSet + _forcedPolicy;
}

void
SceneDrawStates::putState(const std::string& path,
                          const Stored& stored)
{
    StateMap::iterator found = _states.find(path);
    if (found == _states.end()) {
        found = _states.emplace(path, stored).first;
    } else {
        if (sceneDrawStateIsForced(found->second.state)) {
            --_forcedSet;
        }
        found->second = stored;
    }
    if (sceneDrawStateIsForced(stored.state)) {
        ++_forcedSet;
    }
}

void
SceneDrawStates::eraseState(const std::string& path)
{
    const StateMap::iterator found = _states.find(path);
    if (found == _states.end()) {
        return;
    }
    if (sceneDrawStateIsForced(found->second.state)) {
        --_forcedSet;
    }
    _states.erase(found);
}

std::vector<SceneDrawLoadRequest>
SceneDrawStates::wantedLoads() const
{
    return wantedLoadsUnder("/");
}

std::vector<SceneDrawLoadRequest>
SceneDrawStates::wantedLoadsUnder(const std::string& root) const
{
    std::size_t visited = 0;
    const Effects effects = effectsUnder(root, &visited);
    std::vector<SceneDrawLoadRequest> loads;

    for (const Effect& effect : effects.rows) {
        if (effect.load != eLoadNone) {
            loads.push_back(SceneDrawLoadRequest { effect.path, effect.load == eLoadWithDescendants, effect.excluded });
        }
    }

    return loads;
}

std::vector<std::pair<std::string, SceneDrawStates::Stored>>
SceneDrawStates::getSetStates() const
{
    return std::vector<std::pair<std::string, Stored>>(_states.begin(), _states.end());
}

SceneDrawDelta
SceneDrawStates::replaceSetStates(const std::vector<std::pair<std::string, Stored>>& states)
{
    std::size_t visited = 0;
    const Effects before = effectsUnder("/", &visited);
    _states = StateMap(states.begin(), states.end());
    _forcedSet = 0;
    for (const StateMap::value_type& row : _states) {
        if (sceneDrawStateIsForced(row.second.state)) {
            ++_forcedSet;
        }
    }

    return applyEdit("/", std::vector<std::string>(), before, visited);
}

SceneDrawDelta
SceneDrawStates::mergeSetStates(const std::vector<std::pair<std::string, Stored>>& states)
{
    std::vector<std::string> roots;
    roots.reserve(states.size());
    for (const std::pair<std::string, Stored>& state : states) {
        roots.push_back(state.first);
    }

    return editUnder(roots, std::vector<std::string>(), [this, &states]() {
        for (const std::pair<std::string, Stored>& state : states) {
            putState(state.first, state.second);
        }
    });
}

SceneDrawDelta
SceneDrawStates::clearSetStates(const std::vector<std::string>& paths)
{
    return editUnder(paths, std::vector<std::string>(), [this, &paths]() {
        for (const std::string& path : paths) {
            eraseState(path);
        }
    });
}

const char*
sceneLoadRuleName(SceneLoadRuleEnum rule)
{
    switch (rule) {
    case eSceneLoadRuleAll:
        return "all";
    case eSceneLoadRuleOnly:
        return "only";
    case eSceneLoadRuleNone:
        return "none";
    }

    return "";
}

bool
sceneLoadRuleFromName(const std::string& name,
                      SceneLoadRuleEnum* rule)
{
    for (SceneLoadRuleEnum candidate : { eSceneLoadRuleAll, eSceneLoadRuleOnly, eSceneLoadRuleNone }) {
        if (name == sceneLoadRuleName(candidate)) {
            *rule = candidate;

            return true;
        }
    }

    return false;
}

std::vector<SceneDrawLoadRequest>
sceneLoadRequestsFor(const SceneLoadRules& rules)
{
    std::vector<SceneDrawLoadRequest> requests;
    // The rules above the current one, each with its request's index, or kNoRequest for none.
    std::vector<std::pair<std::string, int>> above;

    for (const std::pair<const std::string, SceneLoadRuleEnum>& rule : rules) {
        while (!above.empty() && !isBelow(rule.first, above.back().first)) {
            above.pop_back();
        }
        if (!above.empty() && (above.back().second != kNoRequest)) {
            requests[above.back().second].excluded.push_back(rule.first);
        }
        int request = kNoRequest;
        if (rule.second == eSceneLoadRuleAll) {
            request = int(requests.size());
            requests.push_back(SceneDrawLoadRequest { rule.first, true, std::vector<std::string>() });
        } else if (rule.second == eSceneLoadRuleOnly) {
            requests.push_back(SceneDrawLoadRequest { rule.first, false, std::vector<std::string>() });
        }
        above.push_back(std::make_pair(rule.first, request));
    }

    return requests;
}

namespace {
bool
isAbsolutePath(const std::string& path)
{
    if (path == "/") {
        return true;
    }

    return (path.size() > 1) && (path[0] == '/') && (path.back() != '/') && (path.find("//") == std::string::npos);
}
} // anon namespace

void
sceneViewToSerialization(const std::vector<std::pair<std::string, SceneDrawStates::Stored>>& states,
                         const SceneLoadRules& rules,
                         Serialization::SceneViewSerialization* serialization,
                         const SceneLoadSet::Masks* masks,
                         const std::vector<std::string>* heldPopulationPaths)
{
    *serialization = Serialization::SceneViewSerialization();
    for (const std::pair<std::string, SceneDrawStates::Stored>& state : states) {
        serialization->drawStates[state.first] = sceneDrawStateName(state.second.state);
        if (!state.second.direct) {
            serialization->impliedPassThrough.push_back(state.first);
        }
    }
    for (const std::pair<const std::string, SceneLoadRuleEnum>& rule : rules) {
        serialization->loadRules[rule.first] = sceneLoadRuleName(rule.second);
    }
    if (!masks) {
        return;
    }
    serialization->populationMasked = masks->populationMasked;
    if (masks->populationMasked) {
        serialization->populationMask.assign(masks->populationPaths.begin(), masks->populationPaths.end());
    } else if (heldPopulationPaths) {
        serialization->populationMask.assign(heldPopulationPaths->begin(), heldPopulationPaths->end());
    }
    serialization->mutedLayers.assign(masks->mutedLayers.begin(), masks->mutedLayers.end());
    for (const std::pair<const std::string, std::vector<std::string>>& fallback : masks->variantFallbacks) {
        serialization->variantFallbacks[fallback.first].assign(fallback.second.begin(), fallback.second.end());
    }
}

void
sceneViewFromSerialization(const Serialization::SceneViewSerialization& serialization,
                           std::vector<std::pair<std::string, SceneDrawStates::Stored>>* states,
                           SceneLoadRules* rules,
                           SceneLoadSet::Masks* masks,
                           std::vector<std::string>* heldPopulationPaths)
{
    states->clear();
    rules->clear();
    const std::set<std::string> implied(serialization.impliedPassThrough.begin(), serialization.impliedPassThrough.end());
    SceneDrawStates::PathLess less;
    for (const std::pair<const std::string, std::string>& saved : serialization.drawStates) {
        SceneDrawStateEnum state = eSceneDrawStateFull;
        if (!isAbsolutePath(saved.first) || !sceneDrawStateFromName(saved.second, &state)) {
            continue;
        }
        const bool direct = !((state == eSceneDrawStatePassThrough) && implied.count(saved.first));
        states->push_back(std::make_pair(saved.first, SceneDrawStates::Stored { state, direct }));
    }
    std::sort(states->begin(), states->end(), [&less](const std::pair<std::string, SceneDrawStates::Stored>& a, const std::pair<std::string, SceneDrawStates::Stored>& b) {
        return less(a.first, b.first);
    });
    for (const std::pair<const std::string, std::string>& saved : serialization.loadRules) {
        SceneLoadRuleEnum rule = eSceneLoadRuleNone;
        if (isAbsolutePath(saved.first) && sceneLoadRuleFromName(saved.second, &rule)) {
            (*rules)[saved.first] = rule;
        }
    }
    std::vector<std::string> populationPaths;
    for (const std::string& path : serialization.populationMask) {
        if (isAbsolutePath(path)) {
            populationPaths.push_back(path);
        }
    }
    if (heldPopulationPaths) {
        *heldPopulationPaths = serialization.populationMasked ? std::vector<std::string>() : populationPaths;
    }
    if (!masks) {
        return;
    }
    SceneLoadSet::Masks read;
    read.populationMasked = serialization.populationMasked;
    if (read.populationMasked) {
        read.populationPaths = populationPaths;
    }
    read.mutedLayers.assign(serialization.mutedLayers.begin(), serialization.mutedLayers.end());
    for (const std::pair<const std::string, std::list<std::string>>& fallback : serialization.variantFallbacks) {
        read.variantFallbacks[fallback.first].assign(fallback.second.begin(), fallback.second.end());
    }
    *masks = SceneLoadSet::Masks::normalized(read);
}

NATRON_NAMESPACE_EXIT
