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

#include "USDMaterialBuilder.h"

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
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/Shaders/PreviewTranslation.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderBuilderSupport.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

USDMaterialBuilder::USDMaterialBuilder(const NodePtr& node)
    : NetworkBuilder(node, builderTargets())
{
}

std::vector<std::string>
USDMaterialBuilder::builderTargets()
{
    return { kShaderTargetCycles, kShaderTargetMoonRay, kShaderTargetMaterialX, kShaderTargetPreview };
}

USDMaterialBuilder::~USDMaterialBuilder()
{
}

std::string
USDMaterialBuilder::getPluginDescription() const
{
    return "Builds a material from a network of shader nodes. Dive into the node to add shaders "
           "and connect their ports. The material has one output per renderer whose terminal of the "
           "Output node is connected, and only the shaders those terminals reach. Unless the "
           "Preview Surface terminal is connected, the material also gets a USD Preview Surface "
           "translated from its Cycles surface, or its MoonRay surface when Cycles has none, which "
           "the viewport and renderers without a network of their own draw.";
}

void
USDMaterialBuilder::getPluginGrouping(std::list<std::string>* grouping) const
{
    const QStringList levels = QString::fromUtf8(PLUGIN_GROUP_USD_MATERIALS).split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& level : levels) {
        grouping->push_back(level.toStdString());
    }
}

void
USDMaterialBuilder::initializeKnobs()
{
    NodeGroup::initializeKnobs();

    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, tr("Controls"));

    _primPath = createScenePrimPathKnob(this, page, getSceneNodeDefaultPrimPath(this, "Material"),
                                        tr("The path of the material prim the node authors. Each renderer's shaders are authored "
                                           "under it, in a scope named after the renderer."));
    _rendererCheck.createKnobs(this, page);
}

bool
USDMaterialBuilder::knobChanged(KnobI* k,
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
USDMaterialBuilder::onNetworkEdited()
{
    _rendererCheck.scheduleRefresh(*this);
}

void
USDMaterialBuilder::onKnobsLoaded()
{
    NetworkBuilder::onKnobsLoaded();
    _rendererCheck.scheduleRefresh(*this);
}

std::vector<RendererSupport::UnsupportedNode>
USDMaterialBuilder::refreshRendererCheck()
{
    return _rendererCheck.refresh(*this);
}

void
USDMaterialBuilder::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_primPath.lock(), getSceneNodeDefaultPrimPath(this, "Material"));
}

void
USDMaterialBuilder::populateNewGraph()
{
    const NodeGroupPtr graph = std::dynamic_pointer_cast<NodeGroup>(shared_from_this());
    if (!graph || getResultNode()) {
        return;
    }
    CreateNodeArgs args(PLUGINID_NATRON_SHADEROUTPUT, graph);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
    const NodePtr output = getApp()->createNode(args);
    ignore_result(createGraphViewer(output));
}

U64
USDMaterialBuilder::getSceneLayerAuthorCount() const
{
    return _sceneLayer.getAuthorCount();
}

StatusEnum
USDMaterialBuilder::getPreferredMetadataAt(double /*time*/,
                                           ViewIdx /*view*/,
                                           NodeMetadata& metadata)
{
    ShaderBuilderSupport::addNetworkFrameVarying(*this, metadata);

    return eStatusOK;
}

StatusEnum
USDMaterialBuilder::renderScene(const SceneRenderActionArgs& args,
                                ScenePayload* outputScene,
                                std::string* errorMessage)
{
    const NodePtr result = getResultNode();
    // The images fed to the builder's inputs, by identity and hash without rendering them: an
    // upstream image edit re-authors this layer and no other.
    ShaderAuthoring::InputTextures textures;
    ContentHasher facts;
    ShaderBuilderSupport::gatherInputTextures(*this, &textures, &facts);
    // Gathered on every evaluation, not only when the layer is authored, since this clears
    // messages.
    std::vector<std::string> warnings;
    const PreviewTranslation::PreviewMap& previewMap = PreviewTranslation::builtinPreviewMap();
    if (!PreviewTranslation::authorMaterial(result, previewMap, PXR_NS::UsdStageRefPtr(), PXR_NS::SdfPath(), NULL, textures, &warnings, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    const KnobStringPtr primPath = _primPath.lock();
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    const SceneLayerMemo::AuthorFunc author = [&result, &primPath, &textures, &previewMap](const SceneLayerEdit& edit, std::string* error) {
        PXR_NS::SdfPath path;
        if (!SceneNodeAuthoring::getPrimPath(primPath, &path, error)) {
            return false;
        }
        const PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!stage) {
            return false;
        }
        std::vector<std::string> gathered;

        return PreviewTranslation::authorMaterial(result, previewMap, stage, path, &edit, textures, &gathered, error);
    };
    if (!_sceneLayer.emitLayer(*this, ScenePayload(), reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    // Repeated here because a consumer's prepare() warns once, and this clears messages.
    ShaderBuilderSupport::appendLiveTextureWarnings(textures, args.time, &warnings);
    ShaderBuilderSupport::showWarnings(*this, warnings);

    return eStatusOK;
} // USDMaterialBuilder::renderScene

NATRON_NAMESPACE_EXIT
