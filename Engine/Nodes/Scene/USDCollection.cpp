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

#include "USDCollection.h"

#include <string>
#include <vector>

#include <QtCore/QString>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"

#include <pxr/usd/usd/tokens.h>

NATRON_NAMESPACE_ENTER

namespace {
const char* const kDefaultPrimPath = "/collections";
const char* const kDefaultCollectionName = "collection";

PXR_NS::TfToken
expansionRuleToken(int index)
{
    switch (index) {
    case USDCollection::eExpansionRuleExplicitOnly:
        return PXR_NS::UsdTokens->explicitOnly;
    case USDCollection::eExpansionRuleExpandPrimsAndProperties:
        return PXR_NS::UsdTokens->expandPrimsAndProperties;
    default:
        return PXR_NS::UsdTokens->expandPrims;
    }
}

void
appendPaths(const std::vector<PXR_NS::SdfPath>& paths,
            ContentHasher* facts)
{
    facts->appendU64(paths.size());
    for (const PXR_NS::SdfPath& path : paths) {
        facts->appendString(path.GetString());
    }
}
} // anonymous namespace

USDCollection::USDCollection(NodePtr node)
    : NativeEffectBase(node)
{
}

USDCollection::~USDCollection()
{
}

const NodeSpec*
USDCollection::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDCollection::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobStringPtr collectionName = createKnob<KnobString>(tr("Collection Name"));
    collectionName->setName(kUSDCollectionParamCollectionName);
    collectionName->setHintToolTip(tr("The name of the collection, such as geo or, with namespaces, render:shadowCasters. "
                                      "Other nodes' prim patterns name its members as /prim.collection:name, or as %name, "
                                      "which takes the first collection of that name in the scene; a name with namespaces "
                                      "cannot be named in a pattern. Blank, the node authors nothing."));
    collectionName->setDefaultValue(kDefaultCollectionName);
    collectionName->setAnimationEnabled(false);
    page->addKnob(collectionName);
    _collectionName = collectionName;

    _primPath = createScenePrimPathKnob(this, page, kDefaultPrimPath,
                                        tr("The prim the collection is authored on. A collection of the same name already on "
                                           "it is replaced."));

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
    _createPrimIfMissing = addBool(tr("Create Prim If Missing"), kUSDCollectionParamCreatePrimIfMissing, true,
                                   tr("Defines Prim Path as a typeless prim, with any missing ancestors, when the input scene "
                                      "lacks it. Off, a missing prim is an error."));

    KnobChoicePtr expansionRule = createKnob<KnobChoice>(tr("Expansion Rule"));
    expansionRule->setName(kUSDCollectionParamExpansionRule);
    expansionRule->setHintToolTip(tr("Which prims below the included ones are members too."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("explicitOnly", tr("No Expansion").toStdString(),
                                       tr("Only the included prims themselves are members.").toStdString()));
        options.push_back(ChoiceOption("expandPrims", tr("Expand Prims").toStdString(),
                                       tr("The included prims and all their descendants are members.").toStdString()));
        options.push_back(ChoiceOption("expandPrimsAndProperties", tr("Expand Prims And Properties").toStdString(),
                                       tr("The included prims, their descendants and the properties of all of them are "
                                          "members.")
                                           .toStdString()));
        expansionRule->populateChoices(options);
    }
    expansionRule->setDefaultValue((int)eExpansionRuleExpandPrims);
    expansionRule->setAnimationEnabled(false);
    page->addKnob(expansionRule);
    _expansionRule = expansionRule;

    _includeRoot = addBool(tr("Include Root"), kUSDCollectionParamIncludeRoot, false,
                           tr("Includes the whole scene, so that with Excludes the collection holds everything except the "
                              "excluded prims."));

    _includes.create(this, page, kUSDCollectionParamIncludes, tr("Includes"),
                     tr("The prims the collection includes. With Pattern Is Path Expression on, the text is stored as the "
                        "collection's membership expression instead, in USD's own syntax."));

    _addExclusions = addBool(tr("Add Exclusions"), kUSDCollectionParamAddExclusions, false,
                             tr("Shows Excludes and authors the collection's excludes. Off, excludes the input scene "
                                "already has on this collection are left as they are."));

    _excludes.create(this, page, kUSDCollectionParamExcludes, tr("Excludes"),
                     tr("The prims the collection excludes, with their descendants, even when Includes includes them."));

    _patternIsPathExpression = addBool(tr("Pattern Is Path Expression"), kUSDCollectionParamPatternIsPathExpression, false,
                                       tr("Stores the Includes text as the collection's membership expression, which USD "
                                          "evaluates wherever the collection is used, instead of the prims it matches now. "
                                          "The text is USD's path expression syntax: a collection is referenced as "
                                          "%/prim:name, or %:name for one on the same prim. Excludes and Include Root do "
                                          "not apply."));

    _includeInstanceProxies = addBool(tr("Include Instance Proxies"), kUSDCollectionParamIncludeInstanceProxies, false,
                                      tr("Lets Includes and Excludes match prims inside native instances, so their instance "
                                         "proxy paths can be members."));

    refreshKnobs();
} // USDCollection::initializeKnobs

void
USDCollection::refreshKnobs()
{
    KnobBoolPtr addExclusions = _addExclusions.lock();
    KnobBoolPtr expression = _patternIsPathExpression.lock();
    const bool expressionMode = expression && expression->getValue();
    const KnobStringPtr excludes = _excludes.getKnob();

    setSceneKnobSecret(excludes, !(addExclusions && addExclusions->getValue()));
    if (excludes && !excludes->getIsSecret()) {
        excludes->setAllDimensionsEnabled(!expressionMode);
    }
    KnobBoolPtr includeRoot = _includeRoot.lock();
    if (includeRoot) {
        includeRoot->setAllDimensionsEnabled(!expressionMode);
    }
}

void
USDCollection::onKnobsLoaded()
{
    refreshKnobs();
}

bool
USDCollection::knobChanged(KnobI* k,
                           ValueChangedReasonEnum /*reason*/,
                           ViewSpec /*view*/,
                           double /*time*/,
                           bool /*originatedFromMainThread*/)
{
    KnobBoolPtr addExclusions = _addExclusions.lock();
    KnobBoolPtr expression = _patternIsPathExpression.lock();

    if ((addExclusions && (k == addExclusions.get())) || (expression && (k == expression.get()))) {
        refreshKnobs();

        return true;
    }

    return false;
}

StatusEnum
USDCollection::renderScene(const SceneRenderActionArgs& args,
                           ScenePayload* outputScene,
                           std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    const auto boolValue = [](const KnobBoolWPtr& weak) {
        KnobBoolPtr knob = weak.lock();

        return knob && knob->getValue();
    };
    KnobStringPtr nameKnob = _collectionName.lock();
    const std::string name = nameKnob ? QString::fromStdString(nameKnob->getValue()).trimmed().toStdString() : std::string();
    if (name.empty()) {
        *outputScene = upstream;
        setPersistentMessage(eMessageTypeWarning, tr("Collection Name is blank: no collection is authored and the scene is "
                                                     "passed through unchanged.")
                                                      .toStdString());

        return eStatusOK;
    }
    PXR_NS::SdfPath path;
    if (!SceneNodeAuthoring::getPrimPath(_primPath.lock(), &path, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    const bool create = boolValue(_createPrimIfMissing);
    const bool expressionMode = boolValue(_patternIsPathExpression);
    const bool addExclusions = boolValue(_addExclusions);
    const bool proxies = boolValue(_includeInstanceProxies);
    KnobChoicePtr ruleKnob = _expansionRule.lock();

    SceneNodeAuthoring::SceneCollectionSpec spec;
    spec.name = name;
    spec.expansionRule = expansionRuleToken(ruleKnob ? ruleKnob->getValue() : (int)eExpansionRuleExpandPrims);
    spec.includeRoot = boolValue(_includeRoot);
    spec.writeIncludeRoot = true;
    spec.writeExcludes = addExclusions;
    spec.expressionMode = expressionMode;
    spec.blockExpression = !expressionMode;

    // The prim and the ancestors the input lacks are defined; the reach makes a payload load that
    // changes them evaluate the node again.
    std::vector<PXR_NS::SdfPath> ancestors;
    for (PXR_NS::SdfPath parent = path.GetParentPath(); !parent.IsEmpty() && !parent.IsAbsoluteRootPath(); parent = parent.GetParentPath()) {
        ancestors.insert(ancestors.begin(), parent);
    }
    bool exists = false;
    std::vector<PXR_NS::SdfPath> missing = ancestors;
    if (!upstream.isEmpty()) {
        const std::string pathString = path.GetString();
        if (args.context.reach) {
            args.context.reach->add({ pathString });
        }
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(upstream, SceneLoadSet::withPaths(args.context.loadSet, { pathString }), errorMessage);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        exists = bool(prim);
        SceneNodeAuthoring::overrideCollectionMode(prim, &spec);
        missing.clear();
        for (const PXR_NS::SdfPath& ancestor : ancestors) {
            if (!stage->GetPrimAtPath(ancestor)) {
                missing.push_back(ancestor);
            }
        }
    }
    if (!exists && !create) {
        *errorMessage = tr("The input scene has no prim at %1: turn Create Prim If Missing on to define it.")
                            .arg(QString::fromStdString(path.GetString()))
                            .toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    std::vector<std::string> warnings;
    const auto resolve = [&](PrimPatternCache* cache,
                             const std::string& pattern,
                             const std::string& consequence,
                             std::vector<PXR_NS::SdfPath>* targets) {
        if (PrimSelector::isBlank(pattern)) {
            return true;
        }
        SceneQueryPool::Lease lease;
        SceneNodeAuthoring::PatternMatches found;
        if (!SceneNodeAuthoring::matchPattern(cache, upstream, pattern, args.context, 0, SceneNodeAuthoring::PatternFilter(),
                                              &lease, &found, errorMessage, proxies)) {
            return false;
        }
        const std::string warning = found.paths.empty() ? SceneNodeAuthoring::describeNoMatch(pattern, found, consequence) : SceneNodeAuthoring::describeReferenceWarnings(found);
        if (!warning.empty()) {
            warnings.push_back(warning);
        }
        *targets = found.paths;

        return true;
    };
    const std::string includesText = _includes.getExpression();
    if (expressionMode) {
        spec.membershipExpression = includesText;
    } else {
        if (!resolve(&_includeMatches, includesText, tr("the collection includes no prim").toStdString(), &spec.includes)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (addExclusions && !resolve(&_excludeMatches, _excludes.getExpression(), tr("the collection excludes no prim").toStdString(), &spec.excludes)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
    }

    SceneLayerMemo::AuthorFunc author = [path, exists, missing, spec](const SceneLayerEdit& edit,
                                                                      std::string* error) {
        PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!stage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        if (!exists) {
            PXR_NS::SdfPrimSpecHandle primSpec = PXR_NS::SdfCreatePrimInLayer(edit.layer, path);
            if (!primSpec) {
                *error = tr("USD could not define %1.").arg(QString::fromStdString(path.GetString())).toStdString();

                return false;
            }
            primSpec->SetSpecifier(PXR_NS::SdfSpecifierDef);
            for (const PXR_NS::SdfPath& ancestor : missing) {
                PXR_NS::SdfPrimSpecHandle ancestorSpec = edit.layer->GetPrimAtPath(ancestor);
                if (ancestorSpec) {
                    ancestorSpec->SetSpecifier(PXR_NS::SdfSpecifierDef);
                }
            }
        }

        return SceneNodeAuthoring::authorCollection(stage->OverridePrim(path), spec, error);
    };

    // Of the input, the layer reads only the metadata, whether the prim and its ancestors are
    // there, the mode of the collection it replaces, and what the patterns matched.
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendString(name);
    facts.appendString(path.GetString());
    facts.appendBool(exists);
    appendPaths(missing, &facts);
    facts.appendString(spec.expansionRule.GetString());
    facts.appendBool(spec.includeRoot);
    facts.appendBool(spec.writeExcludes);
    facts.appendBool(spec.expressionMode);
    facts.appendBool(spec.writeMode);
    facts.appendString(spec.membershipExpression);
    appendPaths(spec.includes, &facts);
    appendPaths(spec.excludes, &facts);
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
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
} // USDCollection::renderScene

NATRON_NAMESPACE_EXIT
