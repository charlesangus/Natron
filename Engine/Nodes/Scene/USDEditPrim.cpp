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

#include "USDEditPrim.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SchemaKnobMapper.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {
struct SchemaAttribute {
    SchemaKnobMapper::AttributeKnob description;
    KnobIWPtr knob;
};

// An attribute the node authors, with its knob held for the render.
struct AuthoredAttribute {
    SchemaKnobMapper::AttributeKnob description;
    KnobIPtr knob;
    bool animated = false;
};

// The order of the options of a relationship's mode knob.
enum RelationshipModeEnum {
    eRelationshipModeSet = 0,
    eRelationshipModeAppend,
    eRelationshipModePrepend,
    eRelationshipModeRemove,
    eRelationshipModeBlock
};

struct SchemaRelationship {
    SchemaKnobMapper::RelationshipKnob description;
    std::shared_ptr<PrimSelector> pattern;
    KnobChoiceWPtr mode;
    // Not shared with the prim pattern's: each relationship's pattern is matched on its own.
    std::shared_ptr<PrimPatternCache> matches;
};

// A relationship the node authors, its targets resolved against the input scene.
struct AuthoredRelationship {
    std::string name;
    RelationshipModeEnum mode = eRelationshipModeSet;
    std::vector<PXR_NS::SdfPath> targets;
};

// A relationship whose toggle is on, before its pattern is resolved.
struct PendingRelationship {
    std::string name;
    RelationshipModeEnum mode = eRelationshipModeSet;
    std::string pattern;
    std::shared_ptr<PrimPatternCache> matches;
};

RelationshipModeEnum
getRelationshipMode(const KnobChoicePtr& knob)
{
    const int value = knob ? knob->getValue() : 0;

    return ((value >= (int)eRelationshipModeSet) && (value <= (int)eRelationshipModeBlock)) ? (RelationshipModeEnum)value : eRelationshipModeSet;
}

/**
 * @brief Resolves each pending relationship's pattern against upstream into the targets the node
 * authors. A Set whose pattern selects nothing still authors (no targets); the other modes then
 * author nothing. A union of plain paths is authored whole, a path missing from upstream with a
 * warning, since a relationship may target a prim that does not exist yet.
 **/
bool
resolveRelationships(const std::vector<PendingRelationship>& pending,
                     const ScenePayload& upstream,
                     const SceneEvaluationContext& context,
                     std::vector<AuthoredRelationship>* resolved,
                     std::vector<std::string>* warnings,
                     std::string* errorMessage)
{
    SceneQueryPool::Lease lease;

    for (const PendingRelationship& relationship : pending) {
        AuthoredRelationship authored;
        authored.name = relationship.name;
        authored.mode = relationship.mode;
        if (relationship.mode == eRelationshipModeBlock) {
            resolved->push_back(authored);
            continue;
        }
        if (PrimSelector::isBlank(relationship.pattern)) {
            if (relationship.mode == eRelationshipModeSet) {
                resolved->push_back(authored);
            }
            continue;
        }
        PrimSelector::Reach reach;
        if (!PrimSelector::getReach(relationship.pattern, &reach, errorMessage)) {
            *errorMessage = EffectInstance::tr("%1: %2").arg(QString::fromStdString(relationship.name)).arg(QString::fromStdString(*errorMessage)).toStdString();

            return false;
        }
        SceneNodeAuthoring::PatternMatches found;
        if (!upstream.isEmpty()
            && !SceneNodeAuthoring::matchPattern(relationship.matches.get(), upstream, relationship.pattern, context, 0, SceneNodeAuthoring::PatternFilter(), &lease, &found, errorMessage)) {
            return false;
        }
        if (reach.literalOnly) {
            for (const std::string& literal : reach.literals) {
                const PXR_NS::SdfPath path(literal);
                if (std::find(authored.targets.begin(), authored.targets.end(), path) != authored.targets.end()) {
                    continue;
                }
                authored.targets.push_back(path);
                if (std::find(found.paths.begin(), found.paths.end(), path) == found.paths.end()) {
                    warnings->push_back(EffectInstance::tr("%1 does not exist in the input scene; %2 targets it anyway.")
                                            .arg(QString::fromStdString(literal))
                                            .arg(QString::fromStdString(relationship.name))
                                            .toStdString());
                }
            }
            resolved->push_back(authored);
            continue;
        }
        authored.targets = found.paths;
        if (authored.targets.empty()) {
            if (relationship.mode != eRelationshipModeSet) {
                continue;
            }
            warnings->push_back(SceneNodeAuthoring::describeNoMatch(relationship.pattern, found,
                                                                    EffectInstance::tr("%1 is set to no targets")
                                                                        .arg(QString::fromStdString(relationship.name))
                                                                        .toStdString()));
        }
        resolved->push_back(authored);
    }

    return true;
} // resolveRelationships

void
appendRelationshipFacts(const std::vector<AuthoredRelationship>& relationships,
                        ContentHasher* facts)
{
    facts->appendU64(relationships.size());
    for (const AuthoredRelationship& relationship : relationships) {
        facts->appendString(relationship.name);
        facts->appendU64((U64)relationship.mode);
        facts->appendU64(relationship.targets.size());
        for (const PXR_NS::SdfPath& target : relationship.targets) {
            facts->appendString(target.GetString());
        }
    }
}

bool
authorRelationship(const PXR_NS::UsdPrim& prim,
                   const AuthoredRelationship& relationship)
{
    const PXR_NS::UsdRelationship usdRelationship = prim.CreateRelationship(PXR_NS::TfToken(relationship.name), false);

    if (!usdRelationship) {
        return false;
    }
    switch (relationship.mode) {
    case eRelationshipModeSet:
        return usdRelationship.SetTargets(relationship.targets);
    case eRelationshipModeAppend:
        for (const PXR_NS::SdfPath& target : relationship.targets) {
            if (!usdRelationship.AddTarget(target, PXR_NS::UsdListPositionBackOfAppendList)) {
                return false;
            }
        }

        return true;
    case eRelationshipModePrepend:
        // Each target goes to the front, so the last goes first to keep the pattern's order.
        for (std::vector<PXR_NS::SdfPath>::const_reverse_iterator it = relationship.targets.rbegin(); it != relationship.targets.rend(); ++it) {
            if (!usdRelationship.AddTarget(*it, PXR_NS::UsdListPositionFrontOfPrependList)) {
                return false;
            }
        }

        return true;
    case eRelationshipModeRemove:
        for (const PXR_NS::SdfPath& target : relationship.targets) {
            if (!usdRelationship.RemoveTarget(target)) {
                return false;
            }
        }

        return true;
    case eRelationshipModeBlock:
        return usdRelationship.SetTargets(PXR_NS::SdfPathVector());
    }

    return false;
}

bool
isApiSchema(const SchemaKnobMapper::SchemaEntry& entry)
{
    return (entry.kind == SchemaKnobMapper::eSchemaKindSingleApplyAPI) || (entry.kind == SchemaKnobMapper::eSchemaKindMultipleApplyAPI);
}

// Applies the schema to prim when it is an API schema, then authors attributes and relationships on it.
bool
authorPrim(const PXR_NS::UsdPrim& prim,
           const SchemaKnobMapper::SchemaEntry& schema,
           const std::string& instanceName,
           const std::vector<AuthoredAttribute>& attributes,
           const std::vector<AuthoredRelationship>& relationships,
           const SceneLayerEdit& edit,
           std::string* errorMessage)
{
    const QString primPath = QString::fromStdString(prim.GetPath().GetString());

    if (isApiSchema(schema)) {
        const PXR_NS::TfToken identifier(schema.identifier);
        const bool applied = (schema.kind == SchemaKnobMapper::eSchemaKindMultipleApplyAPI) ? prim.ApplyAPI(identifier, PXR_NS::TfToken(instanceName)) : prim.ApplyAPI(identifier);
        if (!applied) {
            *errorMessage = EffectInstance::tr("USD could not apply %1 to %2.").arg(QString::fromStdString(schema.identifier)).arg(primPath).toStdString();

            return false;
        }
    }
    for (const AuthoredAttribute& attribute : attributes) {
        const std::string name = SchemaKnobMapper::getAttributeName(attribute.description, instanceName);
        const PXR_NS::SdfVariability variability = attribute.description.uniform ? PXR_NS::SdfVariabilityUniform : PXR_NS::SdfVariabilityVarying;
        const PXR_NS::UsdAttribute usdAttribute = prim.CreateAttribute(PXR_NS::TfToken(name), SchemaKnobMapper::getValueTypeName(attribute.description), false, variability);
        const SchemaKnobMapper::AttributeKnob& description = attribute.description;
        const KnobIPtr& knob = attribute.knob;
        const bool ok = SceneNodeAuthoring::authorValue(usdAttribute, edit, attribute.animated, [&description, &knob](double frame) {
            return SchemaKnobMapper::getValue(description, knob, frame);
        });
        if (!ok) {
            *errorMessage = EffectInstance::tr("USD could not author %1 on %2.").arg(QString::fromStdString(name)).arg(primPath).toStdString();

            return false;
        }
    }
    for (const AuthoredRelationship& relationship : relationships) {
        if (!authorRelationship(prim, relationship)) {
            *errorMessage = EffectInstance::tr("USD could not author %1 on %2.").arg(QString::fromStdString(relationship.name)).arg(primPath).toStdString();

            return false;
        }
    }

    return true;
}
} // anonymous namespace

struct USDEditPrim::Implementation {
    PrimSelector primPattern;
    PrimPatternCache matches;
    KnobChoiceWPtr mode;
    KnobStringWPtr primPath;
    KnobChoiceWPtr schema;
    KnobStringWPtr instanceName;
    KnobStringWPtr unsupported;
    KnobPageWPtr attributesPage;
    AuthoredKnobSet authored;
    std::atomic<bool> guiRefreshPending { false };

    // What the attribute knobs were built from; written on the main thread, read by renders.
    mutable std::mutex lock;
    std::string builtSchema;
    SchemaKnobMapper::SchemaEntry builtEntry;
    std::vector<SchemaAttribute> attributes;
    std::vector<SchemaRelationship> relationships;
};

USDEditPrim::USDEditPrim(NodePtr node)
    : NativeEffectBase(node)
    , _imp(new Implementation)
{
}

USDEditPrim::~USDEditPrim()
{
}

const NodeSpec*
USDEditPrim::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

std::string
USDEditPrim::getBuiltSchema() const
{
    std::lock_guard<std::mutex> l(_imp->lock);

    return _imp->builtSchema;
}

void
USDEditPrim::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_imp->primPath.lock(), getSceneNodeDefaultPrimPath(this, "Prim"));
}

void
USDEditPrim::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Mode"));
    mode->setName(kUSDEditPrimParamMode);
    mode->setHintToolTip(tr("Whether the node edits prims of the input scene or defines one."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("edit", tr("Edit").toStdString(),
                                       tr("Overrides the prims the prim pattern selects in the input scene.").toStdString()));
        options.push_back(ChoiceOption("define", tr("Define").toStdString(),
                                       tr("Defines the prim at the prim path, of the schema's type, and its missing ancestors as "
                                          "Xforms.")
                                           .toStdString()));
        mode->populateChoices(options);
    }
    mode->setDefaultValue((int)eModeEdit);
    mode->setAnimationEnabled(false);
    page->addKnob(mode);
    _imp->mode = mode;

    _imp->primPattern.create(this, page, kUSDEditPrimParamPrimPattern, tr("Prim Pattern"), tr("The prims to edit."));
    _imp->primPath = createScenePrimPathKnob(this, page, getSceneNodeDefaultPrimPath(this, "Prim"), tr("The path of the prim the node defines."));

    KnobChoicePtr schema = createKnob<KnobChoice>(tr("Schema"));
    schema->setName(kUSDEditPrimParamSchema);
    schema->setHintToolTip(tr("The USD schema whose attributes the node sets, by the module that provides it. A typed schema "
                              "(Camera, Mesh, SphereLight) is a prim's type, which Define gives the prim; an API schema "
                              "(CollectionAPI, LightAPI) is applied to every prim the node authors."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption(kUSDEditPrimSchemaNone, tr("None").toStdString(),
                                       tr("No schema: Define defines a typeless prim.").toStdString()));
        for (const SchemaKnobMapper::SchemaEntry& entry : SchemaKnobMapper::listSchemas()) {
            options.push_back(ChoiceOption(entry.identifier, entry.group + "/" + entry.identifier, std::string()));
        }
        schema->populateChoices(options);
    }
    schema->setCascading(true);
    schema->setDefaultValue(0);
    schema->setAnimationEnabled(false);
    page->addKnob(schema);
    _imp->schema = schema;

    KnobStringPtr instanceName = createKnob<KnobString>(tr("Instance Name"));
    instanceName->setName(kUSDEditPrimParamInstanceName);
    instanceName->setHintToolTip(tr("For a schema applied several times to a prim (CollectionAPI), the name of the instance the "
                                    "node applies and sets, as in collection:<name>:includeRoot."));
    instanceName->setAnimationEnabled(false);
    page->addKnob(instanceName);
    _imp->instanceName = instanceName;

    KnobStringPtr unsupported = createKnob<KnobString>(tr("Unsupported Attributes"));
    unsupported->setName(kUSDEditPrimParamUnsupported);
    unsupported->setHintToolTip(tr("The schema's attributes no knob can set: arrays, matrices and the like."));
    unsupported->setAnimationEnabled(false);
    unsupported->setAsLabel();
    unsupported->setEvaluateOnChange(false);
    unsupported->setIsPersistent(false);
    page->addKnob(unsupported);
    _imp->unsupported = unsupported;

    _imp->attributesPage = createKnob<KnobPage>(tr("Attributes"));

    refreshVisibility();
} // USDEditPrim::initializeKnobs

USDEditPrim::ModeEnum
USDEditPrim::getMode() const
{
    KnobChoicePtr mode = _imp->mode.lock();

    return (mode && (mode->getValue() == (int)eModeDefine)) ? eModeDefine : eModeEdit;
}

std::string
USDEditPrim::getSelectedSchema() const
{
    KnobChoicePtr schema = _imp->schema.lock();

    if (!schema) {
        return std::string();
    }
    const std::string id = schema->getActiveEntry().id;

    return (id == kUSDEditPrimSchemaNone) ? std::string() : id;
}

void
USDEditPrim::refreshVisibility()
{
    const bool define = (getMode() == eModeDefine);
    SchemaKnobMapper::SchemaEntry entry;
    {
        std::lock_guard<std::mutex> l(_imp->lock);
        entry = _imp->builtEntry;
    }
    const bool multipleApply = !getBuiltSchema().empty() && (entry.kind == SchemaKnobMapper::eSchemaKindMultipleApplyAPI);
    KnobStringPtr unsupported = _imp->unsupported.lock();

    setSceneKnobSecret(_imp->primPattern.getKnob(), define);
    setSceneKnobSecret(_imp->primPath.lock(), !define);
    setSceneKnobSecret(_imp->instanceName.lock(), !multipleApply);
    if (unsupported) {
        setSceneKnobSecret(unsupported, unsupported->getValue().empty());
    }
}

void
USDEditPrim::rebuildSchemaKnobs()
{
    const std::string selected = getSelectedSchema();

    if (selected == getBuiltSchema()) {
        return;
    }
    SchemaKnobMapper::SchemaDescription description;
    std::string error;
    if (!selected.empty() && !SchemaKnobMapper::describeSchema(selected, &description, &error)) {
        description = SchemaKnobMapper::SchemaDescription();
    }

    std::vector<SchemaRelationship> oldRelationships;
    {
        std::lock_guard<std::mutex> l(_imp->lock);
        oldRelationships.swap(_imp->relationships);
    }
    for (const SchemaRelationship& relationship : oldRelationships) {
        KnobChoicePtr modeKnob = relationship.mode.lock();
        if (modeKnob) {
            deleteKnob(modeKnob.get(), false);
        }
    }
    _imp->authored.deleteAll(this);
    KnobPagePtr page = _imp->attributesPage.lock();
    std::vector<SchemaAttribute> attributes;
    std::vector<std::string> skipped = description.unsupported;
    for (const SchemaKnobMapper::AttributeKnob& attribute : description.knobs) {
        std::string scriptName = SchemaKnobMapper::getKnobScriptName(attribute);
        if (getKnobByName(scriptName)) {
            scriptName = "usd_" + scriptName;
        }
        KnobIPtr knob = (page && !getKnobByName(scriptName)) ? SchemaKnobMapper::createKnob(this, attribute, scriptName) : KnobIPtr();
        if (!knob) {
            skipped.push_back(attribute.name);
            continue;
        }
        _imp->authored.add(this, page, knob);
        SchemaAttribute entry;
        entry.description = attribute;
        entry.knob = knob;
        attributes.push_back(entry);
    }
    std::vector<SchemaRelationship> relationships;
    for (const SchemaKnobMapper::RelationshipKnob& relationship : description.relationships) {
        std::string scriptName = SchemaKnobMapper::getRelationshipScriptName(relationship);
        if (getKnobByName(scriptName) || getKnobByName(scriptName + kUSDEditPrimRelationshipModeSuffix)) {
            scriptName = "usd_" + scriptName;
        }
        const std::string modeName = scriptName + kUSDEditPrimRelationshipModeSuffix;
        if (!page || getKnobByName(scriptName) || getKnobByName(modeName)) {
            skipped.push_back(relationship.name);
            continue;
        }
        SchemaRelationship entry;
        entry.description = relationship;
        entry.pattern = std::make_shared<PrimSelector>();
        entry.matches = std::make_shared<PrimPatternCache>();
        QString purpose = tr("The prims the relationship %1 targets, which the mode beside it sets, adds or removes.").arg(QString::fromStdString(relationship.name));
        if (!relationship.documentation.empty()) {
            purpose += QLatin1Char(' ') + QString::fromStdString(relationship.documentation);
        }
        KnobStringPtr patternKnob = entry.pattern->createDetached(this, scriptName, QString::fromStdString(SchemaKnobMapper::getKnobLabel(scriptName)), purpose);
        _imp->authored.add(this, page, patternKnob);

        KnobChoicePtr modeKnob = createKnob<KnobChoice>(QString::fromStdString(SchemaKnobMapper::getKnobLabel(modeName)));
        modeKnob->setName(modeName);
        modeKnob->setHintToolTip(tr("How the node writes the targets of %1. Changing the mode turns the relationship's toggle on.")
                                     .arg(QString::fromStdString(relationship.name)));
        {
            std::vector<ChoiceOption> options;
            options.push_back(ChoiceOption("set", tr("Set").toStdString(),
                                           tr("The prims the pattern selects become the targets, replacing the input's. A blank "
                                              "pattern, or one that selects nothing, sets no targets.")
                                               .toStdString()));
            options.push_back(ChoiceOption("append", tr("Append").toStdString(),
                                           tr("Adds the prims the pattern selects after the input's targets.").toStdString()));
            options.push_back(ChoiceOption("prepend", tr("Prepend").toStdString(),
                                           tr("Adds the prims the pattern selects before the input's targets.").toStdString()));
            options.push_back(ChoiceOption("remove", tr("Remove").toStdString(),
                                           tr("Takes the prims the pattern selects out of the input's targets.").toStdString()));
            options.push_back(ChoiceOption("block", tr("Block").toStdString(),
                                           tr("The relationship targets nothing, whatever the input says; the pattern is not "
                                              "used.")
                                               .toStdString()));
            modeKnob->populateChoices(options);
        }
        modeKnob->setDefaultValue((int)eRelationshipModeSet);
        modeKnob->setAnimationEnabled(false);
        page->addKnob(modeKnob);
        entry.mode = modeKnob;
        relationships.push_back(entry);
    }
    {
        std::lock_guard<std::mutex> l(_imp->lock);
        _imp->builtSchema = selected;
        _imp->builtEntry = description.schema;
        _imp->attributes = attributes;
        _imp->relationships = relationships;
    }

    KnobStringPtr unsupported = _imp->unsupported.lock();
    if (unsupported) {
        std::string text;
        for (const std::string& name : skipped) {
            text += (text.empty() ? std::string() : std::string(", ")) + name;
        }
        if (!text.empty()) {
            text = tr("Not settable here: %1").arg(QString::fromStdString(text)).toStdString();
        }
        unsupported->setValue(text);
    }

    // Deferred: the knob that triggered the rebuild may be the one whose GUI is being edited.
    if (qApp && !_imp->guiRefreshPending.exchange(true)) {
        NodeWPtr weakNode = getNode();
        QMetaObject::invokeMethod(qApp, [weakNode]() {
            NodePtr node = weakNode.lock();
            USDEditPrim* effect = node ? dynamic_cast<USDEditPrim*>( node->getEffectInstance().get() ) : NULL;
            if (!effect) {
                return;
            }
            effect->_imp->guiRefreshPending.store(false);
            effect->recreateKnobs(true); }, Qt::QueuedConnection);
    }
} // USDEditPrim::rebuildSchemaKnobs

bool
USDEditPrim::knobChanged(KnobI* k,
                         ValueChangedReasonEnum reason,
                         ViewSpec /*view*/,
                         double /*time*/,
                         bool /*originatedFromMainThread*/)
{
    KnobChoicePtr schema = _imp->schema.lock();
    KnobChoicePtr mode = _imp->mode.lock();

    if (schema && (k == schema.get())) {
        rebuildSchemaKnobs();
        refreshVisibility();

        return true;
    }
    if (mode && (k == mode.get())) {
        refreshVisibility();

        return true;
    }
    std::vector<SchemaRelationship> relationships;
    {
        std::lock_guard<std::mutex> l(_imp->lock);
        relationships = _imp->relationships;
    }
    for (const SchemaRelationship& relationship : relationships) {
        KnobChoicePtr modeKnob = relationship.mode.lock();
        if (!modeKnob || (k != modeKnob.get())) {
            continue;
        }
        const bool edited = (reason == eValueChangedReasonUserEdited) || (reason == eValueChangedReasonNatronGuiEdited) || (reason == eValueChangedReasonNatronInternalEdited);
        AppInstancePtr app = getApp();
        ProjectPtr project = app ? app->getProject() : ProjectPtr();
        const bool restoring = getNode()->isRestoringKnobs() || (project && project->isLoadingProject());
        KnobBoolPtr companion = _imp->authored.getCompanion(relationship.pattern->getKnob().get());
        if (edited && !restoring && companion && !companion->getValue()) {
            companion->setValue(true);
        }

        return true;
    }

    return _imp->authored.onKnobChanged(k, reason);
}

// Builds the saved schema's knobs before the saved values load, so the node never rebuilds in the
// middle of the load.
void
USDEditPrim::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    KnobChoicePtr schema = _imp->schema.lock();

    if (!serialization || !schema) {
        return;
    }
    for (const Serialization::KnobSerialization& saved : serialization->knobs) {
        if (saved.name != kUSDEditPrimParamSchema) {
            continue;
        }
        // A project file saves a choice by its option id, which completing the serialization reads.
        const Serialization::KnobSerialization knob = completeKnobSerializationForKnob(*schema, saved);
        if (knob.choiceOptionID && !knob.choiceOptionID->empty()) {
            schema->setValueFromID(*knob.choiceOptionID, 0);
            rebuildSchemaKnobs();
            refreshVisibility();
            break;
        }
    }
}

void
USDEditPrim::onKnobsLoaded()
{
    rebuildSchemaKnobs();
    refreshVisibility();
}

StatusEnum
USDEditPrim::renderScene(const SceneRenderActionArgs& args,
                         ScenePayload* outputScene,
                         std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    const ModeEnum mode = getMode();
    SchemaKnobMapper::SchemaEntry schema;
    std::vector<SchemaAttribute> built;
    std::vector<SchemaRelationship> builtRelationships;
    bool hasSchema = false;
    {
        std::lock_guard<std::mutex> l(_imp->lock);
        hasSchema = !_imp->builtSchema.empty();
        schema = _imp->builtEntry;
        built = _imp->attributes;
        builtRelationships = _imp->relationships;
    }
    const bool applies = hasSchema && isApiSchema(schema);
    KnobStringPtr instanceKnob = _imp->instanceName.lock();
    const std::string instanceName = (hasSchema && (schema.kind == SchemaKnobMapper::eSchemaKindMultipleApplyAPI) && instanceKnob) ? instanceKnob->getValue() : std::string();

    if (hasSchema && (schema.kind == SchemaKnobMapper::eSchemaKindMultipleApplyAPI) && !PXR_NS::SdfPath::IsValidIdentifier(instanceName)) {
        *errorMessage = tr("%1 is applied by instance: set the instance name to an identifier (letters, digits and "
                           "underscores).")
                            .arg(QString::fromStdString(schema.identifier))
                            .toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    std::vector<AuthoredAttribute> attributes;
    std::vector<PendingRelationship> pending;
    {
        std::map<KnobI*, const SchemaAttribute*> byKnob;
        std::map<KnobI*, const SchemaRelationship*> relationshipByKnob;
        std::vector<KnobIPtr> held;
        for (const SchemaAttribute& attribute : built) {
            KnobIPtr knob = attribute.knob.lock();
            if (knob) {
                byKnob[knob.get()] = &attribute;
                held.push_back(knob);
            }
        }
        for (const SchemaRelationship& relationship : builtRelationships) {
            KnobIPtr knob = relationship.pattern->getKnob();
            if (knob) {
                relationshipByKnob[knob.get()] = &relationship;
                held.push_back(knob);
            }
        }
        _imp->authored.forEachAuthored([&byKnob, &relationshipByKnob, &attributes, &pending, &instanceName](const KnobIPtr& knob) {
            std::map<KnobI*, const SchemaRelationship*>::const_iterator relationship = relationshipByKnob.find(knob.get());
            if (relationship != relationshipByKnob.end()) {
                PendingRelationship entry;
                entry.name = SchemaKnobMapper::getRelationshipName(relationship->second->description, instanceName);
                entry.mode = getRelationshipMode(relationship->second->mode.lock());
                entry.pattern = relationship->second->pattern->getExpression();
                entry.matches = relationship->second->matches;
                pending.push_back(entry);

                return;
            }
            std::map<KnobI*, const SchemaAttribute*>::const_iterator found = byKnob.find(knob.get());
            if (found == byKnob.end()) {
                return;
            }
            AuthoredAttribute attribute;
            attribute.description = found->second->description;
            attribute.knob = knob;
            attribute.animated = !attribute.description.uniform && SceneNodeAuthoring::isAnimated(knob);
            attributes.push_back(attribute);
        });
    }

    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    SceneLayerMemo::AuthorFunc author;
    std::vector<AuthoredRelationship> relationships;
    std::vector<std::string> warnings;

    if (mode == eModeEdit) {
        const std::string pattern = _imp->primPattern.getExpression();
        if (!PrimSelector::validate(pattern, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        std::vector<PXR_NS::SdfPath> matches;
        SceneNodeAuthoring::PatternMatches found;
        if (!upstream.isEmpty() && !PrimSelector::isBlank(pattern) && (applies || !attributes.empty() || !pending.empty())) {
            SceneQueryPool::Lease lease;
            if (!SceneNodeAuthoring::matchPattern(&_imp->matches, upstream, pattern, args.context, 0, SceneNodeAuthoring::PatternFilter(), &lease, &found, errorMessage)) {
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            matches = found.paths;
            if (matches.empty()) {
                *outputScene = upstream;
                setPersistentMessage(eMessageTypeWarning,
                                     SceneNodeAuthoring::describeNoMatch(pattern, found, tr("the scene is passed through unchanged").toStdString()));

                return eStatusOK;
            }
        }
        if (matches.empty()) {
            *outputScene = upstream;
            clearPersistentMessage(false);

            return eStatusOK;
        }
        facts.appendU64(matches.size());
        for (const PXR_NS::SdfPath& path : matches) {
            facts.appendString(path.GetString());
        }
        if (!resolveRelationships(pending, upstream, args.context, &relationships, &warnings, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        appendRelationshipFacts(relationships, &facts);
        author = [matches, schema, applies, instanceName, attributes, relationships](const SceneLayerEdit& edit,
                                                                                     std::string* error) {
            PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
            if (!stage) {
                if (error->empty()) {
                    *error = tr("USD could not open the node's layer.").toStdString();
                }

                return false;
            }
            for (const PXR_NS::SdfPath& path : matches) {
                PXR_NS::UsdPrim prim = stage->OverridePrim(path);
                if (!prim) {
                    *error = tr("USD could not author over %1.").arg(QString::fromStdString(path.GetString())).toStdString();

                    return false;
                }
                if (!authorPrim(prim, applies ? schema : SchemaKnobMapper::SchemaEntry(), instanceName, attributes, relationships, edit, error)) {
                    return false;
                }
            }

            return true;
        };
    } else {
        PXR_NS::SdfPath path;
        if (!SceneNodeAuthoring::getPrimPath(_imp->primPath.lock(), &path, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (hasSchema && (schema.kind == SchemaKnobMapper::eSchemaKindAbstractTyped)) {
            *errorMessage = tr("%1 is an abstract schema, which no prim can have as its type: pick a concrete type or an "
                               "API schema to define a prim.")
                                .arg(QString::fromStdString(schema.identifier))
                                .toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        // The ancestors the input scene lacks or only overs are defined, as Xforms unless the input
        // gives them a type; the others are left alone.
        std::vector<PXR_NS::SdfPath> ancestors;
        for (PXR_NS::SdfPath parent = path.GetParentPath(); !parent.IsEmpty() && !parent.IsAbsoluteRootPath(); parent = parent.GetParentPath()) {
            ancestors.insert(ancestors.begin(), parent);
        }
        std::vector<PXR_NS::SdfPath> missing = ancestors;
        std::vector<bool> missingTyped(ancestors.size(), false);
        if (!upstream.isEmpty() && !ancestors.empty()) {
            // The ancestors are looked at in the stage whatever the viewer loads, and the reach
            // makes a payload load that changes them evaluate the node again.
            const std::string pathString = path.GetString();
            if (args.context.reach) {
                args.context.reach->add({ pathString });
            }
            SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(upstream, SceneLoadSet::withPaths(args.context.loadSet, { pathString }), errorMessage);
            PXR_NS::UsdStageRefPtr stage = lease.getStage();
            if (!stage) {
                if (errorMessage->empty()) {
                    *errorMessage = tr("USD could not compose the input scene.").toStdString();
                }
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            missing.clear();
            missingTyped.clear();
            for (const PXR_NS::SdfPath& ancestor : ancestors) {
                const PXR_NS::UsdPrim ancestorPrim = stage->GetPrimAtPath(ancestor);
                if (!ancestorPrim || !ancestorPrim.IsDefined()) {
                    missing.push_back(ancestor);
                    missingTyped.push_back(ancestorPrim && !ancestorPrim.GetTypeName().IsEmpty());
                }
            }
        }
        facts.appendU64(missing.size());
        for (std::size_t i = 0; i < missing.size(); ++i) {
            facts.appendString(missing[i].GetString());
            facts.appendBool(missingTyped[i]);
        }
        if (!resolveRelationships(pending, upstream, args.context, &relationships, &warnings, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        appendRelationshipFacts(relationships, &facts);
        const bool typed = hasSchema && (schema.kind == SchemaKnobMapper::eSchemaKindConcreteTyped);
        author = [path, missing, missingTyped, schema, typed, applies, instanceName, attributes, relationships](const SceneLayerEdit& edit,
                                                                                                                std::string* error) {
            PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
            if (!stage) {
                if (error->empty()) {
                    *error = tr("USD could not open the node's layer.").toStdString();
                }

                return false;
            }
            // Ancestors the input has are left as overs, so the prim's type is the node's only
            // opinion on them.
            PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(edit.layer, path);
            if (!spec) {
                *error = tr("USD could not define %1.").arg(QString::fromStdString(path.GetString())).toStdString();

                return false;
            }
            spec->SetSpecifier(PXR_NS::SdfSpecifierDef);
            if (typed) {
                spec->SetTypeName(schema.identifier);
            }
            for (std::size_t i = 0; i < missing.size(); ++i) {
                PXR_NS::SdfPrimSpecHandle ancestorSpec = edit.layer->GetPrimAtPath(missing[i]);
                if (ancestorSpec) {
                    ancestorSpec->SetSpecifier(PXR_NS::SdfSpecifierDef);
                    if (!missingTyped[i]) {
                        ancestorSpec->SetTypeName("Xform");
                    }
                }
            }
            PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            if (!prim) {
                *error = tr("USD could not define %1.").arg(QString::fromStdString(path.GetString())).toStdString();

                return false;
            }

            return authorPrim(prim, applies ? schema : SchemaKnobMapper::SchemaEntry(), instanceName, attributes, relationships, edit, error);
        };
    }

    // Of the input, the layer reads only the metadata and the prims it edits or the ancestors it
    // defines: an edit upstream that keeps them re-stacks the layer without authoring it again.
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
} // USDEditPrim::renderScene

NATRON_NAMESPACE_EXIT
