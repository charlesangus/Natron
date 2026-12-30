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

#include "ShaderAuthoring.h"

#include <algorithm>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <utility>

#include <pxr/base/gf/matrix3d.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usdShade/utils.h>

#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/MissingPluginNode.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/Shaders/MaterialNetworkLoader.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Nodes/Scene/Shaders/ShaderPlaceholder.h"
#include "Engine/Nodes/Scene/VdbMapStore.h"

NATRON_NAMESPACE_ENTER

namespace ShaderAuthoring {
NodePtr
skipDots(NodePtr node)
{
    while (node && (node->getPluginID() == PLUGINID_NATRON_DOT)) {
        node = node->getRealInput(0);
    }

    return node;
}

NodePtr
realSource(const NodePtr& node,
           int inputNb)
{
    return (node && (inputNb >= 0)) ? skipDots(node->getRealInput(inputNb)) : NodePtr();
}

const NetworkAttribute*
findAttribute(const NetworkNode& network,
              const std::string& name)
{
    for (const NetworkAttribute& attribute : network.layout().attributes) {
        if (attribute.name == name) {
            return &attribute;
        }
    }

    return nullptr;
}

int
portInput(const NetworkNode& node,
          const std::string& port)
{
    const std::vector<std::string> ports = node.getPorts();
    const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), port);

    return (it == ports.end()) ? -1 : (int)(it - ports.begin());
}
} // namespace ShaderAuthoring

using ShaderAuthoring::findAttribute;
using ShaderAuthoring::portInput;
using ShaderAuthoring::realSource;
using ShaderAuthoring::skipDots;

NATRON_NAMESPACE_ANONYMOUS_ENTER

// The value of an image setting: text names a choice, or is a string or a number.
PXR_NS::VtValue
settingValue(const NetworkAttribute& attribute,
             const std::string& text)
{
    switch (attribute.knob) {
    case NetworkKnobKind::Choice:
        return PXR_NS::VtValue(PXR_NS::TfToken(text));
    case NetworkKnobKind::String:
        return PXR_NS::VtValue(text);
    case NetworkKnobKind::Int:
        return PXR_NS::VtValue(std::atoi(text.c_str()));
    case NetworkKnobKind::Bool:
        return PXR_NS::VtValue(text == "true");
    case NetworkKnobKind::Double:
        return (attribute.dimensions == 1) ? PXR_NS::VtValue((float)std::atof(text.c_str())) : PXR_NS::VtValue();
    default:
        break;
    }

    return PXR_NS::VtValue();
}

std::vector<double>
tableValues(const std::string& text)
{
    std::vector<double> values;
    std::istringstream stream(text);
    double value = 0.;

    while (stream >> value) {
        values.push_back(value);
    }

    return values;
}

// A MaterialX string array's items, one to a row.
PXR_NS::VtStringArray
tableLines(const std::string& text)
{
    PXR_NS::VtStringArray lines;
    std::istringstream stream(text);
    std::string line;

    while (std::getline(stream, line)) {
        if (!line.empty()) {
            lines.push_back(line);
        }
    }

    return lines;
}

// A MaterialX matrix from its rows, row-major as MaterialX writes it, with the identity's values
// where the table is short.
template <typename MATRIX>
MATRIX
tableMatrix(const std::vector<double>& values,
            int size)
{
    MATRIX matrix(1.);

    for (int i = 0; i < size * size && i < (int)values.size(); ++i) {
        matrix[i / size][i % size] = values[i];
    }

    return matrix;
}

template <typename VEC, int SIZE>
PXR_NS::VtArray<VEC>
tableVectors(const std::vector<double>& values)
{
    PXR_NS::VtArray<VEC> array;

    for (std::size_t i = 0; i + SIZE <= values.size(); i += SIZE) {
        VEC item;
        for (int j = 0; j < SIZE; ++j) {
            item[j] = (float)values[i + j];
        }
        array.push_back(item);
    }

    return array;
}

PXR_NS::VtValue
tableValue(const NetworkAttribute& attribute,
           const std::string& text)
{
    const std::vector<double> values = tableValues(text);
    const std::string& type = attribute.port.type;

    if ((type == "stringarray") || (type == "geomnamearray")) {
        return PXR_NS::VtValue(tableLines(text));
    }
    if (type == "matrix33") {
        return PXR_NS::VtValue(tableMatrix<PXR_NS::GfMatrix3d>(values, 3));
    }
    if (type == "matrix44") {
        return PXR_NS::VtValue(tableMatrix<PXR_NS::GfMatrix4d>(values, 4));
    }
    if (type == "vector2array") {
        return PXR_NS::VtValue(tableVectors<PXR_NS::GfVec2f, 2>(values));
    }
    if ((type == "color3array") || (type == "vector3array")) {
        return PXR_NS::VtValue(tableVectors<PXR_NS::GfVec3f, 3>(values));
    }
    if ((type == "color4array") || (type == "vector4array")) {
        return PXR_NS::VtValue(tableVectors<PXR_NS::GfVec4f, 4>(values));
    }
    if ((type == "array_int") || (type == "IntVector") || (type == "integerarray")) {
        PXR_NS::VtIntArray array;
        for (double value : values) {
            array.push_back((int)value);
        }

        return PXR_NS::VtValue(array);
    }
    if (type == "RgbVector") {
        PXR_NS::VtVec3fArray array;
        for (std::size_t i = 0; i + 2 < values.size(); i += 3) {
            array.push_back(PXR_NS::GfVec3f((float)values[i], (float)values[i + 1], (float)values[i + 2]));
        }

        return PXR_NS::VtValue(array);
    }
    PXR_NS::VtFloatArray array;
    for (double value : values) {
        array.push_back((float)value);
    }

    return PXR_NS::VtValue(array);
}

// A ramp interpolation code for a control point's interpolation: the inverse of the manifest's
// mapping, with linear for the curve interpolations a ramp lacks.
int
rampInterpolationCode(KeyframeTypeEnum interpolation)
{
    switch (interpolation) {
    case eKeyframeTypeConstant:
        return 0;
    case eKeyframeTypeSmooth:
        return 4;
    case eKeyframeTypeCatmullRom:
        return 5;
    case eKeyframeTypeCubic:
        return 6;
    default:
        return 1;
    }
}

// The array of its ramp an attribute holds, from the control points of the ramp's knob. The first
// dimension's points give the positions and interpolations; each dimension gives its own values,
// read off its curve where it has fewer points.
PXR_NS::VtValue
rampValue(const NetworkAttribute& attribute,
          const KnobParametricPtr& knob)
{
    const int dimensions = knob->getDimension();
    std::vector<KeyFrameSet> keys;

    for (int d = 0; d < dimensions; ++d) {
        const CurvePtr curve = knob->getParametricCurve(d);
        keys.push_back(curve ? curve->getKeyFrames_mt_safe() : KeyFrameSet());
    }
    if (keys.empty()) {
        return PXR_NS::VtValue();
    }
    const KeyFrameSet& points = keys.front();
    if (attribute.rampArray == "positions") {
        PXR_NS::VtFloatArray array;
        for (const KeyFrame& point : points) {
            array.push_back((float)point.getTime());
        }

        return PXR_NS::VtValue(array);
    }
    if (attribute.rampArray == "interpolation_types") {
        PXR_NS::VtIntArray array;
        for (const KeyFrame& point : points) {
            array.push_back(rampInterpolationCode(point.getInterpolation()));
        }

        return PXR_NS::VtValue(array);
    }
    const auto valueAt = [&knob, &keys, &points](int dimension, std::size_t index) {
        const KeyFrameSet& own = keys[dimension];
        if (own.size() == points.size()) {
            KeyFrameSet::const_iterator it = own.begin();
            std::advance(it, index);

            return (float)it->getValue();
        }
        KeyFrameSet::const_iterator it = points.begin();
        std::advance(it, index);
        double value = 0.;
        if (knob->getValue(dimension, it->getTime(), &value) != eStatusOK) {
            value = 0.;
        }

        return (float)value;
    };
    if (dimensions == 1) {
        PXR_NS::VtFloatArray array;
        for (std::size_t i = 0; i < points.size(); ++i) {
            array.push_back(valueAt(0, i));
        }

        return PXR_NS::VtValue(array);
    }
    PXR_NS::VtVec3fArray array;
    for (std::size_t i = 0; i < points.size(); ++i) {
        array.push_back(PXR_NS::GfVec3f(valueAt(0, i), valueAt(std::min(1, dimensions - 1), i), valueAt(std::min(2, dimensions - 1), i)));
    }

    return PXR_NS::VtValue(array);
} // rampValue

// Cycles bakes every curve and ramp into a table of this many entries over its range.
const int kCurveSamples = 256;

// A curve knob's dimensions sampled at evenly spaced positions across its range: one array of
// floats for one dimension, of triples for three.
PXR_NS::VtValue
curveSamples(const KnobParametricPtr& knob,
             const PXR_NS::SdfValueTypeName& type)
{
    const std::pair<double, double> range = knob->getParametricRange();
    const int dimensions = knob->getDimension();
    const auto sample = [&knob, &range, dimensions](int dimension, int index) {
        const double position = range.first + (range.second - range.first) * index / (kCurveSamples - 1);
        double value = 0.;
        if (knob->getValue(std::min(dimension, dimensions - 1), position, &value) != eStatusOK) {
            value = 0.;
        }

        return (float)value;
    };

    if (type == PXR_NS::SdfValueTypeNames->FloatArray) {
        PXR_NS::VtFloatArray array(kCurveSamples);
        for (int i = 0; i < kCurveSamples; ++i) {
            array[i] = sample(0, i);
        }

        return PXR_NS::VtValue(array);
    }
    PXR_NS::VtVec3fArray array(kCurveSamples);
    for (int i = 0; i < kCurveSamples; ++i) {
        array[i] = PXR_NS::GfVec3f(sample(0, i), sample(1, i), sample(2, i));
    }

    return PXR_NS::VtValue(array);
}

// The USD input an attribute is authored as. A USD property name cannot hold '.', so a member of
// a struct (tex_mapping.scale) is namespaced with ':' instead.
PXR_NS::TfToken
inputToken(const std::string& attributeName)
{
    std::string name = attributeName;

    std::replace(name.begin(), name.end(), '.', ':');

    return PXR_NS::TfToken(name);
}

PXR_NS::GfMatrix4d
matrixValue(const KnobDoublePtr& knob,
            int dimensions,
            double frame)
{
    PXR_NS::GfMatrix4d matrix(1.);

    if (dimensions == 16) {
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                matrix[row][column] = knob->getValueAtTime(frame, row * 4 + column);
            }
        }

        return matrix;
    }
    // Twelve values are a 3x4 matrix acting on column vectors, row by row; USD's act on row
    // vectors, so it is stored transposed, its translation in the last row.
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 4; ++column) {
            matrix[column][row] = knob->getValueAtTime(frame, row * 4 + column);
        }
    }

    return matrix;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

namespace ShaderAuthoring {
class NetworkAuthor {
    // An input of the NodeGraph of a Group.
    struct GraphInput {
        // Whether the input is authored; otherwise what reads it is not.
        bool authored = false;
        // Whether the input passes a material input on rather than being a Group Input.
        bool passThrough = false;
        PXR_NS::UsdShadeInput input;
    };

public:
    NetworkAuthor(const PXR_NS::UsdStageRefPtr& stage,
                  const PXR_NS::UsdShadeMaterial& material,
                  const PXR_NS::SdfPath& materialPath,
                  const SceneLayerEdit* edit,
                  const KnobHolder* builder,
                  const ShaderAuthoring::InputTextures& textures,
                  ShaderAuthoring::InputTextures* recorded,
                  ShaderAuthoring::InputVolumes* volumes,
                  std::vector<std::string>* warnings)
        : _stage(stage)
        , _material(material)
        // The warnings-only pass has no material path, yet each Group's NodeGraph path keys its
        // inputs and ends the walk out of nested NodeGraphs, so those paths must stay distinct.
        , _materialPath(materialPath.IsEmpty() ? PXR_NS::SdfPath::AbsoluteRootPath() : materialPath)
        , _edit(edit)
        , _builder(builder)
        , _textures(textures)
        , _volumes(volumes)
        , _warnings(warnings)
        , _recorded(recorded ? *recorded : _ownRecorded)
    {
    }

    // Where the nodes of the builder's own graph are authored for target.
    PXR_NS::SdfPath targetScope(const std::string& target) const
    {
        // With no stage nothing is authored and the material path is empty, which SdfPath warns of.
        return _materialPath.IsEmpty() ? PXR_NS::SdfPath() : _materialPath.AppendChild(PXR_NS::TfToken(target));
    }

    /**
     * @brief Authors the shader upstream (past any Dots), a node of the graph authored under
     * scope, and the output of it named output, its first for an empty name, as *source, for a
     * connection from a target node of that graph. A Group is authored as a NodeGraph under scope
     * and *source is the NodeGraph's output; a Group Input is authored as an input of the
     * NodeGraph scope is, which *source is then. *connected is false when upstream is left out.
     **/
    bool authorSource(const NodePtr& upstream,
                      const std::string& output,
                      const std::string& target,
                      const PXR_NS::SdfPath& scope,
                      PXR_NS::UsdShadeConnectionSourceInfo* source,
                      bool* connected,
                      std::string* errorMessage)
    {
        *connected = false;
        const NodePtr node = skipDots(upstream);
        if (!node) {
            return true;
        }
        const EffectInstancePtr effect = node->getEffectInstance();
        if (_loaded && _loaded->count(node.get())) {
            return loadedSource(node, effect.get(), output, source, connected);
        }
        if (const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(effect.get())) {
            return authorGroupOutput(node, *group, output, target, scope, source, connected, errorMessage);
        }
        if (const ShaderGroupInputNode* connector = dynamic_cast<const ShaderGroupInputNode*>(effect.get())) {
            return authorGroupInput(node, *connector, target, scope, source, connected, errorMessage);
        }
        if (dynamic_cast<const MissingPluginNode*>(effect.get())) {
            warn("The node " + node->getScriptName_mt_safe() + " stands for a missing plug-in: it and the nodes feeding it are not authored.");

            return true;
        }
        const NetworkNode* network = dynamic_cast<const NetworkNode*>(effect.get());
        if (!network) {
            warn("The node " + node->getScriptName_mt_safe() + " is not a shader: it and the nodes feeding it are not authored.");

            return true;
        }
        if (dynamic_cast<const ShaderParameter*>(network)) {
            warn("The Parameter " + node->getScriptName_mt_safe() + " feeds shader inputs only: what it feeds here is not authored.");

            return true;
        }
        if (const ShaderPlaceholder* placeholder = dynamic_cast<const ShaderPlaceholder*>(network)) {
            return authorPlaceholderOutput(node, *placeholder, output, source, connected);
        }
        const OutputPortDescriptor* descriptor = output.empty() ? NULL : network->findOutput(output);
        if (!descriptor && !network->getOutputPorts().empty()) {
            descriptor = &network->getOutputPorts().front();
        }
        if (!descriptor) {
            warn("The node " + node->getScriptName_mt_safe() + " has no output to connect: it and the nodes feeding it are not authored.");

            return true;
        }
        PXR_NS::UsdShadeShader shader;
        if (!authorShader(node, *network, target, scope, &shader, errorMessage)) {
            return false;
        }
        *connected = true;
        if (_stage) {
            const std::string outputName = authoredOutputName(*network, output, descriptor->name);
            const PXR_NS::UsdShadeOutput shaderOutput = shader.CreateOutput(PXR_NS::TfToken(outputName), ShaderAuthoring::portValueType(descriptor->type));
            if (!shaderOutput) {
                *errorMessage = "Could not author the output " + outputName + " of " + shader.GetPath().GetString();

                return false;
            }
            *source = PXR_NS::UsdShadeConnectionSourceInfo(shaderOutput);
        }

        return true;
    }

    /**
     * @brief The name to author the output named portName of network as, read for output. A
     * loaded node with one output may have been read on the stage by another name, which a
     * terminal or another shader read it by (outputs:surface of a surface shader whose MaterialX
     * output is out); that name is kept so the stage's connections stay as they were.
     **/
    std::string authoredOutputName(const NetworkNode& network,
                                   const std::string& output,
                                   const std::string& portName)
    {
        const MtlxShaderNode* mtlx = dynamic_cast<const MtlxShaderNode*>(&network);
        if (!mtlx || (network.getOutputPorts().size() != 1) || (!output.empty() && network.findOutput(output))) {
            return portName;
        }
        const std::string prim = mtlx->getSourcePrim();
        if (prim.empty()) {
            return portName;
        }
        const std::map<std::string, std::set<std::string>>& names = loadedOutputNames();
        const std::map<std::string, std::set<std::string>>::const_iterator found = names.find(prim);
        if ((found == names.end()) || (found->second.size() != 1) || network.findOutput(*found->second.begin())) {
            return portName;
        }

        return *found->second.begin();
    }

    // By source prim path, the output names the stage's connections read when the builder's
    // network was loaded, from the builder's baseline. Read once, on first use.
    const std::map<std::string, std::set<std::string>>& loadedOutputNames()
    {
        if (_outputNamesRead) {
            return _outputNames;
        }
        _outputNamesRead = true;
        const KnobStringBasePtr knob = _builder ? std::dynamic_pointer_cast<KnobStringBase>(_builder->getKnobByName(kMaterialNetworkLoaderParamBaseline)) : KnobStringBasePtr();
        const std::string text = knob ? knob->getValue() : std::string();
        MaterialNetworkLoader::MaterialBaseline baseline;
        if (text.empty() || !MaterialNetworkLoader::MaterialBaseline::fromString(text, &baseline)) {
            return _outputNames;
        }
        const std::string prefix("outputs:");
        const auto add = [this, &prefix](const std::map<std::string, std::map<std::string, MaterialNetworkLoader::BaselineEntry>>& entries) {
            for (const auto& prim : entries) {
                for (const auto& entry : prim.second) {
                    if (entry.second.source.empty() || !PXR_NS::SdfPath::IsValidPathString(entry.second.source)) {
                        continue;
                    }
                    const PXR_NS::SdfPath source(entry.second.source);
                    const std::string name = source.IsPropertyPath() ? source.GetName() : std::string();
                    if (name.compare(0, prefix.size(), prefix) == 0) {
                        _outputNames[source.GetPrimPath().GetString()].insert(name.substr(prefix.size()));
                    }
                }
            }
        };
        add(baseline.inputs);
        add(baseline.outputs);

        return _outputNames;
    }

    /**
     * @brief The active node of collection loaded from the stage property source: the shader,
     * Group or placeholder of its prim for an output, the Group Input or Parameter loaded from it
     * for an input. Null when none is.
     **/
    static NodePtr loadedSourceNode(const NodeCollectionPtr& collection,
                                    const PXR_NS::SdfPath& source)
    {
        if (!collection || !source.IsPropertyPath()) {
            return NodePtr();
        }
        const std::string prim = source.GetPrimPath().GetString();
        const std::string property = source.GetString();
        for (const NodePtr& node : collection->getNodes()) {
            const EffectInstancePtr effect = (node && node->isActivated()) ? node->getEffectInstance() : EffectInstancePtr();
            if (!effect) {
                continue;
            }
            if (const MtlxShaderNode* mtlx = dynamic_cast<const MtlxShaderNode*>(effect.get())) {
                if (mtlx->getSourcePrim() == prim) {
                    return node;
                }
            } else if (const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(effect.get())) {
                if (group->getSourcePrim() == prim) {
                    return node;
                }
            } else if (const ShaderPlaceholder* placeholder = dynamic_cast<const ShaderPlaceholder*>(effect.get())) {
                if (placeholder->getPrimPath() == prim) {
                    return node;
                }
            } else if (const ShaderGroupInputNode* connector = dynamic_cast<const ShaderGroupInputNode*>(effect.get())) {
                if (connector->getSourceProperty() == property) {
                    return node;
                }
            } else if (const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect.get())) {
                if (parameter->getSourceProperty() == property) {
                    return node;
                }
            }
        }

        return NodePtr();
    } // loadedSourceNode

    /**
     * @brief Authors the inputs a loaded MaterialX node keeps without an attribute for them, with
     * their values and connections, then the colour space of each loaded input it authored.
     **/
    bool authorKeptInputs(const NodePtr& node,
                          const MtlxShaderNode& mtlx,
                          const std::string& target,
                          const PXR_NS::SdfPath& scope,
                          PXR_NS::UsdShadeShader shader,
                          std::string* errorMessage)
    {
        const std::string name = node->getScriptName_mt_safe();
        for (const MtlxShaderNode::KeptInput& kept : mtlx.getKeptInputs()) {
            const PXR_NS::SdfValueTypeName type = kept.typeName.empty() ? PXR_NS::SdfValueTypeName() : PXR_NS::SdfSchema::GetInstance().FindType(kept.typeName);
            const PXR_NS::TfToken token = inputToken(kept.name);
            if (!type || !PXR_NS::SdfPath::IsValidNamespacedIdentifier(token.GetString())) {
                warn("The kept input " + kept.name + " of " + name + " has no type USD knows: it is not authored.");
                continue;
            }
            PXR_NS::UsdShadeInput input;
            if (_stage) {
                input = shader.CreateInput(token, type);
                const PXR_NS::VtValue value = kept.value.empty() ? PXR_NS::VtValue() : MaterialNetworkLoader::decodeValue(kept.value, type);
                if (!input || (!value.IsEmpty() && !input.Set(value))) {
                    *errorMessage = "Could not author the kept input " + kept.name + " of " + name;

                    return false;
                }
            }
            if (kept.source.empty()) {
                continue;
            }
            bool reconnected = false;
            if (!authorKeptSource(node, kept, target, scope, input, &reconnected, errorMessage)) {
                return false;
            }
            if (!reconnected) {
                warn("The kept input " + kept.name + " of " + name + " read " + kept.source + ", which is no longer in its graph: it is not reconnected.");
            }
        }
        if (!_stage) {
            return true;
        }
        for (const std::pair<const std::string, std::string>& colorSpace : mtlx.getInputColorSpaces()) {
            const PXR_NS::UsdShadeInput input = shader.GetInput(inputToken(colorSpace.first));
            if (input && !colorSpace.second.empty()) {
                input.GetAttr().SetColorSpace(PXR_NS::TfToken(colorSpace.second));
            }
        }

        return true;
    } // authorKeptInputs

    // Connects input, a kept input of node, to what kept.source was loaded as.
    bool authorKeptSource(const NodePtr& node,
                          const MtlxShaderNode::KeptInput& kept,
                          const std::string& target,
                          const PXR_NS::SdfPath& scope,
                          const PXR_NS::UsdShadeInput& input,
                          bool* reconnected,
                          std::string* errorMessage)
    {
        *reconnected = false;
        if (!PXR_NS::SdfPath::IsValidPathString(kept.source)) {
            return true;
        }
        const PXR_NS::SdfPath sourcePath(kept.source);
        const NodePtr upstream = loadedSourceNode(node->getGroup(), sourcePath);
        const EffectInstancePtr effect = upstream ? upstream->getEffectInstance() : EffectInstancePtr();
        if (!effect) {
            return true;
        }
        if (const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect.get())) {
            // The interface input exists once a Parameter has fed an attribute; a kept input alone
            // has no type check to make it.
            const std::string interfaceName = parameter->getParameterName();
            const std::map<std::string, PXR_NS::UsdShadeInput>::const_iterator found = _interface.find(interfaceName);
            if (!_stage) {
                *reconnected = true;

                return true;
            }
            if (found == _interface.end()) {
                return true;
            }
            PXR_NS::UsdShadeInput read;
            bool reached = false;
            if (!passThrough(scope, interfaceName, found->second, _interfaceTypes[interfaceName], &read, &reached, errorMessage)) {
                return false;
            }
            if (reached) {
                *reconnected = input.ConnectToSource(read);
            }

            return true;
        }
        const std::string prefix("outputs:");
        const std::string property = sourcePath.GetName();
        const std::string output = (property.compare(0, prefix.size(), prefix) == 0) ? property.substr(prefix.size()) : std::string();
        PXR_NS::UsdShadeConnectionSourceInfo source;
        bool connected = false;
        if (!authorSource(upstream, output, target, scope, &source, &connected, errorMessage)) {
            return false;
        }
        if (connected) {
            *reconnected = !_stage || input.ConnectToSource(source);
        }

        return true;
    } // authorKeptSource

    /**
     * @brief Sets *source to the output of output's name (the first for an empty name) on the
     * prim a placeholder stands for. The prim is never authored: an output it does not have on
     * the stage is left unconnected, as a connection would create it.
     **/
    bool authorPlaceholderOutput(const NodePtr& node,
                                 const ShaderPlaceholder& placeholder,
                                 const std::string& output,
                                 PXR_NS::UsdShadeConnectionSourceInfo* source,
                                 bool* connected)
    {
        const OutputPortDescriptor* descriptor = output.empty() ? NULL : placeholder.findOutput(output);
        if (!descriptor && !placeholder.getOutputPorts().empty()) {
            descriptor = &placeholder.getOutputPorts().front();
        }
        if (!descriptor) {
            warn("The placeholder " + node->getScriptName_mt_safe() + " has no output to connect: what reads it is not connected.");

            return true;
        }
        if (!_stage) {
            *connected = true;

            return true;
        }
        const std::string primPath = placeholder.getPrimPath();
        const PXR_NS::UsdPrim prim = (PXR_NS::SdfPath::IsValidPathString(primPath) && PXR_NS::SdfPath(primPath).IsPrimPath()) ? _stage->GetPrimAtPath(PXR_NS::SdfPath(primPath)) : PXR_NS::UsdPrim();
        const PXR_NS::UsdShadeOutput shadeOutput = prim ? PXR_NS::UsdShadeConnectableAPI(prim).GetOutput(PXR_NS::TfToken(descriptor->name)) : PXR_NS::UsdShadeOutput();
        if (!shadeOutput) {
            warn("The output " + descriptor->name + " of " + primPath + " is not on the stage: what reads it is not connected.");

            return true;
        }
        *source = PXR_NS::UsdShadeConnectionSourceInfo(shadeOutput);
        *connected = true;

        return true;
    }

    /**
     * @brief Authors the material setting the knob of attribute of the Output node holds as the
     * material's config:<key>, when the knob differs from its default.
     **/
    bool authorSetting(const NetworkNode& output,
                       const NetworkAttribute& attribute,
                       const std::string& key,
                       std::string* errorMessage)
    {
        const KnobIPtr knob = output.getAttributeKnob(attribute.name);
        const PXR_NS::SdfValueTypeName type = ShaderAuthoring::inputValueType(attribute);
        if (!knob || !type || !_stage) {
            return true;
        }
        const bool animated = SceneNodeAuthoring::isAnimated(knob);
        if (!animated && !knob->differsFromDefault()) {
            return true;
        }
        const PXR_NS::UsdAttribute usdAttribute = _material.GetPrim().CreateAttribute(PXR_NS::TfToken("config:" + key), type);
        if (!authorValue(attribute, knob, type, animated, usdAttribute)) {
            *errorMessage = "Could not author the setting " + key + " of " + _materialPath.GetString();

            return false;
        }

        return true;
    }

    bool authorSettings(const NetworkNode& output,
                        std::string* errorMessage)
    {
        for (const ShaderSetting& setting : shaderOutputSettings()) {
            const NetworkAttribute* attribute = findAttribute(output, setting.attribute);
            if (attribute && !authorSetting(output, *attribute, setting.key, errorMessage)) {
                return false;
            }
        }

        return true;
    }

    bool authorParameterValue(const NodePtr& upstream,
                              PXR_NS::UsdShadeInput* input,
                              PXR_NS::SdfValueTypeName* type,
                              bool* authored,
                              std::string* errorMessage)
    {
        *authored = false;
        const NodePtr node = skipDots(upstream);
        const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
        const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect.get());
        if (!parameter) {
            return true;
        }
        const PXR_NS::SdfValueTypeName feedType = feedOf(node).type;
        std::string interfaceName;
        const KnobIPtr value = parameterSource(node, *parameter, feedType, &interfaceName);
        if (!value) {
            return true;
        }
        // A shader input read first fixes the interface input's type.
        *type = _interfaceTypes.insert(std::make_pair(interfaceName, feedType)).first->second;
        if (!interfaceInput(interfaceName, *type, parameter->getType(), value, input, errorMessage)) {
            return false;
        }
        *authored = true;

        return true;
    }

    /**
     * @brief Authors upstream, a node that may be inside Groups, as authorSource() does within the
     * NodeGraph of each Group enclosing it, outermost first, and passes its output named output
     * out of each NodeGraph as an output of type type, so that *source, in the material's own
     * scope, reaches it. *connected is false when upstream is left out.
     **/
    bool authorEnclosedSource(const NodePtr& upstream,
                              const std::string& output,
                              const PXR_NS::SdfValueTypeName& type,
                              const std::string& target,
                              PXR_NS::UsdShadeConnectionSourceInfo* source,
                              bool* connected,
                              std::string* errorMessage)
    {
        *connected = false;
        const NodePtr node = skipDots(upstream);
        std::vector<PXR_NS::SdfPath> graphs;
        PXR_NS::SdfPath scope = targetScope(target);
        std::vector<NodePtr> enclosing;
        for (const NetworkGroup* group = node ? NetworkGroup::enclosingGroupOf(node) : NULL; group; group = NetworkGroup::enclosingGroupOf(group->getNode())) {
            enclosing.insert(enclosing.begin(), group->getNode());
        }
        for (const NodePtr& groupNode : enclosing) {
            const PXR_NS::SdfPath graphPath = scope.IsEmpty() ? PXR_NS::SdfPath() : childPath(groupNode, scope, ShaderParameter::sanitizeName(groupNode->getScriptName_mt_safe()));
            if (_stage) {
                defineScope(scope);
                const PXR_NS::UsdShadeNodeGraph graph = _nodeGraphs.count(graphPath) ? PXR_NS::UsdShadeNodeGraph(_stage->GetPrimAtPath(graphPath)) : PXR_NS::UsdShadeNodeGraph::Define(_stage, graphPath);
                if (!graph) {
                    *errorMessage = "Could not author the node graph " + graphPath.GetString();

                    return false;
                }
            }
            _nodeGraphs.insert(graphPath);
            graphs.push_back(graphPath);
            scope = graphPath;
        }
        if (!authorSource(upstream, output, target, scope, source, connected, errorMessage)) {
            return false;
        }
        if (!*connected || !_stage) {
            return true;
        }
        for (std::vector<PXR_NS::SdfPath>::const_reverse_iterator it = graphs.rbegin(); it != graphs.rend(); ++it) {
            const PXR_NS::UsdShadeNodeGraph graph(_stage->GetPrimAtPath(*it));
            const PXR_NS::UsdShadeOutput passed = graph.CreateOutput(PXR_NS::TfToken("viewed"), type);
            if (!passed || !passed.ConnectToSource(*source)) {
                *errorMessage = "Could not author the output viewed of " + it->GetString();

                return false;
            }
            *source = PXR_NS::UsdShadeConnectionSourceInfo(passed);
        }

        return true;
    }

    /**
     * @brief Authors over a network loaded from the stage: the nodes of loaded still stand for
     * the prims they were loaded from, which are read where they are and never authored, and
     * graphs are the NodeGraphs of the loaded Groups. Any other node is authored with a name no
     * prim of its scope has on the stage.
     **/
    void setLoaded(const std::unordered_set<const Node*>* loaded,
                   const std::vector<PXR_NS::SdfPath>& graphs)
    {
        _loaded = loaded;
        _nodeGraphs.insert(graphs.begin(), graphs.end());
    }

    // Makes input, already on the stage, the material's interface input name.
    void useInterface(const std::string& name,
                      const PXR_NS::UsdShadeInput& input)
    {
        if (!input || _interface.count(name)) {
            return;
        }
        _interface[name] = input;
        _interfaceTypes[name] = input.GetTypeName();
    }

private:
    /**
     * @brief Sets *source to the stage property node, one of _loaded, was loaded from, authoring
     * nothing. *connected is false, with a warning, when the property's prim is gone.
     **/
    bool loadedSource(const NodePtr& node,
                      const EffectInstance* effect,
                      const std::string& output,
                      PXR_NS::UsdShadeConnectionSourceInfo* source,
                      bool* connected)
    {
        if (const ShaderPlaceholder* placeholder = dynamic_cast<const ShaderPlaceholder*>(effect)) {
            return authorPlaceholderOutput(node, *placeholder, output, source, connected);
        }
        std::string property;
        PXR_NS::SdfValueTypeName type;
        if (const ShaderGroupInputNode* connector = dynamic_cast<const ShaderGroupInputNode*>(effect)) {
            property = connector->getSourceProperty();
            type = ShaderAuthoring::portValueType(connector->getPortTypeEntry().type);
        } else {
            const MtlxShaderNode* mtlx = dynamic_cast<const MtlxShaderNode*>(effect);
            const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(effect);
            const NetworkPorts* ports = networkPortsOf(effect);
            const std::string prim = mtlx ? mtlx->getSourcePrim() : (group ? group->getSourcePrim() : std::string());
            const OutputPortDescriptor* descriptor = ports ? ports->findOutput(output) : NULL;
            if (!descriptor && ports && !ports->getOutputPorts().empty()) {
                descriptor = &ports->getOutputPorts().front();
            }
            if (descriptor && !prim.empty() && PXR_NS::SdfPath::IsValidPathString(prim)) {
                const std::string name = mtlx ? authoredOutputName(*mtlx, output, descriptor->name) : descriptor->name;
                property = PXR_NS::SdfPath(prim).AppendProperty(PXR_NS::TfToken("outputs:" + name)).GetString();
                type = ShaderAuthoring::portValueType(descriptor->type);
            }
        }
        if (property.empty() || !PXR_NS::SdfPath::IsValidPathString(property) || !PXR_NS::SdfPath(property).IsPropertyPath()) {
            warn("The node " + node->getScriptName_mt_safe() + " no longer knows what it was loaded from: what reads it is not connected.");

            return true;
        }
        if (!_stage) {
            *connected = true;

            return true;
        }
        PXR_NS::UsdShadeConnectionSourceInfo info(_stage, PXR_NS::SdfPath(property));
        if (!info.IsValid()) {
            warn(property + ", which " + node->getScriptName_mt_safe() + " was loaded from, is no longer on the stage: what reads it is not connected.");

            return true;
        }
        if (!info.typeName) {
            info.typeName = type;
        }
        *source = info;
        *connected = true;

        return true;
    } // loadedSource

    // The path node is authored at under scope, named after base.
    PXR_NS::SdfPath childPath(const NodePtr& node,
                              const PXR_NS::SdfPath& scope,
                              const std::string& base)
    {
        if (!_loaded || !_stage) {
            return scope.AppendChild(PXR_NS::TfToken(base));
        }
        const std::map<const Node*, PXR_NS::SdfPath>::const_iterator found = _addedPaths.find(node.get());
        if (found != _addedPaths.end()) {
            return found->second;
        }
        PXR_NS::SdfPath path = scope.AppendChild(PXR_NS::TfToken(base));
        for (int suffix = 1; _stage->GetPrimAtPath(path) || _claimedPaths.count(path); ++suffix) {
            path = scope.AppendChild(PXR_NS::TfToken(base + "_" + std::to_string(suffix)));
        }
        _claimedPaths.insert(path);
        _addedPaths[node.get()] = path;

        return path;
    }

    void warn(const std::string& warning)
    {
        if (std::find(_warnings->begin(), _warnings->end(), warning) == _warnings->end()) {
            _warnings->push_back(warning);
        }
    }

    // Defines the Scope a target's nodes are authored under, unless scope is a NodeGraph or exists.
    void defineScope(const PXR_NS::SdfPath& scope)
    {
        if (_stage && !_nodeGraphs.count(scope) && !_stage->GetPrimAtPath(scope)) {
            _stage->DefinePrim(scope, PXR_NS::TfToken("Scope"));
        }
    }

    /**
     * @brief What an image file port fed by source (past any Dots) reads: past each Group Input of
     * a filename or asset type, what feeds its Group outside. Null when nothing does.
     **/
    static NodePtr imageSource(NodePtr source)
    {
        for (;;) {
            const EffectInstancePtr effect = source ? source->getEffectInstance() : EffectInstancePtr();
            const ShaderGroupInputNode* connector = dynamic_cast<const ShaderGroupInputNode*>(effect.get());
            if (!connector || !connector->carriesImagePath()) {
                return source;
            }
            const NetworkGroup* group = NetworkGroup::enclosingGroupOf(source);
            const int inputNb = group ? group->getGroupInputIndex(source) : -1;
            source = (inputNb >= 0) ? realSource(group->getNode(), inputNb) : NodePtr();
        }
    }

    /**
     * @brief Authors the Group node, of graph scope, as the NodeGraph <scope>/<its name>, and in
     * it what its Group Output named output, its first for an empty name, reads, which the
     * NodeGraph's output of that name then carries as *source. *connected is false, authoring
     * nothing, when nothing is connected inside to that Group Output, which the Group warns of.
     **/
    bool authorGroupOutput(const NodePtr& node,
                           const ShaderGroup& group,
                           const std::string& output,
                           const std::string& target,
                           const PXR_NS::SdfPath& scope,
                           PXR_NS::UsdShadeConnectionSourceInfo* source,
                           bool* connected,
                           std::string* errorMessage)
    {
        const OutputPortDescriptor* descriptor = group.findOutput(output);
        if (!descriptor) {
            warn("The Group " + node->getScriptName_mt_safe() + " has no output to connect: what reads it is not authored.");

            return true;
        }
        NodePtr outputNode;
        for (const NodePtr& candidate : group.getGroupOutputNodes()) {
            const NetworkGroupConnector* connector = NetworkGroup::connectorOf(candidate);
            if (connector && (connector->getEffectivePortName() == descriptor->name)) {
                outputNode = candidate;
                break;
            }
        }
        const std::shared_ptr<const NetworkNode> outputNetwork = outputNode ? std::dynamic_pointer_cast<const NetworkNode>(outputNode->getEffectInstance()) : std::shared_ptr<const NetworkNode>();
        const int valueInput = outputNetwork ? portInput(*outputNetwork, kShaderGroupValuePort) : -1;
        const NodePtr inner = (valueInput >= 0) ? outputNode->getRealInput(valueInput) : NodePtr();
        if (!inner) {
            return true;
        }
        const PXR_NS::SdfPath graphPath = scope.IsEmpty() ? PXR_NS::SdfPath() : childPath(node, scope, ShaderParameter::sanitizeName(node->getScriptName_mt_safe()));
        PXR_NS::UsdShadeNodeGraph graph;
        if (_stage) {
            defineScope(scope);
            graph = _nodeGraphs.count(graphPath) ? PXR_NS::UsdShadeNodeGraph(_stage->GetPrimAtPath(graphPath)) : PXR_NS::UsdShadeNodeGraph::Define(_stage, graphPath);
            if (!graph) {
                *errorMessage = "Could not author the node graph " + graphPath.GetString();

                return false;
            }
        }
        _nodeGraphs.insert(graphPath);
        PXR_NS::UsdShadeConnectionSourceInfo innerSource;
        bool innerConnected = false;
        if (!authorSource(inner, outputNetwork->getOutputForInput(kShaderGroupValuePort), target, graphPath, &innerSource, &innerConnected, errorMessage)) {
            return false;
        }
        if (!innerConnected) {
            return true;
        }
        *connected = true;
        if (_stage) {
            const PXR_NS::UsdShadeOutput graphOutput = graph.CreateOutput(PXR_NS::TfToken(descriptor->name), ShaderAuthoring::portValueType(descriptor->type));
            if (!graphOutput || !graphOutput.ConnectToSource(innerSource)) {
                *errorMessage = "Could not author the output " + descriptor->name + " of " + graphPath.GetString();

                return false;
            }
            *source = PXR_NS::UsdShadeConnectionSourceInfo(graphOutput);
        }

        return true;
    } // authorGroupOutput

    /**
     * @brief Authors the Group Input node, of the Group authored as the NodeGraph scope, as the
     * NodeGraph's input of its port name, once, which is then *source: connected to what feeds
     * the Group's input outside, else holding the Group Input's value. *connected is false,
     * authoring nothing, for an input with neither, such as an unconnected BSDF.
     **/
    bool authorGroupInput(const NodePtr& node,
                          const ShaderGroupInputNode& connector,
                          const std::string& target,
                          const PXR_NS::SdfPath& scope,
                          PXR_NS::UsdShadeConnectionSourceInfo* source,
                          bool* connected,
                          std::string* errorMessage)
    {
        const std::string name = connector.getEffectivePortName();
        std::map<std::string, GraphInput>& inputs = _graphInputs[scope];
        std::map<std::string, GraphInput>::const_iterator found = inputs.find(name);
        if (found == inputs.end()) {
            GraphInput entry;
            if (!authorGroupInputValue(node, connector, target, scope, name, &entry, errorMessage)) {
                return false;
            }
            found = inputs.insert(std::make_pair(name, entry)).first;
        } else if (found->second.passThrough) {
            warn("The Group input " + name + " of " + scope.GetName() + " has the name of a material input passed into the Group: what it feeds is not authored.");

            return true;
        }
        if (!found->second.authored) {
            return true;
        }
        *connected = true;
        if (_stage) {
            *source = PXR_NS::UsdShadeConnectionSourceInfo(found->second.input);
        }

        return true;
    }

    bool authorGroupInputValue(const NodePtr& node,
                               const ShaderGroupInputNode& connector,
                               const std::string& target,
                               const PXR_NS::SdfPath& scope,
                               const std::string& name,
                               GraphInput* entry,
                               std::string* errorMessage)
    {
        const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(NetworkGroup::enclosingGroupOf(node));
        const int inputNb = group ? group->getGroupInputIndex(node) : -1;
        if (inputNb < 0) {
            return true;
        }
        const ShaderGroupPortType& portType = connector.getPortTypeEntry();
        const PXR_NS::SdfValueTypeName type = ShaderAuthoring::portValueType(portType.type);
        const NodePtr groupNode = group->getNode();
        const NodePtr outer = realSource(groupNode, inputNb);
        const EffectInstancePtr outerEffect = outer ? outer->getEffectInstance() : EffectInstancePtr();
        PXR_NS::UsdShadeConnectionSourceInfo outerSource;
        bool outerConnected = false;
        if (dynamic_cast<const ShaderParameter*>(outerEffect.get())) {
            warn("The Parameter " + outer->getScriptName_mt_safe() + " feeds shader inputs only: the input " + name + " of the Group "
                 + groupNode->getScriptName_mt_safe() + " keeps its own value.");
        } else if (outer && (outer->getPluginID() != PLUGINID_NATRON_INPUT)
                   && !authorSource(outer, group->getOutputForInput(group->getInputLabel(inputNb)), target, scope.GetParentPath(), &outerSource, &outerConnected, errorMessage)) {
            return false;
        }
        const KnobIPtr control = group->getInputControl(inputNb);
        const KnobIPtr value = outerConnected ? KnobIPtr() : (control ? control : connector.getValueKnob());
        if (!outerConnected && (!value || !portType.valueType)) {
            return true;
        }
        entry->authored = true;
        if (!_stage) {
            return true;
        }
        const PXR_NS::UsdShadeNodeGraph graph(_stage->GetPrimAtPath(scope));
        entry->input = graph ? graph.CreateInput(PXR_NS::TfToken(name), type) : PXR_NS::UsdShadeInput();
        if (!entry->input) {
            *errorMessage = "Could not author the input " + name + " of " + scope.GetString();

            return false;
        }
        if (outerConnected) {
            if (!entry->input.ConnectToSource(outerSource)) {
                *errorMessage = "Could not connect the input " + name + " of " + scope.GetString();

                return false;
            }

            return true;
        }
        const ShaderParameterType valueType = *portType.valueType;
        const PXR_NS::TfType valueTarget = type.GetType();
        if (!author(entry->input.GetAttr(), SceneNodeAuthoring::isAnimated(value), [valueType, value, valueTarget](double frame) {
                return ShaderAuthoring::parameterValue(valueType, value, valueTarget, frame);
            })) {
            *errorMessage = "Could not author the input " + name + " of " + scope.GetString();

            return false;
        }

        return true;
    } // authorGroupInputValue

    /**
     * @brief The input the nodes authored under scope read the material's interface input name,
     * materialInput, of type, through: materialInput itself outside any Group, else an input of
     * the same name on the NodeGraph scope is, passing on the one its own scope reads, and so on
     * out to the material, since a connection reaches only its own NodeGraph's inputs. False,
     * with a warning, when one of those NodeGraphs has an input of its own of that name.
     **/
    bool passThrough(const PXR_NS::SdfPath& scope,
                     const std::string& name,
                     const PXR_NS::UsdShadeInput& materialInput,
                     const PXR_NS::SdfValueTypeName& type,
                     PXR_NS::UsdShadeInput* input,
                     bool* reached,
                     std::string* errorMessage)
    {
        *reached = true;
        if (!_nodeGraphs.count(scope)) {
            *input = materialInput;

            return true;
        }
        std::map<std::string, GraphInput>& inputs = _graphInputs[scope];
        const std::map<std::string, GraphInput>::const_iterator found = inputs.find(name);
        if (found != inputs.end()) {
            if (!found->second.passThrough) {
                warn("The material input " + name + " cannot be passed into the Group " + scope.GetName() + ", whose own input has that name: the inputs inside reading it keep their own value.");
                *reached = false;

                return true;
            }
            *input = found->second.input;

            return true;
        }
        PXR_NS::UsdShadeInput outer;
        if (!passThrough(scope.GetParentPath(), name, materialInput, type, &outer, reached, errorMessage)) {
            return false;
        }
        if (!*reached) {
            return true;
        }
        GraphInput entry;
        entry.authored = true;
        entry.passThrough = true;
        if (_stage) {
            const PXR_NS::UsdShadeNodeGraph graph(_stage->GetPrimAtPath(scope));
            entry.input = graph ? graph.CreateInput(PXR_NS::TfToken(name), type) : PXR_NS::UsdShadeInput();
            if (!entry.input || !entry.input.ConnectToSource(outer)) {
                *errorMessage = "Could not author the input " + name + " of " + scope.GetString();

                return false;
            }
        }
        inputs.insert(std::make_pair(name, entry));
        *input = entry.input;

        return true;
    } // passThrough

    bool authorShader(const NodePtr& node,
                      const NetworkNode& network,
                      const std::string& target,
                      const PXR_NS::SdfPath& scope,
                      PXR_NS::UsdShadeShader* shader,
                      std::string* errorMessage)
    {
        const std::pair<const Node*, std::string> key(node.get(), target);
        const std::map<std::pair<const Node*, std::string>, PXR_NS::UsdShadeShader>::const_iterator found = _shaders.find(key);
        if (found != _shaders.end()) {
            *shader = found->second;

            return true;
        }
        const std::string name = node->getScriptName_mt_safe();
        if (_stage) {
            defineScope(scope);
            *shader = PXR_NS::UsdShadeShader::Define(_stage, childPath(node, scope, name));
            if (!*shader || !shader->CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken(network.getShaderId())))) {
                *errorMessage = "Could not author the shader " + name;

                return false;
            }
        }
        _shaders[key] = *shader;

        // One snapshot: a layout change on the main thread may replace the attributes and their knobs
        // while this runs.
        const NetworkNode::AttributeKnobsPtr knobs = network.getAttributeKnobs();
        // The attributes an image read sets, which their knobs then leave alone.
        std::set<std::string> settled;
        for (const NetworkAttribute& attribute : knobs->layout->attributes) {
            if (attribute.vdb) {
                if (volumeInput(node, network, attribute)) {
                    settled.insert(attribute.vdbGrid);
                }
                continue;
            }
            if (attribute.image && imageTexture(node, network, attribute, NULL)) {
                for (const std::pair<std::string, std::string>& setting : attribute.imageSettings) {
                    settled.insert(setting.first);
                }
            }
        }
        for (const NetworkAttribute& attribute : knobs->layout->attributes) {
            if (settled.count(attribute.name)) {
                continue;
            }
            if (attribute.vdb) {
                bool authored = false;
                if (!authorVolume(node, network, *knobs, attribute, name, *shader, &authored, errorMessage)) {
                    return false;
                }
                if (!authored && !authorKnob(*knobs, attribute, name, *shader, errorMessage)) {
                    return false;
                }
                continue;
            }
            if (attribute.image) {
                bool authored = false;
                if (!authorImage(node, network, *knobs, attribute, name, *shader, &authored, errorMessage)) {
                    return false;
                }
                if (authored) {
                    continue;
                }
                if (!readsGroupImage(node, network, attribute)) {
                    if (!authorKnob(*knobs, attribute, name, *shader, errorMessage)) {
                        return false;
                    }
                    continue;
                }
            }
            const int input = portInput(network, attribute.name);
            const NodePtr upstream = (input >= 0) ? node->getRealInput(input) : NodePtr();
            if (upstream) {
                if (!checkName(attribute, name)) {
                    continue;
                }
                bool fromParameter = false;
                bool parameterConnected = false;
                if (!authorParameter(upstream, network, attribute, name, *shader, scope, &fromParameter, &parameterConnected, errorMessage)) {
                    return false;
                }
                if (parameterConnected) {
                    continue;
                }
                PXR_NS::UsdShadeConnectionSourceInfo source;
                bool connected = false;
                if (!fromParameter && !authorSource(upstream, network.getOutputForInput(attribute.name), target, scope, &source, &connected, errorMessage)) {
                    return false;
                }
                if (connected) {
                    if (_stage) {
                        const PXR_NS::SdfValueTypeName type = ShaderAuthoring::inputValueType(attribute);
                        PXR_NS::UsdShadeInput shaderInput = shader->CreateInput(inputToken(attribute.name), type ? type : ShaderAuthoring::portValueType(attribute.port.type));
                        if (!shaderInput || !shaderInput.ConnectToSource(source)) {
                            *errorMessage = "Could not connect the input " + attribute.name + " of " + name;

                            return false;
                        }
                    }
                    continue;
                }
            }
            bool promoted = false;
            if (!authorPromoted(node, *knobs, attribute, name, *shader, scope, &promoted, errorMessage)) {
                return false;
            }
            if (!promoted && !authorKnob(*knobs, attribute, name, *shader, errorMessage)) {
                return false;
            }
        }
        if (const MtlxShaderNode* mtlx = dynamic_cast<const MtlxShaderNode*>(&network)) {
            return authorKeptInputs(node, *mtlx, target, scope, *shader, errorMessage);
        }

        return true;
    } // authorShader

    /**
     * @brief The live texture of the Input feeding image attribute of node, null when no Input
     * feeds it or nothing feeds the builder there. With warnings, says why the knob's file is
     * authored instead.
     **/
    const LiveTextureSource* imageTexture(const NodePtr& node,
                                          const NetworkNode& network,
                                          const NetworkAttribute& attribute,
                                          const std::string* warnFor)
    {
        const NodePtr immediate = realSource(node, portInput(network, attribute.name));
        const NodePtr source = imageSource(immediate);
        if (!source) {
            return NULL;
        }
        if (source->getPluginID() != PLUGINID_NATRON_INPUT) {
            if (warnFor && !readsGroupImage(node, network, attribute)) {
                warn("The node " + source->getScriptName_mt_safe() + " feeding the image input " + attribute.name + " of " + *warnFor
                     + " is not an Input of the builder: the input's file is authored instead.");
            }

            return NULL;
        }
        const ShaderAuthoring::InputTextures::const_iterator found = _textures.find(source.get());
        if ((found == _textures.end()) || found->second.nodeName.empty()) {
            if (warnFor) {
                warn("Nothing feeds the builder at its input " + source->getLabel_mt_safe() + ", which feeds the image input " + attribute.name + " of "
                     + *warnFor + ": the input's file is authored instead.");
            }

            return NULL;
        }

        return &found->second;
    }

    /**
     * @brief Whether image attribute of node reads a Group Input of a filename or asset type that
     * no Input of the builder feeds, so that the Group's input holds the file.
     **/
    static bool readsGroupImage(const NodePtr& node,
                                const NetworkNode& network,
                                const NetworkAttribute& attribute)
    {
        const NodePtr immediate = realSource(node, portInput(network, attribute.name));
        const EffectInstancePtr effect = immediate ? immediate->getEffectInstance() : EffectInstancePtr();
        const ShaderGroupInputNode* connector = dynamic_cast<const ShaderGroupInputNode*>(effect.get());
        const NodePtr source = connector ? imageSource(immediate) : NodePtr();

        return connector && connector->carriesImagePath() && (!source || (source->getPluginID() != PLUGINID_NATRON_INPUT));
    }

    bool authorImage(const NodePtr& node,
                     const NetworkNode& network,
                     const NetworkNode::AttributeKnobs& knobs,
                     const NetworkAttribute& attribute,
                     const std::string& nodeName,
                     PXR_NS::UsdShadeShader shader,
                     bool* authored,
                     std::string* errorMessage)
    {
        *authored = false;
        const LiveTextureSource* texture = imageTexture(node, network, attribute, &nodeName);
        if (!texture) {
            return true;
        }
        *authored = true;
        if (!checkName(attribute, nodeName) || !_stage || !_edit) {
            return true;
        }
        const NodePtr source = imageSource(realSource(node, portInput(network, attribute.name)));
        std::map<const Node*, LiveTextureSource>::iterator recorded = _recorded.find(source.get());
        if (recorded == _recorded.end()) {
            recorded = _recorded.insert(std::make_pair(source.get(), SceneNodeAuthoring::recordLiveTexture(*_edit, *texture))).first;
        }
        const LiveTextureSource& live = recorded->second;
        const PXR_NS::UsdShadeInput file = shader.CreateInput(inputToken(attribute.name), PXR_NS::SdfValueTypeNames->Asset);
        if (!file || !author(file.GetAttr(), live.varying, [&live](double frame) { return PXR_NS::SdfAssetPath(live.getUri(frame)); })) {
            *errorMessage = "Could not author the image input " + attribute.name + " of " + nodeName;

            return false;
        }
        for (const std::pair<std::string, std::string>& setting : attribute.imageSettings) {
            const std::vector<NetworkAttribute>& attributes = knobs.layout->attributes;
            const std::vector<NetworkAttribute>::const_iterator found = std::find_if(attributes.begin(), attributes.end(), [&setting](const NetworkAttribute& a) { return a.name == setting.first; });
            const NetworkAttribute* settingAttribute = (found == attributes.end()) ? nullptr : &*found;
            const PXR_NS::SdfValueTypeName type = settingAttribute ? ShaderAuthoring::inputValueType(*settingAttribute) : PXR_NS::SdfValueTypeName();
            const PXR_NS::VtValue value = settingAttribute ? settingValue(*settingAttribute, setting.second) : PXR_NS::VtValue();
            if (!type || value.IsEmpty() || !PXR_NS::SdfPath::IsValidNamespacedIdentifier(inputToken(setting.first).GetString())) {
                continue;
            }
            const PXR_NS::UsdShadeInput input = shader.CreateInput(inputToken(setting.first), type);
            if (!input || !input.Set(value)) {
                *errorMessage = "Could not author the input " + setting.first + " of " + nodeName;

                return false;
            }
        }

        return true;
    } // authorImage

    // The geometry an Input of the builder brings to the VDB attribute of node, null when none does.
    ShaderAuthoring::VdbMapInput* volumeInput(const NodePtr& node,
                                              const NetworkNode& network,
                                              const NetworkAttribute& attribute) const
    {
        const NodePtr source = realSource(node, portInput(network, attribute.name));
        if (!source || (source->getPluginID() != PLUGINID_NATRON_INPUT) || !_volumes) {
            return NULL;
        }
        const ShaderAuthoring::InputVolumes::iterator found = _volumes->find(source.get());

        return (found == _volumes->end()) ? NULL : &found->second;
    }

    bool authorVolume(const NodePtr& node,
                      const NetworkNode& network,
                      const NetworkNode::AttributeKnobs& knobs,
                      const NetworkAttribute& attribute,
                      const std::string& nodeName,
                      PXR_NS::UsdShadeShader shader,
                      bool* authored,
                      std::string* errorMessage)
    {
        *authored = false;
        ShaderAuthoring::VdbMapInput* volume = volumeInput(node, network, attribute);
        if (!volume) {
            return true;
        }
        *authored = true;
        const KnobStringBasePtr gridKnob = std::dynamic_pointer_cast<KnobStringBase>(knobs.knob(attribute.vdbGrid));
        // The time the grids were gathered at, so that the pass without a stage, which marks the
        // grids to version, picks the grid the authored layer names.
        const std::string wanted = gridKnob ? gridKnob->getValueAtTime(volume->time, 0) : std::string();
        ShaderAuthoring::VdbMapGrid grid;
        grid.name = wanted;
        if (!volume->failure.empty()) {
            warn("The geometry " + volume->nodeName + " feeding the VDB input " + attribute.name + " of " + nodeName + " failed: " + volume->failure);
        } else if (volume->grids.empty()) {
            warn("The geometry " + volume->nodeName + " feeding the VDB input " + attribute.name + " of " + nodeName + " holds no VDB.");
        } else if (wanted.empty()) {
            volume->grids.front().referenced = true;
            grid = volume->grids.front();
        } else {
            const std::vector<ShaderAuthoring::VdbMapGrid>::iterator found = std::find_if(volume->grids.begin(), volume->grids.end(), [&wanted](const ShaderAuthoring::VdbMapGrid& g) { return g.name == wanted; });
            if (found == volume->grids.end()) {
                warn("The geometry " + volume->nodeName + " feeding the VDB input " + attribute.name + " of " + nodeName + " has no grid named " + wanted + ".");
            } else {
                found->referenced = true;
                grid = *found;
            }
        }
        if (!checkName(attribute, nodeName) || !_stage || !_edit) {
            return true;
        }
        const std::string uri = VdbMapStore::makeUri(volume->nodeName, grid.name, grid.version);
        const PXR_NS::UsdShadeInput file = shader.CreateInput(inputToken(attribute.name), PXR_NS::SdfValueTypeNames->Asset);
        if (!file || !author(file.GetAttr(), false, [&uri](double /*frame*/) { return PXR_NS::SdfAssetPath(uri); })) {
            *errorMessage = "Could not author the VDB input " + attribute.name + " of " + nodeName;

            return false;
        }
        const std::vector<NetworkAttribute>& attributes = knobs.layout->attributes;
        const std::vector<NetworkAttribute>::const_iterator foundGrid = std::find_if(attributes.begin(), attributes.end(), [&attribute](const NetworkAttribute& a) { return a.name == attribute.vdbGrid; });
        const NetworkAttribute* gridAttribute = (foundGrid == attributes.end()) ? nullptr : &*foundGrid;
        const PXR_NS::SdfValueTypeName type = gridAttribute ? ShaderAuthoring::inputValueType(*gridAttribute) : PXR_NS::SdfValueTypeName();
        if (!type || grid.name.empty()) {
            return true;
        }
        const PXR_NS::UsdShadeInput gridInput = shader.CreateInput(inputToken(attribute.vdbGrid), type);
        if (!gridInput || !gridInput.Set((type == PXR_NS::SdfValueTypeNames->Token) ? PXR_NS::VtValue(PXR_NS::TfToken(grid.name)) : PXR_NS::VtValue(grid.name))) {
            *errorMessage = "Could not author the input " + attribute.vdbGrid + " of " + nodeName;

            return false;
        }

        return true;
    } // authorVolume

    // Whether holder is the builder or a Group node is inside.
    bool holdsPromotion(const NodePtr& node,
                        const KnobHolder* holder) const
    {
        if (!holder) {
            return false;
        }
        if (holder == _builder) {
            return true;
        }
        for (const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(NetworkGroup::enclosingGroupOf(node)); group;) {
            if (static_cast<const KnobHolder*>(group) == holder) {
                return true;
            }
            group = dynamic_cast<const ShaderGroup*>(NetworkGroup::enclosingGroupOf(group->getNode()));
        }

        return false;
    }

    /**
     * @brief Connects input attribute of the shader nodeName, authored under scope, to the
     * material's interface input of the parameter of the builder or of an enclosing Group its
     * knob is an alias of, through each Group between (see passThrough()). *promoted is false,
     * authoring nothing, when the knob is no such alias, or the input cannot read it.
     **/
    bool authorPromoted(const NodePtr& node,
                        const NetworkNode::AttributeKnobs& knobs,
                        const NetworkAttribute& attribute,
                        const std::string& nodeName,
                        PXR_NS::UsdShadeShader shader,
                        const PXR_NS::SdfPath& scope,
                        bool* promoted,
                        std::string* errorMessage)
    {
        *promoted = false;
        const KnobIPtr knob = (attribute.knob == NetworkKnobKind::None) ? KnobIPtr() : knobs.knob(attribute.name);
        const KnobIPtr parameter = knob ? knob->getAliasMaster() : KnobIPtr();
        if (!parameter || !holdsPromotion(node, parameter->getHolder())) {
            return true;
        }
        *promoted = true;
        const PXR_NS::SdfValueTypeName type = ShaderAuthoring::inputValueType(attribute);
        // The arrays of a ramp share one knob, so one builder parameter; each array needs its own
        // interface input, named the same way whichever node's ramp is promoted.
        const std::string interfaceName = attribute.rampArray.empty() ? parameter->getName() : parameter->getName() + "_" + attribute.rampArray;
        if (!type) {
            warn("The curve " + knob->getName() + " of " + nodeName + " is not authored: ramps are not supported yet.");

            return true;
        }
        if (!PXR_NS::SdfPath::IsValidNamespacedIdentifier(interfaceName)) {
            warn("The builder parameter " + interfaceName + " has a name USD cannot hold: the inputs promoted to it are not authored.");

            return true;
        }
        claimInterface(interfaceName, parameter.get(), "the builder parameter " + parameter->getName());
        if (!checkName(attribute, nodeName)) {
            return true;
        }
        if (!interfaceReads(interfaceName, type, type, attribute, nodeName)) {
            *promoted = false;

            return true;
        }
        PXR_NS::UsdShadeInput materialInput;
        if (_stage) {
            std::map<std::string, PXR_NS::UsdShadeInput>::const_iterator found = _interface.find(interfaceName);
            if (found == _interface.end()) {
                const PXR_NS::UsdShadeInput created = _material.CreateInput(PXR_NS::TfToken(interfaceName), type);
                if (!created || !authorValue(attribute, parameter, type, SceneNodeAuthoring::isAnimated(parameter), created.GetAttr())) {
                    *errorMessage = "Could not author the interface input " + interfaceName + " of " + _materialPath.GetString();

                    return false;
                }
                found = _interface.insert(std::make_pair(interfaceName, created)).first;
            }
            materialInput = found->second;
        }
        PXR_NS::UsdShadeInput read;
        bool reached = false;
        if (!passThrough(scope, interfaceName, materialInput, type, &read, &reached, errorMessage)) {
            return false;
        }
        if (!reached) {
            *promoted = false;

            return true;
        }
        if (!_stage) {
            return true;
        }
        const PXR_NS::UsdShadeInput input = shader.CreateInput(inputToken(attribute.name), type);
        if (!input || !input.ConnectToSource(read)) {
            *errorMessage = "Could not connect the input " + attribute.name + " of " + nodeName + " to the interface input " + interfaceName;

            return false;
        }

        return true;
    } // authorPromoted

    /**
     * @brief Whether the input attribute of the shader nodeName, of type readType, can read the
     * interface input name; when it cannot, warns that the input keeps its own value. The first
     * reader fixes the interface input's type, createdType, which is tracked here rather than read
     * from the stage because the preview authors no stage. Types compare by value type, not role,
     * so a color3f input reads a float3 interface input.
     **/
    bool interfaceReads(const std::string& name,
                        const PXR_NS::SdfValueTypeName& createdType,
                        const PXR_NS::SdfValueTypeName& readType,
                        const NetworkAttribute& attribute,
                        const std::string& nodeName)
    {
        const std::map<std::string, PXR_NS::SdfValueTypeName>::const_iterator known = _interfaceTypes.insert(std::make_pair(name, createdType)).first;
        if (known->second.GetType() == readType.GetType()) {
            return true;
        }
        warn("The material's input " + name + " is a " + known->second.GetAsToken().GetString()
             + ", which the input " + attribute.name + " of " + nodeName + " reads as a " + readType.GetAsToken().GetString()
             + ": the input keeps its own value.");

        return false;
    }

    /**
     * @brief Records that source, described by who, is what the interface input name holds, warning
     * when another source holds it already: the material has one input per name, holding the
     * first source's value.
     **/
    void claimInterface(const std::string& name,
                        const KnobI* source,
                        const std::string& who)
    {
        const std::map<std::string, std::pair<const KnobI*, std::string>>::const_iterator claimed = _interfaceSources.find(name);
        if (claimed == _interfaceSources.end()) {
            _interfaceSources[name] = std::make_pair(source, who);

            return;
        }
        if (claimed->second.first != source) {
            warn("Both " + claimed->second.second + " and " + who + " are named " + name + ": the material's input " + name + " holds the value of "
                 + claimed->second.second + ".");
        }
    }

    /**
     * @brief Connects input attribute of the shader nodeName to the interface input of the Parameter
     * feeding it (past any Dots), authoring that input first. *isParameter is false, authoring
     * nothing, when no Parameter feeds the input; *connected is false, with a warning, when the
     * Parameter cannot feed it, and the input keeps its own value.
     **/
    bool authorParameter(const NodePtr& upstream,
                         const NetworkNode& network,
                         const NetworkAttribute& attribute,
                         const std::string& nodeName,
                         PXR_NS::UsdShadeShader shader,
                         const PXR_NS::SdfPath& scope,
                         bool* isParameter,
                         bool* connected,
                         std::string* errorMessage)
    {
        *isParameter = false;
        *connected = false;
        const NodePtr node = skipDots(upstream);
        const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
        const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect.get());
        if (!parameter) {
            return true;
        }
        *isParameter = true;
        const std::string parameterNode = node->getScriptName_mt_safe();
        std::string reason;
        if (NetworkNode::checkConnection(*parameter, network.getOutputForInput(attribute.name), network, attribute.name, &reason) != NetworkNode::eConnectionOk) {
            warn("The Parameter " + parameterNode + " cannot feed the input " + attribute.name + " of " + nodeName + " (" + reason
                 + "): the input keeps its own value.");

            return true;
        }
        const ShaderAuthoring::ParameterFeed& feed = feedOf(node);
        const PXR_NS::SdfValueTypeName shaderType = ShaderAuthoring::shaderInputType(attribute);
        const NodePtr shaderNode = network.getNode();
        for (const std::pair<NodePtr, std::string>& refused : feed.refused) {
            if ((refused.first == shaderNode) && (refused.second == attribute.name)) {
                warn("The Parameter " + parameterNode + " cannot feed the input " + attribute.name + " of " + nodeName + ", which reads a "
                     + shaderType.GetAsToken().GetString() + " where the other inputs it feeds read a " + feed.type.GetAsToken().GetString()
                     + ": the input keeps its own value.");

                return true;
            }
        }
        *connected = true;
        const PXR_NS::SdfValueTypeName type = feed.type;
        std::string interfaceName;
        const KnobIPtr value = parameterSource(node, *parameter, type, &interfaceName);
        if (!value) {
            return true;
        }
        if (!interfaceReads(interfaceName, type, shaderType, attribute, nodeName)) {
            *connected = false;

            return true;
        }
        PXR_NS::UsdShadeInput materialInput;
        if (!interfaceInput(interfaceName, type, parameter->getType(), value, &materialInput, errorMessage)) {
            return false;
        }
        PXR_NS::UsdShadeInput read;
        bool reached = false;
        if (!passThrough(scope, interfaceName, materialInput, _interfaceTypes[interfaceName], &read, &reached, errorMessage)) {
            return false;
        }
        if (!reached) {
            *connected = false;

            return true;
        }
        if (!_stage) {
            return true;
        }
        const PXR_NS::UsdShadeInput input = shader.CreateInput(inputToken(attribute.name), shaderType);
        if (!input || !input.ConnectToSource(read)) {
            *errorMessage = "Could not connect the input " + attribute.name + " of " + nodeName + " to the interface input " + interfaceName;

            return false;
        }

        return true;
    } // authorParameter

    const ShaderAuthoring::ParameterFeed& feedOf(const NodePtr& parameter)
    {
        std::map<const Node*, ShaderAuthoring::ParameterFeed>::const_iterator feed = _feeds.find(parameter.get());
        if (feed == _feeds.end()) {
            feed = _feeds.insert(std::make_pair(parameter.get(), ShaderAuthoring::parameterFeed(parameter))).first;
        }

        return feed->second;
    }

    /**
     * @brief The knob the interface input of the Parameter node, parameter, takes its value from,
     * with that input's name as *interfaceName; null, with a warning for a name USD cannot hold,
     * when the input is not authored.
     **/
    KnobIPtr parameterSource(const NodePtr& node,
                             const ShaderParameter& parameter,
                             const PXR_NS::SdfValueTypeName& type,
                             std::string* interfaceName)
    {
        const KnobIPtr control = parameter.getBuilderControl();
        const KnobIPtr value = control ? control : parameter.getValueKnob();
        *interfaceName = parameter.getParameterName();
        if (!value || !type) {
            return KnobIPtr();
        }
        const std::string parameterNode = node->getScriptName_mt_safe();
        if (!PXR_NS::SdfPath::IsValidNamespacedIdentifier(*interfaceName)) {
            warn("The Parameter " + parameterNode + " has a name USD cannot hold, " + *interfaceName + ": the inputs it feeds are not authored.");

            return KnobIPtr();
        }
        claimInterface(*interfaceName, value.get(), "the Parameter " + parameterNode);

        return value;
    }

    // The interface input name, of type, holding the values of value, a Parameter of parameterType's, authored once.
    bool interfaceInput(const std::string& name,
                        const PXR_NS::SdfValueTypeName& type,
                        ShaderParameterType parameterType,
                        const KnobIPtr& value,
                        PXR_NS::UsdShadeInput* input,
                        std::string* errorMessage)
    {
        if (!_stage) {
            return true;
        }
        std::map<std::string, PXR_NS::UsdShadeInput>::const_iterator found = _interface.find(name);
        if (found == _interface.end()) {
            const PXR_NS::UsdShadeInput created = _material.CreateInput(PXR_NS::TfToken(name), type);
            const PXR_NS::TfType target = type.GetType();
            if (!created || !author(created.GetAttr(), SceneNodeAuthoring::isAnimated(value), [parameterType, value, target](double frame) {
                    return ShaderAuthoring::parameterValue(parameterType, value, target, frame);
                })) {
                *errorMessage = "Could not author the interface input " + name + " of " + _materialPath.GetString();

                return false;
            }
            found = _interface.insert(std::make_pair(name, created)).first;
        }
        *input = found->second;

        return true;
    }

    bool checkName(const NetworkAttribute& attribute,
                   const std::string& nodeName)
    {
        if (PXR_NS::SdfPath::IsValidNamespacedIdentifier(inputToken(attribute.name).GetString())) {
            return true;
        }
        warn("The input " + attribute.name + " of " + nodeName + " has a name USD cannot hold: it is not authored.");

        return false;
    }

    bool authorKnob(const NetworkNode::AttributeKnobs& knobs,
                    const NetworkAttribute& attribute,
                    const std::string& nodeName,
                    PXR_NS::UsdShadeShader shader,
                    std::string* errorMessage)
    {
        const KnobIPtr knob = (attribute.knob == NetworkKnobKind::None) ? KnobIPtr() : knobs.knob(attribute.name);
        if (!knob) {
            return true;
        }
        const bool animated = SceneNodeAuthoring::isAnimated(knob);
        const PXR_NS::SdfValueTypeName type = ShaderAuthoring::inputValueType(attribute);
        // A curve is authored even at its default, which is never an empty array: a renderer may
        // read an empty one as no curve at all. A ramp at its default is left to the renderer's
        // own, which its knob was seeded from; one that cannot be authored gets no warning then.
        const bool authoredAtDefault = (attribute.knob == NetworkKnobKind::Parametric) && attribute.ramp.empty() && type;
        if (!animated && !knob->differsFromDefault() && !authoredAtDefault) {
            return true;
        }
        if (!type) {
            warn("The curve " + knob->getName() + " of " + nodeName + " is not authored: ramps are not supported yet.");

            return true;
        }
        if (!checkName(attribute, nodeName) || !_stage) {
            return true;
        }
        const PXR_NS::UsdAttribute usdAttribute = shader.CreateInput(inputToken(attribute.name), type).GetAttr();
        if (!authorValue(attribute, knob, type, animated, usdAttribute)) {
            *errorMessage = "Could not author the input " + attribute.name + " of " + nodeName;

            return false;
        }

        return true;
    }

    template <typename VALUE_AT>
    bool author(const PXR_NS::UsdAttribute& usdAttribute,
                bool animated,
                const VALUE_AT& valueAt) const
    {
        return SceneNodeAuthoring::authorValue(usdAttribute, *_edit, animated, valueAt);
    }

    bool authorValue(const NetworkAttribute& attribute,
                     const KnobIPtr& knob,
                     const PXR_NS::SdfValueTypeName& type,
                     bool animated,
                     const PXR_NS::UsdAttribute& usdAttribute) const
    {
        return ShaderAuthoring::authorKnobValue(attribute, knob, type, animated, usdAttribute, *_edit);
    }

    const PXR_NS::UsdStageRefPtr _stage;
    const PXR_NS::UsdShadeMaterial _material;
    const PXR_NS::SdfPath _materialPath;
    const SceneLayerEdit* const _edit;
    const KnobHolder* const _builder;
    const ShaderAuthoring::InputTextures& _textures;
    ShaderAuthoring::InputVolumes* const _volumes;
    std::vector<std::string>* const _warnings;
    std::map<std::pair<const Node*, std::string>, PXR_NS::UsdShadeShader> _shaders;
    ShaderAuthoring::InputTextures _ownRecorded;
    // The textures recorded in _edit, by the Input bringing each in.
    ShaderAuthoring::InputTextures& _recorded;
    // What each Parameter node met so far is authored as.
    std::map<const Node*, ShaderAuthoring::ParameterFeed> _feeds;
    // The material's interface inputs, by name.
    std::map<std::string, PXR_NS::UsdShadeInput> _interface;
    std::map<std::string, PXR_NS::SdfValueTypeName> _interfaceTypes;
    // The knob each interface input takes its value from, and who that is in a warning, by name.
    std::map<std::string, std::pair<const KnobI*, std::string>> _interfaceSources;
    // The NodeGraph each Group is authored as, per target.
    std::set<PXR_NS::SdfPath> _nodeGraphs;
    // The inputs of each NodeGraph, by name.
    std::map<PXR_NS::SdfPath, std::map<std::string, GraphInput>> _graphInputs;
    bool _outputNamesRead = false;
    // By prim path, see loadedOutputNames().
    std::map<std::string, std::set<std::string>> _outputNames;
    // See setLoaded(); null when the whole network is authored.
    const std::unordered_set<const Node*>* _loaded = nullptr;
    std::map<const Node*, PXR_NS::SdfPath> _addedPaths;
    std::set<PXR_NS::SdfPath> _claimedPaths;
};
} // namespace ShaderAuthoring

namespace ShaderAuthoring {
bool
authorKnobValue(const NetworkAttribute& attribute,
                const KnobIPtr& knob,
                const PXR_NS::SdfValueTypeName& type,
                bool animated,
                const PXR_NS::UsdAttribute& usdAttribute,
                const SceneLayerEdit& edit)
{
    const auto author = [&edit](const PXR_NS::UsdAttribute& target, bool sampled, const auto& valueAt) {
        return SceneNodeAuthoring::authorValue(target, edit, sampled, valueAt);
    };

    switch (attribute.knob) {
    case NetworkKnobKind::Double: {
        const KnobDoublePtr k = std::dynamic_pointer_cast<KnobDouble>(knob);
        const int dimensions = attribute.dimensions;
        if (!k) {
            return false;
        }
        if (type == PXR_NS::SdfValueTypeNames->Matrix4d) {
            return author(usdAttribute, animated, [k, dimensions](double frame) { return matrixValue(k, dimensions, frame); });
        }
        if (dimensions == 1) {
            return author(usdAttribute, animated, [k](double frame) { return (float)k->getValueAtTime(frame, 0); });
        }
        if (dimensions == 2) {
            return author(usdAttribute, animated, [k](double frame) { return PXR_NS::GfVec2f((float)k->getValueAtTime(frame, 0), (float)k->getValueAtTime(frame, 1)); });
        }
        if (dimensions == 4) {
            return author(usdAttribute, animated, [k](double frame) { return PXR_NS::GfVec4f((float)k->getValueAtTime(frame, 0), (float)k->getValueAtTime(frame, 1), (float)k->getValueAtTime(frame, 2), (float)k->getValueAtTime(frame, 3)); });
        }
        if (type == PXR_NS::SdfValueTypeNames->Double3) {
            return author(usdAttribute, animated, [k](double frame) { return PXR_NS::GfVec3d(k->getValueAtTime(frame, 0), k->getValueAtTime(frame, 1), k->getValueAtTime(frame, 2)); });
        }

        return author(usdAttribute, animated, [k](double frame) { return PXR_NS::GfVec3f((float)k->getValueAtTime(frame, 0), (float)k->getValueAtTime(frame, 1), (float)k->getValueAtTime(frame, 2)); });
    }
    case NetworkKnobKind::Int: {
        const KnobIntPtr k = std::dynamic_pointer_cast<KnobInt>(knob);

        return k && author(usdAttribute, animated, [k](double frame) { return k->getValueAtTime(frame, 0); });
    }
    case NetworkKnobKind::Bool: {
        const KnobBoolPtr k = std::dynamic_pointer_cast<KnobBool>(knob);

        return k && author(usdAttribute, animated, [k](double frame) { return (bool)k->getValueAtTime(frame, 0); });
    }
    case NetworkKnobKind::Choice: {
        const KnobChoicePtr k = std::dynamic_pointer_cast<KnobChoice>(knob);
        const std::vector<NetworkChoice>& choices = attribute.choices;
        if (!k || choices.empty()) {
            return false;
        }

        const auto chosen = [k, &choices](double frame) -> const NetworkChoice& {
            return choices[std::max(0, std::min((int)choices.size() - 1, k->getValueAtTime(frame, 0)))];
        };

        return author(usdAttribute, animated, [&chosen, &type](double frame) { return ShaderAuthoring::choiceValue(type, chosen(frame)); });
    }
    case NetworkKnobKind::Color: {
        const KnobColorPtr k = std::dynamic_pointer_cast<KnobColor>(knob);
        if (k && (attribute.dimensions == 4)) {
            return author(usdAttribute, animated, [k](double frame) { return PXR_NS::GfVec4f((float)k->getValueAtTime(frame, 0), (float)k->getValueAtTime(frame, 1), (float)k->getValueAtTime(frame, 2), (float)k->getValueAtTime(frame, 3)); });
        }

        return k && author(usdAttribute, animated, [k](double frame) { return PXR_NS::GfVec3f((float)k->getValueAtTime(frame, 0), (float)k->getValueAtTime(frame, 1), (float)k->getValueAtTime(frame, 2)); });
    }
    case NetworkKnobKind::String: {
        const KnobStringBasePtr k = std::dynamic_pointer_cast<KnobStringBase>(knob);

        return k && author(usdAttribute, animated, [k](double frame) { return k->getValueAtTime(frame, 0); });
    }
    case NetworkKnobKind::File: {
        const KnobFilePtr k = std::dynamic_pointer_cast<KnobFile>(knob);
        if (!k) {
            return false;
        }
        const PXR_NS::SdfAssetPath path(SceneNodeAuthoring::getAnchoredFilePath(k));

        return author(usdAttribute, false, [&path](double /*frame*/) { return path; });
    }
    case NetworkKnobKind::Table: {
        const KnobStringBasePtr k = std::dynamic_pointer_cast<KnobStringBase>(knob);

        return k && author(usdAttribute, animated, [k, &attribute](double frame) { return tableValue(attribute, k->getValueAtTime(frame, 0)); });
    }
    case NetworkKnobKind::Parametric: {
        const KnobParametricPtr k = std::dynamic_pointer_cast<KnobParametric>(knob);
        if (!attribute.rampArray.empty()) {
            const PXR_NS::VtValue value = k ? rampValue(attribute, k) : PXR_NS::VtValue();

            return !value.IsEmpty() && author(usdAttribute, false, [&value](double /*frame*/) { return value; });
        }

        return k && author(usdAttribute, false, [k, &type](double /*frame*/) { return curveSamples(k, type); });
    }
    case NetworkKnobKind::None:
        break;
    }

    return false;
} // authorKnobValue

PXR_NS::SdfValueTypeName
portValueType(const std::string& type)
{
    static const std::map<std::string, PXR_NS::SdfValueTypeName> types = {
        { "float", PXR_NS::SdfValueTypeNames->Float },
        { "Float", PXR_NS::SdfValueTypeNames->Float },
        { "int", PXR_NS::SdfValueTypeNames->Int },
        { "Int", PXR_NS::SdfValueTypeNames->Int },
        { "boolean", PXR_NS::SdfValueTypeNames->Bool },
        { "Bool", PXR_NS::SdfValueTypeNames->Bool },
        { "color", PXR_NS::SdfValueTypeNames->Color3f },
        { "Rgb", PXR_NS::SdfValueTypeNames->Color3f },
        { "vector", PXR_NS::SdfValueTypeNames->Vector3f },
        { "point", PXR_NS::SdfValueTypeNames->Point3f },
        { "normal", PXR_NS::SdfValueTypeNames->Normal3f },
        { "Vec2f", PXR_NS::SdfValueTypeNames->Float2 },
        { "Vec3f", PXR_NS::SdfValueTypeNames->Float3 },
        { "Vec3d", PXR_NS::SdfValueTypeNames->Double3 },
        { "string", PXR_NS::SdfValueTypeNames->String },
        { "String", PXR_NS::SdfValueTypeNames->String },
        { "transform", PXR_NS::SdfValueTypeNames->Matrix4d },
        { "Mat4d", PXR_NS::SdfValueTypeNames->Matrix4d },
        { "float2", PXR_NS::SdfValueTypeNames->Float2 },
        { "float3", PXR_NS::SdfValueTypeNames->Float3 },
        { "float4", PXR_NS::SdfValueTypeNames->Float4 },
        { "color3f", PXR_NS::SdfValueTypeNames->Color3f },
        { "vector3f", PXR_NS::SdfValueTypeNames->Vector3f },
        { "normal3f", PXR_NS::SdfValueTypeNames->Normal3f },
        { "point3f", PXR_NS::SdfValueTypeNames->Point3f },
        { "asset", PXR_NS::SdfValueTypeNames->Asset },
        // MaterialX's types, as UsdMtlx maps them.
        { "integer", PXR_NS::SdfValueTypeNames->Int },
        { "color3", PXR_NS::SdfValueTypeNames->Color3f },
        { "color4", PXR_NS::SdfValueTypeNames->Color4f },
        { "vector2", PXR_NS::SdfValueTypeNames->Float2 },
        { "vector3", PXR_NS::SdfValueTypeNames->Float3 },
        { "vector4", PXR_NS::SdfValueTypeNames->Float4 },
        { "matrix33", PXR_NS::SdfValueTypeNames->Matrix3d },
        { "matrix44", PXR_NS::SdfValueTypeNames->Matrix4d },
        { "filename", PXR_NS::SdfValueTypeNames->Asset },
        { "geomname", PXR_NS::SdfValueTypeNames->String },
        { "floatarray", PXR_NS::SdfValueTypeNames->FloatArray },
        { "integerarray", PXR_NS::SdfValueTypeNames->IntArray },
        { "color3array", PXR_NS::SdfValueTypeNames->Color3fArray },
        { "color4array", PXR_NS::SdfValueTypeNames->Color4fArray },
        { "vector2array", PXR_NS::SdfValueTypeNames->Float2Array },
        { "vector3array", PXR_NS::SdfValueTypeNames->Float3Array },
        { "vector4array", PXR_NS::SdfValueTypeNames->Float4Array },
        { "stringarray", PXR_NS::SdfValueTypeNames->StringArray },
        { "geomnamearray", PXR_NS::SdfValueTypeNames->StringArray },
    };
    const std::map<std::string, PXR_NS::SdfValueTypeName>::const_iterator found = types.find(type);

    return (found == types.end()) ? PXR_NS::SdfValueTypeNames->Token : found->second;
}

PXR_NS::VtValue
choiceValue(const PXR_NS::SdfValueTypeName& type,
            const NetworkChoice& choice)
{
    // MaterialX enums are integers or strings holding the choice's value.
    if (type == PXR_NS::SdfValueTypeNames->Int) {
        return PXR_NS::VtValue(std::atoi(choice.value.c_str()));
    }
    if (type == PXR_NS::SdfValueTypeNames->String) {
        return PXR_NS::VtValue(choice.value);
    }

    return PXR_NS::VtValue(PXR_NS::TfToken(choice.id));
}

PXR_NS::SdfValueTypeName
parameterValueType(ShaderParameterType type)
{
    switch (type) {
    case ShaderParameterType::Float:
        return PXR_NS::SdfValueTypeNames->Float;
    case ShaderParameterType::Int:
        return PXR_NS::SdfValueTypeNames->Int;
    case ShaderParameterType::Bool:
        return PXR_NS::SdfValueTypeNames->Bool;
    case ShaderParameterType::Vector:
        return PXR_NS::SdfValueTypeNames->Vector3f;
    case ShaderParameterType::Color:
        return PXR_NS::SdfValueTypeNames->Color3f;
    case ShaderParameterType::String:
        return PXR_NS::SdfValueTypeNames->String;
    case ShaderParameterType::Boolean:
        return PXR_NS::SdfValueTypeNames->Bool;
    case ShaderParameterType::Color4:
        return PXR_NS::SdfValueTypeNames->Color4f;
    case ShaderParameterType::Vector2:
        return PXR_NS::SdfValueTypeNames->Float2;
    case ShaderParameterType::Vector4:
        return PXR_NS::SdfValueTypeNames->Float4;
    case ShaderParameterType::Filename:
        return PXR_NS::SdfValueTypeNames->Asset;
    }

    return PXR_NS::SdfValueTypeNames->Float;
}

PXR_NS::SdfValueTypeName
shaderInputType(const NetworkAttribute& attribute)
{
    const PXR_NS::SdfValueTypeName type = inputValueType(attribute);

    return type ? type : portValueType(attribute.port.type);
}

PXR_NS::VtValue
parameterValue(ShaderParameterType type,
               const KnobIPtr& knob,
               const PXR_NS::TfType& target,
               double frame)
{
    // A MaterialX boolean reads as any other.
    if (type == ShaderParameterType::Boolean) {
        type = ShaderParameterType::Bool;
    }
    const bool toFloat = target.IsA<float>();
    const bool toDouble = target.IsA<double>();
    const bool toVec3f = target.IsA<PXR_NS::GfVec3f>();
    const bool toVec3d = target.IsA<PXR_NS::GfVec3d>();

    switch (type) {
    case ShaderParameterType::Float:
    case ShaderParameterType::Int:
    case ShaderParameterType::Bool: {
        double v = 0;
        if (type == ShaderParameterType::Float) {
            const KnobDoubleBasePtr k = std::dynamic_pointer_cast<KnobDoubleBase>(knob);
            if (!k) {
                return PXR_NS::VtValue();
            }
            v = k->getValueAtTime(frame, 0);
        } else if (type == ShaderParameterType::Int) {
            const KnobIntBasePtr k = std::dynamic_pointer_cast<KnobIntBase>(knob);
            if (!k) {
                return PXR_NS::VtValue();
            }
            v = k->getValueAtTime(frame, 0);
        } else {
            const KnobBoolBasePtr k = std::dynamic_pointer_cast<KnobBoolBase>(knob);
            if (!k) {
                return PXR_NS::VtValue();
            }
            v = k->getValueAtTime(frame, 0) ? 1 : 0;
        }
        if (toFloat) {
            return PXR_NS::VtValue((float)v);
        }
        if (toDouble) {
            return PXR_NS::VtValue(v);
        }
        // A fractional value has no integer or boolean reading that would not surprise.
        if (type != ShaderParameterType::Float) {
            if (target.IsA<int>()) {
                return PXR_NS::VtValue((int)v);
            }
            if (target.IsA<bool>()) {
                return PXR_NS::VtValue(v != 0);
            }
        }
        // A boolean is a switch, not a level.
        if (type != ShaderParameterType::Bool) {
            if (toVec3f) {
                return PXR_NS::VtValue(PXR_NS::GfVec3f((float)v));
            }
            if (toVec3d) {
                return PXR_NS::VtValue(PXR_NS::GfVec3d(v));
            }
        }

        return PXR_NS::VtValue();
    }
    case ShaderParameterType::Vector:
    case ShaderParameterType::Color: {
        const KnobDoubleBasePtr k = std::dynamic_pointer_cast<KnobDoubleBase>(knob);
        if (!k || (k->getDimension() < 3)) {
            return PXR_NS::VtValue();
        }
        const PXR_NS::GfVec3d v(k->getValueAtTime(frame, 0), k->getValueAtTime(frame, 1), k->getValueAtTime(frame, 2));
        if (toVec3f) {
            return PXR_NS::VtValue(PXR_NS::GfVec3f(v));
        }
        if (toVec3d) {
            return PXR_NS::VtValue(v);
        }

        return PXR_NS::VtValue();
    }
    case ShaderParameterType::String: {
        const KnobStringBasePtr k = std::dynamic_pointer_cast<KnobStringBase>(knob);
        if (!k || !target.IsA<std::string>()) {
            return PXR_NS::VtValue();
        }

        return PXR_NS::VtValue(k->getValueAtTime(frame, 0));
    }
    case ShaderParameterType::Vector2: {
        const KnobDoubleBasePtr k = std::dynamic_pointer_cast<KnobDoubleBase>(knob);
        if (!k || (k->getDimension() < 2) || !target.IsA<PXR_NS::GfVec2f>()) {
            return PXR_NS::VtValue();
        }

        return PXR_NS::VtValue(PXR_NS::GfVec2f((float)k->getValueAtTime(frame, 0), (float)k->getValueAtTime(frame, 1)));
    }
    case ShaderParameterType::Color4:
    case ShaderParameterType::Vector4: {
        const KnobDoubleBasePtr k = std::dynamic_pointer_cast<KnobDoubleBase>(knob);
        if (!k || (k->getDimension() < 4) || !target.IsA<PXR_NS::GfVec4f>()) {
            return PXR_NS::VtValue();
        }

        return PXR_NS::VtValue(PXR_NS::GfVec4f((float)k->getValueAtTime(frame, 0), (float)k->getValueAtTime(frame, 1), (float)k->getValueAtTime(frame, 2), (float)k->getValueAtTime(frame, 3)));
    }
    case ShaderParameterType::Filename: {
        const KnobFilePtr k = std::dynamic_pointer_cast<KnobFile>(knob);
        if (!k || !target.IsA<PXR_NS::SdfAssetPath>()) {
            return PXR_NS::VtValue();
        }

        return PXR_NS::VtValue(PXR_NS::SdfAssetPath(SceneNodeAuthoring::getAnchoredFilePath(k)));
    }
    case ShaderParameterType::Boolean:
        break;
    }

    return PXR_NS::VtValue();
} // parameterValue

ParameterFeed
parameterFeed(const NodePtr& parameter)
{
    ParameterFeed ret;
    const EffectInstancePtr effect = parameter ? parameter->getEffectInstance() : EffectInstancePtr();
    const ShaderParameter* own = dynamic_cast<const ShaderParameter*>(effect.get());
    if (!own) {
        return ret;
    }
    const ShaderParameterType ownType = own->getType();
    ret.type = parameterValueType(ownType);
    const KnobIPtr value = own->getValueKnob();
    const NodeCollectionPtr group = parameter->getGroup();
    if (!group || !value) {
        return ret;
    }
    struct Fed {
        NodePtr node;
        std::string attribute;
        PXR_NS::SdfValueTypeName type;
    };
    std::vector<Fed> fed;
    const NodesList nodes = group->getNodes();
    for (const NodePtr& node : nodes) {
        const EffectInstancePtr nodeEffect = (node && node->isActivated()) ? node->getEffectInstance() : EffectInstancePtr();
        const NetworkNode* network = dynamic_cast<const NetworkNode*>(nodeEffect.get());
        if (!network || dynamic_cast<const ShaderParameter*>(network)) {
            continue;
        }
        const std::vector<std::string> ports = network->getPorts();
        for (int i = 0; i < (int)ports.size(); ++i) {
            if (realSource(node, i) != parameter) {
                continue;
            }
            const NetworkAttribute* attribute = findAttribute(*network, ports[i]);
            if (!attribute || (NetworkNode::checkConnection(*own, network->getOutputForInput(ports[i]), *network, ports[i]) != NetworkNode::eConnectionOk)) {
                continue;
            }
            fed.push_back(Fed { node, ports[i], shaderInputType(*attribute) });
        }
    }
    std::set<std::string> types;
    for (const Fed& input : fed) {
        types.insert(input.type.GetType().GetTypeName());
    }
    if ((types.size() == 1) && (fed.front().type.GetType() != ret.type.GetType())
        && !parameterValue(ownType, value, fed.front().type.GetType(), 0).IsEmpty()) {
        ret.type = fed.front().type;

        return ret;
    }
    for (const Fed& input : fed) {
        if (input.type.GetType() != ret.type.GetType()) {
            ret.refused.push_back(std::make_pair(input.node, input.attribute));
        }
    }

    return ret;
} // parameterFeed

bool
parameterFeeds(const NodePtr& parameter,
               const ParameterFeed& feed,
               const NetworkNode& network,
               const std::string& attribute)
{
    const EffectInstancePtr effect = parameter ? parameter->getEffectInstance() : EffectInstancePtr();
    const ShaderParameter* own = dynamic_cast<const ShaderParameter*>(effect.get());
    if (!own || (NetworkNode::checkConnection(*own, network.getOutputForInput(attribute), network, attribute) != NetworkNode::eConnectionOk)) {
        return false;
    }
    const NodePtr node = network.getNode();
    for (const std::pair<NodePtr, std::string>& refused : feed.refused) {
        if ((refused.first == node) && (refused.second == attribute)) {
            return false;
        }
    }

    return true;
}

PXR_NS::SdfValueTypeName
inputValueType(const NetworkAttribute& attribute)
{
    const std::string& type = attribute.port.type;

    switch (attribute.knob) {
    case NetworkKnobKind::None:
        return portValueType(type);
    case NetworkKnobKind::Double:
        switch (attribute.dimensions) {
        case 1:
            return PXR_NS::SdfValueTypeNames->Float;
        case 2:
            return PXR_NS::SdfValueTypeNames->Float2;
        case 3: {
            const PXR_NS::SdfValueTypeName vector = portValueType(type);

            return (vector.GetType() == PXR_NS::SdfValueTypeNames->Float3.GetType()) || (vector == PXR_NS::SdfValueTypeNames->Double3) ? vector : PXR_NS::SdfValueTypeNames->Float3;
        }
        case 4:
            return PXR_NS::SdfValueTypeNames->Float4;
        case 12:
        case 16:
            return PXR_NS::SdfValueTypeNames->Matrix4d;
        default:
            return PXR_NS::SdfValueTypeName();
        }
    case NetworkKnobKind::Int:
        return PXR_NS::SdfValueTypeNames->Int;
    case NetworkKnobKind::Bool:
        return PXR_NS::SdfValueTypeNames->Bool;
    case NetworkKnobKind::Choice:
        if (type == "integer") {
            return PXR_NS::SdfValueTypeNames->Int;
        }

        return (type == "string") ? PXR_NS::SdfValueTypeNames->String : PXR_NS::SdfValueTypeNames->Token;
    case NetworkKnobKind::Color:
        return (attribute.dimensions == 4) ? PXR_NS::SdfValueTypeNames->Color4f : PXR_NS::SdfValueTypeNames->Color3f;
    case NetworkKnobKind::String:
        return PXR_NS::SdfValueTypeNames->String;
    case NetworkKnobKind::File:
        return PXR_NS::SdfValueTypeNames->Asset;
    case NetworkKnobKind::Table: {
        const PXR_NS::SdfValueTypeName table = portValueType(type);
        if (table.IsArray() || (table == PXR_NS::SdfValueTypeNames->Matrix3d) || (table == PXR_NS::SdfValueTypeNames->Matrix4d)) {
            return table;
        }
        if ((type == "array_int") || (type == "IntVector")) {
            return PXR_NS::SdfValueTypeNames->IntArray;
        }
        if (type == "RgbVector") {
            return PXR_NS::SdfValueTypeNames->Color3fArray;
        }

        return PXR_NS::SdfValueTypeNames->FloatArray;
    }
    case NetworkKnobKind::Parametric:
        if (!attribute.rampArray.empty()) {
            if (attribute.rampArray == "positions") {
                return PXR_NS::SdfValueTypeNames->FloatArray;
            }
            if (attribute.rampArray == "interpolation_types") {
                return PXR_NS::SdfValueTypeNames->IntArray;
            }
            if (attribute.rampArray == "values") {
                return (attribute.dimensions == 3) ? PXR_NS::SdfValueTypeNames->Color3fArray : PXR_NS::SdfValueTypeNames->FloatArray;
            }
            break;
        }
        if (!attribute.ramp.empty()) {
            break;
        }
        if ((type == "array_float") || (attribute.dimensions == 1)) {
            return PXR_NS::SdfValueTypeNames->FloatArray;
        }
        if (type == "array_color") {
            return PXR_NS::SdfValueTypeNames->Color3fArray;
        }

        return PXR_NS::SdfValueTypeNames->Vector3fArray;
    }

    return PXR_NS::SdfValueTypeName();
} // inputValueType

bool
authorShaderNetwork(const NodePtr& result,
                    const PXR_NS::UsdStageRefPtr& stage,
                    const PXR_NS::SdfPath& materialPath,
                    const SceneLayerEdit* edit,
                    const InputTextures& textures,
                    std::vector<std::string>* warnings,
                    std::string* errorMessage,
                    InputTextures* recorded,
                    InputVolumes* volumes)
{
    PXR_NS::UsdShadeMaterial material;

    if (stage) {
        material = PXR_NS::UsdShadeMaterial::Define(stage, materialPath);
        if (!material) {
            *errorMessage = "Could not author the material " + materialPath.GetString();

            return false;
        }
    }
    // Held, as the material is authored on scene workers while the main thread may destroy result.
    const std::shared_ptr<const NetworkNode> output = result ? std::dynamic_pointer_cast<const NetworkNode>(result->getEffectInstance()) : std::shared_ptr<const NetworkNode>();
    const NodeCollectionPtr group = result ? result->getGroup() : NodeCollectionPtr();
    NetworkAuthor author(stage, material, materialPath, edit, dynamic_cast<const KnobHolder*>(group.get()), textures, recorded, volumes, warnings);
    bool anyTerminal = false;
    if (output) {
        for (const ShaderTerminal& terminal : shaderOutputTerminals()) {
            const int input = portInput(*output, terminal.port);
            const NodePtr upstream = (input >= 0) ? result->getRealInput(input) : NodePtr();
            if (!upstream) {
                continue;
            }
            PXR_NS::UsdShadeConnectionSourceInfo source;
            bool connected = false;
            if (!author.authorSource(upstream, output->getOutputForInput(terminal.port), terminal.target, author.targetScope(terminal.target), &source, &connected, errorMessage)) {
                return false;
            }
            if (!connected) {
                continue;
            }
            anyTerminal = true;
            if (stage && !connectTerminal(material, terminal, source, errorMessage)) {
                return false;
            }
        }
    }
    if (output && !author.authorSettings(*output, errorMessage)) {
        return false;
    }
    if (!anyTerminal) {
        const std::string warning = "No shader is connected to the Output node: the material has no outputs.";
        if (std::find(warnings->begin(), warnings->end(), warning) == warnings->end()) {
            warnings->push_back(warning);
        }
    }

    return true;
} // authorShaderNetwork

struct LoadedNetworkAuthor::Implementation {
    // Declared before author, which holds it.
    const InputTextures textures;
    NetworkAuthor author;

    Implementation(const PXR_NS::UsdStageRefPtr& stage,
                   const PXR_NS::SdfPath& materialPath,
                   const SceneLayerEdit& edit,
                   const KnobHolder* builder,
                   std::vector<std::string>* warnings)
        : textures()
        , author(stage, PXR_NS::UsdShadeMaterial(stage ? stage->GetPrimAtPath(materialPath) : PXR_NS::UsdPrim()), materialPath, &edit, builder, textures, NULL, NULL, warnings)
    {
    }
};

LoadedNetworkAuthor::LoadedNetworkAuthor(const PXR_NS::UsdStageRefPtr& stage,
                                         const PXR_NS::SdfPath& materialPath,
                                         const SceneLayerEdit& edit,
                                         const KnobHolder* builder,
                                         const std::unordered_set<const Node*>& loaded,
                                         const std::vector<PXR_NS::SdfPath>& graphs,
                                         std::vector<std::string>* warnings)
    : _imp(new Implementation(stage, materialPath, edit, builder, warnings))
{
    _imp->author.setLoaded(&loaded, graphs);
    const PXR_NS::UsdShadeMaterial material(stage ? stage->GetPrimAtPath(materialPath) : PXR_NS::UsdPrim());
    const NodeGroup* group = dynamic_cast<const NodeGroup*>(builder);
    if (!material || !group) {
        return;
    }
    // A loaded Parameter stands for the material input it was loaded from, which is never
    // authored again.
    NodesList nodes;
    group->getNodes_recursive(nodes, true);
    for (const NodePtr& node : nodes) {
        const ShaderParameter* parameter = (node && loaded.count(node.get())) ? dynamic_cast<const ShaderParameter*>(node->getEffectInstance().get()) : NULL;
        const std::string property = parameter ? parameter->getSourceProperty() : std::string();
        if (property.empty() || !PXR_NS::SdfPath::IsValidPathString(property)) {
            continue;
        }
        const PXR_NS::SdfPath path(property);
        if (path.IsPropertyPath() && (path.GetPrimPath() == materialPath)) {
            _imp->author.useInterface(parameter->getParameterName(), material.GetInput(PXR_NS::UsdShadeUtils::GetBaseNameAndType(path.GetNameToken()).first));
        }
    }
}

LoadedNetworkAuthor::~LoadedNetworkAuthor()
{
}

bool
LoadedNetworkAuthor::resolve(const NodePtr& upstream,
                             const std::string& output,
                             const std::string& target,
                             const PXR_NS::SdfPath& scope,
                             PXR_NS::SdfPath* source,
                             PXR_NS::SdfValueTypeName* type,
                             std::string* errorMessage)
{
    *source = PXR_NS::SdfPath();
    *type = PXR_NS::SdfValueTypeName();
    PXR_NS::UsdShadeConnectionSourceInfo info;
    bool connected = false;
    if (!_imp->author.authorSource(upstream, output, target, scope, &info, &connected, errorMessage)) {
        return false;
    }
    if (!connected || !info.IsValid()) {
        return true;
    }
    // As for the terminals authorShaderNetwork() authors.
    if ((target == kShaderTargetCycles) && (info.sourceType == PXR_NS::UsdShadeAttributeType::Output)
        && !info.source.GetPrim().IsA<PXR_NS::UsdShadeShader>()) {
        const PXR_NS::UsdShadeAttributeVector producing = info.source.GetOutput(info.sourceName).GetValueProducingAttributes(true);
        if (producing.size() == 1) {
            info = PXR_NS::UsdShadeConnectionSourceInfo(PXR_NS::UsdShadeOutput(producing.front()));
        }
    }
    *source = info.source.GetPath().AppendProperty(PXR_NS::UsdShadeUtils::GetFullName(info.sourceName, info.sourceType));
    *type = info.typeName;

    return true;
} // LoadedNetworkAuthor::resolve

bool
connectTerminal(const PXR_NS::UsdShadeMaterial& material,
                const ShaderTerminal& terminal,
                PXR_NS::UsdShadeConnectionSourceInfo source,
                std::string* errorMessage)
{
    // UsdImaging hands the renderer the name of the output a terminal connects to, not that
    // of the shader it resolves to, and Cycles picks a native node's output by that name: its
    // terminals reach past a Group's NodeGraph outputs to the shader output itself.
    if ((terminal.target == kShaderTargetCycles) && (source.sourceType == PXR_NS::UsdShadeAttributeType::Output)
        && !source.source.GetPrim().IsA<PXR_NS::UsdShadeShader>()) {
        const PXR_NS::UsdShadeAttributeVector producing = source.source.GetOutput(source.sourceName).GetValueProducingAttributes(true);
        if (producing.size() == 1) {
            source = PXR_NS::UsdShadeConnectionSourceInfo(PXR_NS::UsdShadeOutput(producing.front()));
        }
    }
    // The preview network is the one every renderer falls back to, so it has no render context.
    const PXR_NS::TfToken renderContext((terminal.target == kShaderTargetPreview) ? std::string() : terminal.target);
    PXR_NS::UsdShadeOutput materialOutput;
    if (terminal.output == "surface") {
        materialOutput = material.CreateSurfaceOutput(renderContext);
    } else if (terminal.output == "displacement") {
        materialOutput = material.CreateDisplacementOutput(renderContext);
    } else {
        materialOutput = material.CreateVolumeOutput(renderContext);
    }
    if (!materialOutput || !materialOutput.ConnectToSource(source)) {
        *errorMessage = "Could not connect the " + terminal.target + " " + terminal.output + " output of " + material.GetPath().GetString();

        return false;
    }

    return true;
}

MaterialNetworkAuthor::MaterialNetworkAuthor(const PXR_NS::UsdStageRefPtr& stage,
                                             const PXR_NS::UsdShadeMaterial& material,
                                             const PXR_NS::SdfPath& materialPath,
                                             const SceneLayerEdit* edit,
                                             const KnobHolder* builder,
                                             const InputTextures& textures,
                                             std::vector<std::string>* warnings,
                                             InputTextures* recorded,
                                             InputVolumes* volumes)
    : _imp(new NetworkAuthor(stage, material, materialPath, edit, builder, textures, recorded, volumes, warnings))
{
}

MaterialNetworkAuthor::~MaterialNetworkAuthor()
{
}

PXR_NS::SdfPath
MaterialNetworkAuthor::targetScope(const std::string& target) const
{
    return _imp->targetScope(target);
}

bool
MaterialNetworkAuthor::authorSource(const NodePtr& upstream,
                                    const std::string& output,
                                    const std::string& target,
                                    const PXR_NS::SdfPath& scope,
                                    PXR_NS::UsdShadeConnectionSourceInfo* source,
                                    bool* connected,
                                    std::string* errorMessage)
{
    return _imp->authorSource(upstream, output, target, scope, source, connected, errorMessage);
}

bool
MaterialNetworkAuthor::authorEnclosedSource(const NodePtr& upstream,
                                            const std::string& output,
                                            const PXR_NS::SdfValueTypeName& type,
                                            const std::string& target,
                                            PXR_NS::UsdShadeConnectionSourceInfo* source,
                                            bool* connected,
                                            std::string* errorMessage)
{
    return _imp->authorEnclosedSource(upstream, output, type, target, source, connected, errorMessage);
}

bool
MaterialNetworkAuthor::authorParameterInput(const NodePtr& parameter,
                                            PXR_NS::UsdShadeInput* input,
                                            PXR_NS::SdfValueTypeName* type,
                                            bool* authored,
                                            std::string* errorMessage)
{
    return _imp->authorParameterValue(parameter, input, type, authored, errorMessage);
}

bool
MaterialNetworkAuthor::authorSettings(const NetworkNode& output,
                                      std::string* errorMessage)
{
    return _imp->authorSettings(output, errorMessage);
}

bool
findImageSettings(const std::string& shaderId,
                  const std::string& input,
                  std::vector<ImageSetting>* settings)
{
    struct Found {
        bool image = false;
        std::vector<ImageSetting> settings;
    };
    static std::mutex cacheMutex;
    static std::map<std::pair<std::string, std::string>, Found> cache;
    const std::pair<std::string, std::string> key(shaderId, input);
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        const std::map<std::pair<std::string, std::string>, Found>::const_iterator cached = cache.find(key);
        if (cached != cache.end()) {
            *settings = cached->second.settings;

            return cached->second.image;
        }
    }

    Found found;
    // A shader's plug-in ID is its info:id unless another renderer's node already has that ID.
    std::vector<std::string> candidates(1, shaderId);
    for (const std::pair<std::string, std::vector<std::string>>& plugin : NetworkNode::registeredPlugins()) {
        if (plugin.first != shaderId) {
            candidates.push_back(plugin.first);
        }
    }
    for (const std::string& pluginId : candidates) {
        const NetworkNodeLayout* layout = NetworkNode::findLayout(pluginId);
        if (!layout || (layout->getShaderId() != shaderId)) {
            continue;
        }
        const std::vector<NetworkAttribute>::const_iterator file = std::find_if(layout->attributes.begin(), layout->attributes.end(), [&input](const NetworkAttribute& a) { return a.image && !a.vdb && (a.name == input); });
        if (file == layout->attributes.end()) {
            continue;
        }
        found.image = true;
        for (const std::pair<std::string, std::string>& setting : file->imageSettings) {
            const std::vector<NetworkAttribute>::const_iterator attribute = std::find_if(layout->attributes.begin(), layout->attributes.end(), [&setting](const NetworkAttribute& a) { return a.name == setting.first; });
            if (attribute == layout->attributes.end()) {
                continue;
            }
            ImageSetting value;
            value.input = setting.first;
            value.type = inputValueType(*attribute);
            value.value = settingValue(*attribute, setting.second);
            if (value.type && !value.value.IsEmpty()) {
                found.settings.push_back(value);
            }
        }
        break;
    }
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        cache[key] = found;
    }
    *settings = found.settings;

    return found.image;
} // findImageSettings
} // namespace ShaderAuthoring

NATRON_NAMESPACE_EXIT
