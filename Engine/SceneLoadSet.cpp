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

#include "SceneLoadSet.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <map>

#include "Engine/ContentHasher.h"

NATRON_NAMESPACE_ENTER

namespace {
void
appendStrings(ContentHasher* hasher,
              const std::vector<std::string>& strings)
{
    hasher->appendU64(strings.size());
    for (const std::string& value : strings) {
        hasher->appendString(value);
    }
}

U64
hashEntries(const std::vector<SceneLoadSet::Entry>& entries,
            const SceneLoadSet::Masks& masks)
{
    ContentHasher hasher;

    hasher.appendU64(entries.size());
    for (const SceneLoadSet::Entry& entry : entries) {
        hasher.appendString(entry.path);
        hasher.appendU64(static_cast<U64>(entry.rule));
    }
    hasher.appendBool(masks.populationMasked);
    appendStrings(&hasher, masks.populationPaths);
    appendStrings(&hasher, masks.mutedLayers);
    hasher.appendU64(masks.variantFallbacks.size());
    for (const std::pair<const std::string, std::vector<std::string>>& fallback : masks.variantFallbacks) {
        hasher.appendString(fallback.first);
        appendStrings(&hasher, fallback.second);
    }

    return hasher.finalize();
}

// Whether ancestor is path or a prim above it.
bool
isAtOrAbove(const std::string& ancestor,
            const std::string& path)
{
    if (ancestor == "/") {
        return true;
    }
    if (path.compare(0, ancestor.size(), ancestor) != 0) {
        return false;
    }

    return (path.size() == ancestor.size()) || (path[ancestor.size()] == '/');
}

// paths sorted, without duplicates and without any path at or below another of them.
std::vector<std::string>
outermostPaths(std::vector<std::string> paths)
{
    std::sort(paths.begin(), paths.end());
    std::vector<std::string> outermost;
    for (const std::string& path : paths) {
        if (path.empty()) {
            continue;
        }
        // Sorted, an ancestor comes before its descendants, though a sibling such as /a-b may sit
        // between /a and /a/b; so every kept path is checked.
        const bool covered = std::any_of(outermost.begin(), outermost.end(), [&path](const std::string& kept) {
            return isAtOrAbove(kept, path);
        });
        if (!covered) {
            outermost.push_back(path);
        }
    }

    return outermost;
}

std::vector<std::string>
sortedUnique(std::vector<std::string> values)
{
    values.erase(std::remove(values.begin(), values.end(), std::string()), values.end());
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(), values.end()), values.end());

    return values;
}

bool
populates(const SceneLoadSet::Masks& masks,
          const std::string& path)
{
    return std::any_of(masks.populationPaths.begin(), masks.populationPaths.end(), [&path](const std::string& populated) {
        return isAtOrAbove(populated, path);
    });
}

SceneLoadSet::Masks
uniteMasks(const SceneLoadSet::Masks& a,
           const SceneLoadSet::Masks& b)
{
    SceneLoadSet::Masks united;

    united.populationMasked = a.populationMasked && b.populationMasked;
    if (united.populationMasked) {
        united.populationPaths = a.populationPaths;
        united.populationPaths.insert(united.populationPaths.end(), b.populationPaths.begin(), b.populationPaths.end());
    }
    std::set_intersection(a.mutedLayers.begin(), a.mutedLayers.end(), b.mutedLayers.begin(), b.mutedLayers.end(), std::back_inserter(united.mutedLayers));
    for (const std::pair<const std::string, std::vector<std::string>>& fallback : a.variantFallbacks) {
        const SceneLoadSet::VariantFallbacks::const_iterator other = b.variantFallbacks.find(fallback.first);
        if ((other != b.variantFallbacks.end()) && (other->second == fallback.second)) {
            united.variantFallbacks.insert(fallback);
        }
    }

    return SceneLoadSet::Masks::normalized(united);
}

thread_local const SceneEvaluationContext* currentContext = nullptr;

typedef std::map<std::string, SceneLoadSet::RuleEnum> RulesByPath;

std::string
parentPath(const std::string& path)
{
    const std::string::size_type slash = path.rfind('/');

    return ((slash == 0) || (slash == std::string::npos)) ? std::string("/") : path.substr(0, slash);
}

// The rule of the nearest path at or above path, or null if none is.
const SceneLoadSet::RuleEnum*
nearestRule(const RulesByPath& rules,
            const std::string& path)
{
    for (std::string at = path;;) {
        const RulesByPath::const_iterator it = rules.find(at);
        if (it != rules.end()) {
            return &it->second;
        }
        if (at == "/") {
            return nullptr;
        }
        at = parentPath(at);
    }
}

// Whether a prim strictly below the paths of rules nearest above it has its payload included.
bool
includesBelow(const SceneLoadSet::RuleEnum* rule)
{
    return !rule || (*rule == SceneLoadSet::eRuleAll);
}

// Whether the prim at path, and a prim below it with no rule of its own, have their payloads included.
void
getInclusion(const RulesByPath& rules,
             const std::string& path,
             bool* self,
             bool* below)
{
    const SceneLoadSet::RuleEnum* rule = nearestRule(rules, path);
    const RulesByPath::const_iterator own = rules.find(path);

    *below = includesBelow(rule);
    if (own != rules.end()) {
        *self = (own->second != SceneLoadSet::eRuleNone);
    } else {
        *self = *below;
    }
}

SceneLoadSet::RuleEnum
ruleFor(bool self,
        bool below)
{
    if (below) {
        return SceneLoadSet::eRuleAll;
    }

    return self ? SceneLoadSet::eRuleOnly : SceneLoadSet::eRuleNone;
}

// rules as a load set without the rules that change nothing, null when none is left.
SceneLoadSetPtr
withoutRedundantRules(const RulesByPath& rules)
{
    std::vector<SceneLoadSet::Entry> entries;
    entries.reserve(rules.size());
    for (const std::pair<const std::string, SceneLoadSet::RuleEnum>& entry : rules) {
        const SceneLoadSet::RuleEnum* inherited = (entry.first == "/") ? nullptr : nearestRule(rules, parentPath(entry.first));
        const bool inheritedAll = includesBelow(inherited);
        const bool redundant = (inheritedAll && (entry.second == SceneLoadSet::eRuleAll)) || (!inheritedAll && (entry.second == SceneLoadSet::eRuleNone));
        if (!redundant) {
            entries.push_back(SceneLoadSet::Entry { entry.first, entry.second });
        }
    }
    if (entries.empty()) {
        return SceneLoadSetPtr();
    }

    return std::make_shared<const SceneLoadSet>(entries);
}
} // anonymous namespace

bool
SceneLoadSet::Masks::isEmpty() const
{
    return !populationMasked && mutedLayers.empty() && variantFallbacks.empty();
}

bool
SceneLoadSet::Masks::operator==(const Masks& other) const
{
    return (populationMasked == other.populationMasked) && (populationPaths == other.populationPaths) && (mutedLayers == other.mutedLayers) && (variantFallbacks == other.variantFallbacks);
}

SceneLoadSet::Masks
SceneLoadSet::Masks::normalized(const Masks& masks)
{
    Masks result;

    if (masks.populationMasked) {
        result.populationPaths = outermostPaths(masks.populationPaths);
        // The root populates every prim, as no mask does.
        result.populationMasked = (result.populationPaths != std::vector<std::string>(1, std::string("/")));
        if (!result.populationMasked) {
            result.populationPaths.clear();
        }
    }
    result.mutedLayers = sortedUnique(masks.mutedLayers);
    for (const std::pair<const std::string, std::vector<std::string>>& fallback : masks.variantFallbacks) {
        if (fallback.first.empty()) {
            continue;
        }
        std::vector<std::string> selections;
        for (const std::string& selection : fallback.second) {
            if (!selection.empty() && (std::find(selections.begin(), selections.end(), selection) == selections.end())) {
                selections.push_back(selection);
            }
        }
        if (!selections.empty()) {
            result.variantFallbacks[fallback.first] = selections;
        }
    }

    return result;
}

SceneLoadSet::SceneLoadSet()
    : _entries()
    , _masks()
    , _hash(hashEntries(_entries, _masks))
{
}

SceneLoadSet::SceneLoadSet(const std::vector<Entry>& entries)
    : SceneLoadSet(entries, Masks())
{
}

SceneLoadSet::SceneLoadSet(const std::vector<Entry>& entries,
                           const Masks& masks)
    : _entries()
    , _masks(Masks::normalized(masks))
    , _hash(0)
{
    std::map<std::string, RuleEnum> byPath;

    for (const Entry& entry : entries) {
        byPath[entry.path] = entry.rule;
    }
    _entries.reserve(byPath.size());
    for (const std::pair<const std::string, RuleEnum>& entry : byPath) {
        _entries.push_back(Entry { entry.first, entry.second });
    }
    _hash = hashEntries(_entries, _masks);
}

SceneLoadSet
SceneLoadSet::none()
{
    return SceneLoadSet(std::vector<Entry>(1, Entry { std::string("/"), eRuleNone }));
}

SceneLoadSetPtr
SceneLoadSet::everything()
{
    return std::make_shared<const SceneLoadSet>();
}

SceneLoadSetPtr
SceneLoadSet::withPaths(const SceneLoadSetPtr& base,
                        const std::vector<std::string>& paths)
{
    if (!base || base->getEntries().empty()) {
        return base;
    }

    std::map<std::string, RuleEnum> byPath;

    for (const Entry& entry : base->getEntries()) {
        byPath[entry.path] = entry.rule;
    }

    for (const std::string& path : paths) {
        std::string::size_type end = 0;

        while (end != std::string::npos) {
            end = path.find('/', end + 1);
            const std::string prefix = path.substr(0, end);
            if (prefix.empty()) {
                continue;
            }

            // The nearest rule at or above prefix decides, none at all meaning everything; a
            // subtree already loaded in full stays so.
            const bool includedInFull = includesBelow(nearestRule(byPath, prefix));
            if (!includedInFull) {
                byPath[prefix] = eRuleOnly;
            }
        }
    }

    std::vector<Entry> entries;
    entries.reserve(byPath.size());
    for (const std::pair<const std::string, RuleEnum>& entry : byPath) {
        entries.push_back(Entry { entry.first, entry.second });
    }

    return std::make_shared<const SceneLoadSet>(entries, base->getMasks());
}

SceneLoadSetPtr
SceneLoadSet::withMasks(const SceneLoadSetPtr& rules,
                        const Masks& masks)
{
    const std::vector<Entry> noEntries;
    const std::shared_ptr<const SceneLoadSet> masked = std::make_shared<const SceneLoadSet>(rules ? rules->getEntries() : noEntries, masks);

    return masked->includesEverything() ? SceneLoadSetPtr() : masked;
}

SceneLoadSetPtr
SceneLoadSet::unite(const SceneLoadSetPtr& a,
                    const SceneLoadSetPtr& b)
{
    if (!a || a->includesEverything() || !b || b->includesEverything()) {
        return SceneLoadSetPtr();
    }
    if ((a == b) || (*a == *b)) {
        return a;
    }
    const Masks masks = uniteMasks(a->getMasks(), b->getMasks());
    if (a->getEntries().empty() || b->getEntries().empty()) {
        return withMasks(SceneLoadSetPtr(), masks);
    }

    RulesByPath left, right;
    for (const Entry& entry : a->getEntries()) {
        left[entry.path] = entry.rule;
    }
    for (const Entry& entry : b->getEntries()) {
        right[entry.path] = entry.rule;
    }

    // A prim's inclusion is decided by the nearest rule of either set at or above it, so the
    // union only needs a rule on the paths either set has one on.
    RulesByPath united;
    for (const RulesByPath* rules : { &left, &right }) {
        for (const std::pair<const std::string, RuleEnum>& entry : *rules) {
            if (united.count(entry.first)) {
                continue;
            }
            bool selfA, belowA, selfB, belowB;
            getInclusion(left, entry.first, &selfA, &belowA);
            getInclusion(right, entry.first, &selfB, &belowB);
            united[entry.first] = ruleFor(selfA || selfB, belowA || belowB);
        }
    }

    return withMasks(withoutRedundantRules(united), masks);
}

SceneLoadSetPtr
SceneLoadSet::minimal(const std::vector<Entry>& entries)
{
    return minimal(entries, Masks());
}

SceneLoadSetPtr
SceneLoadSet::minimal(const std::vector<Entry>& entries,
                      const Masks& masks)
{
    RulesByPath rules;
    for (const Entry& entry : entries) {
        rules[entry.path] = entry.rule;
    }

    return withMasks(withoutRedundantRules(rules), masks);
}

SceneLoadSet::RuleEnum
SceneLoadSet::getRuleAt(const std::string& path) const
{
    RulesByPath rules;
    for (const Entry& entry : _entries) {
        rules[entry.path] = entry.rule;
    }
    bool self, below;
    getInclusion(rules, path, &self, &below);

    return ruleFor(self, below);
}

const std::vector<SceneLoadSet::Entry>&
SceneLoadSet::getEntries() const
{
    return _entries;
}

const SceneLoadSet::Masks&
SceneLoadSet::getMasks() const
{
    return _masks;
}

bool
SceneLoadSet::hasPopulationMask() const
{
    return _masks.populationMasked;
}

const std::vector<std::string>&
SceneLoadSet::getPopulationPaths() const
{
    return _masks.populationPaths;
}

const std::vector<std::string>&
SceneLoadSet::getMutedLayers() const
{
    return _masks.mutedLayers;
}

const SceneLoadSet::VariantFallbacks&
SceneLoadSet::getVariantFallbacks() const
{
    return _masks.variantFallbacks;
}

bool
SceneLoadSet::includesEverything() const
{
    return _entries.empty() && _masks.isEmpty();
}

U64
SceneLoadSet::getHash() const
{
    return _hash;
}

bool
SceneLoadSet::operator==(const SceneLoadSet& other) const
{
    return (_hash == other._hash) && (_entries == other._entries) && (_masks == other._masks);
}

std::vector<std::string>
SceneLoadSet::getChangedPaths(const SceneLoadSet* a,
                              const SceneLoadSet* b)
{
    static const std::vector<Entry> noEntries;
    const std::vector<Entry>& left = a ? a->_entries : noEntries;
    const std::vector<Entry>& right = b ? b->_entries : noEntries;
    std::vector<std::string> changed;
    std::size_t i = 0, j = 0;

    while ((i < left.size()) || (j < right.size())) {
        if ((j == right.size()) || ((i < left.size()) && (left[i].path < right[j].path))) {
            changed.push_back(left[i++].path);
        } else if ((i == left.size()) || (right[j].path < left[i].path)) {
            changed.push_back(right[j++].path);
        } else {
            if (left[i].rule != right[j].rule) {
                changed.push_back(left[i].path);
            }
            ++i;
            ++j;
        }
    }

    return changed;
}

std::vector<std::string>
SceneLoadSet::getMaskChangedPaths(const SceneLoadSet* a,
                                  const SceneLoadSet* b)
{
    static const Masks noMasks;
    const Masks& left = a ? a->_masks : noMasks;
    const Masks& right = b ? b->_masks : noMasks;

    if ((left.populationMasked != right.populationMasked) || (left.mutedLayers != right.mutedLayers) || (left.variantFallbacks != right.variantFallbacks)) {
        return std::vector<std::string>(1, std::string("/"));
    }
    // A path one mask lists and the other covers through an ancestor populates the same prims.
    std::vector<std::string> changed;
    for (const std::string& path : left.populationPaths) {
        if (!populates(right, path)) {
            changed.push_back(path);
        }
    }
    for (const std::string& path : right.populationPaths) {
        if (!populates(left, path)) {
            changed.push_back(path);
        }
    }

    return sortedUnique(changed);
}

void
SceneLoadReach::add(const std::vector<std::string>& prefixes)
{
    std::lock_guard<std::mutex> lock(_mutex);

    for (const std::string& prefix : prefixes) {
        if (std::find(_prefixes.begin(), _prefixes.end(), prefix) == _prefixes.end()) {
            _prefixes.push_back(prefix);
        }
    }
}

std::vector<std::string>
SceneLoadReach::getPrefixes() const
{
    std::lock_guard<std::mutex> lock(_mutex);

    return _prefixes;
}

U64
SceneEvaluationContext::makeId()
{
    static std::atomic<U64> next(1);

    return next++;
}

const SceneEvaluationContext&
SceneEvaluationContext::current()
{
    static const SceneEvaluationContext defaultContext;

    return currentContext ? *currentContext : defaultContext;
}

SceneEvaluationContext::Scope::Scope(const SceneEvaluationContext& context)
    : _previous(currentContext)
    , _context(context)
{
    currentContext = &_context;
}

SceneEvaluationContext::Scope::~Scope()
{
    currentContext = _previous;
}

NATRON_NAMESPACE_EXIT
