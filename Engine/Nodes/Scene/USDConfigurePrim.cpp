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

#include "USDConfigurePrim.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <QDir>
#include <QString>
#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerCustomData.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/AuthoredKnobSet.h"
#include "Engine/Nodes/Scene/CustomDataRows.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {
struct PrimFields {
    std::optional<PXR_NS::TfToken> kind;
    std::optional<bool> active;
    std::optional<bool> instanceable;
    std::optional<bool> hidden;
    std::optional<PXR_NS::SdfSpecifier> specifier;
    PXR_NS::VtDictionary assetInfo;
    PXR_NS::VtDictionary customData;

    bool isEmpty() const
    {
        return !kind && !active && !instanceable && !hidden && !specifier && assetInfo.empty() && customData.empty();
    }
};

PXR_NS::TfToken
getKindToken(int index)
{
    switch (index) {
    case USDConfigurePrim::eKindAssembly:
        return PXR_NS::KindTokens->assembly;
    case USDConfigurePrim::eKindGroup:
        return PXR_NS::KindTokens->group;
    case USDConfigurePrim::eKindComponent:
        return PXR_NS::KindTokens->component;
    case USDConfigurePrim::eKindSubcomponent:
        return PXR_NS::KindTokens->subcomponent;
    default:
        return PXR_NS::TfToken();
    }
}

PXR_NS::SdfSpecifier
getSpecifier(int index)
{
    switch (index) {
    case USDConfigurePrim::eSpecifierDefine:
        return PXR_NS::SdfSpecifierDef;
    case USDConfigurePrim::eSpecifierClass:
        return PXR_NS::SdfSpecifierClass;
    default:
        return PXR_NS::SdfSpecifierOver;
    }
}

bool
isGroupKind(const PXR_NS::TfToken& kind)
{
    return !kind.IsEmpty() && PXR_NS::KindRegistry::IsA(kind, PXR_NS::KindTokens->group);
}

// Subcomponent is not a model kind: it may sit under a component.
bool
isModelKind(const PXR_NS::TfToken& kind)
{
    return !kind.IsEmpty() && PXR_NS::KindRegistry::IsA(kind, PXR_NS::KindTokens->model);
}

/**
 * The ancestors Fix Kind Hierarchy gives the group kind, sorted: for each configured prim whose
 * kind after the node (authoredKind when set, its composed kind otherwise) is a model kind, every
 * ancestor whose composed kind is not group or assembly. Configured prims are never among them,
 * so the node's own Kind stays what the user set; neither are ancestors the stage does not
 * compose, such as those inside an unloaded payload or below an inactive prim, whose kind is
 * unknown. A configured prim listed in hidden, below an inactive ancestor, has no composed kind
 * either: without authoredKind it goes to *uninspected instead.
 **/
std::vector<PXR_NS::SdfPath>
getAncestorsToGroup(const PXR_NS::UsdStageRefPtr& stage,
                    const std::vector<PXR_NS::SdfPath>& configured,
                    const std::optional<PXR_NS::TfToken>& authoredKind,
                    const std::vector<std::string>& hidden,
                    std::vector<std::string>* uninspected)
{
    const std::set<PXR_NS::SdfPath> configuredSet(configured.begin(), configured.end());
    std::set<PXR_NS::SdfPath> ancestors;

    for (const PXR_NS::SdfPath& path : configured) {
        PXR_NS::TfToken kind;
        if (authoredKind) {
            kind = *authoredKind;
        } else {
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            if (!prim) {
                if (std::find(hidden.begin(), hidden.end(), path.GetString()) != hidden.end()) {
                    uninspected->push_back(path.GetString());
                }
                continue;
            }
            PXR_NS::UsdModelAPI(prim).GetKind(&kind);
        }
        if (!isModelKind(kind)) {
            continue;
        }
        for (PXR_NS::SdfPath ancestor = path.GetParentPath(); !ancestor.IsEmpty() && !ancestor.IsAbsoluteRootPath(); ancestor = ancestor.GetParentPath()) {
            if (configuredSet.count(ancestor) || ancestors.count(ancestor)) {
                continue;
            }
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(ancestor);
            if (!prim) {
                continue;
            }
            PXR_NS::TfToken ancestorKind;
            PXR_NS::UsdModelAPI(prim).GetKind(&ancestorKind);
            if (!isGroupKind(ancestorKind)) {
                ancestors.insert(ancestor);
            }
        }
    }

    return std::vector<PXR_NS::SdfPath>(ancestors.begin(), ancestors.end());
}

void
appendRows(const std::vector<SceneLayerCustomDatum>& rows,
           ContentHasher* facts)
{
    facts->appendU64(rows.size());
    for (const SceneLayerCustomDatum& row : rows) {
        facts->appendString(row.name);
        facts->appendString(row.type);
        facts->appendString(row.text);
    }
}

void
appendOptionalBool(const std::optional<bool>& value,
                   ContentHasher* facts)
{
    facts->appendBool(bool(value));
    if (value) {
        facts->appendBool(*value);
    }
}

/**
 * The plain prim paths of a literal-only pattern that matchPattern() skips because they are
 * inactive or below an inactive ancestor: naming a prim explicitly is how Active on can bring it
 * back. The stage composes nothing below an inactive prim, and what lies there may come from
 * arcs on any prim in between, so a path below one is taken as is, as matchPattern() takes a
 * path below an unloaded payload. Those below an inactive ancestor also go to *belowInactive.
 **/
std::vector<PXR_NS::SdfPath>
getInactiveLiterals(const PXR_NS::UsdStageRefPtr& stage,
                    const std::vector<std::string>& literals,
                    const std::vector<PXR_NS::SdfPath>& matched,
                    std::vector<std::string>* belowInactive)
{
    std::vector<PXR_NS::SdfPath> found;

    for (const std::string& literal : literals) {
        const PXR_NS::SdfPath path(literal);
        if (!path.IsPrimPath() || (std::find(matched.begin(), matched.end(), path) != matched.end())
            || (std::find(found.begin(), found.end(), path) != found.end())) {
            continue;
        }
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        if (prim) {
            if (!prim.IsActive() && prim.IsDefined() && !prim.IsAbstract()) {
                found.push_back(path);
            }
            continue;
        }
        for (PXR_NS::SdfPath ancestor = path.GetParentPath(); !ancestor.IsEmpty() && !ancestor.IsAbsoluteRootPath(); ancestor = ancestor.GetParentPath()) {
            const PXR_NS::UsdPrim above = stage->GetPrimAtPath(ancestor);
            if (above) {
                if (!above.IsActive()) {
                    found.push_back(path);
                    belowInactive->push_back(path.GetString());
                }
                break;
            }
        }
    }

    return found;
}

QString
joinPaths(const std::vector<std::string>& paths)
{
    QStringList list;

    for (const std::string& path : paths) {
        list.push_back(QString::fromStdString(path));
    }

    return list.join(QString::fromUtf8(", "));
}
} // anonymous namespace

struct USDConfigurePrim::Knobs {
    PrimSelector primPattern;
    PrimPatternCache matches;
    KnobChoiceWPtr kind;
    KnobBoolWPtr fixKindHierarchy;
    KnobBoolWPtr active;
    KnobBoolWPtr instanceable;
    KnobBoolWPtr hidden;
    KnobChoiceWPtr specifier;
    KnobFileWPtr assetIdentifier;
    KnobStringWPtr assetName;
    KnobStringWPtr assetVersion;
    KnobStringWPtr assetDependencies;
    KnobLayerCustomDataWPtr assetInfo;
    KnobLayerCustomDataWPtr customData;
    AuthoredKnobSet authored;

    bool isAuthored(const KnobIPtr& knob) const
    {
        KnobBoolPtr companion = knob ? authored.getCompanion(knob.get()) : KnobBoolPtr();

        return companion && companion->getValue();
    }
};

USDConfigurePrim::USDConfigurePrim(NodePtr node)
    : NativeEffectBase(node)
    , _knobs(new Knobs)
{
}

USDConfigurePrim::~USDConfigurePrim()
{
}

const NodeSpec*
USDConfigurePrim::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDConfigurePrim::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _knobs->primPattern.create(this, page, kUSDConfigurePrimParamPrimPattern, tr("Prim Pattern"),
                               tr("The prims to configure. Purpose, visibility and draw mode are attributes, not metadata: "
                                  "USDEditPrim sets them, with the Imageable and GeomModelAPI schemas."));

    KnobChoicePtr kind = createKnob<KnobChoice>(tr("Kind"));
    kind->setName(kUSDConfigurePrimParamKind);
    kind->setHintToolTip(tr("The prim's kind, which places it in the model hierarchy. Assembly and Group are models that "
                            "hold other models, Component is a leaf model, Subcomponent an important part inside a "
                            "component. None writes an empty kind, which hides a kind a weaker layer gives the prim."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("none", tr("None").toStdString(), ""));
        options.push_back(ChoiceOption("assembly", tr("Assembly").toStdString(), ""));
        options.push_back(ChoiceOption("group", tr("Group").toStdString(), ""));
        options.push_back(ChoiceOption("component", tr("Component").toStdString(), ""));
        options.push_back(ChoiceOption("subcomponent", tr("Subcomponent").toStdString(), ""));
        kind->populateChoices(options);
    }
    kind->setDefaultValue((int)eKindNone);
    kind->setAnimationEnabled(false);
    _knobs->authored.add(this, page, kind, AuthoredKnobSet::eSubjectMetadata);
    _knobs->kind = kind;

    KnobBoolPtr fixKindHierarchy = createKnob<KnobBool>(tr("Fix Kind Hierarchy"));
    fixKindHierarchy->setName(kUSDConfigurePrimParamFixKindHierarchy);
    fixKindHierarchy->setHintToolTip(tr("For each configured prim whose kind is Component, Group or Assembly, gives every "
                                        "ancestor not already a group or an assembly the Group kind, so the prim is a model "
                                        "of a valid model hierarchy. The configured prims themselves keep their kind. Below an "
                                        "inactive ancestor a prim's kind cannot be read: set Kind for its ancestors to be fixed."));
    fixKindHierarchy->setDefaultValue(false);
    fixKindHierarchy->setAnimationEnabled(false);
    page->addKnob(fixKindHierarchy);
    _knobs->fixKindHierarchy = fixKindHierarchy;

    KnobBoolPtr active = createKnob<KnobBool>(tr("Active"));
    active->setName(kUSDConfigurePrimParamActive);
    active->setHintToolTip(tr("Whether the prim is active. An inactive prim and everything below it leave the scene: "
                              "nodes after this one cannot match them. A Prim Pattern of plain prim paths still reaches an inactive "
                              "prim, so Active on brings it back; a pattern with wildcards skips inactive prims. A plain path "
                              "below an inactive ancestor is configured as written, since the scene holds nothing there to "
                              "check it against, and the node warns that it stays out of traversal."));
    active->setDefaultValue(true);
    active->setAnimationEnabled(false);
    _knobs->authored.add(this, page, active, AuthoredKnobSet::eSubjectMetadata);
    _knobs->active = active;

    KnobBoolPtr instanceable = createKnob<KnobBool>(tr("Instanceable"));
    instanceable->setName(kUSDConfigurePrimParamInstanceable);
    instanceable->setHintToolTip(tr("Whether the prim may share what its references and payloads bring with other prims "
                                    "composing the same, as one instance. A prim without references or payloads is "
                                    "unaffected."));
    instanceable->setDefaultValue(false);
    instanceable->setAnimationEnabled(false);
    _knobs->authored.add(this, page, instanceable, AuthoredKnobSet::eSubjectMetadata);
    _knobs->instanceable = instanceable;

    KnobBoolPtr hidden = createKnob<KnobBool>(tr("Hidden"));
    hidden->setName(kUSDConfigurePrimParamHidden);
    hidden->setHintToolTip(tr("Hides the prim in scene graph views. The viewer and renders still draw it; visibility is an "
                              "attribute, set with USDEditPrim's Imageable schema."));
    hidden->setDefaultValue(false);
    hidden->setAnimationEnabled(false);
    _knobs->authored.add(this, page, hidden, AuthoredKnobSet::eSubjectMetadata);
    _knobs->hidden = hidden;

    KnobChoicePtr specifier = createKnob<KnobChoice>(tr("Specifier"));
    specifier->setName(kUSDConfigurePrimParamSpecifier);
    specifier->setHintToolTip(tr("The specifier of the node's opinion on the prim. Define makes the prim exist but does not "
                                 "change its type. Class makes it a class other prims can inherit from, which leaves the "
                                 "scene. Over only adds opinions to a prim defined elsewhere."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("def", tr("Define").toStdString(), ""));
        options.push_back(ChoiceOption("over", tr("Over").toStdString(), ""));
        options.push_back(ChoiceOption("class", tr("Class").toStdString(), ""));
        specifier->populateChoices(options);
    }
    specifier->setDefaultValue((int)eSpecifierOver);
    specifier->setAnimationEnabled(false);
    _knobs->authored.add(this, page, specifier, AuthoredKnobSet::eSubjectMetadata);
    _knobs->specifier = specifier;

    KnobFilePtr assetIdentifier = createKnob<KnobFile>(tr("Asset Identifier"));
    assetIdentifier->setName(kUSDConfigurePrimParamAssetIdentifier);
    assetIdentifier->setHintToolTip(tr("The asset info's identifier: the path of the file the prim's asset is published to. "
                                       "A relative path is made absolute against the working directory."));
    assetIdentifier->setAnimationEnabled(false);
    _knobs->authored.add(this, page, assetIdentifier, AuthoredKnobSet::eSubjectMetadata);
    _knobs->assetIdentifier = assetIdentifier;

    KnobStringPtr assetName = createKnob<KnobString>(tr("Asset Name"));
    assetName->setName(kUSDConfigurePrimParamAssetName);
    assetName->setHintToolTip(tr("The asset info's name: the name of the asset the prim is the root of."));
    assetName->setAnimationEnabled(false);
    _knobs->authored.add(this, page, assetName, AuthoredKnobSet::eSubjectMetadata);
    _knobs->assetName = assetName;

    KnobStringPtr assetVersion = createKnob<KnobString>(tr("Asset Version"));
    assetVersion->setName(kUSDConfigurePrimParamAssetVersion);
    assetVersion->setHintToolTip(tr("The asset info's version of the asset."));
    assetVersion->setAnimationEnabled(false);
    _knobs->authored.add(this, page, assetVersion, AuthoredKnobSet::eSubjectMetadata);
    _knobs->assetVersion = assetVersion;

    KnobStringPtr assetDependencies = createKnob<KnobString>(tr("Asset Dependencies"));
    assetDependencies->setName(kUSDConfigurePrimParamAssetDependencies);
    assetDependencies->setHintToolTip(tr("The asset info's payload asset dependencies: the files the asset's payload reads, "
                                         "one path per line. Blank lines are skipped; relative paths are made absolute "
                                         "against the working directory."));
    assetDependencies->setAnimationEnabled(false);
    assetDependencies->setAsMultiLine();
    _knobs->authored.add(this, page, assetDependencies, AuthoredKnobSet::eSubjectMetadata);
    _knobs->assetDependencies = assetDependencies;

    KnobLayerCustomDataPtr assetInfo = createKnob<KnobLayerCustomData>(tr("Asset Info"));
    assetInfo->setName(kUSDConfigurePrimParamAssetInfo);
    assetInfo->setHintToolTip(tr("More entries of the prim's asset info, one per row, beside the fields above. Type is one "
                                 "of String, String Array, Token, Token Array, Float, Integer and Boolean. Array values "
                                 "are separated by spaces; a String Array item holding spaces is quoted. A name with "
                                 "colons nests: a:b is the entry b of the dictionary a."));
    page->addKnob(assetInfo);
    _knobs->assetInfo = assetInfo;

    KnobLayerCustomDataPtr customData = createKnob<KnobLayerCustomData>(tr("Custom Data"));
    customData->setName(kUSDConfigurePrimParamCustomData);
    customData->setHintToolTip(tr("Entries of the prim's custom data, one per row. Type is one of String, String Array, "
                                  "Token, Token Array, Float, Integer and Boolean. Array values are separated by spaces; a "
                                  "String Array item holding spaces is quoted. A name with colons nests: a:b is the entry "
                                  "b of the dictionary a, beside the entries the input gives a."));
    page->addKnob(customData);
    _knobs->customData = customData;
} // USDConfigurePrim::initializeKnobs

bool
USDConfigurePrim::knobChanged(KnobI* k,
                              ValueChangedReasonEnum reason,
                              ViewSpec /*view*/,
                              double /*time*/,
                              bool /*originatedFromMainThread*/)
{
    return _knobs->authored.onKnobChanged(k, reason);
}

StatusEnum
USDConfigurePrim::renderScene(const SceneRenderActionArgs& args,
                              ScenePayload* outputScene,
                              std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    const std::string pattern = _knobs->primPattern.getExpression();

    if (!PrimSelector::validate(pattern, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    const auto fail = [this, errorMessage]() {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    };

    PrimFields fields;
    ContentHasher values;
    {
        KnobChoicePtr kind = _knobs->kind.lock();
        if (kind && _knobs->isAuthored(kind)) {
            fields.kind = getKindToken(kind->getValue());
        }
        const auto readBool = [this](const KnobBoolWPtr& weak) {
            KnobBoolPtr knob = weak.lock();

            return (knob && _knobs->isAuthored(knob)) ? std::optional<bool>(knob->getValue()) : std::optional<bool>();
        };
        fields.active = readBool(_knobs->active);
        fields.instanceable = readBool(_knobs->instanceable);
        fields.hidden = readBool(_knobs->hidden);
        KnobChoicePtr specifier = _knobs->specifier.lock();
        if (specifier && _knobs->isAuthored(specifier)) {
            fields.specifier = getSpecifier(specifier->getValue());
        }
        values.appendBool(bool(fields.kind));
        if (fields.kind) {
            values.appendString(fields.kind->GetString());
        }
        appendOptionalBool(fields.active, &values);
        appendOptionalBool(fields.instanceable, &values);
        appendOptionalBool(fields.hidden, &values);
        values.appendI64(fields.specifier ? (std::int64_t)*fields.specifier : -1);
    }

    std::vector<SceneLayerCustomDatum> customRows;
    if (!CustomDataRows::parseRows(_knobs->customData.lock(), tr("Custom Data").toStdString(), &customRows, errorMessage)
        || !CustomDataRows::toDictionary(customRows, tr("Custom Data").toStdString(), &fields.customData, errorMessage)) {
        return fail();
    }
    appendRows(customRows, &values);

    std::vector<SceneLayerCustomDatum> assetRows;
    if (!CustomDataRows::parseRows(_knobs->assetInfo.lock(), tr("Asset Info").toStdString(), &assetRows, errorMessage)
        || !CustomDataRows::toDictionary(assetRows, tr("Asset Info").toStdString(), &fields.assetInfo, errorMessage)) {
        return fail();
    }
    appendRows(assetRows, &values);
    {
        struct FixedField {
            KnobIPtr knob;
            PXR_NS::TfToken key;
            PXR_NS::VtValue value;
        };
        std::vector<FixedField> fixed;
        KnobFilePtr identifier = _knobs->assetIdentifier.lock();
        if (identifier && _knobs->isAuthored(identifier)) {
            const std::string path = SceneNodeAuthoring::getAnchoredFilePath(identifier);
            values.appendString(path);
            fixed.push_back({ identifier, PXR_NS::UsdModelAPIAssetInfoKeys->identifier, PXR_NS::VtValue(PXR_NS::SdfAssetPath(path)) });
        }
        for (const KnobStringWPtr& weak : { _knobs->assetName, _knobs->assetVersion }) {
            KnobStringPtr knob = weak.lock();
            if (knob && _knobs->isAuthored(knob)) {
                const std::string text = knob->getValue();
                values.appendString(text);
                const bool isName = (knob == _knobs->assetName.lock());
                fixed.push_back({ knob, isName ? PXR_NS::UsdModelAPIAssetInfoKeys->name : PXR_NS::UsdModelAPIAssetInfoKeys->version, PXR_NS::VtValue(text) });
            }
        }
        KnobStringPtr dependencies = _knobs->assetDependencies.lock();
        if (dependencies && _knobs->isAuthored(dependencies)) {
            AppInstancePtr app = getApp();
            ProjectPtr project = app ? app->getProject() : ProjectPtr();
            PXR_NS::VtArray<PXR_NS::SdfAssetPath> paths;
            for (const QString& line : QString::fromStdString(dependencies->getValue()).split(QLatin1Char('\n'))) {
                std::string path = line.trimmed().toStdString();
                if (path.empty()) {
                    continue;
                }
                if (project) {
                    project->canonicalizePath(path);
                }
                path = SceneNodeAuthoring::anchorAssetPath(path, QDir::currentPath().toStdString());
                values.appendString(path);
                paths.push_back(PXR_NS::SdfAssetPath(path));
            }
            values.appendU64(paths.size());
            fixed.push_back({ dependencies, PXR_NS::UsdModelAPIAssetInfoKeys->payloadAssetDependencies, PXR_NS::VtValue(paths) });
        }
        for (const FixedField& field : fixed) {
            for (std::size_t i = 0; i < assetRows.size(); ++i) {
                const std::string& name = assetRows[i].name;
                const std::string& key = field.key.GetString();
                if ((name == key) || (name.compare(0, key.size() + 1, key + ":") == 0)) {
                    *errorMessage = tr("Asset Info row %1: %2 is the key %3 sets.")
                                        .arg((qulonglong)(i + 1))
                                        .arg(QString::fromStdString(name))
                                        .arg(QString::fromStdString(field.knob->getLabel()))
                                        .toStdString();

                    return fail();
                }
            }
            fields.assetInfo[field.key.GetString()] = field.value;
        }
    }

    KnobBoolPtr fixKnob = _knobs->fixKindHierarchy.lock();
    const bool fixKindHierarchy = fixKnob && fixKnob->getValue();
    // The toggles are the opt-in: with none on there is nothing to match the pattern for.
    if (upstream.isEmpty() || PrimSelector::isBlank(pattern) || (fields.isEmpty() && !fixKindHierarchy)) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }

    SceneNodeAuthoring::PatternMatches found;
    std::vector<PXR_NS::SdfPath> ancestorsToGroup;
    std::vector<std::string> definedTyped;
    std::vector<std::string> belowInactive;
    std::vector<std::string> uninspected;
    {
        SceneQueryPool::Lease lease;
        if (!SceneNodeAuthoring::matchPattern(&_knobs->matches, upstream, pattern, args.context, 0, SceneNodeAuthoring::PatternFilter(), &lease, &found, errorMessage)) {
            return fail();
        }
        if (!lease.isValid()) {
            lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
        }
        PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }

            return fail();
        }
        PrimSelector::Reach reach;
        if (!PrimSelector::getReach(pattern, &reach, errorMessage)) {
            return fail();
        }
        if (reach.literalOnly) {
            const std::vector<PXR_NS::SdfPath> inactive = getInactiveLiterals(stage, reach.literals, found.paths, &belowInactive);
            found.paths.insert(found.paths.end(), inactive.begin(), inactive.end());
        }
        if (fixKindHierarchy) {
            ancestorsToGroup = getAncestorsToGroup(stage, found.paths, fields.kind, belowInactive, &uninspected);
        }
        if (fields.specifier && (*fields.specifier == PXR_NS::SdfSpecifierDef)) {
            for (const PXR_NS::SdfPath& path : found.paths) {
                const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
                if (prim && !prim.GetTypeName().IsEmpty()) {
                    definedTyped.push_back(path.GetString());
                }
            }
        }
    }
    const std::vector<PXR_NS::SdfPath>& matches = found.paths;
    if (matches.empty()) {
        *outputScene = upstream;
        setPersistentMessage(eMessageTypeWarning,
                             SceneNodeAuthoring::describeNoMatch(pattern, found, tr("the scene is passed through unchanged").toStdString()));

        return eStatusOK;
    }
    const QString uninspectedWarning = tr("Fix Kind Hierarchy could not inspect %1: below an inactive ancestor a prim has no "
                                          "composed kind, so its ancestors are left as they are unless Kind is set.")
                                           .arg(joinPaths(uninspected));
    if (fields.isEmpty() && ancestorsToGroup.empty()) {
        *outputScene = upstream;
        if (uninspected.empty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, uninspectedWarning.toStdString());
        }

        return eStatusOK;
    }

    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(values.finalize());
    facts.appendBool(fixKindHierarchy);
    facts.appendU64(matches.size());
    for (const PXR_NS::SdfPath& path : matches) {
        facts.appendString(path.GetString());
    }
    facts.appendU64(ancestorsToGroup.size());
    for (const PXR_NS::SdfPath& path : ancestorsToGroup) {
        facts.appendString(path.GetString());
    }
    SceneLayerMemo::AuthorFunc author = [matches, fields, ancestorsToGroup](const SceneLayerEdit& edit,
                                                                            std::string* error) {
        SceneNodeAuthoring::authorLayerMetadata(edit);
        const auto createSpec = [&edit, error](const PXR_NS::SdfPath& path) {
            PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(edit.layer, path);
            if (!spec) {
                *error = tr("USD could not author over %1.").arg(QString::fromStdString(path.GetString())).toStdString();
            }

            return spec;
        };
        for (const PXR_NS::SdfPath& path : ancestorsToGroup) {
            PXR_NS::SdfPrimSpecHandle spec = createSpec(path);
            if (!spec) {
                return false;
            }
            spec->SetKind(PXR_NS::KindTokens->group);
        }
        // Fix Kind Hierarchy alone leaves the configured prims without a spec of the node's.
        const std::vector<PXR_NS::SdfPath> configured = fields.isEmpty() ? std::vector<PXR_NS::SdfPath>() : matches;
        for (const PXR_NS::SdfPath& path : configured) {
            PXR_NS::SdfPrimSpecHandle spec = createSpec(path);
            if (!spec) {
                return false;
            }
            if (fields.specifier) {
                spec->SetSpecifier(*fields.specifier);
            }
            if (fields.kind) {
                spec->SetKind(*fields.kind);
            }
            if (fields.active) {
                spec->SetActive(*fields.active);
            }
            if (fields.instanceable) {
                spec->SetInstanceable(*fields.instanceable);
            }
            if (fields.hidden) {
                spec->SetHidden(*fields.hidden);
            }
            // Dictionary metadata composes key by key, nested dictionaries too, so each top-level
            // entry overrides only the keys it holds.
            for (const auto& entry : fields.assetInfo) {
                spec->SetAssetInfo(entry.first, entry.second);
            }
            for (const auto& entry : fields.customData) {
                spec->SetCustomData(entry.first, entry.second);
            }
        }

        return true;
    };

    // Of the input, the layer reads only the metadata, which prims the pattern matches and the
    // kinds of their ancestors.
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = false;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        return fail();
    }

    QStringList warnings;
    const std::string referenceWarnings = SceneNodeAuthoring::describeReferenceWarnings(found);
    if (!referenceWarnings.empty()) {
        warnings += QString::fromStdString(referenceWarnings);
    }
    if (!belowInactive.empty()) {
        warnings += tr("%1 sit below an inactive ancestor and stay out of traversal until that ancestor is activated; "
                       "Active on the prim itself does not bring it back.")
                        .arg(joinPaths(belowInactive));
        if (fields.specifier && (*fields.specifier == PXR_NS::SdfSpecifierDef)) {
            warnings += tr("Define cannot read the type of %1 below an inactive ancestor; a prim there that has a type keeps it.")
                            .arg(joinPaths(belowInactive));
        }
    }
    if (!uninspected.empty()) {
        warnings += uninspectedWarning;
    }
    if (!definedTyped.empty()) {
        warnings += tr("Define does not change a prim's type: %1 keep their type.").arg(joinPaths(definedTyped));
    }
    if (fields.specifier && (*fields.specifier == PXR_NS::SdfSpecifierClass)) {
        std::vector<std::string> paths;
        for (const PXR_NS::SdfPath& path : matches) {
            paths.push_back(path.GetString());
        }
        warnings += tr("Class turns %1 into classes, which leave the scene: nodes after this one cannot match them, and "
                       "renders do not draw them.")
                        .arg(joinPaths(paths));
    }
    if (warnings.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    }

    return eStatusOK;
} // USDConfigurePrim::renderScene

NATRON_NAMESPACE_EXIT
