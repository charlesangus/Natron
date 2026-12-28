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

#ifndef NATRON_ENGINE_SCENELOADSET_H
#define NATRON_ENGINE_SCENELOADSET_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Which payloads a scene is evaluated with, as rules on prim paths that mirror OpenUSD's
 * stage load rules: the rule of the nearest path at or above a prim decides whether its payload
 * is included. With no rules at all, every payload is. Besides the payloads it can mask what the
 * stage composes (Masks): the prims populated, the layers muted and the variant selections to
 * fall back on. Kept free of OpenUSD so that evaluation arguments can carry it; SceneOps converts
 * it to and from UsdStageLoadRules, UsdStagePopulationMask and the muted layer list.
 **/
class SceneLoadSet {
public:
    enum RuleEnum {
        // The payload at the path and every one below it.
        eRuleAll,
        // The payload at the path, none below it.
        eRuleOnly,
        // No payload at or below the path.
        eRuleNone
    };

    struct Entry {
        std::string path;
        RuleEnum rule;

        bool operator==(const Entry& other) const
        {
            return (path == other.path) && (rule == other.rule);
        }

        bool operator!=(const Entry& other) const
        {
            return !(*this == other);
        }
    };

    // Variant set name to the variant names to select, the first one the prim has winning.
    typedef std::map<std::string, std::vector<std::string>> VariantFallbacks;

    /**
     * @brief What a stage composes apart from its payloads. A stage's population mask is kept
     * apart from the payloads because a prim it leaves out is not on the stage at all, loaded or
     * not. A fallback is applied to a prim that has the variant set and no selection for it in
     * its whole composition.
     **/
    struct Masks {
        // Whether populationPaths limits the prims; false populates every prim.
        bool populationMasked = false;
        // When populationMasked, the prims populated with their ancestors and descendants: none
        // empty populates nothing. Sorted, and no path below another.
        std::vector<std::string> populationPaths;
        // The identifiers of the layers muted, as the stage names them, sorted.
        std::vector<std::string> mutedLayers;
        // No set with an empty list.
        VariantFallbacks variantFallbacks;

        // Whether a stage composes as if there were no masks.
        bool isEmpty() const;

        bool operator==(const Masks& other) const;

        bool operator!=(const Masks& other) const
        {
            return !(*this == other);
        }

        // masks in the form the members' comments state: what a SceneLoadSet holds.
        static Masks normalized(const Masks& masks);
    };

    // Every payload included.
    SceneLoadSet();

    // Sorted by path; of two entries for one path, the later one is kept.
    explicit SceneLoadSet(const std::vector<Entry>& entries);

    // As above, masked by masks, which are normalized.
    SceneLoadSet(const std::vector<Entry>& entries,
                 const Masks& masks);

    // No payload included.
    static SceneLoadSet none();

    // Every payload included, named so a borrower that needs the whole scene says so.
    static std::shared_ptr<const SceneLoadSet> everything();

    const std::vector<Entry>& getEntries() const;

    const Masks& getMasks() const;

    bool hasPopulationMask() const;

    const std::vector<std::string>& getPopulationPaths() const;

    const std::vector<std::string>& getMutedLayers() const;

    const VariantFallbacks& getVariantFallbacks() const;

    // Whether a stage composed with the set is the stage with every payload and no mask.
    bool includesEverything() const;

    /**
     * @brief The payload rules of rules, null meaning every payload, masked by masks. Null when
     * that includes everything.
     **/
    static std::shared_ptr<const SceneLoadSet> withMasks(const std::shared_ptr<const SceneLoadSet>& rules,
                                                         const Masks& masks);

    /**
     * @brief base with the payload of every prim on the way to each of paths, and of the paths
     * themselves, included and nothing below them, with base's masks. Null, or a set with no
     * rules, includes every payload already and comes back as it is.
     **/
    static std::shared_ptr<const SceneLoadSet> withPaths(const std::shared_ptr<const SceneLoadSet>& base,
                                                         const std::vector<std::string>& paths);

    /**
     * @brief The set including a prim's payload exactly when a or b does, the payload at a path
     * and those below it decided apart (an eRuleOnly includes the one, not the others). Its
     * population is the union of both, a layer is muted only where both mute it, and a variant
     * set keeps a fallback only where both give it the same one. Null when either includes
     * everything.
     **/
    static std::shared_ptr<const SceneLoadSet> unite(const std::shared_ptr<const SceneLoadSet>& a,
                                                     const std::shared_ptr<const SceneLoadSet>& b);

    /**
     * @brief What a stage configured with config (a USDConfigureStage's, null for none) composes
     * for a borrower asking for requested: within the prims config populates and the payloads it
     * loads, what requested asks for, with the layers either mutes muted, and config's fallback
     * for a variant set where it gives one, requested's otherwise. A borrower asking for
     * everything gets config itself. Null when that includes everything.
     **/
    static std::shared_ptr<const SceneLoadSet> configure(const std::shared_ptr<const SceneLoadSet>& config,
                                                         const std::shared_ptr<const SceneLoadSet>& requested);

    // configure()'s masks.
    static Masks configureMasks(const Masks& config,
                                const Masks& requested);

    /**
     * @brief The configuration of a stage merging scenes configured with stronger and weaker,
     * null for none: the prims either populates, the payloads either loads, the layers either
     * mutes, and stronger's fallback for a variant set where it gives one. Null when that
     * includes everything.
     **/
    static std::shared_ptr<const SceneLoadSet> mergeConfigs(const std::shared_ptr<const SceneLoadSet>& stronger,
                                                            const std::shared_ptr<const SceneLoadSet>& weaker);

    /**
     * @brief The rule one entry at path would need to include what this set includes at path and
     * below it where no entry below path decides: the rule of the nearest entry at or above path,
     * eRuleNone for an eRuleOnly above it, eRuleAll with no entries.
     **/
    RuleEnum getRuleAt(const std::string& path) const;

    /**
     * @brief entries as a load set without the entries that change what it includes nowhere,
     * so that sets differing only by those compare equal, masked by masks. Of two entries for one
     * path, the later one is kept. Null when it includes everything.
     **/
    static std::shared_ptr<const SceneLoadSet> minimal(const std::vector<Entry>& entries);
    static std::shared_ptr<const SceneLoadSet> minimal(const std::vector<Entry>& entries,
                                                       const Masks& masks);

    U64 getHash() const;

    bool operator==(const SceneLoadSet& other) const;

    bool operator!=(const SceneLoadSet& other) const
    {
        return !(*this == other);
    }

    /**
     * @brief The paths whose rule is not the same in a and b, an entry in one and not the other
     * included, sorted. A null set includes every payload, as an empty one does.
     **/
    static std::vector<std::string> getChangedPaths(const SceneLoadSet* a,
                                                    const SceneLoadSet* b);

    /**
     * @brief The paths at and below which the masks of a and b compose a stage apart, sorted:
     * the population paths in one and not the other, and "/" when one masks the population and
     * the other does not, or when the muted layers or the fallbacks differ, as those can change
     * any prim. Payload rules are getChangedPaths()'s.
     **/
    static std::vector<std::string> getMaskChangedPaths(const SceneLoadSet* a,
                                                        const SceneLoadSet* b);

private:
    std::vector<Entry> _entries;
    Masks _masks;
    U64 _hash;
};

// Null for an evaluation that includes every payload.
typedef std::shared_ptr<const SceneLoadSet> SceneLoadSetPtr;

/**
 * @brief Where the prim patterns an evaluation matched can select prims, as the literal leading
 * paths PrimSelector::getReach() gives widened to the payloads above them
 * (SceneOps::getLoadReach()), gathered while the evaluation runs. A load set change
 * that reaches none of them (SceneOps::loadChangeReaches()) leaves that evaluation's scene as it
 * is. Empty when no pattern was matched against the loaded payloads. MT-safe.
 **/
class SceneLoadReach {
public:
    void add(const std::vector<std::string>& prefixes);

    std::vector<std::string> getPrefixes() const;

private:
    mutable std::mutex _mutex;
    std::vector<std::string> _prefixes;
};

typedef std::shared_ptr<SceneLoadReach> SceneLoadReachPtr;

/**
 * @brief Who a scene evaluation is for. A viewer evaluates with its own id and the load set of
 * its stage; renders, writes and scripts use the default, id 0 with every payload included.
 * Nodes keep their memoized layers per id, so two evaluators do not evict each other.
 **/
struct SceneEvaluationContext {
    U64 id;
    SceneLoadSetPtr loadSet;
    // Gathers the reach of the patterns the evaluation matches, when set.
    SceneLoadReachPtr reach;

    SceneEvaluationContext()
        : id(0)
        , loadSet()
        , reach()
    {
    }

    SceneEvaluationContext(U64 id_,
                           const SceneLoadSetPtr& loadSet_,
                           const SceneLoadReachPtr& reach_ = SceneLoadReachPtr())
        : id(id_)
        , loadSet(loadSet_)
        , reach(reach_)
    {
    }

    bool includesEverything() const
    {
        return !loadSet || loadSet->includesEverything();
    }

    // Whether loadSet includes the same payloads as other's, null and empty sets being one.
    bool hasSameLoadSet(const SceneEvaluationContext& other) const
    {
        if (loadSet == other.loadSet) {
            return true;
        }
        if (includesEverything() || other.includesEverything()) {
            return includesEverything() && other.includesEverything();
        }

        return *loadSet == *other.loadSet;
    }

    // A new id, never 0 and never handed out before in this process.
    static U64 makeId();

    // The context of the evaluation running on the calling thread, the default outside one.
    static const SceneEvaluationContext& current();

    class Scope;
};

// Makes context the calling thread's current one for the scope's life.
class SceneEvaluationContext::Scope {
public:
    explicit Scope(const SceneEvaluationContext& context);
    ~Scope();

private:
    const SceneEvaluationContext* _previous;
    SceneEvaluationContext _context;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_SCENELOADSET_H
