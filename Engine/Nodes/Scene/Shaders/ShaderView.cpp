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

#include "ShaderView.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <deque>
#include <list>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkGroup.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxTranslator.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/RenderSettingsPrim.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/RendererSupport.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderBuilderSupport.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Nodes/Scene/Shaders/ShaderViewAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderViewScene.h"
#include "Engine/Nodes/Scene/StormSampling.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

#include <pxr/base/tf/fileUtils.h>
#include <pxr/imaging/hd/tokens.h>

NATRON_NAMESPACE_ENTER

namespace {
const char* const kLiveTextureLayer = "rgba";
const char* const kMaterialName = "material";
const char* const kUdimToken = "<UDIM>";

ShaderView::RendererEnum
rendererOf(int index)
{
    switch (index) {
    case 1:
        return ShaderView::eRendererCycles;
    case 2:
        return ShaderView::eRendererMoonRay;
    default:
        return ShaderView::eRendererStorm;
    }
}

std::string
rendererIdOf(ShaderView::RendererEnum renderer)
{
    switch (renderer) {
    case ShaderView::eRendererCycles:
        return kRenderDelegateCyclesId;
    case ShaderView::eRendererMoonRay:
        return kMoonRayRendererId;
    case ShaderView::eRendererStorm:
        break;
    }

    return kRenderDelegateStormId;
}

// The builder whose graph node is in, past any shader Groups enclosing it, or null.
NodeGroupPtr
builderOf(const NodePtr& node)
{
    NodeGroupPtr group = node ? std::dynamic_pointer_cast<NodeGroup>(node->getGroup()) : NodeGroupPtr();
    while (group && dynamic_cast<const NetworkGroup*>(group.get())) {
        const NodePtr groupNode = group->getNode();
        const NodeGroupPtr parent = groupNode ? std::dynamic_pointer_cast<NodeGroup>(groupNode->getGroup()) : NodeGroupPtr();
        if (!parent) {
            break;
        }
        group = parent;
    }

    return group;
}

struct ReadNetwork {
    // Every node read, inside shader Groups included, in the order authoring reaches them.
    std::vector<NodePtr> nodes;
    // The inputs of the builder whose images are read.
    std::set<int> builderInputs;
};

/**
 * @brief What outputs of viewed read, followed as authoring follows them: into a shader Group
 * through the Group Output of the output read, and out of a Group through its Group Inputs to
 * what feeds the Group.
 **/
ReadNetwork
readNetworkOf(const NodePtr& viewed,
              const std::vector<std::string>& outputs)
{
    ReadNetwork ret;
    const NodeGroupPtr builder = builderOf(viewed);
    if (!builder) {
        return ret;
    }
    const int nBuilderInputs = builder->getNInputs();
    std::set<std::pair<const Node*, std::string>> seen;
    std::deque<std::pair<NodePtr, std::string>> pending;
    for (const std::string& output : outputs) {
        pending.emplace_back(ShaderAuthoring::skipDots(viewed), output);
    }
    while (!pending.empty()) {
        const NodePtr node = pending.front().first;
        const std::string output = pending.front().second;
        pending.pop_front();
        const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
        if (!effect) {
            continue;
        }
        const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(effect.get());
        if (!seen.insert(std::make_pair(node.get(), group ? output : std::string())).second) {
            continue;
        }
        if (group) {
            const OutputPortDescriptor* descriptor = group->findOutput(output);
            for (const NodePtr& outputNode : group->getGroupOutputNodes()) {
                const NetworkGroupConnector* connector = NetworkGroup::connectorOf(outputNode);
                if (descriptor && connector && (connector->getEffectivePortName() == descriptor->name)) {
                    pending.emplace_back(outputNode, std::string());
                }
            }
            continue;
        }
        if (dynamic_cast<const ShaderGroupInputNode*>(effect.get())) {
            const NetworkGroup* enclosing = NetworkGroup::enclosingGroupOf(node);
            const int inputNb = enclosing ? enclosing->getGroupInputIndex(node) : -1;
            const NodePtr outer = (inputNb >= 0) ? ShaderAuthoring::realSource(enclosing->getNode(), inputNb) : NodePtr();
            const EffectInstancePtr outerEffect = outer ? outer->getEffectInstance() : EffectInstancePtr();
            // Authoring keeps the Group input's own value for a builder input or a Parameter.
            if (outerEffect && (outer->getPluginID() != PLUGINID_NATRON_INPUT) && !dynamic_cast<const ShaderParameter*>(outerEffect.get())) {
                pending.emplace_back(outer, enclosing->getOutputForInput(enclosing->getInputLabel(inputNb)));
            }
            continue;
        }
        bool builderInput = false;
        for (int i = 0; i < nBuilderInputs; ++i) {
            if (builder->getGroupInputNode(i) == node) {
                ret.builderInputs.insert(i);
                builderInput = true;
            }
        }
        if (builderInput) {
            continue;
        }
        ret.nodes.push_back(node);
        const NetworkPorts* ports = dynamic_cast<const NetworkPorts*>(effect.get());
        const int nInputs = node->getNInputs();
        for (int input = 0; input < nInputs; ++input) {
            const NodePtr upstream = ShaderAuthoring::realSource(node, input);
            if (upstream) {
                pending.emplace_back(upstream, ports ? ports->getOutputForInput(effect->getInputLabel(input)) : std::string());
            }
        }
    }

    return ret;
}

// readNetworkOf() every output of viewed, its only output for a node with none listed.
ReadNetwork
readNetworkOfAllOutputs(const NodePtr& viewed)
{
    std::vector<std::string> outputs = ShaderViewRender::outputsOf(viewed);
    if (outputs.empty()) {
        outputs.push_back(std::string());
    }

    return readNetworkOf(viewed, outputs);
}

std::string
joined(const std::vector<std::string>& lines)
{
    std::string ret;
    for (const std::string& line : lines) {
        if (!line.empty()) {
            ret += (ret.empty() ? std::string() : std::string("\n")) + line;
        }
    }

    return ret;
}

// Inserts into *tiles the tiles of the <UDIM> path pattern whose files exist, as USD looks for them.
void
insertTilesOnDisk(const std::string& pattern,
                  std::set<int>* tiles)
{
    const std::size_t at = pattern.find(kUdimToken);
    if (at == std::string::npos) {
        return;
    }
    for (int tile = 1001; tile <= LiveTextureSource::kLastUsdUdimTile; ++tile) {
        std::string path = pattern;
        path.replace(at, std::string(kUdimToken).size(), std::to_string(tile));
        if (PXR_NS::TfPathExists(path)) {
            tiles->insert(tile);
        }
    }
}
struct FileRead {
    std::string node;
    std::string path;
    bool materialX = false;
};

// The files the file knobs of the nodes of network name, where no port feeds the knob.
std::vector<FileRead>
fileReadsOf(const ReadNetwork& network)
{
    std::vector<FileRead> ret;
    for (const NodePtr& node : network.nodes) {
        const NetworkNode* network = dynamic_cast<const NetworkNode*>(node->getEffectInstance().get());
        const NetworkNode::AttributeKnobsPtr knobs = network ? network->getAttributeKnobs() : NetworkNode::AttributeKnobsPtr();
        for (std::size_t a = 0; knobs && knobs->layout && (a < knobs->layout->attributes.size()); ++a) {
            const NetworkAttribute& attribute = knobs->layout->attributes[a];
            if (attribute.knob != NetworkKnobKind::File) {
                continue;
            }
            const int port = ShaderAuthoring::portInput(*network, attribute.name);
            if ((port >= 0) && ShaderAuthoring::realSource(node, port)) {
                continue;
            }
            const std::string path = SceneNodeAuthoring::getAnchoredFilePath(std::dynamic_pointer_cast<KnobFile>(knobs->knob(attribute.name)));
            if (!path.empty()) {
                ret.push_back(FileRead { node->getScriptName_mt_safe(), path, dynamic_cast<const MtlxShaderNode*>(network) != nullptr });
            }
        }
    }

    return ret;
}

// Warns of each texture file the view reads that is missing, or lacks a tile of shown.
void
appendTextureWarnings(const ReadNetwork& network,
                      ShaderView::RendererEnum renderer,
                      const std::vector<int>& shown,
                      std::vector<std::string>* warnings)
{
    for (const FileRead& read : fileReadsOf(network)) {
        if (read.path.find(kUdimToken) == std::string::npos) {
            if (!PXR_NS::TfPathExists(read.path)) {
                warnings->push_back("The texture file " + read.path + " read by " + read.node + " does not exist: the renderer shows its own result for it.");
            }
            continue;
        }
        // Storm samples a UDIM texture through a texture array, which the image function MaterialX
        // generates for Storm cannot take, so the material fails to compile.
        if (read.materialX && (renderer == ShaderView::eRendererStorm)) {
            warnings->push_back("Storm cannot draw the UDIM texture " + read.path + " read by the MaterialX node " + read.node + ": choose Cycles or MoonRay as the Renderer.");
            continue;
        }
        std::set<int> onDisk;
        insertTilesOnDisk(read.path, &onDisk);
        if (onDisk.empty()) {
            warnings->push_back("The texture " + read.path + " read by " + read.node + " has no file for any UDIM tile: the renderer shows its own result for it.");
            continue;
        }
        std::string lacking;
        for (int tile : shown) {
            if (!onDisk.count(tile)) {
                lacking += (lacking.empty() ? "" : ", ") + std::to_string(tile);
            }
        }
        if (!lacking.empty()) {
            warnings->push_back("The texture " + read.path + " read by " + read.node + " has no UDIM tile " + lacking + ": the renderer shows its own result for it.");
        }
    }
}

// Warns of each node of network that renderer's backend cannot translate, as Check Renderer marks them.
void
appendUnsupportedWarnings(const ReadNetwork& network,
                          ShaderView::RendererEnum renderer,
                          std::vector<std::string>* warnings)
{
    const char* const rendererName = (renderer == ShaderView::eRendererCycles) ? kMtlxCyclesRenderer : (renderer == ShaderView::eRendererMoonRay) ? kMtlxMoonRayRenderer
                                                                                                                                                  : nullptr;
    const std::shared_ptr<const MtlxBackend> backend = (rendererName && !network.nodes.empty()) ? MtlxSceneIndex::makeBackend(rendererName) : nullptr;
    if (!backend) {
        return;
    }
    for (const RendererSupport::UnsupportedNode& entry : RendererSupport::findUnsupportedNodes(network.nodes, *backend)) {
        warnings->push_back(std::string("The node ") + entry.node->getScriptName_mt_safe() + " cannot be translated for " + rendererName + ": " + entry.reason + ". "
                            + rendererName + " shows its own fallback colour for the material.");
    }
}

// Whether the Output node viewed has a volume connected and no surface.
bool
isVolumeOnly(const NodePtr& viewed)
{
    const NodePtr node = ShaderAuthoring::skipDots(viewed);
    const NetworkNode* network = (node && (node->getPluginID() == PLUGINID_NATRON_SHADEROUTPUT)) ? dynamic_cast<const NetworkNode*>(node->getEffectInstance().get()) : nullptr;
    if (!network) {
        return false;
    }
    bool volume = false;
    for (const ShaderTerminal& terminal : shaderOutputTerminals()) {
        if (ShaderAuthoring::realSource(node, ShaderAuthoring::portInput(*network, terminal.port))) {
            if (terminal.output == "surface") {
                return false;
            }
            volume = volume || (terminal.output == "volume");
        }
    }

    return volume;
}
} // anon namespace

struct ShaderViewRender::Setup {
    HydraRender::Request request;
    // The part of the image the request renders, in pixels at its mipmap level.
    RectI pixels;
    // False when the viewed output has nothing a renderer can draw: the image is then transparent black.
    bool picture = false;
    bool lit = false;
    bool negativePass = false;
    // The rendered window, for a Tile that renders one; 0 for the whole image.
    U64 region = 0;
    std::vector<std::string> liveTextureUris;
    std::vector<std::string> warnings;
    // What kept a picture from rendering that is an error: the renderer is missing or cannot start.
    std::vector<std::string> errors;
};

NodePtr
ShaderViewRender::create(const AppInstancePtr& app)
{
    if (!app) {
        return NodePtr();
    }
    CreateNodeArgs args(PLUGINID_NATRON_SHADERVIEW, NodeCollectionPtr());
    args.setProperty<bool>(kCreateNodeArgsPropOutOfProject, true);
    args.setProperty<bool>(kCreateNodeArgsPropNoNodeGUI, true);
    args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
    args.setProperty<bool>(kCreateNodeArgsPropTrustPluginID, true);
    args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);

    NodePtr node = app->createNode(args);
    // createNode() adds every node to a collection, the project when none is given, which would
    // list the view among the project's nodes, find it by name and let scripts reach it. Node code
    // needs a group, so the node keeps the project as its group but leaves its list.
    if (node) {
        NodeCollectionPtr group = node->getGroup();
        if (group) {
            group->removeNode(node.get());
        }
    }

    return node;
}

ShaderViewRender::ShaderViewRender(NodePtr node)
    : NativeEffectBase(node)
    , _self(node.get())
{
}

ShaderViewRender::~ShaderViewRender()
{
    unregisterViewed();
    for (const void* owner : owners()) {
        HydraRender::forget(owner);
    }
}

ShaderViewRender::OutputState*
ShaderViewRender::stateOf(const std::string& output)
{
    const std::lock_guard<std::mutex> l(_statesMutex);
    std::unique_ptr<OutputState>& state = _states[output];
    if (!state) {
        state = std::make_unique<OutputState>();
    }

    return state.get();
}

std::vector<const void*>
ShaderViewRender::owners() const
{
    std::vector<const void*> ret;
    const std::lock_guard<std::mutex> l(_statesMutex);
    for (const std::pair<const std::string, std::unique_ptr<OutputState>>& state : _states) {
        ret.push_back(&state.second->owner);
        ret.push_back(&state.second->negatedOwner);
    }

    return ret;
}

U64
ShaderViewRender::getOutputAuthorCount(const std::string& output) const
{
    const std::lock_guard<std::mutex> l(_statesMutex);
    const std::map<std::string, std::unique_ptr<OutputState>>::const_iterator found = _states.find(output);

    return (found == _states.end()) ? 0 : (found->second->layer.getAuthorCount() + found->second->negatedLayer.getAuthorCount());
}

const NodeSpec*
ShaderViewRender::nodeSpec() const
{
    return &kNodeSpec;
}

void
ShaderViewRender::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobChoicePtr shape = createKnob<KnobChoice>(tr("Shape"));
    shape->setName(kShaderViewParamShape);
    shape->setHintToolTip(tr("What the shader is shown on. Tile is a flat square filling the image, showing a "
                             "value or pattern exactly at each pixel. Sphere and Shader Ball show it on a "
                             "curved surface; the Shader Ball is the ASWF Standard Shader Ball. Lit, it stands on a "
                             "checkered ground and shows its grey core, base and subsurface bars, which keep their "
                             "own neutral look."));
    shape->populateChoices(std::vector<ChoiceOption> {
        ChoiceOption(kShaderViewShapeTile, tr("Tile").toStdString(), ""),
        ChoiceOption(kShaderViewShapeSphere, tr("Sphere").toStdString(), ""),
        ChoiceOption(kShaderViewShapeShaderBall, tr("Shader Ball").toStdString(), ""),
    });
    shape->setDefaultValue((int)ShaderView::eShapeTile);
    shape->setAnimationEnabled(false);
    page->addKnob(shape);
    _shape = shape;

    KnobChoicePtr renderer = createKnob<KnobChoice>(tr("Renderer"));
    renderer->setName(kShaderViewParamRenderer);
    renderer->setHintToolTip(tr("The renderer that draws a MaterialX shader. A native shader is always drawn by "
                                "its own renderer."));
    renderer->populateChoices(std::vector<ChoiceOption> {
        ChoiceOption(kShaderViewRendererStorm, tr("Storm").toStdString(), ""),
        ChoiceOption(kShaderViewRendererCycles, tr("Cycles").toStdString(), ""),
        ChoiceOption(kShaderViewRendererMoonRay, tr("MoonRay").toStdString(), ""),
    });
    renderer->setDefaultValue((int)ShaderView::eRendererStorm);
    renderer->setAnimationEnabled(false);
    page->addKnob(renderer);
    _renderer = renderer;

    KnobIntPtr resolution = createKnob<KnobInt>(tr("Resolution"));
    resolution->setName(kShaderViewParamResolution);
    resolution->setHintToolTip(tr("The width and height of the square image, in pixels."));
    resolution->setMinimum(1);
    resolution->setDisplayMinimum(16);
    resolution->setDisplayMaximum(1024);
    resolution->setDefaultValue(256);
    resolution->setAnimationEnabled(false);
    page->addKnob(resolution);
    _resolution = resolution;

    KnobIntPtr samples = createKnob<KnobInt>(tr("Samples"));
    samples->setName(kShaderViewParamSamples);
    samples->setHintToolTip(tr("The samples per pixel a lit shader renders to. A value or pattern renders unlit "
                               "and needs only a few."));
    samples->setMinimum(1);
    samples->setDisplayMinimum(1);
    samples->setDisplayMaximum(1024);
    samples->setDefaultValue(64);
    samples->setAnimationEnabled(false);
    page->addKnob(samples);
    _samples = samples;

    KnobIntPtr udimTile = createKnob<KnobInt>(tr("UDIM Tile"));
    udimTile->setName(kShaderViewParamUdimTile);
    udimTile->setHintToolTip(tr("The UDIM tile the shape's texture coordinates lie in, 1001 for 0 to 1."));
    udimTile->setMinimum(1001);
    udimTile->setDisplayMinimum(1001);
    udimTile->setDisplayMaximum(1100);
    udimTile->setDefaultValue(1001);
    udimTile->setAnimationEnabled(false);
    page->addKnob(udimTile);
    _udimTile = udimTile;

    KnobBoolPtr udimAll = createKnob<KnobBool>(tr("UDIM All"));
    udimAll->setName(kShaderViewParamUdimAll);
    udimAll->setHintToolTip(tr("Shows every UDIM tile of the textures the output reads, side by side in the UDIM "
                               "grid from 1001 at the bottom left, each at Resolution, in place of UDIM Tile. "
                               "With no UDIM texture it shows 1001. Only the Tile shape lays out the tiles: the "
                               "Sphere and the Shader Ball show 1001."));
    udimAll->setDefaultValue(false);
    udimAll->setAnimationEnabled(false);
    page->addKnob(udimAll);
    _udimAll = udimAll;

    KnobDoublePtr size = createKnob<KnobDouble>(tr("Size"));
    size->setName(kShaderViewParamSize);
    size->setHintToolTip(tr("The shape's size in scene units, which a shader reading positions or distances "
                            "depends on. The camera follows it, so the image frames the shape at any size."));
    size->setMinimum(1e-6);
    size->setDisplayMinimum(0.01);
    size->setDisplayMaximum(100.);
    size->setDefaultValue(1.);
    size->setAnimationEnabled(false);
    page->addKnob(size);
    _size = size;

    KnobFilePtr environment = createKnob<KnobFile>(tr("Environment"));
    environment->setName(kShaderViewParamEnvironment);
    environment->setHintToolTip(tr("A latlong image lighting a lit shader, in place of the default dome and key "
                                   "light."));
    environment->setFileExtensions({ "exr", "hdr", "tif", "tiff", "tx", "png", "jpg", "jpeg" });
    environment->setAnimationEnabled(false);
    page->addKnob(environment);
    _environment = environment;

    KnobDoublePtr lightRotation = createKnob<KnobDouble>(tr("Light Rotation"));
    lightRotation->setName(kShaderViewParamLightRotation);
    lightRotation->setHintToolTip(tr("The lights' turn about the up axis, in degrees; drag in the viewer to set it."));
    lightRotation->setDisplayMinimum(-180.);
    lightRotation->setDisplayMaximum(180.);
    lightRotation->setDefaultValue(0.);
    lightRotation->setAnimationEnabled(false);
    page->addKnob(lightRotation);
    _lightRotation = lightRotation;

    KnobDoublePtr lightTilt = createKnob<KnobDouble>(tr("Light Tilt"));
    lightTilt->setName(kShaderViewParamLightTilt);
    lightTilt->setHintToolTip(tr("The lights' tilt towards or away from the camera, in degrees; drag up or down in the "
                                 "viewer to set it."));
    lightTilt->setMinimum(-90.);
    lightTilt->setMaximum(90.);
    lightTilt->setDisplayMinimum(-90.);
    lightTilt->setDisplayMaximum(90.);
    lightTilt->setDefaultValue(0.);
    lightTilt->setAnimationEnabled(false);
    page->addKnob(lightTilt);
    _lightTilt = lightTilt;

    KnobBoolPtr pauseRefinement = createKnob<KnobBool>(tr("Pause Refinement"));
    pauseRefinement->setName(kShaderViewParamPauseRefinement);
    pauseRefinement->setHintToolTip(tr("Holds a lit Cycles or MoonRay view on the pass it shows, gathering no more "
                                       "samples. Turning it off continues from the samples already gathered."));
    pauseRefinement->setDefaultValue(false);
    pauseRefinement->setAnimationEnabled(false);
    pauseRefinement->setHashExempt(true);
    // Pausing must not render another pass.
    pauseRefinement->setEvaluateOnChange(false);
    page->addKnob(pauseRefinement);
    _pauseRefinement = pauseRefinement;
} // initializeKnobs

bool
ShaderViewRender::knobChanged(KnobI* k,
                              ValueChangedReasonEnum /*reason*/,
                              ViewSpec /*view*/,
                              double /*time*/,
                              bool /*originatedFromMainThread*/)
{
    if (_pauseRefinement.lock().get() != k) {
        return false;
    }
    _refinement.notePauseEdited(refinementPaused());
    if (refinementPaused()) {
        // Cycles and MoonRay go on drawing a frame left refining on their own threads until paused.
        for (const void* owner : owners()) {
            HydraRender::pauseRefining(owner);
        }
    }

    return true;
}

void
ShaderViewRender::unregisterViewed()
{
    std::vector<NodeWPtr> registered;
    {
        const std::lock_guard<std::mutex> l(_viewedMutex);
        registered.swap(_registeredOn);
    }
    for (const NodeWPtr& weak : registered) {
        if (const NodePtr node = weak.lock()) {
            node->removeOffGraphViewer(_self);
        }
    }
}

void
ShaderViewRender::setViewedNode(const NodePtr& node,
                                const std::string& output)
{
    unregisterViewed();
    std::vector<NodePtr> registerOn;
    if (node) {
        registerOn.push_back(node);
        // An edit of an image fed to the builder, or of a Parameter's value, marks the builder.
        const NodeGroupPtr builder = builderOf(node);
        if (builder && builder->getNode()) {
            registerOn.push_back(builder->getNode());
        }
    }
    const NodePtr self = getNode();
    {
        const std::lock_guard<std::mutex> l(_viewedMutex);
        _viewed = node;
        _output = output;
        for (const NodePtr& on : registerOn) {
            _registeredOn.push_back(on);
        }
    }
    for (const NodePtr& on : registerOn) {
        on->addOffGraphViewer(self);
    }
    if (self) {
        self->markHashDirty();
    }
}

NodePtr
ShaderViewRender::getViewedNode() const
{
    const std::lock_guard<std::mutex> l(_viewedMutex);

    return _viewed.lock();
}

std::string
ShaderViewRender::getViewedOutput() const
{
    const std::lock_guard<std::mutex> l(_viewedMutex);

    return _output;
}

std::vector<std::string>
ShaderViewRender::outputsOf(const NodePtr& viewed)
{
    std::vector<std::string> ret;
    const NodePtr node = ShaderAuthoring::skipDots(viewed);
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    const NetworkNode* network = dynamic_cast<const NetworkNode*>(effect.get());
    if (!network) {
        return ret;
    }
    if (node->getPluginID() == PLUGINID_NATRON_SHADEROUTPUT) {
        for (const ShaderTerminal& terminal : shaderOutputTerminals()) {
            if ((terminal.output == "surface") && ShaderAuthoring::realSource(node, ShaderAuthoring::portInput(*network, terminal.port))) {
                ret.push_back(terminal.port);
            }
        }

        return ret;
    }
    for (const OutputPortDescriptor& port : network->getOutputPorts()) {
        ret.push_back(port.name);
    }

    return ret;
}

ImageLayerDesc
ShaderViewRender::outputLayer(const std::string& output)
{
    static const char* channels[] = { "R", "G", "B", "A" };
    // A port named like a colour layer, as a Cycles image's alpha is, would stand for the colour plane.
    const bool taken = ImageLayerDesc::isColorLayer(output) || (output == kNatronColorLayerID);

    return ImageLayerDesc(taken ? "out_" + output : output, channels, 4);
}

std::string
ShaderViewRender::getColourOutput() const
{
    const std::string output = getViewedOutput();
    if (!output.empty()) {
        return output;
    }
    const std::vector<std::string> outputs = outputsOf(getViewedNode());

    return outputs.empty() ? std::string() : outputs.front();
}

void
ShaderViewRender::getComponentsNeededAndProduced(double time,
                                                 ViewIdx view,
                                                 EffectInstance::ComponentsNeededMap* comps,
                                                 double* passThroughTime,
                                                 int* passThroughView,
                                                 int* passThroughInputNb)
{
    EffectInstance::getComponentsNeededAndProduced(time, view, comps, passThroughTime, passThroughView, passThroughInputNb);
    std::list<ImageLayerDesc>& produced = (*comps)[-1];
    produced.clear();
    produced.push_back(ImageLayerDesc::getRGBAComponents());
    for (const std::string& output : outputsOf(getViewedNode())) {
        produced.push_back(outputLayer(output));
    }
}

std::vector<NodePtr>
ShaderViewRender::readSources(const NodePtr& viewed)
{
    std::vector<NodePtr> ret;
    const NodeGroupPtr builder = builderOf(viewed);
    const NodePtr builderNode = builder ? builder->getNode() : NodePtr();
    if (!builderNode) {
        return ret;
    }
    const auto add = [&ret](const NodePtr& node) {
        if (node && (std::find(ret.begin(), ret.end(), node) == ret.end())) {
            ret.push_back(node);
        }
    };
    const ReadNetwork network = readNetworkOfAllOutputs(viewed);
    for (const NodePtr& node : network.nodes) {
        if (dynamic_cast<const ShaderParameter*>(node->getEffectInstance().get())) {
            add(builderNode);
        }
    }
    for (int i : network.builderInputs) {
        add(builderNode->getInput(i));
    }

    return ret;
}

void
ShaderViewRender::appendNodeContentHash(ContentHasher& h) const
{
    const NodePtr viewed = getViewedNode();
    h.appendBool(bool(viewed));
    if (!viewed) {
        return;
    }
    h.appendU64(viewed->getStoredContentHash());
    h.appendString(getViewedOutput());
    // Which builder input feeds the view is in its graph's hashes; the images fed in are not.
    const std::vector<NodePtr> sources = readSources(viewed);
    h.appendU64((U64)sources.size());
    for (const NodePtr& source : sources) {
        h.appendU64(source->getStoredContentHash());
    }
    // Tile files can appear on disk or go with nothing in the graph changing.
    const std::vector<int> tiles = getGridTiles();
    h.appendU64((U64)tiles.size());
    for (int tile : tiles) {
        h.appendI64(tile);
    }
}

std::vector<int>
ShaderViewRender::udimTilesRead(const NodePtr& viewed)
{
    std::set<int> tiles;
    const NodeGroupPtr builder = builderOf(viewed);
    if (!builder) {
        return std::vector<int>();
    }
    const ReadNetwork network = readNetworkOfAllOutputs(viewed);
    for (const FileRead& read : fileReadsOf(network)) {
        insertTilesOnDisk(read.path, &tiles);
    }
    for (int i : network.builderInputs) {
        LiveTextureSource source;
        std::string udimError;
        if (SceneNodeAuthoring::getLiveTextureSource(*builder, i, kLiveTextureLayer, &source, &udimError)) {
            tiles.insert(source.tiles.begin(), source.tiles.end());
        }
    }

    return std::vector<int>(tiles.begin(), tiles.end());
}

std::vector<int>
ShaderViewRender::getGridTiles() const
{
    const KnobBoolPtr all = _udimAll.lock();
    const KnobChoicePtr shape = _shape.lock();
    if (!all || !all->getValue() || !shape || (shape->getValue() != (int)ShaderView::eShapeTile)) {
        return std::vector<int>();
    }
    std::vector<int> tiles = udimTilesRead(getViewedNode());
    if (tiles.empty()) {
        tiles.push_back(1001);
    }

    return tiles;
}

void
ShaderViewRender::appendExtraHashSources(std::vector<NodePtr>* sources) const
{
    const NodePtr viewed = getViewedNode();
    if (!viewed) {
        return;
    }
    sources->push_back(viewed);
    for (const NodePtr& source : readSources(viewed)) {
        sources->push_back(source);
    }
}

void
ShaderViewRender::abortCooksStaleAfterEdit()
{
    _cooks.abortStaleAfterEdit();
}

void
ShaderViewRender::purgeCaches()
{
    for (const void* owner : owners()) {
        HydraRender::release(owner);
    }
}

bool
ShaderViewRender::supportsTiles() const
{
    const KnobChoicePtr shape = _shape.lock();

    return shape && (shape->getValue() == (int)ShaderView::eShapeTile);
}

bool
ShaderViewRender::refinementPaused() const
{
    const KnobBoolPtr knob = _pauseRefinement.lock();

    return knob && _refinement.paused(knob->getValue());
}

HydraRefinement::Progress
ShaderViewRender::refinementProgress() const
{
    return _refinement.progress();
}

int
ShaderViewRender::resolution() const
{
    const KnobIntPtr knob = _resolution.lock();

    return std::max(1, knob ? knob->getValue() : 1);
}

void
ShaderViewRender::imageSize(const std::vector<int>& tiles,
                            int* width,
                            int* height) const
{
    const int size = resolution();
    const ShaderView::UdimGrid grid = tiles.empty() ? ShaderView::UdimGrid() : ShaderView::udimGrid(tiles);
    *width = size * grid.columns;
    *height = size * grid.rows;
}

StatusEnum
ShaderViewRender::getPreferredMetadataAt(double /*time*/,
                                         ViewIdx /*view*/,
                                         NodeMetadata& metadata)
{
    int width = 1;
    int height = 1;
    imageSize(getGridTiles(), &width, &height);
    metadata.setBitDepth(-1, eImageBitDepthFloat);
    metadata.setComponentsType(-1, eImageComponentsTypeColor);
    metadata.setNComps(-1, 4);
    metadata.setIsFrameVarying(true);
    metadata.setOutputFormat(RectI(0, 0, width, height));
    metadata.setPixelAspectRatio(-1, 1.);
    // Outside the swatch is empty, not a smear of its border pixels.
    metadata.setEdgeMode(EdgeMode::Black);

    return eStatusOK;
}

StatusEnum
ShaderViewRender::getRegionOfDefinition(U64 /*hash*/,
                                        double /*time*/,
                                        const RenderScale& /*scale*/,
                                        ViewIdx /*view*/,
                                        RectD* rod)
{
    int width = 1;
    int height = 1;
    imageSize(getGridTiles(), &width, &height);
    *rod = RectD(0., 0., width, height);

    return eStatusOK;
}

FramesNeededMap
ShaderViewRender::getFramesNeeded(double /*time*/,
                                  ViewIdx /*view*/)
{
    return FramesNeededMap();
}

void
ShaderViewRender::getRegionsOfInterest(double /*time*/,
                                       const RenderScale& /*scale*/,
                                       const RectD& /*outputRoD*/,
                                       const RectD& /*renderWindow*/,
                                       ViewIdx /*view*/,
                                       RoIMap* /*ret*/)
{
}

bool
ShaderViewRender::prepare(const std::string& output,
                          double time,
                          ViewIdx view,
                          unsigned int mipmapLevel,
                          const RectI& roi,
                          bool negated,
                          Setup* setup,
                          std::string* error)
{
    const NodePtr viewed = getViewedNode();
    const std::vector<int> gridTiles = getGridTiles();
    int width = 1;
    int height = 1;
    imageSize(gridTiles, &width, &height);
    setup->pixels = RectD(0., 0., width, height).toPixelEnclosing(mipmapLevel, 1.);
    if (!viewed) {
        setup->warnings.push_back(tr("No shader node is viewed.").toStdString());

        return true;
    }

    const KnobChoicePtr shapeKnob = _shape.lock();
    const KnobChoicePtr rendererKnob = _renderer.lock();
    const KnobIntPtr samplesKnob = _samples.lock();
    const KnobIntPtr udimKnob = _udimTile.lock();
    const KnobDoublePtr sizeKnob = _size.lock();
    const KnobFilePtr environmentKnob = _environment.lock();
    const KnobDoublePtr rotationKnob = _lightRotation.lock();
    const KnobDoublePtr tiltKnob = _lightTilt.lock();
    const int shapeIndex = shapeKnob ? shapeKnob->getValue() : 0;
    const ShaderView::ShapeEnum shape = (shapeIndex == 1) ? ShaderView::eShapeSphere : (shapeIndex == 2) ? ShaderView::eShapeShaderBall
                                                                                                         : ShaderView::eShapeTile;
    const ShaderView::RendererEnum renderer = rendererOf(rendererKnob ? rendererKnob->getValue() : 0);
    const int samples = std::max(1, samplesKnob ? samplesKnob->getValue() : 1);
    const KnobBoolPtr udimAllKnob = _udimAll.lock();
    const bool udimAll = udimAllKnob && udimAllKnob->getValue();
    const int shownTile = (udimKnob && !udimAll) ? udimKnob->getValue() : 1001;
    if (udimAll && (shape != ShaderView::eShapeTile)) {
        setup->warnings.push_back(tr("UDIM All applies to the Tile: the %1 shows tile 1001.").arg(shape == ShaderView::eShapeSphere ? tr("Sphere") : tr("Shader Ball")).toStdString());
    }

    // The images fed to the builder's inputs, by identity and hash without rendering them, as the
    // builder gathers them.
    ShaderAuthoring::InputTextures textures;
    ContentHasher facts;
    // Each output's layer is memoized apart, so that rendering one leaves the others' layers.
    facts.appendString(output);
    facts.appendU64((U64)gridTiles.size());
    for (int tile : gridTiles) {
        facts.appendI64(tile);
    }
    const NodeGroupPtr builder = builderOf(viewed);
    const int nBuilderInputs = builder ? builder->getNInputs() : 0;
    for (int i = 0; i < nBuilderInputs; ++i) {
        const DataKindEnum kind = builder->getInputDataKind(i);
        if ((kind != eDataKindImage) && (kind != eDataKindPolymorphic)) {
            continue;
        }
        LiveTextureSource source;
        const NodePtr input = builder->getGroupInputNode(i);
        const EffectInstancePtr upstream = input ? builder->getInput(i) : EffectInstancePtr();
        if (upstream && upstream->producesGeometryData()) {
            continue;
        }
        // The grid shows each tile of an image declaring tiles only when the image is authored as its UDIM set.
        std::string udimError;
        const bool connected = input && SceneNodeAuthoring::getLiveTextureSource(*builder, i, kLiveTextureLayer, &source, gridTiles.empty() ? nullptr : &udimError);
        if (!udimError.empty()) {
            setup->warnings.push_back(tr("The UDIM tiles of builder input %1 are left out: %2.").arg(i + 1).arg(QString::fromStdString(udimError)).toStdString());
        }
        facts.appendBool(connected);
        if (connected) {
            SceneNodeAuthoring::appendLiveTextureSource(source, &facts);
            textures[input.get()] = source;
        }
    }

    ShaderView::NodeView probe;
    if (!ShaderView::authorNodeView(viewed, output, renderer, false, PXR_NS::UsdStageRefPtr(), PXR_NS::SdfPath(), nullptr, textures, &probe, &setup->warnings, error)) {
        return false;
    }
    ShaderBuilderSupport::appendLiveTextureWarnings(textures, time, &setup->warnings);
    if (probe.kind == ShaderView::eViewKindNoPicture) {
        setup->warnings.push_back(isVolumeOnly(viewed) ? tr("The Output node has only a volume connected, which has no picture: only surfaces are viewed.").toStdString() : probe.message);

        return true;
    }
    const ReadNetwork network = readNetworkOf(viewed, std::vector<std::string> { output });
    appendTextureWarnings(network, probe.renderer, gridTiles.empty() ? std::vector<int> { shownTile } : gridTiles, &setup->warnings);
    appendUnsupportedWarnings(network, probe.renderer, &setup->warnings);
    const std::string unavailable = RenderDelegates::unavailableMessage(rendererIdOf(probe.renderer));
    if (!unavailable.empty()) {
        setup->errors.push_back(unavailable);

        return true;
    }
    if (negated && !probe.negativePass) {
        *error = tr("The view of this output renders in one pass, with no negated one.").toStdString();

        return false;
    }
    setup->picture = true;
    setup->lit = (probe.kind == ShaderView::eViewKindLit);
    setup->negativePass = probe.negativePass;

    ShaderView::SceneSettings settings;
    settings.shape = shape;
    settings.size = sizeKnob ? sizeKnob->getValue() : 1.;
    settings.udimTile = shownTile;
    settings.udimTiles = gridTiles;
    settings.lit = setup->lit;
    settings.environmentPath = SceneNodeAuthoring::getAnchoredFilePath(environmentKnob);
    settings.lightRotation = rotationKnob ? rotationKnob->getValue() : 0.;
    settings.lightTilt = tiltKnob ? tiltKnob->getValue() : 0.;

    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    // A knob drag upstream re-authors this layer on every edit; as a lineage it reaches the
    // owner's synced stage as edits to the changed values, so Hydra resyncs only the material
    // instead of the whole swapped-in scene. A changed network resyncs the whole layer.
    reads.lineage = true;
    const SceneLayerMemo::AuthorFunc author = [&settings, &viewed, &output, renderer, negated, &textures](const SceneLayerEdit& edit, std::string* authorError) {
        const PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, authorError);
        if (!stage) {
            return false;
        }
        ShaderView::Scene scene;
        QStringList sceneWarnings;
        if (!ShaderView::authorScene(settings, stage, &scene, &sceneWarnings)) {
            *authorError = sceneWarnings.join(QString::fromUtf8("\n")).toStdString();

            return false;
        }
        // Only an unlit view is negated, and only a lit one has neutral prims.
        assert(!negated || scene.neutralPaths.empty());
        const PXR_NS::SdfPath materialPath = scene.root.AppendChild(PXR_NS::TfToken(kMaterialName));
        ShaderView::NodeView authored;
        std::vector<std::string> gathered;
        if (!ShaderView::authorNodeView(viewed, output, renderer, negated, stage, materialPath, &edit, textures, &authored, &gathered, authorError)) {
            return false;
        }
        const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(materialPath));
        if (!material) {
            *authorError = tr("The shader view's material was not authored.").toStdString();

            return false;
        }
        for (const PXR_NS::SdfPath& path : scene.bindingPaths) {
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
            if (!prim || !PXR_NS::UsdShadeMaterialBindingAPI::Apply(prim).Bind(material)) {
                *authorError = tr("The shader view's material could not be bound to %1.").arg(QString::fromStdString(path.GetString())).toStdString();

                return false;
            }
        }

        return true;
    };
    ScenePayload scene;
    OutputState* const state = stateOf(output);
    SceneLayerEmitter& emitter = negated ? state->negatedLayer : state->layer;
    if (!emitter.emitLayer(*this, ScenePayload(), reads, author, &scene, error)) {
        return false;
    }

    const double fps = getApp()->getProject()->getProjectFrameRate();
    const PXR_NS::UsdTimeCode timeCode(SceneOps::frameToTimeCode(scene, time, fps));
    const PXR_NS::SdfPath cameraPath = PXR_NS::SdfPath(ShaderView::kRootPath).AppendChild(PXR_NS::TfToken(ShaderView::kCameraName));
    PXR_NS::GfFrustum frustum;
    {
        // The lease holds the scene's read scope, which must not be held across the render.
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(scene, SceneLoadSet::everything(), error);
        if (!lease.isValid()) {
            return false;
        }
        const bool framed = HydraRender::cameraFrustum(lease.getStage(), cameraPath, timeCode, double(width) / double(height), HydraRender::eFitModeExpand, &frustum, error);
        lease.release();
        if (!framed) {
            return false;
        }
    }

    HydraRender::Request& request = setup->request;
    request.owner = negated ? &state->negatedOwner : &state->owner;
    request.view = (int)view;
    request.scene = scene;
    request.time = timeCode;
    request.renderer = rendererIdOf(probe.renderer);
    request.planes = (1u << HydraRender::ePlaneColor);
    request.aborted = [this]() { return aborted(); };
    const RectI full = setup->pixels;
    if (shape == ShaderView::eShapeTile) {
        // A free camera through the frustum's window narrowed to roi renders only those pixels.
        setup->pixels = roi.intersect(full);
        if (setup->pixels.isNull()) {
            setup->picture = false;

            return true;
        }
        const PXR_NS::GfRange2d window = frustum.GetWindow();
        const PXR_NS::GfVec2d extent = window.GetSize();
        const PXR_NS::GfVec2d low(window.GetMin()[0] + extent[0] * (setup->pixels.x1 - full.x1) / full.width(),
                                  window.GetMin()[1] + extent[1] * (setup->pixels.y1 - full.y1) / full.height());
        const PXR_NS::GfVec2d high(window.GetMin()[0] + extent[0] * (setup->pixels.x2 - full.x1) / full.width(),
                                   window.GetMin()[1] + extent[1] * (setup->pixels.y2 - full.y1) / full.height());
        frustum.SetWindow(PXR_NS::GfRange2d(low, high));
        if (setup->pixels != full) {
            ContentHasher region;
            region.appendI64(setup->pixels.x1);
            region.appendI64(setup->pixels.y1);
            region.appendI64(setup->pixels.x2);
            region.appendI64(setup->pixels.y2);
            setup->region = region.finalize();
        }
    } else {
        request.camera = cameraPath;
        request.fit = HydraRender::eFitModeExpand;
    }
    request.frustum = frustum;
    request.width = setup->pixels.width();
    request.height = setup->pixels.height();
    request.pixelAspect = 1.;

    request.settings = RenderSettingsPrim::transparentBackground(request.renderer);
    const bool cycles = CyclesAovs::isCycles(request.renderer);
    const bool moonRay = MoonRayAovs::isMoonRay(request.renderer);
    const bool storm = RenderDelegates::isStorm(request.renderer);
    if (storm) {
        request.settings[PXR_NS::HdRenderSettingsTokens->enableExposureCompensation.GetString()] = PXR_NS::VtValue(false);
    }
    if (cycles) {
        request.settings["cycles:film:exposure"] = PXR_NS::VtValue(1.f);
    }
    // An unlit Tile samples each pixel once at its centre, where the shader's value is exact; an
    // unlit curved shape needs a few samples only to smooth its silhouette.
    const bool exact = !setup->lit && (shape == ShaderView::eShapeTile);
    const int target = setup->lit ? samples : exact ? 1
                                                    : kUnlitSamples;
    if (cycles) {
        request.settings["cycles:samples"] = PXR_NS::VtValue(target);
        if (!setup->lit) {
            request.settings["cycles:integrator:use_adaptive_sampling"] = PXR_NS::VtValue(false);
            request.settings["cycles:integrator:sample_clamp_direct"] = PXR_NS::VtValue(0.f);
        }
        if (exact) {
            request.settings["cycles:film:filter_width"] = PXR_NS::VtValue(1e-3f);
        }
    } else if (moonRay) {
        // MoonRay's pixel samples are the side of a square of samples.
        request.settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(std::max(1, (int)std::ceil(std::sqrt((double)target))));
        if (!setup->lit) {
            request.settings["moonray:sceneVariable:light_samples"] = PXR_NS::VtValue(1);
            request.settings["moonray:sceneVariable:bsdf_samples"] = PXR_NS::VtValue(1);
            request.settings["moonray:sceneVariable:max_depth"] = PXR_NS::VtValue(1);
        }
        if (exact) {
            request.settings["moonray:sceneVariable:pixel_filter"] = PXR_NS::VtValue(PXR_NS::TfToken("box"));
            request.settings["moonray:sceneVariable:pixel_filter_width"] = PXR_NS::VtValue(1e-3f);
        }
    } else if (storm && (target > 1)) {
        for (const StormSampling::SubSample& sample : StormSampling::schedule(target, false, 0., 0.)) {
            HydraRender::SubSample sub;
            sub.time = PXR_NS::UsdTimeCode(timeCode.GetValue() + sample.timeOffset);
            sub.frustum = request.frustum;
            sub.jitter = PXR_NS::GfVec2d(sample.jitterX, sample.jitterY);
            request.subSamples.push_back(sub);
        }
    }

    setup->liveTextureUris = HydraRenderNode::prepareLiveTextures(scene, time, [this]() { return aborted(); });

    return true;
} // prepare

bool
ShaderViewRender::prepareRequest(double time,
                                 ViewIdx view,
                                 unsigned int mipmapLevel,
                                 const RectI& roi,
                                 bool negated,
                                 HydraRender::Request* request,
                                 RectI* pixels,
                                 std::string* error)
{
    return prepareOutputRequest(getColourOutput(), time, view, mipmapLevel, roi, negated, request, pixels, error);
}

bool
ShaderViewRender::prepareOutputRequest(const std::string& output,
                                       double time,
                                       ViewIdx view,
                                       unsigned int mipmapLevel,
                                       const RectI& roi,
                                       bool negated,
                                       HydraRender::Request* request,
                                       RectI* pixels,
                                       std::string* error)
{
    Setup setup;
    if (!prepare(output, time, view, mipmapLevel, roi, negated, &setup, error)) {
        return false;
    }
    if (!setup.picture) {
        std::vector<std::string> lines = setup.errors;
        lines.insert(lines.end(), setup.warnings.begin(), setup.warnings.end());
        *error = joined(lines);

        return false;
    }
    *request = setup.request;
    request->threads = appPTR->getStableNCPUsForEffect();
    request->mtlxColour = HydraRenderNode::mtlxColour(*this);
    *pixels = setup.pixels;

    return true;
}

namespace {
// The images a render asks for of one output's layers.
struct OutputImages {
    std::string output;
    std::vector<std::pair<ImageLayerDesc, ImagePtr>> images;
};

/**
 * @brief Writes the render rgba, less negative where subtract says, of pixels into the window roi
 * of image, transparent black outside pixels or everywhere when have is false.
 **/
void
writeImage(const ImageLayerDesc& layer,
           const ImagePtr& image,
           const RectI& window,
           const RectI& pixels,
           bool have,
           const std::vector<float>& rgba,
           bool subtract,
           const std::vector<float>& negative)
{
    const std::size_t width = (std::size_t)std::max(0, pixels.width());
    const int nComps = (int)image->getComponentsCount();
    const RectI roi = window.intersect(image->getBounds());
    if (roi.isNull()) {
        return;
    }
    // A one-channel colour plane is alpha.
    const bool alphaOnly = (nComps == 1) && layer.isColorLayer();
    Image::WriteAccess access(image.get());
    for (int y = roi.y1; y < roi.y2; ++y) {
        float* row = reinterpret_cast<float*>(access.pixelAt(roi.x1, y));
        if (!row) {
            continue;
        }
        for (int x = roi.x1; x < roi.x2; ++x) {
            float* out = row + (std::size_t)(x - roi.x1) * (std::size_t)nComps;
            const bool inside = have && pixels.contains(x, y);
            const std::size_t index = inside ? ((std::size_t)(y - pixels.y1) * width + (std::size_t)(x - pixels.x1)) * 4 : 0;
            for (int c = 0; c < nComps; ++c) {
                const int channel = alphaOnly ? 3 : c;
                float value = 0.f;
                if (inside && (channel < 4)) {
                    value = rgba[index + (std::size_t)channel];
                    if (subtract && (channel < 3)) {
                        value -= negative[index + (std::size_t)channel];
                    }
                }
                out[c] = value;
            }
        }
    }
} // writeImage
} // anon namespace

StatusEnum
ShaderViewRender::render(const RenderActionArgs& args)
{
    auto fail = [this](const std::string& message) {
        setPersistentMessage(eMessageTypeError, message);

        return eStatusFailed;
    };
    const LoopEndCooks::Scope running(&_cooks);
    if (running.editedSinceStart()) {
        return eStatusFailed;
    }
    const unsigned int mipmapLevel = args.mappedScale.toMipmapLevel();

    // The layers asked for, by the output each shows, so that an output asked for in two layers,
    // as the Color layer and its own, renders once.
    const std::string colour = getColourOutput();
    const std::vector<std::string> outputs = outputsOf(getViewedNode());
    std::vector<OutputImages> wanted;
    std::vector<std::pair<ImageLayerDesc, ImagePtr>> unknown;
    for (std::list<std::pair<ImageLayerDesc, ImagePtr>>::const_iterator it = args.outputLayers.begin(); it != args.outputLayers.end(); ++it) {
        if (!it->second) {
            continue;
        }
        if (it->second->getBitDepth() != eImageBitDepthFloat) {
            return eStatusFailed;
        }
        const std::string* output = it->first.isColorLayer() ? &colour : nullptr;
        for (std::size_t i = 0; !output && (i < outputs.size()); ++i) {
            if (outputLayer(outputs[i]).getLayerID() == it->first.getLayerID()) {
                output = &outputs[i];
            }
        }
        if (!output) {
            unknown.push_back(*it);
            continue;
        }
        std::vector<OutputImages>::iterator found = std::find_if(wanted.begin(), wanted.end(), [output](const OutputImages& w) { return w.output == *output; });
        if (found == wanted.end()) {
            wanted.push_back(OutputImages { *output, {} });
            found = wanted.end() - 1;
        }
        found->images.push_back(*it);
    }

    const AbortableRenderInfoPtr refinement = getRefinementInfo();
    const bool paused = refinementPaused();
    const std::shared_ptr<const MtlxColour> mtlxColour = HydraRenderNode::mtlxColour(*this);
    const bool interactive = HydraRenderNode::rendersForViewer(*this);
    const int threads = appPTR->getStableNCPUsForEffect();
    const U64 renderHash = getRenderHash();
    std::vector<std::string> warnings;
    std::vector<std::string> resultWarnings;
    std::vector<std::string> infos;
    std::vector<std::string> errors;
    std::string device;
    for (const OutputImages& out : wanted) {
        Setup positive;
        std::string error;
        if (!prepare(out.output, args.time, args.view, mipmapLevel, args.roi, false, &positive, &error)) {
            if (aborted()) {
                return eStatusFailed;
            }

            return fail(error);
        }
        Setup negative;
        if (positive.picture && positive.negativePass && !prepare(out.output, args.time, args.view, mipmapLevel, args.roi, true, &negative, &error)) {
            if (aborted()) {
                return eStatusFailed;
            }

            return fail(error);
        }

        HydraRender::Result result;
        HydraRender::Result negativeResult;
        if (positive.picture) {
            std::vector<std::string> uris = positive.liveTextureUris;
            uris.insert(uris.end(), negative.liveTextureUris.begin(), negative.liveTextureUris.end());
            // A texture that cannot reach the renderer for want of room in shared memory stops the render
            // as soon as the delegate asks for it, rather than at its end.
            const auto noRoom = [uris]() { return HydraRenderNode::liveTextureNoRoom(uris); };
            const auto stop = [this, noRoom, &running]() { return running.editedSinceStart() || aborted() || !noRoom().empty(); };
            // An edit aborts this frame's render info; read on the render thread before each pass,
            // the abort stops the next pass at once instead of when stop is next polled.
            const ParallelRenderArgsPtr frameArgs = getFrameArgs();
            const AbortableRenderInfoPtr frameAbort = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
            const auto stopAnyThread = [frameAbort]() { return frameAbort && frameAbort->isAborted(); };
            for (HydraRender::Request* request : { &positive.request, &negative.request }) {
                request->aborted = stop;
                request->abortedAnyThread = stopAnyThread;
                request->mtlxColour = mtlxColour;
                request->interactive = interactive;
                request->threads = threads;
            }

            HydraRender::Request& request = positive.request;
            const bool tracer = CyclesAovs::isCycles(request.renderer) || MoonRayAovs::isMoonRay(request.renderer);
            // One progress is kept, so only a render of a single output refines.
            if (interactive && tracer && positive.lit && !positive.negativePass && refinement && !refinement->isPlaybackFrame() && (wanted.size() == 1)) {
                ContentHasher region;
                region.appendU64(positive.region);
                region.appendString(out.output);
                _refinement.requestRefining(renderHash, args.time, (int)args.view, mipmapLevel, region.finalize(), paused, refinement->getRenderSequence(), &request);
            }
            bool rendered = _refinement.render(&request, renderHash, &result, &error);
            if (rendered && positive.negativePass) {
                rendered = HydraRender::render(negative.request, &negativeResult, &error);
            }
            const std::string noRoomMessage = noRoom();
            if (!noRoomMessage.empty()) {
                return fail(noRoomMessage);
            }
            if (!rendered) {
                if (aborted() || running.editedSinceStart()) {
                    return eStatusFailed;
                }
                positive.errors.push_back(error);
                result = HydraRender::Result();
                negativeResult = HydraRender::Result();
            } else {
                // A paused frame is held, not refining: the viewer must not ask for its next pass.
                _refinement.finish(request, result, paused ? AbortableRenderInfoPtr() : refinement, getNode().get());
            }
        }

        const std::size_t count = (std::size_t)std::max(0, positive.pixels.width()) * (std::size_t)std::max(0, positive.pixels.height());
        const bool have = positive.picture && (result.rgba.size() >= count * 4);
        const bool subtract = have && positive.negativePass && (negativeResult.rgba.size() >= count * 4);
        for (const std::pair<ImageLayerDesc, ImagePtr>& image : out.images) {
            writeImage(image.first, image.second, args.roi, positive.pixels, have, result.rgba, subtract, negativeResult.rgba);
        }

        warnings.insert(warnings.end(), positive.warnings.begin(), positive.warnings.end());
        errors.insert(errors.end(), positive.errors.begin(), positive.errors.end());
        resultWarnings.push_back(result.warning);
        resultWarnings.push_back(negativeResult.warning);
        infos.push_back(result.info);
        errors.push_back(result.errors);
        errors.push_back(negativeResult.errors);
        if (device.empty()) {
            device = result.device;
        }
    }
    for (const std::pair<ImageLayerDesc, ImagePtr>& image : unknown) {
        writeImage(image.first, image.second, args.roi, RectI(), false, std::vector<float>(), false, std::vector<float>());
    }

    warnings.push_back(_refinement.engineLossWarning(renderHash));
    HydraRenderNode::showRenderMessages(*this, joined(warnings), joined(resultWarnings), joined(infos), joined(errors), device);

    return eStatusOK;
} // render

NATRON_NAMESPACE_EXIT
