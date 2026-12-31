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

#include "USDComponentGeometryVariants.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include <QMetaObject>
#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneComponent.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kInputCount = kUSDComponentGeometryVariantsInputCount;

// What one connected input brings: the entries that flatten into its variant, and its name.
struct InputVariant {
    int input = 0;
    std::string inputName;
    std::string name;
    std::vector<SceneLayerEntry> entries;
};

std::vector<SceneLayerEntry>
withoutContext(const ScenePayload& scene)
{
    std::vector<SceneLayerEntry> kept;

    for (const SceneLayerEntry& entry : SceneOps::getLayers(scene)) {
        if (!entry.context) {
            kept.push_back(entry);
        }
    }

    return kept;
}

// The variant name of the strongest geometry entry, false when there is none.
bool
strongestGeometryName(const std::vector<SceneLayerEntry>& entries,
                      std::string* name)
{
    for (std::vector<SceneLayerEntry>::const_reverse_iterator it = entries.rbegin(); it != entries.rend(); ++it) {
        if (it->componentPart.part == SceneComponentPart::eComponentPartGeometry) {
            *name = it->componentPart.variantName;

            return true;
        }
    }

    return false;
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

QString
fromStd(const std::string& text)
{
    return QString::fromStdString(text);
}
} // anonymous namespace

USDComponentGeometryVariants::USDComponentGeometryVariants(NodePtr node)
    : NativeEffectBase(node)
    , _menuRefreshPending(false)
{
    _menuRefresh.setRerun([this]() { return refreshVariantMenu(); });
}

USDComponentGeometryVariants::~USDComponentGeometryVariants()
{
}

void
USDComponentGeometryVariants::quitBackgroundWork(bool blocking)
{
    _menuRefresh.quit(blocking);
}

const NodeSpec*
USDComponentGeometryVariants::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDComponentGeometryVariants::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobStringPtr variantSet = createKnob<KnobString>(tr("Variant Set"));
    variantSet->setName(kUSDComponentGeometryVariantsParamVariantSet);
    variantSet->setHintToolTip(tr("The name of the variant set of the component's geometry that the inputs become the variants of."));
    variantSet->setAnimationEnabled(false);
    variantSet->setDefaultValue(kComponentGeometryVariantSet);
    page->addKnob(variantSet);
    _variantSet = variantSet;

    KnobStringPtr prefix = createKnob<KnobString>(tr("Prefix"));
    prefix->setName(kUSDComponentGeometryVariantsParamPrefix);
    prefix->setHintToolTip(tr("Text put in front of the name of every variant."));
    prefix->setAnimationEnabled(false);
    page->addKnob(prefix);
    _prefix = prefix;

    KnobChoicePtr working = createKnob<KnobChoice>(tr("Working Variant"));
    working->setName(kUSDComponentGeometryVariantsParamWorkingVariant);
    working->setHintToolTip(tr("The variant the viewer shows. It is only a choice of view: the published component holds every "
                               "variant and selects none of them through this knob."));
    working->setAnimationEnabled(false);
    page->addKnob(working);
    _workingVariant = working;
}

void
USDComponentGeometryVariants::onKnobsLoaded()
{
    NativeEffectBase::onKnobsLoaded();
    scheduleMenuRefresh();
}

void
USDComponentGeometryVariants::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    scheduleMenuRefresh();
}

void
USDComponentGeometryVariants::onNodeHashChanged(U64 hash)
{
    NativeEffectBase::onNodeHashChanged(hash);
    scheduleMenuRefresh();
}

void
USDComponentGeometryVariants::scheduleMenuRefresh()
{
    if (_menuRefreshPending.exchange(true)) {
        return;
    }
    // The hooks that call this fire mid-recompute of a hash, before the upstream scene settled.
    QMetaObject::invokeMethod(this, [this]() {
        _menuRefreshPending = false;
        refreshVariantMenu(); }, Qt::QueuedConnection);
}

std::shared_ptr<SceneMenuJob>
USDComponentGeometryVariants::refreshVariantMenu()
{
    bool noViewer = false;
    const SceneEvaluationContext context = _menuRefresh.getContext(this, &noViewer);
    KnobStringPtr prefixKnob = _prefix.lock();
    const std::string prefix = prefixKnob ? prefixKnob->getValue() : std::string();
    const double time = getCurrentTime();
    std::vector<EffectInstanceWPtr> inputs;
    for (int i = 0; i < kInputCount; ++i) {
        inputs.push_back(EffectInstanceWPtr(getInput(i)));
    }
    SceneMenuRefresh::WorkFunc work = [inputs, prefix, time, context](const SceneMenuJob& job, SceneMenuJob::Result* result) {
        result->lists.resize(1);
        for (const EffectInstanceWPtr& weakInput : inputs) {
            if (job.isCancelled()) {
                return;
            }
            EffectInstancePtr effect = weakInput.lock();
            if (!effect) {
                continue;
            }
            ScenePayload scene;
            std::string error;
            const EffectInstance::RenderRoIRetCode code = effect->evaluateScene(EffectInstance::EvaluateSceneArgs(time, ViewIdx(0), context, job.getAbortInfo()), &scene, &error);
            std::shared_ptr<const EffectInstance> held = std::move(effect);
            SceneNodeAuthoring::releaseOnMainThread(&held);
            std::string name;
            if ((code != EffectInstance::eRenderRoIRetCodeOk) || !strongestGeometryName(withoutContext(scene), &name)) {
                continue;
            }
            name = prefix + name;
            std::vector<std::string>& names = result->lists[0];
            if (std::find(names.begin(), names.end(), name) == names.end()) {
                names.push_back(name);
            }
        }
    };

    return _menuRefresh.start(this, context, noViewer, work, [this](const std::shared_ptr<SceneMenuJob>& job) { applyVariantMenu(job); });
}

bool
USDComponentGeometryVariants::applyVariantMenu(const std::shared_ptr<SceneMenuJob>& job)
{
    if (!_menuRefresh.take(job)) {
        return false;
    }
    KnobChoicePtr working = _workingVariant.lock();
    if (!working) {
        return false;
    }
    return SceneNodeAuthoring::applyMenuChoices(this, std::vector<KnobChoicePtr>(1, working), [&job, &working]() {
        const SceneMenuJob::Result result = job->getResult();
        if (result.lists.empty() || result.lists[0].empty()) {
            return true;
        }
        const std::string previous = working->getActiveEntry().id;
        const std::vector<ChoiceOption> options = makeOptions(result.lists[0]);
        const std::vector<ChoiceOption> current = working->getEntries_mt_safe();
        bool same = current.size() == options.size();
        for (std::size_t i = 0; same && (i < options.size()); ++i) {
            same = (current[i].id == options[i].id) && (current[i].label == options[i].label);
        }
        if (!same) {
            working->populateChoices(options);
        }
        for (std::size_t i = 0; i < options.size(); ++i) {
            if (options[i].id == previous) {
                if (working->getValue() != (int)i) {
                    working->setValue((int)i);
                }
                break;
            }
        }

        return true;
    });
}

StatusEnum
USDComponentGeometryVariants::renderScene(const SceneRenderActionArgs& args,
                                          ScenePayload* outputScene,
                                          std::string* errorMessage)
{
    KnobStringPtr setKnob = _variantSet.lock();
    KnobStringPtr prefixKnob = _prefix.lock();
    KnobChoicePtr workingKnob = _workingVariant.lock();

    if (!setKnob || !prefixKnob || !workingKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }
    const std::string variantSet = setKnob->getValue();
    const std::string prefix = prefixKnob->getValue();
    const std::string working = workingKnob->getActiveEntry().id;

    std::vector<InputVariant> variants;
    std::vector<ScenePayload> connected;
    std::string whyNot;
    std::string problem;
    for (int i = 0; i < kInputCount; ++i) {
        const ScenePayload input = args.getInputScene(i);
        if (input.isEmpty()) {
            continue;
        }
        const EffectInstancePtr source = getInput(i);
        InputVariant variant;
        variant.input = i;
        variant.inputName = source ? source->getScriptName_mt_safe() : std::string();
        if (variant.inputName.empty()) {
            variant.inputName = tr("input %1").arg(i).toStdString();
        }
        variant.entries = withoutContext(input);
        std::string geometryName;
        if (!strongestGeometryName(variant.entries, &geometryName)) {
            problem = tr("%1 has no geometry part: connect the output of a USDComponentGeometry node.").arg(fromStd(variant.inputName)).toStdString();
            break;
        }
        variant.name = prefix + geometryName;
        if (!PXR_NS::SdfSchema::IsValidVariantIdentifier(variant.name).IsAllowed(&whyNot)) {
            problem = tr("%1 has the variant name \"%2\", which is not a valid variant name: %3").arg(fromStd(variant.inputName)).arg(fromStd(variant.name)).arg(fromStd(whyNot)).toStdString();
            break;
        }
        for (const InputVariant& other : variants) {
            if (other.name == variant.name) {
                problem = tr("%1 and %2 both give the variant \"%3\".").arg(fromStd(other.inputName)).arg(fromStd(variant.inputName)).arg(fromStd(variant.name)).toStdString();
                break;
            }
        }
        if (!problem.empty()) {
            break;
        }
        connected.push_back(input);
        variants.push_back(variant);
    }
    if (problem.empty() && variants.empty()) {
        problem = tr("Connect the USDComponentGeometry nodes whose geometry makes the variants.").toStdString();
    }
    if (problem.empty() && !PXR_NS::SdfSchema::IsValidVariantIdentifier(variantSet).IsAllowed(&whyNot)) {
        problem = tr("\"%1\" is not a valid variant set name: %2").arg(fromStd(variantSet)).arg(fromStd(whyNot)).toStdString();
    }
    if (!problem.empty()) {
        *errorMessage = problem;
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    // Unlisted, or not yet listed by the menu: the first variant shows.
    std::string selected = variants.front().name;
    for (const InputVariant& variant : variants) {
        if (variant.name == working) {
            selected = working;
        }
    }

    ContentHasher facts;
    facts.appendString(variantSet);
    facts.appendU64(variants.size());
    for (std::size_t n = 0; n < variants.size(); ++n) {
        facts.appendU64((U64)variants[n].input);
        facts.appendString(variants[n].name);
        facts.appendU64(connected[n].getContentHash());
    }
    const U64 factsDigest = facts.finalize();

    SceneLayerMemo::AuthorFunc author = [variants, connected, variantSet](const SceneLayerEdit& edit, std::string* error) {
        SceneNodeAuthoring::authorLayerMetadata(edit);
        const PXR_NS::SdfPath assetPath = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(kComponentWorkingRoot));
        PXR_NS::SdfPrimSpecHandle asset = PXR_NS::SdfCreatePrimInLayer(edit.layer, assetPath);
        if (!asset) {
            *error = tr("USD could not author %1.").arg(QString::fromStdString(assetPath.GetString())).toStdString();

            return false;
        }
        asset->SetSpecifier(PXR_NS::SdfSpecifierDef);
        asset->SetTypeName("Xform");
        for (const InputVariant& variant : variants) {
            const PXR_NS::SdfLayerRefPtr flat = SceneComponent::flattenEntries(variant.entries);
            if (!flat || !flat->GetPrimAtPath(assetPath)) {
                *error = tr("%1 has no /%2 prim to make a variant of.").arg(fromStd(variant.inputName)).arg(QString::fromUtf8(kComponentWorkingRoot)).toStdString();

                return false;
            }
            if (!SceneComponent::authorVariant(edit.layer, assetPath, variantSet, variant.name, flat, assetPath, error)) {
                return false;
            }
        }
        edit.layer->SetDefaultPrim(PXR_NS::TfToken(kComponentWorkingRoot));
        if (edit.dependencies) {
            std::shared_ptr<SceneLayerDependencies> dependencies = std::make_shared<SceneLayerDependencies>();
            dependencies->stacks = connected;
            *edit.dependencies = dependencies;
        }

        return true;
    };

    // A stack of its own, as USDComponentGeometry's: the author reads the inputs through the facts digest.
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = factsDigest;
    reads.frameRange = false;
    ScenePayload emitted;
    if (!emitSceneLayer(ScenePayload(), reads, author, &emitted, errorMessage)) {
        if (aborted()) {
            return eStatusFailed;
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    SceneComponentPart part;
    part.part = SceneComponentPart::eComponentPartGeometry;
    part.variantSet = variantSet;
    const ScenePayload geometry = SceneOps::tagComponentPart(emitted, part);

    // The selection lives in a layer of its own, flagged as context, which composes in the viewer
    // and which USDComponentOutput leaves out and a USDWrite leaves out when it strips
    // context layers.
    ContentHasher selectionFacts;
    selectionFacts.appendString(variantSet);
    selectionFacts.appendString(selected);
    SceneLayerReads selectionReads;
    selectionReads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    selectionReads.factsDigest = selectionFacts.finalize();
    selectionReads.frameRange = false;
    SceneLayerMemo::Key selectionKey;
    if (!getSceneLayerKey(selectionReads, &selectionKey, errorMessage)) {
        return eStatusFailed;
    }
    SceneLayerMemo::AuthorFunc selectionAuthor = [variantSet, selected](const SceneLayerEdit& edit, std::string* error) {
        SceneNodeAuthoring::authorLayerMetadata(edit);
        const PXR_NS::SdfPath assetPath = PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(kComponentWorkingRoot));
        PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(edit.layer, assetPath);
        if (!spec) {
            *error = tr("USD could not author over %1.").arg(QString::fromStdString(assetPath.GetString())).toStdString();

            return false;
        }
        spec->SetVariantSelection(variantSet, selected);

        return true;
    };
    _selectionMemo.setOwner(getNode());
    ScenePayload withSelection;
    if (!_selectionMemo.produce(selectionKey, geometry, getScriptName_mt_safe() + "-selection", selectionAuthor, &withSelection, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    const std::vector<SceneLayerEntry> stacked = SceneOps::getLayers(withSelection);
    SceneLayerEntry selection = stacked.back();
    selection.context = true;
    *outputScene = SceneOps::appendEntry(geometry, selection);
    clearPersistentMessage(false);

    return eStatusOK;
} // USDComponentGeometryVariants::renderScene

NATRON_NAMESPACE_EXIT
