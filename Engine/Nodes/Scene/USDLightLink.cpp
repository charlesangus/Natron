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

#include "USDLightLink.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QtCore/QString>
#include <QtCore/QStringList>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneKindWalk.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"

#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/tokens.h>

NATRON_NAMESPACE_ENTER

namespace {
const int kMaxRows = 1024;
const char* const kDefaultCollectionPrim = "/collections";
// Any pattern that visits the whole stage: the lights are what the filter keeps.
const char* const kEveryPrim = "//*";
const U64 kLightFilterKey = 1;

struct RulePatternCaches {
    PrimPatternCache light;
    PrimPatternCache includes;
    PrimPatternCache excludes;
};

struct CollectionPatternCaches {
    PrimPatternCache includes;
    PrimPatternCache excludes;
};

// A rule row's patterns, matched. Whether targets are the lit prims and includes and excludes the
// lights, or the other way around, is the row's primCentric.
struct ResolvedRule {
    bool shadow = false;
    bool primCentric = false;
    bool hasIncludes = false;
    PXR_NS::SdfPathVector targets;
    PXR_NS::SdfPathVector includes;
    PXR_NS::SdfPathVector excludes;
};

struct CollectionEdit {
    PXR_NS::SdfPath path;
    bool exists = false;
    // Ancestors to define along with the prim, when it does not exist.
    PXR_NS::SdfPathVector missing;
    SceneNodeAuthoring::SceneCollectionSpec spec;
};

bool
isLight(const PXR_NS::UsdPrim& prim)
{
    return prim && prim.HasAPI<PXR_NS::UsdLuxLightAPI>();
}

/**
 * @brief One light's lightLink or shadowLink collection while the rows edit it: whether each path
 * it names is included or excluded, or its membership expression.
 **/
class LinkState {
public:
    // An empty link: everything is a member with the root in, nothing without.
    explicit LinkState(bool includeRoot = true)
        : _includeRoot(includeRoot)
    {
    }

    // The link name of light as its stage composes it.
    static LinkState read(const PXR_NS::UsdPrim& light,
                          const PXR_NS::TfToken& name)
    {
        LinkState state;
        const PXR_NS::UsdCollectionAPI collection(light, name);
        const PXR_NS::UsdCollectionMembershipQuery query = collection.ComputeMembershipQuery();
        // Collections the link includes come flattened to their paths.
        const PXR_NS::UsdCollectionMembershipQuery::PathExpansionRuleMap& rules = query.GetAsPathExpansionRuleMap();
        if (rules.empty()) {
            PXR_NS::SdfPathExpression expression;
            state._includeRoot = false;
            if (collection.GetMembershipExpressionAttr().Get(&expression) && !expression.IsEmpty()) {
                state._usesExpression = true;
                state._expression = expression.GetText();
            }

            return state;
        }
        state._includeRoot = false;
        for (const auto& rule : rules) {
            if (rule.second == PXR_NS::UsdTokens->explicitOnly) {
                state._usesExpression = true;
                state._expression = PXR_NS::UsdComputePathExpressionFromCollectionMembershipQueryRuleMap(rules).GetText();
                state._paths.clear();

                return state;
            }
            const bool included = (rule.second != PXR_NS::UsdTokens->exclude);
            if (rule.first.IsAbsoluteRootPath()) {
                state._includeRoot = included;
            } else {
                state._paths[rule.first] = included;
            }
        }

        return state;
    }

    // Adds a light-centric row's targets.
    void add(const PXR_NS::SdfPathVector& includes,
             const PXR_NS::SdfPathVector& excludes)
    {
        for (const PXR_NS::SdfPath& path : includes) {
            _paths.emplace(path, true);
        }
        for (const PXR_NS::SdfPath& path : excludes) {
            _paths[path] = false;
        }
        _changed = true;
    }

    // Makes the link reach prims and everything below them.
    void reach(const PXR_NS::SdfPathVector& prims)
    {
        if (prims.empty()) {
            return;
        }
        if (_usesExpression) {
            combine("+", prims);

            return;
        }
        for (const PXR_NS::SdfPath& prim : prims) {
            for (Paths::iterator it = _paths.lower_bound(prim); (it != _paths.end()) && it->first.HasPrefix(prim);) {
                if (it->second) {
                    ++it;
                } else {
                    it = _paths.erase(it);
                    _changed = true;
                }
            }
            if (!includes(prim)) {
                _paths[prim] = true;
                _changed = true;
            }
        }
    }

    // Takes prims and everything below them out of the link.
    void leave(const PXR_NS::SdfPathVector& prims)
    {
        if (prims.empty()) {
            return;
        }
        if (_usesExpression) {
            combine("-", prims);

            return;
        }
        for (const PXR_NS::SdfPath& prim : prims) {
            for (Paths::iterator it = _paths.lower_bound(prim); (it != _paths.end()) && it->first.HasPrefix(prim);) {
                it = _paths.erase(it);
            }
            _paths[prim] = false;
        }
        _changed = true;
    }

    bool isChanged() const
    {
        return _changed;
    }

    SceneNodeAuthoring::SceneCollectionSpec toSpec(const PXR_NS::TfToken& name) const
    {
        SceneNodeAuthoring::SceneCollectionSpec spec;

        spec.name = name.GetString();
        spec.expansionRule = PXR_NS::UsdTokens->expandPrims;
        spec.expressionMode = _usesExpression;
        if (_usesExpression) {
            spec.membershipExpression = _expression;

            return spec;
        }
        spec.includeRoot = _includeRoot;
        spec.blockExpression = true;
        for (const std::pair<const PXR_NS::SdfPath, bool>& path : _paths) {
            (path.second ? spec.includes : spec.excludes).push_back(path.first);
        }

        return spec;
    }

private:
    // Sorted so that a prim's descendants follow it.
    typedef std::map<PXR_NS::SdfPath, bool> Paths;

    bool includes(const PXR_NS::SdfPath& prim) const
    {
        for (PXR_NS::SdfPath path = prim; !path.IsEmpty() && !path.IsAbsoluteRootPath(); path = path.GetParentPath()) {
            const Paths::const_iterator it = _paths.find(path);
            if (it != _paths.end()) {
                return it->second;
            }
        }

        return _includeRoot;
    }

    void combine(const char* operation,
                 const PXR_NS::SdfPathVector& prims)
    {
        std::string text = "(" + _expression + ") " + operation + " (";
        for (std::size_t i = 0; i < prims.size(); ++i) {
            text += (i ? " " : "") + prims[i].GetString() + "//";
        }
        _expression = text + ")";
        _changed = true;
    }

    bool _includeRoot;
    Paths _paths;
    bool _usesExpression = false;
    std::string _expression;
    bool _changed = false;
};

struct LinkEdit {
    PXR_NS::SdfPath light;
    SceneNodeAuthoring::SceneCollectionSpec spec;
};

const PXR_NS::TfToken&
linkName(bool shadow)
{
    return shadow ? PXR_NS::UsdLuxTokens->shadowLink : PXR_NS::UsdLuxTokens->lightLink;
}

void
appendPaths(const PXR_NS::SdfPathVector& paths,
            ContentHasher* facts)
{
    facts->appendU64(paths.size());
    for (const PXR_NS::SdfPath& path : paths) {
        facts->appendString(path.GetString());
    }
}

void
appendSpec(const SceneNodeAuthoring::SceneCollectionSpec& spec,
           ContentHasher* facts)
{
    facts->appendString(spec.name);
    facts->appendBool(spec.includeRoot);
    facts->appendBool(spec.expressionMode);
    facts->appendString(spec.membershipExpression);
    appendPaths(spec.includes, facts);
    appendPaths(spec.excludes, facts);
}

std::string
trimmed(const std::string& text)
{
    return QString::fromStdString(text).trimmed().toStdString();
}

template <typename KNOB, typename VALUE>
VALUE
rowValue(const NativeKnobRepeat& rows,
         int row,
         const char* stem,
         const EffectInstance::SceneRenderActionArgs& args,
         const VALUE& fallback)
{
    const std::shared_ptr<KNOB> knob = rows.getKnob<KNOB>(row, stem);

    return knob ? (VALUE)knob->getValueAtTime(args.time, 0, args.view) : fallback;
}

// The renderers that leave the links the node authored out, by link. A node cannot tell which one
// will render its scene.
std::vector<std::string>
describeRenderers(bool lightLinks,
                  bool shadowLinks)
{
    // By name rather than from RenderDelegates::list(), which loads every renderer's plug-in.
    static const std::pair<const char*, const char*> kBundled[] = {
        { kRenderDelegateStormId, "Storm" },
        { kRenderDelegateUtilityId, "Natron Utility" },
        { kRenderDelegateCyclesId, "Cycles" },
        { kMoonRayRendererId, "MoonRay" },
    };
    QStringList noLight;
    QStringList noShadow;
    for (const std::pair<const char*, const char*>& renderer : kBundled) {
        if (lightLinks && !RenderDelegates::honoursLightLinks(renderer.first)) {
            noLight.push_back(QString::fromUtf8(renderer.second));
        }
        if (shadowLinks && !RenderDelegates::honoursShadowLinks(renderer.first)) {
            noShadow.push_back(QString::fromUtf8(renderer.second));
        }
    }
    std::vector<std::string> lines;
    if (!noLight.isEmpty() && (noLight == noShadow)) {
        lines.push_back(EffectInstance::tr("Renderers that ignore light links and shadow links: %1. The links are authored all the same.").arg(noLight.join(QLatin1String(", "))).toStdString());

        return lines;
    }
    if (!noLight.isEmpty()) {
        lines.push_back(EffectInstance::tr("Renderers that ignore light links: %1. The links are authored all the same.").arg(noLight.join(QLatin1String(", "))).toStdString());
    }
    if (!noShadow.isEmpty()) {
        lines.push_back(EffectInstance::tr("Renderers that ignore shadow links: %1. The links are authored all the same.").arg(noShadow.join(QLatin1String(", "))).toStdString());
    }

    return lines;
}

RepeatedKnobSpec
patternSpec(const char* stem,
            const QString& label,
            const QString& purpose)
{
    RepeatedKnobSpec spec;

    spec.type = RepeatedKnobSpec::Type::String;
    spec.stem = stem;
    spec.label = label.toStdString();
    spec.hint = (purpose + QLatin1Char(' ') + PrimSelector::getSyntaxToolTip()).toStdString();
    spec.configure = [](const KnobIPtr& knob, int /*block*/) {
        if (const KnobStringPtr text = std::dynamic_pointer_cast<KnobString>(knob)) {
            text->setPrimPathHint(KnobString::ePrimPathHintPattern);
        }
    };

    return spec;
}

RepeatedBlockSpec
ruleRows()
{
    RepeatedBlockSpec spec;
    spec.countName = kUSDLightLinkParamRuleCount;
    spec.countLabel = EffectInstance::tr("Rule Count").toStdString();
    spec.countHint = EffectInstance::tr("How many light linking rules the node has. The rules are merged for each light in order: "
                                        "Includes and Excludes of rules naming the same light add up, and a prim-centric rule "
                                        "edits what the rules above it left.")
                         .toStdString();
    spec.countDefault = 1;
    spec.countMinimum = 0;
    spec.countMaximum = kMaxRows;
    spec.groupStem = "rule";
    spec.groupLabel = EffectInstance::tr("Rule").toStdString();
    spec.rowButtons = true;

    RepeatedKnobSpec enable;
    enable.type = RepeatedKnobSpec::Type::Bool;
    enable.stem = kUSDLightLinkRuleEnable;
    enable.label = EffectInstance::tr("Enable").toStdString();
    enable.hint = EffectInstance::tr("Off, the rule does nothing, as if it were not there.").toStdString();
    enable.defaults = { 1. };
    spec.knobs.push_back(enable);

    spec.knobs.push_back(patternSpec(kUSDLightLinkRuleLight, EffectInstance::tr("Light"),
                                     EffectInstance::tr("The lights the rule links; a mesh with a light applied to it is one. "
                                                        "With Prim-Centric on, the prims whose lights the rule chooses. Blank, "
                                                        "the rule does nothing.")));
    spec.knobs.push_back(patternSpec(kUSDLightLinkRuleIncludes, EffectInstance::tr("Includes"),
                                     EffectInstance::tr("The prims the lights light, with everything below them; no others are lit "
                                                        "by them. Blank, the lights light everything but Excludes. With "
                                                        "Prim-Centric on, the lights that light the prims: every other light in "
                                                        "the scene stops lighting them, and blank leaves the lights as they are.")));
    spec.knobs.push_back(patternSpec(kUSDLightLinkRuleExcludes, EffectInstance::tr("Excludes"),
                                     EffectInstance::tr("The prims the lights do not light, with everything below them. With "
                                                        "Prim-Centric on, the lights that do not light the prims, even when "
                                                        "Includes names them.")));

    RepeatedKnobSpec type;
    type.type = RepeatedKnobSpec::Type::Choice;
    type.stem = kUSDLightLinkRuleType;
    type.label = EffectInstance::tr("Type").toStdString();
    type.hint = EffectInstance::tr("Which of a light's two links the rule sets.").toStdString();
    type.choices = {
        ChoiceOption(kUSDLightLinkTypeLight, EffectInstance::tr("Light Link").toStdString(),
                     EffectInstance::tr("Which prims the light lights.").toStdString()),
        ChoiceOption(kUSDLightLinkTypeShadow, EffectInstance::tr("Shadow Link").toStdString(),
                     EffectInstance::tr("Which prims cast shadows from the light.").toStdString()),
    };
    type.defaults = { 0. };
    type.newLine = false;
    spec.knobs.push_back(type);

    RepeatedKnobSpec reversed;
    reversed.type = RepeatedKnobSpec::Type::Bool;
    reversed.stem = kUSDLightLinkRuleReversed;
    reversed.label = EffectInstance::tr("Prim-Centric").toStdString();
    reversed.hint = EffectInstance::tr("Reads the rule the other way around: Light names prims, and Includes and Excludes name the "
                                       "lights that do and do not light them. What the lights do to other prims is left as it "
                                       "is. Off, the rule replaces the links the lights have in the input scene; on, it edits "
                                       "them.")
                        .toStdString();
    reversed.defaults = { 0. };
    spec.knobs.push_back(reversed);

    return spec;
} // ruleRows

RepeatedBlockSpec
collectionRows()
{
    RepeatedBlockSpec spec;
    spec.countName = kUSDLightLinkParamCollectionCount;
    spec.countLabel = EffectInstance::tr("Collection Count").toStdString();
    spec.countHint = EffectInstance::tr("How many collections the node authors for its rules, and the nodes after it, to name as "
                                        "%name or /prim.collection:name.")
                         .toStdString();
    spec.countDefault = 0;
    spec.countMinimum = 0;
    spec.countMaximum = kMaxRows;
    spec.groupStem = "collection";
    spec.groupLabel = EffectInstance::tr("Collection").toStdString();
    spec.rowButtons = true;
    spec.buttonStem = "collection";

    RepeatedKnobSpec prim;
    prim.type = RepeatedKnobSpec::Type::String;
    prim.stem = kUSDLightLinkCollectionPrim;
    prim.label = EffectInstance::tr("Collection Prim").toStdString();
    prim.hint = EffectInstance::tr("The prim the collection is authored on, defined when the input scene lacks it. A collection "
                                   "of the same name already on it is replaced. Blank, the collection is not authored.")
                    .toStdString();
    prim.defaultString = kDefaultCollectionPrim;
    prim.configure = [](const KnobIPtr& knob, int /*block*/) {
        if (const KnobStringPtr text = std::dynamic_pointer_cast<KnobString>(knob)) {
            text->setPrimPathHint(KnobString::ePrimPathHintPath);
        }
    };
    spec.knobs.push_back(prim);

    RepeatedKnobSpec name;
    name.type = RepeatedKnobSpec::Type::String;
    name.stem = kUSDLightLinkCollectionName;
    name.label = EffectInstance::tr("Collection Name").toStdString();
    name.hint = EffectInstance::tr("The name of the collection. A name with namespaces, such as render:keyLights, is authored but "
                                   "cannot be named in a pattern. Blank, the collection is not authored.")
                    .toStdString();
    spec.knobs.push_back(name);

    spec.knobs.push_back(patternSpec(kUSDLightLinkCollectionIncludes, EffectInstance::tr("Collection Includes"),
                                     EffectInstance::tr("The prims in the collection, with everything below them. The other "
                                                        "collections of this node cannot be named here.")));
    spec.knobs.push_back(patternSpec(kUSDLightLinkCollectionExcludes, EffectInstance::tr("Collection Excludes"),
                                     EffectInstance::tr("The prims left out of the collection, with everything below them.")));

    return spec;
} // collectionRows
} // anonymous namespace

struct USDLightLink::Implementation {
    NativeKnobRepeat rules;
    NativeKnobRepeat collections;
    SceneLayerMemo collectionLayer;
    PrimPatternCache lights;

    std::mutex mutex;
    std::vector<std::shared_ptr<RulePatternCaches>> ruleCaches;
    std::vector<std::shared_ptr<CollectionPatternCaches>> collectionCaches;
    // Whether the scene of this structure and load set has lights inside native instances.
    U64 instancedLightsStructure = 0;
    SceneLoadSetPtr instancedLightsLoadSet;
    bool instancedLights = false;

    Implementation()
        : rules(ruleRows())
        , collections(collectionRows())
    {
    }

    template <typename CACHES>
    std::shared_ptr<CACHES> cachesOf(std::vector<std::shared_ptr<CACHES>>* all,
                                     int row)
    {
        std::lock_guard<std::mutex> lock(mutex);

        while ((int)all->size() < row) {
            all->push_back(std::make_shared<CACHES>());
        }

        return (*all)[(std::size_t)row - 1];
    }

    bool hasInstancedLights(const PXR_NS::UsdStageRefPtr& stage,
                            U64 structure,
                            const SceneLoadSetPtr& loadSet)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            const bool sameLoadSet = instancedLightsLoadSet ? (loadSet && (*instancedLightsLoadSet == *loadSet)) : !loadSet;
            if (structure && sameLoadSet && (structure == instancedLightsStructure)) {
                return instancedLights;
            }
        }
        bool found = false;
        for (const PXR_NS::UsdPrim& prototype : stage->GetPrototypes()) {
            for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(prototype)) {
                // The prototype's root stands for its instances, which can be authored on.
                if ((prim != prototype) && isLight(prim)) {
                    found = true;
                    break;
                }
            }
            if (found) {
                break;
            }
        }
        std::lock_guard<std::mutex> lock(mutex);
        instancedLightsStructure = structure;
        instancedLightsLoadSet = loadSet;
        instancedLights = found;

        return found;
    }
};

namespace {
/**
 * @brief Matches the patterns of one evaluation's rows on one scene, on one stage, and gathers the
 * warnings.
 **/
class RowMatcher {
public:
    RowMatcher(const ScenePayload& scene,
               const SceneEvaluationContext& context,
               std::vector<std::string>* warnings)
        : _scene(scene)
        , _context(context)
        , _warnings(warnings)
    {
    }

    // False with *errorMessage set when a scene that is not empty does not compose.
    bool open(std::string* errorMessage)
    {
        if (_scene.isEmpty() || _lease.isValid()) {
            return true;
        }
        _lease = SceneQueryPool::instance().borrow(_scene, _context.loadSet, errorMessage);
        if (_lease.isValid()) {
            return true;
        }
        if (errorMessage->empty()) {
            *errorMessage = EffectInstance::tr("USD could not compose the input scene.").toStdString();
        }

        return false;
    }

    PXR_NS::UsdStageRefPtr getStage() const
    {
        return _lease.isValid() ? _lease.getStage() : PXR_NS::UsdStageRefPtr();
    }

    // The topmost prims of pattern: a collection holds what is below its members too.
    bool prims(PrimPatternCache* cache,
               const QString& row,
               const std::string& pattern,
               const QString& consequence,
               PXR_NS::SdfPathVector* paths,
               std::string* errorMessage)
    {
        SceneNodeAuthoring::PatternMatches found;

        paths->clear();
        if (PrimSelector::isBlank(pattern)) {
            return true;
        }
        if (!match(cache, row, pattern, &found, errorMessage)) {
            return false;
        }
        warnReferences(row, found);
        if (found.paths.empty()) {
            found.warnings.clear();
            warn(row, SceneNodeAuthoring::describeNoMatch(pattern, found, consequence.toStdString()));
        }
        *paths = found.paths;
        PXR_NS::SdfPath::RemoveDescendentPaths(paths);

        return true;
    }

    // The lights of pattern; a warning names the first match that is not one.
    bool lights(PrimPatternCache* cache,
                const QString& row,
                const std::string& pattern,
                const QString& consequence,
                PXR_NS::SdfPathVector* paths,
                std::string* errorMessage)
    {
        SceneNodeAuthoring::PatternMatches found;

        paths->clear();
        if (PrimSelector::isBlank(pattern)) {
            return true;
        }
        if (!match(cache, row, pattern, &found, errorMessage)) {
            return false;
        }
        warnReferences(row, found);
        const PXR_NS::UsdStageRefPtr stage = getStage();
        PXR_NS::SdfPath firstOther;
        std::size_t others = 0;
        for (const PXR_NS::SdfPath& path : found.paths) {
            const PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(path) : PXR_NS::UsdPrim();
            if (prim && prim.IsInstanceProxy()) {
                continue;
            }
            if (isLight(prim)) {
                paths->push_back(path);
            } else if (!prim) {
                // A path matched unseen, inside an unloaded payload.
                ++found.unsearched;
            } else if (others++ == 0) {
                firstOther = path;
            }
        }
        if (others > 0) {
            const QString path = QString::fromStdString(firstOther.GetString());
            warn(row, ((others == 1) ? EffectInstance::tr("%1 is not a light and is skipped.").arg(path) : EffectInstance::tr("%1 and %2 more prims are not lights and are skipped.").arg(path).arg((qulonglong)(others - 1))).toStdString());
        }
        if (!paths->empty()) {
            return true;
        }
        if (others > 0) {
            warn(row, EffectInstance::tr("no lights matched \"%1\"; %2.").arg(QString::fromStdString(pattern)).arg(consequence).toStdString());

            return true;
        }
        found.warnings.clear();
        warn(row, SceneNodeAuthoring::describeNoMatch(pattern, found, EffectInstance::tr("no lights matched, so %1").arg(consequence).toStdString()));
        warnInstanced(row, pattern);

        return true;
    }

    // Every light of the scene that can be authored on.
    bool everyLight(PrimPatternCache* cache,
                    U64 structure,
                    PXR_NS::SdfPathVector* paths,
                    std::string* errorMessage)
    {
        SceneNodeAuthoring::PatternMatches found;

        if (!SceneNodeAuthoring::matchPattern(cache, _scene, kEveryPrim, _context, kLightFilterKey, isLight, &_lease, &found, errorMessage, false, structure)) {
            return false;
        }
        *paths = found.paths;

        return true;
    }

    void warn(const QString& row,
              const std::string& text)
    {
        _warnings->push_back(EffectInstance::tr("%1: %2").arg(row).arg(QString::fromStdString(text)).toStdString());
    }

private:
    bool match(PrimPatternCache* cache,
               const QString& row,
               const std::string& pattern,
               SceneNodeAuthoring::PatternMatches* found,
               std::string* errorMessage)
    {
        if (SceneNodeAuthoring::matchPattern(cache, _scene, pattern, _context, 0, SceneNodeAuthoring::PatternFilter(), &_lease, found, errorMessage)) {
            return true;
        }
        *errorMessage = EffectInstance::tr("%1: %2").arg(row).arg(QString::fromStdString(*errorMessage)).toStdString();

        return false;
    }

    void warnReferences(const QString& row,
                        const SceneNodeAuthoring::PatternMatches& found)
    {
        const std::string text = SceneNodeAuthoring::describeReferenceWarnings(found);
        if (!text.empty()) {
            warn(row, text);
        }
    }

    void warnInstanced(const QString& row,
                       const std::string& pattern)
    {
        const PXR_NS::UsdStageRefPtr stage = getStage();
        PrimSelector::Reach reach;
        std::string ignored;
        if (!stage || !PrimSelector::getReach(pattern, &reach, &ignored)) {
            return;
        }
        for (const std::string& literal : reach.literals) {
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(literal));
            if (prim && prim.IsInstanceProxy()) {
                warn(row, EffectInstance::tr("%1 is inside a native instance, where no link can be authored; link the light on the prim the instance is made from.").arg(QString::fromStdString(literal)).toStdString());

                return;
            }
        }
    }

    const ScenePayload _scene;
    const SceneEvaluationContext& _context;
    std::vector<std::string>* _warnings;
    SceneQueryPool::Lease _lease;
};

QString
ruleName(int number)
{
    return EffectInstance::tr("Rule %1").arg(number);
}

QString
collectionRowName(int number)
{
    return EffectInstance::tr("Collection %1").arg(number);
}

/**
 * @brief Finds what edit.path and its ancestors lack on stage, which may be null for an empty scene.
 * A prim inside an unloaded payload counts as there: defining it would hide what the payload holds.
 **/
void
findMissing(const PXR_NS::UsdStageRefPtr& stage,
            CollectionEdit* edit)
{
    edit->exists = stage && stage->GetPrimAtPath(edit->path);
    for (PXR_NS::SdfPath above = edit->path.GetParentPath(); !edit->exists && !above.IsEmpty() && !above.IsAbsoluteRootPath(); above = above.GetParentPath()) {
        const PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(above) : PXR_NS::UsdPrim();
        if (!prim) {
            edit->missing.push_back(above);
            continue;
        }
        if (isUnloadedPayload(prim)) {
            edit->exists = true;
            edit->missing.clear();
        }
        break;
    }
}

bool
authorCollections(const std::vector<CollectionEdit>& edits,
                  const SceneLayerEdit& edit,
                  std::string* errorMessage)
{
    const PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, errorMessage);
    if (!stage) {
        if (errorMessage->empty()) {
            *errorMessage = EffectInstance::tr("USD could not open the node's layer.").toStdString();
        }

        return false;
    }
    for (const CollectionEdit& collection : edits) {
        if (!collection.exists) {
            const PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(edit.layer, collection.path);
            if (!spec) {
                *errorMessage = EffectInstance::tr("USD could not define %1.").arg(QString::fromStdString(collection.path.GetString())).toStdString();

                return false;
            }
            spec->SetSpecifier(PXR_NS::SdfSpecifierDef);
            for (const PXR_NS::SdfPath& above : collection.missing) {
                if (const PXR_NS::SdfPrimSpecHandle aboveSpec = edit.layer->GetPrimAtPath(above)) {
                    aboveSpec->SetSpecifier(PXR_NS::SdfSpecifierDef);
                }
            }
        }
        if (!SceneNodeAuthoring::authorCollection(stage->OverridePrim(collection.path), collection.spec, errorMessage)) {
            return false;
        }
    }

    return true;
}

bool
authorLinks(const std::vector<LinkEdit>& edits,
            const SceneLayerEdit& edit,
            std::string* errorMessage)
{
    // Before the stage opens, so that it does not recompose once per light.
    for (const LinkEdit& link : edits) {
        if (!PXR_NS::SdfCreatePrimInLayer(edit.layer, link.light)) {
            *errorMessage = EffectInstance::tr("USD could not author over %1.").arg(QString::fromStdString(link.light.GetString())).toStdString();

            return false;
        }
    }
    const PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, errorMessage);
    if (!stage) {
        if (errorMessage->empty()) {
            *errorMessage = EffectInstance::tr("USD could not open the node's layer.").toStdString();
        }

        return false;
    }
    for (const LinkEdit& link : edits) {
        if (!SceneNodeAuthoring::authorCollection(stage->OverridePrim(link.light), link.spec, errorMessage)) {
            return false;
        }
    }

    return true;
}

// The links the rules change, merged per light and link as the class documents. everyLight is only
// read when a prim-centric rule has Includes.
std::vector<LinkEdit>
mergeRules(const std::vector<ResolvedRule>& rules,
           const PXR_NS::SdfPathVector& everyLight,
           const PXR_NS::UsdStageRefPtr& stage)
{
    // By light, then whether it is the shadow link.
    std::map<std::pair<PXR_NS::SdfPath, bool>, LinkState> links;

    std::map<std::pair<PXR_NS::SdfPath, bool>, bool> replaced;
    for (const ResolvedRule& rule : rules) {
        if (rule.primCentric) {
            continue;
        }
        for (const PXR_NS::SdfPath& light : rule.targets) {
            bool& includeRoot = replaced.emplace(std::make_pair(light, rule.shadow), true).first->second;
            includeRoot = includeRoot && !rule.hasIncludes;
        }
    }
    for (const std::pair<const std::pair<PXR_NS::SdfPath, bool>, bool>& link : replaced) {
        links.emplace(link.first, LinkState(link.second));
    }
    const auto linkOf = [&](const PXR_NS::SdfPath& light, bool shadow) -> LinkState& {
        const std::pair<PXR_NS::SdfPath, bool> key(light, shadow);
        const std::map<std::pair<PXR_NS::SdfPath, bool>, LinkState>::iterator it = links.find(key);
        if (it != links.end()) {
            return it->second;
        }

        return links.emplace(key, LinkState::read(stage->GetPrimAtPath(light), linkName(shadow))).first->second;
    };
    for (const ResolvedRule& rule : rules) {
        if (!rule.primCentric) {
            for (const PXR_NS::SdfPath& light : rule.targets) {
                linkOf(light, rule.shadow).add(rule.includes, rule.excludes);
            }
            continue;
        }
        if (rule.targets.empty()) {
            continue;
        }
        if (rule.hasIncludes) {
            const std::set<PXR_NS::SdfPath> reaching(rule.includes.begin(), rule.includes.end());
            for (const PXR_NS::SdfPath& light : everyLight) {
                LinkState& link = linkOf(light, rule.shadow);
                if (reaching.find(light) != reaching.end()) {
                    link.reach(rule.targets);
                } else {
                    link.leave(rule.targets);
                }
            }
        }
        for (const PXR_NS::SdfPath& light : rule.excludes) {
            linkOf(light, rule.shadow).leave(rule.targets);
        }
    }

    std::vector<LinkEdit> edits;
    for (const std::pair<const std::pair<PXR_NS::SdfPath, bool>, LinkState>& link : links) {
        if (link.second.isChanged()) {
            edits.push_back(LinkEdit { link.first.first, link.second.toSpec(linkName(link.first.second)) });
        }
    }

    return edits;
} // mergeRules
} // anonymous namespace

USDLightLink::USDLightLink(NodePtr node)
    : NativeEffectBase(node)
    , _imp(new Implementation)
{
}

USDLightLink::~USDLightLink()
{
}

const NodeSpec*
USDLightLink::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDLightLink::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _imp->rules.create(this, page);
    _imp->collections.create(this, page);
}

void
USDLightLink::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    _imp->rules.onKnobsAboutToBeLoaded(serialization);
    _imp->collections.onKnobsAboutToBeLoaded(serialization);
}

void
USDLightLink::onKnobsLoaded()
{
    _imp->rules.onKnobsLoaded();
    _imp->collections.onKnobsLoaded();
}

bool
USDLightLink::knobChanged(KnobI* k,
                          ValueChangedReasonEnum /*reason*/,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    return _imp->rules.onKnobChanged(k) || _imp->collections.onKnobChanged(k);
}

StatusEnum
USDLightLink::renderScene(const SceneRenderActionArgs& args,
                          ScenePayload* outputScene,
                          std::string* errorMessage)
{
    const auto fail = [this, errorMessage]() {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    };
    const ScenePayload upstream = args.getInputScene(0);
    std::vector<std::string> warnings;

    std::vector<CollectionEdit> collections;
    {
        RowMatcher matcher(upstream, args.context, &warnings);
        const int count = _imp->collections.getBlockCount();
        for (int row = 1; row <= count; ++row) {
            const QString rowName = collectionRowName(row);
            const std::string name = trimmed(rowValue<KnobString>(_imp->collections, row, kUSDLightLinkCollectionName, args, std::string()));
            const std::string prim = trimmed(rowValue<KnobString>(_imp->collections, row, kUSDLightLinkCollectionPrim, args, std::string()));
            if (name.empty() || prim.empty()) {
                matcher.warn(rowName, (name.empty() ? tr("Collection Name is blank, so no collection is authored.") : tr("Collection Prim is blank, so no collection is authored.")).toStdString());
                continue;
            }
            CollectionEdit edit;
            if (!SceneNodeAuthoring::getPrimPath(_imp->collections.getKnob<KnobString>(row, kUSDLightLinkCollectionPrim), args.time, args.view, &edit.path, errorMessage)) {
                *errorMessage = tr("%1: %2").arg(rowName).arg(QString::fromStdString(*errorMessage)).toStdString();

                return fail();
            }
            if (!matcher.open(errorMessage)) {
                return fail();
            }
            if (args.context.reach) {
                args.context.reach->add({ edit.path.GetString() });
            }
            findMissing(matcher.getStage(), &edit);
            edit.spec.name = name;
            edit.spec.expansionRule = PXR_NS::UsdTokens->expandPrims;
            edit.spec.blockExpression = true;
            const std::shared_ptr<CollectionPatternCaches> caches = _imp->cachesOf(&_imp->collectionCaches, row);
            const std::string includes = rowValue<KnobString>(_imp->collections, row, kUSDLightLinkCollectionIncludes, args, std::string());
            const std::string excludes = rowValue<KnobString>(_imp->collections, row, kUSDLightLinkCollectionExcludes, args, std::string());
            if (!matcher.prims(&caches->includes, rowName, includes, tr("the collection includes no prim"), &edit.spec.includes, errorMessage)
                || !matcher.prims(&caches->excludes, rowName, excludes, tr("the collection excludes no prim"), &edit.spec.excludes, errorMessage)) {
                return fail();
            }
            collections.push_back(edit);
        }
    }
    ScenePayload scene = upstream;
    if (!collections.empty()) {
        ContentHasher facts;
        SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
        facts.appendU64(collections.size());
        for (const CollectionEdit& edit : collections) {
            facts.appendString(edit.path.GetString());
            facts.appendBool(edit.exists);
            appendPaths(edit.missing, &facts);
            appendSpec(edit.spec, &facts);
        }
        SceneLayerReads reads;
        reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
        reads.factsDigest = facts.finalize();
        reads.frameRange = false;
        SceneLayerMemo::Key key;
        if (!getSceneLayerKey(reads, &key, errorMessage)) {
            return fail();
        }
        const SceneLayerMemo::AuthorFunc author = [collections](const SceneLayerEdit& edit, std::string* error) {
            return authorCollections(collections, edit, error);
        };
        _imp->collectionLayer.setOwner(getNode());
        if (!_imp->collectionLayer.produce(key, upstream, getScriptName_mt_safe() + "-collections", author, &scene, errorMessage)) {
            return fail();
        }
    }

    RowMatcher matcher(scene, args.context, &warnings);
    std::vector<ResolvedRule> rules;
    bool needsEveryLight = false;
    const int count = _imp->rules.getBlockCount();
    for (int row = 1; row <= count; ++row) {
        if (!rowValue<KnobBool>(_imp->rules, row, kUSDLightLinkRuleEnable, args, true)) {
            continue;
        }
        const QString rowName = ruleName(row);
        const std::string light = rowValue<KnobString>(_imp->rules, row, kUSDLightLinkRuleLight, args, std::string());
        const std::string includes = rowValue<KnobString>(_imp->rules, row, kUSDLightLinkRuleIncludes, args, std::string());
        const std::string excludes = rowValue<KnobString>(_imp->rules, row, kUSDLightLinkRuleExcludes, args, std::string());
        ResolvedRule rule;
        rule.shadow = (rowValue<KnobChoice>(_imp->rules, row, kUSDLightLinkRuleType, args, 0) == 1);
        rule.primCentric = rowValue<KnobBool>(_imp->rules, row, kUSDLightLinkRuleReversed, args, false);
        rule.hasIncludes = !PrimSelector::isBlank(includes);
        const bool hasExcludes = !PrimSelector::isBlank(excludes);
        if (PrimSelector::isBlank(light)) {
            // A row not filled in yet is no mistake.
            if (rule.hasIncludes || hasExcludes) {
                matcher.warn(rowName, tr("Light is blank, so the rule does nothing.").toStdString());
            }
            continue;
        }
        if (rule.primCentric && !rule.hasIncludes && !hasExcludes) {
            continue;
        }
        if (!matcher.open(errorMessage)) {
            return fail();
        }
        const std::shared_ptr<RulePatternCaches> caches = _imp->cachesOf(&_imp->ruleCaches, row);
        const bool resolved = rule.primCentric
            ? (matcher.prims(&caches->light, rowName, light, tr("the rule does nothing"), &rule.targets, errorMessage)
               && matcher.lights(&caches->includes, rowName, includes, tr("no light lights the rule's prims"), &rule.includes, errorMessage)
               && matcher.lights(&caches->excludes, rowName, excludes, tr("the rule excludes no light"), &rule.excludes, errorMessage))
            : (matcher.lights(&caches->light, rowName, light, tr("the rule does nothing"), &rule.targets, errorMessage)
               && matcher.prims(&caches->includes, rowName, includes, tr("the rule includes no prim"), &rule.includes, errorMessage)
               && matcher.prims(&caches->excludes, rowName, excludes, tr("the rule excludes no prim"), &rule.excludes, errorMessage));
        if (!resolved) {
            return fail();
        }
        needsEveryLight = needsEveryLight || (rule.primCentric && rule.hasIncludes && !rule.targets.empty());
        rules.push_back(rule);
    }
    PXR_NS::SdfPathVector everyLight;
    if (needsEveryLight) {
        const U64 structure = SceneOps::getStructureDigest(scene);
        if (!matcher.everyLight(&_imp->lights, structure, &everyLight, errorMessage)) {
            return fail();
        }
        if (_imp->hasInstancedLights(matcher.getStage(), structure, args.context.loadSet)) {
            warnings.push_back(tr("Lights inside native instances cannot be linked here, and go on lighting the prims of prim-centric rules.").toStdString());
        }
    }
    const std::vector<LinkEdit> edits = mergeRules(rules, everyLight, matcher.getStage());
    if (edits.empty()) {
        *outputScene = scene;
    } else {
        bool lightLinks = false;
        bool shadowLinks = false;
        ContentHasher facts;
        SceneNodeAuthoring::appendUpstreamMetadata(scene, &facts);
        facts.appendU64(edits.size());
        for (const LinkEdit& edit : edits) {
            facts.appendString(edit.light.GetString());
            appendSpec(edit.spec, &facts);
            (edit.spec.name == linkName(true).GetString() ? shadowLinks : lightLinks) = true;
        }
        SceneLayerReads reads;
        reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
        reads.factsDigest = facts.finalize();
        reads.frameRange = false;
        const SceneLayerMemo::AuthorFunc author = [&edits](const SceneLayerEdit& edit, std::string* error) {
            return authorLinks(edits, edit, error);
        };
        if (!emitSceneLayer(scene, reads, author, outputScene, errorMessage)) {
            return fail();
        }
        for (const std::string& line : describeRenderers(lightLinks, shadowLinks)) {
            warnings.push_back(line);
        }
    }

    if (warnings.empty()) {
        clearPersistentMessage(false);
    } else {
        std::string text;
        for (const std::string& warning : warnings) {
            text += (text.empty() ? std::string() : std::string("\n")) + warning;
        }
        setPersistentMessage(eMessageTypeWarning, text);
    }

    return eStatusOK;
} // USDLightLink::renderScene

NATRON_NAMESPACE_EXIT
