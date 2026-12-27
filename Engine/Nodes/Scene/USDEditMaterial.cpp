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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "USDEditMaterial.h"

#include <algorithm>
#include <string>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MaterialEditAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.h"
#include "Engine/Nodes/Scene/Shaders/ShaderBuilderSupport.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Plugin.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

USDEditMaterial::USDEditMaterial(const NodePtr& node)
    : NetworkBuilder(node, builderTargets())
{
}

std::vector<std::string>
USDEditMaterial::builderTargets()
{
    return USDMaterialBuilder::builderTargets();
}

void
USDEditMaterial::describePlugin(Plugin* plugin)
{
    if (!plugin) {
        return;
    }
    plugin->setFirstInputDataKind(true, eDataKindScene);
    plugin->setInputDataKinds({ eDataKindScene, eDataKindImage });
    plugin->setOutputDataKind(eDataKindScene);
    plugin->setPrimPathKnob(kUSDEditMaterialParamMaterialPath, false);
}

USDEditMaterial::~USDEditMaterial()
{
}

std::string
USDEditMaterial::getPluginDescription() const
{
    return "Edits a material already in the scene as a network of shader nodes. Pick the material "
           "with Material Path, then dive into the node to change its shaders. Only what is "
           "changed is written back, at the material's own path, so the prims it is assigned to "
           "keep it. With nothing changed, or no material at Material Path, the scene passes "
           "through as it came in.";
}

void
USDEditMaterial::getPluginGrouping(std::list<std::string>* grouping) const
{
    const QStringList levels = QString::fromUtf8(PLUGIN_GROUP_USD_MATERIALS).split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& level : levels) {
        grouping->push_back(level.toStdString());
    }
}

DataKindEnum
USDEditMaterial::getInputDataKind(int inputNb) const
{
    const NodePtr input = getGroupInputNode(inputNb);
    const EffectInstancePtr effect = input ? input->getEffectInstance() : EffectInstancePtr();

    return dynamic_cast<const ShaderSceneInputNode*>(effect.get()) ? eDataKindScene : eDataKindImage;
}

void
USDEditMaterial::initializeKnobs()
{
    NodeGroup::initializeKnobs();

    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, tr("Controls"));

    KnobStringPtr materialPath = AppManager::createKnob<KnobString>(this, tr("Material Path"));
    materialPath->setName(kUSDEditMaterialParamMaterialPath);
    materialPath->setHintToolTip(tr("The material in the scene to edit, such as /materials/Metal. The edited material "
                                    "keeps this path. Empty, or a path holding no material, passes the scene through."));
    materialPath->setAnimationEnabled(false);
    materialPath->setPrimPathHint(KnobString::ePrimPathHintPath);
    page->addKnob(materialPath);
    _materialPath = materialPath;

    // Write-back compares the network against what was read, so the record outlives the session;
    // it describes the network, not what it renders.
    KnobStringPtr baseline = AppManager::createKnob<KnobString>(this, tr("Material Baseline"));
    baseline->setName(kMaterialNetworkLoaderParamBaseline);
    baseline->setAnimationEnabled(false);
    baseline->setEvaluateOnChange(false);
    baseline->setSecret(true);
    baseline->setHashExempt(true);
    page->addKnob(baseline);

    _rendererCheck.createKnobs(this, page);
}

bool
USDEditMaterial::knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread)
{
    if (_rendererCheck.isCheckKnob(k)) {
        ignore_result(refreshRendererCheck());

        return true;
    }

    return NetworkBuilder::knobChanged(k, reason, view, time, originatedFromMainThread);
}

void
USDEditMaterial::onNetworkEdited()
{
    _rendererCheck.scheduleRefresh(*this);
}

void
USDEditMaterial::onKnobsLoaded()
{
    NetworkBuilder::onKnobsLoaded();
    _rendererCheck.scheduleRefresh(*this);
}

std::vector<RendererSupport::UnsupportedNode>
USDEditMaterial::refreshRendererCheck()
{
    return _rendererCheck.refresh(*this);
}

void
USDEditMaterial::populateNewGraph()
{
    const NodeGroupPtr graph = std::dynamic_pointer_cast<NodeGroup>(shared_from_this());
    if (!graph || (getNInputs() > 0) || getResultNode()) {
        return;
    }
    const auto create = [this, &graph](const std::string& pluginId, const std::string& name) {
        CreateNodeArgs args(pluginId, graph);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        if (!name.empty()) {
            args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);
        }

        return getApp()->createNode(args);
    };
    const NodePtr scene = create(PLUGINID_NATRON_SHADERSCENEINPUT, "Scene");
    const NodePtr output = create(PLUGINID_NATRON_SHADEROUTPUT, std::string());
    if (!scene || !output) {
        return;
    }
    // Without a GUI the nodes have no size, so a typical one keeps them apart.
    double width = 0.;
    double height = 0.;
    scene->getSize(&width, &height);
    scene->setPosition(0., 0.);
    output->setPosition(std::max(width, 120.) * 6., 0.);
}

StatusEnum
USDEditMaterial::getPreferredMetadataAt(double /*time*/,
                                        ViewIdx /*view*/,
                                        NodeMetadata& metadata)
{
    ShaderBuilderSupport::addNetworkFrameVarying(*this, metadata);

    return eStatusOK;
}

StatusEnum
USDEditMaterial::renderScene(const SceneRenderActionArgs& args,
                             ScenePayload* outputScene,
                             std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(kUSDEditMaterialInputScene);

    // Taken before any knob is read, so that an edit landing during the reads moves the key the
    // layer is emitted under past this one and the values read are not memoized under it.
    SceneLayerMemo::Key layerKey;
    if (!SceneLayerEmitter::getKey(*this, SceneLayerReads(), &layerKey, errorMessage)) {
        return eStatusFailed;
    }

    const KnobStringPtr pathKnob = _materialPath.lock();
    const std::string materialPath = pathKnob ? QString::fromStdString(pathKnob->getValue()).trimmed().toStdString() : std::string();
    const KnobStringBasePtr baselineKnob = std::dynamic_pointer_cast<KnobStringBase>(getKnobByName(kMaterialNetworkLoaderParamBaseline));
    MaterialNetworkLoader::MaterialBaseline baseline;
    const bool loaded = baselineKnob && MaterialNetworkLoader::MaterialBaseline::fromString(baselineKnob->getValue(), &baseline) && !baseline.material.empty();
    const auto passThrough = [this, &upstream, outputScene]() {
        *outputScene = upstream;
        ShaderBuilderSupport::showWarnings(*this, std::vector<std::string>());

        return eStatusOK;
    };
    if (!loaded || upstream.isEmpty() || !PXR_NS::SdfPath::IsValidPathString(materialPath)) {
        return passThrough();
    }
    const PXR_NS::SdfPath path(materialPath);
    if (!path.IsAbsolutePath() || !path.IsPrimPath()) {
        return passThrough();
    }

    MaterialEditAuthoring::MaterialEdits edits;
    {
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(upstream, args.getInputContext(kUSDEditMaterialInputScene).loadSet, errorMessage);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (!PXR_NS::UsdShadeMaterial(stage->GetPrimAtPath(path))) {
            return passThrough();
        }
        SceneLayerEdit sampling;
        sampling.upstream = upstream;
        sampling.firstFrame = layerKey.firstFrame;
        sampling.lastFrame = layerKey.lastFrame;
        sampling.framesPerSecond = layerKey.framesPerSecond;
        edits = MaterialEditAuthoring::gatherEdits(getNode(), baseline, stage, sampling);
    }

    ContentHasher facts;
    facts.appendString(materialPath);
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    edits.appendFacts(&facts);
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = edits.isAnimated();
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    const SceneLayerMemo::AuthorFunc author = [&edits](const SceneLayerEdit& edit, std::string* error) {
        const PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);

        return stage && MaterialEditAuthoring::authorEdits(edits, stage, edit, error);
    };
    if (!_sceneLayer.emitLayer(*this, upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    ShaderBuilderSupport::showWarnings(*this, edits.warnings);

    return eStatusOK;
} // USDEditMaterial::renderScene

ShaderSceneInputNode::ShaderSceneInputNode(NodePtr node)
    : NetworkNode(node)
{
}

void
registerShaderSceneInputPlugin()
{
    static bool done = false;

    if (done) {
        return;
    }
    done = true;
    NetworkNodeLayout layout;
    layout.pluginId = PLUGINID_NATRON_SHADERSCENEINPUT;
    layout.label = "Scene";
    layout.description = "The scene the material is edited in, on the node's first input. The material "
                         "the node edits is read from it, and the edited material goes back into it.";
    layout.grouping = "Shader";
    layout.targets = USDEditMaterial::builderTargets();
    layout.graphInput = true;
    layout.unlisted = true;
    layout.buildEffect = &ShaderSceneInputNode::BuildEffect;
    const NetworkNodeLayout* added = NetworkNode::addLayout(layout);
    if (added) {
        (void)NetworkNode::registerPlugin(*added);
    }
}

NATRON_NAMESPACE_EXIT
