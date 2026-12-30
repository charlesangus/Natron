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

#include "MaterialNetworkLoader.h"

#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4i.h>
#include <pxr/base/tf/stringUtils.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <locale>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkGroup.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/NetworkLayout.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Nodes/Scene/Shaders/ShaderPlaceholder.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace MaterialNetworkLoader {

using MaterialReader::Connection;
using MaterialReader::Input;
using MaterialReader::MaterialDescription;
using MaterialReader::NodeGraph;
using MaterialReader::Output;
using MaterialReader::Shader;
using MaterialReader::Terminal;

namespace {

    // Wider and taller than a drawn network node with no ports, so that an estimate never undercuts it.
    const double kNodeWidth = 200.;
    const double kNodeHeaderHeight = 48.;
    const double kPortRowHeight = 18.;
    const double kColumnGap = 100.;
    const double kRowGap = 30.;

    QString
    tr(const char* text)
    {
        return QCoreApplication::translate("MaterialNetworkLoader", text);
    }

    QString
    qText(const std::string& text)
    {
        return QString::fromUtf8(text.c_str());
    }

    std::string
    formatNumber(double value,
                 int digits)
    {
        std::ostringstream stream;
        stream.imbue(std::locale::classic());
        stream << std::setprecision(digits) << value;

        return stream.str();
    }

    template <typename V>
    bool
    appendVector(const VtValue& value,
                 std::vector<double>* components)
    {
        if (!value.IsHolding<V>()) {
            return false;
        }
        const V& v = value.UncheckedGet<V>();
        for (std::size_t i = 0; i < V::dimension; ++i) {
            components->push_back((double)v[i]);
        }

        return true;
    }

    template <typename M>
    bool
    appendMatrix(const VtValue& value,
                 std::vector<double>* components)
    {
        if (!value.IsHolding<M>()) {
            return false;
        }
        const M& m = value.UncheckedGet<M>();
        for (std::size_t row = 0; row < M::numRows; ++row) {
            for (std::size_t column = 0; column < M::numColumns; ++column) {
                components->push_back(m[row][column]);
            }
        }

        return true;
    }

    // The numbers of value, row by row for a matrix, and the digits that print them back exactly.
    bool
    numericComponents(const VtValue& value,
                      std::vector<double>* components,
                      int* digits)
    {
        components->clear();
        *digits = std::numeric_limits<double>::max_digits10;
        if (value.IsHolding<float>()) {
            components->push_back(value.UncheckedGet<float>());
            *digits = std::numeric_limits<float>::max_digits10;

            return true;
        }
        if (value.IsHolding<double>()) {
            components->push_back(value.UncheckedGet<double>());

            return true;
        }
        if (value.IsHolding<int>()) {
            components->push_back(value.UncheckedGet<int>());

            return true;
        }
        if (value.IsHolding<bool>()) {
            components->push_back(value.UncheckedGet<bool>() ? 1. : 0.);

            return true;
        }
        if (appendVector<GfVec2f>(value, components) || appendVector<GfVec3f>(value, components) || appendVector<GfVec4f>(value, components)) {
            *digits = std::numeric_limits<float>::max_digits10;

            return true;
        }

        return appendVector<GfVec2d>(value, components) || appendVector<GfVec3d>(value, components) || appendVector<GfVec4d>(value, components) || appendVector<GfVec2i>(value, components) || appendVector<GfVec3i>(value, components) || appendVector<GfVec4i>(value, components) || appendMatrix<GfMatrix3d>(value, components) || appendMatrix<GfMatrix4d>(value, components);
    }

    bool
    textValue(const VtValue& value,
              std::string* text)
    {
        if (value.IsHolding<std::string>()) {
            *text = value.UncheckedGet<std::string>();

            return true;
        }
        if (value.IsHolding<TfToken>()) {
            *text = value.UncheckedGet<TfToken>().GetString();

            return true;
        }
        if (value.IsHolding<SdfAssetPath>()) {
            *text = value.UncheckedGet<SdfAssetPath>().GetAssetPath();

            return true;
        }

        return false;
    }

    std::vector<double>
    parseNumbers(const std::string& text)
    {
        std::vector<double> ret;
        std::istringstream stream(text);
        stream.imbue(std::locale::classic());
        double value = 0.;
        while (stream >> value) {
            ret.push_back(value);
        }

        return ret;
    }

    template <typename V>
    VtValue
    makeVector(const std::vector<double>& components)
    {
        if (components.size() != V::dimension) {
            return VtValue();
        }
        V v;
        for (std::size_t i = 0; i < V::dimension; ++i) {
            v[i] = (typename V::ScalarType)components[i];
        }

        return VtValue(v);
    }

    template <typename M>
    VtValue
    makeMatrix(const std::vector<double>& components)
    {
        if (components.size() != M::numRows * M::numColumns) {
            return VtValue();
        }
        M m(1.);
        for (std::size_t row = 0; row < M::numRows; ++row) {
            for (std::size_t column = 0; column < M::numColumns; ++column) {
                m[row][column] = components[row * M::numColumns + column];
            }
        }

        return VtValue(m);
    }

    // The MaterialX type of a value type; empty for one with no single MaterialX type, such as a token.
    std::string
    mtlxTypeOf(const SdfValueTypeName& type)
    {
        const SdfValueTypeName scalar = type.GetScalarType();
        if (scalar == SdfValueTypeNames->Float || scalar == SdfValueTypeNames->Double || scalar == SdfValueTypeNames->Half) {
            return "float";
        }
        if (scalar == SdfValueTypeNames->Int) {
            return "integer";
        }
        if (scalar == SdfValueTypeNames->Bool) {
            return "boolean";
        }
        if (scalar == SdfValueTypeNames->Color3f || scalar == SdfValueTypeNames->Color3d) {
            return "color3";
        }
        if (scalar == SdfValueTypeNames->Color4f || scalar == SdfValueTypeNames->Color4d) {
            return "color4";
        }
        if (scalar == SdfValueTypeNames->Float2 || scalar == SdfValueTypeNames->Double2 || scalar == SdfValueTypeNames->TexCoord2f) {
            return "vector2";
        }
        if (scalar == SdfValueTypeNames->Float3 || scalar == SdfValueTypeNames->Double3 || scalar == SdfValueTypeNames->Vector3f || scalar == SdfValueTypeNames->Point3f || scalar == SdfValueTypeNames->Normal3f) {
            return "vector3";
        }
        if (scalar == SdfValueTypeNames->Float4 || scalar == SdfValueTypeNames->Double4) {
            return "vector4";
        }
        if (scalar == SdfValueTypeNames->String) {
            return "string";
        }
        if (scalar == SdfValueTypeNames->Asset) {
            return "filename";
        }
        if (scalar == SdfValueTypeNames->Matrix3d) {
            return "matrix33";
        }
        if (scalar == SdfValueTypeNames->Matrix4d) {
            return "matrix44";
        }

        return std::string();
    }

    std::optional<ShaderParameterType>
    parameterTypeOf(const SdfValueTypeName& type)
    {
        const SdfValueTypeName scalar = type.GetScalarType();
        if (scalar == SdfValueTypeNames->Float || scalar == SdfValueTypeNames->Double || scalar == SdfValueTypeNames->Half) {
            return ShaderParameterType::Float;
        }
        if (scalar == SdfValueTypeNames->Int) {
            return ShaderParameterType::Int;
        }
        if (scalar == SdfValueTypeNames->Bool) {
            return ShaderParameterType::Boolean;
        }
        if (scalar == SdfValueTypeNames->Color3f || scalar == SdfValueTypeNames->Color3d) {
            return ShaderParameterType::Color;
        }
        if (scalar == SdfValueTypeNames->Color4f || scalar == SdfValueTypeNames->Color4d) {
            return ShaderParameterType::Color4;
        }
        if (scalar == SdfValueTypeNames->Float2 || scalar == SdfValueTypeNames->Double2 || scalar == SdfValueTypeNames->TexCoord2f) {
            return ShaderParameterType::Vector2;
        }
        if (scalar == SdfValueTypeNames->Float3 || scalar == SdfValueTypeNames->Double3 || scalar == SdfValueTypeNames->Vector3f || scalar == SdfValueTypeNames->Point3f || scalar == SdfValueTypeNames->Normal3f) {
            return ShaderParameterType::Vector;
        }
        if (scalar == SdfValueTypeNames->Float4 || scalar == SdfValueTypeNames->Double4) {
            return ShaderParameterType::Vector4;
        }
        if (scalar == SdfValueTypeNames->String || scalar == SdfValueTypeNames->Token) {
            return ShaderParameterType::String;
        }
        if (scalar == SdfValueTypeNames->Asset) {
            return ShaderParameterType::Filename;
        }

        return std::nullopt;
    }

    const char*
    terminalOutputName(MaterialReader::TerminalEnum terminal)
    {
        switch (terminal) {
        case MaterialReader::eTerminalSurface:
            return "surface";
        case MaterialReader::eTerminalDisplacement:
            return "displacement";
        case MaterialReader::eTerminalVolume:
            return "volume";
        }

        return "surface";
    }

    std::optional<int>
    choiceIndex(const NetworkAttribute* attribute,
                const VtValue& value)
    {
        const std::vector<NetworkChoice> empty;
        const std::vector<NetworkChoice>& choices = attribute ? attribute->choices : empty;
        std::string text;
        if (value.IsHolding<int>()) {
            const int wanted = value.UncheckedGet<int>();
            for (std::size_t i = 0; i < choices.size(); ++i) {
                if (std::atoi(choices[i].value.c_str()) == wanted) {
                    return (int)i;
                }
            }
            if (choices.empty()) {
                return wanted;
            }

            return std::nullopt;
        }
        if (!textValue(value, &text)) {
            return std::nullopt;
        }
        for (std::size_t i = 0; i < choices.size(); ++i) {
            if ((choices[i].value == text) || (choices[i].id == text)) {
                return (int)i;
            }
        }

        return std::nullopt;
    }

    std::string
    filePathOf(const VtValue& value)
    {
        if (value.IsHolding<SdfAssetPath>()) {
            const SdfAssetPath& path = value.UncheckedGet<SdfAssetPath>();

            return path.GetResolvedPath().empty() ? path.GetAssetPath() : path.GetResolvedPath();
        }
        std::string text;
        (void)textValue(value, &text);

        return text;
    }

    template <typename T>
    void
    setKnobDimension(Knob<T>& knob,
                     const std::optional<double>& time,
                     int dimension,
                     const T& value)
    {
        if (time) {
            knob.setValueAtTime(*time, value, ViewSpec::all(), dimension);
        } else {
            (void)knob.setValue(value, ViewSpec::all(), dimension);
        }
    }

    /**
     * @brief Sets knob to value, at time when given, as authoring would read it back: the inverse of
     * ShaderAuthoring's value authoring. attribute, when given, holds a choice knob's entries.
     **/
    bool
    setKnobFromValue(const KnobIPtr& knob,
                     const NetworkAttribute* attribute,
                     const VtValue& value,
                     const std::optional<double>& time)
    {
        if (!knob || value.IsEmpty()) {
            return false;
        }
        if (const KnobChoicePtr choice = std::dynamic_pointer_cast<KnobChoice>(knob)) {
            const std::optional<int> index = choiceIndex(attribute, value);
            if (!index) {
                return false;
            }
            setKnobDimension<int>(*choice, time, 0, *index);

            return true;
        }
        if (const KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(knob)) {
            setKnobDimension<std::string>(*file, std::nullopt, 0, filePathOf(value));

            return true;
        }
        if (const KnobStringBasePtr string = std::dynamic_pointer_cast<KnobStringBase>(knob)) {
            std::string text;
            if ((attribute && (attribute->knob == NetworkKnobKind::Table)) || !textValue(value, &text)) {
                return false;
            }
            setKnobDimension<std::string>(*string, time, 0, text);

            return true;
        }
        std::vector<double> components;
        int digits = 0;
        if (!numericComponents(value, &components, &digits) || components.empty()) {
            return false;
        }
        if (const KnobBoolBasePtr boolean = std::dynamic_pointer_cast<KnobBoolBase>(knob)) {
            setKnobDimension<bool>(*boolean, time, 0, components[0] != 0.);

            return true;
        }
        if (const KnobIntBasePtr integer = std::dynamic_pointer_cast<KnobIntBase>(knob)) {
            const int dimensions = std::min(integer->getDimension(), (int)components.size());
            for (int i = 0; i < dimensions; ++i) {
                setKnobDimension<int>(*integer, time, i, (int)components[i]);
            }

            return true;
        }
        if (const KnobDoubleBasePtr real = std::dynamic_pointer_cast<KnobDoubleBase>(knob)) {
            const int dimensions = real->getDimension();
            if (value.IsHolding<GfMatrix4d>() && (dimensions == 12)) {
                // The inverse of authoring's 3x4 matrix, which USD stores transposed.
                for (int row = 0; row < 3; ++row) {
                    for (int column = 0; column < 4; ++column) {
                        setKnobDimension<double>(*real, time, row * 4 + column, components[column * 4 + row]);
                    }
                }

                return true;
            }
            const int count = std::min(dimensions, (int)components.size());
            for (int i = 0; i < count; ++i) {
                setKnobDimension<double>(*real, time, i, components[i]);
            }

            return true;
        }

        return false;
    }

    // Sets knob from input's value and time samples; false when the knob cannot hold them.
    bool
    loadKnob(const KnobIPtr& knob,
             const NetworkAttribute* attribute,
             const Input& input)
    {
        bool loaded = true;
        if (!input.value.IsEmpty()) {
            loaded = setKnobFromValue(knob, attribute, input.value, std::nullopt);
        }
        if (input.samples.empty()) {
            return loaded;
        }
        if (!knob->isAnimationEnabled()) {
            return setKnobFromValue(knob, attribute, input.samples.front().value, std::nullopt) && loaded && (input.samples.size() == 1);
        }
        for (const MaterialReader::TimeSample& sample : input.samples) {
            loaded = setKnobFromValue(knob, attribute, sample.value, sample.time) && loaded;
        }

        return loaded;
    }

    BaselineEntry
    entryOf(const Input& input)
    {
        BaselineEntry entry;
        entry.typeName = input.typeName.GetAsToken().GetString();
        entry.hasValue = !input.value.IsEmpty();
        if (entry.hasValue) {
            entry.value = encodeValue(input.value);
        }
        for (const MaterialReader::TimeSample& sample : input.samples) {
            entry.samples.emplace_back(sample.time, encodeValue(sample.value));
        }
        entry.colorSpace = input.colorSpace.GetString();

        return entry;
    }

    NodePtr
    createLoadedNode(const AppInstancePtr& app,
                     const std::string& pluginId,
                     const NodeCollectionPtr& collection,
                     const std::string& name)
    {
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
        // A set position skips placing the node from the interface's state; the layout places it.
        args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, 0., 0);
        args.setProperty<double>(kCreateNodeArgsPropNodeInitialPosition, 0., 1);
        if (!name.empty()) {
            // A Python keyword fails the node's creation outright, and USD names such as a
            // NodeGraph's "in" input are commonly keywords. Port and Parameter names are set
            // from the USD name, not the script name, so the suffix is not authored back.
            args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, NATRON_PYTHON_NAMESPACE::isKeyword(name) ? (name + "_") : name);
        }

        return app->createNode(args);
    }

    template <typename T>
    T*
    effectOf(const NodePtr& node)
    {
        return node ? dynamic_cast<T*>(node->getEffectInstance().get()) : nullptr;
    }

    KnobStringPtr
    attributeStringKnob(const NodePtr& node,
                        const char* attribute)
    {
        const NetworkNode* network = effectOf<NetworkNode>(node);

        return network ? std::dynamic_pointer_cast<KnobString>(network->getAttributeKnob(attribute)) : KnobStringPtr();
    }

    // The index in shaderGroupPortTypes() of each MaterialX type.
    std::unordered_map<std::string, int>
    groupPortTypeIndices()
    {
        std::unordered_map<std::string, int> ret;
        const std::vector<ShaderGroupPortType>& types = shaderGroupPortTypes();
        for (std::size_t i = 0; i < types.size(); ++i) {
            if (std::find(types[i].targets.begin(), types[i].targets.end(), std::string("mtlx")) != types[i].targets.end()) {
                ret.emplace(types[i].type, (int)i);
            }
        }

        return ret;
    }

    enum class TargetKind {
        None,
        // An input of a shader.
        ShaderInput,
        // An output of a nodegraph, seen from inside it: its Group Output.
        GraphOutput,
        // An input of a nodegraph, seen from outside it: the Group's port.
        GraphInput,
        // An output of the material: a terminal.
        MaterialOutput,
    };

    enum class SourceKind {
        None,
        ShaderOutput,
        // An output of a nodegraph, seen from outside it: the Group's output.
        GraphOutput,
        // An input of a nodegraph, seen from inside it: its Group Input.
        GraphInput,
        // An input of the material: a Parameter.
        MaterialInput,
    };

    struct Wire {
        SdfPath target;
        SdfPath source;
        TargetKind targetKind = TargetKind::None;
        SdfPath targetPrim;
        std::string targetName;
        SourceKind sourceKind = SourceKind::None;
        SdfPath sourcePrim;
        std::string sourceName;
        // The nodegraph whose Group holds both ends; empty for the builder's graph.
        SdfPath scope;
    };

    struct Scope {
        SdfPath parent;
        const NodeGraph* graph = nullptr;
        NodeCollectionPtr collection;
        NodePtr groupNode;
        std::map<std::string, NodePtr> groupInputs;
        std::map<std::string, NodePtr> groupOutputs;
        std::map<std::string, NodePtr> parameters;
        // The nodes the load made here, in creation order.
        std::vector<NodePtr> nodes;
    };

    struct LoadedShader {
        const Shader* shader = nullptr;
        NodePtr node;
        MtlxShaderNode* mtlx = nullptr;
        ShaderPlaceholder* placeholder = nullptr;
        int variant = -1;
        // The plug-in of the variant, empty for a placeholder, and its nodedef's node.
        std::string pluginId;
        std::string nodeString;
        // Another shader of the same scope would get the same base name.
        bool sharedBase = false;
        // The inputs a wire lands on, in wire order.
        std::vector<std::string> connected;
        // The source property of each connected input.
        std::map<std::string, std::string> sources;
    };

    typedef std::unordered_map<SdfPath, std::size_t, SdfPath::Hash> PathIndex;

    class Loader {
    public:
        Loader(const MaterialDescription& description,
               const NodePtr& builder,
               const MtlxLibrary& library,
               LoadResult* result)
            : _description(description)
            , _builder(builder)
            , _library(library)
            , _result(result)
        {
        }

        void run();

    private:
        void warn(const QString& message)
        {
            _result->warnings.push_back(message.toStdString());
        }

        void collectGraphs(const NodeGraph& graph,
                           const SdfPath& parent);

        const Shader* shaderAt(const SdfPath& path) const
        {
            const PathIndex::const_iterator found = _shaderIndex.find(path);

            return (found == _shaderIndex.end()) ? nullptr : &_description.shaders[found->second];
        }

        bool isGraph(const SdfPath& path) const
        {
            return !path.IsEmpty() && (_scopes.find(path) != _scopes.end());
        }

        SdfPath scopeOfShader(const Shader& shader) const
        {
            return isGraph(shader.graph) ? shader.graph : SdfPath();
        }

        SdfPath parentOf(const SdfPath& graph) const
        {
            const std::map<SdfPath, Scope>::const_iterator found = _scopes.find(graph);

            return (found == _scopes.end()) ? SdfPath() : found->second.parent;
        }

        // The material input a nodegraph input reads, through the nodegraph inputs it reads; empty when none.
        std::string materialInputBehind(const SdfPath& graphInput) const;

        bool resolveTarget(Wire* wire) const;
        bool resolveSource(const SdfPath& source,
                           const SdfPath& scope,
                           Wire* wire) const;

        std::string materialInputPath(const std::string& name) const
        {
            return _description.material.AppendProperty(TfToken("inputs:" + name)).GetString();
        }

        void createNodes();
        void resolveShader(LoadedShader* loaded);
        void createShader(LoadedShader* loaded);
        void addNode(const SdfPath& scope,
                     const NodePtr& node);

        void loadShaderValues(LoadedShader* loaded);
        void shapePlaceholders();
        void loadGroupConnectors();
        void loadParameters();

        NodePtr targetNode(const Wire& wire,
                           std::string* port) const;
        NodePtr sourceNode(const Wire& wire,
                           std::string* output) const;
        std::string sourceType(const Wire& wire) const;
        std::string targetType(const Wire& wire) const;

        bool connect(const NodePtr& upstream,
                     const std::string& output,
                     const NodePtr& downstream,
                     const std::string& port,
                     std::string* reason);
        std::vector<std::size_t> wiringOrder() const;
        void wire();
        void wireTerminals();
        void layout();
        void layoutScope(const SdfPath& path,
                         const Scope& scope);
        void fillBaseline();

        const MaterialDescription& _description;
        const NodePtr _builder;
        const MtlxLibrary& _library;
        LoadResult* _result;

        AppInstancePtr _app;
        NodePtr _output;
        PathIndex _shaderIndex;
        std::map<SdfPath, Scope> _scopes;
        // Parents before children.
        std::vector<SdfPath> _graphOrder;
        std::vector<LoadedShader> _shaders;
        // By scope and name base, how many shaders would take that base.
        std::map<std::pair<SdfPath, std::string>, int> _baseCounts;
        std::vector<Wire> _wires;
        // Nodegraph inputs that read a material input: their readers read a Parameter in their place.
        std::unordered_set<SdfPath, SdfPath::Hash> _redirectedGraphInputs;
        std::unordered_map<SdfPath, SdfPath, SdfPath::Hash> _graphInputSources;
        std::unordered_map<const Node*, std::vector<std::string>> _portsCache;
        std::vector<std::unique_ptr<NodeCollection::NamingBatch>> _namingBatches;
        // One per Group, in creation order: each node added and connector set would otherwise
        // rebuild the Group's ports, which visits all its nodes.
        std::vector<std::unique_ptr<NetworkGroup::PortBatch>> _portBatches;
        std::unordered_map<std::string, int> _groupPortTypes;
    };

    void
    Loader::collectGraphs(const NodeGraph& graph,
                          const SdfPath& parent)
    {
        Scope& scope = _scopes[graph.path];
        scope.parent = parent;
        scope.graph = &graph;
        _graphOrder.push_back(graph.path);
        for (const NodeGraph& nested : graph.graphs) {
            collectGraphs(nested, graph.path);
        }
    }

    std::string
    Loader::materialInputBehind(const SdfPath& graphInput) const
    {
        SdfPath at = graphInput;
        // A cycle of nodegraph inputs reads nothing; each hop leaves a nodegraph, so the count bounds it.
        for (std::size_t hops = 0; hops <= _scopes.size(); ++hops) {
            const std::unordered_map<SdfPath, SdfPath, SdfPath::Hash>::const_iterator found = _graphInputSources.find(at);
            if (found == _graphInputSources.end()) {
                return std::string();
            }
            const SdfPath& source = found->second;
            const std::string name = source.GetName();
            if ((source.GetPrimPath() == _description.material) && TfStringStartsWith(name, "inputs:")) {
                return name.substr(7);
            }
            if (!isGraph(source.GetPrimPath()) || !TfStringStartsWith(name, "inputs:")) {
                return std::string();
            }
            at = source;
        }

        return std::string();
    }

    bool
    Loader::resolveTarget(Wire* wire) const
    {
        const SdfPath prim = wire->target.GetPrimPath();
        const std::string name = wire->target.GetName();
        const bool input = TfStringStartsWith(name, "inputs:");
        const bool output = TfStringStartsWith(name, "outputs:");
        wire->targetPrim = prim;
        if (const Shader* shader = shaderAt(prim)) {
            if (!input) {
                return false;
            }
            wire->targetKind = TargetKind::ShaderInput;
            wire->targetName = name.substr(7);
            wire->scope = scopeOfShader(*shader);

            return true;
        }
        if (isGraph(prim)) {
            if (output) {
                wire->targetKind = TargetKind::GraphOutput;
                wire->targetName = name.substr(8);
                wire->scope = prim;

                return true;
            }
            if (input) {
                wire->targetKind = TargetKind::GraphInput;
                wire->targetName = name.substr(7);
                wire->scope = parentOf(prim);

                return true;
            }

            return false;
        }
        if ((prim == _description.material) && output) {
            wire->targetKind = TargetKind::MaterialOutput;
            wire->targetName = name.substr(8);
            wire->scope = SdfPath();

            return true;
        }

        return false;
    }

    bool
    Loader::resolveSource(const SdfPath& source,
                          const SdfPath& scope,
                          Wire* wire) const
    {
        const SdfPath prim = source.GetPrimPath();
        const std::string name = source.GetName();
        const bool input = TfStringStartsWith(name, "inputs:");
        const bool output = TfStringStartsWith(name, "outputs:");
        wire->sourcePrim = prim;
        if (const Shader* shader = shaderAt(prim)) {
            if (!output || (scopeOfShader(*shader) != scope)) {
                return false;
            }
            wire->sourceKind = SourceKind::ShaderOutput;
            wire->sourceName = name.substr(8);

            return true;
        }
        if (isGraph(prim)) {
            if (output && (parentOf(prim) == scope)) {
                wire->sourceKind = SourceKind::GraphOutput;
                wire->sourceName = name.substr(8);

                return true;
            }
            if (input && (prim == scope)) {
                const std::string parameter = materialInputBehind(source);
                if (!parameter.empty()) {
                    wire->sourceKind = SourceKind::MaterialInput;
                    wire->sourceName = parameter;

                    return true;
                }
                wire->sourceKind = SourceKind::GraphInput;
                wire->sourceName = name.substr(7);

                return true;
            }

            return false;
        }
        if ((prim == _description.material) && input) {
            wire->sourceKind = SourceKind::MaterialInput;
            wire->sourceName = name.substr(7);

            return true;
        }

        return false;
    }

    void
    Loader::addNode(const SdfPath& scope,
                    const NodePtr& node)
    {
        _scopes[scope].nodes.push_back(node);
        _result->created.push_back(node);
    }

    std::string
    loadedBase(const LoadedShader& loaded)
    {
        return loaded.pluginId.empty() ? loaded.shader->id.GetString() : loaded.pluginId;
    }

    void
    Loader::resolveShader(LoadedShader* loaded)
    {
        const Shader& shader = *loaded->shader;
        if (shader.hasNodeDef && !shader.id.IsEmpty()) {
            const std::string wanted = shader.currentNodeDef.empty() ? shader.id.GetString() : shader.currentNodeDef;
            const MaterialX::NodeDefPtr nodeDef = _library.nodeDef(wanted);
            const std::vector<MtlxNodeVariant>* variants = nodeDef ? findMtlxNodeVariants(mtlxPluginId(nodeDef->getNamespace(), nodeDef->getNodeString())) : nullptr;
            if (variants) {
                const std::string qualified = nodeDef->getQualifiedName(nodeDef->getName());
                for (std::size_t i = 0; i < variants->size(); ++i) {
                    const std::string& id = (*variants)[i].layout.getShaderId();
                    if ((id == wanted) || (id == qualified)) {
                        loaded->variant = (int)i;
                        loaded->pluginId = (*variants)[i].layout.pluginId;
                        loaded->nodeString = nodeDef->getNodeString();
                        break;
                    }
                }
            }
            if (loaded->variant < 0) {
                warn(tr("%1: no node makes %2; it is loaded as a placeholder.").arg(qText(shader.path.GetString())).arg(qText(wanted)));
            }
        }
        if (loaded->pluginId.empty()) {
            loaded->nodeString = shader.id.GetString();
        }
    }

    void
    Loader::createShader(LoadedShader* loaded)
    {
        const Shader& shader = *loaded->shader;
        const SdfPath scopePath = scopeOfShader(shader);
        const NodeCollectionPtr collection = _scopes[scopePath].collection;
        const std::string primName = shader.path.GetName();
        if (!loaded->pluginId.empty()) {
            loaded->node = createLoadedNode(_app, loaded->pluginId, collection, loadedShaderName(loaded->pluginId, loaded->nodeString, primName, loaded->sharedBase));
            loaded->mtlx = effectOf<MtlxShaderNode>(loaded->node);
            if (loaded->node && !loaded->mtlx) {
                loaded->node->destroyNode(true, false);
                loaded->node.reset();
            }
        }
        if (!loaded->node) {
            if (!loaded->pluginId.empty()) {
                --_baseCounts[std::make_pair(scopePath, loadedShaderBase(loaded->pluginId))];
                loaded->sharedBase = ++_baseCounts[std::make_pair(scopePath, loadedShaderBase(shader.id.GetString()))] > 1;
                loaded->pluginId.clear();
            }
            loaded->variant = -1;
            loaded->node = createLoadedNode(_app, PLUGINID_NATRON_SHADERPLACEHOLDER, collection, loadedShaderName(shader.id.GetString(), shader.id.GetString(), primName, loaded->sharedBase));
            loaded->placeholder = effectOf<ShaderPlaceholder>(loaded->node);
        }
        if (!loaded->node) {
            warn(tr("%1 could not be created.").arg(qText(shader.path.GetString())));

            return;
        }
        addNode(scopePath, loaded->node);
        _result->nodes[shader.path.GetString()] = loaded->node;
        if (loaded->mtlx) {
            // The Type goes first: it makes the knobs and ports the values and wires land on.
            loaded->mtlx->setLoadedType(loaded->variant, shader.id.GetString());
            loaded->mtlx->setSourcePrim(shader.path.GetString());
        }
    }

    void
    Loader::createNodes()
    {
        for (const SdfPath& path : _graphOrder) {
            Scope& scope = _scopes[path];
            const NodeCollectionPtr parent = _scopes[scope.parent].collection;
            if (!parent) {
                continue;
            }
            scope.groupNode = createLoadedNode(_app, PLUGINID_NATRON_SHADERGROUP, parent, path.GetName());
            scope.collection = scope.groupNode ? std::dynamic_pointer_cast<NodeCollection>(scope.groupNode->getEffectInstance()) : NodeCollectionPtr();
            if (!scope.collection) {
                warn(tr("The Group of %1 could not be created.").arg(qText(path.GetString())));
                continue;
            }
            _namingBatches.push_back(std::make_unique<NodeCollection::NamingBatch>(scope.collection));
            _portBatches.push_back(std::make_unique<NetworkGroup::PortBatch>(scope.groupNode));
            if (ShaderGroup* group = effectOf<ShaderGroup>(scope.groupNode)) {
                group->setSourcePrim(path.GetString());
            }
            addNode(scope.parent, scope.groupNode);
            _result->nodes[path.GetString()] = scope.groupNode;
        }

        _shaders.reserve(_description.shaders.size());
        for (const Shader& shader : _description.shaders) {
            LoadedShader loaded;
            loaded.shader = &shader;
            _shaders.push_back(loaded);
            if (_scopes[scopeOfShader(shader)].collection) {
                resolveShader(&_shaders.back());
                ++_baseCounts[std::make_pair(scopeOfShader(shader), loadedShaderBase(loadedBase(_shaders.back())))];
            }
        }
        for (LoadedShader& loaded : _shaders) {
            if (!_scopes[scopeOfShader(*loaded.shader)].collection) {
                continue;
            }
            loaded.sharedBase = _baseCounts[std::make_pair(scopeOfShader(*loaded.shader), loadedShaderBase(loadedBase(loaded)))] > 1;
            createShader(&loaded);
        }

        for (const SdfPath& path : _graphOrder) {
            Scope& scope = _scopes[path];
            if (!scope.collection) {
                continue;
            }
            for (const Input& input : scope.graph->inputs) {
                const SdfPath property = path.AppendProperty(TfToken("inputs:" + input.name.GetString()));
                if (_redirectedGraphInputs.count(property)) {
                    continue;
                }
                const NodePtr node = createLoadedNode(_app, PLUGINID_NATRON_SHADERGROUPINPUT, scope.collection, input.name.GetString());
                if (ShaderGroupConnectorNode* connector = effectOf<ShaderGroupConnectorNode>(node)) {
                    connector->setSourceProperty(property.GetString());
                }
                if (node) {
                    scope.groupInputs[input.name.GetString()] = node;
                    addNode(path, node);
                }
            }
            for (const Output& output : scope.graph->outputs) {
                const NodePtr node = createLoadedNode(_app, PLUGINID_NATRON_SHADERGROUPOUTPUT, scope.collection, output.name.GetString());
                if (ShaderGroupConnectorNode* connector = effectOf<ShaderGroupConnectorNode>(node)) {
                    connector->setSourceProperty(path.AppendProperty(TfToken("outputs:" + output.name.GetString())).GetString());
                }
                if (node) {
                    scope.groupOutputs[output.name.GetString()] = node;
                    addNode(path, node);
                }
            }
            // A loaded Group skips populateNewGraph(), which gives a Group made by hand its Viewer.
            if (ShaderGroup* group = effectOf<ShaderGroup>(scope.groupNode)) {
                const std::map<std::string, NodePtr>::const_iterator first = scope.graph->outputs.empty() ? scope.groupOutputs.end() : scope.groupOutputs.find(scope.graph->outputs.front().name.GetString());
                ignore_result(group->createGraphViewer((first == scope.groupOutputs.end()) ? NodePtr() : first->second));
            }
        }

        std::unordered_set<std::string> readParameters;
        for (const Wire& wire : _wires) {
            if (wire.sourceKind != SourceKind::MaterialInput) {
                continue;
            }
            Scope& scope = _scopes[wire.scope];
            if (!scope.collection || scope.parameters.count(wire.sourceName)) {
                continue;
            }
            const NodePtr node = createLoadedNode(_app, PLUGINID_NATRON_SHADERPARAMETER, scope.collection, wire.sourceName);
            if (ShaderParameter* parameter = effectOf<ShaderParameter>(node)) {
                parameter->setSourceProperty(materialInputPath(wire.sourceName));
            }
            if (node) {
                scope.parameters[wire.sourceName] = node;
                readParameters.insert(wire.sourceName);
                addNode(wire.scope, node);
            }
        }
        // An interface input nothing reads still belongs to the material.
        Scope& top = _scopes[SdfPath()];
        for (const Input& input : _description.interfaceInputs) {
            const std::string name = input.name.GetString();
            if (readParameters.count(name) || top.parameters.count(name)) {
                continue;
            }
            const NodePtr node = createLoadedNode(_app, PLUGINID_NATRON_SHADERPARAMETER, top.collection, name);
            if (ShaderParameter* parameter = effectOf<ShaderParameter>(node)) {
                parameter->setSourceProperty(materialInputPath(name));
            }
            if (node) {
                top.parameters[name] = node;
                addNode(SdfPath(), node);
            }
        }
    }

    void
    Loader::loadShaderValues(LoadedShader* loaded)
    {
        MtlxShaderNode* mtlx = loaded->mtlx;
        const Shader& shader = *loaded->shader;
        if (!mtlx) {
            return;
        }
        std::map<std::string, std::string>& sources = loaded->sources;
        std::unordered_map<std::string, const Input*> inputsByName;
        for (const Input& input : shader.inputs) {
            inputsByName.emplace(input.name.GetString(), &input);
        }

        std::vector<std::string> ports = mtlx->getPorts();
        std::unordered_set<std::string> shown(ports.begin(), ports.end());
        std::vector<MtlxShaderNode::KeptInput> kept;
        std::unordered_set<std::string> keptNames;
        QStringList missing;
        QStringList unloaded;
        std::map<std::string, std::string> colorSpaces;
        const auto keep = [&](const std::string& name, const std::string& typeName, const std::string& value, const std::string& source) {
            if (!keptNames.insert(name).second) {
                return;
            }
            MtlxShaderNode::KeptInput input;
            input.name = name;
            input.typeName = typeName;
            input.value = value;
            input.source = source;
            kept.push_back(input);
            missing.push_back(qText(name));
        };

        for (const std::string& name : loaded->connected) {
            const NetworkAttribute* attribute = mtlx->findAttribute(name);
            if (!attribute || !attribute->linkable || attribute->image) {
                const std::unordered_map<std::string, const Input*>::const_iterator found = inputsByName.find(name);
                const Input* input = (found == inputsByName.end()) ? nullptr : found->second;
                keep(name, input ? input->typeName.GetAsToken().GetString() : std::string(), (input && !input->value.IsEmpty()) ? encodeValue(input->value) : std::string(), sources[name]);
                continue;
            }
            if (shown.insert(name).second) {
                ports.push_back(name);
            }
        }
        if (ports.size() != shown.size() || ports != mtlx->getPorts()) {
            mtlx->setPorts(ports);
        }

        mtlx->beginChanges();
        for (const Input& input : shader.inputs) {
            const std::string name = input.name.GetString();
            if (!input.colorSpace.IsEmpty()) {
                colorSpaces[name] = input.colorSpace.GetString();
            }
            if (input.value.IsEmpty() && input.samples.empty()) {
                continue;
            }
            const NetworkAttribute* attribute = mtlx->findAttribute(name);
            const KnobIPtr knob = attribute ? mtlx->getAttributeKnob(name) : KnobIPtr();
            if (!knob) {
                keep(name, input.typeName.GetAsToken().GetString(), input.value.IsEmpty() ? std::string() : encodeValue(input.value), sources[name]);
                continue;
            }
            if (!loadKnob(knob, attribute, input)) {
                unloaded.push_back(qText(name));
            }
        }
        (void)mtlx->endChanges();

        if (!colorSpaces.empty()) {
            mtlx->setInputColorSpaces(colorSpaces);
        }
        if (!kept.empty()) {
            mtlx->setKeptInputs(kept);
            warn(tr("%1: the node has no input %2; kept as loaded.").arg(qText(shader.path.GetString())).arg(missing.join(QString::fromUtf8(", "))));
        }
        if (!unloaded.empty()) {
            warn(tr("%1: the value of %2 could not be loaded into the node.").arg(qText(shader.path.GetString())).arg(unloaded.join(QString::fromUtf8(", "))));
        }
    }

    std::string
    Loader::targetType(const Wire& wire) const
    {
        switch (wire.targetKind) {
        case TargetKind::ShaderInput: {
            const PathIndex::const_iterator found = _shaderIndex.find(wire.targetPrim);
            const MtlxShaderNode* mtlx = (found == _shaderIndex.end()) ? nullptr : _shaders[found->second].mtlx;
            const NetworkAttribute* attribute = mtlx ? mtlx->findAttribute(wire.targetName) : nullptr;

            return attribute ? attribute->port.type : std::string();
        }
        case TargetKind::GraphOutput: {
            const std::map<SdfPath, Scope>::const_iterator scope = _scopes.find(wire.targetPrim);
            if (scope == _scopes.end() || !scope->second.graph) {
                return std::string();
            }
            for (const Output& output : scope->second.graph->outputs) {
                if (output.name.GetString() == wire.targetName) {
                    return mtlxTypeOf(output.typeName);
                }
            }

            return std::string();
        }
        case TargetKind::GraphInput: {
            const std::map<SdfPath, Scope>::const_iterator scope = _scopes.find(wire.targetPrim);
            if (scope == _scopes.end() || !scope->second.graph) {
                return std::string();
            }
            for (const Input& input : scope->second.graph->inputs) {
                if (input.name.GetString() == wire.targetName) {
                    return mtlxTypeOf(input.typeName);
                }
            }

            return std::string();
        }
        case TargetKind::MaterialOutput:
        case TargetKind::None:
            break;
        }

        return std::string();
    }

    void
    Loader::shapePlaceholders()
    {
        std::unordered_map<std::string, std::string> consumerTypes;
        for (const Wire& wire : _wires) {
            if (wire.sourceKind == SourceKind::ShaderOutput) {
                const std::string type = targetType(wire);
                if (!type.empty()) {
                    consumerTypes.emplace(wire.source.GetString(), type);
                }
            }
        }
        for (const Terminal& terminal : _description.terminals) {
            consumerTypes.emplace(terminal.source.GetString(), std::string(terminalOutputName(terminal.terminal)) + "shader");
        }
        for (LoadedShader& loaded : _shaders) {
            if (!loaded.placeholder) {
                continue;
            }
            const Shader& shader = *loaded.shader;
            std::vector<OutputPortDescriptor> outputs;
            for (const Output& output : shader.outputs) {
                OutputPortDescriptor port;
                port.name = output.name.GetString();
                port.type = mtlxTypeOf(output.typeName);
                if (port.type.empty()) {
                    const std::unordered_map<std::string, std::string>::const_iterator consumer = consumerTypes.find(shader.path.AppendProperty(TfToken("outputs:" + port.name)).GetString());
                    port.type = (consumer == consumerTypes.end()) ? output.typeName.GetAsToken().GetString() : consumer->second;
                }
                outputs.push_back(port);
            }
            loaded.placeholder->setPlaceholderShape(shader.path.GetString(), shader.id.GetString(), outputs);
            if (!shader.inputs.empty()) {
                QStringList names;
                for (const Input& input : shader.inputs) {
                    names.push_back(qText(input.name.GetString()));
                }
                warn(tr("%1 is a placeholder, which keeps its prim as it is: %2 are not shown.").arg(qText(shader.path.GetString())).arg(names.join(QString::fromUtf8(", "))));
            }
        }
    }

    std::string
    Loader::sourceType(const Wire& wire) const
    {
        std::string output;
        const NodePtr node = sourceNode(wire, &output);
        const NetworkPorts* ports = node ? networkPortsOf(node) : nullptr;
        if (!ports) {
            return std::string();
        }
        if (output.empty()) {
            const std::vector<OutputPortDescriptor>& outputs = ports->getOutputPorts();

            return outputs.empty() ? std::string() : outputs.front().type;
        }
        const OutputPortDescriptor* found = ports->findOutput(output);

        return found ? found->type : std::string();
    }

    void
    Loader::loadGroupConnectors()
    {
        _groupPortTypes = groupPortTypeIndices();
        const auto typeIndex = [this](const std::string& type) {
            const std::unordered_map<std::string, int>::const_iterator found = _groupPortTypes.find(type);

            return (found == _groupPortTypes.end()) ? -1 : found->second;
        };

        std::unordered_map<std::string, std::string> inputTypes;
        std::unordered_map<std::string, const Wire*> outputWires;
        for (const Wire& wire : _wires) {
            if (wire.sourceKind == SourceKind::GraphInput) {
                const std::string type = targetType(wire);
                if (!type.empty()) {
                    inputTypes.emplace(wire.source.GetString(), type);
                }
            }
            if (wire.targetKind == TargetKind::GraphOutput) {
                outputWires.emplace(wire.target.GetString(), &wire);
            }
        }

        for (const SdfPath& path : _graphOrder) {
            Scope& scope = _scopes[path];
            for (const Input& input : scope.graph->inputs) {
                const std::string name = input.name.GetString();
                const std::map<std::string, NodePtr>::const_iterator found = scope.groupInputs.find(name);
                ShaderGroupInputNode* connector = (found == scope.groupInputs.end()) ? nullptr : effectOf<ShaderGroupInputNode>(found->second);
                if (!connector) {
                    continue;
                }
                if (const KnobStringPtr portName = attributeStringKnob(found->second, kShaderGroupParamPortName)) {
                    portName->setValue(name);
                }
                const std::unordered_map<std::string, std::string>::const_iterator read = inputTypes.find(path.AppendProperty(TfToken("inputs:" + name)).GetString());
                const std::string type = (read == inputTypes.end()) ? mtlxTypeOf(input.typeName) : read->second;
                const int index = typeIndex(type);
                if (index < 0) {
                    warn(tr("%1.inputs:%2: no Group port has type %3.").arg(qText(path.GetString())).arg(qText(name)).arg(qText(type)));
                    continue;
                }
                connector->applyTypeState(index, true);
                const KnobIPtr value = connector->getValueKnob();
                if (value && (!input.value.IsEmpty() || !input.samples.empty()) && !loadKnob(value, nullptr, input)) {
                    warn(tr("%1.inputs:%2: the value could not be loaded.").arg(qText(path.GetString())).arg(qText(name)));
                }
            }
        }

        // Inner Groups first: a Group Output reading a nested Group takes that Group's output type.
        for (std::vector<SdfPath>::const_reverse_iterator it = _graphOrder.rbegin(); it != _graphOrder.rend(); ++it) {
            Scope& scope = _scopes[*it];
            for (const Output& output : scope.graph->outputs) {
                const std::string name = output.name.GetString();
                const std::map<std::string, NodePtr>::const_iterator found = scope.groupOutputs.find(name);
                ShaderGroupOutputNode* connector = (found == scope.groupOutputs.end()) ? nullptr : effectOf<ShaderGroupOutputNode>(found->second);
                if (!connector) {
                    continue;
                }
                if (const KnobStringPtr portName = attributeStringKnob(found->second, kShaderGroupParamPortName)) {
                    portName->setValue(name);
                }
                const std::unordered_map<std::string, const Wire*>::const_iterator wire = outputWires.find(it->AppendProperty(TfToken("outputs:" + name)).GetString());
                std::string type = (wire == outputWires.end()) ? std::string() : sourceType(*wire->second);
                if (type.empty()) {
                    type = mtlxTypeOf(output.typeName);
                }
                const int index = typeIndex(type);
                if (index < 0) {
                    warn(tr("%1.outputs:%2: no Group port has type %3.").arg(qText(it->GetString())).arg(qText(name)).arg(qText(type)));
                    continue;
                }
                connector->applyTypeState(index, true);
            }
            // The enclosing Group's Outputs, next, read this Group's outputs.
            if (NetworkGroup* group = effectOf<NetworkGroup>(scope.groupNode)) {
                group->flushPortBatch();
            }
        }
    }

    void
    Loader::loadParameters()
    {
        std::unordered_map<std::string, const Input*> inputs;
        for (const Input& input : _description.interfaceInputs) {
            inputs.emplace(input.name.GetString(), &input);
        }
        for (std::map<SdfPath, Scope>::iterator it = _scopes.begin(); it != _scopes.end(); ++it) {
            for (const std::pair<const std::string, NodePtr>& entry : it->second.parameters) {
                ShaderParameter* parameter = effectOf<ShaderParameter>(entry.second);
                if (!parameter) {
                    continue;
                }
                const std::unordered_map<std::string, const Input*>::const_iterator found = inputs.find(entry.first);
                const Input* input = (found == inputs.end()) ? nullptr : found->second;
                const std::optional<ShaderParameterType> type = input ? parameterTypeOf(input->typeName) : std::nullopt;
                if (input && !type) {
                    warn(tr("%1.inputs:%2: no Parameter type holds %3.").arg(qText(_description.material.GetString())).arg(qText(entry.first)).arg(qText(input->typeName.GetAsToken().GetString())));
                }
                if (const KnobChoicePtr typeKnob = std::dynamic_pointer_cast<KnobChoice>(parameter->getAttributeKnob(kShaderParameterParamType))) {
                    (void)typeKnob->setValue((int)type.value_or(ShaderParameterType::Float));
                }
                if (const KnobStringPtr name = std::dynamic_pointer_cast<KnobString>(parameter->getAttributeKnob(kShaderParameterParamName))) {
                    name->setValue(entry.first);
                }
                const KnobIPtr value = parameter->getValueKnob();
                if (input && type && value && (!input->value.IsEmpty() || !input->samples.empty()) && !loadKnob(value, nullptr, *input)) {
                    warn(tr("%1.inputs:%2: the value could not be loaded.").arg(qText(_description.material.GetString())).arg(qText(entry.first)));
                }
            }
        }
    }

    NodePtr
    Loader::targetNode(const Wire& wire,
                       std::string* port) const
    {
        switch (wire.targetKind) {
        case TargetKind::ShaderInput: {
            const PathIndex::const_iterator found = _shaderIndex.find(wire.targetPrim);
            *port = wire.targetName;

            return (found == _shaderIndex.end()) ? NodePtr() : _shaders[found->second].node;
        }
        case TargetKind::GraphOutput: {
            const std::map<SdfPath, Scope>::const_iterator scope = _scopes.find(wire.targetPrim);
            const std::map<std::string, NodePtr>::const_iterator found = (scope == _scopes.end()) ? std::map<std::string, NodePtr>::const_iterator() : scope->second.groupOutputs.find(wire.targetName);
            *port = kShaderGroupValuePort;

            return ((scope == _scopes.end()) || (found == scope->second.groupOutputs.end())) ? NodePtr() : found->second;
        }
        case TargetKind::GraphInput: {
            const std::map<SdfPath, Scope>::const_iterator scope = _scopes.find(wire.targetPrim);
            *port = wire.targetName;

            return (scope == _scopes.end()) ? NodePtr() : scope->second.groupNode;
        }
        case TargetKind::MaterialOutput:
        case TargetKind::None:
            break;
        }

        return NodePtr();
    }

    NodePtr
    Loader::sourceNode(const Wire& wire,
                       std::string* output) const
    {
        output->clear();
        switch (wire.sourceKind) {
        case SourceKind::ShaderOutput: {
            const PathIndex::const_iterator found = _shaderIndex.find(wire.sourcePrim);
            const NodePtr node = (found == _shaderIndex.end()) ? NodePtr() : _shaders[found->second].node;
            const NetworkPorts* ports = node ? networkPortsOf(node) : nullptr;
            *output = wire.sourceName;
            // Some exporters name a single-output shader's output after its type (outputs:surface
            // where the nodedef says out); a reader of the prim reads that one output either way.
            if (ports && !ports->findOutput(*output) && (ports->getOutputPorts().size() == 1)) {
                output->clear();
            }

            return node;
        }
        case SourceKind::GraphOutput: {
            const std::map<SdfPath, Scope>::const_iterator scope = _scopes.find(wire.sourcePrim);
            *output = wire.sourceName;

            return (scope == _scopes.end()) ? NodePtr() : scope->second.groupNode;
        }
        case SourceKind::GraphInput: {
            const std::map<SdfPath, Scope>::const_iterator scope = _scopes.find(wire.sourcePrim);
            if (scope == _scopes.end()) {
                return NodePtr();
            }
            const std::map<std::string, NodePtr>::const_iterator found = scope->second.groupInputs.find(wire.sourceName);
            *output = kShaderGroupValuePort;

            return (found == scope->second.groupInputs.end()) ? NodePtr() : found->second;
        }
        case SourceKind::MaterialInput: {
            const std::map<SdfPath, Scope>::const_iterator scope = _scopes.find(wire.scope);
            if (scope == _scopes.end()) {
                return NodePtr();
            }
            const std::map<std::string, NodePtr>::const_iterator found = scope->second.parameters.find(wire.sourceName);

            return (found == scope->second.parameters.end()) ? NodePtr() : found->second;
        }
        case SourceKind::None:
            break;
        }

        return NodePtr();
    }

    bool
    Loader::connect(const NodePtr& upstream,
                    const std::string& output,
                    const NodePtr& downstream,
                    const std::string& port,
                    std::string* reason)
    {
        NetworkPorts* ports = networkPortsOf(downstream);
        if (!upstream || !ports) {
            *reason = tr("a node is missing").toStdString();

            return false;
        }
        std::unordered_map<const Node*, std::vector<std::string>>::iterator cached = _portsCache.find(downstream.get());
        if (cached == _portsCache.end()) {
            cached = _portsCache.emplace(downstream.get(), ports->getPorts()).first;
        }
        const std::vector<std::string>& labels = cached->second;
        const std::vector<std::string>::const_iterator found = std::find(labels.begin(), labels.end(), port);
        if (found == labels.end()) {
            *reason = tr("%1 has no port %2").arg(qText(downstream->getScriptName_mt_safe())).arg(qText(port)).toStdString();

            return false;
        }

        return ports->connectPort((int)(found - labels.begin()), upstream, output, reason);
    }

    /**
     * @brief The indices of _wires, sources first. Each connection walks everything below the node
     * it lands on, to abort the renders reading it, so wiring in the reader's order (from the
     * terminals up) would walk the whole chain below at every wire. A Group is split into the
     * side its inputs land on, before its Group Inputs, and the side read from, after its Group
     * Outputs, as a walk goes through both.
     **/
    std::vector<std::size_t>
    Loader::wiringOrder() const
    {
        std::vector<std::vector<int>> edges;
        std::unordered_map<const Node*, int> vertices;
        std::unordered_map<const Node*, std::pair<int, int>> groupSides;
        const auto newVertex = [&edges]() {
            edges.emplace_back();

            return (int)edges.size() - 1;
        };
        const auto vertexOf = [&](const NodePtr& node) {
            const std::pair<std::unordered_map<const Node*, int>::iterator, bool> added = vertices.emplace(node.get(), 0);
            if (added.second) {
                added.first->second = newVertex();
            }

            return added.first->second;
        };
        for (const SdfPath& path : _graphOrder) {
            const std::map<SdfPath, Scope>::const_iterator scope = _scopes.find(path);
            if ((scope == _scopes.end()) || !scope->second.groupNode) {
                continue;
            }
            const int landing = newVertex();
            const int read = newVertex();
            groupSides[scope->second.groupNode.get()] = std::make_pair(landing, read);
            for (const std::pair<const std::string, NodePtr>& input : scope->second.groupInputs) {
                if (input.second) {
                    // Taken first, as making the vertex may move edges.
                    const int reader = vertexOf(input.second);
                    edges[landing].push_back(reader);
                }
            }
            for (const std::pair<const std::string, NodePtr>& output : scope->second.groupOutputs) {
                if (output.second) {
                    edges[vertexOf(output.second)].push_back(read);
                }
            }
        }
        std::vector<int> targets(_wires.size(), -1);
        for (std::size_t i = 0; i < _wires.size(); ++i) {
            if (_wires[i].targetKind == TargetKind::MaterialOutput) {
                continue;
            }
            std::string name;
            const NodePtr downstream = targetNode(_wires[i], &name);
            const NodePtr upstream = sourceNode(_wires[i], &name);
            if (!downstream || !upstream) {
                continue;
            }
            const std::unordered_map<const Node*, std::pair<int, int>>::const_iterator sourceGroup = groupSides.find(upstream.get());
            const int source = (sourceGroup == groupSides.end()) ? vertexOf(upstream) : sourceGroup->second.second;
            const std::unordered_map<const Node*, std::pair<int, int>>::const_iterator targetGroup = groupSides.find(downstream.get());
            targets[i] = (targetGroup == groupSides.end()) ? vertexOf(downstream) : targetGroup->second.first;
            edges[source].push_back(targets[i]);
        }

        std::vector<int> incoming(edges.size(), 0);
        for (const std::vector<int>& out : edges) {
            for (const int to : out) {
                ++incoming[to];
            }
        }
        std::vector<int> ready;
        for (std::size_t v = 0; v < edges.size(); ++v) {
            if (incoming[v] == 0) {
                ready.push_back((int)v);
            }
        }
        // A cycle, which no connection could make anyway, leaves its wires last, in reader order.
        std::vector<std::size_t> rank(edges.size(), edges.size());
        for (std::size_t next = 0; next < ready.size(); ++next) {
            const int v = ready[next];
            rank[v] = next;
            for (const int to : edges[v]) {
                if (--incoming[to] == 0) {
                    ready.push_back(to);
                }
            }
        }

        std::vector<std::size_t> order(_wires.size());
        for (std::size_t i = 0; i < order.size(); ++i) {
            order[i] = i;
        }
        std::stable_sort(order.begin(), order.end(), [&targets, &rank](std::size_t a, std::size_t b) {
            const std::size_t rankA = (targets[a] < 0) ? 0 : rank[targets[a]];
            const std::size_t rankB = (targets[b] < 0) ? 0 : rank[targets[b]];

            return rankA < rankB;
        });

        return order;
    } // Loader::wiringOrder

    void
    Loader::wire()
    {
        for (const std::size_t index : wiringOrder()) {
            const Wire& wire = _wires[index];
            if (wire.targetKind == TargetKind::MaterialOutput) {
                continue;
            }
            std::string port;
            std::string output;
            const NodePtr downstream = targetNode(wire, &port);
            const NodePtr upstream = sourceNode(wire, &output);
            if (!downstream || !upstream) {
                continue;
            }
            if (effectOf<ShaderPlaceholder>(downstream)) {
                continue;
            }
            const LoadedShader* target = nullptr;
            if (wire.targetKind == TargetKind::ShaderInput) {
                const PathIndex::const_iterator found = _shaderIndex.find(wire.targetPrim);
                target = (found == _shaderIndex.end()) ? nullptr : &_shaders[found->second];
                const NetworkAttribute* attribute = (target && target->mtlx) ? target->mtlx->findAttribute(wire.targetName) : nullptr;
                if (!attribute || !attribute->linkable || attribute->image) {
                    continue;
                }
            }
            std::string reason;
            if (connect(upstream, output, downstream, port, &reason)) {
                ++_result->connections;
            } else {
                warn(tr("%1 could not be connected to %2: %3").arg(qText(wire.target.GetString())).arg(qText(wire.source.GetString())).arg(qText(reason)));
            }
        }
    }

    void
    Loader::wireTerminals()
    {
        if (!_output) {
            if (!_description.terminals.empty()) {
                warn(tr("The builder has no Output to connect the terminals to."));
            }

            return;
        }
        std::set<std::string> used;
        for (const Terminal& terminal : _description.terminals) {
            const std::string wanted = terminalOutputName(terminal.terminal);
            std::string port;
            for (const ShaderTerminal& candidate : shaderOutputTerminals()) {
                if ((candidate.target == "mtlx") && (candidate.output == wanted)) {
                    port = candidate.port;
                    break;
                }
            }
            if (port.empty() || !used.insert(port).second) {
                continue;
            }
            Wire wire;
            wire.source = terminal.source;
            wire.scope = SdfPath();
            if (!resolveSource(terminal.source, SdfPath(), &wire)) {
                warn(tr("The %1 terminal reads %2, which is not in the network.").arg(qText(wanted)).arg(qText(terminal.source.GetString())));
                continue;
            }
            std::string output;
            const NodePtr upstream = sourceNode(wire, &output);
            std::string reason;
            if (connect(upstream, output, _output, port, &reason)) {
                ++_result->connections;
            } else {
                warn(tr("The %1 terminal could not be connected to %2: %3").arg(qText(wanted)).arg(qText(terminal.source.GetString())).arg(qText(reason)));
            }
        }
    }

    void
    Loader::layoutScope(const SdfPath& path,
                        const Scope& scope)
    {
        std::vector<NodePtr> nodes;
        std::unordered_map<const Node*, int> index;
        const auto add = [&nodes, &index](const NodePtr& node) {
            if (node && index.emplace(node.get(), (int)nodes.size()).second) {
                nodes.push_back(node);
            }
        };
        const bool top = path.IsEmpty();
        if (top) {
            add(_output);
        }
        for (const NodePtr& node : scope.nodes) {
            add(node);
        }
        if (nodes.empty()) {
            return;
        }

        NetworkLayout::Input input;
        input.columnGap = kColumnGap;
        input.rowGap = kRowGap;
        input.blockGap = 2. * kRowGap;
        input.widths.resize(nodes.size());
        input.heights.resize(nodes.size());
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            nodeFootprint(nodes[i], &input.widths[i], &input.heights[i]);
        }
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            const int inputs = nodes[i]->getNInputs();
            for (int port = 0; port < inputs; ++port) {
                const NodePtr upstream = nodes[i]->getInput(port);
                const std::unordered_map<const Node*, int>::const_iterator found = upstream ? index.find(upstream.get()) : index.end();
                if (found != index.end()) {
                    NetworkLayout::Edge edge;
                    edge.source = found->second;
                    edge.target = (int)i;
                    edge.port = port;
                    input.edges.push_back(edge);
                }
            }
        }
        if (top) {
            if (_output) {
                input.pinnedRight.push_back(index.at(_output.get()));
                double x = 0.;
                double y = 0.;
                _output->getPosition(&x, &y);
                input.anchorX = x + input.widths[input.pinnedRight.back()];
                input.anchorY = y;
            }
        } else if (scope.graph) {
            for (const Input& graphInput : scope.graph->inputs) {
                const std::map<std::string, NodePtr>::const_iterator found = scope.groupInputs.find(graphInput.name.GetString());
                if ((found != scope.groupInputs.end()) && index.count(found->second.get())) {
                    input.pinnedLeft.push_back(index.at(found->second.get()));
                }
            }
            for (const Output& graphOutput : scope.graph->outputs) {
                const std::map<std::string, NodePtr>::const_iterator found = scope.groupOutputs.find(graphOutput.name.GetString());
                if ((found != scope.groupOutputs.end()) && index.count(found->second.get())) {
                    input.pinnedRight.push_back(index.at(found->second.get()));
                    input.anchorX = std::max(input.anchorX, input.widths[input.pinnedRight.back()]);
                }
            }
        }

        const NetworkLayout::Result laidOut = NetworkLayout::layout(input);
        struct Box {
            double x0, y0, x1, y1;
        };
        std::vector<Box> placed;
        double sinksLeft = input.anchorX;
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            double x = laidOut.x[i];
            double y = laidOut.y[i];
            // The Output keeps its place.
            if (top && (nodes[i] == _output)) {
                nodes[i]->getPosition(&x, &y);
            } else {
                nodes[i]->setPosition(x, y);
            }
            placed.push_back(Box { x, y, x + input.widths[i], y + input.heights[i] });
            if ((laidOut.block[i] == 0) && (laidOut.layer[i] == 0)) {
                sinksLeft = std::min(sinksLeft, x);
            }
        }

        // The graph's Viewer sits where its builder put it, below the Output's drawn size, which
        // the footprints above may exceed; one they cover goes below the Output column, under
        // anything laid out there.
        if (!scope.collection) {
            return;
        }
        for (const NodePtr& node : scope.collection->getNodes()) {
            if (!node->isEffectViewer() || index.count(node.get())) {
                continue;
            }
            double x = 0.;
            double y = 0.;
            double w = 0.;
            double h = 0.;
            node->getPosition(&x, &y);
            nodeFootprint(node, &w, &h);
            const auto coveringBottom = [&placed, w, h](double atX, double atY) {
                double bottom = -std::numeric_limits<double>::infinity();
                for (const Box& box : placed) {
                    if ((atX < box.x1) && (box.x0 < atX + w) && (atY < box.y1) && (box.y0 < atY + h)) {
                        bottom = std::max(bottom, box.y1);
                    }
                }

                return bottom;
            };
            if (coveringBottom(x, y) == -std::numeric_limits<double>::infinity()) {
                continue;
            }
            x = sinksLeft;
            y = input.anchorY;
            for (double bottom = coveringBottom(x, y); bottom != -std::numeric_limits<double>::infinity(); bottom = coveringBottom(x, y)) {
                y = bottom + kRowGap;
            }
            node->setPosition(x, y);
            placed.push_back(Box { x, y, x + w, y + h });
        }
    } // Loader::layoutScope

    void
    Loader::layout()
    {
        for (const std::pair<const SdfPath, Scope>& entry : _scopes) {
            if (entry.second.collection) {
                layoutScope(entry.first, entry.second);
            }
        }
    }

    void
    Loader::fillBaseline()
    {
        MaterialBaseline& baseline = _result->baseline;
        baseline.material = _description.material.GetString();
        for (const Shader& shader : _description.shaders) {
            std::map<std::string, BaselineEntry>& inputs = baseline.inputs[shader.path.GetString()];
            for (const Input& input : shader.inputs) {
                inputs[input.name.GetString()] = entryOf(input);
            }
        }
        for (const std::pair<const SdfPath, Scope>& entry : _scopes) {
            if (!entry.second.graph) {
                continue;
            }
            std::map<std::string, BaselineEntry>& inputs = baseline.inputs[entry.first.GetString()];
            for (const Input& input : entry.second.graph->inputs) {
                inputs[input.name.GetString()] = entryOf(input);
            }
            std::map<std::string, BaselineEntry>& outputs = baseline.outputs[entry.first.GetString()];
            for (const Output& output : entry.second.graph->outputs) {
                outputs[output.name.GetString()].typeName = output.typeName.GetAsToken().GetString();
            }
        }
        if (!_description.interfaceInputs.empty()) {
            std::map<std::string, BaselineEntry>& inputs = baseline.inputs[baseline.material];
            for (const Input& input : _description.interfaceInputs) {
                inputs[input.name.GetString()] = entryOf(input);
            }
        }
        for (const Connection& connection : _description.connections) {
            const std::string name = connection.target.GetName();
            const bool isInput = TfStringStartsWith(name, "inputs:");
            const bool isOutput = TfStringStartsWith(name, "outputs:");
            if (!isInput && !isOutput) {
                continue;
            }
            std::map<std::string, BaselineEntry>& entries = (isInput ? baseline.inputs : baseline.outputs)[connection.target.GetPrimPath().GetString()];
            BaselineEntry& entry = entries[name.substr(isInput ? 7 : 8)];
            if (entry.source.empty()) {
                entry.source = connection.source.GetString();
            }
        }
        for (const Terminal& terminal : _description.terminals) {
            BaselineEntry& entry = baseline.outputs[baseline.material][terminal.output.GetString()];
            if (entry.source.empty()) {
                entry.source = terminal.source.GetString();
            }
        }
        for (const std::pair<const std::string, NodePtr>& entry : _result->nodes) {
            if (entry.second) {
                baseline.nodes[entry.first] = entry.second->getFullyQualifiedName();
            }
        }
    }

    void
    Loader::run()
    {
        NetworkBuilder* builder = effectOf<NetworkBuilder>(_builder);
        const NodeCollectionPtr collection = _builder ? std::dynamic_pointer_cast<NodeCollection>(_builder->getEffectInstance()) : NodeCollectionPtr();
        _app = _builder ? _builder->getApp() : AppInstancePtr();
        if (!builder || !collection || !_app) {
            warn(tr("The material can only be loaded into a network builder."));

            return;
        }
        if (!builder->supportsTarget("mtlx")) {
            warn(tr("The builder does not build MaterialX networks."));

            return;
        }
        if (!_description.read) {
            warn(tr("The material was not read."));

            return;
        }
        _output = builder->getResultNode();

        for (std::size_t i = 0; i < _description.shaders.size(); ++i) {
            _shaderIndex.emplace(_description.shaders[i].path, i);
        }
        Scope& top = _scopes[SdfPath()];
        top.collection = collection;
        for (const NodeGraph& graph : _description.graphs) {
            collectGraphs(graph, SdfPath());
        }

        for (const Connection& connection : _description.connections) {
            if (isGraph(connection.target.GetPrimPath()) && TfStringStartsWith(connection.target.GetName(), "inputs:")) {
                _graphInputSources.emplace(connection.target, connection.source);
            }
        }
        for (const std::pair<const SdfPath, SdfPath>& entry : _graphInputSources) {
            if (!materialInputBehind(entry.first).empty()) {
                _redirectedGraphInputs.insert(entry.first);
            }
        }
        _wires.reserve(_description.connections.size());
        for (const Connection& connection : _description.connections) {
            Wire wire;
            wire.target = connection.target;
            wire.source = connection.source;
            if (!resolveTarget(&wire)) {
                warn(tr("%1 is not an input the network can hold.").arg(qText(connection.target.GetString())));
                continue;
            }
            if (wire.targetKind == TargetKind::MaterialOutput) {
                continue;
            }
            if ((wire.targetKind == TargetKind::GraphInput) && _redirectedGraphInputs.count(wire.target)) {
                continue;
            }
            if (!resolveSource(connection.source, wire.scope, &wire)) {
                warn(tr("%1 reads %2, which is not in the same graph; the connection is not loaded.").arg(qText(connection.target.GetString())).arg(qText(connection.source.GetString())));
                continue;
            }
            _wires.push_back(wire);
        }
        {
            CreatingNodeTreeFlag_RAII creatingTree(_app);
            _namingBatches.push_back(std::make_unique<NodeCollection::NamingBatch>(collection));
            {
                // Closed before the connections, which read the new nodes' Python variables.
                const Node::PythonDeclarationBatch pythonDeclarations;
                createNodes();
                for (const Wire& wire : _wires) {
                    if (wire.targetKind != TargetKind::ShaderInput) {
                        continue;
                    }
                    const PathIndex::const_iterator found = _shaderIndex.find(wire.targetPrim);
                    if ((found != _shaderIndex.end()) && (found->second < _shaders.size())) {
                        _shaders[found->second].connected.push_back(wire.targetName);
                        _shaders[found->second].sources.emplace(wire.targetName, wire.source.GetString());
                    }
                }
                for (LoadedShader& loaded : _shaders) {
                    loadShaderValues(&loaded);
                }
                shapePlaceholders();
                loadGroupConnectors();
                loadParameters();
            }
            // The wires read the Groups' outputs.
            for (const SdfPath& path : _graphOrder) {
                if (NetworkGroup* group = effectOf<NetworkGroup>(_scopes[path].groupNode)) {
                    group->flushPortBatch();
                }
            }
            wire();
            wireTerminals();
            layout();
            fillBaseline();
            _namingBatches.clear();
        }

        {
            Node::InputEditBatch inputEdits(_app);
            std::vector<NodePtr> dirty = _result->created;
            if (_output) {
                dirty.push_back(_output);
            }
            dirty.push_back(_builder);
            Node::appendNodesDownstream(&dirty);
            for (const NodePtr& node : dirty) {
                node->markAllInputRelatedDataDirty();
            }
            Node::refreshInputRelatedDataOf(dirty);
        }
        // Inner Groups first, as their outputs feed the enclosing ones.
        while (!_portBatches.empty()) {
            _portBatches.pop_back();
        }
        for (const SdfPath& path : _graphOrder) {
            if (ShaderGroup* group = effectOf<ShaderGroup>(_scopes[path].groupNode)) {
                group->syncInputControls();
                group->refreshWarning();
            }
        }
        if (const KnobStringBasePtr knob = std::dynamic_pointer_cast<KnobStringBase>(builder->getKnobByName(kMaterialNetworkLoaderParamBaseline))) {
            (void)knob->setValue(_result->baseline.toString());
        }
        _result->loaded = true;
    } // Loader::run

    QJsonObject
    entryToJson(const BaselineEntry& entry)
    {
        QJsonObject ret;
        ret[QString::fromUtf8("type")] = qText(entry.typeName);
        if (entry.hasValue) {
            ret[QString::fromUtf8("value")] = qText(entry.value);
        }
        if (!entry.samples.empty()) {
            QJsonArray samples;
            for (const std::pair<double, std::string>& sample : entry.samples) {
                QJsonArray pair;
                pair.append(sample.first);
                pair.append(qText(sample.second));
                samples.append(pair);
            }
            ret[QString::fromUtf8("samples")] = samples;
        }
        if (!entry.colorSpace.empty()) {
            ret[QString::fromUtf8("colorSpace")] = qText(entry.colorSpace);
        }
        if (!entry.source.empty()) {
            ret[QString::fromUtf8("source")] = qText(entry.source);
        }

        return ret;
    }

    BaselineEntry
    entryFromJson(const QJsonObject& object)
    {
        BaselineEntry entry;
        entry.typeName = object.value(QString::fromUtf8("type")).toString().toStdString();
        entry.hasValue = object.contains(QString::fromUtf8("value"));
        entry.value = object.value(QString::fromUtf8("value")).toString().toStdString();
        for (const QJsonValue& sample : object.value(QString::fromUtf8("samples")).toArray()) {
            const QJsonArray pair = sample.toArray();
            if (pair.size() == 2) {
                entry.samples.emplace_back(pair.at(0).toDouble(), pair.at(1).toString().toStdString());
            }
        }
        entry.colorSpace = object.value(QString::fromUtf8("colorSpace")).toString().toStdString();
        entry.source = object.value(QString::fromUtf8("source")).toString().toStdString();

        return entry;
    }

    QJsonObject
    entriesToJson(const std::map<std::string, std::map<std::string, BaselineEntry>>& entries)
    {
        QJsonObject ret;
        for (const std::pair<const std::string, std::map<std::string, BaselineEntry>>& prim : entries) {
            QJsonObject names;
            for (const std::pair<const std::string, BaselineEntry>& entry : prim.second) {
                names[qText(entry.first)] = entryToJson(entry.second);
            }
            ret[qText(prim.first)] = names;
        }

        return ret;
    }

    std::map<std::string, std::map<std::string, BaselineEntry>>
    entriesFromJson(const QJsonObject& object)
    {
        std::map<std::string, std::map<std::string, BaselineEntry>> ret;
        for (QJsonObject::const_iterator prim = object.begin(); prim != object.end(); ++prim) {
            std::map<std::string, BaselineEntry>& names = ret[prim.key().toStdString()];
            const QJsonObject entries = prim.value().toObject();
            for (QJsonObject::const_iterator entry = entries.begin(); entry != entries.end(); ++entry) {
                names[entry.key().toStdString()] = entryFromJson(entry.value().toObject());
            }
        }

        return ret;
    }

    const BaselineEntry*
    findEntry(const std::map<std::string, std::map<std::string, BaselineEntry>>& entries,
              const std::string& primPath,
              const std::string& name)
    {
        const std::map<std::string, std::map<std::string, BaselineEntry>>::const_iterator prim = entries.find(primPath);
        if (prim == entries.end()) {
            return nullptr;
        }
        const std::map<std::string, BaselineEntry>::const_iterator found = prim->second.find(name);

        return (found == prim->second.end()) ? nullptr : &found->second;
    }

} // anonymous namespace

bool
BaselineEntry::operator==(const BaselineEntry& other) const
{
    return (typeName == other.typeName) && (hasValue == other.hasValue) && (value == other.value) && (samples == other.samples) && (colorSpace == other.colorSpace) && (source == other.source);
}

const BaselineEntry*
MaterialBaseline::findInput(const std::string& primPath,
                            const std::string& name) const
{
    return findEntry(inputs, primPath, name);
}

const BaselineEntry*
MaterialBaseline::findOutput(const std::string& primPath,
                             const std::string& name) const
{
    return findEntry(outputs, primPath, name);
}

bool
MaterialBaseline::operator==(const MaterialBaseline& other) const
{
    return (material == other.material) && (inputs == other.inputs) && (outputs == other.outputs) && (nodes == other.nodes);
}

std::string
MaterialBaseline::toString() const
{
    QJsonObject root;
    root[QString::fromUtf8("material")] = qText(material);
    root[QString::fromUtf8("inputs")] = entriesToJson(inputs);
    root[QString::fromUtf8("outputs")] = entriesToJson(outputs);
    QJsonObject nodeNames;
    for (const std::pair<const std::string, std::string>& entry : nodes) {
        nodeNames[qText(entry.first)] = qText(entry.second);
    }
    root[QString::fromUtf8("nodes")] = nodeNames;

    return QJsonDocument(root).toJson(QJsonDocument::Compact).toStdString();
}

bool
MaterialBaseline::fromString(const std::string& text,
                             MaterialBaseline* baseline)
{
    *baseline = MaterialBaseline();
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(text.data(), (int)text.size()));
    if (!document.isObject()) {
        return false;
    }
    const QJsonObject root = document.object();
    if (!root.value(QString::fromUtf8("material")).isString()) {
        return false;
    }
    baseline->material = root.value(QString::fromUtf8("material")).toString().toStdString();
    baseline->inputs = entriesFromJson(root.value(QString::fromUtf8("inputs")).toObject());
    baseline->outputs = entriesFromJson(root.value(QString::fromUtf8("outputs")).toObject());
    const QJsonObject nodeNames = root.value(QString::fromUtf8("nodes")).toObject();
    for (QJsonObject::const_iterator it = nodeNames.begin(); it != nodeNames.end(); ++it) {
        baseline->nodes[it.key().toStdString()] = it.value().toString().toStdString();
    }

    return true;
}

std::string
encodeValue(const VtValue& value)
{
    if (value.IsEmpty()) {
        return std::string();
    }
    std::string text;
    if (textValue(value, &text)) {
        return text;
    }
    std::vector<double> components;
    int digits = 0;
    if (numericComponents(value, &components, &digits)) {
        for (std::size_t i = 0; i < components.size(); ++i) {
            if (i) {
                text += ' ';
            }
            text += formatNumber(components[i], digits);
        }

        return text;
    }

    return TfStringify(value);
}

VtValue
decodeValue(const std::string& text,
            const SdfValueTypeName& type)
{
    const TfType t = type.GetType();
    if (t.IsA<std::string>()) {
        return VtValue(text);
    }
    if (t.IsA<TfToken>()) {
        return VtValue(TfToken(text));
    }
    if (t.IsA<SdfAssetPath>()) {
        return VtValue(SdfAssetPath(text));
    }
    const std::vector<double> components = parseNumbers(text);
    if (t.IsA<float>()) {
        return (components.size() == 1) ? VtValue((float)components[0]) : VtValue();
    }
    if (t.IsA<double>()) {
        return (components.size() == 1) ? VtValue(components[0]) : VtValue();
    }
    if (t.IsA<int>()) {
        return (components.size() == 1) ? VtValue((int)components[0]) : VtValue();
    }
    if (t.IsA<bool>()) {
        return (components.size() == 1) ? VtValue(components[0] != 0.) : VtValue();
    }
    if (t.IsA<GfVec2f>()) {
        return makeVector<GfVec2f>(components);
    }
    if (t.IsA<GfVec3f>()) {
        return makeVector<GfVec3f>(components);
    }
    if (t.IsA<GfVec4f>()) {
        return makeVector<GfVec4f>(components);
    }
    if (t.IsA<GfVec2d>()) {
        return makeVector<GfVec2d>(components);
    }
    if (t.IsA<GfVec3d>()) {
        return makeVector<GfVec3d>(components);
    }
    if (t.IsA<GfVec4d>()) {
        return makeVector<GfVec4d>(components);
    }
    if (t.IsA<GfVec2i>()) {
        return makeVector<GfVec2i>(components);
    }
    if (t.IsA<GfVec3i>()) {
        return makeVector<GfVec3i>(components);
    }
    if (t.IsA<GfVec4i>()) {
        return makeVector<GfVec4i>(components);
    }
    if (t.IsA<GfMatrix3d>()) {
        return makeMatrix<GfMatrix3d>(components);
    }
    if (t.IsA<GfMatrix4d>()) {
        return makeMatrix<GfMatrix4d>(components);
    }

    return VtValue();
}

LoadResult
loadMaterialNetwork(const MaterialDescription& description,
                    const NodePtr& builder,
                    const MtlxLibrary& library)
{
    LoadResult result;
    Loader loader(description, builder, library, &result);

    loader.run();

    return result;
}

LoadResult
loadMaterialNetwork(const MaterialDescription& description,
                    const NodePtr& builder)
{
    return loadMaterialNetwork(description, builder, MtlxLibrary::standard());
}

namespace {

    std::string
    folded(const std::string& text)
    {
        std::string ret;
        for (char c : text) {
            const unsigned char u = (unsigned char)c;
            if ((c == '_') || std::isdigit(u)) {
                continue;
            }
            ret.push_back((char)std::tolower(u));
        }

        return ret;
    }

    bool
    isGenericPrimName(const std::string& primName,
                      const std::string& base,
                      const std::string& nodeString)
    {
        const std::string name = folded(primName);

        return name.empty() || (name == "node") || (name == "shader") || (folded(nodeString).find(name) != std::string::npos) || (name == folded(base));
    }

} // anonymous namespace

std::string
loadedShaderBase(const std::string& base)
{
    std::string ret;
    ret.reserve(base.size());
    for (char c : base) {
        ret.push_back((std::isalnum((unsigned char)c) || (c == '_')) ? c : '_');
    }

    return ret;
}

std::string
loadedShaderName(const std::string& base,
                 const std::string& nodeString,
                 const std::string& primName,
                 bool shared)
{
    const std::string safeBase = loadedShaderBase(base);
    if (safeBase.empty()) {
        return primName;
    }
    if (!shared && isGenericPrimName(primName, safeBase, nodeString)) {
        return safeBase;
    }

    return primName.empty() ? safeBase : (safeBase + "_" + loadedShaderBase(primName));
}

void
nodeFootprint(const NodePtr& node,
              double* width,
              double* height)
{
    double w = 0.;
    double h = 0.;
    if (node) {
        node->getSize(&w, &h);
    }
    const NetworkPorts* ports = node ? networkPortsOf(node) : nullptr;
    const std::size_t rows = ports ? (ports->getPorts().size() + ports->getOutputPorts().size()) : 1;
    *width = std::max(w, kNodeWidth);
    *height = std::max(h, kNodeHeaderHeight + kPortRowHeight * (double)rows);
}

} // namespace MaterialNetworkLoader

NATRON_NAMESPACE_EXIT
