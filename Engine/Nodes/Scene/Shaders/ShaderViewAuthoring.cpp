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

#include "ShaderViewAuthoring.h"

#include <algorithm>
#include <cstdlib>
#include <map>

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkGroup.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"

NATRON_NAMESPACE_ENTER

namespace ShaderView {
NATRON_NAMESPACE_ANONYMOUS_ENTER

// The scope the wrapper shaders are authored under, beside the target scopes of the graph's nodes.
const char* const kWrapperScope = "view";

enum WrapEnum {
    // Nothing to draw.
    eWrapNone = 0,
    // A surface, on the surface terminal as it is.
    eWrapDirect,
    // A BSDF or an EDF, on the target's plain surface.
    eWrapSurface,
    // A value, in the target's emission.
    eWrapValue,
};

struct Wrap {
    WrapEnum wrap = eWrapNone;
    // eWrapValue in MaterialX: the type ND_convert_<convert>_color3 converts from, empty for a
    // colour. In Cycles: "float" for a float, which becomes grey. In Preview: "vector2" for a
    // float2, which is shown through MaterialX.
    std::string convert;
    // eWrapSurface: the input of the plain surface the closure feeds.
    std::string closureInput;
};

Wrap
direct()
{
    Wrap ret;

    ret.wrap = eWrapDirect;

    return ret;
}

Wrap
value(const std::string& convert = std::string())
{
    Wrap ret;

    ret.wrap = eWrapValue;
    ret.convert = convert;

    return ret;
}

Wrap
mtlxWrap(const OutputPortDescriptor& output)
{
    const std::string& type = output.type;

    if (output.array) {
        return Wrap();
    }
    if (type == "surfaceshader") {
        return direct();
    }
    if ((type == "BSDF") || (type == "EDF")) {
        Wrap ret;
        ret.wrap = eWrapSurface;
        ret.closureInput = (type == "BSDF") ? "bsdf" : "edf";

        return ret;
    }
    if (type == "color3") {
        return value();
    }
    static const char* const converted[] = { "float", "integer", "boolean", "vector2", "vector3", "vector4", "color4" };
    for (const char* from : converted) {
        if (type == from) {
            return value(type);
        }
    }

    return Wrap();
}

Wrap
cyclesWrap(const OutputPortDescriptor& output)
{
    const std::string& type = output.type;

    if (type == "closure") {
        // A volume or a background closure on a surface draws nothing.
        return ((output.name == "volume") || (output.name == "background")) ? Wrap() : direct();
    }
    if (type == "float") {
        return value(type);
    }
    // Cycles converts a vector, a normal or a point to a colour component for component.
    if ((type == "color") || (type == "vector") || (type == "normal") || (type == "point")) {
        return value();
    }

    return Wrap();
}

Wrap
moonRayWrap(const OutputPortDescriptor& output)
{
    const std::string& type = output.type;

    if ((type == "Material") || (type == "DwaBase") || (type == "DwaBaseLayerable") || (type == "DwaBaseHairLayerable")) {
        return direct();
    }

    return (type == "Map") ? value() : Wrap();
}

Wrap
previewWrap(const OutputPortDescriptor& output)
{
    const std::string& type = output.type;

    if (type == "terminal") {
        return (output.name == "surface") ? direct() : Wrap();
    }
    // Storm reads a texture channel into a colour input as grey.
    if ((type == "float") || (type == "float3") || (type == "color3f") || (type == "vector3f") || (type == "normal3f") || (type == "point3f")) {
        return value();
    }
    // No Preview node turns a float2 into a colour, so its reader is copied into MaterialX.
    if (type == "float2") {
        return value("vector2");
    }

    return Wrap();
}

Wrap
wrapOf(const std::string& target,
       const OutputPortDescriptor& output)
{
    if (target == kShaderTargetMaterialX) {
        return mtlxWrap(output);
    }
    if (target == kShaderTargetCycles) {
        return cyclesWrap(output);
    }
    if (target == kShaderTargetMoonRay) {
        return moonRayWrap(output);
    }

    return (target == kShaderTargetPreview) ? previewWrap(output) : Wrap();
}

// The MaterialX type of a Parameter's interface input of type, empty for one with no picture.
std::string
mtlxTypeOf(const PXR_NS::SdfValueTypeName& type)
{
    if (type == PXR_NS::SdfValueTypeNames->Color3f) {
        return "color3";
    }
    if (type == PXR_NS::SdfValueTypeNames->Color4f) {
        return "color4";
    }
    if (type == PXR_NS::SdfValueTypeNames->Float) {
        return "float";
    }
    if (type == PXR_NS::SdfValueTypeNames->Int) {
        return "integer";
    }
    if (type == PXR_NS::SdfValueTypeNames->Bool) {
        return "boolean";
    }
    if (type == PXR_NS::SdfValueTypeNames->Float2) {
        return "vector2";
    }
    if (type == PXR_NS::SdfValueTypeNames->Float4) {
        return "vector4";
    }
    if (type.GetType() == PXR_NS::SdfValueTypeNames->Float3.GetType()) {
        return "vector3";
    }

    return std::string();
}

// The target whose nodes node is: MaterialX before a native target, as MaterialX nodes are drawn by any renderer.
std::string
targetOf(const NetworkPorts& node,
         const OutputPortDescriptor* output)
{
    const std::vector<std::string>& targets = (output && !output->targets.empty()) ? output->targets : node.getPortTargets();

    for (const char* target : { kShaderTargetMaterialX, kShaderTargetCycles, kShaderTargetMoonRay, kShaderTargetPreview }) {
        if (std::find(targets.begin(), targets.end(), target) != targets.end()) {
            return target;
        }
    }

    return std::string();
}

RendererEnum
rendererOf(const std::string& target,
           RendererEnum asked)
{
    if (target == kShaderTargetCycles) {
        return eRendererCycles;
    }
    if (target == kShaderTargetMoonRay) {
        return eRendererMoonRay;
    }

    return (target == kShaderTargetPreview) ? eRendererStorm : asked;
}

const ShaderTerminal*
findTerminal(const std::string& target,
             const std::string& output)
{
    for (const ShaderTerminal& terminal : shaderOutputTerminals()) {
        if ((terminal.target == target) && (terminal.output == output)) {
            return &terminal;
        }
    }

    return NULL;
}

void
noPicture(NodeView* view,
          const std::string& message)
{
    view->kind = eViewKindNoPicture;
    view->negativePass = false;
    view->message = message;
}

// Authors the wrapper shaders of one view under the wrapper scope of a material.
class WrapperAuthor {
public:
    WrapperAuthor(const PXR_NS::UsdStageRefPtr& stage,
                  const PXR_NS::UsdShadeMaterial& material,
                  const PXR_NS::SdfPath& materialPath)
        : _stage(stage)
        , _material(material)
        , _scope(materialPath.IsEmpty() ? PXR_NS::SdfPath() : materialPath.AppendChild(PXR_NS::TfToken(kWrapperScope)))
    {
    }

    /**
     * @brief Authors the wrapper of wrap for target around source, the viewed output, and connects
     * the material's surface terminal of target to it. scale multiplies a value where the renderer
     * needs a negative pass, and is ignored elsewhere.
     **/
    bool author(const std::string& target,
                RendererEnum renderer,
                const Wrap& wrap,
                const PXR_NS::UsdShadeConnectionSourceInfo& source,
                const PXR_NS::SdfValueTypeName& sourceType,
                float scale,
                std::string* errorMessage)
    {
        const bool previewVector2 = (wrap.wrap == eWrapValue) && (target == kShaderTargetPreview) && (wrap.convert == "vector2");
        const std::string terminalTarget = previewVector2 ? std::string(kShaderTargetMaterialX) : target;
        const ShaderTerminal* terminal = findTerminal(terminalTarget, "surface");
        if (!terminal) {
            *errorMessage = "The target " + terminalTarget + " has no surface terminal";

            return false;
        }
        PXR_NS::UsdShadeConnectionSourceInfo surface = source;
        bool authored = true;
        if (wrap.wrap == eWrapSurface) {
            authored = plainSurface(wrap.closureInput, source, &surface);
        } else if (wrap.wrap == eWrapValue) {
            if (previewVector2) {
                authored = previewVector2Value(renderer, source, &surface);
            } else if (target == kShaderTargetMaterialX) {
                authored = mtlxValue(renderer, wrap.convert, source, sourceType, scale, &surface);
            } else if (target == kShaderTargetCycles) {
                authored = cyclesValue(wrap.convert, source, &surface);
            } else if (target == kShaderTargetMoonRay) {
                authored = moonRayValue(source, scale, &surface);
            } else {
                authored = previewValue(source, &surface);
            }
        }
        if (!authored) {
            *errorMessage = "Could not author the view of " + _material.GetPath().GetString();

            return false;
        }

        return ShaderAuthoring::connectTerminal(_material, *terminal, surface, errorMessage);
    }

private:
    PXR_NS::UsdShadeShader define(const std::string& name,
                                  const std::string& shaderId)
    {
        if (!_stage->GetPrimAtPath(_scope)) {
            _stage->DefinePrim(_scope, PXR_NS::TfToken("Scope"));
        }
        PXR_NS::UsdShadeShader shader = PXR_NS::UsdShadeShader::Define(_stage, _scope.AppendChild(PXR_NS::TfToken(name)));
        if (shader) {
            shader.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken(shaderId)));
        }

        return shader;
    }

    // A native node of pluginId, with the info:id its manifest gives it.
    PXR_NS::UsdShadeShader defineNative(const std::string& name,
                                        const std::string& pluginId,
                                        const NetworkNodeLayout** layout)
    {
        *layout = NetworkNode::findLayout(pluginId);

        return *layout ? define(name, (*layout)->getShaderId()) : PXR_NS::UsdShadeShader();
    }

    // The input attribute of a native node of layout, of the type the graph's nodes author it with.
    static PXR_NS::UsdShadeInput nativeInput(PXR_NS::UsdShadeShader& shader,
                                             const NetworkNodeLayout& layout,
                                             const std::string& attribute)
    {
        for (const NetworkAttribute& candidate : layout.attributes) {
            if (candidate.name == attribute) {
                return shader.CreateInput(PXR_NS::TfToken(attribute), ShaderAuthoring::shaderInputType(candidate));
            }
        }

        return PXR_NS::UsdShadeInput();
    }

    static bool setNativeChoice(PXR_NS::UsdShadeShader& shader,
                                const NetworkNodeLayout& layout,
                                const std::string& attribute,
                                const std::string& choice)
    {
        for (const NetworkAttribute& candidate : layout.attributes) {
            if (candidate.name != attribute) {
                continue;
            }
            for (const NetworkChoice& option : candidate.choices) {
                if (option.id == choice) {
                    const PXR_NS::SdfValueTypeName type = ShaderAuthoring::inputValueType(candidate);
                    const PXR_NS::UsdShadeInput input = shader.CreateInput(PXR_NS::TfToken(attribute), type);

                    return input && input.Set(ShaderAuthoring::choiceValue(type, option));
                }
            }
        }

        return false;
    }

    static bool output(PXR_NS::UsdShadeShader& shader,
                       const std::string& name,
                       const std::string& type,
                       PXR_NS::UsdShadeConnectionSourceInfo* out)
    {
        const PXR_NS::UsdShadeOutput created = shader.CreateOutput(PXR_NS::TfToken(name), ShaderAuthoring::portValueType(type));
        if (!created) {
            return false;
        }
        *out = PXR_NS::UsdShadeConnectionSourceInfo(created);

        return true;
    }

    bool plainSurface(const std::string& closureInput,
                      const PXR_NS::UsdShadeConnectionSourceInfo& source,
                      PXR_NS::UsdShadeConnectionSourceInfo* out)
    {
        PXR_NS::UsdShadeShader surface = define("surface", "ND_surface");
        if (!surface) {
            return false;
        }
        const PXR_NS::UsdShadeInput closure = surface.CreateInput(PXR_NS::TfToken(closureInput), ShaderAuthoring::portValueType((closureInput == "bsdf") ? "BSDF" : "EDF"));

        return closure && closure.ConnectToSource(source) && output(surface, "out", "surfaceshader", out);
    }

    bool mtlxValue(RendererEnum renderer,
                   const std::string& convert,
                   const PXR_NS::UsdShadeConnectionSourceInfo& source,
                   const PXR_NS::SdfValueTypeName& sourceType,
                   float scale,
                   PXR_NS::UsdShadeConnectionSourceInfo* out)
    {
        PXR_NS::UsdShadeConnectionSourceInfo colour = source;
        if (!convert.empty()) {
            PXR_NS::UsdShadeShader converter = define("convert", "ND_convert_" + convert + "_color3");
            const PXR_NS::UsdShadeInput in = converter ? converter.CreateInput(PXR_NS::TfToken("in"), sourceType) : PXR_NS::UsdShadeInput();
            if (!in || !in.ConnectToSource(source) || !output(converter, "out", "color3", &colour)) {
                return false;
            }
        }
        if (renderer == eRendererMoonRay) {
            PXR_NS::UsdShadeShader multiply = define("scale", "ND_multiply_color3FA");
            const PXR_NS::UsdShadeInput in1 = multiply ? multiply.CreateInput(PXR_NS::TfToken("in1"), PXR_NS::SdfValueTypeNames->Color3f) : PXR_NS::UsdShadeInput();
            const PXR_NS::UsdShadeInput in2 = multiply ? multiply.CreateInput(PXR_NS::TfToken("in2"), PXR_NS::SdfValueTypeNames->Float) : PXR_NS::UsdShadeInput();
            if (!in1 || !in2 || !in1.ConnectToSource(colour) || !in2.Set(scale) || !output(multiply, "out", "color3", &colour)) {
                return false;
            }
        }
        if (renderer == eRendererStorm) {
            // Storm's MaterialX code assigns the environment uniforms in every shader, but MaterialX
            // declares them only for lit surfaces, so a surface_unlit fails to compile. A surface with
            // only an emission is lit-classified and shows the emission alone.
            PXR_NS::UsdShadeShader edf = define("emission", "ND_uniform_edf");
            const PXR_NS::UsdShadeInput edfColour = edf ? edf.CreateInput(PXR_NS::TfToken("color"), PXR_NS::SdfValueTypeNames->Color3f) : PXR_NS::UsdShadeInput();
            PXR_NS::UsdShadeConnectionSourceInfo emitted;
            if (!edfColour || !edfColour.ConnectToSource(colour) || !output(edf, "out", "EDF", &emitted)) {
                return false;
            }

            return plainSurface("edf", emitted, out);
        }
        PXR_NS::UsdShadeShader unlit = define("surface", "ND_surface_unlit");
        const PXR_NS::UsdShadeInput emission = unlit ? unlit.CreateInput(PXR_NS::TfToken("emission"), PXR_NS::SdfValueTypeNames->Float) : PXR_NS::UsdShadeInput();
        const PXR_NS::UsdShadeInput emissionColour = unlit ? unlit.CreateInput(PXR_NS::TfToken("emission_color"), PXR_NS::SdfValueTypeNames->Color3f) : PXR_NS::UsdShadeInput();

        return emission && emissionColour && emission.Set(1.f) && emissionColour.ConnectToSource(colour) && output(unlit, "out", "surfaceshader", out);
    }

    bool cyclesValue(const std::string& convert,
                     const PXR_NS::UsdShadeConnectionSourceInfo& source,
                     PXR_NS::UsdShadeConnectionSourceInfo* out)
    {
        PXR_NS::UsdShadeConnectionSourceInfo colour = source;
        const NetworkNodeLayout* layout = NULL;
        if (convert == "float") {
            PXR_NS::UsdShadeShader grey = defineNative("grey", "cycles_combine_color", &layout);
            if (!grey) {
                return false;
            }
            for (const char* channel : { "r", "g", "b" }) {
                const PXR_NS::UsdShadeInput input = nativeInput(grey, *layout, channel);
                if (!input || !input.ConnectToSource(source)) {
                    return false;
                }
            }
            if (!output(grey, "color", "color", &colour)) {
                return false;
            }
        }
        PXR_NS::UsdShadeShader emission = defineNative("surface", "cycles_emission", &layout);
        if (!emission) {
            return false;
        }
        const PXR_NS::UsdShadeInput strength = nativeInput(emission, *layout, "strength");
        const PXR_NS::UsdShadeInput colourInput = nativeInput(emission, *layout, "color");

        return strength && colourInput && strength.Set(1.f) && colourInput.ConnectToSource(colour) && output(emission, "emission", "closure", out);
    }

    // DwaBase floors emission at 0, so the value goes through an OpMap that scale negates.
    bool moonRayValue(const PXR_NS::UsdShadeConnectionSourceInfo& source,
                      float scale,
                      PXR_NS::UsdShadeConnectionSourceInfo* out)
    {
        const NetworkNodeLayout* layout = NULL;
        PXR_NS::UsdShadeShader multiply = defineNative("scale", "OpMap", &layout);
        if (!multiply || !setNativeChoice(multiply, *layout, "operation", "multiply")) {
            return false;
        }
        const PXR_NS::UsdShadeInput op1 = nativeInput(multiply, *layout, "op1");
        const PXR_NS::UsdShadeInput op2 = nativeInput(multiply, *layout, "op2");
        PXR_NS::UsdShadeConnectionSourceInfo scaled;
        if (!op1 || !op2 || !op1.ConnectToSource(source) || !op2.Set(PXR_NS::GfVec3f(scale)) || !output(multiply, "out", "Map", &scaled)) {
            return false;
        }
        PXR_NS::UsdShadeShader emissive = defineNative("surface", "DwaEmissiveMaterial", &layout);
        const PXR_NS::UsdShadeInput emission = emissive ? nativeInput(emissive, *layout, "emission") : PXR_NS::UsdShadeInput();

        return emission && emission.ConnectToSource(scaled) && output(emissive, "out", "Material", out);
    }

    bool previewValue(const PXR_NS::UsdShadeConnectionSourceInfo& source,
                      PXR_NS::UsdShadeConnectionSourceInfo* out)
    {
        const NetworkNodeLayout* layout = NULL;
        PXR_NS::UsdShadeShader surface = defineNative("surface", "preview_UsdPreviewSurface", &layout);
        if (!surface) {
            return false;
        }
        const PXR_NS::UsdShadeInput diffuse = nativeInput(surface, *layout, "diffuseColor");
        const PXR_NS::UsdShadeInput emissive = nativeInput(surface, *layout, "emissiveColor");

        return diffuse && emissive && diffuse.Set(PXR_NS::GfVec3f(0.f)) && emissive.ConnectToSource(source) && output(surface, "surface", "terminal", out);
    }

    /**
     * @brief Gives input name of copy, of type, what input originalName of original reads. A
     * shader output or an input of the material stays connected, so a promoted knob still drives
     * it; anything else is copied as a value.
     **/
    bool copyInput(const PXR_NS::UsdShadeShader& original,
                   const std::string& originalName,
                   PXR_NS::UsdShadeShader& copy,
                   const std::string& name,
                   const PXR_NS::SdfValueTypeName& type,
                   bool uniform)
    {
        const PXR_NS::UsdShadeInput from = original.GetInput(PXR_NS::TfToken(originalName));
        const PXR_NS::UsdShadeAttributeVector producing = from ? from.GetValueProducingAttributes() : PXR_NS::UsdShadeAttributeVector();
        if (producing.empty()) {
            return true;
        }
        PXR_NS::UsdShadeInput to = copy.CreateInput(PXR_NS::TfToken(name), type);
        if (!to || (uniform && !to.GetAttr().SetVariability(PXR_NS::SdfVariabilityUniform))) {
            return false;
        }
        const PXR_NS::UsdAttribute& attribute = producing.front();
        if (PXR_NS::UsdShadeOutput::IsOutput(attribute)) {
            return to.ConnectToSource(PXR_NS::UsdShadeOutput(attribute));
        }
        if (PXR_NS::UsdShadeInput::IsInput(attribute) && (attribute.GetPrim() == _material.GetPrim())) {
            return to.ConnectToSource(PXR_NS::UsdShadeInput(attribute));
        }
        PXR_NS::VtValue value;
        if (!attribute.Get(&value)) {
            return true;
        }
        if (value.IsHolding<PXR_NS::TfToken>() && (type == PXR_NS::SdfValueTypeNames->String)) {
            value = PXR_NS::VtValue(value.UncheckedGet<PXR_NS::TfToken>().GetString());
        }
        const PXR_NS::VtValue cast = PXR_NS::VtValue::CastToTypeid(value, type.GetType().GetTypeid());

        return !cast.IsEmpty() && to.Set(cast);
    }

    /**
     * @brief Storm's Preview shaders cannot turn a float2 into a colour, so the viewed Preview
     * UsdPrimvarReader_float2 is copied as a MaterialX geompropvalue, which the MaterialX value
     * wrapper then shows. The Preview reader is left unconnected. ND_UsdPrimvarReader_vector2 is
     * no copy for Storm: it is a nodegraph around a geompropvalue whose geomprop is an interface
     * input, and MaterialX's GLSL generator cannot bind a primvar it gets no value for.
     **/
    bool previewVector2Value(RendererEnum renderer,
                             const PXR_NS::UsdShadeConnectionSourceInfo& source,
                             PXR_NS::UsdShadeConnectionSourceInfo* out)
    {
        PXR_NS::UsdShadeShader original;
        const PXR_NS::UsdShadeOutput viewed = source.source.GetOutput(source.sourceName);
        // An output of a shader has no connection to follow, so only a NodeGraph's is traced.
        if (viewed && !source.source.IsContainer()) {
            original = PXR_NS::UsdShadeShader(source.source.GetPrim());
        } else {
            const PXR_NS::UsdShadeAttributeVector producing = viewed ? viewed.GetValueProducingAttributes(true) : PXR_NS::UsdShadeAttributeVector();
            if (!producing.empty()) {
                original = PXR_NS::UsdShadeShader(producing.front().GetPrim());
            }
        }
        PXR_NS::TfToken id;
        if (!original || !original.GetShaderId(&id) || (id != PXR_NS::TfToken("UsdPrimvarReader_float2"))) {
            return false;
        }
        PXR_NS::UsdShadeShader reader = define("primvar", "ND_geompropvalue_vector2");
        PXR_NS::UsdShadeConnectionSourceInfo read;
        if (!reader || !copyInput(original, "varname", reader, "geomprop", PXR_NS::SdfValueTypeNames->String, true)
            || !copyInput(original, "fallback", reader, "default", PXR_NS::SdfValueTypeNames->Float2, false) || !output(reader, "out", "vector2", &read)) {
            return false;
        }

        return mtlxValue(renderer, "vector2", read, PXR_NS::SdfValueTypeNames->Float2, 1.f, out);
    }

    const PXR_NS::UsdStageRefPtr _stage;
    const PXR_NS::UsdShadeMaterial _material;
    const PXR_NS::SdfPath _scope;
};

// The Output node output's view: the surface terminal named by port, the first connected for an empty port.
bool
authorOutputView(const NodePtr& node,
                 const NetworkNode& network,
                 const std::string& port,
                 RendererEnum renderer,
                 const PXR_NS::UsdStageRefPtr& stage,
                 const PXR_NS::UsdShadeMaterial& material,
                 ShaderAuthoring::MaterialNetworkAuthor& author,
                 NodeView* view,
                 std::string* errorMessage)
{
    const ShaderTerminal* chosen = NULL;
    for (const ShaderTerminal& terminal : shaderOutputTerminals()) {
        const bool named = port.empty() ? (terminal.output == "surface") && ShaderAuthoring::realSource(node, ShaderAuthoring::portInput(network, terminal.port))
                                        : (terminal.port == port);
        if (named) {
            chosen = &terminal;
            break;
        }
    }
    if (!chosen) {
        noPicture(view, port.empty() ? "No surface is connected to the Output node." : "The Output node has no terminal " + port + ".");

        return true;
    }
    view->target = chosen->target;
    view->renderer = rendererOf(chosen->target, renderer);
    view->output = chosen->port;
    view->type = chosen->output;
    if (chosen->output != "surface") {
        noPicture(view, "The terminal " + chosen->port + " has no picture: only surfaces are viewed.");

        return true;
    }
    // The surface, then the displacement of its renderer.
    const ShaderTerminal* const terminals[] = { chosen, findTerminal(chosen->target, "displacement") };
    for (const ShaderTerminal* terminal : terminals) {
        const NodePtr upstream = terminal ? ShaderAuthoring::realSource(node, ShaderAuthoring::portInput(network, terminal->port)) : NodePtr();
        PXR_NS::UsdShadeConnectionSourceInfo source;
        bool connected = false;
        if (upstream && !author.authorSource(upstream, network.getOutputForInput(terminal->port), terminal->target, author.targetScope(terminal->target), &source, &connected, errorMessage)) {
            return false;
        }
        if (!connected && (terminal == chosen)) {
            noPicture(view, "No shader is connected to the terminal " + chosen->port + ".");

            return true;
        }
        if (connected && stage && !ShaderAuthoring::connectTerminal(material, *terminal, source, errorMessage)) {
            return false;
        }
    }
    view->kind = eViewKindLit;

    return author.authorSettings(network, errorMessage);
} // authorOutputView

/**
 * @brief Connects an explicit texcoord node to every input of a MaterialX shader under materialPath
 * that is left to a texcoord default geometric property. Storm adds the texcoord primvar to a
 * material only for a texcoord node in its network, so such an input reads 0 there otherwise.
 **/
bool
connectDefaultTexcoords(const PXR_NS::UsdStageRefPtr& stage,
                        const PXR_NS::SdfPath& materialPath,
                        std::string* errorMessage)
{
    const PXR_NS::UsdPrim material = stage->GetPrimAtPath(materialPath);
    if (!material) {
        return true;
    }
    std::vector<PXR_NS::UsdShadeShader> shaders;
    for (const PXR_NS::UsdPrim& prim : material.GetDescendants()) {
        if (prim.IsA<PXR_NS::UsdShadeShader>()) {
            shaders.push_back(PXR_NS::UsdShadeShader(prim));
        }
    }
    const MtlxLibrary& library = MtlxLibrary::standard();
    std::map<std::string, PXR_NS::UsdShadeOutput> texcoords;
    for (PXR_NS::UsdShadeShader& shader : shaders) {
        PXR_NS::TfToken id;
        const MaterialX::NodeDefPtr nodeDef = shader.GetShaderId(&id) ? library.nodeDef(id.GetString()) : MaterialX::NodeDefPtr();
        if (!nodeDef) {
            continue;
        }
        for (const MaterialX::InputPtr& input : nodeDef->getActiveInputs()) {
            const std::string& prop = input->getDefaultGeomPropString();
            const std::string& type = input->getType();
            if (prop.empty() || ((type != "vector2") && (type != "vector3"))) {
                continue;
            }
            const MaterialX::GeomPropDefPtr def = library.document()->getGeomPropDef(prop);
            if (!def || (def->getGeomProp() != "texcoord")) {
                continue;
            }
            const PXR_NS::TfToken inputName(input->getName());
            PXR_NS::UsdShadeInput authored = shader.GetInput(inputName);
            if (authored && (authored.HasConnectedSource() || authored.GetAttr().HasAuthoredValue())) {
                continue;
            }
            const PXR_NS::SdfValueTypeName valueType = (type == "vector2") ? PXR_NS::SdfValueTypeNames->Float2 : PXR_NS::SdfValueTypeNames->Float3;
            const int index = def->getIndex().empty() ? 0 : std::atoi(def->getIndex().c_str());
            const PXR_NS::SdfPath scope = shader.GetPath().GetParentPath();
            const std::string name = "__view_texcoord_" + type + "_" + std::to_string(index);
            const std::string key = scope.AppendChild(PXR_NS::TfToken(name)).GetString();
            std::map<std::string, PXR_NS::UsdShadeOutput>::iterator found = texcoords.find(key);
            if (found == texcoords.end()) {
                PXR_NS::UsdShadeShader texcoord = PXR_NS::UsdShadeShader::Define(stage, PXR_NS::SdfPath(key));
                bool defined = texcoord && texcoord.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("ND_texcoord_" + type)));
                if (defined && (index != 0)) {
                    const PXR_NS::UsdShadeInput indexInput = texcoord.CreateInput(PXR_NS::TfToken("index"), PXR_NS::SdfValueTypeNames->Int);
                    defined = indexInput && indexInput.Set(index);
                }
                const PXR_NS::UsdShadeOutput out = defined ? texcoord.CreateOutput(PXR_NS::TfToken("out"), valueType) : PXR_NS::UsdShadeOutput();
                if (!out) {
                    *errorMessage = "Could not author the texture coordinates " + key;

                    return false;
                }
                found = texcoords.emplace(key, out).first;
            }
            if (!authored) {
                authored = shader.CreateInput(inputName, valueType);
            }
            if (!authored || !authored.ConnectToSource(found->second)) {
                *errorMessage = "Could not connect the texture coordinates to " + shader.GetPath().GetString() + "." + input->getName();

                return false;
            }
        }
    }

    return true;
} // connectDefaultTexcoords

bool
authorView(const NodePtr& viewed,
           const std::string& output,
           RendererEnum renderer,
           bool negated,
           const PXR_NS::UsdStageRefPtr& stage,
           const PXR_NS::SdfPath& materialPath,
           const SceneLayerEdit* edit,
           const ShaderAuthoring::InputTextures& textures,
           NodeView* view,
           std::vector<std::string>* warnings,
           std::string* errorMessage,
           ShaderAuthoring::InputTextures* recorded)
{
    *view = NodeView();
    view->renderer = renderer;
    view->output = output;

    PXR_NS::UsdShadeMaterial material;
    if (stage) {
        material = PXR_NS::UsdShadeMaterial::Define(stage, materialPath);
        if (!material) {
            *errorMessage = "Could not author the material " + materialPath.GetString();

            return false;
        }
    }
    const NodePtr node = ShaderAuthoring::skipDots(viewed);
    // Held, as the material is authored on scene workers while the main thread may destroy node.
    const EffectInstancePtr effect = node ? node->getEffectInstance() : EffectInstancePtr();
    if (!effect) {
        noPicture(view, "No node is viewed.");

        return true;
    }
    const std::string name = node->getScriptName_mt_safe();
    // A Parameter or node inside Groups reads promotions of the builder around the outermost.
    NodeCollectionPtr group = node->getGroup();
    for (const NetworkGroup* enclosing = NetworkGroup::enclosingGroupOf(node); enclosing; enclosing = NetworkGroup::enclosingGroupOf(enclosing->getNode())) {
        group = enclosing->getNode()->getGroup();
    }
    ShaderAuthoring::MaterialNetworkAuthor author(stage, material, materialPath, edit, dynamic_cast<const KnobHolder*>(group.get()), textures, warnings, recorded);
    const float scale = negated ? -1.f : 1.f;
    WrapperAuthor wrappers(stage, material, materialPath);

    if (dynamic_cast<const ShaderParameter*>(effect.get())) {
        view->target = kShaderTargetMaterialX;
        PXR_NS::UsdShadeInput input;
        PXR_NS::SdfValueTypeName type;
        bool authored = false;
        if (!author.authorParameterInput(node, &input, &type, &authored, errorMessage)) {
            return false;
        }
        const std::string mtlxType = type ? mtlxTypeOf(type) : std::string();
        view->type = type ? type.GetAsToken().GetString() : std::string();
        if (!authored) {
            noPicture(view, "The Parameter " + name + " is not authored.");

            return true;
        }
        if (mtlxType.empty()) {
            noPicture(view, "The Parameter " + name + " is a " + view->type + ", which has no picture.");

            return true;
        }
        view->kind = eViewKindUnlit;
        view->negativePass = (renderer == eRendererMoonRay);
        OutputPortDescriptor descriptor;
        descriptor.type = mtlxType;

        return !stage || wrappers.author(kShaderTargetMaterialX, renderer, mtlxWrap(descriptor), PXR_NS::UsdShadeConnectionSourceInfo(input), type, scale, errorMessage);
    }
    const NetworkNode* network = dynamic_cast<const NetworkNode*>(effect.get());
    if (network && (node->getPluginID() == PLUGINID_NATRON_SHADEROUTPUT)) {
        return authorOutputView(node, *network, output, renderer, stage, material, author, view, errorMessage);
    }
    const NetworkPorts* ports = dynamic_cast<const NetworkPorts*>(effect.get());
    const OutputPortDescriptor* descriptor = (ports && !output.empty()) ? ports->findOutput(output) : NULL;
    if (ports && !descriptor && !ports->getOutputPorts().empty()) {
        descriptor = &ports->getOutputPorts().front();
    }
    const std::string target = ports ? targetOf(*ports, descriptor) : std::string();
    if (!ports || target.empty()) {
        noPicture(view, "The node " + name + " is not a shader.");

        return true;
    }
    view->target = target;
    view->renderer = rendererOf(target, renderer);
    if (!descriptor) {
        noPicture(view, "The node " + name + " has no output to view.");

        return true;
    }
    view->output = descriptor->name;
    view->type = descriptor->type;
    const Wrap wrap = wrapOf(target, *descriptor);
    if (wrap.wrap == eWrapNone) {
        noPicture(view, "The output " + descriptor->name + " of " + name + " is a " + descriptor->type + ", which has no picture.");

        return true;
    }
    const std::size_t warned = warnings->size();
    PXR_NS::UsdShadeConnectionSourceInfo source;
    bool connected = false;
    if (!author.authorEnclosedSource(node, descriptor->name, ShaderAuthoring::portValueType(descriptor->type), target, &source, &connected, errorMessage)) {
        return false;
    }
    if (!connected) {
        noPicture(view, (warnings->size() > warned) ? warnings->back() : "The node " + name + " is not authored.");

        return true;
    }
    view->kind = (wrap.wrap == eWrapValue) ? eViewKindUnlit : eViewKindLit;
    view->negativePass = (view->kind == eViewKindUnlit) && (view->renderer == eRendererMoonRay);

    return !stage || wrappers.author(target, view->renderer, wrap, source, ShaderAuthoring::portValueType(descriptor->type), scale, errorMessage);
} // authorView

NATRON_NAMESPACE_ANONYMOUS_EXIT

bool
authorNodeView(const NodePtr& viewed,
               const std::string& output,
               RendererEnum renderer,
               bool negated,
               const PXR_NS::UsdStageRefPtr& stage,
               const PXR_NS::SdfPath& materialPath,
               const SceneLayerEdit* edit,
               const ShaderAuthoring::InputTextures& textures,
               NodeView* view,
               std::vector<std::string>* warnings,
               std::string* errorMessage,
               ShaderAuthoring::InputTextures* recorded)
{
    if (!authorView(viewed, output, renderer, negated, stage, materialPath, edit, textures, view, warnings, errorMessage, recorded)) {
        return false;
    }

    return !stage || (view->kind == eViewKindNoPicture) || (view->renderer != eRendererStorm) || connectDefaultTexcoords(stage, materialPath, errorMessage);
}
} // namespace ShaderView

NATRON_NAMESPACE_EXIT
