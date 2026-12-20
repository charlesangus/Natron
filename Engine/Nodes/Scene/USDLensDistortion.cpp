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

#include "USDLensDistortion.h"

#include <algorithm>
#include <string>
#include <tuple>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Nodes/Transform/LensDistortion.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/UndoRecorder.h"

NATRON_NAMESPACE_ENTER

namespace {
struct CameraTarget {
    PXR_NS::SdfPath camera;
    // The lenses Append keeps first, read from the input: its natron:lenses targets, or its child lenses when it authors none.
    PXR_NS::SdfPathVector lenses;
};
} // anonymous namespace

USDLensDistortion::USDLensDistortion(NodePtr node)
    : NativeEffectBase(node)
{
}

USDLensDistortion::~USDLensDistortion()
{
}

const NodeSpec*
USDLensDistortion::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDLensDistortion::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _primPattern.create(this, page, kUSDLensDistortionParamPrimPattern, tr("Prim Pattern"),
                        tr("The cameras to author the lens on; matches that are not cameras are skipped."));

    KnobStringPtr lensName = createKnob<KnobString>(tr("Lens Name"));
    lensName->setName(kUSDLensDistortionParamLensName);
    lensName->setHintToolTip(tr("The name of the lens prim, a child of each camera."));
    lensName->setDefaultValue("lens");
    lensName->setAnimationEnabled(false);
    page->addKnob(lensName);
    _lensName = lensName;

    KnobChoicePtr addToLenses = createKnob<KnobChoice>(tr("Add To Lenses"));
    addToLenses->setName(kUSDLensDistortionParamAddToLenses);
    addToLenses->setHintToolTip(tr("How the lens joins the lenses each camera lists, the first of which is its default."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("append", tr("Append").toStdString(),
                                       tr("Lists the lens after the lenses the camera already lists, which stay first.").toStdString()));
        options.push_back(ChoiceOption("replace", tr("Replace").toStdString(),
                                       tr("Makes the lens the only one the camera lists.").toStdString()));
        addToLenses->populateChoices(options);
    }
    addToLenses->setDefaultValue((int)eAddToLensesAppend);
    addToLenses->setAnimationEnabled(false);
    page->addKnob(addToLenses);
    _addToLenses = addToLenses;

    KnobGroupPtr lensGroup = createKnob<KnobGroup>(tr("Lens"));
    lensGroup->setName("lens");
    lensGroup->setHintToolTip(tr("The lens distortion authored on each camera."));
    lensGroup->setDefaultValue(true);
    page->addKnob(lensGroup);

    _lens.create(this, lensGroup);

    KnobChoicePtr sourceNode = createKnob<KnobChoice>(tr("Source Node"));
    sourceNode->setName(kUSDLensDistortionParamSourceNode);
    sourceNode->setHintToolTip(tr("The LensDistortion node of this group to copy the lens from."));
    sourceNode->setAnimationEnabled(false);
    sourceNode->setEvaluateOnChange(false);
    sourceNode->setHashExempt(true);
    page->addKnob(sourceNode);
    _sourceNode = sourceNode;

    KnobButtonPtr copy = createKnob<KnobButton>(tr("Copy From Lens Distortion"));
    copy->setName(kUSDLensDistortionParamCopyFromLensDistortion);
    copy->setHintToolTip(tr("Copies the model and the distortion parameters, with their keyframes, from the Source Node into the Lens group. "
                            "A source that reads its parameters from a file copies the values it read, not the file."));
    page->addKnob(copy);
    _copyFromLensDistortion = copy;

    refreshSourceMenu();
}

void
USDLensDistortion::refreshSourceMenu()
{
    KnobChoicePtr menu = _sourceNode.lock();
    if (!menu) {
        return;
    }
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption(kUSDLensDistortionSourceNodeNone, tr("None").toStdString(), ""));
    NodePtr self = getNode();
    NodeCollectionPtr group = self ? self->getGroup() : NodeCollectionPtr();
    if (group) {
        for (const NodePtr& node : group->getNodes()) {
            if (node && node->isActivated() && (node->getPluginID() == PLUGINID_NATRON_LENSDISTORTION)) {
                const std::string name = node->getScriptName_mt_safe();
                options.push_back(ChoiceOption(name, name, ""));
            }
        }
    }
    const std::string picked = menu->getActiveEntry().id;
    const std::vector<ChoiceOption> current = menu->getEntries_mt_safe();
    bool same = current.size() == options.size();
    for (std::size_t i = 0; same && (i < options.size()); ++i) {
        same = (current[i].id == options[i].id);
    }
    if (!same) {
        menu->populateChoices(options);
    }
    for (std::size_t i = 0; i < options.size(); ++i) {
        if (options[i].id == picked) {
            if (menu->getValue() != (int)i) {
                menu->setValue((int)i);
            }
            break;
        }
    }
}

void
USDLensDistortion::copyFromSourceNode()
{
    refreshSourceMenu();
    KnobChoicePtr menu = _sourceNode.lock();
    NodePtr self = getNode();
    NodeCollectionPtr group = self ? self->getGroup() : NodeCollectionPtr();
    const std::string name = menu ? menu->getActiveEntry().id : std::string();
    if (name.empty() || (name == kUSDLensDistortionSourceNodeNone) || !group) {
        setPersistentMessage(eMessageTypeWarning, tr("Choose a LensDistortion node in Source Node first.").toStdString());

        return;
    }
    NodePtr source = group->getNodeByName(name);
    if (!source || (source->getPluginID() != PLUGINID_NATRON_LENSDISTORTION)) {
        setPersistentMessage(eMessageTypeWarning, tr("\"%1\" is not a LensDistortion node of this group.").arg(QString::fromStdString(name)).toStdString());

        return;
    }
    KnobChoicePtr sourceModel = std::dynamic_pointer_cast<KnobChoice>(source->getKnobByName(kLensDistortionParamModel));
    if (!sourceModel) {
        setPersistentMessage(eMessageTypeWarning, tr("\"%1\" has no model knob to copy.").arg(QString::fromStdString(name)).toStdString());

        return;
    }

    UndoStepGuard step(getApp(), tr("Copy From Lens Distortion").toStdString());
    KnobChoicePtr model = _lens.model.lock();
    std::vector<std::tuple<KnobDoublePtr, KnobDoublePtr, int>> copies;
    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        KnobDoublePtr dst = _lens.params[def.param].lock();
        KnobDoublePtr src = std::dynamic_pointer_cast<KnobDouble>(source->getKnobByName(def.name));
        if (dst && src) {
            copies.emplace_back(dst, src, std::min(def.dimensions, std::min(dst->getDimension(), src->getDimension())));
        }
    }
    recordKnobEdit(model);
    for (const std::tuple<KnobDoublePtr, KnobDoublePtr, int>& copy : copies) {
        recordKnobEdit(std::get<0>(copy));
    }
    beginChanges();
    if (model) {
        model->setValueFromID(sourceModel->getActiveEntry().id, 0);
    }
    for (const auto& [dst, src, dimensions] : copies) {
        for (int d = 0; d < dimensions; ++d) {
            dst->cloneAndUpdateGui(src.get(), d, d);
        }
    }
    _lens.updateVisibility();
    endChanges();
    clearPersistentMessage(false);
}

void
USDLensDistortion::onKnobsLoaded()
{
    refreshSourceMenu();
    _lens.updateVisibility();
}

bool
USDLensDistortion::knobChanged(KnobI* k,
                               ValueChangedReasonEnum /*reason*/,
                               ViewSpec /*view*/,
                               double /*time*/,
                               bool /*originatedFromMainThread*/)
{
    if (KnobButtonPtr copy = _copyFromLensDistortion.lock(); copy && (k == copy.get())) {
        copyFromSourceNode();

        return true;
    }
    if (_lens.isModel(k)) {
        _lens.updateVisibility();

        return true;
    }

    return false;
}

StatusEnum
USDLensDistortion::renderScene(const SceneRenderActionArgs& args,
                               ScenePayload* outputScene,
                               std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    const std::string pattern = _primPattern.getExpression();
    KnobStringPtr lensNameKnob = _lensName.lock();
    KnobChoicePtr addKnob = _addToLenses.lock();
    if (!lensNameKnob || !addKnob) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }
    const std::string lensName = lensNameKnob->getValue();
    const SceneLens::AddMode mode = (addKnob->getValue() == (int)eAddToLensesReplace) ? SceneLens::eAddModeReplace : SceneLens::eAddModeAppend;

    if (!PrimSelector::validate(pattern, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (upstream.isEmpty() || PrimSelector::isBlank(pattern)) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }
    if (!PXR_NS::SdfPath::IsValidIdentifier(lensName)) {
        *errorMessage = tr("\"%1\" is not a valid lens name: use letters, digits and underscores, not starting with a digit.")
                            .arg(QString::fromStdString(lensName))
                            .toStdString();
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    SceneQueryPool::Lease lease;
    SceneNodeAuthoring::PatternMatches found;
    if (!SceneNodeAuthoring::matchPattern(&_matches, upstream, pattern, args.context, 0, SceneNodeAuthoring::PatternFilter(), &lease, &found, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (found.paths.empty()) {
        *outputScene = upstream;
        setPersistentMessage(eMessageTypeWarning,
                             SceneNodeAuthoring::describeNoMatch(pattern, found, tr("the scene is passed through unchanged").toStdString()));

        return eStatusOK;
    }
    if (!lease.isValid()) {
        lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
    }
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        if (errorMessage->empty()) {
            *errorMessage = tr("USD could not compose the input scene.").toStdString();
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    const PXR_NS::TfToken lensToken(lensName);
    std::vector<CameraTarget> cameras;
    for (const PXR_NS::SdfPath& path : found.paths) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim || !prim.IsA<PXR_NS::UsdGeomCamera>()) {
            continue;
        }
        const PXR_NS::UsdPrim existing = stage->GetPrimAtPath(path.AppendChild(lensToken));
        if (existing && !SceneLens::isLens(existing) && !existing.GetTypeName().IsEmpty()) {
            *errorMessage = tr("%1 is a %2 in the input scene, not a lens.")
                                .arg(QString::fromStdString(existing.GetPath().GetString()))
                                .arg(QString::fromStdString(existing.GetTypeName().GetString()))
                                .toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        CameraTarget target;
        target.camera = path;
        if (mode == SceneLens::eAddModeAppend) {
            target.lenses = SceneLens::appendBaseTargets(prim);
        }
        cameras.push_back(target);
    }
    if (cameras.empty()) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }

    SceneLayerMemo::AuthorFunc author = [this, cameras, lensName, mode](const SceneLayerEdit& edit,
                                                                        std::string* error) {
        SceneLens::LensValues values;
        if (!_lens.fill(edit, &values, error)) {
            return false;
        }
        PXR_NS::UsdStageRefPtr layerStage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!layerStage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        for (const CameraTarget& target : cameras) {
            if (!SceneLens::authorLensOver(layerStage, target.camera, lensName, values, mode, target.lenses, error)) {
                return false;
            }
        }

        return true;
    };

    // Of the input, the layer reads only which cameras match and, for Append, the lenses they
    // list: an edit upstream that keeps those re-stacks the layer without authoring it again.
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(cameras.size());
    for (const CameraTarget& target : cameras) {
        facts.appendString(target.camera.GetString());
        facts.appendU64(target.lenses.size());
        for (const PXR_NS::SdfPath& lens : target.lenses) {
            facts.appendString(lens.GetString());
        }
    }
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    clearPersistentMessage(false);

    return eStatusOK;
} // USDLensDistortion::renderScene

NATRON_NAMESPACE_EXIT
