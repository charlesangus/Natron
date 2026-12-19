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

#include <iterator>
#include <list>
#include <string>
#include <utility>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/Shaders/PreviewTranslation.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/VdbMapStore.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kLiveTextureLayer = "rgba";

// The kept VDB evaluation results of each builder: the renders' contexts and a few viewers', and
// a frame of each still filtering while the next is evaluated.
const std::size_t kVdbPinSets = 8;

// The VDB grids of the geometry input brings in at time, unversioned until authoring names them.
EffectInstance::RenderRoIRetCode
gatherVolume(const EffectInstancePtr& input,
             double time,
             ViewIdx view,
             ShaderAuthoring::VdbMapInput* volume)
{
    GeoDetailConstPtr detail;
    std::string error;
    volume->time = time;
    const EffectInstance::RenderRoIRetCode code = input->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, view), &detail, &error);
    if (code == EffectInstance::eRenderRoIRetCodeAborted) {
        return code;
    }
    if ((code != EffectInstance::eRenderRoIRetCodeOk) || !detail) {
        volume->failure = error.empty() ? std::string("it could not be evaluated") : error;

        return EffectInstance::eRenderRoIRetCodeOk;
    }
    detail->primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset primitive) {
        if (detail->primitiveType(primitive) != eGeoPrimitiveVDB) {
            return;
        }
        const GeoVDBGridConstPtr& grid = geoVDB(*detail, primitive);
        if (!grid) {
            return;
        }
        // A grid stored without a name is read back as "field", as a volume's fields are.
        std::string name(geoVDBName(*detail, primitive));
        if (name.empty()) {
            name = "field";
        }
        ShaderAuthoring::VdbMapGrid named;
        named.name = name;
        named.grid = grid;
        volume->grids.push_back(named);
    });

    return EffectInstance::eRenderRoIRetCodeOk;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

USDMaterialBuilder::USDMaterialBuilder(const NodePtr& node)
    : NetworkBuilder(node, builderTargets())
{
}

std::vector<std::string>
USDMaterialBuilder::builderTargets()
{
    return { kShaderTargetCycles, kShaderTargetMoonRay, kShaderTargetPreview };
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

bool
USDMaterialBuilder::inputRefusesDataKind(int /*inputNb*/,
                                         DataKindEnum kind,
                                         std::string* reason) const
{
    if ((kind == eDataKindImage) || (kind == eDataKindGeometry)) {
        return false;
    }
    if (reason) {
        *reason = getPluginLabel() + " takes images and geometry only.";
    }

    return true;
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
    ignore_result(getApp()->createNode(args));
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
    // The nodes inside are no inputs, so the default leaves their animation out.
    if (getNode()->hasAnimatedKnob()) {
        metadata.setIsFrameVarying(true);

        return eStatusOK;
    }
    for (const NodePtr& node : getResultUpstreamNodes()) {
        if (node->hasAnimatedKnob()) {
            metadata.setIsFrameVarying(true);
            break;
        }
    }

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
    ShaderAuthoring::InputVolumes volumes;
    std::vector<ShaderAuthoring::VdbMapInput*> volumesInOrder;
    ContentHasher facts;
    const int inputs = getNInputs();
    for (int i = 0; i < inputs; ++i) {
        LiveTextureSource source;
        const NodePtr input = getGroupInputNode(i);
        const EffectInstancePtr upstream = input ? getInput(i) : EffectInstancePtr();
        if (upstream && upstream->producesGeometryData()) {
            ShaderAuthoring::VdbMapInput& volume = volumes[input.get()];
            volume.nodeName = upstream->getNode()->getFullyQualifiedName();
            if (gatherVolume(upstream, args.time, args.view, &volume) == eRenderRoIRetCodeAborted) {
                return eStatusFailed;
            }
            volumesInOrder.push_back(&volume);
            facts.appendBool(true);
            continue;
        }
        const bool connected = input && SceneNodeAuthoring::getLiveTextureSource(*this, i, kLiveTextureLayer, &source);
        facts.appendBool(connected);
        if (connected) {
            SceneNodeAuthoring::appendLiveTextureSource(source, &facts);
            textures[input.get()] = source;
        }
    }
    // Gathered on every evaluation, not only when the layer is authored, since this clears
    // messages.
    std::vector<std::string> warnings;
    const PreviewTranslation::PreviewMap& previewMap = PreviewTranslation::builtinPreviewMap();
    if (!PreviewTranslation::authorMaterial(result, previewMap, PXR_NS::UsdStageRefPtr(), PXR_NS::SdfPath(), NULL, textures, &warnings, errorMessage, &volumes)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    RenderCancellation cancel(this);
    const GeoVDBAbortFunc aborted = [&cancel]() { return cancel.check(); };
    std::vector<GeoVDBGridConstPtr> named;
    for (ShaderAuthoring::VdbMapInput* const input : volumesInOrder) {
        ShaderAuthoring::VdbMapInput& volume = *input;
        facts.appendString(volume.nodeName);
        facts.appendString(volume.failure);
        for (ShaderAuthoring::VdbMapGrid& grid : volume.grids) {
            facts.appendString(grid.name);
            if (!grid.referenced) {
                continue;
            }
            if (!grid.grid->computeHashes(aborted)) {
                return eStatusFailed;
            }
            grid.version = VdbMapStore::gridVersion(*grid.grid, grid.name);
            VdbMapStore::instance().insert(VdbMapStore::makeUri(volume.nodeName, grid.name, grid.version), grid.grid, grid.name);
            named.push_back(grid.grid);
            facts.appendU64(grid.version);
        }
    }
    pinVdbMapGrids(args.time, std::move(named));
    const KnobStringPtr primPath = _primPath.lock();
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    const SceneLayerMemo::AuthorFunc author = [&result, &primPath, &textures, &volumes, &previewMap](const SceneLayerEdit& edit, std::string* error) {
        PXR_NS::SdfPath path;
        if (!SceneNodeAuthoring::getPrimPath(primPath, &path, error)) {
            return false;
        }
        const PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!stage) {
            return false;
        }
        std::vector<std::string> gathered;

        return PreviewTranslation::authorMaterial(result, previewMap, stage, path, &edit, textures, &gathered, error, &volumes);
    };
    if (!_sceneLayer.emitLayer(*this, ScenePayload(), reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    // Repeated here because a consumer's prepare() warns once, and this clears messages.
    for (const std::pair<const Node* const, LiveTextureSource>& texture : textures) {
        const std::string failure = SceneNodeAuthoring::getLiveTextureFailure(texture.second, args.time);
        if (!failure.empty()) {
            warnings.push_back("The live texture " + texture.second.getUri(args.time) + " shows magenta, the missing-texture colour: " + failure + ".");
        }
    }
    if (warnings.empty()) {
        clearPersistentMessage(false);
    } else {
        std::string message;
        for (const std::string& warning : warnings) {
            message += (message.empty() ? std::string() : std::string("\n")) + warning;
        }
        setPersistentMessage(eMessageTypeWarning, message);
    }

    return eStatusOK;
} // USDMaterialBuilder::renderScene

void
USDMaterialBuilder::pinVdbMapGrids(double time,
                                   std::vector<GeoVDBGridConstPtr> grids)
{
    typedef std::list<std::pair<std::pair<U64, double>, std::vector<GeoVDBGridConstPtr>>> Pins;
    const std::pair<U64, double> key(SceneEvaluationContext::current().id, time);
    Pins released;
    std::lock_guard<std::mutex> lock(_vdbPinsMutex);

    for (Pins::iterator it = _vdbPins.begin(); it != _vdbPins.end(); ++it) {
        if (it->first == key) {
            released.splice(released.end(), _vdbPins, it);
            break;
        }
    }
    if (!grids.empty()) {
        _vdbPins.emplace_front(key, std::move(grids));
    }
    while (_vdbPins.size() > kVdbPinSets) {
        released.splice(released.end(), _vdbPins, std::prev(_vdbPins.end()));
    }
}

NATRON_NAMESPACE_EXIT
