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
#include <optional>
#include <unordered_map>
#include <unordered_set>

#include "Engine/ContentHasher.h"
#include "Engine/Knob.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

using MaterialNetworkLoader::BaselineEntry;
using MaterialNetworkLoader::MaterialBaseline;

const char* const kInputsPrefix = "inputs:";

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
    // An asset is compared as the text its knob holds, which the loader set from the asset path.
    bool file = false;
    // For a file, the loaded path's resolved form, which the knob may hold instead.
    std::string resolved;
    // The knob's value at a frame, of type; empty when it does not convert.
    std::function<PXR_NS::VtValue(double)> valueAt;
};

class Gatherer {
public:
    Gatherer(const MaterialBaseline& baseline,
             const PXR_NS::UsdStageRefPtr& composed,
             const SceneLayerEdit& sampling,
             MaterialEditAuthoring::MaterialEdits* edits)
        : _baseline(baseline)
        , _composed(composed)
        , _sampling(sampling)
        , _edits(edits)
    {
    }

    void visit(const NodePtr& node)
    {
        const EffectInstancePtr effect = node->getEffectInstance();
        if (const MtlxShaderNode* mtlx = dynamic_cast<const MtlxShaderNode*>(effect.get())) {
            visitShader(node, *mtlx);
        } else if (const ShaderParameter* parameter = dynamic_cast<const ShaderParameter*>(effect.get())) {
            visitParameter(*parameter);
        } else if (const ShaderGroup* group = dynamic_cast<const ShaderGroup*>(effect.get())) {
            visitGroupInputs(node, *group);
        }
    }

    void finish()
    {
        std::sort(_edits->values.begin(), _edits->values.end(), [](const MaterialEditAuthoring::ValueEdit& a, const MaterialEditAuthoring::ValueEdit& b) {
            return (a.prim < b.prim) || ((a.prim == b.prim) && (a.name < b.name));
        });
    }

private:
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
        for (const NetworkAttribute& attribute : knobs->layout->attributes) {
            if (attribute.knob == NetworkKnobKind::None) {
                continue;
            }
            const KnobIPtr knob = knobs->knob(attribute.name);
            if (!knob) {
                continue;
            }
            std::string inputName = attribute.name;
            std::replace(inputName.begin(), inputName.end(), '.', ':');
            const std::unordered_map<std::string, int>::const_iterator port = ports.find(attribute.name);
            if ((port != ports.end()) && ShaderAuthoring::realSource(node, port->second)) {
                continue;
            }
            const PXR_NS::SdfValueTypeName ownType = ShaderAuthoring::inputValueType(attribute);
            if (!ownType || !PXR_NS::SdfPath::IsValidNamespacedIdentifier(inputName)) {
                continue;
            }
            Candidate candidate;
            if (!begin(prim, PXR_NS::TfToken(kInputsPrefix + inputName), knob, ownType, &candidate)) {
                continue;
            }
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
        for (int i = 0; i < count; ++i) {
            const ShaderGroupInputNode* connector = group.getShaderGroupInput(i);
            if (!connector || ShaderAuthoring::realSource(node, i)) {
                continue;
            }
            const std::optional<ShaderParameterType> valueType = connector->getPortTypeEntry().valueType;
            PXR_NS::SdfPath prim;
            PXR_NS::TfToken name;
            if (!valueType || !splitInputPath(connector->getSourceProperty(), &prim, &name)) {
                continue;
            }
            visitValue(prim, name, *valueType, connector->getValueKnob());
        }
    }

    // An input whose value a Parameter knob of parameterType holds.
    void visitValue(const PXR_NS::SdfPath& prim,
                    const PXR_NS::TfToken& name,
                    ShaderParameterType parameterType,
                    const KnobIPtr& knob)
    {
        const PXR_NS::SdfValueTypeName ownType = ShaderAuthoring::parameterValueType(parameterType);
        Candidate candidate;
        if (!knob || !ownType || !begin(prim, name, knob, ownType, &candidate)) {
            return;
        }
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
        if (!isEdited(candidate)) {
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

    const MaterialBaseline& _baseline;
    const PXR_NS::UsdStageRefPtr _composed;
    const SceneLayerEdit& _sampling;
    MaterialEditAuthoring::MaterialEdits* const _edits;
    std::unordered_set<std::string> _seen;
    // Shader knobs are authored here first, as ShaderAuthoring authors them, then cast to the
    // stage's type, which USD would not do on Set.
    PXR_NS::UsdStageRefPtr _scratch;
    PXR_NS::UsdPrim _scratchPrim;
    int _scratchCount = 0;
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

namespace MaterialEditAuthoring {
bool
MaterialEdits::isAnimated() const
{
    return std::any_of(values.begin(), values.end(), [](const ValueEdit& edit) { return edit.animated; });
}

void
MaterialEdits::appendFacts(ContentHasher* facts) const
{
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
            const SceneLayerEdit& sampling)
{
    MaterialEdits edits;
    const NodeCollectionPtr graph = builder ? std::dynamic_pointer_cast<NodeCollection>(builder->getEffectInstance()) : NodeCollectionPtr();
    if (!graph) {
        return edits;
    }
    NodesList nodes;
    graph->getNodes_recursive(nodes, true);
    Gatherer gatherer(baseline, composed, sampling, &edits);
    for (const NodePtr& node : nodes) {
        if (node) {
            gatherer.visit(node);
        }
    }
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

    return true;
}
} // namespace MaterialEditAuthoring

NATRON_NAMESPACE_EXIT
