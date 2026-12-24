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

#include "USDAssignPrototypes.h"

#include <algorithm>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/InstanceSelector.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"

NATRON_NAMESPACE_ENTER

namespace {
// The viewers and renders whose reads are kept at once.
const std::size_t kReadCacheEntries = 4;

const char* const kPrototypesScopeName = "Prototypes";

template <typename T>
struct TimedValue {
    T value;
    // Empty when value holds at every time.
    std::vector<std::pair<double, T>> samples;
};

struct InstancerEdit {
    PXR_NS::SdfPath instancer;
    // The prototype appended to the instancer's prototypes; empty when an existing one is used.
    PXR_NS::SdfPath newPrototype;
    bool definesPrototypesScope = false;
    // Where the source's visibility is authored back, so that hiding the source leaves it visible.
    PXR_NS::SdfPath restoredVisibilityPrim;
    TimedValue<PXR_NS::VtIntArray> protoIndices;
};

struct NativeEdit {
    PXR_NS::SdfPath prim;
    // Explicit lists, authored over whatever the prim composed before.
    std::vector<PXR_NS::SdfReference> references;
    std::vector<PXR_NS::SdfPayload> payloads;
    bool restoresVisibility = false;
};

struct AssignmentPlan {
    // The new prototype's reference, when Replace With is Primitives. For the Prototype Source
    // input, the asset path is left for the author to fill with its stack layer.
    bool referencesSecondInput = false;
    PXR_NS::SdfReference reference;
    std::vector<InstancerEdit> instancers;
    std::vector<NativeEdit> natives;
    bool hidesSource = false;
    PXR_NS::SdfPath source;
    TimedValue<PXR_NS::TfToken> sourceVisibility;
    bool usesFrames = false;
    std::vector<std::string> warnings;
    U64 digest = 0;
    // What SceneEvaluationContext::reach takes.
    std::vector<std::string> loadReach;
};

typedef std::shared_ptr<const AssignmentPlan> AssignmentPlanPtr;

std::string
anchorAssetPath(const PXR_NS::SdfLayerHandle& layer,
                const std::string& assetPath)
{
    if (assetPath.empty() || !layer) {
        return assetPath;
    }

    return PXR_NS::SdfComputeAssetPathRelativeToLayer(layer, assetPath);
}

// The references or payloads prim's own layer stack gives it, asset paths anchored, as a layer
// above it would see them: what an arc across another arc brings is not among them.
template <typename Item>
std::vector<Item>
getLocalArcs(const PXR_NS::UsdStageRefPtr& stage,
             const PXR_NS::UsdPrim& prim,
             const PXR_NS::TfToken& field)
{
    std::vector<Item> items;
    const PXR_NS::SdfPrimSpecHandleVector stack = prim.GetPrimStack();

    for (PXR_NS::SdfPrimSpecHandleVector::const_reverse_iterator it = stack.rbegin(); it != stack.rend(); ++it) {
        const PXR_NS::SdfPrimSpecHandle& spec = *it;
        if (!spec || (spec->GetPath() != prim.GetPath()) || !stage->HasLocalLayer(spec->GetLayer())) {
            continue;
        }
        const PXR_NS::VtValue value = spec->GetInfo(field);
        if (!value.IsHolding<PXR_NS::SdfListOp<Item>>()) {
            continue;
        }
        PXR_NS::SdfListOp<Item> op = value.UncheckedGet<PXR_NS::SdfListOp<Item>>();
        const PXR_NS::SdfLayerHandle layer = spec->GetLayer();
        op.ModifyOperations([&layer](const Item& item) -> std::optional<Item> {
            Item anchored = item;
            anchored.SetAssetPath(anchorAssetPath(layer, item.GetAssetPath()));

            return anchored;
        });
        op.ApplyOperations(&items);
    }

    return items;
}

// Whether a layer of the stage's own layer stack has an opinion on attribute.
bool
hasLocalOpinion(const PXR_NS::UsdStageRefPtr& stage,
                const PXR_NS::UsdAttribute& attribute)
{
    if (!attribute) {
        return false;
    }
    for (const PXR_NS::SdfPropertySpecHandle& spec : attribute.GetPropertyStack(PXR_NS::UsdTimeCode::Default())) {
        if (spec && (spec->GetPath() == attribute.GetPath()) && stage->HasLocalLayer(spec->GetLayer())) {
            return true;
        }
    }

    return false;
}

template <typename T>
TimedValue<T>
readTimed(const std::vector<double>& times,
          const std::function<T(double)>& valueAt)
{
    TimedValue<T> timed;

    timed.value = valueAt(times.front());
    bool varies = false;
    std::vector<std::pair<double, T>> samples;
    for (double time : times) {
        samples.push_back(std::make_pair(time, valueAt(time)));
        varies = varies || (samples.back().second != timed.value);
    }
    if (varies) {
        timed.samples.swap(samples);
    }

    return timed;
}

PXR_NS::TfToken
getVisibility(const PXR_NS::UsdPrim& prim,
              double time)
{
    PXR_NS::TfToken visibility = PXR_NS::UsdGeomTokens->inherited;
    const PXR_NS::UsdAttribute attribute = prim.GetAttribute(PXR_NS::UsdGeomTokens->visibility);

    if (attribute) {
        attribute.Get(&visibility, PXR_NS::UsdTimeCode(time));
    }

    return visibility;
}

void
appendReference(const PXR_NS::SdfReference& reference,
                ContentHasher* hasher)
{
    hasher->appendString(reference.GetAssetPath());
    hasher->appendString(reference.GetPrimPath().GetString());
    hasher->appendDouble(reference.GetLayerOffset().GetOffset());
    hasher->appendDouble(reference.GetLayerOffset().GetScale());
}

void
appendIntArray(const PXR_NS::VtIntArray& values,
               ContentHasher* hasher)
{
    hasher->appendU64(values.size());
    if (!values.empty()) {
        hasher->appendBytes(values.cdata(), values.size() * sizeof(int));
    }
}

U64
computeDigest(const AssignmentPlan& plan)
{
    ContentHasher hasher;

    hasher.appendBool(plan.referencesSecondInput);
    appendReference(plan.reference, &hasher);
    hasher.appendU64(plan.instancers.size());
    for (const InstancerEdit& edit : plan.instancers) {
        hasher.appendString(edit.instancer.GetString());
        hasher.appendString(edit.newPrototype.GetString());
        hasher.appendBool(edit.definesPrototypesScope);
        hasher.appendString(edit.restoredVisibilityPrim.GetString());
        appendIntArray(edit.protoIndices.value, &hasher);
        hasher.appendU64(edit.protoIndices.samples.size());
        for (const std::pair<double, PXR_NS::VtIntArray>& sample : edit.protoIndices.samples) {
            hasher.appendDouble(sample.first);
            appendIntArray(sample.second, &hasher);
        }
    }
    hasher.appendU64(plan.natives.size());
    for (const NativeEdit& edit : plan.natives) {
        hasher.appendString(edit.prim.GetString());
        hasher.appendU64(edit.references.size());
        for (const PXR_NS::SdfReference& reference : edit.references) {
            appendReference(reference, &hasher);
        }
        hasher.appendU64(edit.payloads.size());
        for (const PXR_NS::SdfPayload& payload : edit.payloads) {
            hasher.appendString(payload.GetAssetPath());
            hasher.appendString(payload.GetPrimPath().GetString());
            hasher.appendDouble(payload.GetLayerOffset().GetOffset());
            hasher.appendDouble(payload.GetLayerOffset().GetScale());
        }
        hasher.appendBool(edit.restoresVisibility);
    }
    hasher.appendBool(plan.hidesSource);
    hasher.appendString(plan.source.GetString());
    hasher.appendString(plan.sourceVisibility.value.GetString());
    hasher.appendU64(plan.sourceVisibility.samples.size());
    for (const std::pair<double, PXR_NS::TfToken>& sample : plan.sourceVisibility.samples) {
        hasher.appendDouble(sample.first);
        hasher.appendString(sample.second.GetString());
    }

    return hasher.finalize();
}

bool
authorVisibility(const PXR_NS::SdfLayerHandle& layer,
                 const PXR_NS::SdfPath& path,
                 const TimedValue<PXR_NS::TfToken>& visibility)
{
    PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(layer, path);
    if (!spec) {
        return false;
    }
    PXR_NS::SdfAttributeSpecHandle attribute = layer->GetAttributeAtPath(path.AppendProperty(PXR_NS::UsdGeomTokens->visibility));
    if (!attribute) {
        attribute = PXR_NS::SdfAttributeSpec::New(spec, PXR_NS::UsdGeomTokens->visibility.GetString(), PXR_NS::SdfValueTypeNames->Token, PXR_NS::SdfVariabilityVarying);
    }
    if (!attribute) {
        return false;
    }
    if (visibility.samples.empty()) {
        return attribute->SetDefaultValue(PXR_NS::VtValue(visibility.value));
    }
    for (const std::pair<double, PXR_NS::TfToken>& sample : visibility.samples) {
        layer->SetTimeSample(attribute->GetPath(), sample.first, PXR_NS::VtValue(sample.second));
    }

    return true;
}
} // anonymous namespace

struct USDAssignPrototypes::ReadCache {
    std::mutex mutex;
    // Most recently used first.
    std::list<std::pair<U64, AssignmentPlanPtr>> entries;
    U64 readCount = 0;

    AssignmentPlanPtr find(U64 key)
    {
        std::lock_guard<std::mutex> lock(mutex);

        for (std::list<std::pair<U64, AssignmentPlanPtr>>::iterator it = entries.begin(); it != entries.end(); ++it) {
            if (it->first == key) {
                entries.splice(entries.begin(), entries, it);

                return entries.front().second;
            }
        }
        ++readCount;

        return AssignmentPlanPtr();
    }

    void store(U64 key,
               const AssignmentPlanPtr& plan)
    {
        std::lock_guard<std::mutex> lock(mutex);

        entries.push_front(std::make_pair(key, plan));
        if (entries.size() > kReadCacheEntries) {
            entries.pop_back();
        }
    }
};

USDAssignPrototypes::USDAssignPrototypes(NodePtr node)
    : NativeEffectBase(node)
    , _readCache(new ReadCache)
{
}

USDAssignPrototypes::~USDAssignPrototypes()
{
}

U64
USDAssignPrototypes::getReadCount() const
{
    std::lock_guard<std::mutex> lock(_readCache->mutex);

    return _readCache->readCount;
}

const NodeSpec*
USDAssignPrototypes::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDAssignPrototypes::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    const auto addChoice = [this, &page](const QString& label,
                                         const char* name,
                                         const std::vector<ChoiceOption>& options,
                                         int defaultValue,
                                         const QString& toolTip) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->populateChoices(options);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    const auto addInt = [this, &page](const QString& label,
                                      const char* name,
                                      const QString& toolTip) {
        KnobIntPtr knob = createKnob<KnobInt>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(0);
        knob->setMinimum(0);
        knob->setDisplayMinimum(0);
        knob->setDisplayMaximum(10);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    const auto addDouble = [this, &page](const QString& label,
                                         const char* name,
                                         double defaultValue,
                                         double displayMinimum,
                                         double displayMaximum,
                                         const QString& toolTip) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label);
        knob->setName(name);
        knob->setHintToolTip(toolTip);
        knob->setDefaultValue(defaultValue);
        knob->setDisplayMinimum(displayMinimum);
        knob->setDisplayMaximum(displayMaximum);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };

    _type = addChoice(tr("Type"), kUSDAssignPrototypesParamType,
                      { ChoiceOption("pointInstancerByPrototype", tr("Point Instancer - By Prototype").toStdString(),
                                     tr("Switches every instance of the prototype at Prototype Index of the instancers at "
                                        "Instancer Path.")
                                         .toStdString()),
                        ChoiceOption("pointInstancerByInstance", tr("Point Instancer - By Instance").toStdString(),
                                     tr("Switches the point instances Instances names.").toStdString()),
                        ChoiceOption("nativeInstances", tr("Native Instances").toStdString(),
                                     tr("Switches the instanceable prims Instances names, by replacing their references.").toStdString()) },
                      (int)eTypeByPrototype,
                      tr("What is switched to another prototype."));
    _instancerPath.create(this, page, kUSDAssignPrototypesParamInstancerPath, tr("Instancer Path"),
                          tr("The point instancers whose instances of the prototype at Prototype Index switch, such as "
                             "/World/trees, several separated by spaces, or a pattern such as /World/*; other prims a "
                             "pattern matches are skipped."));
    _prototypeIndex = addInt(tr("Prototype Index"), kUSDAssignPrototypesParamPrototypeIndex,
                             tr("The position, from 0, of the prototype in each instancer's prototypes whose instances "
                                "switch. A position the instancer does not have is an error."));
    _instances.create(this, page, kUSDAssignPrototypesParamInstances, tr("Instances"),
                      tr("The instances to switch. For point instances, write the path of the instancer, then their indices "
                         "in angle brackets: /World/inst<3> is one instance, /World/inst<0 2-5> several, and /World/inst<*> "
                         "every one. The first instance is 0, counted at the first frame of the project's frame range and "
                         "followed by its id at other frames. An instancer without angle brackets gives all of its "
                         "instances. For native instances, write the paths of the instanceable prims, or a pattern such as "
                         "/World/tree*, which matches only instanceable prims; a path to another prim is skipped with a "
                         "warning."));
    _instances.getKnob()->setInstanceSelectorHint(true);
    _replaceWith = addChoice(tr("Replace With"), kUSDAssignPrototypesParamReplaceWith,
                             { ChoiceOption("existingPrototype", tr("Existing Prototype").toStdString(),
                                            tr("A prototype the instancer already has, at New Prototype Index. For native "
                                               "instances, what the instance at New Prototype Index among those Instances "
                                               "selects references.")
                                                .toStdString()),
                               ChoiceOption("primitives", tr("Primitives").toStdString(),
                                            tr("A new prototype, referencing the prim Source names.").toStdString()) },
                             (int)eReplaceWithExistingPrototype,
                             tr("What the instances switch to."));
    _newPrototypeIndex = addInt(tr("New Prototype Index"), kUSDAssignPrototypesParamNewPrototypeIndex,
                                tr("When Replace With is Existing Prototype, the position, from 0, of the prototype the "
                                   "instances switch to in each instancer's prototypes. For native instances, the position "
                                   "among the instances Instances selects, in the order written, of the one whose "
                                   "references the others take. A position out of range is an error."));
    _source = addChoice(tr("Source"), kUSDAssignPrototypesParamSource,
                        { ChoiceOption("firstInput", tr("First Input").toStdString(),
                                       tr("The prim at Primitive Path in the Scene input.").toStdString()),
                          ChoiceOption("secondInput", tr("Second Input").toStdString(),
                                       tr("The Prototype Source input, which must have a single root prim.").toStdString()),
                          ChoiceOption("referenceFile", tr("Reference File").toStdString(),
                                       tr("The prim at Primitive Path in Reference File, or its default prim when Primitive "
                                          "Path is empty.")
                                           .toStdString()) },
                        (int)eSourceFirstInput,
                        tr("When Replace With is Primitives, what the new prototype references."));
    KnobFilePtr referenceFile = createKnob<KnobFile>(tr("Reference File"));
    referenceFile->setName(kUSDAssignPrototypesParamReferenceFile);
    referenceFile->setHintToolTip(tr("When Source is Reference File, the USD file (.usd, .usda, .usdc, .usdz) or Alembic file (.abc) "
                                     "the new prototype references. A file that does not resolve leaves the scene unchanged."));
    referenceFile->setFileExtensions({ "usd", "usda", "usdc", "usdz", "abc" });
    referenceFile->setAnimationEnabled(false);
    page->addKnob(referenceFile);
    _referenceFile = referenceFile;

    KnobStringPtr primitivePath = createKnob<KnobString>(tr("Primitive Path"));
    primitivePath->setName(kUSDAssignPrototypesParamPrimitivePath);
    primitivePath->setHintToolTip(tr("When Replace With is Primitives, the prim the new prototype references: of the Scene input "
                                     "when Source is First Input, of Reference File when it is Reference File. It cannot hold "
                                     "an instancer it is assigned to."));
    primitivePath->setPrimPathHint(KnobString::ePrimPathHintPath);
    primitivePath->setAnimationEnabled(false);
    page->addKnob(primitivePath);
    _primitivePath = primitivePath;

    KnobStringPtr prototypeName = createKnob<KnobString>(tr("Prototype Name"));
    prototypeName->setName(kUSDAssignPrototypesParamPrototypeName);
    prototypeName->setHintToolTip(tr("The name of the new prototype, under <instancer>/Prototypes. Leave it empty for the name of "
                                     "the prim it references. A name taken by another prim gets a number after it."));
    prototypeName->setAnimationEnabled(false);
    page->addKnob(prototypeName);
    _prototypeName = prototypeName;

    _frameOffset = addDouble(tr("Frame Offset"), kUSDAssignPrototypesParamFrameOffset, 0., -100., 100.,
                             tr("How many frames later the new prototype's animation plays, without moving that of the other "
                                "instances."));
    _timeScale = addDouble(tr("Time Scale"), kUSDAssignPrototypesParamTimeScale, 1., 0., 4.,
                           tr("How much slower the new prototype's animation plays: 2 plays it at half speed. It must be "
                              "above 0."));
    _modifySourcePrimitive = addChoice(tr("Modify Source Primitive"), kUSDAssignPrototypesParamModifySourcePrimitive,
                                       { ChoiceOption("doNotModify", tr("Do Not Modify Source Primitive").toStdString(),
                                                      tr("Leaves it as it is.").toStdString()),
                                         ChoiceOption("hideSourcePrimitive", tr("Hide Source Primitive").toStdString(),
                                                      tr("Makes it invisible, so that it is only drawn as the instances. "
                                                         "Other prims of the scene that reference it are hidden too.")
                                                          .toStdString()) },
                                       (int)eModifySourcePrimitiveDoNotModify,
                                       tr("When Replace With is Primitives and Source is First Input, what happens to the prim "
                                          "at Primitive Path."));

    refreshEnabledKnobs();
} // USDAssignPrototypes::initializeKnobs

void
USDAssignPrototypes::refreshEnabledKnobs()
{
    KnobChoicePtr type = _type.lock();
    KnobChoicePtr replaceWith = _replaceWith.lock();
    KnobChoicePtr source = _source.lock();
    const int typeValue = type ? type->getValue() : (int)eTypeByPrototype;
    const bool primitives = replaceWith && (replaceWith->getValue() == (int)eReplaceWithPrimitives);
    const int sourceValue = source ? source->getValue() : (int)eSourceFirstInput;
    const std::pair<KnobIPtr, bool> states[] = {
        { _instancerPath.getKnob(), typeValue == (int)eTypeByPrototype },
        { _prototypeIndex.lock(), typeValue == (int)eTypeByPrototype },
        { _instances.getKnob(), typeValue != (int)eTypeByPrototype },
        { _newPrototypeIndex.lock(), !primitives },
        { _source.lock(), primitives },
        { _referenceFile.lock(), primitives && (sourceValue == (int)eSourceReferenceFile) },
        { _primitivePath.lock(), primitives && (sourceValue != (int)eSourceSecondInput) },
        { _prototypeName.lock(), primitives && (typeValue != (int)eTypeNativeInstances) },
        { _frameOffset.lock(), primitives },
        { _timeScale.lock(), primitives },
        { _modifySourcePrimitive.lock(), primitives && (sourceValue == (int)eSourceFirstInput) },
    };

    for (const std::pair<KnobIPtr, bool>& state : states) {
        if (state.first) {
            state.first->setAllDimensionsEnabled(state.second);
        }
    }
}

void
USDAssignPrototypes::onKnobsLoaded()
{
    refreshEnabledKnobs();
}

bool
USDAssignPrototypes::knobChanged(KnobI* k,
                                 ValueChangedReasonEnum /*reason*/,
                                 ViewSpec /*view*/,
                                 double /*time*/,
                                 bool /*originatedFromMainThread*/)
{
    if ((k == _type.lock().get()) || (k == _replaceWith.lock().get()) || (k == _source.lock().get())) {
        refreshEnabledKnobs();

        return true;
    }

    return false;
}

bool
USDAssignPrototypes::readsSecondInput(double /*time*/,
                                      ViewIdx /*view*/) const
{
    KnobChoicePtr replaceWith = _replaceWith.lock();
    KnobChoicePtr source = _source.lock();

    return replaceWith && source && (replaceWith->getValue() == (int)eReplaceWithPrimitives) && (source->getValue() == (int)eSourceSecondInput);
}

SceneEvaluationContext
USDAssignPrototypes::getSceneInputContext(int inputNb,
                                          const SceneEvaluationContext& ctx,
                                          double time,
                                          ViewIdx view) const
{
    if (inputNb != 1) {
        return ctx;
    }
    if (!readsSecondInput(time, view)) {
        return SceneEvaluationContext(ctx.id, std::make_shared<const SceneLoadSet>(SceneLoadSet::none()));
    }

    // The whole input becomes the prototype, so all of it is loaded.
    return SceneEvaluationContext(ctx.id, SceneLoadSetPtr());
}

void
USDAssignPrototypes::mapSceneInputReach(int inputNb,
                                        double /*time*/,
                                        ViewIdx /*view*/,
                                        const std::vector<std::string>& in,
                                        std::vector<std::string>* out) const
{
    if (inputNb != 1) {
        *out = in;

        return;
    }
    out->clear();
}

StatusEnum
USDAssignPrototypes::renderScene(const SceneRenderActionArgs& args,
                                 ScenePayload* outputScene,
                                 std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    const auto fail = [this, errorMessage]() {
        // Aborted reads and authoring leave it empty.
        if (!errorMessage->empty()) {
            setPersistentMessage(eMessageTypeError, *errorMessage);
        }

        return eStatusFailed;
    };
    const auto passThrough = [this, &upstream, outputScene](const std::string& warning) {
        *outputScene = upstream;
        if (warning.empty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, warning);
        }

        return eStatusOK;
    };
    const auto failWith = [errorMessage, &fail](const QString& message) {
        *errorMessage = message.toStdString();

        return fail();
    };

    // Taken before any knob is read, so that an edit meanwhile leaves the layer unmemoized.
    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return fail();
    }
    KnobChoicePtr typeKnob = _type.lock();
    KnobIntPtr prototypeIndexKnob = _prototypeIndex.lock();
    KnobChoicePtr replaceWithKnob = _replaceWith.lock();
    KnobIntPtr newPrototypeIndexKnob = _newPrototypeIndex.lock();
    KnobChoicePtr sourceKnob = _source.lock();
    KnobFilePtr referenceFileKnob = _referenceFile.lock();
    KnobStringPtr primitivePathKnob = _primitivePath.lock();
    KnobStringPtr prototypeNameKnob = _prototypeName.lock();
    KnobDoublePtr frameOffsetKnob = _frameOffset.lock();
    KnobDoublePtr timeScaleKnob = _timeScale.lock();
    KnobChoicePtr modifySourceKnob = _modifySourcePrimitive.lock();
    if (!typeKnob || !prototypeIndexKnob || !replaceWithKnob || !newPrototypeIndexKnob || !sourceKnob || !referenceFileKnob || !primitivePathKnob
        || !prototypeNameKnob || !frameOffsetKnob || !timeScaleKnob || !modifySourceKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }
    const TypeEnum type = (TypeEnum)typeKnob->getValue();
    const bool native = type == eTypeNativeInstances;
    const bool primitives = replaceWithKnob->getValue() == (int)eReplaceWithPrimitives;
    const SourceEnum sourceKind = (SourceEnum)sourceKnob->getValue();
    const int prototypeIndex = prototypeIndexKnob->getValue();
    const int newPrototypeIndex = newPrototypeIndexKnob->getValue();
    const std::string userName = prototypeNameKnob->getValue();
    const bool hidesSource = primitives && (sourceKind == eSourceFirstInput) && (modifySourceKnob->getValue() == (int)eModifySourcePrimitiveHide);

    std::string pattern;
    std::vector<InstanceSelector::Entry> bracketed;
    if (type == eTypeByPrototype) {
        pattern = _instancerPath.getExpression();
    } else if (native) {
        pattern = _instances.getExpression();
    } else if (!InstanceSelector::split(_instances.getExpression(), &pattern, &bracketed, errorMessage)) {
        return fail();
    }
    PrimSelector::Reach patternReach;
    if (!PrimSelector::getReach(pattern, &patternReach, errorMessage)) {
        return fail();
    }
    const bool hasPattern = !PrimSelector::isBlank(pattern);
    if (upstream.isEmpty() || (!hasPattern && bracketed.empty())) {
        return passThrough(std::string());
    }

    PXR_NS::SdfPath primitivePath;
    if (primitives && (sourceKind != eSourceSecondInput) && !primitivePathKnob->getValue().empty()
        && !SceneNodeAuthoring::getPrimPath(primitivePathKnob, &primitivePath, errorMessage)) {
        return fail();
    }
    if (primitives && (sourceKind == eSourceFirstInput) && primitivePath.IsEmpty()) {
        return failWith(tr("Primitive Path is empty. Set it to the prim the new prototype references."));
    }
    const double timeScale = timeScaleKnob->getValue();
    if (primitives && !(timeScale > 0.)) {
        return failWith(tr("Time Scale %1 is not above 0. Set it above 0: 1 keeps the new prototype's speed, 2 plays it at half speed.").arg(timeScale));
    }
    std::string assetPath;
    if (primitives && (sourceKind == eSourceReferenceFile)) {
        assetPath = SceneNodeAuthoring::getAnchoredFilePath(referenceFileKnob);
        if (assetPath.empty()) {
            return passThrough(tr("Set a file to reference; the scene is passed through unchanged.").toStdString());
        }
        if (PXR_NS::ArGetResolver().Resolve(assetPath).IsEmpty()) {
            return passThrough(tr("The file %1 does not resolve; the scene is passed through unchanged.").arg(QString::fromStdString(assetPath)).toStdString());
        }
    }
    ScenePayload source;
    if (primitives && (sourceKind == eSourceSecondInput)) {
        source = args.getInputScene(1);
        if (source.isEmpty()) {
            return passThrough(tr("Connect the Prototype Source input; the scene is passed through unchanged.").toStdString());
        }
    }

    const double framesPerSecond = layerKey.framesPerSecond;
    // Frames become time codes of the Scene input, which the reference's offset is in.
    const double offset = SceneOps::frameToTimeCode(upstream, frameOffsetKnob->getValue(), framesPerSecond) - SceneOps::frameToTimeCode(upstream, 0., framesPerSecond);
    const PXR_NS::SdfLayerOffset layerOffset(offset, timeScale);
    SceneLayerEdit range;
    range.firstFrame = layerKey.firstFrame;
    range.lastFrame = layerKey.lastFrame;
    const std::vector<double> frames = SceneNodeAuthoring::getSampleFrames(range);
    std::vector<double> times;
    for (double frame : frames) {
        times.push_back(SceneOps::frameToTimeCode(upstream, frame, framesPerSecond));
    }
    if (times.empty()) {
        times.push_back(0.);
    }
    const std::function<bool()> abortedFunc = [this]() {
        return aborted();
    };

    ContentHasher keyHasher;
    keyHasher.appendU64(layerKey.nodeDigest);
    keyHasher.appendDouble(layerKey.firstFrame);
    keyHasher.appendDouble(layerKey.lastFrame);
    keyHasher.appendDouble(framesPerSecond);
    keyHasher.appendU64(upstream.getContentHash());
    keyHasher.appendDouble(upstream.getMetadata().timeCodesPerSecond);
    keyHasher.appendString(assetPath);
    keyHasher.appendU64(source.getContentHash());
    keyHasher.appendBool(args.context.includesEverything());
    if (!args.context.includesEverything()) {
        keyHasher.appendU64(args.context.loadSet->getHash());
    }
    const U64 readKey = keyHasher.finalize();
    AssignmentPlanPtr plan = _readCache->find(readKey);
    if (plan) {
        if (args.context.reach) {
            args.context.reach->add(plan->loadReach);
        }
    } else {
        std::shared_ptr<AssignmentPlan> fresh = std::make_shared<AssignmentPlan>();
        std::vector<std::string> readPaths;

        // The new prototype's reference, and the name it gets when Prototype Name is empty.
        std::string defaultName;
        if (primitives) {
            if (sourceKind == eSourceSecondInput) {
                SceneQueryPool::Lease sourceLease = SceneQueryPool::instance().borrow(source, args.getInputContext(1).loadSet, errorMessage);
                const PXR_NS::UsdStageRefPtr sourceStage = sourceLease.getStage();
                if (!sourceStage) {
                    if (errorMessage->empty()) {
                        *errorMessage = tr("USD could not compose the Prototype Source input.").toStdString();
                    }

                    return fail();
                }
                std::vector<PXR_NS::SdfPath> roots;
                for (const PXR_NS::UsdPrim& root : sourceStage->GetPseudoRoot().GetChildren()) {
                    roots.push_back(root.GetPath());
                }
                if (roots.size() != 1) {
                    return failWith(tr("The Prototype Source input has %1 root prims; it needs a single root prim to become the prototype. "
                                       "Put its prims under one root.")
                                        .arg((int)roots.size()));
                }
                fresh->referencesSecondInput = true;
                fresh->reference = PXR_NS::SdfReference(std::string(), roots.front(), layerOffset);
                defaultName = roots.front().GetName();
            } else if (sourceKind == eSourceReferenceFile) {
                fresh->reference = PXR_NS::SdfReference(assetPath, primitivePath, layerOffset);
                if (!primitivePath.IsEmpty()) {
                    defaultName = primitivePath.GetName();
                } else {
                    const PXR_NS::SdfLayerRefPtr fileLayer = PXR_NS::SdfLayer::FindOrOpen(assetPath);
                    if (!fileLayer || fileLayer->GetDefaultPrim().IsEmpty()) {
                        return failWith(tr("The file %1 has no default prim. Set Primitive Path to the prim the new prototype references.")
                                            .arg(QString::fromStdString(assetPath)));
                    }
                    defaultName = fileLayer->GetDefaultPrim().GetString();
                }
            } else {
                fresh->reference = PXR_NS::SdfReference(std::string(), primitivePath, layerOffset);
                defaultName = primitivePath.GetName();
                fresh->hidesSource = hidesSource;
                fresh->source = primitivePath;
                readPaths.push_back(primitivePath.GetString());
            }
        }
        const std::string prototypeName = PXR_NS::TfMakeValidIdentifier(userName.empty() ? defaultName : userName);

        SceneQueryPool::Lease lease;
        std::vector<PXR_NS::SdfPath> named;
        std::map<std::string, InstanceSelector::Entry> entries;
        for (const InstanceSelector::Entry& entry : bracketed) {
            entries[entry.path] = entry;
        }
        if (patternReach.literalOnly) {
            // Not matched as a pattern, so that a path to what cannot be switched is reported.
            for (const std::string& path : patternReach.literals) {
                named.push_back(PXR_NS::SdfPath(path));
            }
        } else if (hasPattern) {
            SceneNodeAuthoring::PatternMatches found;
            SceneNodeAuthoring::PatternFilter filter;
            if (native) {
                filter = [](const PXR_NS::UsdPrim& prim) {
                    return prim.IsInstanceable();
                };
            } else {
                filter = [](const PXR_NS::UsdPrim& prim) {
                    return prim.IsA<PXR_NS::UsdGeomPointInstancer>();
                };
            }
            PrimPatternCache* cache = (type == eTypeByPrototype) ? &_instancerMatches : &_instanceMatches;
            if (!SceneNodeAuthoring::matchPattern(cache, upstream, pattern, args.context, native ? 1 : 0, filter, &lease, &found, errorMessage)) {
                return fail();
            }
            named = found.paths;
            if (found.paths.empty()) {
                fresh->warnings.push_back((native ? tr("The pattern \"%1\" selects no loaded instanceable prim.") : tr("The pattern \"%1\" selects no loaded point instancer."))
                                              .arg(QString::fromStdString(pattern))
                                              .toStdString());
            }
            readPaths.insert(readPaths.end(), patternReach.prefixes.begin(), patternReach.prefixes.end());
        }
        if (!lease.isValid()) {
            lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
        }
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }

            return fail();
        }
        // Each prim once, in the order named, which New Prototype Index counts native instances in.
        {
            std::set<PXR_NS::SdfPath> seen;
            std::vector<PXR_NS::SdfPath> unique;
            for (const PXR_NS::SdfPath& path : named) {
                if (seen.insert(path).second) {
                    unique.push_back(path);
                }
            }
            named.swap(unique);
        }
        if (!native) {
            for (const PXR_NS::SdfPath& path : named) {
                InstanceSelector::Entry& entry = entries[path.GetString()];
                entry.path = path.GetString();
                entry.all = true;
            }
        }

        PXR_NS::UsdPrim sourcePrim;
        if (primitives && (sourceKind == eSourceFirstInput)) {
            sourcePrim = stage->GetPrimAtPath(primitivePath);
            if (!sourcePrim) {
                return failWith(tr("No loaded prim is at Primitive Path %1.").arg(QString::fromStdString(primitivePath.GetString())));
            }
            if (fresh->hidesSource) {
                // Restored where the source is seen through the new reference, so read at the
                // source time the reference's offset maps each time from.
                const PXR_NS::SdfLayerOffset toSource = layerOffset.GetInverse();
                const std::function<PXR_NS::TfToken(double)> visibilityAt = [&sourcePrim, &toSource](double time) {
                    return getVisibility(sourcePrim, toSource * time);
                };
                fresh->sourceVisibility = readTimed<PXR_NS::TfToken>(times, visibilityAt);
                fresh->usesFrames = fresh->usesFrames || !fresh->sourceVisibility.samples.empty();
            }
        }

        if (native) {
            std::vector<PXR_NS::UsdPrim> prims;
            for (const PXR_NS::SdfPath& path : named) {
                const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
                readPaths.push_back(path.GetString());
                if (!prim) {
                    fresh->warnings.push_back(tr("No loaded prim is at %1.").arg(QString::fromStdString(path.GetString())).toStdString());
                } else if (!prim.IsInstanceable()) {
                    fresh->warnings.push_back(tr("%1 is not instanceable, and is skipped.").arg(QString::fromStdString(path.GetString())).toStdString());
                } else {
                    prims.push_back(prim);
                }
            }
            std::vector<PXR_NS::SdfReference> references;
            std::vector<PXR_NS::SdfPayload> payloads;
            if (primitives) {
                references.push_back(fresh->reference);
            } else if (!prims.empty()) {
                if ((newPrototypeIndex < 0) || (newPrototypeIndex >= (int)prims.size())) {
                    return failWith(tr("New Prototype Index %1 is out of range: Instances selects %2 instanceable prims.")
                                        .arg(newPrototypeIndex)
                                        .arg((int)prims.size()));
                }
                const PXR_NS::UsdPrim& chosen = prims[newPrototypeIndex];
                references = getLocalArcs<PXR_NS::SdfReference>(stage, chosen, PXR_NS::SdfFieldKeys->References);
                payloads = getLocalArcs<PXR_NS::SdfPayload>(stage, chosen, PXR_NS::SdfFieldKeys->Payload);
                if (references.empty() && payloads.empty()) {
                    return failWith(tr("%1 has no reference or payload of its own for the other instances to take.")
                                        .arg(QString::fromStdString(chosen.GetPath().GetString())));
                }
            }
            for (const PXR_NS::UsdPrim& prim : prims) {
                if (abortedFunc()) {
                    errorMessage->clear();

                    return eStatusFailed;
                }
                if (sourcePrim && prim.GetPath().HasPrefix(primitivePath)) {
                    return failWith(tr("%1 is at or inside Primitive Path, which it cannot reference.").arg(QString::fromStdString(prim.GetPath().GetString())));
                }
                NativeEdit edit;
                edit.prim = prim.GetPath();
                edit.references = references;
                edit.payloads = payloads;
                edit.restoresVisibility = fresh->hidesSource && !hasLocalOpinion(stage, prim.GetAttribute(PXR_NS::UsdGeomTokens->visibility));
                fresh->natives.push_back(edit);
            }
        } else {
            for (const std::pair<const std::string, InstanceSelector::Entry>& named_entry : entries) {
                const InstanceSelector::Entry& entry = named_entry.second;
                const PXR_NS::SdfPath instancerPath(entry.path);
                readPaths.push_back(entry.path);
                const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(instancerPath);
                if (!prim) {
                    fresh->warnings.push_back(tr("No loaded prim is at %1.").arg(QString::fromStdString(entry.path)).toStdString());
                    continue;
                }
                if (!prim.IsA<PXR_NS::UsdGeomPointInstancer>()) {
                    return failWith(tr("%1 is not a point instancer.").arg(QString::fromStdString(entry.path)));
                }
                if (sourcePrim && instancerPath.HasPrefix(primitivePath)) {
                    return failWith(tr("The instancer %1 is at or inside Primitive Path, which its prototype cannot reference.").arg(QString::fromStdString(entry.path)));
                }
                const PXR_NS::UsdGeomPointInstancer instancer(prim);
                PXR_NS::SdfPathVector targets;
                instancer.GetPrototypesRel().GetTargets(&targets);
                const int prototypeCount = (int)targets.size();
                if ((type == eTypeByPrototype) && ((prototypeIndex < 0) || (prototypeIndex >= prototypeCount))) {
                    return failWith(tr("Prototype Index %1 is out of range: %2 has %3 prototypes.")
                                        .arg(prototypeIndex)
                                        .arg(QString::fromStdString(entry.path))
                                        .arg(prototypeCount));
                }

                InstancerEdit edit;
                edit.instancer = instancerPath;
                int targetIndex = newPrototypeIndex;
                PXR_NS::SdfPath prototypePath;
                if (!primitives) {
                    if ((targetIndex < 0) || (targetIndex >= prototypeCount)) {
                        return failWith(tr("New Prototype Index %1 is out of range: %2 has %3 prototypes.")
                                            .arg(targetIndex)
                                            .arg(QString::fromStdString(entry.path))
                                            .arg(prototypeCount));
                    }
                } else {
                    targetIndex = -1;
                    if (!fresh->referencesSecondInput) {
                        for (int i = 0; (i < prototypeCount) && (targetIndex < 0); ++i) {
                            const PXR_NS::UsdPrim existing = stage->GetPrimAtPath(targets[i]);
                            if (!existing) {
                                continue;
                            }
                            const std::vector<PXR_NS::SdfReference> arcs = getLocalArcs<PXR_NS::SdfReference>(stage, existing, PXR_NS::SdfFieldKeys->References);
                            if ((arcs.size() == 1) && (arcs.front().GetAssetPath() == fresh->reference.GetAssetPath())
                                && (arcs.front().GetPrimPath() == fresh->reference.GetPrimPath()) && (arcs.front().GetLayerOffset() == layerOffset)) {
                                targetIndex = i;
                                prototypePath = targets[i];
                            }
                        }
                    }
                    if (targetIndex < 0) {
                        const PXR_NS::SdfPath scope = instancerPath.AppendChild(PXR_NS::TfToken(kPrototypesScopeName));
                        edit.definesPrototypesScope = !stage->GetPrimAtPath(scope);
                        std::string name = prototypeName;
                        for (int n = 1; stage->GetPrimAtPath(scope.AppendChild(PXR_NS::TfToken(name))); ++n) {
                            name = prototypeName + "_" + std::to_string(n);
                        }
                        prototypePath = scope.AppendChild(PXR_NS::TfToken(name));
                        edit.newPrototype = prototypePath;
                        targetIndex = prototypeCount;
                    }
                    if (fresh->hidesSource) {
                        const PXR_NS::UsdPrim existing = stage->GetPrimAtPath(prototypePath);
                        if (!existing || !hasLocalOpinion(stage, existing.GetAttribute(PXR_NS::UsdGeomTokens->visibility))) {
                            edit.restoredVisibilityPrim = prototypePath;
                        }
                    }
                }

                const PXR_NS::UsdAttribute protoIndicesAttr = instancer.GetProtoIndicesAttr();
                const PXR_NS::UsdAttribute idsAttr = instancer.GetIdsAttr();
                const bool byInstance = type == eTypeByInstance;
                const bool varies = (times.size() > 1)
                    && (protoIndicesAttr.ValueMightBeTimeVarying() || (byInstance && idsAttr.ValueMightBeTimeVarying()));
                // Arrays of ints hold between their samples, so what the instancer selects and
                // its rewritten protoIndices can only change at the input's own sample times.
                std::vector<double> sampleTimes(1, times.front());
                if (varies) {
                    const PXR_NS::GfInterval interval(times.front(), times.back());
                    std::vector<double> authored;
                    protoIndicesAttr.GetTimeSamplesInInterval(interval, &authored);
                    sampleTimes.insert(sampleTimes.end(), authored.begin(), authored.end());
                    if (byInstance) {
                        idsAttr.GetTimeSamplesInInterval(interval, &authored);
                        sampleTimes.insert(sampleTimes.end(), authored.begin(), authored.end());
                    }
                    std::sort(sampleTimes.begin(), sampleTimes.end());
                    sampleTimes.erase(std::unique(sampleTimes.begin(), sampleTimes.end()), sampleTimes.end());
                }
                std::vector<PXR_NS::UsdTimeCode> sampleCodes;
                for (double time : sampleTimes) {
                    sampleCodes.push_back(PXR_NS::UsdTimeCode(time));
                }
                InstanceSelector::Selection selection;
                InstanceSelector::TimedIds ids;
                if (byInstance) {
                    if (!InstanceSelector::resolveOverTime(stage, entry, InstanceSelector::eInstanceSetSelected, sampleCodes, true, abortedFunc, &selection, &ids, errorMessage)) {
                        return fail();
                    }
                    fresh->warnings.insert(fresh->warnings.end(), selection.warnings.begin(), selection.warnings.end());
                }
                const int fromIndex = prototypeIndex;
                const auto switched = [&](PXR_NS::VtIntArray indices,
                                          PXR_NS::VtInt64Array authoredIds,
                                          std::size_t sampleIndex) {
                    if (!byInstance) {
                        for (std::size_t i = 0; i < indices.size(); ++i) {
                            if (indices.cdata()[i] == fromIndex) {
                                indices[i] = targetIndex;
                            }
                        }

                        return indices;
                    }
                    if (!authoredIds.empty() && (authoredIds.size() != indices.size())) {
                        authoredIds.clear();
                    }
                    const std::vector<std::int64_t>* selected = &ids.all;
                    std::vector<std::int64_t> atTime;
                    if (!ids.perTime.empty()) {
                        atTime.assign(ids.perTime[sampleIndex].cbegin(), ids.perTime[sampleIndex].cend());
                        selected = &atTime;
                    }
                    for (std::size_t i = 0; i < indices.size(); ++i) {
                        const std::int64_t id = authoredIds.empty() ? (std::int64_t)i : authoredIds.cdata()[i];
                        if (std::binary_search(selected->begin(), selected->end(), id)) {
                            indices[i] = targetIndex;
                        }
                    }

                    return indices;
                };
                std::vector<std::pair<double, PXR_NS::VtIntArray>> samples;
                PXR_NS::VtIntArray lastIndices;
                PXR_NS::VtInt64Array lastIds;
                for (std::size_t i = 0; i < sampleCodes.size(); ++i) {
                    if (abortedFunc()) {
                        errorMessage->clear();

                        return eStatusFailed;
                    }
                    PXR_NS::VtIntArray indices;
                    protoIndicesAttr.Get(&indices, sampleCodes[i]);
                    PXR_NS::VtInt64Array authoredIds;
                    if (byInstance) {
                        idsAttr.Get(&authoredIds, sampleCodes[i]);
                    }
                    if ((i > 0) && (indices == lastIndices) && (authoredIds == lastIds)
                        && (ids.perTime.empty() || (ids.perTime[i] == ids.perTime[i - 1]))) {
                        continue;
                    }
                    lastIndices = indices;
                    lastIds = authoredIds;
                    PXR_NS::VtIntArray result = switched(indices, authoredIds, i);
                    // A sample equal to the one before it would only repeat what USD holds.
                    if (!samples.empty() && (result == samples.back().second)) {
                        continue;
                    }
                    samples.push_back(std::make_pair(sampleTimes[i], result));
                }
                if (samples.size() > 1) {
                    edit.protoIndices.samples.swap(samples);
                } else if (!samples.empty()) {
                    edit.protoIndices.value = samples.front().second;
                }
                fresh->usesFrames = fresh->usesFrames || varies;
                fresh->instancers.push_back(edit);
            }
        }
        std::sort(readPaths.begin(), readPaths.end());
        readPaths.erase(std::unique(readPaths.begin(), readPaths.end()), readPaths.end());
        fresh->loadReach = SceneOps::getLoadReach(stage, readPaths);
        if (args.context.reach) {
            args.context.reach->add(fresh->loadReach);
        }
        fresh->digest = computeDigest(*fresh);
        plan = fresh;
        SceneLayerMemo::Key keyNow;
        std::string ignored;
        if (getSceneLayerKey(SceneLayerReads(), &keyNow, &ignored) && (keyNow == layerKey)) {
            _readCache->store(readKey, plan);
        }
    }

    std::string warning;
    for (const std::string& sentence : plan->warnings) {
        if (!warning.empty()) {
            warning += '\n';
        }
        warning += sentence;
    }
    if (plan->instancers.empty() && plan->natives.empty()) {
        if (!warning.empty()) {
            warning += '\n';
        }

        return passThrough(warning + tr("Nothing is switched, and the scene is passed through unchanged.").toStdString());
    }

    const std::string layerTag = getScriptName_mt_safe();
    const SceneLayerMemo::AuthorFunc author = [plan, source, layerTag](const SceneLayerEdit& edit,
                                                                       std::string* error) {
        SceneNodeAuthoring::authorLayerMetadata(edit);
        const PXR_NS::SdfLayerHandle layer = edit.layer;
        PXR_NS::SdfReference reference = plan->reference;
        if (plan->referencesSecondInput) {
            PXR_NS::SdfLayerRefPtr stackLayer = SceneOps::createStackLayer(source, layerTag + "-source");
            if (!stackLayer || !edit.dependencies) {
                *error = tr("USD could not create a layer for the Prototype Source input.").toStdString();

                return false;
            }
            std::shared_ptr<SceneLayerDependencies> dependencies = std::make_shared<SceneLayerDependencies>();
            dependencies->layers.push_back(stackLayer);
            dependencies->stacks.push_back(source);
            *edit.dependencies = dependencies;
            reference.SetAssetPath(stackLayer->GetIdentifier());
        }
        const auto authorFailed = [error](const PXR_NS::SdfPath& path) {
            *error = tr("USD could not author %1.").arg(QString::fromStdString(path.GetString())).toStdString();

            return false;
        };

        PXR_NS::SdfChangeBlock changes;
        for (const InstancerEdit& instancerEdit : plan->instancers) {
            PXR_NS::SdfPrimSpecHandle instancerSpec = PXR_NS::SdfCreatePrimInLayer(layer, instancerEdit.instancer);
            if (!instancerSpec) {
                return authorFailed(instancerEdit.instancer);
            }
            if (!instancerEdit.newPrototype.IsEmpty()) {
                PXR_NS::SdfPrimSpecHandle prototypeSpec = PXR_NS::SdfCreatePrimInLayer(layer, instancerEdit.newPrototype);
                if (!prototypeSpec) {
                    return authorFailed(instancerEdit.newPrototype);
                }
                prototypeSpec->SetSpecifier(PXR_NS::SdfSpecifierDef);
                prototypeSpec->GetReferenceList().Prepend(reference);
                if (instancerEdit.definesPrototypesScope) {
                    PXR_NS::SdfPrimSpecHandle scopeSpec = layer->GetPrimAtPath(instancerEdit.newPrototype.GetParentPath());
                    if (scopeSpec) {
                        scopeSpec->SetSpecifier(PXR_NS::SdfSpecifierDef);
                        scopeSpec->SetTypeName("Scope");
                    }
                }
                const PXR_NS::SdfPath relPath = instancerEdit.instancer.AppendProperty(PXR_NS::UsdGeomTokens->prototypes);
                PXR_NS::SdfRelationshipSpecHandle rel = layer->GetRelationshipAtPath(relPath);
                if (!rel) {
                    rel = PXR_NS::SdfRelationshipSpec::New(instancerSpec, PXR_NS::UsdGeomTokens->prototypes.GetString(), false, PXR_NS::SdfVariabilityUniform);
                }
                if (!rel) {
                    return authorFailed(relPath);
                }
                rel->GetTargetPathList().Append(instancerEdit.newPrototype);
            }
            const PXR_NS::SdfPath attrPath = instancerEdit.instancer.AppendProperty(PXR_NS::UsdGeomTokens->protoIndices);
            PXR_NS::SdfAttributeSpecHandle attribute = layer->GetAttributeAtPath(attrPath);
            if (!attribute) {
                attribute = PXR_NS::SdfAttributeSpec::New(instancerSpec, PXR_NS::UsdGeomTokens->protoIndices.GetString(), PXR_NS::SdfValueTypeNames->IntArray);
            }
            if (!attribute) {
                return authorFailed(attrPath);
            }
            if (instancerEdit.protoIndices.samples.empty()) {
                attribute->SetDefaultValue(PXR_NS::VtValue(instancerEdit.protoIndices.value));
            } else {
                for (const std::pair<double, PXR_NS::VtIntArray>& sample : instancerEdit.protoIndices.samples) {
                    layer->SetTimeSample(attrPath, sample.first, PXR_NS::VtValue(sample.second));
                }
            }
            if (!instancerEdit.restoredVisibilityPrim.IsEmpty() && !authorVisibility(layer, instancerEdit.restoredVisibilityPrim, plan->sourceVisibility)) {
                return authorFailed(instancerEdit.restoredVisibilityPrim);
            }
        }
        for (const NativeEdit& nativeEdit : plan->natives) {
            PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(layer, nativeEdit.prim);
            if (!spec) {
                return authorFailed(nativeEdit.prim);
            }
            std::vector<PXR_NS::SdfReference> references = nativeEdit.references;
            if (plan->referencesSecondInput) {
                for (PXR_NS::SdfReference& item : references) {
                    item.SetAssetPath(reference.GetAssetPath());
                }
            }
            // Explicit, so that the arcs the prim had before are replaced and not added to.
            spec->SetInfo(PXR_NS::SdfFieldKeys->References, PXR_NS::VtValue(PXR_NS::SdfReferenceListOp::CreateExplicit(references)));
            spec->SetInfo(PXR_NS::SdfFieldKeys->Payload, PXR_NS::VtValue(PXR_NS::SdfPayloadListOp::CreateExplicit(nativeEdit.payloads)));
            spec->SetInstanceable(true);
            if (nativeEdit.restoresVisibility && !authorVisibility(layer, nativeEdit.prim, plan->sourceVisibility)) {
                return authorFailed(nativeEdit.prim);
            }
        }
        if (plan->hidesSource) {
            // A default in a stronger layer outweighs the time samples of weaker ones.
            TimedValue<PXR_NS::TfToken> hidden;
            hidden.value = PXR_NS::UsdGeomTokens->invisible;
            if (!authorVisibility(layer, plan->source, hidden)) {
                return authorFailed(plan->source);
            }
        }

        return true;
    };

    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(plan->digest);
    facts.appendU64(source.getContentHash());
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = plan->usesFrames;
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        return fail();
    }
    if (warning.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warning);
    }

    return eStatusOK;
} // USDAssignPrototypes::renderScene

NATRON_NAMESPACE_EXIT
