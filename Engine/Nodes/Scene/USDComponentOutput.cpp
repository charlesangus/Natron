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

#include "USDComponentOutput.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <QMetaObject>
#include <QString>
#include <QStringList>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneComponent.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace {
// The variants of one variant set, in the order the parts author them.
struct VariantSetNames {
    std::string set;
    std::vector<std::string> names;
};

/**
 * @brief The input's parts, flattened, with the variant sets they author on /ASSET, nested ones
 * included. source is the stack they were flattened from: the flattened layers keep its arcs to
 * anonymous layers, which only it keeps alive.
 **/
struct Assembly {
    ScenePayload source;
    ComponentPartEntries entries;
    ComponentParts parts;
    std::vector<VariantSetNames> sets;
    // The variant sets the strongest geometry and material entries name, empty when no part
    // authors them.
    std::string geometrySet;
    std::string materialSet;
};

typedef std::shared_ptr<const Assembly> AssemblyPtr;

void
collectVariantSets(const PXR_NS::SdfPrimSpecHandle& spec,
                   std::vector<VariantSetNames>* sets)
{
    if (!spec) {
        return;
    }
    for (const auto& entry : spec->GetVariantSets()) {
        const PXR_NS::SdfVariantSetSpecHandle variantSet = entry.second;
        if (!variantSet) {
            continue;
        }
        const std::string setName = variantSet->GetName();
        std::vector<VariantSetNames>::iterator found = std::find_if(sets->begin(), sets->end(), [&setName](const VariantSetNames& s) {
            return s.set == setName;
        });
        if (found == sets->end()) {
            sets->push_back(VariantSetNames { setName, std::vector<std::string>() });
            found = sets->end() - 1;
        }
        for (const PXR_NS::SdfVariantSpecHandle& variant : variantSet->GetVariantList()) {
            const std::string variantName = variant->GetName();
            if (std::find(found->names.begin(), found->names.end(), variantName) == found->names.end()) {
                found->names.push_back(variantName);
            }
            collectVariantSets(variant->GetPrimSpec(), sets);
            // The recursion may have grown sets.
            found = std::find_if(sets->begin(), sets->end(), [&setName](const VariantSetNames& s) {
                return s.set == setName;
            });
        }
    }
}

// The variant set of the strongest entry naming one, empty when none does.
std::string
strongestVariantSet(const std::vector<SceneLayerEntry>& entries)
{
    for (std::vector<SceneLayerEntry>::const_reverse_iterator it = entries.rbegin(); it != entries.rend(); ++it) {
        if (!it->componentPart.variantSet.empty()) {
            return it->componentPart.variantSet;
        }
    }

    return std::string();
}

const VariantSetNames*
findSet(const std::vector<VariantSetNames>& sets,
        const std::string& name)
{
    for (const VariantSetNames& s : sets) {
        if (s.set == name) {
            return &s;
        }
    }

    return nullptr;
}

AssemblyPtr
buildAssembly(const ScenePayload& input)
{
    std::shared_ptr<Assembly> assembly = std::make_shared<Assembly>();

    assembly->source = input;
    assembly->entries = SceneComponent::sortEntries(SceneOps::getLayers(input));
    assembly->parts = SceneComponent::flattenParts(assembly->entries);
    const PXR_NS::SdfPath assetPath = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(kComponentWorkingRoot));
    for (const PXR_NS::SdfLayerRefPtr& part : { assembly->parts.geometry, assembly->parts.material, assembly->parts.extra }) {
        if (part) {
            collectVariantSets(part->GetPrimAtPath(assetPath), &assembly->sets);
        }
    }
    const std::string geometrySet = strongestVariantSet(assembly->entries.geometry);
    if (findSet(assembly->sets, geometrySet)) {
        assembly->geometrySet = geometrySet;
    }
    const std::string materialSet = strongestVariantSet(assembly->entries.material);
    if (findSet(assembly->sets, materialSet) && (materialSet != assembly->geometrySet)) {
        assembly->materialSet = materialSet;
    }

    return assembly;
}

// What the parts are flattened from: every entry but the context ones, with their tags.
U64
hashParts(const ScenePayload& input)
{
    ContentHasher hasher;
    U64 count = 0;

    for (const SceneLayerEntry& entry : SceneOps::getLayers(input)) {
        if (entry.context) {
            continue;
        }
        ++count;
        hasher.appendU64(entry.hash);
        hasher.appendU64((U64)entry.componentPart.part);
        hasher.appendString(entry.componentPart.variantSet);
        hasher.appendString(entry.componentPart.variantName);
    }
    hasher.appendU64(count);

    return hasher.finalize();
}

std::vector<ChoiceOption>
makeOptions(const std::vector<std::string>& names)
{
    std::vector<ChoiceOption> options;

    options.reserve(names.size());
    for (const std::string& name : names) {
        options.push_back(ChoiceOption(name, name, ""));
    }

    return options;
}

const std::size_t kMemoCapacity = 8;
} // anonymous namespace

struct USDComponentOutput::Memo {
    std::mutex mutex;
    // Keyed on hashParts(), a few at once, so that a viewer's and a render's evaluations do not
    // flatten again in turn.
    std::map<U64, AssemblyPtr> assemblies;
    // What validating an assembly under some options found, keyed on both.
    std::map<U64, std::vector<ComponentFinding>> findings;
};

USDComponentOutput::USDComponentOutput(NodePtr node)
    : NativeEffectBase(node)
    , _menuRefreshPending(false)
    , _memo(new Memo)
{
    _menuRefresh.setRerun([this]() { return refreshVariantMenus(); });
}

USDComponentOutput::~USDComponentOutput()
{
}

const NodeSpec*
USDComponentOutput::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDComponentOutput::quitBackgroundWork(bool blocking)
{
    _menuRefresh.quit(blocking);
}

std::string
USDComponentOutput::getDefaultRootPrim() const
{
    const std::string scriptName = getScriptName_mt_safe();

    return scriptName.empty() ? std::string("Component") : scriptName;
}

std::string
USDComponentOutput::getRootPath() const
{
    KnobStringPtr rootKnob = _rootPrim.lock();
    const std::string name = rootKnob ? rootKnob->getValue() : std::string();

    if (!PXR_NS::SdfPath::IsValidIdentifier(name) || (name == kComponentClassScope)) {
        return std::string();
    }

    return "/" + name;
}

void
USDComponentOutput::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_rootPrim.lock(), getDefaultRootPrim());
}

void
USDComponentOutput::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobStringPtr rootPrim = createKnob<KnobString>(tr("Root Prim"));
    rootPrim->setName(kUSDComponentOutputParamRootPrim);
    rootPrim->setHintToolTip(tr("The name of the component's root prim, which holds everything the parts author under /ASSET. "
                                "It follows the node's name until you type another."));
    rootPrim->setAnimationEnabled(false);
    rootPrim->setDefaultValue(getDefaultRootPrim());
    page->addKnob(rootPrim);
    _rootPrim = rootPrim;

    KnobBoolPtr classInherits = createKnob<KnobBool>(tr("Class Inherits"));
    classInherits->setName(kUSDComponentOutputParamClassInherits);
    classInherits->setHintToolTip(tr("Make the root prim inherit from the class prim /__class__/<Root Prim>, so that a scene "
                                     "using the component can override every instance of it at once."));
    classInherits->setAnimationEnabled(false);
    classInherits->setDefaultValue(true);
    page->addKnob(classInherits);
    _classInherits = classInherits;

    KnobBoolPtr instanceable = createKnob<KnobBool>(tr("Instanceable"));
    instanceable->setName(kUSDComponentOutputParamInstanceable);
    instanceable->setHintToolTip(tr("Mark the root prim instanceable, so that the copies of the component in a scene share "
                                    "one prototype."));
    instanceable->setAnimationEnabled(false);
    instanceable->setDefaultValue(false);
    page->addKnob(instanceable);
    _instanceable = instanceable;

    KnobBoolPtr setDefaults = createKnob<KnobBool>(tr("Set Default Variants"));
    setDefaults->setName(kUSDComponentOutputParamSetDefaultVariants);
    setDefaults->setHintToolTip(tr("Select a variant of every variant set of the component on its root prim and in each part: "
                                   "the defaults below for the geometry and the materials, the first variant for any other "
                                   "set."));
    setDefaults->setAnimationEnabled(false);
    setDefaults->setDefaultValue(true);
    page->addKnob(setDefaults);
    _setDefaultVariants = setDefaults;

    KnobChoicePtr defaultGeometry = createKnob<KnobChoice>(tr("Default Geometry Variant"));
    defaultGeometry->setName(kUSDComponentOutputParamDefaultGeometryVariant);
    defaultGeometry->setHintToolTip(tr("The variant of the component's geometry selected by default. The menu lists the "
                                       "variants upstream; until it lists any, the first variant is selected."));
    defaultGeometry->setAnimationEnabled(false);
    page->addKnob(defaultGeometry);
    _defaultGeometryVariant = defaultGeometry;

    KnobChoicePtr defaultMaterial = createKnob<KnobChoice>(tr("Default Material Variant"));
    defaultMaterial->setName(kUSDComponentOutputParamDefaultMaterialVariant);
    defaultMaterial->setHintToolTip(tr("The variant of the component's materials selected by default. The menu lists the "
                                       "variants upstream; until it lists any, the first variant is selected."));
    defaultMaterial->setAnimationEnabled(false);
    page->addKnob(defaultMaterial);
    _defaultMaterialVariant = defaultMaterial;

    KnobStringPtr assetName = createKnob<KnobString>(tr("Asset Name"));
    assetName->setName(kUSDComponentOutputParamAssetName);
    assetName->setHintToolTip(tr("The name the component's asset info gives it. Empty takes the root prim's name."));
    assetName->setAnimationEnabled(false);
    page->addKnob(assetName);
    _assetName = assetName;

    KnobStringPtr assetVersion = createKnob<KnobString>(tr("Asset Version"));
    assetVersion->setName(kUSDComponentOutputParamAssetVersion);
    assetVersion->setHintToolTip(tr("The version the component's asset info gives it, such as 1 or v002. Empty authors none."));
    assetVersion->setAnimationEnabled(false);
    page->addKnob(assetVersion);
    _assetVersion = assetVersion;
}

void
USDComponentOutput::refreshKnobsEnabled()
{
    KnobBoolPtr setDefaults = _setDefaultVariants.lock();
    const bool enabled = setDefaults && setDefaults->getValue();

    for (const KnobChoicePtr& menu : { _defaultGeometryVariant.lock(), _defaultMaterialVariant.lock() }) {
        if (menu) {
            menu->setAllDimensionsEnabled(enabled);
        }
    }
}

bool
USDComponentOutput::knobChanged(KnobI* k,
                                ValueChangedReasonEnum /*reason*/,
                                ViewSpec /*view*/,
                                double /*time*/,
                                bool /*originatedFromMainThread*/)
{
    KnobBoolPtr setDefaults = _setDefaultVariants.lock();

    if (setDefaults && (k == setDefaults.get())) {
        refreshKnobsEnabled();

        return true;
    }

    return false;
}

void
USDComponentOutput::onKnobsLoaded()
{
    NativeEffectBase::onKnobsLoaded();
    refreshKnobsEnabled();
    scheduleMenuRefresh();
}

void
USDComponentOutput::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    scheduleMenuRefresh();
}

void
USDComponentOutput::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    scheduleMenuRefresh();
}

void
USDComponentOutput::scheduleMenuRefresh()
{
    if (_menuRefreshPending.exchange(true)) {
        return;
    }
    // The hooks that call this fire mid-recompute of a hash, before the upstream scene settled.
    QMetaObject::invokeMethod(this, [this]() {
        _menuRefreshPending = false;
        refreshVariantMenus(); }, Qt::QueuedConnection);
}

std::shared_ptr<SceneMenuJob>
USDComponentOutput::refreshVariantMenus()
{
    bool noViewer = false;
    const SceneEvaluationContext viewerContext = _menuRefresh.getContext(this, &noViewer);
    const double time = getCurrentTime();
    const std::string rootPath = getRootPath();
    SceneEvaluationContext inputContext = getSceneInputContext(kUSDComponentOutputInputScene, viewerContext, time, ViewIdx(0));
    if (!inputContext.hasSameLoadSet(viewerContext)) {
        inputContext.id = _menuRefresh.getMappedContextId();
    }
    // The input's paths are not the output's: what the search reaches is gathered apart and
    // mapped through the payload arc into the reach the refresh keeps.
    inputContext.reach = std::make_shared<SceneLoadReach>();
    const SceneLoadReachPtr outputReach = viewerContext.reach;
    const EffectInstanceWPtr weakInput(getInput(kUSDComponentOutputInputScene));
    SceneMenuRefresh::WorkFunc work = [weakInput, time, inputContext, outputReach, rootPath](const SceneMenuJob& job, SceneMenuJob::Result* result) {
        if (outputReach && !rootPath.empty()) {
            outputReach->add(std::vector<std::string>(1, rootPath));
        }
        EffectInstancePtr effect = weakInput.lock();
        if (!effect || job.isCancelled()) {
            return;
        }
        ScenePayload scene;
        std::string error;
        const EffectInstance::RenderRoIRetCode code = effect->evaluateScene(EffectInstance::EvaluateSceneArgs(time, ViewIdx(0), inputContext, job.getAbortInfo()), &scene, &error);
        std::shared_ptr<const EffectInstance> held = std::move(effect);
        SceneNodeAuthoring::releaseOnMainThread(&held);
        if (outputReach && !rootPath.empty()) {
            std::vector<std::string> mapped;
            SceneOps::mapReferenceReach(rootPath, "/" kComponentWorkingRoot, inputContext.reach->getPrefixes(), &mapped);
            outputReach->add(mapped);
        }
        if ((code != EffectInstance::eRenderRoIRetCodeOk) || job.isCancelled()) {
            return;
        }
        const AssemblyPtr assembly = buildAssembly(scene);
        result->lists.resize(2);
        if (const VariantSetNames* geometry = findSet(assembly->sets, assembly->geometrySet)) {
            result->lists[0] = geometry->names;
        }
        if (const VariantSetNames* material = findSet(assembly->sets, assembly->materialSet)) {
            result->lists[1] = material->names;
        }
    };

    return _menuRefresh.start(this, viewerContext, noViewer, work, [this](const std::shared_ptr<SceneMenuJob>& job) { applyVariantMenus(job); });
}

bool
USDComponentOutput::applyVariantMenus(const std::shared_ptr<SceneMenuJob>& job)
{
    if (!_menuRefresh.take(job)) {
        return false;
    }
    const SceneMenuJob::Result result = job->getResult();
    // An evaluation that failed lists nothing, which says nothing about the variants.
    if (result.lists.size() < 2) {
        return true;
    }
    KnobChoicePtr geometry = _defaultGeometryVariant.lock();
    KnobChoicePtr material = _defaultMaterialVariant.lock();
    if (geometry) {
        geometry->populateChoices(makeOptions(result.lists[0]));
    }
    if (material) {
        material->populateChoices(makeOptions(result.lists[1]));
    }

    return true;
}

SceneEvaluationContext
USDComponentOutput::getSceneInputContext(int inputNb,
                                         const SceneEvaluationContext& ctx,
                                         double /*time*/,
                                         ViewIdx /*view*/) const
{
    if (inputNb != kUSDComponentOutputInputScene) {
        return ctx;
    }
    const std::string rootPath = getRootPath();
    if (rootPath.empty()) {
        return SceneEvaluationContext(ctx.id, std::make_shared<const SceneLoadSet>(SceneLoadSet::none()));
    }

    // The input is what the component's payload arc brings in: its /ASSET is the output's root.
    return SceneEvaluationContext(ctx.id, SceneOps::mapReferenceLoadSet(ctx.loadSet, rootPath, "/" kComponentWorkingRoot));
}

void
USDComponentOutput::mapSceneInputReach(int inputNb,
                                       double /*time*/,
                                       ViewIdx /*view*/,
                                       const std::vector<std::string>& in,
                                       std::vector<std::string>* out) const
{
    if (inputNb != kUSDComponentOutputInputScene) {
        *out = in;

        return;
    }
    out->clear();
    const std::string rootPath = getRootPath();
    if (rootPath.empty()) {
        return;
    }
    SceneOps::mapReferenceReach(rootPath, "/" kComponentWorkingRoot, in, out);
}

StatusEnum
USDComponentOutput::writeFrameRange(int /*firstFrame*/,
                                    int /*lastFrame*/,
                                    ViewIdx /*view*/)
{
    setPersistentMessage(eMessageTypeError, tr("Writing the component's folder is not available yet.").toStdString());

    return eStatusFailed;
}

StatusEnum
USDComponentOutput::renderScene(const SceneRenderActionArgs& args,
                                ScenePayload* outputScene,
                                std::string* errorMessage)
{
    KnobStringPtr rootKnob = _rootPrim.lock();
    KnobBoolPtr classKnob = _classInherits.lock();
    KnobBoolPtr instanceableKnob = _instanceable.lock();
    KnobBoolPtr setDefaultsKnob = _setDefaultVariants.lock();
    KnobChoicePtr geometryKnob = _defaultGeometryVariant.lock();
    KnobChoicePtr materialKnob = _defaultMaterialVariant.lock();
    KnobStringPtr assetNameKnob = _assetName.lock();
    KnobStringPtr assetVersionKnob = _assetVersion.lock();

    if (!rootKnob || !classKnob || !instanceableKnob || !setDefaultsKnob || !geometryKnob || !materialKnob || !assetNameKnob || !assetVersionKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }

    ComponentOptions options;
    options.name = rootKnob->getValue();
    options.assetName = assetNameKnob->getValue();
    options.assetVersion = assetVersionKnob->getValue();
    options.classInherits = classKnob->getValue();
    options.instanceable = instanceableKnob->getValue();
    const bool setDefaults = setDefaultsKnob->getValue();
    const std::string geometryChoice = geometryKnob->getActiveEntry().id;
    const std::string materialChoice = materialKnob->getActiveEntry().id;

    const ScenePayload input = args.getInputScene(kUSDComponentOutputInputScene);
    const U64 partsKey = hashParts(input);
    AssemblyPtr assembly;
    {
        std::lock_guard<std::mutex> lock(_memo->mutex);
        const std::map<U64, AssemblyPtr>::const_iterator found = _memo->assemblies.find(partsKey);
        if (found != _memo->assemblies.end()) {
            assembly = found->second;
        }
    }
    if (!assembly) {
        assembly = buildAssembly(input);
        std::lock_guard<std::mutex> lock(_memo->mutex);
        if (_memo->assemblies.size() >= kMemoCapacity) {
            _memo->assemblies.clear();
        }
        _memo->assemblies[partsKey] = assembly;
    }

    if (setDefaults) {
        for (const VariantSetNames& variantSet : assembly->sets) {
            if (variantSet.names.empty()) {
                continue;
            }
            std::string selected = variantSet.names.front();
            if ((variantSet.set == assembly->geometrySet) && !geometryChoice.empty()) {
                selected = geometryChoice;
            } else if ((variantSet.set == assembly->materialSet) && !materialChoice.empty()) {
                selected = materialChoice;
            }
            options.defaultVariants.push_back(std::make_pair(variantSet.set, selected));
        }
    }

    ContentHasher optionsHasher;
    optionsHasher.appendU64(partsKey);
    optionsHasher.appendString(options.name);
    optionsHasher.appendString(options.assetName);
    optionsHasher.appendString(options.assetVersion);
    optionsHasher.appendBool(options.classInherits);
    optionsHasher.appendBool(options.instanceable);
    optionsHasher.appendU64(options.defaultVariants.size());
    for (const std::pair<std::string, std::string>& selection : options.defaultVariants) {
        optionsHasher.appendString(selection.first);
        optionsHasher.appendString(selection.second);
    }
    const U64 optionsKey = optionsHasher.finalize();

    std::vector<ComponentFinding> findings;
    bool validated = false;
    {
        std::lock_guard<std::mutex> lock(_memo->mutex);
        const std::map<U64, std::vector<ComponentFinding>>::const_iterator found = _memo->findings.find(optionsKey);
        if (found != _memo->findings.end()) {
            findings = found->second;
            validated = true;
        }
    }
    if (!validated) {
        findings = SceneComponent::validateComponent(assembly->entries, assembly->parts, options);
        std::lock_guard<std::mutex> lock(_memo->mutex);
        if (_memo->findings.size() >= 2 * kMemoCapacity) {
            _memo->findings.clear();
        }
        _memo->findings[optionsKey] = findings;
    }
    QStringList errors;
    QStringList warnings;
    for (const ComponentFinding& finding : findings) {
        (finding.error ? errors : warnings) += finding.message;
    }
    if (!errors.isEmpty()) {
        *errorMessage = errors.join(QLatin1Char('\n')).toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    options.aborted = [this]() {
        return aborted();
    };
    SceneLayerMemo::AuthorFunc author = [assembly, options](const SceneLayerEdit& edit, std::string* error) {
        ComponentOptions framed = options;
        framed.firstFrame = edit.firstFrame;
        framed.lastFrame = edit.lastFrame;
        const ComponentLayers layers = SceneComponent::assembleComponent(assembly->parts, framed, error);
        if (!layers.top) {
            return false;
        }
        edit.layer->TransferContent(layers.top);
        SceneNodeAuthoring::authorLayerMetadata(edit);
        // The component keeps the time codes of its parts, whose samples it holds unconverted.
        edit.layer->SetTimeCodesPerSecond(layers.top->GetTimeCodesPerSecond());
        if (!edit.dependencies) {
            *error = tr("USD could not keep the component's layers.").toStdString();

            return false;
        }
        std::shared_ptr<SceneLayerDependencies> dependencies = std::make_shared<SceneLayerDependencies>();
        for (const PXR_NS::SdfLayerRefPtr& layer : { layers.payload, layers.geo, layers.mtl, layers.extra }) {
            if (layer) {
                dependencies->layers.push_back(layer);
            }
        }
        dependencies->stacks.push_back(assembly->source);
        *edit.dependencies = dependencies;

        return true;
    };

    // A stack of its own: the component's top layer, which reads the input through the parts and
    // the extents hint through the frame range.
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = optionsKey;
    reads.frameRange = true;
    if (!emitSceneLayer(ScenePayload(), reads, author, outputScene, errorMessage)) {
        if (aborted()) {
            return eStatusFailed;
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    if (warnings.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    }

    return eStatusOK;
} // USDComponentOutput::renderScene

NATRON_NAMESPACE_EXIT
