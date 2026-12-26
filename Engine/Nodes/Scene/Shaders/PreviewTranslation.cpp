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

#include "PreviewTranslation.h"

#include <algorithm>
#include <memory>
#include <set>
#include <string>
#include <utility>

#include <QDebug>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>

#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"

NATRON_NAMESPACE_ENTER

using PreviewTranslation::InputRule;
using PreviewTranslation::RendererMap;
using PreviewTranslation::TextureRule;
using ShaderAuthoring::findAttribute;
using ShaderAuthoring::portInput;
using ShaderAuthoring::realSource;

NATRON_NAMESPACE_ANONYMOUS_ENTER

const int kPreviewMapSchema = 1;
const char* const kPreviewScope = "preview";
const char* const kSurfaceName = "PreviewSurface";
const char* const kReaderName = "TexCoordReader";
// The texture prims are named after their nodes, so they live apart from the fixed prims above.
const char* const kTextureScope = "Textures";
const char* const kTransformScope = "TextureTransforms";
// A chain of layered shaders longer than this is taken for a loop.
const int kMaxLayers = 64;

enum class InputKind {
    Color,
    Float,
    Int
};

struct PreviewInput {
    const char* name;
    InputKind kind;
};

// The UsdPreviewSurface inputs a map may set; normal and displacement need maps the table cannot
// follow.
const PreviewInput kPreviewInputs[] = {
    { "diffuseColor", InputKind::Color },
    { "emissiveColor", InputKind::Color },
    { "specularColor", InputKind::Color },
    { "useSpecularWorkflow", InputKind::Int },
    { "metallic", InputKind::Float },
    { "roughness", InputKind::Float },
    { "clearcoat", InputKind::Float },
    { "clearcoatRoughness", InputKind::Float },
    { "opacity", InputKind::Float },
    { "opacityThreshold", InputKind::Float },
    { "ior", InputKind::Float },
    { "occlusion", InputKind::Float },
};

const PreviewInput*
findPreviewInput(const std::string& name)
{
    for (const PreviewInput& input : kPreviewInputs) {
        if (name == input.name) {
            return &input;
        }
    }

    return nullptr;
}

PXR_NS::SdfValueTypeName
inputType(InputKind kind)
{
    switch (kind) {
    case InputKind::Color:
        return PXR_NS::SdfValueTypeNames->Color3f;
    case InputKind::Int:
        return PXR_NS::SdfValueTypeNames->Int;
    case InputKind::Float:
        break;
    }

    return PXR_NS::SdfValueTypeNames->Float;
}

std::string
toStd(const QString& text)
{
    return text.toStdString();
}

// A number, or an array of numbers, as a list.
bool
readNumbers(const QJsonValue& value,
            std::vector<double>* numbers)
{
    numbers->clear();
    if (value.isDouble()) {
        numbers->push_back(value.toDouble());

        return true;
    }
    if (!value.isArray()) {
        return false;
    }
    for (const QJsonValue& item : value.toArray()) {
        if (!item.isDouble()) {
            return false;
        }
        numbers->push_back(item.toDouble());
    }

    return true;
}

bool
readSurface(const std::string& where,
            const QJsonObject& json,
            std::vector<InputRule>* rules,
            std::string* error)
{
    for (QJsonObject::const_iterator it = json.constBegin(); it != json.constEnd(); ++it) {
        InputRule rule;
        rule.input = toStd(it.key());
        const PreviewInput* input = findPreviewInput(rule.input);
        if (!input) {
            *error = where + " sets " + rule.input + ", which is not a UsdPreviewSurface input the preview sets";

            return false;
        }
        const QJsonObject body = it.value().toObject();
        const bool hasFrom = body.contains(QLatin1String("from"));
        if (hasFrom == body.contains(QLatin1String("value"))) {
            *error = where + "." + rule.input + " needs exactly one of from and value";

            return false;
        }
        if (hasFrom) {
            rule.from = toStd(body.value(QLatin1String("from")).toString());
            rule.scaleBy = toStd(body.value(QLatin1String("scale_by")).toString());
            if (rule.from.empty()) {
                *error = where + "." + rule.input + " has an empty from";

                return false;
            }
        } else {
            const std::size_t size = (input->kind == InputKind::Color) ? 3 : 1;
            if (!readNumbers(body.value(QLatin1String("value")), &rule.value) || (rule.value.size() != size)) {
                *error = where + "." + rule.input + " has a value that does not fit it";

                return false;
            }
        }
        rules->push_back(rule);
    }

    return true;
} // readSurface

bool
readRenderer(const std::string& target,
             const QJsonObject& json,
             RendererMap* renderer,
             std::string* error)
{
    const QJsonObject surfaces = json.value(QLatin1String("surfaces")).toObject();
    for (QJsonObject::const_iterator it = surfaces.constBegin(); it != surfaces.constEnd(); ++it) {
        if (!readSurface(target + " " + toStd(it.key()), it.value().toObject(), &renderer->surfaces[toStd(it.key())], error)) {
            return false;
        }
    }
    const QJsonObject layered = json.value(QLatin1String("layered")).toObject();
    for (QJsonObject::const_iterator it = layered.constBegin(); it != layered.constEnd(); ++it) {
        const std::string branch = toStd(it.value().toString());
        if (branch.empty()) {
            *error = target + " layered " + toStd(it.key()) + " names no branch";

            return false;
        }
        renderer->layered[toStd(it.key())] = branch;
    }
    const QJsonObject textures = json.value(QLatin1String("textures")).toObject();
    for (QJsonObject::const_iterator it = textures.constBegin(); it != textures.constEnd(); ++it) {
        const QJsonObject body = it.value().toObject();
        TextureRule rule;
        rule.file = toStd(body.value(QLatin1String("file")).toString());
        const QJsonObject outputs = body.value(QLatin1String("outputs")).toObject();
        for (QJsonObject::const_iterator output = outputs.constBegin(); output != outputs.constEnd(); ++output) {
            const std::string channel = toStd(output.value().toString());
            if ((channel != "rgb") && (channel != "r") && (channel != "g") && (channel != "b") && (channel != "a")) {
                *error = target + " texture " + toStd(it.key()) + " reads " + channel + ", not rgb, r, g, b or a";

                return false;
            }
            rule.outputs[toStd(output.key())] = channel;
        }
        if (rule.file.empty() || rule.outputs.empty()) {
            *error = target + " texture " + toStd(it.key()) + " needs a file and outputs";

            return false;
        }
        renderer->textures[toStd(it.key())] = rule;
    }

    return true;
} // readRenderer

// The shader effect of node, owned by the caller too: the preview is authored on scene workers
// while the main thread may destroy node, which releases the node's own reference to its effect.
std::shared_ptr<const NetworkNode>
networkOf(const NodePtr& node)
{
    return node ? std::dynamic_pointer_cast<const NetworkNode>(node->getEffectInstance()) : std::shared_ptr<const NetworkNode>();
}

// What feeds port of node past any Dots, null when the port is not shown or nothing feeds it.
NodePtr
portSource(const NodePtr& node,
           const NetworkNode& network,
           const std::string& port)
{
    return realSource(node, portInput(network, port));
}

// The index of the Group input whose Group Input node is connector; -1 when there is none.
int
groupInputIndex(const NodeGroup& group,
                const NodePtr& connector)
{
    const NodePtr groupNode = group.getNode();
    const int nInputs = groupNode ? groupNode->getNInputs() : 0;

    for (int i = 0; i < nInputs; ++i) {
        if (group.getGroupInputNode(i) == connector) {
            return i;
        }
    }

    return -1;
}

bool
isGroupInput(const NodePtr& node)
{
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();

    return dynamic_cast<const ShaderGroupInputNode*>(effect.get()) != nullptr;
}

/**
 * @brief The node source, read at its output *output, stands for past Groups, as the material
 * authors them: past a Group, what feeds its Group Output of that name inside; past a Group
 * Input, what feeds its Group outside. *output is then the output read of the node returned. A
 * Group Input whose Group is fed by nothing authored there, such as a Parameter, is returned
 * itself, as its value stands in for it.
 **/
NodePtr
throughGroups(NodePtr source,
              std::string* output)
{
    while (source) {
        const EffectInstancePtr effect = source->getEffectInstance();
        if (const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(effect.get())) {
            const OutputPortDescriptor* descriptor = group->findOutput(*output);
            if (!descriptor && !group->getOutputPorts().empty()) {
                descriptor = &group->getOutputPorts().front();
            }
            if (!descriptor) {
                return NodePtr();
            }
            NodePtr outputNode;
            for (const NodePtr& candidate : group->getGroupOutputNodes()) {
                const NetworkGroupConnector* connector = NetworkGroup::connectorOf(candidate);
                if (connector && (connector->getEffectivePortName() == descriptor->name)) {
                    outputNode = candidate;
                    break;
                }
            }
            const std::shared_ptr<const NetworkNode> outputNetwork = networkOf(outputNode);
            if (!outputNetwork) {
                return NodePtr();
            }
            *output = outputNetwork->getOutputForInput(kShaderGroupValuePort);
            source = portSource(outputNode, *outputNetwork, kShaderGroupValuePort);
            continue;
        }
        const ShaderGroupInputNode* connector = dynamic_cast<const ShaderGroupInputNode*>(effect.get());
        if (!connector) {
            return source;
        }
        const NetworkGroup* group = NetworkGroup::enclosingGroupOf(source);
        const int inputNb = group ? groupInputIndex(*group, source) : -1;
        const NodePtr outer = (inputNb >= 0) ? realSource(group->getNode(), inputNb) : NodePtr();
        const EffectInstancePtr outerEffect = outer ? outer->getEffectInstance() : EffectInstancePtr();
        if (!outer || dynamic_cast<const ShaderParameter*>(outerEffect.get())
            || ((outer->getPluginID() == PLUGINID_NATRON_INPUT) && !connector->carriesImagePath())) {
            return source;
        }
        *output = group->getOutputForInput(group->getInputLabel(inputNb));
        source = outer;
    }

    return source;
} // throughGroups

NodePtr
surfaceSource(const NodePtr& result,
              const std::string& target)
{
    const std::shared_ptr<const NetworkNode> output = networkOf(result);

    if (!output) {
        return NodePtr();
    }
    for (const ShaderTerminal& terminal : shaderOutputTerminals()) {
        if ((terminal.target == target) && (terminal.output == "surface")) {
            std::string name = output->getOutputForInput(terminal.port);
            const NodePtr source = throughGroups(portSource(result, *output, terminal.port), &name);

            // A Group Input left on the terminal feeds it nothing the material authors.
            return isGroupInput(source) ? NodePtr() : source;
        }
    }

    return NodePtr();
}

// The knob a shader attribute reads its value from: the builder parameter it is promoted to, if any.
KnobIPtr
valueKnob(const NetworkNode& network,
          const std::string& attribute)
{
    const KnobIPtr knob = attribute.empty() ? KnobIPtr() : network.getAttributeKnob(attribute);
    const KnobIPtr master = knob ? knob->getAliasMaster() : KnobIPtr();

    return master ? master : knob;
}

double
knobComponent(const KnobIPtr& knob,
              double frame,
              int dimension)
{
    if (!knob) {
        return 1.;
    }
    const int clamped = std::max(0, std::min(dimension, knob->getDimension() - 1));
    if (const KnobDoubleBasePtr k = std::dynamic_pointer_cast<KnobDoubleBase>(knob)) {
        return k->getValueAtTime(frame, clamped);
    }
    if (const KnobIntBasePtr k = std::dynamic_pointer_cast<KnobIntBase>(knob)) {
        return (double)k->getValueAtTime(frame, clamped);
    }
    if (const KnobBoolBasePtr k = std::dynamic_pointer_cast<KnobBoolBase>(knob)) {
        return k->getValueAtTime(frame, clamped) ? 1. : 0.;
    }

    return 0.;
}

bool
isNumeric(const KnobIPtr& knob)
{
    return std::dynamic_pointer_cast<KnobDoubleBase>(knob) || std::dynamic_pointer_cast<KnobIntBase>(knob) || std::dynamic_pointer_cast<KnobBoolBase>(knob);
}

bool
isAnimated(const KnobIPtr& knob)
{
    return knob && SceneNodeAuthoring::isAnimated(knob);
}

class PreviewAuthor {
public:
    PreviewAuthor(const RendererMap& map,
                  const PXR_NS::UsdStageRefPtr& stage,
                  const PXR_NS::SdfPath& materialPath,
                  const SceneLayerEdit* edit,
                  const ShaderAuthoring::InputTextures& textures,
                  ShaderAuthoring::InputTextures* recorded,
                  std::vector<std::string>* warnings)
        : _map(map)
        , _stage(stage)
        // Validation passes no stage and an empty path, which AppendChild() warns about.
        , _scopePath(materialPath.IsEmpty() ? PXR_NS::SdfPath() : materialPath.AppendChild(PXR_NS::TfToken(kPreviewScope)))
        , _edit(edit)
        , _textures(textures)
        , _warnings(warnings)
        , _recorded(recorded ? *recorded : _ownRecorded)
    {
    }

    void warn(const std::string& warning)
    {
        if (std::find(_warnings->begin(), _warnings->end(), warning) == _warnings->end()) {
            _warnings->push_back(warning);
        }
    }

    // Past the first branch of each layered shader, warning for each; null past an empty branch.
    NodePtr followLayers(NodePtr node)
    {
        for (int depth = 0; node && depth < kMaxLayers; ++depth) {
            const std::shared_ptr<const NetworkNode> network = networkOf(node);
            const std::map<std::string, std::string>::const_iterator layered = network ? _map.layered.find(network->layout().getShaderId()) : _map.layered.end();
            if (layered == _map.layered.end()) {
                return node;
            }
            warn("The preview of " + node->getScriptName_mt_safe() + " follows only its " + layered->second + " input.");
            std::string output = network->getOutputForInput(layered->second);
            node = throughGroups(portSource(node, *network, layered->second), &output);
        }

        return node;
    }

    bool defineSurface(const PXR_NS::UsdShadeMaterial& material,
                       std::string* errorMessage)
    {
        if (!_stage) {
            return true;
        }
        if (!_stage->GetPrimAtPath(_scopePath)) {
            _stage->DefinePrim(_scopePath, PXR_NS::TfToken("Scope"));
        }
        _surface = PXR_NS::UsdShadeShader::Define(_stage, _scopePath.AppendChild(PXR_NS::TfToken(kSurfaceName)));
        const PXR_NS::UsdShadeOutput surfaceOutput = _surface ? _surface.CreateOutput(PXR_NS::TfToken("surface"), PXR_NS::SdfValueTypeNames->Token) : PXR_NS::UsdShadeOutput();
        const PXR_NS::UsdShadeOutput materialOutput = material.CreateSurfaceOutput();
        if (!_surface || !_surface.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPreviewSurface"))) || !surfaceOutput || !materialOutput
            || !materialOutput.ConnectToSource(surfaceOutput)) {
            *errorMessage = "Could not author the preview surface of " + material.GetPath().GetString();

            return false;
        }

        return true;
    }

    bool authorFlat(const std::vector<double>& color,
                    std::string* errorMessage)
    {
        InputRule rule;
        rule.input = "diffuseColor";
        rule.value = color;
        rule.value.resize(3, 0.5);

        return authorConstant(rule, errorMessage);
    }

    bool authorRules(const NodePtr& node,
                     const NetworkNode& network,
                     const std::vector<InputRule>& rules,
                     std::string* errorMessage)
    {
        for (const InputRule& rule : rules) {
            if (rule.from.empty()) {
                if (!authorConstant(rule, errorMessage)) {
                    return false;
                }
                continue;
            }
            if (!findAttribute(network, rule.from) || (!rule.scaleBy.empty() && !findAttribute(network, rule.scaleBy))) {
                warn("The preview of " + node->getScriptName_mt_safe() + " cannot set " + rule.input + ": the shader has no "
                     + (findAttribute(network, rule.from) ? rule.scaleBy : rule.from) + ".");
                continue;
            }
            const KnobIPtr scale = valueKnob(network, rule.scaleBy);
            std::string output = network.getOutputForInput(rule.from);
            const NodePtr upstream = throughGroups(portSource(node, network, rule.from), &output);
            if (upstream) {
                bool followed = false;
                if (!authorTexture(rule, upstream, output, scale, &followed, errorMessage)) {
                    return false;
                }
                if (followed) {
                    continue;
                }
            }
            if (!authorKnob(rule, upstreamValueKnob(upstream, network, rule.from), scale, errorMessage)) {
                return false;
            }
        }

        return true;
    }

private:
    // The knob attribute's preview value comes from when upstream feeds it: the value of a Parameter,
    // which the renderers read through the material's input, the value of a Group Input standing in
    // for what its Group is not fed, else valueKnob().
    KnobIPtr upstreamValueKnob(const NodePtr& upstream,
                               const NetworkNode& network,
                               const std::string& attribute)
    {
        const EffectInstancePtr effect = upstream ? upstream->getEffectInstance() : EffectInstancePtr();
        if (const ShaderGroupInputNode* connector = dynamic_cast<const ShaderGroupInputNode*>(effect.get())) {
            const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(NetworkGroup::enclosingGroupOf(upstream));
            const int inputNb = group ? groupInputIndex(*group, upstream) : -1;
            const KnobIPtr control = (inputNb >= 0) ? group->getInputControl(inputNb) : KnobIPtr();

            return control ? control : connector->getValueKnob();
        }
        const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect.get());
        if (!parameter) {
            return valueKnob(network, attribute);
        }
        // parameterFeed() walks every input the Parameter is wired to, so it runs once per Parameter
        // for the whole preview rather than once per rule.
        std::map<const Node*, ShaderAuthoring::ParameterFeed>::const_iterator feed = _feeds.find(upstream.get());
        if (feed == _feeds.end()) {
            feed = _feeds.insert(std::make_pair(upstream.get(), ShaderAuthoring::parameterFeed(upstream))).first;
        }
        // A Parameter the material does not connect leaves the shader its own value there too.
        if (!ShaderAuthoring::parameterFeeds(upstream, feed->second, network, attribute)) {
            return valueKnob(network, attribute);
        }
        const KnobIPtr control = parameter->getBuilderControl();

        return control ? control : parameter->getValueKnob();
    }

    bool authorConstant(const InputRule& rule,
                        std::string* errorMessage)
    {
        if (!_stage) {
            return true;
        }
        const PreviewInput* input = findPreviewInput(rule.input);
        const PXR_NS::UsdShadeInput shaderInput = _surface.CreateInput(PXR_NS::TfToken(rule.input), inputType(input->kind));
        bool set = false;
        if (input->kind == InputKind::Color) {
            set = shaderInput && shaderInput.Set(PXR_NS::GfVec3f((float)rule.value[0], (float)rule.value[1], (float)rule.value[2]));
        } else if (input->kind == InputKind::Int) {
            set = shaderInput && shaderInput.Set((int)rule.value[0]);
        } else {
            set = shaderInput && shaderInput.Set((float)rule.value[0]);
        }
        if (!set) {
            *errorMessage = "Could not author the preview input " + rule.input;
        }

        return set;
    }

    bool authorKnob(const InputRule& rule,
                    const KnobIPtr& knob,
                    const KnobIPtr& scale,
                    std::string* errorMessage)
    {
        if (!isNumeric(knob) || (scale && !isNumeric(scale)) || !_stage) {
            return true;
        }
        const PreviewInput* input = findPreviewInput(rule.input);
        const PXR_NS::UsdAttribute attribute = _surface.CreateInput(PXR_NS::TfToken(rule.input), inputType(input->kind)).GetAttr();
        const bool animated = isAnimated(knob) || isAnimated(scale);
        bool authored = false;
        switch (input->kind) {
        case InputKind::Color:
            authored = SceneNodeAuthoring::authorValue(attribute, *_edit, animated, [knob, scale](double frame) {
                const double s = knobComponent(scale, frame, 0);

                return PXR_NS::GfVec3f((float)(knobComponent(knob, frame, 0) * s), (float)(knobComponent(knob, frame, 1) * s), (float)(knobComponent(knob, frame, 2) * s));
            });
            break;
        case InputKind::Int:
            authored = SceneNodeAuthoring::authorValue(attribute, *_edit, animated, [knob, scale](double frame) {
                return (int)(knobComponent(knob, frame, 0) * knobComponent(scale, frame, 0));
            });
            break;
        case InputKind::Float:
            authored = SceneNodeAuthoring::authorValue(attribute, *_edit, animated, [knob, scale](double frame) {
                return (float)(knobComponent(knob, frame, 0) * knobComponent(scale, frame, 0));
            });
            break;
        }
        if (!authored) {
            *errorMessage = "Could not author the preview input " + rule.input;
        }

        return authored;
    }

    /**
     * @brief The UsdUVTexture standing for texture when rule's input reads its output textureOutput,
     * its first for an empty name. *followed is false when the map does not know texture or its
     * output, or it names no image, so that the input keeps its knob's value.
     **/
    bool authorTexture(const InputRule& rule,
                       const NodePtr& texture,
                       const std::string& textureOutput,
                       const KnobIPtr& scale,
                       bool* followed,
                       std::string* errorMessage)
    {
        *followed = false;
        const PreviewInput* input = findPreviewInput(rule.input);
        const std::shared_ptr<const NetworkNode> textureNetwork = networkOf(texture);
        const std::map<std::string, TextureRule>::const_iterator textureRule = textureNetwork ? _map.textures.find(textureNetwork->layout().getShaderId()) : _map.textures.end();
        if ((textureRule == _map.textures.end()) || (input->kind == InputKind::Int)) {
            return true;
        }
        std::string output = textureOutput;
        if (output.empty() && !textureNetwork->getOutputPorts().empty()) {
            output = textureNetwork->getOutputPorts().front().name;
        }
        const std::map<std::string, std::string>::const_iterator channel = textureRule->second.outputs.find(output);
        if (channel == textureRule->second.outputs.end()) {
            warn("The preview cannot follow the output " + output + " of " + texture->getScriptName_mt_safe() + ": " + rule.input
                 + " keeps its value.");

            return true;
        }
        if ((input->kind == InputKind::Color) && (channel->second != "rgb")) {
            warn("The preview cannot read the single-channel output " + output + " of " + texture->getScriptName_mt_safe() + " as the colour "
                 + rule.input + ", which keeps its value.");

            return true;
        }
        std::string imageOutput = textureNetwork->getOutputForInput(textureRule->second.file);
        const NodePtr imageSource = throughGroups(portSource(texture, *textureNetwork, textureRule->second.file), &imageOutput);
        const LiveTextureSource* live = nullptr;
        if (imageSource && (imageSource->getPluginID() == PLUGINID_NATRON_INPUT)) {
            const ShaderAuthoring::InputTextures::const_iterator found = _textures.find(imageSource.get());
            if ((found != _textures.end()) && !found->second.nodeName.empty()) {
                live = &found->second;
            }
        }
        std::string path;
        if (!live) {
            const KnobIPtr fileKnob = textureNetwork->getAttributeKnob(textureRule->second.file);
            if (const KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(fileKnob)) {
                path = SceneNodeAuthoring::getAnchoredFilePath(file);
            } else if (const KnobStringBasePtr text = std::dynamic_pointer_cast<KnobStringBase>(fileKnob)) {
                path = text->getValue();
            }
            if (path.empty()) {
                return true;
            }
        }
        *followed = true;
        if (!_stage) {
            return true;
        }
        PXR_NS::UsdShadeShader shader;
        if (!defineTexture(texture, rule, scale, live, imageSource, path, &shader)) {
            *errorMessage = "Could not author the preview texture of " + texture->getScriptName_mt_safe();

            return false;
        }
        bool connected = false;
        if ((rule.input == "opacity") && (channel->second == "a")) {
            connected = SceneNodeAuthoring::connectOpacityToAlpha(_surface, shader);
        } else {
            const bool rgb = (input->kind == InputKind::Color);
            const PXR_NS::UsdShadeOutput textureOutput = shader.CreateOutput(PXR_NS::TfToken(rgb ? "rgb" : (channel->second == "rgb" ? "r" : channel->second)),
                                                                             rgb ? PXR_NS::SdfValueTypeNames->Float3 : PXR_NS::SdfValueTypeNames->Float);
            PXR_NS::UsdShadeInput shaderInput = _surface.CreateInput(PXR_NS::TfToken(rule.input), inputType(input->kind));
            connected = textureOutput && shaderInput && shaderInput.ConnectToSource(textureOutput);
        }
        if (!connected) {
            *errorMessage = "Could not connect the preview input " + rule.input + " to its texture";
        }

        return connected;
    } // authorTexture

    // A prim name under the texture scope that no other texture has, after base.
    std::string uniqueTextureName(const std::string& base)
    {
        const std::string valid = PXR_NS::TfMakeValidIdentifier(base);
        std::string name = valid;
        for (int suffix = 1; !_textureNames.insert(name).second; ++suffix) {
            name = valid + "_" + std::to_string(suffix);
        }

        return name;
    }

    PXR_NS::SdfPath scopeChild(const char* scope,
                               const std::string& name)
    {
        const PXR_NS::SdfPath scopePath = _scopePath.AppendChild(PXR_NS::TfToken(scope));
        if (!_stage->GetPrimAtPath(scopePath)) {
            _stage->DefinePrim(scopePath, PXR_NS::TfToken("Scope"));
        }

        return scopePath.AppendChild(PXR_NS::TfToken(name));
    }

    /**
     * @brief One UsdUVTexture per texture node, and one more for each input that scales it, since
     * the scale is the texture's own input.
     **/
    bool defineTexture(const NodePtr& texture,
                       const InputRule& rule,
                       const KnobIPtr& scale,
                       const LiveTextureSource* live,
                       const NodePtr& imageSource,
                       const std::string& path,
                       PXR_NS::UsdShadeShader* shader)
    {
        const std::pair<const Node*, std::string> key(texture.get(), scale ? rule.input : std::string());
        const std::map<std::pair<const Node*, std::string>, PXR_NS::UsdShadeShader>::const_iterator found = _textureShaders.find(key);
        if (found != _textureShaders.end()) {
            *shader = found->second;

            return true;
        }
        const std::string name = uniqueTextureName(texture->getScriptName_mt_safe() + (scale ? "_" + rule.input : std::string()));
        *shader = PXR_NS::UsdShadeShader::Define(_stage, scopeChild(kTextureScope, name));
        if (!*shader || !shader->CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdUVTexture")))) {
            return false;
        }
        _textureShaders[key] = *shader;
        const PXR_NS::UsdShadeInput file = shader->CreateInput(PXR_NS::TfToken("file"), PXR_NS::SdfValueTypeNames->Asset);
        const PXR_NS::UsdShadeInput st = shader->CreateInput(PXR_NS::TfToken("st"), PXR_NS::SdfValueTypeNames->Float2);
        const PXR_NS::UsdShadeInput colorSpace = shader->CreateInput(PXR_NS::TfToken("sourceColorSpace"), PXR_NS::SdfValueTypeNames->Token);
        const PXR_NS::UsdShadeOutput coordinates = readerOutput();
        if (!file || !st || !colorSpace || !coordinates) {
            return false;
        }
        if (scale) {
            const PXR_NS::UsdShadeInput factor = shader->CreateInput(PXR_NS::TfToken("scale"), PXR_NS::SdfValueTypeNames->Float4);
            // This shader is the scaled input's alone, which reads one of its outputs.
            if (!factor || !SceneNodeAuthoring::authorValue(factor.GetAttr(), *_edit, isAnimated(scale), [scale](double frame) {
                    const float s = (float)knobComponent(scale, frame, 0);

                    return PXR_NS::GfVec4f(s, s, s, s);
                })) {
                return false;
            }
        }
        if (!live) {
            // A file's colour space is the reader's to guess; the comp's images are linear.
            return file.Set(PXR_NS::SdfAssetPath(path)) && colorSpace.Set(PXR_NS::TfToken("auto")) && st.ConnectToSource(coordinates);
        }
        std::map<const Node*, LiveTextureSource>::iterator recorded = _recorded.find(imageSource.get());
        if (recorded == _recorded.end()) {
            recorded = _recorded.insert(std::make_pair(imageSource.get(), SceneNodeAuthoring::recordLiveTexture(*_edit, *live))).first;
        }
        const LiveTextureSource& source = recorded->second;

        return SceneNodeAuthoring::authorValue(file.GetAttr(), *_edit, source.varying, [&source](double frame) { return PXR_NS::SdfAssetPath(source.getUri(frame)); })
            && colorSpace.Set(PXR_NS::TfToken("raw"))
            && SceneNodeAuthoring::connectLiveTextureCoordinates(_stage, *_edit, scopeChild(kTransformScope, name), source, coordinates, st);
    } // defineTexture

    PXR_NS::UsdShadeOutput readerOutput()
    {
        if (!_reader) {
            _reader = PXR_NS::UsdShadeShader::Define(_stage, _scopePath.AppendChild(PXR_NS::TfToken(kReaderName)));
            const PXR_NS::UsdShadeInput varname = _reader ? _reader.CreateInput(PXR_NS::TfToken("varname"), PXR_NS::SdfValueTypeNames->String) : PXR_NS::UsdShadeInput();
            if (!_reader || !_reader.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPrimvarReader_float2"))) || !varname || !varname.Set(std::string("st"))) {
                return PXR_NS::UsdShadeOutput();
            }
        }

        return _reader.CreateOutput(PXR_NS::TfToken("result"), PXR_NS::SdfValueTypeNames->Float2);
    }

    const RendererMap& _map;
    const PXR_NS::UsdStageRefPtr _stage;
    const PXR_NS::SdfPath _scopePath;
    const SceneLayerEdit* const _edit;
    const ShaderAuthoring::InputTextures& _textures;
    std::vector<std::string>* const _warnings;
    PXR_NS::UsdShadeShader _surface;
    PXR_NS::UsdShadeShader _reader;
    // By texture node and, for a scaled texture, the input scaling it.
    std::map<std::pair<const Node*, std::string>, PXR_NS::UsdShadeShader> _textureShaders;
    std::set<std::string> _textureNames;
    std::map<const Node*, ShaderAuthoring::ParameterFeed> _feeds;
    ShaderAuthoring::InputTextures _ownRecorded;
    // The textures recorded in _edit, by the Input bringing each in.
    ShaderAuthoring::InputTextures& _recorded;
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

namespace PreviewTranslation {
bool
parsePreviewMap(const QByteArray& json,
                PreviewMap* map,
                std::string* error)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(json, &parseError);

    if (!document.isObject()) {
        *error = "the preview map is not a JSON object: " + toStd(parseError.errorString());

        return false;
    }
    const QJsonObject root = document.object();
    if (root.value(QLatin1String("schema")).toInt() != kPreviewMapSchema) {
        *error = "the preview map's schema is not " + std::to_string(kPreviewMapSchema);

        return false;
    }
    *map = PreviewMap();
    if (!readNumbers(root.value(QLatin1String("unmapped")).toObject().value(QLatin1String("diffuseColor")), &map->unmappedColor)
        || (map->unmappedColor.size() != 3)) {
        *error = "the preview map's unmapped diffuseColor is not three numbers";

        return false;
    }
    const QJsonObject renderers = root.value(QLatin1String("renderers")).toObject();
    for (QJsonObject::const_iterator it = renderers.constBegin(); it != renderers.constEnd(); ++it) {
        if (!readRenderer(toStd(it.key()), it.value().toObject(), &map->renderers[toStd(it.key())], error)) {
            return false;
        }
    }

    return true;
}

const PreviewMap&
builtinPreviewMap()
{
    static const PreviewMap map = []() {
        PreviewMap read;
        QFile file(QString::fromUtf8(":/Shaders/preview_map.json"));
        std::string error;
        if (!file.open(QIODevice::ReadOnly)) {
            qWarning() << "The shader preview map is missing from the build.";
        } else if (!parsePreviewMap(file.readAll(), &read, &error)) {
            qWarning() << "The shader preview map cannot be read:" << QString::fromUtf8(error.c_str());
            read = PreviewMap();
        }

        return read;
    }();

    return map;
}

std::string
selectSource(const std::vector<std::string>& authoredTargets)
{
    for (const char* target : { kShaderTargetCycles, kShaderTargetMoonRay }) {
        if (std::find(authoredTargets.begin(), authoredTargets.end(), target) != authoredTargets.end()) {
            return target;
        }
    }

    return std::string();
}

std::vector<std::string>
authoredSurfaceTargets(const NodePtr& result)
{
    std::vector<std::string> targets;

    for (const ShaderTerminal& terminal : shaderOutputTerminals()) {
        if ((terminal.output == "surface") && surfaceSource(result, terminal.target)
            && (std::find(targets.begin(), targets.end(), terminal.target) == targets.end())) {
            targets.push_back(terminal.target);
        }
    }

    return targets;
}

bool
authorPreview(const NodePtr& result,
              const std::string& target,
              const PreviewMap& map,
              const PXR_NS::UsdStageRefPtr& stage,
              const PXR_NS::SdfPath& materialPath,
              const SceneLayerEdit* edit,
              const ShaderAuthoring::InputTextures& textures,
              std::vector<std::string>* warnings,
              std::string* errorMessage,
              ShaderAuthoring::InputTextures* recorded)
{
    const NodePtr surface = surfaceSource(result, target);

    if (!surface) {
        return true;
    }
    if (stage && !edit) {
        *errorMessage = "The preview of " + materialPath.GetString() + " has no layer edit to author with";

        return false;
    }
    static const RendererMap emptyRenderer;
    const std::map<std::string, RendererMap>::const_iterator found = map.renderers.find(target);
    const RendererMap& renderer = (found == map.renderers.end()) ? emptyRenderer : found->second;
    PreviewAuthor author(renderer, stage, materialPath, edit, textures, recorded, warnings);
    PXR_NS::UsdShadeMaterial material;
    if (stage) {
        material = PXR_NS::UsdShadeMaterial::Define(stage, materialPath);
        if (!material) {
            *errorMessage = "Could not author the material " + materialPath.GetString();

            return false;
        }
    }
    if (!author.defineSurface(material, errorMessage)) {
        return false;
    }
    const NodePtr followed = author.followLayers(surface);
    const std::shared_ptr<const NetworkNode> network = networkOf(followed);
    const std::string shaderId = network ? network->layout().getShaderId() : std::string();
    const std::map<std::string, std::vector<InputRule>>::const_iterator rules = renderer.surfaces.find(shaderId);
    if (!network || (rules == renderer.surfaces.end())) {
        const NodePtr named = followed ? followed : surface;
        author.warn("The preview cannot translate " + named->getScriptName_mt_safe() + (shaderId.empty() ? std::string() : " (" + shaderId + ")")
                    + ": it shows a flat colour.");

        return author.authorFlat(map.unmappedColor, errorMessage);
    }

    return author.authorRules(followed, *network, rules->second, errorMessage);
} // authorPreview

bool
authorMaterial(const NodePtr& result,
               const PreviewMap& map,
               const PXR_NS::UsdStageRefPtr& stage,
               const PXR_NS::SdfPath& materialPath,
               const SceneLayerEdit* edit,
               const ShaderAuthoring::InputTextures& textures,
               std::vector<std::string>* warnings,
               std::string* errorMessage)
{
    ShaderAuthoring::InputTextures recorded;

    if (!ShaderAuthoring::authorShaderNetwork(result, stage, materialPath, edit, textures, warnings, errorMessage, &recorded)) {
        return false;
    }
    const std::vector<std::string> authored = authoredSurfaceTargets(result);
    if (std::find(authored.begin(), authored.end(), kShaderTargetPreview) != authored.end()) {
        return true;
    }
    const std::string source = selectSource(authored);
    if (source.empty()) {
        return true;
    }

    return authorPreview(result, source, map, stage, materialPath, edit, textures, warnings, errorMessage, &recorded);
}
} // namespace PreviewTranslation

NATRON_NAMESPACE_EXIT
