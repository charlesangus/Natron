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

#include "MaterialEditAuthoring.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

#include <pxr/usd/sdf/copyUtils.h>

#include "Engine/ContentHasher.h"
#include "Engine/Knob.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Nodes/Scene/Shaders/ShaderPlaceholder.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

using MaterialNetworkLoader::BaselineEntry;
using MaterialNetworkLoader::MaterialBaseline;

const char* const kInputsPrefix = "inputs:";
const char* const kOutputsPrefix = "outputs:";

// A text property path, else empty.
PXR_NS::SdfPath
propertyPath(const std::string& text)
{
    if (text.empty() || !PXR_NS::SdfPath::IsValidPathString(text)) {
        return PXR_NS::SdfPath();
    }
    const PXR_NS::SdfPath path(text);

    return path.IsPropertyPath() ? path : PXR_NS::SdfPath();
}

// The prim a node of a loaded network stands for: a shader's, a Group's NodeGraph, a
// placeholder's. Empty for any other node.
PXR_NS::SdfPath
identityOf(const EffectInstance* effect)
{
    std::string text;
    if (const MtlxShaderNode* mtlx = dynamic_cast<const MtlxShaderNode*>(effect)) {
        text = mtlx->getSourcePrim();
    } else if (const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(effect)) {
        text = group->getSourcePrim();
    } else if (const ShaderPlaceholder* placeholder = dynamic_cast<const ShaderPlaceholder*>(effect)) {
        text = placeholder->getPrimPath();
    }
    if (text.empty() || !PXR_NS::SdfPath::IsValidPathString(text)) {
        return PXR_NS::SdfPath();
    }
    const PXR_NS::SdfPath path(text);

    return path.IsPrimPath() ? path : PXR_NS::SdfPath();
}

// What feeds input inputNb of node, past any Dots; null when nothing active does.
NodePtr
sourceOf(const NodePtr& node,
         int inputNb)
{
    const NodePtr source = ShaderAuthoring::realSource(node, inputNb);

    return (source && source->isActivated()) ? source : NodePtr();
}

// Two key times this close are one stage time code.
const double kTimeTolerance = 1e-6;

PXR_NS::VtValue
castTo(const PXR_NS::VtValue& value,
       const PXR_NS::SdfValueTypeName& type)
{
    if (value.IsEmpty() || !type) {
        return PXR_NS::VtValue();
    }
    const PXR_NS::TfType target = type.GetType();
    if (value.GetType() == target) {
        return value;
    }

    return PXR_NS::VtValue::CastToTypeid(value, target.GetTypeid());
}

// The input of a property path such as /Looks/M.inputs:roughness; false for any other path.
bool
splitInputPath(const std::string& propertyPath,
               PXR_NS::SdfPath* prim,
               PXR_NS::TfToken* name)
{
    if (propertyPath.empty() || !PXR_NS::SdfPath::IsValidPathString(propertyPath)) {
        return false;
    }
    const PXR_NS::SdfPath path(propertyPath);
    if (!path.IsPropertyPath() || !PXR_NS::TfStringStartsWith(path.GetName(), kInputsPrefix)) {
        return false;
    }
    *prim = path.GetPrimPath();
    *name = path.GetNameToken();

    return true;
}

// What a file knob shows for an asset value: its resolved path, else the path as authored.
std::string
assetText(const PXR_NS::VtValue& value)
{
    if (!value.IsHolding<PXR_NS::SdfAssetPath>()) {
        return std::string();
    }
    const PXR_NS::SdfAssetPath& path = value.UncheckedGet<PXR_NS::SdfAssetPath>();

    return path.GetResolvedPath().empty() ? path.GetAssetPath() : path.GetResolvedPath();
}

/**
 * @brief The times knob is keyed at on any dimension, ascending, one per stage time code. False
 * when a dimension has an expression, which no list of keys describes.
 **/
bool
keyTimes(const KnobIPtr& knob,
         std::vector<double>* times)
{
    for (int d = 0; d < knob->getDimension(); ++d) {
        if (!knob->getExpression(d).empty()) {
            return false;
        }
        const int count = knob->getKeyFramesCount(ViewSpec(0), d);
        for (int i = 0; i < count; ++i) {
            double time = 0.;
            if (knob->getKeyFrameTime(ViewSpec(0), i, d, &time)) {
                times->push_back(time);
            }
        }
    }
    std::sort(times->begin(), times->end());
    times->erase(std::unique(times->begin(), times->end(), [](double a, double b) { return std::fabs(a - b) <= kTimeTolerance; }), times->end());

    return true;
}

// One input compared with the baseline.
struct Candidate {
    PXR_NS::SdfPath prim;
    PXR_NS::TfToken name;
    KnobIPtr knob;
    // Null when the stage held nothing for the input.
    const BaselineEntry* entry = nullptr;
    PXR_NS::SdfValueTypeName type;
    bool animated = false;
    // Written whatever its value, as a broken link leaves only the weaker layers' value.
    bool force = false;
    // An asset is compared as the text its knob holds, which the loader set from the asset path.
    bool file = false;
    // For a file, the loaded path's resolved form, which the knob may hold instead.
    std::string resolved;
    // The knob's value at a frame, of type; empty when it does not convert.
    std::function<PXR_NS::VtValue(double)> valueAt;
};

class Gatherer {
public:
    Gatherer(const NodePtr& builder,
             const NodeCollectionPtr& graph,
             const MaterialBaseline& baseline,
             const PXR_NS::UsdStageRefPtr& composed,
             const SceneLayerEdit& sampling,
             const ShaderAuthoring::InputTextures& textures,
             MaterialEditAuthoring::MaterialEdits* edits)
        : _builder(builder)
        , _graph(graph)
        , _baseline(baseline)
        , _material(PXR_NS::SdfPath::IsValidPathString(baseline.material) ? PXR_NS::SdfPath(baseline.material) : PXR_NS::SdfPath())
        , _composed(composed)
        , _sampling(sampling)
        , _textures(textures)
        , _edits(edits)
    {
    }

    /**
     * @brief Sorts nodes into the loaded ones, which still stand for the prims they were loaded
     * from, and the added ones; see isOriginal().
     **/
    void classify(const NodesList& nodes)
    {
        for (const NodePtr& node : nodes) {
            const PXR_NS::SdfPath prim = node ? identityOf(node->getEffectInstance().get()) : PXR_NS::SdfPath();
            if (!prim.IsEmpty() && _baseline.nodes.count(prim.GetString())) {
                _claimants[prim].push_back(node);
            }
        }
        for (const NodePtr& node : nodes) {
            if (!node) {
                continue;
            }
            const EffectInstancePtr effect = node->getEffectInstance();
            if (isOriginal(node)) {
                _loaded.insert(node.get());
                const PXR_NS::SdfPath prim = identityOf(effect.get());
                if (!prim.IsEmpty()) {
                    _claimed.insert(prim);
                }
                if (dynamic_cast<const ShaderGroup*>(effect.get())) {
                    _graphs.push_back(prim);
                }
            } else if (dynamic_cast<const ShaderPlaceholder*>(effect.get())) {
                // A placeholder only ever reads its prim, wherever it sits.
                _loaded.insert(node.get());
            } else if (const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect.get())) {
                if (!parameter->getSourceProperty().empty()) {
                    _loaded.insert(node.get());
                }
            }
        }
    }

    void visit(const NodePtr& node)
    {
        const EffectInstancePtr effect = node->getEffectInstance();
        if (const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect.get())) {
            visitParameter(*parameter);

            return;
        }
        if (!isOriginal(node)) {
            return;
        }
        if (const MtlxShaderNode* mtlx = dynamic_cast<const MtlxShaderNode*>(effect.get())) {
            visitShader(node, *mtlx);
        } else if (const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(effect.get())) {
            visitGroupInputs(node, *group);
        } else if (const ShaderGroupOutputNode* output = dynamic_cast<const ShaderGroupOutputNode*>(effect.get())) {
            visitGroupOutput(node, *output);
        }
    }

    /**
     * @brief The material outputs the Output node feeds. MaterialX terminals were loaded and are
     * measured against the loaded sources; the other renderers' were not, so only a connected one
     * is authored, replacing that output alone.
     **/
    void visitTerminals()
    {
        const NetworkBuilder* builder = _builder ? dynamic_cast<const NetworkBuilder*>(_builder->getEffectInstance().get()) : NULL;
        const NodePtr result = builder ? builder->getResultNode() : NodePtr();
        const EffectInstancePtr effect = result ? result->getEffectInstance() : EffectInstancePtr();
        const NetworkNode* output = dynamic_cast<const NetworkNode*>(effect.get());
        if (!output || _material.IsEmpty()) {
            return;
        }
        const std::map<std::string, std::map<std::string, BaselineEntry>>::const_iterator loaded = _baseline.outputs.find(_baseline.material);
        const auto loadedEntry = [&loaded, this](const std::string& name) -> const BaselineEntry* {
            if (loaded == _baseline.outputs.end()) {
                return nullptr;
            }
            const std::map<std::string, BaselineEntry>::const_iterator found = loaded->second.find(name);

            return (found == loaded->second.end()) ? nullptr : &found->second;
        };
        std::set<std::string> loadedNames;
        for (const ShaderTerminal& terminal : shaderOutputTerminals()) {
            const int input = ShaderAuthoring::portInput(*output, terminal.port);
            if ((terminal.target != kShaderTargetMaterialX) || (input < 0)) {
                continue;
            }
            // A universal output that reached a MaterialX shader was loaded as the MaterialX terminal.
            std::string name = terminal.target + ":" + terminal.output;
            if (!loadedEntry(name) && loadedEntry(terminal.output)) {
                name = terminal.output;
            }
            loadedNames.insert(name);
            const BaselineEntry* entry = loadedEntry(name);
            checkLink(_material, PXR_NS::TfToken(kOutputsPrefix + name), entry, sourceOf(result, input), output->getOutputForInput(terminal.port), _material, terminal.target, PXR_NS::SdfValueTypeNames->Token);
        }
        for (const ShaderTerminal& terminal : shaderOutputTerminals()) {
            const int input = ShaderAuthoring::portInput(*output, terminal.port);
            const NodePtr upstream = (input >= 0) ? sourceOf(result, input) : NodePtr();
            if ((terminal.target == kShaderTargetMaterialX) || !upstream) {
                continue;
            }
            const std::string name = (terminal.target == kShaderTargetPreview) ? terminal.output : (terminal.target + ":" + terminal.output);
            if (loadedNames.count(name)) {
                warn("The " + terminal.target + " " + terminal.output + " terminal is the material's loaded MaterialX output: it is not written back.");
                continue;
            }
            checkLink(_material, PXR_NS::TfToken(kOutputsPrefix + name), nullptr, upstream, output->getOutputForInput(terminal.port), _material, terminal.target, PXR_NS::SdfValueTypeNames->Token);
        }
    } // visitTerminals

    // Deactivates each loaded prim no loaded node stands for any longer.
    void deactivateDeleted()
    {
        std::vector<PXR_NS::SdfPath> gone;
        for (const std::pair<const std::string, std::string>& node : _baseline.nodes) {
            if (!PXR_NS::SdfPath::IsValidPathString(node.first)) {
                continue;
            }
            const PXR_NS::SdfPath prim(node.first);
            if (prim.IsPrimPath() && !_claimed.count(prim)) {
                gone.push_back(prim);
            }
        }
        std::sort(gone.begin(), gone.end());
        for (const PXR_NS::SdfPath& prim : gone) {
            // Sorted, a prim's descendants follow it.
            if (!_edits->deactivated.empty() && prim.HasPrefix(_edits->deactivated.back())) {
                continue;
            }
            if (present(prim)) {
                _edits->deactivated.push_back(prim);
            }
        }
    }

    void finish()
    {
        std::sort(_edits->values.begin(), _edits->values.end(), [](const MaterialEditAuthoring::ValueEdit& a, const MaterialEditAuthoring::ValueEdit& b) {
            return (a.prim < b.prim) || ((a.prim == b.prim) && (a.name < b.name));
        });
        std::sort(_edits->links.begin(), _edits->links.end(), [](const MaterialEditAuthoring::LinkEdit& a, const MaterialEditAuthoring::LinkEdit& b) {
            return (a.prim < b.prim) || ((a.prim == b.prim) && (a.name < b.name));
        });
        if (_session && !_session->GetRootPrims().empty()) {
            _edits->added = _session;
            _session->ExportToString(&_edits->addedText);
        }
    }

private:
    // Whether node is in a graph that was loaded: the builder's own, or that of a loaded Group.
    bool inOriginalGraph(const NodePtr& node)
    {
        const NodeCollectionPtr container = node->getGroup();
        if (!container) {
            return false;
        }
        if (container.get() == _graph.get()) {
            return true;
        }
        const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(container.get());

        return group && isOriginal(group->getNode());
    }

    /**
     * @brief Whether node still stands for what it was loaded from: an active shader, Group or
     * placeholder of a loaded prim in a loaded graph, the one of the loaded name when several
     * claim the prim, else the first; a Group Input or Output, or a Parameter, that knows its
     * property, in a loaded graph.
     **/
    bool isOriginal(const NodePtr& node)
    {
        if (!node) {
            return false;
        }
        const std::unordered_map<const Node*, bool>::const_iterator found = _original.find(node.get());
        if (found != _original.end()) {
            return found->second;
        }
        bool original = false;
        if (node->isActivated() && inOriginalGraph(node)) {
            const EffectInstancePtr effect = node->getEffectInstance();
            const PXR_NS::SdfPath prim = identityOf(effect.get());
            if (!prim.IsEmpty()) {
                original = (claimant(prim) == node.get());
            } else if (const ShaderGroupConnectorNode* connector = dynamic_cast<const ShaderGroupConnectorNode*>(effect.get())) {
                original = !connector->getSourceProperty().empty() && (node->getGroup().get() != _graph.get());
            } else if (const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect.get())) {
                original = !parameter->getSourceProperty().empty();
            }
        }
        _original[node.get()] = original;

        return original;
    }

    const Node* claimant(const PXR_NS::SdfPath& prim)
    {
        const std::unordered_map<PXR_NS::SdfPath, const Node*, PXR_NS::SdfPath::Hash>::const_iterator found = _claimant.find(prim);
        if (found != _claimant.end()) {
            return found->second;
        }
        const Node* chosen = nullptr;
        const std::map<std::string, std::string>::const_iterator name = _baseline.nodes.find(prim.GetString());
        const std::unordered_map<PXR_NS::SdfPath, std::vector<NodePtr>, PXR_NS::SdfPath::Hash>::const_iterator claimants = _claimants.find(prim);
        if (claimants != _claimants.end()) {
            for (const NodePtr& node : claimants->second) {
                if (!node->isActivated() || !inOriginalGraph(node)) {
                    continue;
                }
                if ((name != _baseline.nodes.end()) && (node->getFullyQualifiedName() == name->second)) {
                    chosen = node.get();
                    break;
                }
                if (!chosen) {
                    chosen = node.get();
                }
            }
        }
        _claimant[prim] = chosen;

        return chosen;
    }

    // The prim the graph holding node, a loaded one, was loaded from.
    PXR_NS::SdfPath scopeOf(const NodePtr& node) const
    {
        const NodeCollectionPtr container = node->getGroup();
        const ShaderGroup* group = (container && (container.get() != _graph.get())) ? dynamic_cast<const ShaderGroup*>(container.get()) : NULL;
        const PXR_NS::SdfPath prim = group ? identityOf(group) : PXR_NS::SdfPath();

        return prim.IsEmpty() ? _material : prim;
    }

    // Whether prim of a loaded node is the stage property loaded, read by output.
    bool readsLoaded(const NodePtr& upstream,
                     const std::string& output,
                     const PXR_NS::SdfPath& loaded)
    {
        const EffectInstancePtr effect = upstream->getEffectInstance();
        const PXR_NS::SdfPath prim = identityOf(effect.get());
        if (!prim.IsEmpty()) {
            if (!_loaded.count(upstream.get()) || (prim != loaded.GetPrimPath())) {
                return false;
            }
            const NetworkPorts* ports = networkPortsOf(effect.get());
            if (!ports || (ports->getOutputPorts().size() <= 1)) {
                return true;
            }
            const OutputPortDescriptor* descriptor = output.empty() ? NULL : ports->findOutput(output);
            if (!descriptor) {
                descriptor = &ports->getOutputPorts().front();
            }

            return loaded.GetName() == (kOutputsPrefix + descriptor->name);
        }
        if (const ShaderGroupInputNode* connector = dynamic_cast<const ShaderGroupInputNode*>(effect.get())) {
            return isOriginal(upstream) && (connector->getSourceProperty() == loaded.GetString());
        }
        if (const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect.get())) {
            // The loader wires a Parameter for a material input read through NodeGraph inputs.
            const std::string property = parameter->getSourceProperty();
            PXR_NS::SdfPath path = loaded;
            for (int depth = 0; (depth < 64) && !path.IsEmpty(); ++depth) {
                if (path.GetString() == property) {
                    return true;
                }
                if (!PXR_NS::TfStringStartsWith(path.GetName(), kInputsPrefix)) {
                    return false;
                }
                const BaselineEntry* entry = _baseline.findInput(path.GetPrimPath().GetString(), path.GetName().substr(std::strlen(kInputsPrefix)));
                path = entry ? propertyPath(entry->source) : PXR_NS::SdfPath();
            }
        }

        return false;
    }

    // Whether upstream, read by output, is what the input reading loaded read when loaded.
    bool sameSource(const NodePtr& upstream,
                    const std::string& output,
                    const PXR_NS::SdfPath& loaded)
    {
        if (!upstream) {
            // A source of no loaded node was never wired, so its link is not the node's to break.
            const PXR_NS::SdfPath prim = loaded.GetPrimPath();

            return loaded.IsEmpty() || ((prim != _material) && !_baseline.nodes.count(prim.GetString()));
        }

        return !loaded.IsEmpty() && readsLoaded(upstream, output, loaded);
    }

    enum class LinkState {
        Same,
        Broken,
        Changed,
        Skipped
    };

    /**
     * @brief Measures the input or output name of prim, loaded as entry (null when nothing was),
     * against what feeds it now: upstream, read by output, in the graph authored as scope for a
     * target node. A changed link replaces the connection list; a broken one empties it.
     **/
    LinkState checkLink(const PXR_NS::SdfPath& prim,
                        const PXR_NS::TfToken& name,
                        const BaselineEntry* entry,
                        const NodePtr& upstream,
                        const std::string& output,
                        const PXR_NS::SdfPath& scope,
                        const std::string& target,
                        const PXR_NS::SdfValueTypeName& ownType)
    {
        if (!_linked.insert(prim.AppendProperty(name)).second) {
            return LinkState::Skipped;
        }
        if (sameSource(upstream, output, entry ? propertyPath(entry->source) : PXR_NS::SdfPath())) {
            return LinkState::Same;
        }
        if (!present(prim)) {
            return LinkState::Skipped;
        }
        MaterialEditAuthoring::LinkEdit link;
        link.prim = prim;
        link.name = name;
        PXR_NS::SdfValueTypeName sourceType;
        if (upstream) {
            PXR_NS::SdfPath source;
            if (!resolve(upstream, output, target, scope, &source, &sourceType)) {
                warn(prim.AppendProperty(name).GetString() + " now reads " + upstream->getScriptName_mt_safe() + ", which cannot be written back: it keeps its loaded link.");

                return LinkState::Skipped;
            }
            link.sources.push_back(source);
        }
        PXR_NS::UsdAttribute composed;
        if (_composed) {
            const PXR_NS::UsdPrim usdPrim = _composed->GetPrimAtPath(prim);
            composed = usdPrim ? usdPrim.GetAttribute(name) : PXR_NS::UsdAttribute();
        }
        link.type = composed ? composed.GetTypeName() : PXR_NS::SdfValueTypeName();
        if (!link.type && entry && !entry->typeName.empty()) {
            link.type = PXR_NS::SdfSchema::GetInstance().FindType(entry->typeName);
        }
        if (!link.type) {
            link.type = ownType ? ownType : sourceType;
        }
        if (!link.type) {
            link.type = PXR_NS::SdfValueTypeNames->Token;
        }
        _edits->links.push_back(std::move(link));

        return upstream ? LinkState::Changed : LinkState::Broken;
    } // checkLink

    // Sets *source to the stage property upstream stands for, authoring it when it was added.
    bool resolve(const NodePtr& upstream,
                 const std::string& output,
                 const std::string& target,
                 const PXR_NS::SdfPath& scope,
                 PXR_NS::SdfPath* source,
                 PXR_NS::SdfValueTypeName* type)
    {
        const EffectInstancePtr effect = upstream->getEffectInstance();
        if (const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect.get())) {
            // Material inputs are only ever loaded, never added, by an edit.
            *source = propertyPath(parameter->getSourceProperty());
            *type = ShaderAuthoring::parameterValueType(parameter->getType());

            return !source->IsEmpty();
        }
        ShaderAuthoring::LoadedNetworkAuthor* author = networkAuthor();
        if (!author) {
            return false;
        }
        std::string errorMessage;
        if (!author->resolve(upstream, output, target, scope, source, type, &errorMessage)) {
            if (!errorMessage.empty()) {
                warn(errorMessage);
            }

            return false;
        }

        return !source->IsEmpty();
    }

    /**
     * @brief The author of added nodes, on a stage composing the material as composed does, over
     * a session layer that ends up holding just what it authored. Null without composed.
     **/
    ShaderAuthoring::LoadedNetworkAuthor* networkAuthor()
    {
        if (_authorOpened) {
            return _author.get();
        }
        _authorOpened = true;
        if (!_composed || _material.IsEmpty()) {
            return nullptr;
        }
        _session = PXR_NS::SdfLayer::CreateAnonymous("materialEdit");
        if (!_session) {
            return nullptr;
        }
        if (const PXR_NS::SdfLayerHandle session = _composed->GetSessionLayer()) {
            _session->InsertSubLayerPath(session->GetIdentifier());
        }
        PXR_NS::UsdStagePopulationMask mask;
        mask.Add(_material);
        _authorStage = PXR_NS::UsdStage::OpenMasked(_composed->GetRootLayer(), _session, _composed->GetPathResolverContext(), mask, PXR_NS::UsdStage::LoadAll);
        if (!_authorStage) {
            return nullptr;
        }
        _authorStage->SetEditTarget(_authorStage->GetEditTargetForLocalLayer(PXR_NS::SdfLayerHandle(_session)));
        _author.reset(new ShaderAuthoring::LoadedNetworkAuthor(_authorStage, _material, _sampling, dynamic_cast<const KnobHolder*>(_graph.get()), _loaded, _graphs, &_edits->warnings));

        return _author.get();
    }

    // Whether prim is still on composed; warns when it is not.
    bool present(const PXR_NS::SdfPath& prim)
    {
        if (!_composed || _composed->GetPrimAtPath(prim)) {
            return true;
        }
        warn(prim.GetString() + " is no longer on the input stage: its edits are not written back.");

        return false;
    }

    void warn(const std::string& warning)
    {
        if (std::find(_edits->warnings.begin(), _edits->warnings.end(), warning) == _edits->warnings.end()) {
            _edits->warnings.push_back(warning);
        }
    }

    void visitShader(const NodePtr& node,
                     const MtlxShaderNode& mtlx)
    {
        const std::string source = mtlx.getSourcePrim();
        if (source.empty() || !PXR_NS::SdfPath::IsValidPathString(source)) {
            return;
        }
        const PXR_NS::SdfPath prim(source);
        const NetworkNode::AttributeKnobsPtr knobs = mtlx.getAttributeKnobs();
        if (!knobs || !knobs->layout) {
            return;
        }
        std::unordered_map<std::string, int> ports;
        const std::vector<std::string> labels = mtlx.getPorts();
        for (std::size_t i = 0; i < labels.size(); ++i) {
            ports.emplace(labels[i], (int)i);
        }
        const PXR_NS::SdfPath scope = scopeOf(node);
        for (const NetworkAttribute& attribute : knobs->layout->attributes) {
            std::string inputName = attribute.name;
            std::replace(inputName.begin(), inputName.end(), '.', ':');
            if (!PXR_NS::SdfPath::IsValidNamespacedIdentifier(inputName)) {
                continue;
            }
            const PXR_NS::TfToken token(kInputsPrefix + inputName);
            const std::unordered_map<std::string, int>::const_iterator port = ports.find(attribute.name);
            const NodePtr upstream = (port != ports.end()) ? sourceOf(node, port->second) : NodePtr();
            if (attribute.image) {
                const ShaderAuthoring::InputTextures::const_iterator texture = upstream ? _textures.find(upstream.get()) : _textures.end();
                if ((texture != _textures.end()) && present(prim)) {
                    MaterialEditAuthoring::ImageEdit image;
                    image.prim = prim;
                    image.name = token;
                    image.source = texture->second;
                    _edits->images.push_back(std::move(image));
                    // A connection outranks the authored value, so the loaded one has to go.
                    const BaselineEntry* entry = _baseline.findInput(prim.GetString(), inputName);
                    if (entry && !entry->source.empty() && _linked.insert(prim.AppendProperty(token)).second) {
                        MaterialEditAuthoring::LinkEdit link;
                        link.prim = prim;
                        link.name = token;
                        link.type = PXR_NS::SdfValueTypeNames->Asset;
                        _edits->links.push_back(std::move(link));
                    }
                    continue;
                }
            }
            bool broken = false;
            if ((port != ports.end()) && attribute.linkable && !attribute.image) {
                const PXR_NS::SdfValueTypeName linkType = ShaderAuthoring::inputValueType(attribute);
                broken = checkLink(prim, token, _baseline.findInput(prim.GetString(), inputName), upstream, mtlx.getOutputForInput(attribute.name), scope, kShaderTargetMaterialX,
                                   linkType ? linkType : ShaderAuthoring::portValueType(attribute.port.type))
                    == LinkState::Broken;
            }
            if (upstream || (attribute.knob == NetworkKnobKind::None)) {
                continue;
            }
            const KnobIPtr knob = knobs->knob(attribute.name);
            if (!knob) {
                continue;
            }
            const PXR_NS::SdfValueTypeName ownType = ShaderAuthoring::inputValueType(attribute);
            if (!ownType) {
                continue;
            }
            Candidate candidate;
            if (!begin(prim, token, knob, ownType, &candidate)) {
                continue;
            }
            candidate.force = broken;
            const bool sampled = (attribute.knob != NetworkKnobKind::File) && (attribute.knob != NetworkKnobKind::Parametric);
            candidate.animated = sampled && SceneNodeAuthoring::isAnimated(knob);
            const PXR_NS::UsdAttribute scratch = scratchAttribute(ownType);
            const PXR_NS::SdfValueTypeName type = candidate.type;
            const SceneLayerEdit& sampling = _sampling;
            candidate.valueAt = [&attribute, knob, ownType, scratch, type, &sampling](double frame) {
                SceneLayerEdit at = sampling;
                at.firstFrame = frame;
                PXR_NS::VtValue value;
                if (!scratch || !ShaderAuthoring::authorKnobValue(attribute, knob, ownType, false, scratch, at) || !scratch.Get(&value)) {
                    return PXR_NS::VtValue();
                }

                return castTo(value, type);
            };
            compare(candidate);
        }
    }

    void visitParameter(const ShaderParameter& parameter)
    {
        PXR_NS::SdfPath prim;
        PXR_NS::TfToken name;
        if (!splitInputPath(parameter.getSourceProperty(), &prim, &name)) {
            return;
        }
        visitValue(prim, name, parameter.getType(), parameter.getValueKnob());
    }

    void visitGroupInputs(const NodePtr& node,
                          const ShaderGroup& group)
    {
        const int count = node->getNInputs();
        const PXR_NS::SdfPath scope = scopeOf(node);
        for (int i = 0; i < count; ++i) {
            const ShaderGroupInputNode* connector = group.getShaderGroupInput(i);
            PXR_NS::SdfPath prim;
            PXR_NS::TfToken name;
            if (!connector || !splitInputPath(connector->getSourceProperty(), &prim, &name)) {
                continue;
            }
            const NodePtr upstream = sourceOf(node, i);
            const BaselineEntry* entry = _baseline.findInput(prim.GetString(), name.GetString().substr(std::strlen(kInputsPrefix)));
            const bool broken = checkLink(prim, name, entry, upstream, group.getOutputForInput(group.getInputLabel(i)), scope, kShaderTargetMaterialX,
                                          ShaderAuthoring::portValueType(connector->getPortTypeEntry().type))
                == LinkState::Broken;
            const std::optional<ShaderParameterType> valueType = connector->getPortTypeEntry().valueType;
            if (upstream || !valueType) {
                continue;
            }
            visitValue(prim, name, *valueType, connector->getValueKnob(), broken);
        }
    }

    // The NodeGraph output a Group Output of a loaded Group was loaded from.
    void visitGroupOutput(const NodePtr& node,
                          const ShaderGroupOutputNode& output)
    {
        const PXR_NS::SdfPath property = propertyPath(output.getSourceProperty());
        if (property.IsEmpty() || !PXR_NS::TfStringStartsWith(property.GetName(), kOutputsPrefix)) {
            return;
        }
        const PXR_NS::SdfPath graph = property.GetPrimPath();
        const int input = ShaderAuthoring::portInput(output, kShaderGroupValuePort);
        const NodePtr upstream = (input >= 0) ? sourceOf(node, input) : NodePtr();
        const BaselineEntry* entry = _baseline.findOutput(graph.GetString(), property.GetName().substr(std::strlen(kOutputsPrefix)));
        checkLink(graph, property.GetNameToken(), entry, upstream, output.getOutputForInput(kShaderGroupValuePort), graph, kShaderTargetMaterialX,
                  ShaderAuthoring::portValueType(output.getPortTypeEntry().type));
    }

    // An input whose value a Parameter knob of parameterType holds; see Candidate for force.
    void visitValue(const PXR_NS::SdfPath& prim,
                    const PXR_NS::TfToken& name,
                    ShaderParameterType parameterType,
                    const KnobIPtr& knob,
                    bool force = false)
    {
        const PXR_NS::SdfValueTypeName ownType = ShaderAuthoring::parameterValueType(parameterType);
        Candidate candidate;
        if (!knob || !ownType || !begin(prim, name, knob, ownType, &candidate)) {
            return;
        }
        candidate.force = force;
        candidate.animated = (parameterType != ShaderParameterType::Filename) && SceneNodeAuthoring::isAnimated(knob);
        const PXR_NS::SdfValueTypeName type = candidate.type;
        candidate.valueAt = [parameterType, knob, ownType, type](double frame) {
            const PXR_NS::VtValue value = ShaderAuthoring::parameterValue(parameterType, knob, type.GetType(), frame);
            if (!value.IsEmpty()) {
                return value;
            }

            return castTo(ShaderAuthoring::parameterValue(parameterType, knob, ownType.GetType(), frame), type);
        };
        compare(candidate);
    }

    // Fills what every kind of input shares; false for an input already met.
    bool begin(const PXR_NS::SdfPath& prim,
               const PXR_NS::TfToken& name,
               const KnobIPtr& knob,
               const PXR_NS::SdfValueTypeName& ownType,
               Candidate* candidate)
    {
        if (!_seen.insert(prim.AppendProperty(name).GetString()).second) {
            return false;
        }
        candidate->prim = prim;
        candidate->name = name;
        candidate->knob = knob;
        candidate->entry = _baseline.findInput(prim.GetString(), name.GetString().substr(std::strlen(kInputsPrefix)));

        PXR_NS::UsdAttribute composed;
        if (_composed) {
            const PXR_NS::UsdPrim usdPrim = _composed->GetPrimAtPath(prim);
            composed = usdPrim ? usdPrim.GetAttribute(name) : PXR_NS::UsdAttribute();
        }
        PXR_NS::SdfValueTypeName type = composed ? composed.GetTypeName() : PXR_NS::SdfValueTypeName();
        if (!type && candidate->entry && !candidate->entry->typeName.empty()) {
            type = PXR_NS::SdfSchema::GetInstance().FindType(candidate->entry->typeName);
        }
        candidate->type = type ? type : ownType;
        candidate->file = (candidate->type.GetScalarType() == PXR_NS::SdfValueTypeNames->Asset) && (bool)std::dynamic_pointer_cast<KnobStringBase>(knob);
        if (candidate->file && composed) {
            PXR_NS::VtValue value;
            if (composed.Get(&value)) {
                candidate->resolved = assetText(value);
            }
        }

        return true;
    }

    PXR_NS::UsdAttribute scratchAttribute(const PXR_NS::SdfValueTypeName& type)
    {
        if (!_scratch) {
            _scratch = PXR_NS::UsdStage::CreateInMemory();
            _scratchPrim = _scratch ? _scratch->OverridePrim(PXR_NS::SdfPath("/Scratch")) : PXR_NS::UsdPrim();
        }
        if (!_scratchPrim) {
            return PXR_NS::UsdAttribute();
        }
        const PXR_NS::TfToken name("inputs:v" + std::to_string(_scratchCount++));

        return _scratchPrim.CreateAttribute(name, type, false);
    }

    // The text candidate is measured by at frame; empty when its value does not convert.
    std::string textAt(const Candidate& candidate,
                       double frame) const
    {
        if (candidate.file) {
            const KnobStringBasePtr k = std::dynamic_pointer_cast<KnobStringBase>(candidate.knob);

            return k ? k->getValue() : std::string();
        }

        return MaterialNetworkLoader::encodeValue(candidate.valueAt(frame));
    }

    bool sameAsLoaded(const Candidate& candidate,
                      const std::string& text,
                      const std::string& loaded) const
    {
        return (text == loaded) || (candidate.file && !text.empty() && (text == candidate.resolved));
    }

    bool isEdited(const Candidate& candidate) const
    {
        if (candidate.force) {
            return true;
        }
        const BaselineEntry* entry = candidate.entry;
        if (!entry || (!entry->hasValue && entry->samples.empty())) {
            return candidate.animated || candidate.knob->differsFromDefault();
        }
        if (!candidate.animated) {
            const std::string text = textAt(candidate, _sampling.firstFrame);
            if (entry->samples.empty()) {
                return !sameAsLoaded(candidate, text, entry->value);
            }
            // Samples beat a default, so only they say what the input resolved to.
            for (const std::pair<double, std::string>& sample : entry->samples) {
                if (!sameAsLoaded(candidate, text, sample.second)) {
                    return true;
                }
            }

            return false;
        }
        std::vector<double> times;
        if (entry->samples.empty() || !keyTimes(candidate.knob, &times) || (times.size() != entry->samples.size())) {
            return true;
        }
        for (std::size_t i = 0; i < times.size(); ++i) {
            if ((std::fabs(times[i] - entry->samples[i].first) > kTimeTolerance) || !sameAsLoaded(candidate, textAt(candidate, times[i]), entry->samples[i].second)) {
                return true;
            }
        }

        return false;
    }

    void compare(const Candidate& candidate)
    {
        if (!isEdited(candidate) || !present(candidate.prim)) {
            return;
        }
        MaterialEditAuthoring::ValueEdit edit;
        edit.prim = candidate.prim;
        edit.name = candidate.name;
        edit.type = candidate.type;
        edit.animated = candidate.animated;
        bool converted = true;
        if (candidate.animated) {
            const std::vector<double> frames = SceneNodeAuthoring::getSampleFrames(_sampling);
            edit.samples.reserve(frames.size());
            for (double frame : frames) {
                PXR_NS::VtValue value = candidate.valueAt(frame);
                if (value.IsEmpty()) {
                    converted = false;
                    break;
                }
                edit.samples.emplace_back(frame, std::move(value));
            }
        } else {
            edit.value = candidate.valueAt(_sampling.firstFrame);
            converted = !edit.value.IsEmpty();
        }
        if (!converted) {
            _edits->warnings.push_back(candidate.prim.AppendProperty(candidate.name).GetString() + ": the edited value cannot be written back as " + candidate.type.GetAsToken().GetString() + ".");

            return;
        }
        _edits->values.push_back(std::move(edit));
    }

    const NodePtr _builder;
    const NodeCollectionPtr _graph;
    const MaterialBaseline& _baseline;
    const PXR_NS::SdfPath _material;
    const PXR_NS::UsdStageRefPtr _composed;
    const SceneLayerEdit& _sampling;
    const ShaderAuthoring::InputTextures& _textures;
    MaterialEditAuthoring::MaterialEdits* const _edits;
    std::unordered_set<std::string> _seen;
    // Shader knobs are authored here first, as ShaderAuthoring authors them, then cast to the
    // stage's type, which USD would not do on Set.
    PXR_NS::UsdStageRefPtr _scratch;
    PXR_NS::UsdPrim _scratchPrim;
    int _scratchCount = 0;
    // By loaded prim, the active nodes claiming it.
    std::unordered_map<PXR_NS::SdfPath, std::vector<NodePtr>, PXR_NS::SdfPath::Hash> _claimants;
    std::unordered_map<PXR_NS::SdfPath, const Node*, PXR_NS::SdfPath::Hash> _claimant;
    std::unordered_map<const Node*, bool> _original;
    // The nodes the author reads at their prims rather than authoring.
    std::unordered_set<const Node*> _loaded;
    // The loaded prims a node still stands for.
    std::unordered_set<PXR_NS::SdfPath, PXR_NS::SdfPath::Hash> _claimed;
    std::vector<PXR_NS::SdfPath> _graphs;
    std::unordered_set<PXR_NS::SdfPath, PXR_NS::SdfPath::Hash> _linked;
    bool _authorOpened = false;
    PXR_NS::SdfLayerRefPtr _session;
    PXR_NS::UsdStageRefPtr _authorStage;
    std::unique_ptr<ShaderAuthoring::LoadedNetworkAuthor> _author;
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

namespace MaterialEditAuthoring {
bool
MaterialEdits::isAnimated() const
{
    return std::any_of(values.begin(), values.end(), [](const ValueEdit& edit) { return edit.animated; })
        || std::any_of(images.begin(), images.end(), [](const ImageEdit& edit) { return edit.source.varying; })
        || (added && !added->ListAllTimeSamples().empty());
}

void
MaterialEdits::appendFacts(ContentHasher* facts) const
{
    facts->appendU64(links.size());
    for (const LinkEdit& link : links) {
        facts->appendString(link.prim.GetString());
        facts->appendString(link.name.GetString());
        facts->appendString(link.type.GetAsToken().GetString());
        facts->appendU64(link.sources.size());
        for (const PXR_NS::SdfPath& source : link.sources) {
            facts->appendString(source.GetString());
        }
    }
    facts->appendU64(deactivated.size());
    for (const PXR_NS::SdfPath& prim : deactivated) {
        facts->appendString(prim.GetString());
    }
    facts->appendString(addedText);
    facts->appendU64(images.size());
    for (const ImageEdit& image : images) {
        facts->appendString(image.prim.GetString());
        facts->appendString(image.name.GetString());
        SceneNodeAuthoring::appendLiveTextureSource(image.source, facts);
    }
    facts->appendU64(values.size());
    for (const ValueEdit& edit : values) {
        facts->appendString(edit.prim.GetString());
        facts->appendString(edit.name.GetString());
        facts->appendString(edit.type.GetAsToken().GetString());
        facts->appendBool(edit.animated);
        if (!edit.animated) {
            facts->appendString(MaterialNetworkLoader::encodeValue(edit.value));
            continue;
        }
        facts->appendU64(edit.samples.size());
        for (const std::pair<double, PXR_NS::VtValue>& sample : edit.samples) {
            facts->appendDouble(sample.first);
            facts->appendString(MaterialNetworkLoader::encodeValue(sample.second));
        }
    }
}

MaterialEdits
gatherEdits(const NodePtr& builder,
            const MaterialNetworkLoader::MaterialBaseline& baseline,
            const PXR_NS::UsdStageRefPtr& composed,
            const SceneLayerEdit& sampling,
            const ShaderAuthoring::InputTextures& textures)
{
    MaterialEdits edits;
    const NodeCollectionPtr graph = builder ? std::dynamic_pointer_cast<NodeCollection>(builder->getEffectInstance()) : NodeCollectionPtr();
    if (!graph) {
        return edits;
    }
    NodesList nodes;
    graph->getNodes_recursive(nodes, true);
    Gatherer gatherer(builder, graph, baseline, composed, sampling, textures, &edits);
    gatherer.classify(nodes);
    for (const NodePtr& node : nodes) {
        if (node) {
            gatherer.visit(node);
        }
    }
    gatherer.visitTerminals();
    gatherer.deactivateDeleted();
    gatherer.finish();

    return edits;
}

bool
authorEdits(const MaterialEdits& edits,
            const PXR_NS::UsdStageRefPtr& stage,
            const SceneLayerEdit& edit,
            std::string* errorMessage)
{
    if (!stage) {
        *errorMessage = "No stage to author the material edits on.";

        return false;
    }
    if (edits.added) {
        const PXR_NS::SdfLayerHandle layer = stage->GetRootLayer();
        for (const PXR_NS::SdfPrimSpecHandle& root : edits.added->GetRootPrims()) {
            if (!PXR_NS::SdfCopySpec(edits.added, root->GetPath(), layer, root->GetPath())) {
                *errorMessage = "USD could not author the nodes added under " + root->GetPath().GetString() + ".";

                return false;
            }
        }
    }
    for (const ValueEdit& value : edits.values) {
        const PXR_NS::UsdPrim prim = stage->OverridePrim(value.prim);
        const PXR_NS::UsdAttribute attribute = prim ? prim.CreateAttribute(value.name, value.type, false) : PXR_NS::UsdAttribute();
        bool authored = (bool)attribute;
        if (authored && !value.animated) {
            authored = attribute.Set(value.value);
        }
        if (authored && value.animated) {
            for (const std::pair<double, PXR_NS::VtValue>& sample : value.samples) {
                if (!attribute.Set(sample.second, SceneNodeAuthoring::frameToTimeCode(edit, sample.first))) {
                    authored = false;
                    break;
                }
            }
        }
        if (!authored) {
            *errorMessage = "USD could not author " + value.name.GetString() + " on " + value.prim.GetString() + ".";

            return false;
        }
    }
    // An image read by several inputs is recorded once, as ShaderAuthoring records it.
    std::map<const Node*, LiveTextureSource> recorded;
    for (const ImageEdit& image : edits.images) {
        const NodePtr source = image.source.node.lock();
        std::map<const Node*, LiveTextureSource>::iterator live = recorded.find(source.get());
        if (live == recorded.end()) {
            live = recorded.insert(std::make_pair(source.get(), SceneNodeAuthoring::recordLiveTexture(edit, image.source))).first;
        }
        const LiveTextureSource& texture = live->second;
        const PXR_NS::UsdPrim prim = stage->OverridePrim(image.prim);
        const PXR_NS::UsdAttribute attribute = prim ? prim.CreateAttribute(image.name, PXR_NS::SdfValueTypeNames->Asset, false) : PXR_NS::UsdAttribute();
        if (!SceneNodeAuthoring::authorValue(attribute, edit, texture.varying, [&texture](double frame) { return PXR_NS::VtValue(PXR_NS::SdfAssetPath(texture.getUri(frame))); })) {
            *errorMessage = "USD could not author " + image.name.GetString() + " on " + image.prim.GetString() + ".";

            return false;
        }
    }
    for (const LinkEdit& link : edits.links) {
        const PXR_NS::UsdPrim prim = stage->OverridePrim(link.prim);
        const PXR_NS::UsdAttribute attribute = prim ? prim.CreateAttribute(link.name, link.type, false) : PXR_NS::UsdAttribute();
        if (!attribute || !attribute.SetConnections(link.sources)) {
            *errorMessage = "USD could not connect " + link.name.GetString() + " on " + link.prim.GetString() + ".";

            return false;
        }
    }
    for (const PXR_NS::SdfPath& path : edits.deactivated) {
        const PXR_NS::UsdPrim prim = stage->OverridePrim(path);
        if (!prim || !prim.SetActive(false)) {
            *errorMessage = "USD could not deactivate " + path.GetString() + ".";

            return false;
        }
    }

    return true;
}
} // namespace MaterialEditAuthoring

NATRON_NAMESPACE_EXIT
