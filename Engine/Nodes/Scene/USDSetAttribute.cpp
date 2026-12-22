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

#include "USDSetAttribute.h"

#include <algorithm>
#include <climits>
#include <functional>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QString>
#include <QStringList>
#include <QtConcurrentRun>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SchemaKnobMapper.h"
#include "Engine/Nodes/Scene/USDSetAttributeLookup.h"
#include "Engine/Nodes/Scene/USDSetAttributeTweak.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {
const char* const kDefaultValueType = "float";

const std::string kPrimvarsPrefix("primvars:");

template <typename T>
bool
wrapInArray(const PXR_NS::VtValue& value,
            PXR_NS::VtValue* array)
{
    if (!value.IsHolding<T>()) {
        return false;
    }
    *array = PXR_NS::VtValue(PXR_NS::VtArray<T>(1, value.UncheckedGet<T>()));

    return true;
}

// value as a one-element array of its type, or empty for a type kValueTypes lacks.
PXR_NS::VtValue
toOneElementArray(const PXR_NS::VtValue& value)
{
    PXR_NS::VtValue array;

    (void)(wrapInArray<bool>(value, &array) || wrapInArray<int>(value, &array) || wrapInArray<unsigned int>(value, &array) || wrapInArray<PXR_NS::GfHalf>(value, &array) || wrapInArray<float>(value, &array) || wrapInArray<double>(value, &array) || wrapInArray<PXR_NS::GfVec2f>(value, &array) || wrapInArray<PXR_NS::GfVec3f>(value, &array) || wrapInArray<PXR_NS::GfVec4f>(value, &array) || wrapInArray<PXR_NS::GfVec2d>(value, &array) || wrapInArray<PXR_NS::GfVec3d>(value, &array) || wrapInArray<PXR_NS::GfVec4d>(value, &array) || wrapInArray<std::string>(value, &array) || wrapInArray<PXR_NS::TfToken>(value, &array) || wrapInArray<PXR_NS::SdfAssetPath>(value, &array));

    return array;
}

// What the node authors on one matched prim.
struct Target {
    PXR_NS::SdfPath path;
    // False for an attribute the prim's schemas define.
    bool custom = true;
    bool uniform = false;
    // A primvar is authored as a one-element array when the prim's primvar of that name is array-typed.
    bool array = false;
    // Outside Replace: the attribute's type in the input, which the layer authors.
    PXR_NS::SdfValueTypeName type;
    // Outside Replace, a primvar's interpolation, which the layer authors again.
    PXR_NS::TfToken interpolation;
    // Add and Multiply: the combined value at each of frames, which hold the first frame alone
    // unless animated.
    bool animated = false;
    std::vector<double> frames;
    std::vector<PXR_NS::VtValue> values;
};

// Why path cannot be tweaked: it lacks the attribute, or has no value of it.
QString
describeMissing(const PXR_NS::UsdStageRefPtr& stage,
                const PXR_NS::SdfPath& path,
                const std::string& attributeName)
{
    QString message = EffectInstance::tr("%1 has no %2 to tweak.")
                          .arg(QString::fromStdString(path.GetString()))
                          .arg(QString::fromStdString(attributeName));

    // A path under an unloaded payload matches without its prim existing.
    for (PXR_NS::SdfPath at = path; !at.IsEmpty() && !at.IsAbsoluteRootPath(); at = at.GetParentPath()) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(at);
        if (!prim) {
            continue;
        }
        if (prim.HasAuthoredPayloads() && !prim.IsLoaded()) {
            message += QLatin1Char(' ') + EffectInstance::tr("It may be inside the unloaded payload of %1.").arg(QString::fromStdString(at.GetString()));
        }
        break;
    }

    return message;
}

// A uint is added to or multiplied by the knob's signed value, so a negative amount subtracts and
// clamps at zero; Replace authors the value clamped at zero.
void
applyModeToValueKnob(const KnobIPtr& value,
                     const std::string& builtType,
                     USDSetAttribute::ModeEnum mode)
{
    if (!value) {
        return;
    }
    value->setSecret(mode == USDSetAttribute::eModeRemove);
    KnobInt* isInt = dynamic_cast<KnobInt*>(value.get());
    if (isInt && (builtType == "uint")) {
        const bool combining = (mode == USDSetAttribute::eModeAdd) || (mode == USDSetAttribute::eModeMultiply);
        isInt->setMinimum(combining ? INT_MIN : 0);
    }
}

// The amount Add and Multiply combine with: for a uint, the knob's signed value.
PXR_NS::VtValue
getCombineAmount(const SchemaKnobMapper::AttributeKnob& description,
                 const KnobIPtr& value,
                 double frame)
{
    KnobInt* isInt = (description.typeName == "uint") ? dynamic_cast<KnobInt*>(value.get()) : NULL;

    return isInt ? PXR_NS::VtValue((int)isInt->getValueAtTime(frame)) : SchemaKnobMapper::getValue(description, value, frame);
}

typedef std::function<void(const PXR_NS::UsdStageRefPtr& stage)> StageWork;

/**
 * Runs work once on a worker, with the stage of effect's input at the current frame, or a null
 * stage when the input is gone or cannot be composed. The stage takes the load set of the viewer
 * showing effect, since a lookup must not load payloads the user has not. False, running nothing,
 * without an input or such a viewer. Main thread.
 **/
bool
runOnInputStage(EffectInstance* effect,
                const StageWork& work)
{
    EffectInstancePtr input = effect->getInput(0);
    SceneEvaluationContext context;

    if (!input || !SceneNodeAuthoring::getShowingViewerContext(effect, &context)) {
        return false;
    }
    const double time = effect->getCurrentTime();
    const EffectInstanceWPtr weakInput = input;
    input.reset();

    QtConcurrent::run([weakInput, time, context, work]() {
        // The worker may hold the last reference to the input; it is released on the main thread.
        SceneNodeAuthoring::EffectReleasedOnMainThread held(weakInput.lock());
        ScenePayload scene;
        std::string error;
        if (!held.get() || (held.get()->evaluateScene(EffectInstance::EvaluateSceneArgs(time, ViewIdx(0), context), &scene, &error) != EffectInstance::eRenderRoIRetCodeOk) || scene.isEmpty()) {
            work(PXR_NS::UsdStageRefPtr());

            return;
        }
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(scene, context.loadSet, &error);
        work(lease.getStage());
    });

    return true;
}

// Gathers the attribute menu of the Attribute Name for the prims pattern matches, and replies on the main thread.
void
listAttributesForMenu(EffectInstance* effect,
                      const std::string& pattern,
                      bool primvar,
                      const KnobString::NameMenuReply& reply)
{
    if (!effect->getInput(0)) {
        reply(std::vector<KnobString::NameMenuEntry>(), EffectInstance::tr("Connect a scene to list its attributes.").toStdString());

        return;
    }
    if (PrimSelector::isBlank(pattern)) {
        reply(std::vector<KnobString::NameMenuEntry>(), EffectInstance::tr("Set the Prim Pattern to list the attributes of the prims it matches.").toStdString());

        return;
    }
    const bool started = runOnInputStage(effect, [reply, pattern, primvar](const PXR_NS::UsdStageRefPtr& stage) {
        std::vector<USDSetAttributeLookup::KnownAttribute> attributes;
        std::string unavailable;
        if (!stage) {
            unavailable = EffectInstance::tr("USD could not compose the input scene.").toStdString();
        } else if (!USDSetAttributeLookup::listKnownAttributesForPattern(stage, pattern, primvar, &attributes, &unavailable)) {
            if (unavailable.empty()) {
                unavailable = EffectInstance::tr("The Prim Pattern does not parse.").toStdString();
            }
        } else if (attributes.empty()) {
            unavailable = (primvar ? EffectInstance::tr("The prims the Prim Pattern matches have no primvars.")
                                   : EffectInstance::tr("The Prim Pattern matches no prim with attributes."))
                              .toStdString();
        }
        std::vector<KnobString::NameMenuEntry> entries;
        entries.reserve(attributes.size());
        for (const USDSetAttributeLookup::KnownAttribute& attribute : attributes) {
            entries.push_back(KnobString::NameMenuEntry { attribute.name, attribute.typeName });
        }
        if (!qApp) {
            return;
        }
        QMetaObject::invokeMethod(qApp, [reply, entries, unavailable]() { reply(entries, unavailable); }, Qt::QueuedConnection);
    });
    if (!started) {
        reply(std::vector<KnobString::NameMenuEntry>(), EffectInstance::tr("View this node, or a node below it, in a viewer to list the attributes of its input.").toStdString());
    }
}
} // anonymous namespace

USDSetAttribute::USDSetAttribute(NodePtr node)
    : NativeEffectBase(node)
    , _guiRefreshPending(false)
    , _lookupGeneration(0)
{
}

USDSetAttribute::~USDSetAttribute()
{
}

const NodeSpec*
USDSetAttribute::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

std::string
USDSetAttribute::getBuiltType() const
{
    std::lock_guard<std::mutex> l(_lock);

    return _builtType;
}

void
USDSetAttribute::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));
    _page = page;

    _primPattern.create(this, page, kUSDSetAttributeParamPrimPattern, tr("Prim Pattern"), tr("The prims to set the attribute on."));

    KnobStringPtr attributeName = createKnob<KnobString>(tr("Attribute Name"));
    attributeName->setName(kUSDSetAttributeParamAttributeName);
    attributeName->setHintToolTip(tr("The attribute's name, namespaces separated by colons (userProperties:shotName). As "
                                     "a primvar, the name after primvars:. The button beside it lists the attributes the matched prims "
                                     "have or their schemas define."));
    attributeName->setAnimationEnabled(false);
    {
        NodeWPtr weakNode = getNode();
        attributeName->setNameMenuProvider([weakNode](const KnobString::NameMenuReply& reply) {
            NodePtr node = weakNode.lock();
            USDSetAttribute* effect = node ? dynamic_cast<USDSetAttribute*>(node->getEffectInstance().get()) : NULL;
            if (!effect) {
                reply(std::vector<KnobString::NameMenuEntry>(), std::string());

                return;
            }
            KnobBoolPtr primvarKnob = effect->_primvar.lock();
            listAttributesForMenu(effect, effect->_primPattern.getExpression(), primvarKnob && primvarKnob->getValue(), reply);
        });
    }
    page->addKnob(attributeName);
    _attributeName = attributeName;

    KnobChoicePtr valueType = createKnob<KnobChoice>(tr("Value Type"));
    valueType->setName(kUSDSetAttributeParamValueType);
    valueType->setHintToolTip(tr("The attribute's USD value type. A schema attribute must be set with the type the "
                                 "schema gives it."));
    {
        std::vector<ChoiceOption> options;
        for (const std::string& type : USDSetAttributeLookup::getValueTypes()) {
            options.push_back(ChoiceOption(type, type, ""));
        }
        valueType->populateChoices(options);
    }
    valueType->setAnimationEnabled(false);
    page->addKnob(valueType);
    valueType->setDefaultValueFromID(kDefaultValueType);
    _valueType = valueType;

    KnobBoolPtr primvar = createKnob<KnobBool>(tr("Primvar"));
    primvar->setName(kUSDSetAttributeParamPrimvar);
    primvar->setHintToolTip(tr("Sets the primvar of that name instead: primvars:<name>, with constant interpolation. A primvar "
                               "the prim already has, or its schema defines, keeps its form: an array one (color3f[] for "
                               "displayColor) is set to a one-element array, a scalar one to a scalar. A new primvar is a "
                               "scalar of the type."));
    primvar->setDefaultValue(false);
    primvar->setAnimationEnabled(false);
    page->addKnob(primvar);
    _primvar = primvar;

    KnobChoicePtr mode = createKnob<KnobChoice>(tr("Mode"));
    mode->setName(kUSDSetAttributeParamMode);
    mode->setHintToolTip(tr("What the node does with the attribute on each matched prim. Add and Multiply take the "
                            "numeric types only (int, uint, half, float, double and their vectors and colours), and "
                            "combine with each prim's own value: the value it has in the input, its schema's "
                            "fallback when nothing is authored. Bool, string, token and asset path "
                            "attributes take only Replace and Remove."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("replace", tr("Replace").toStdString(),
                                       tr("Sets the attribute to the Value, creating it on a prim that lacks it.").toStdString()));
        options.push_back(ChoiceOption("add", tr("Add").toStdString(),
                                       tr("Adds the Value to the prim's value, component by component. A negative "
                                          "Value subtracts; a uint result below zero clamps at zero.")
                                           .toStdString()));
        options.push_back(ChoiceOption("multiply", tr("Multiply").toStdString(),
                                       tr("Multiplies the prim's value by the Value, component by component.").toStdString()));
        options.push_back(ChoiceOption("remove", tr("Remove").toStdString(),
                                       tr("Blocks the attribute, so it reads as unauthored: its schema's fallback, or "
                                          "no value for a custom attribute.")
                                           .toStdString()));
        mode->populateChoices(options);
    }
    mode->setDefaultValue((int)eModeReplace);
    mode->setAnimationEnabled(false);
    page->addKnob(mode);
    _mode = mode;

    KnobBoolPtr ignoreMissing = createKnob<KnobBool>(tr("Ignore Missing"));
    ignoreMissing->setName(kUSDSetAttributeParamIgnoreMissing);
    ignoreMissing->setHintToolTip(tr("Skips the matched prims that lack the attribute, in every mode. Off, Add, Multiply "
                                     "and Remove fail on such a prim, and Replace creates the attribute on it."));
    ignoreMissing->setDefaultValue(false);
    ignoreMissing->setAnimationEnabled(false);
    page->addKnob(ignoreMissing);
    _ignoreMissing = ignoreMissing;

    rebuildValueKnob();
} // USDSetAttribute::initializeKnobs

std::string
USDSetAttribute::getSelectedType() const
{
    KnobChoicePtr valueType = _valueType.lock();
    const std::string selected = valueType ? valueType->getActiveEntry().id : std::string();

    return selected.empty() ? std::string(kDefaultValueType) : selected;
}

USDSetAttribute::ModeEnum
USDSetAttribute::getMode() const
{
    KnobChoicePtr mode = _mode.lock();
    const int index = mode ? mode->getValue() : (int)eModeReplace;

    return ((index >= (int)eModeReplace) && (index <= (int)eModeRemove)) ? (ModeEnum)index : eModeReplace;
}

void
USDSetAttribute::refreshValueKnobForMode()
{
    KnobIPtr value;
    std::string builtType;
    {
        std::lock_guard<std::mutex> l(_lock);
        value = _value;
        builtType = _builtType;
    }
    applyModeToValueKnob(value, builtType, getMode());
}

void
USDSetAttribute::rebuildValueKnob()
{
    const std::string selected = getSelectedType();
    KnobIPtr old;
    {
        std::lock_guard<std::mutex> l(_lock);
        if (_value && (selected == _builtType)) {
            return;
        }
        old = _value;
    }
    SchemaKnobMapper::AttributeKnob description;
    KnobPagePtr page = _page.lock();
    if (!page || !SchemaKnobMapper::describeValueType(selected, &description)) {
        return;
    }
    if (old) {
        deleteKnob(old.get(), false);
    }
    KnobIPtr value = SchemaKnobMapper::createKnob(this, description, kUSDSetAttributeParamValue);
    if (!value) {
        return;
    }
    value->setHintToolTip(tr("The value to set, add or multiply by, of the Value Type.").toStdString());
    applyModeToValueKnob(value, description.typeName, getMode());
    page->addKnob(value);
    {
        std::lock_guard<std::mutex> l(_lock);
        _builtType = description.typeName;
        _value = value;
    }

    // Deferred: the knob that triggered the rebuild may be the one whose GUI is being edited.
    if (old && qApp && !_guiRefreshPending.exchange(true)) {
        NodeWPtr weakNode = getNode();
        QMetaObject::invokeMethod(qApp, [weakNode]() {
            NodePtr node = weakNode.lock();
            USDSetAttribute* effect = node ? dynamic_cast<USDSetAttribute*>( node->getEffectInstance().get() ) : NULL;
            if (!effect) {
                return;
            }
            effect->_guiRefreshPending.store(false);
            effect->recreateKnobs(true); }, Qt::QueuedConnection);
    }
} // USDSetAttribute::rebuildValueKnob

bool
USDSetAttribute::knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/)
{
    KnobChoicePtr valueType = _valueType.lock();

    if (valueType && (k == valueType.get())) {
        // A lookup still running would replace the type the user just chose.
        ++_lookupGeneration;
        rebuildValueKnob();

        return true;
    }
    if (k == _mode.lock().get()) {
        refreshValueKnobForMode();

        return true;
    }
    const bool edited = (reason == eValueChangedReasonUserEdited) || (reason == eValueChangedReasonNatronGuiEdited) || (reason == eValueChangedReasonNatronInternalEdited);
    if (edited && ((k == _attributeName.lock().get()) || (k == _primvar.lock().get()) || (k == _primPattern.getKnob().get()))) {
        startTypeLookup();

        return true;
    }

    return false;
}

// Builds the saved type's Value knob before the saved values load, so the saved value lands in it.
void
USDSetAttribute::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    KnobChoicePtr valueType = _valueType.lock();

    if (!serialization || !valueType) {
        return;
    }
    for (const Serialization::KnobSerialization& saved : serialization->knobs) {
        if (saved.name != kUSDSetAttributeParamValueType) {
            continue;
        }
        // A project file saves a choice by its option id, which completing the serialization reads.
        const Serialization::KnobSerialization knob = completeKnobSerializationForKnob(*valueType, saved);
        if (knob.choiceOptionID && !knob.choiceOptionID->empty()) {
            valueType->setValueFromID(*knob.choiceOptionID, 0);
            rebuildValueKnob();
            break;
        }
    }
}

void
USDSetAttribute::onKnobsLoaded()
{
    rebuildValueKnob();
    refreshValueKnobForMode();
}

void
USDSetAttribute::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    startTypeLookup();
}

void
USDSetAttribute::startTypeLookup()
{
    AppInstancePtr app = getApp();
    KnobStringPtr nameKnob = _attributeName.lock();
    KnobBoolPtr primvarKnob = _primvar.lock();
    // A saved type must survive the load, which connects inputs and sets every knob.
    if (!app || !app->getProject() || app->getProject()->isLoadingProject() || !nameKnob || !primvarKnob) {
        return;
    }
    const int generation = ++_lookupGeneration;
    const std::string pattern = _primPattern.getExpression();
    const std::string name = nameKnob->getValue();
    const bool primvar = primvarKnob->getValue();
    if (PrimSelector::isBlank(pattern) || name.empty()) {
        return;
    }
    NodeWPtr weakNode = getNode();
    (void)runOnInputStage(this, [weakNode, generation, pattern, name, primvar](const PXR_NS::UsdStageRefPtr& stage) {
        USDSetAttributeLookup::Result result;
        std::string error;
        if (!USDSetAttributeLookup::lookupExistingAttribute(stage, pattern, name, primvar, &result, &error)) {
            return;
        }
        if (!result.found || result.unsupported || !qApp) {
            return;
        }
        QMetaObject::invokeMethod(qApp, [weakNode, generation, result]() {
            NodePtr node = weakNode.lock();
            USDSetAttribute* effect = node ? dynamic_cast<USDSetAttribute*>( node->getEffectInstance().get() ) : NULL;
            KnobChoicePtr valueType = effect ? effect->_valueType.lock() : KnobChoicePtr();
            if (!valueType || (effect->_lookupGeneration.load() != generation)) {
                return;
            }
            valueType->setValueFromID(result.typeName, 0);
            effect->rebuildValueKnob(); }, Qt::QueuedConnection);
    });
}

StatusEnum
USDSetAttribute::renderScene(const SceneRenderActionArgs& args,
                             ScenePayload* outputScene,
                             std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);

    // Taken before any knob is read, so that values combined under knobs an edit has since changed
    // are not memoized under the edited key.
    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return eStatusFailed;
    }

    const std::string pattern = _primPattern.getExpression();
    KnobStringPtr nameKnob = _attributeName.lock();
    KnobBoolPtr primvarKnob = _primvar.lock();
    KnobBoolPtr ignoreMissingKnob = _ignoreMissing.lock();
    std::string name = nameKnob ? QString::fromStdString(nameKnob->getValue()).trimmed().toStdString() : std::string();
    const bool primvar = primvarKnob && primvarKnob->getValue();
    const bool ignoreMissing = ignoreMissingKnob && ignoreMissingKnob->getValue();
    const ModeEnum mode = getMode();
    const bool combining = (mode == eModeAdd) || (mode == eModeMultiply);
    SchemaKnobMapper::AttributeKnob description;
    KnobIPtr value;
    {
        std::lock_guard<std::mutex> l(_lock);
        value = _value;
        if (!SchemaKnobMapper::describeValueType(_builtType, &description)) {
            value.reset();
        }
    }

    if (!PrimSelector::validate(pattern, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (upstream.isEmpty() || PrimSelector::isBlank(pattern) || name.empty() || (!value && (mode != eModeRemove))) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }
    if (primvar && (name.compare(0, kPrimvarsPrefix.size(), kPrimvarsPrefix) == 0)) {
        name = name.substr(kPrimvarsPrefix.size());
    }
    const std::string attributeName = primvar ? (kPrimvarsPrefix + name) : name;
    if (name.empty() || !PXR_NS::SdfPath::IsValidNamespacedIdentifier(attributeName)) {
        *errorMessage = tr("\"%1\" is not an attribute name: use letters, digits and underscores, namespaces separated "
                           "by colons.")
                            .arg(QString::fromStdString(attributeName))
                            .toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    const PXR_NS::SdfValueTypeName scalarType = value ? SchemaKnobMapper::getValueTypeName(description) : PXR_NS::SdfValueTypeName();
    const QString attributeText = QString::fromStdString(attributeName);
    const bool valueAnimated = value && SceneNodeAuthoring::isAnimated(value);
    std::vector<double> sampleFrames;
    {
        SceneLayerEdit range;
        range.firstFrame = layerKey.firstFrame;
        range.lastFrame = layerKey.lastFrame;
        sampleFrames = SceneNodeAuthoring::getSampleFrames(range);
    }
    const USDSetAttributeTweak::Op op = (mode == eModeMultiply) ? USDSetAttributeTweak::Op::Multiply : USDSetAttributeTweak::Op::Add;

    std::vector<Target> targets;
    QStringList failures;
    QStringList clampedPrims;
    // A uniform attribute still reads a varying value, at the first frame.
    bool readsVaryingValue = false;
    // Every input value the layer combines, so that the layer follows them and nothing else upstream.
    ContentHasher existingValues;
    USDSetAttributeLookup::Result existing;
    SceneNodeAuthoring::PatternMatches found;
    {
        SceneQueryPool::Lease lease;
        if (!SceneNodeAuthoring::matchPattern(&_matches, upstream, pattern, args.context, 0, SceneNodeAuthoring::PatternFilter(), &lease, &found, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (!lease.isValid()) {
            lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
        }
        PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        const std::vector<PXR_NS::SdfPath>& matches = found.paths;
        const PXR_NS::TfToken token(attributeName);
        for (const PXR_NS::SdfPath& path : matches) {
            Target target;
            target.path = path;
            const QString primText = QString::fromStdString(path.GetString());
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            const PXR_NS::UsdPrimDefinition::Attribute defined = prim ? prim.GetPrimDefinition().GetAttributeDefinition(token) : PXR_NS::UsdPrimDefinition::Attribute();
            const PXR_NS::UsdAttribute present = prim ? prim.GetAttribute(token) : PXR_NS::UsdAttribute();
            if (!present) {
                if (ignoreMissing) {
                    continue;
                }
                if (mode != eModeReplace) {
                    failures += describeMissing(stage, path, attributeName);
                    continue;
                }
            }
            if (primvar && !defined) {
                target.array = present && present.GetTypeName().IsArray();
            }
            if (defined && (mode == eModeReplace)) {
                target.array = primvar && defined.GetTypeName().IsArray();
                const PXR_NS::SdfValueTypeName authoredType = target.array ? scalarType.GetArrayType() : scalarType;
                // An opinion of another type than the schema's would not compose as the schema's attribute.
                if (defined.GetTypeName() != authoredType) {
                    failures += tr("%1 on %2 is a %3 attribute of its schema, not a %4 one.")
                                    .arg(attributeText)
                                    .arg(primText)
                                    .arg(QString::fromStdString(defined.GetTypeName().GetAsToken().GetString()))
                                    .arg(QString::fromStdString(authoredType.GetAsToken().GetString()));
                    continue;
                }
                target.custom = false;
                target.uniform = (defined.GetVariability() == PXR_NS::SdfVariabilityUniform);
            }
            if (mode != eModeReplace) {
                target.type = present.GetTypeName();
                target.custom = present.IsCustom();
                target.uniform = (present.GetVariability() == PXR_NS::SdfVariabilityUniform);
                if (primvar) {
                    const PXR_NS::UsdGeomPrimvar existingPrimvar(present);
                    target.interpolation = existingPrimvar ? existingPrimvar.GetInterpolation() : PXR_NS::UsdGeomTokens->constant;
                }
            }
            if (combining) {
                const PXR_NS::SdfValueTypeName presentType = present.GetTypeName();
                const PXR_NS::SdfValueTypeName presentElementType = (primvar && presentType.IsArray()) ? presentType.GetScalarType() : presentType;
                if (presentElementType != scalarType) {
                    failures += tr("%1 on %2 is a %3 attribute, but the Value Type is %4.")
                                    .arg(attributeText)
                                    .arg(primText)
                                    .arg(QString::fromStdString(presentElementType.GetAsToken().GetString()))
                                    .arg(QString::fromStdString(scalarType.GetAsToken().GetString()));
                    continue;
                }
                const bool varying = valueAnimated || present.ValueMightBeTimeVarying();
                readsVaryingValue = readsVaryingValue || varying;
                target.animated = varying && !target.uniform;
                target.frames = target.animated ? sampleFrames : std::vector<double>(1, layerKey.firstFrame);
                bool missing = false;
                bool failed = false;
                bool clamped = false;
                for (double frame : target.frames) {
                    PXR_NS::VtValue current;
                    if (!present.Get(&current, PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(upstream, frame, layerKey.framesPerSecond))) || current.IsEmpty()) {
                        missing = true;
                        break;
                    }
                    existingValues.appendU64((U64)current.GetHash());
                    PXR_NS::VtValue combined;
                    std::string error;
                    bool clampedAtFrame = false;
                    const PXR_NS::VtValue amount = getCombineAmount(description, value, frame);
                    const bool combinedOk = (primvar && target.type.IsArray())
                        ? USDSetAttributeTweak::combineArray(op, current, amount, &combined, &error, &clampedAtFrame)
                        : USDSetAttributeTweak::combine(op, current, amount, &combined, &error, &clampedAtFrame);
                    if (!combinedOk) {
                        // combine's error names C++ types; the attribute's USD type reads better.
                        failures += ((op == USDSetAttributeTweak::Op::Add) ? tr("%1 on %2 is a %3 attribute, which cannot be added to.")
                                                                           : tr("%1 on %2 is a %3 attribute, which cannot be multiplied."))
                                        .arg(attributeText)
                                        .arg(primText)
                                        .arg(QString::fromStdString(target.type.GetAsToken().GetString()));
                        failed = true;
                        break;
                    }
                    clamped = clamped || clampedAtFrame;
                    target.values.push_back(combined);
                }
                if (missing) {
                    if (!ignoreMissing) {
                        failures += describeMissing(stage, path, attributeName);
                    }
                    continue;
                }
                if (failed) {
                    continue;
                }
                if (clamped) {
                    clampedPrims += primText;
                }
            }
            targets.push_back(target);
        }
        if (mode == eModeReplace) {
            existing = USDSetAttributeLookup::lookup(stage, matches, name, primvar);
        }
    }
    if (!failures.isEmpty()) {
        *errorMessage = failures.join(QLatin1Char('\n')).toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    QStringList warnings;
    const std::string referenceWarnings = SceneNodeAuthoring::describeReferenceWarnings(found);
    if (!referenceWarnings.empty()) {
        warnings += QString::fromStdString(referenceWarnings);
    }
    if (existing.found) {
        const QString chosenText = QString::fromStdString(scalarType.GetAsToken().GetString());
        const QString existingType = QString::fromStdString(existing.typeName);
        const QString primText = QString::fromStdString(existing.primPath);
        if (existing.unsupported) {
            warnings += tr("%1 on %2 is a %3 attribute; %3 is not supported.").arg(attributeText).arg(primText).arg(existingType);
        } else if (existingType != chosenText) {
            warnings += tr("%1 on %2 is a %3 attribute; authoring %4 over it").arg(attributeText).arg(primText).arg(existingType).arg(chosenText);
        }
        if (existing.conflict) {
            warnings += tr("%1 has different types on the matched prims: %2 on %3, %4 on %5.")
                            .arg(attributeText)
                            .arg(existingType)
                            .arg(primText)
                            .arg(QString::fromStdString(existing.conflictTypeName))
                            .arg(QString::fromStdString(existing.conflictPath));
        }
    }
    if (!clampedPrims.isEmpty()) {
        warnings += tr("%1 went outside the uint range and was clamped to it on %2.").arg(attributeText).arg(clampedPrims.join(QString::fromUtf8(", ")));
    }
    if (targets.empty()) {
        *outputScene = upstream;
        if (found.paths.empty()) {
            setPersistentMessage(eMessageTypeWarning,
                                 SceneNodeAuthoring::describeNoMatch(pattern, found, tr("the scene is passed through unchanged").toStdString()));
        } else if (warnings.isEmpty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
        }

        return eStatusOK;
    }

    bool anyAnimated = ((mode == eModeReplace) && valueAnimated) || readsVaryingValue;
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64((U64)mode);
    facts.appendBool(ignoreMissing);
    facts.appendU64(targets.size());
    for (const Target& target : targets) {
        facts.appendString(target.path.GetString());
        facts.appendBool(target.custom);
        facts.appendBool(target.uniform);
        facts.appendBool(target.array);
        facts.appendString(target.type.GetAsToken().GetString());
        facts.appendString(target.interpolation.GetString());
        facts.appendBool(target.animated);
        anyAnimated = anyAnimated || target.animated;
    }
    facts.appendU64(existingValues.finalize());
    SceneLayerMemo::AuthorFunc author = [targets, name, attributeName, primvar, mode, scalarType, description, value, valueAnimated](const SceneLayerEdit& edit,
                                                                                                                                     std::string* error) {
        PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!stage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        const PXR_NS::TfToken token(attributeName);
        for (const Target& target : targets) {
            const PXR_NS::UsdPrim prim = stage->OverridePrim(target.path);
            PXR_NS::UsdAttribute attribute;
            bool authored = false;
            if (mode == eModeRemove) {
                attribute = prim ? prim.CreateAttribute(token, target.type, target.custom,
                                                        target.uniform ? PXR_NS::SdfVariabilityUniform : PXR_NS::SdfVariabilityVarying)
                                 : PXR_NS::UsdAttribute();
                if (attribute) {
                    attribute.Block();
                    authored = true;
                }
            } else if (mode != eModeReplace) {
                if (prim && primvar) {
                    attribute = PXR_NS::UsdGeomPrimvarsAPI(prim).CreatePrimvar(PXR_NS::TfToken(name), target.type, target.interpolation).GetAttr();
                } else if (prim) {
                    attribute = prim.CreateAttribute(token, target.type, target.custom,
                                                     target.uniform ? PXR_NS::SdfVariabilityUniform : PXR_NS::SdfVariabilityVarying);
                }
                // The layer's frames are the ones the values were read at, unless an edit to the
                // project range landed since, which leaves this layer unmemoized.
                const auto valueAt = [&target](double frame) {
                    std::size_t i = (std::size_t)(std::lower_bound(target.frames.begin(), target.frames.end(), frame) - target.frames.begin());

                    return target.values[std::min(i, target.values.size() - 1)];
                };
                authored = SceneNodeAuthoring::authorValue(attribute, edit, target.animated, valueAt);
            } else {
                const auto valueAt = [&description, &value, &target](double frame) {
                    const PXR_NS::VtValue scalar = SchemaKnobMapper::getValue(description, value, frame);

                    return target.array ? toOneElementArray(scalar) : scalar;
                };
                if (prim && primvar) {
                    attribute = PXR_NS::UsdGeomPrimvarsAPI(prim).CreatePrimvar(PXR_NS::TfToken(name), target.array ? scalarType.GetArrayType() : scalarType, PXR_NS::UsdGeomTokens->constant).GetAttr();
                } else if (prim) {
                    attribute = prim.CreateAttribute(token, scalarType, target.custom,
                                                     target.uniform ? PXR_NS::SdfVariabilityUniform : PXR_NS::SdfVariabilityVarying);
                }
                authored = SceneNodeAuthoring::authorValue(attribute, edit, valueAnimated && !target.uniform, valueAt);
            }
            if (!authored) {
                *error = tr("USD could not author %1 on %2.")
                             .arg(QString::fromStdString(attributeName))
                             .arg(QString::fromStdString(target.path.GetString()))
                             .toStdString();

                return false;
            }
        }

        return true;
    };

    // Of the input, the layer reads only the metadata, the prims it edits, their schemas' say on
    // the attribute and, to add or multiply, the attribute's values, all of which facts hashes.
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = anyAnimated;
    if (combining) {
        reads.valuesRead = true;
        reads.valuesReadUnder = layerKey;
    }
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (warnings.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    }

    return eStatusOK;
} // USDSetAttribute::renderScene

NATRON_NAMESPACE_EXIT
