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

#include "UtilityMaterial.h"

#include <algorithm>
#include <map>
#include <set>

#include <pxr/base/gf/matrix4f.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/tf/pathUtils.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/materialConnectionSchema.h>
#include <pxr/imaging/hd/materialNetworkSchema.h>
#include <pxr/imaging/hd/materialNodeParameterSchema.h>
#include <pxr/imaging/hd/materialNodeSchema.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdr/registry.h>
#include <pxr/usd/sdr/shaderNode.h>

#include "Engine/Nodes/Scene/StormVolumeDefaultMaterial.h"
#include "Engine/Nodes/Scene/USDProject3D.h"
#include "Engine/Nodes/Scene/USDVolumeMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
bool
readFloat(const VtValue& value,
          float* out)
{
    if (value.IsHolding<float>()) {
        *out = value.UncheckedGet<float>();
    } else if (value.IsHolding<double>()) {
        *out = static_cast<float>(value.UncheckedGet<double>());
    } else if (value.IsHolding<int>()) {
        *out = static_cast<float>(value.UncheckedGet<int>());
    } else {
        return false;
    }

    return true;
}

bool
readInt(const VtValue& value,
        int* out)
{
    if (value.IsHolding<int>()) {
        *out = value.UncheckedGet<int>();
    } else if (value.IsHolding<bool>()) {
        *out = value.UncheckedGet<bool>() ? 1 : 0;
    } else if (value.IsHolding<long>()) {
        *out = static_cast<int>(value.UncheckedGet<long>());
    } else if (value.IsHolding<float>()) {
        *out = static_cast<int>(value.UncheckedGet<float>());
    } else {
        return false;
    }

    return true;
}

bool
readVec2(const VtValue& value,
         GfVec2f* out)
{
    if (value.IsHolding<GfVec2f>()) {
        *out = value.UncheckedGet<GfVec2f>();
    } else if (value.IsHolding<GfVec2d>()) {
        *out = GfVec2f(value.UncheckedGet<GfVec2d>());
    } else {
        return false;
    }

    return true;
}

bool
readVec3(const VtValue& value,
         GfVec3f* out)
{
    float scalar = 0.f;

    if (value.IsHolding<GfVec3f>()) {
        *out = value.UncheckedGet<GfVec3f>();
    } else if (value.IsHolding<GfVec3d>()) {
        *out = GfVec3f(value.UncheckedGet<GfVec3d>());
    } else if (readFloat(value, &scalar)) {
        *out = GfVec3f(scalar);
    } else {
        return false;
    }

    return true;
}

bool
readVec4(const VtValue& value,
         GfVec4f* out)
{
    float scalar = 0.f;

    if (value.IsHolding<GfVec4f>()) {
        *out = value.UncheckedGet<GfVec4f>();
    } else if (value.IsHolding<GfVec4d>()) {
        *out = GfVec4f(value.UncheckedGet<GfVec4d>());
    } else if (readFloat(value, &scalar)) {
        *out = GfVec4f(scalar);
    } else {
        return false;
    }

    return true;
}

bool
readMatrix(const VtValue& value,
           GfMatrix4d* out)
{
    if (value.IsHolding<GfMatrix4d>()) {
        *out = value.UncheckedGet<GfMatrix4d>();
    } else if (value.IsHolding<GfMatrix4f>()) {
        *out = GfMatrix4d(value.UncheckedGet<GfMatrix4f>());
    } else {
        return false;
    }

    return true;
}

std::string
readString(const VtValue& value)
{
    if (value.IsHolding<TfToken>()) {
        return value.UncheckedGet<TfToken>().GetString();
    }
    if (value.IsHolding<std::string>()) {
        return value.UncheckedGet<std::string>();
    }

    return std::string();
}

std::string
readAsset(const VtValue& value)
{
    if (value.IsHolding<SdfAssetPath>()) {
        const SdfAssetPath& asset = value.UncheckedGet<SdfAssetPath>();

        return asset.GetResolvedPath().empty() ? asset.GetAssetPath() : asset.GetResolvedPath();
    }

    return readString(value);
}

UtilityTextureRef::Wrap
wrapOf(const std::string& token)
{
    if (token == "clamp") {
        return UtilityTextureRef::eWrapClamp;
    }
    if (token == "repeat") {
        return UtilityTextureRef::eWrapRepeat;
    }
    if (token == "mirror") {
        return UtilityTextureRef::eWrapMirror;
    }
    if (token == "black") {
        return UtilityTextureRef::eWrapBlack;
    }

    return UtilityTextureRef::eWrapUseMetadata;
}

struct InputSpec {
    const char* name;
    UtilityMaterialDesc::Slot slot;
};

const InputSpec kPreviewInputs[] = {
    { "diffuseColor", UtilityMaterialDesc::eSlotDiffuseColor },
    { "emissiveColor", UtilityMaterialDesc::eSlotEmissiveColor },
    { "specularColor", UtilityMaterialDesc::eSlotSpecularColor },
    { "metallic", UtilityMaterialDesc::eSlotMetallic },
    { "roughness", UtilityMaterialDesc::eSlotRoughness },
    { "clearcoat", UtilityMaterialDesc::eSlotClearcoat },
    { "clearcoatRoughness", UtilityMaterialDesc::eSlotClearcoatRoughness },
    { "opacity", UtilityMaterialDesc::eSlotOpacity },
    { "normal", UtilityMaterialDesc::eSlotNormal },
    { "ior", UtilityMaterialDesc::eSlotIor },
};

// The inputs read as constants only, and those the renderer has no use for.
const char* const kPreviewOtherInputs[] = { "useSpecularWorkflow", "opacityThreshold", "opacityMode", "occlusion" };

class NetworkParser {
public:
    explicit NetworkParser(const HdMaterialNetwork2& network)
        : _network(network)
    {
    }

    UtilityMaterialDesc parse()
    {
        const auto terminal = _network.terminals.find(HdMaterialTerminalTokens->surface);
        const HdMaterialNode2* surface = terminal == _network.terminals.end() ? nullptr : node(terminal->second.upstreamNode);

        if (!surface) {
            _desc.kind = UtilityMaterialDesc::eKindUnsupported;
            _desc.unsupportedReason = "no surface shader";

            return _desc;
        }
        if (surface->nodeTypeId == TfToken("UsdPreviewSurface")) {
            parsePreviewSurface(*surface);
            parseDisplacementTerminal();
        } else if (utilityIsProject3DShader(surface->nodeTypeId)) {
            parseProject3D(*surface);
        } else {
            unsupported(surface->nodeTypeId);
        }
        if (_desc.kind == UtilityMaterialDesc::eKindPreviewSurface) {
            std::set<std::string> primvars;

            for (int t : _desc.textures) {
                if (t >= 0) {
                    primvars.insert(_desc.textureRefs[t].primvar);
                }
            }
            if (_desc.displacementTexture) {
                primvars.insert(_desc.displacementTexture->primvar);
            }
            // Meshes carry one texture coordinate set.
            if (primvars.size() > 1) {
                _unsupported.insert("textures reading several texture coordinate primvars (" + TfStringJoin(std::vector<std::string>(primvars.begin(), primvars.end()), ", ") + ")");
            }
        }
        if (!_unsupported.empty()) {
            _desc.kind = UtilityMaterialDesc::eKindUnsupported;
            _desc.unsupportedReason = TfStringJoin(std::vector<std::string>(_unsupported.begin(), _unsupported.end()), ", ");
        }

        return _desc;
    }

private:
    const HdMaterialNode2* node(const SdfPath& path) const
    {
        const auto it = _network.nodes.find(path);

        return it == _network.nodes.end() ? nullptr : &it->second;
    }

    static const VtValue* parameter(const HdMaterialNode2& node,
                                    const char* name)
    {
        const auto it = node.parameters.find(TfToken(name));

        return it == node.parameters.end() ? nullptr : &it->second;
    }

    static const HdMaterialConnection2* connection(const HdMaterialNode2& node,
                                                   const char* name)
    {
        const auto it = node.inputConnections.find(TfToken(name));

        return (it == node.inputConnections.end() || it->second.empty()) ? nullptr : &it->second.front();
    }

    void unsupported(const TfToken& id)
    {
        _unsupported.insert(id.IsEmpty() ? std::string("an unnamed shader") : id.GetString());
    }

    // The primvar a texture's st reads, through a UsdTransform2d when there is one.
    void parseSt(const HdMaterialNode2& texture,
                 UtilityTextureRef* ref)
    {
        const HdMaterialConnection2* st = connection(texture, "st");
        const HdMaterialNode2* upstream = st ? node(st->upstreamNode) : nullptr;

        if (!st) {
            return;
        }
        if (upstream && upstream->nodeTypeId == TfToken("UsdTransform2d")) {
            if (const VtValue* v = parameter(*upstream, "scale")) {
                readVec2(*v, &ref->uvScale);
            }
            if (const VtValue* v = parameter(*upstream, "translation")) {
                readVec2(*v, &ref->uvTranslation);
            }
            if (const VtValue* v = parameter(*upstream, "rotation")) {
                readFloat(*v, &ref->uvRotationDegrees);
            }
            const HdMaterialConnection2* in = connection(*upstream, "in");

            if (!in) {
                return;
            }
            upstream = node(in->upstreamNode);
        }
        if (!upstream || upstream->nodeTypeId != TfToken("UsdPrimvarReader_float2")) {
            unsupported(upstream ? upstream->nodeTypeId : TfToken());

            return;
        }
        if (const VtValue* v = parameter(*upstream, "varname")) {
            const std::string name = readString(*v);

            if (!name.empty()) {
                ref->primvar = name;
            }
        }
    }

    int parseTexture(const HdMaterialNode2& texture,
                     const TfToken& output)
    {
        _desc.textureRefs.push_back(readTexture(texture, output));

        return static_cast<int>(_desc.textureRefs.size()) - 1;
    }

    UtilityTextureRef readTexture(const HdMaterialNode2& texture,
                                  const TfToken& output)
    {
        UtilityTextureRef ref;

        if (const VtValue* v = parameter(texture, "file")) {
            ref.asset = readAsset(*v);
        }
        if (const VtValue* v = parameter(texture, "wrapS")) {
            ref.wrapS = wrapOf(readString(*v));
        }
        if (const VtValue* v = parameter(texture, "wrapT")) {
            ref.wrapT = wrapOf(readString(*v));
        }
        if (const VtValue* v = parameter(texture, "scale")) {
            readVec4(*v, &ref.scale);
        }
        if (const VtValue* v = parameter(texture, "bias")) {
            readVec4(*v, &ref.bias);
        }
        if (const VtValue* v = parameter(texture, "fallback")) {
            readVec4(*v, &ref.fallback);
        }
        // UsdImaging moves sourceColorSpace onto the file parameter, which a legacy network carries
        // as "colorSpace:file".
        const VtValue* colorSpace = parameter(texture, "sourceColorSpace");

        if (!colorSpace) {
            colorSpace = parameter(texture, "colorSpace:file");
        }
        if (colorSpace) {
            const std::string space = readString(*colorSpace);

            ref.colorSpace = space == "raw" ? UtilityTextureRef::eColorSpaceRaw : space == "sRGB" ? UtilityTextureRef::eColorSpaceSRGB
                                                                                                  : UtilityTextureRef::eColorSpaceAuto;
        }
        const std::string name = output.GetString();

        ref.firstChannel = name == "g" ? 1 : name == "b" ? 2
            : name == "a"                                ? 3
                                                         : 0;
        parseSt(texture, &ref);

        return ref;
    }

    void parsePreviewSurface(const HdMaterialNode2& surface)
    {
        for (const InputSpec& input : kPreviewInputs) {
            const HdMaterialConnection2* source = connection(surface, input.name);
            const VtValue* value = parameter(surface, input.name);

            if (source) {
                parseConnectedInput(*source, input.slot);
            } else if (value) {
                setConstant(input.slot, *value);
            }
        }
        int useSpecularWorkflow = 0;

        if (const VtValue* v = parameter(surface, "useSpecularWorkflow")) {
            readInt(*v, &useSpecularWorkflow);
        }
        _desc.useSpecularWorkflow = useSpecularWorkflow != 0;
        if (const VtValue* v = parameter(surface, "opacityThreshold")) {
            readFloat(*v, &_desc.opacityThreshold);
        }
        if (const VtValue* v = parameter(surface, "opacityMode")) {
            _desc.opacityPresence = v->IsHolding<TfToken>() && v->UncheckedGet<TfToken>() == TfToken("presence");
        }
        for (const auto& entry : surface.inputConnections) {
            const std::string& name = entry.first.GetString();
            // Displacement is read from its terminal, not from the surface shader.
            const bool known = name == "displacement" || std::any_of(std::begin(kPreviewInputs), std::end(kPreviewInputs), [&name](const InputSpec& s) { return name == s.name; })
                || std::any_of(std::begin(kPreviewOtherInputs), std::end(kPreviewOtherInputs), [&name](const char* s) { return name == s; });

            if (!known && !entry.second.empty()) {
                const HdMaterialNode2* upstream = node(entry.second.front().upstreamNode);

                unsupported(upstream ? upstream->nodeTypeId : TfToken());
            }
        }
    }

    // Displacement comes from the shader at the displacement terminal only. A surface shader's own
    // displacement input is not read, as in the spec.
    void parseDisplacementTerminal()
    {
        const auto terminal = _network.terminals.find(HdMaterialTerminalTokens->displacement);
        const HdMaterialNode2* shader = terminal == _network.terminals.end() ? nullptr : node(terminal->second.upstreamNode);

        if (!shader) {
            return;
        }
        if (shader->nodeTypeId != TfToken("UsdPreviewSurface")) {
            unsupported(shader->nodeTypeId);

            return;
        }
        const HdMaterialConnection2* source = connection(*shader, "displacement");

        if (source) {
            const HdMaterialNode2* upstream = node(source->upstreamNode);

            if (upstream && upstream->nodeTypeId == TfToken("UsdUVTexture")) {
                _desc.displacementTexture = readTexture(*upstream, source->upstreamOutputName);
            } else if (upstream) {
                unsupported(upstream->nodeTypeId);
            }
        } else if (const VtValue* v = parameter(*shader, "displacement")) {
            readFloat(*v, &_desc.displacement);
        }
    }

    void parseConnectedInput(const HdMaterialConnection2& source,
                             UtilityMaterialDesc::Slot slot)
    {
        const HdMaterialNode2* upstream = node(source.upstreamNode);

        if (!upstream) {
            return;
        }
        const TfToken& id = upstream->nodeTypeId;

        if (id == TfToken("UsdUVTexture")) {
            _desc.textures[slot] = parseTexture(*upstream, source.upstreamOutputName);

            return;
        }
        if (id == TfToken("UsdPrimvarReader_float3") || id == TfToken("UsdPrimvarReader_float")) {
            const VtValue* varname = parameter(*upstream, "varname");
            const std::string name = varname ? readString(*varname) : std::string();
            const VtValue* authored = parameter(*upstream, "fallback");
            // The reader's own default when no fallback is authored, as UsdPrimvarReader declares it.
            GfVec3f fallback(0.f);

            if (authored) {
                readVec3(*authored, &fallback);
            }
            if (slot == UtilityMaterialDesc::eSlotDiffuseColor && name == "displayColor") {
                _desc.diffuseFromDisplayColor = true;
                _desc.diffuseColor = fallback;
            } else if (slot == UtilityMaterialDesc::eSlotEmissiveColor && name == "displayColor") {
                _desc.emissiveFromDisplayColor = true;
                _desc.emissiveColor = fallback;
            } else if (slot == UtilityMaterialDesc::eSlotOpacity && name == "displayOpacity") {
                _desc.opacityFromDisplayOpacity = true;
                _desc.opacity = fallback[0];
            } else {
                // Only the display primvars reach the kernels; shading any other primvar with its
                // fallback would look plausible and be wrong.
                _unsupported.insert(id.GetString() + " reading " + (name.empty() ? std::string("no primvar") : name));
            }

            return;
        }
        unsupported(id);
    }

    void setConstant(UtilityMaterialDesc::Slot slot,
                     const VtValue& value)
    {
        switch (slot) {
        case UtilityMaterialDesc::eSlotDiffuseColor:
            readVec3(value, &_desc.diffuseColor);
            break;
        case UtilityMaterialDesc::eSlotEmissiveColor:
            readVec3(value, &_desc.emissiveColor);
            break;
        case UtilityMaterialDesc::eSlotSpecularColor:
            readVec3(value, &_desc.specularColor);
            break;
        case UtilityMaterialDesc::eSlotMetallic:
            readFloat(value, &_desc.metallic);
            break;
        case UtilityMaterialDesc::eSlotRoughness:
            readFloat(value, &_desc.roughness);
            break;
        case UtilityMaterialDesc::eSlotClearcoat:
            readFloat(value, &_desc.clearcoat);
            break;
        case UtilityMaterialDesc::eSlotClearcoatRoughness:
            readFloat(value, &_desc.clearcoatRoughness);
            break;
        case UtilityMaterialDesc::eSlotOpacity:
            readFloat(value, &_desc.opacity);
            break;
        case UtilityMaterialDesc::eSlotIor:
            readFloat(value, &_desc.ior);
            break;
        case UtilityMaterialDesc::eSlotNormal:
            readVec3(value, &_desc.normal);
            break;
        default:
            break;
        }
    }

    void parseProject3D(const HdMaterialNode2& surface)
    {
        UtilityProjection& p = _desc.projection;

        _desc.kind = UtilityMaterialDesc::eKindProject3D;
        if (const VtValue* v = parameter(surface, kUSDProject3DInputWorldToProjector)) {
            readMatrix(*v, &p.worldToProjector);
        }
        if (const VtValue* v = parameter(surface, kUSDProject3DInputGeometryFrame)) {
            readMatrix(*v, &p.geometryFrame);
        }
        if (const VtValue* v = parameter(surface, kUSDProject3DInputPlateTransform)) {
            readVec4(*v, &p.plateTransform);
        }
        if (const VtValue* v = parameter(surface, kUSDProject3DInputProjectorOrigin)) {
            readVec4(*v, &p.projectorOrigin);
        }
        const std::pair<const char*, int*> ints[] = {
            { kUSDProject3DInputProjectionSpace, &p.projectionSpace },
            { "projectOn", &p.projectOn },
            { "crop", &p.crop },
            { "clip", &p.clip },
            { "outside", &p.outside },
        };
        for (const auto& entry : ints) {
            if (const VtValue* v = parameter(surface, entry.first)) {
                readInt(*v, entry.second);
            }
        }
        const HdMaterialConnection2* plate = connection(surface, "plate");
        const HdMaterialNode2* texture = plate ? node(plate->upstreamNode) : nullptr;

        if (texture && texture->nodeTypeId == TfToken("UsdUVTexture")) {
            p.plate = parseTexture(*texture, plate->upstreamOutputName);
        } else if (texture) {
            unsupported(texture->nodeTypeId);
        }
    }

    const HdMaterialNetwork2& _network;
    UtilityMaterialDesc _desc;
    std::set<std::string> _unsupported;
};

bool
sameResource(const VtValue& a,
             const VtValue& b)
{
    if (a.IsHolding<HdMaterialNetworkMap>() && b.IsHolding<HdMaterialNetworkMap>()) {
        return a.UncheckedGet<HdMaterialNetworkMap>() == b.UncheckedGet<HdMaterialNetworkMap>();
    }

    return a.IsEmpty() && b.IsEmpty();
}

// Picks the node identifier as the scene delegate does for a single render context.
TfToken
nodeIdentifier(const HdMaterialNodeSchema& node,
               const TfToken& renderContext)
{
    TfToken id;

    if (const HdTokenDataSourceHandle ds = node.GetNodeIdentifier()) {
        id = ds->GetTypedValue(0.f);
    }
    if (!renderContext.IsEmpty() || id.IsEmpty()) {
        if (const HdContainerDataSourceHandle ids = node.GetRenderContextNodeIdentifiers()) {
            if (const HdTokenDataSourceHandle ds = HdTokenDataSource::Cast(ids->Get(renderContext))) {
                const TfToken contextId = ds->GetTypedValue(0.f);

                if (!contextId.IsEmpty()) {
                    id = contextId;
                }
            }
        }
    }

    return id;
}

void
addUpstreamNodes(const SdfPath& path,
                 const HdMaterialNodeContainerSchema& nodes,
                 const TfToken& renderContext,
                 HdMaterialNetwork2* network)
{
    if (network->nodes.count(path)) {
        return;
    }
    const HdMaterialNodeSchema schema = nodes.Get(path.GetToken());

    if (!schema.IsDefined()) {
        return;
    }
    HdMaterialNode2& node = network->nodes[path];

    node.nodeTypeId = nodeIdentifier(schema, renderContext);
    if (const HdMaterialNodeParameterContainerSchema parameters = schema.GetParameters()) {
        for (const TfToken& name : parameters.GetNames()) {
            const HdMaterialNodeParameterSchema parameter = parameters.Get(name);

            if (!parameter) {
                continue;
            }
            if (const HdSampledDataSourceHandle value = parameter.GetValue()) {
                node.parameters[name] = value->GetValue(0.f);
            }
            if (const HdTokenDataSourceHandle colorSpace = parameter.GetColorSpace()) {
                const TfToken space = colorSpace->GetTypedValue(0.f);

                if (!space.IsEmpty()) {
                    node.parameters[TfToken(SdfPath::JoinIdentifier(HdMaterialNodeParameterSchemaTokens->colorSpace, name))] = VtValue(space);
                }
            }
        }
    }

    std::map<TfToken, std::vector<HdMaterialConnection2>> inputs;

    if (const HdMaterialConnectionVectorContainerSchema connections = schema.GetInputConnections()) {
        for (const TfToken& name : connections.GetNames()) {
            const HdMaterialConnectionVectorSchema vector = connections.Get(name);

            if (!vector) {
                continue;
            }
            for (size_t i = 0; i < vector.GetNumElements(); ++i) {
                const HdMaterialConnectionSchema connection = vector.GetElement(i);
                const HdTokenDataSourceHandle upstream = connection.GetUpstreamNodePath();
                const HdTokenDataSourceHandle output = connection.GetUpstreamNodeOutputName();

                if (!upstream || !output) {
                    continue;
                }
                const SdfPath upstreamPath(upstream->GetTypedValue(0.f).GetString());

                inputs[name].push_back(HdMaterialConnection2 { upstreamPath, output->GetTypedValue(0.f) });
                addUpstreamNodes(upstreamPath, nodes, renderContext, network);
            }
        }
    }
    node.inputConnections = std::move(inputs);
}
} // anon namespace

HdMaterialNetwork2
utilityVolumeNetwork(const HdSceneIndexBaseRefPtr& sceneIndex,
                     const SdfPath& path)
{
    HdMaterialNetwork2 network;

    if (!sceneIndex) {
        return network;
    }
    const HdMaterialSchema material = HdMaterialSchema::GetFromParent(sceneIndex->GetPrim(path).dataSource);

    if (!material.IsDefined()) {
        return network;
    }
    for (const TfToken& renderContext : { TfToken("glslfx"), HdMaterialSchemaTokens->universalRenderContext }) {
        const HdMaterialNetworkSchema schema = material.GetMaterialNetwork(renderContext);

        if (!schema.IsDefined()) {
            continue;
        }
        const HdMaterialConnectionSchema terminal = schema.GetTerminals().Get(HdMaterialTerminalTokens->volume);
        const HdTokenDataSourceHandle upstream = terminal.IsDefined() ? terminal.GetUpstreamNodePath() : HdTokenDataSourceHandle();
        const HdTokenDataSourceHandle output = terminal.IsDefined() ? terminal.GetUpstreamNodeOutputName() : HdTokenDataSourceHandle();
        const TfToken upstreamPath = upstream ? upstream->GetTypedValue(0.f) : TfToken();

        if (upstreamPath.IsEmpty()) {
            continue;
        }
        network.terminals[HdMaterialTerminalTokens->volume] = HdMaterialConnection2 { SdfPath(upstreamPath.GetString()), output ? output->GetTypedValue(0.f) : TfToken() };
        addUpstreamNodes(SdfPath(upstreamPath.GetString()), schema.GetNodes(), renderContext, &network);

        return network;
    }

    return network;
}

const UtilityMaterialDesc&
UtilityMaterialDesc::fallback()
{
    static const UtilityMaterialDesc desc = []() {
        UtilityMaterialDesc d;

        d.diffuseFromDisplayColor = true;
        d.opacityFromDisplayOpacity = true;

        return d;
    }();

    return desc;
}

std::string
UtilityMaterialDesc::stPrimvar() const
{
    for (int slot = 0; slot < eSlotCount; ++slot) {
        if (textures[slot] >= 0) {
            return textureRefs[textures[slot]].primvar;
        }
    }
    if (displacementTexture) {
        return displacementTexture->primvar;
    }

    return "st";
}

bool
UtilityMaterialDesc::readsTextureCoordinates() const
{
    if (kind != eKindPreviewSurface) {
        return false;
    }

    return std::any_of(std::begin(textures), std::end(textures), [](int t) { return t >= 0; }) || displacementTexture.has_value();
}

UtilityMaterialDesc
utilityMaterialFromNetwork(const HdMaterialNetwork2& network)
{
    return NetworkParser(network).parse();
}

bool
utilityIsProject3DShader(const TfToken& nodeTypeId)
{
    if (nodeTypeId.IsEmpty()) {
        return false;
    }
    const SdrShaderNodeConstPtr node = SdrRegistry::GetInstance().GetShaderNodeByIdentifier(nodeTypeId);

    if (!node) {
        return false;
    }
    for (const std::string& uri : { node->GetResolvedImplementationURI(), node->GetResolvedDefinitionURI() }) {
        if (TfGetBaseName(uri) == kUSDProject3DShaderFile) {
            return true;
        }
    }

    return false;
}

bool
UtilityVolumeMaterialDesc::emits() const
{
    return !emissionField.IsEmpty() && (emissionStrength > 0.f) && (useEmissionRamp || (emissionColor[0] > 0.f) || (emissionColor[1] > 0.f) || (emissionColor[2] > 0.f));
}

bool
UtilityVolumeMaterialDesc::reads(const TfToken& binding) const
{
    return !binding.IsEmpty() && ((binding == densityField) || (emits() && (binding == emissionField)));
}

namespace {
bool
isVolumeShader(const TfToken& nodeTypeId,
               SdrShaderNodeConstPtr* found)
{
    if (nodeTypeId.IsEmpty()) {
        return false;
    }
    const SdrShaderNodeConstPtr node = SdrRegistry::GetInstance().GetShaderNodeByIdentifier(nodeTypeId);

    if (!node) {
        return false;
    }
    for (const std::string& uri : { node->GetResolvedImplementationURI(), node->GetResolvedDefinitionURI() }) {
        if (TfGetBaseName(uri) == kUSDVolumeMaterialShaderFile) {
            *found = node;

            return true;
        }
    }

    return false;
}

// The authored value of the shader's input, else the shader file's default; false when neither reads as one.
template <typename T, typename Reader>
bool
volumeInput(const HdMaterialNode2& shader,
            const SdrShaderNodeConstPtr& node,
            const char* name,
            Reader read,
            T* out)
{
    const TfToken token(name);
    const auto authored = shader.parameters.find(token);

    if ((authored != shader.parameters.end()) && read(authored->second, out)) {
        return true;
    }

    const SdrShaderPropertyConstPtr input = node ? node->GetShaderInput(token) : SdrShaderPropertyConstPtr();

    return input && read(input->GetDefaultValue(), out);
}

// The field the reader connected to the shader's input reads, empty when none is.
TfToken
readerField(const HdMaterialNetwork2& network,
            const HdMaterialNode2& shader,
            const char* input)
{
    static const TfToken kFieldName("fieldname");
    const auto connections = shader.inputConnections.find(TfToken(input));

    if ((connections == shader.inputConnections.end()) || connections->second.empty()) {
        return TfToken();
    }

    const auto reader = network.nodes.find(connections->second.front().upstreamNode);

    if (reader == network.nodes.end()) {
        return TfToken();
    }

    const auto name = reader->second.parameters.find(kFieldName);

    if (name == reader->second.parameters.end()) {
        return TfToken();
    }
    if (name->second.IsHolding<TfToken>()) {
        return name->second.UncheckedGet<TfToken>();
    }
    if (name->second.IsHolding<std::string>()) {
        return TfToken(name->second.UncheckedGet<std::string>());
    }

    return TfToken();
}
} // anon namespace

std::optional<UtilityVolumeMaterialDesc>
utilityVolumeMaterialFromNetwork(const HdMaterialNetwork2& network)
{
    const auto terminal = network.terminals.find(HdMaterialTerminalTokens->volume);

    if (terminal == network.terminals.end()) {
        return std::nullopt;
    }

    const auto shader = network.nodes.find(terminal->second.upstreamNode);
    SdrShaderNodeConstPtr node;

    if ((shader == network.nodes.end()) || !isVolumeShader(shader->second.nodeTypeId, &node)) {
        return std::nullopt;
    }

    UtilityVolumeMaterialDesc desc;

    volumeInput(shader->second, node, kUSDVolumeMaterialParamDensity, readFloat, &desc.density);
    volumeInput(shader->second, node, kUSDVolumeMaterialParamColor, readVec3, &desc.color);
    volumeInput(shader->second, node, kUSDVolumeMaterialParamEmissionStrength, readFloat, &desc.emissionStrength);
    volumeInput(shader->second, node, kUSDVolumeMaterialParamEmissionColor, readVec3, &desc.emissionColor);
    volumeInput(shader->second, node, kUSDVolumeMaterialParamAnisotropy, readFloat, &desc.anisotropy);
    volumeInput(shader->second, node, kUSDVolumeMaterialParamAbsorptionColor, readVec3, &desc.absorptionColor);
    float useRamp = 0.f;

    volumeInput(shader->second, node, kUSDVolumeMaterialStormUseEmissionRamp, readFloat, &useRamp);
    desc.useEmissionRamp = useRamp > 0.5f;
    if (desc.useEmissionRamp) {
        volumeInput(shader->second, node, kUSDVolumeMaterialStormEmissionRangeMin, readFloat, &desc.emissionRangeMin);
        volumeInput(shader->second, node, kUSDVolumeMaterialStormEmissionRangeMax, readFloat, &desc.emissionRangeMax);
        for (int i = 0; i < USDVolumeMaterial::kStormRampStops; ++i) {
            desc.emissionRamp[i] = GfVec3f(1.f);
            volumeInput(shader->second, node, USDVolumeMaterial::getStormRampStopName(i).c_str(), readVec3, &desc.emissionRamp[i]);
        }
    }
    desc.densityField = readerField(network, shader->second, "densityField");
    desc.emissionField = readerField(network, shader->second, "emissionField");

    return desc;
}

UtilityVolumeMaterialDesc
utilityVolumeDefaultMaterial(const std::vector<UtilityVolumeFieldInfo>& fields)
{
    std::vector<StormVolumeDefaultMaterial::Field> storm;

    storm.reserve(fields.size());
    for (const UtilityVolumeFieldInfo& field : fields) {
        StormVolumeDefaultMaterial::Field f;

        f.name = field.name;
        f.dataType = field.dataType;
        storm.push_back(f);
    }

    UtilityVolumeMaterialDesc desc;

    desc.densityField = StormVolumeDefaultMaterial::chooseField(storm);
    desc.emissionField = StormVolumeDefaultMaterial::chooseEmissionField(storm, desc.densityField);
    desc.density = desc.densityField.IsEmpty() ? 0.f : 1.f;
    desc.color = GfVec3f(0.8f);
    if (desc.emissionField.IsEmpty()) {
        desc.emissionStrength = 0.f;
    } else {
        const std::vector<USDVolumeMaterial::RampColor> stops = USDVolumeMaterial::sampleRamp(&USDVolumeMaterial::getFireRampColor, USDVolumeMaterial::kStormRampStops);

        desc.emissionStrength = 1.f;
        desc.useEmissionRamp = true;
        for (std::size_t i = 0; i < stops.size(); ++i) {
            desc.emissionRamp[i] = GfVec3f(stops[i][0], stops[i][1], stops[i][2]);
        }
    }

    return desc;
}

UtilityMaterial::UtilityMaterial(const SdfPath& id)
    : HdMaterial(id)
{
}

UtilityMaterial::~UtilityMaterial()
{
}

HdDirtyBits
UtilityMaterial::GetInitialDirtyBitsMask() const
{
    return HdMaterial::AllDirty;
}

void
UtilityMaterial::Sync(HdSceneDelegate* sceneDelegate,
                      HdRenderParam* renderParam,
                      HdDirtyBits* dirtyBits)
{
    const utilityProfile::Scope syncTimed(utilityProfile::Stage::MaterialSync);
    if (*dirtyBits & (HdMaterial::DirtyResource | HdMaterial::DirtyParams)) {
        VtValue resource;
        HdMaterialNetwork2 volumeNetwork;
        {
            const utilityProfile::Scope pullTimed(utilityProfile::Stage::MaterialResource);

            resource = sceneDelegate->GetMaterialResource(GetId());
            volumeNetwork = utilityVolumeNetwork(sceneDelegate->GetRenderIndex().GetTerminalSceneIndex(), GetId());
        }
        utilityProfile::count(utilityProfile::Counter::MaterialSync);
        static_cast<UtilityRenderParam*>(renderParam)->scene()->countPrimSync();
        // A replaced sublayer dirties every material it authors even when the new layer gives them
        // the old values.
        // Handing the scene the same record again would bump its version and rebuild what the frames keep.
        if (_synced && sameResource(resource, _resource) && (volumeNetwork == _volumeNetwork)) {
            utilityProfile::count(utilityProfile::Counter::MaterialSyncUnchanged);
            *dirtyBits = HdMaterial::Clean;

            return;
        }
        std::shared_ptr<UtilityMaterialDesc> desc = std::make_shared<UtilityMaterialDesc>();

        if (resource.IsHolding<HdMaterialNetworkMap>()) {
            *desc = utilityMaterialFromNetwork(HdConvertToHdMaterialNetwork2(resource.UncheckedGet<HdMaterialNetworkMap>()));
        } else {
            desc->kind = UtilityMaterialDesc::eKindUnsupported;
            desc->unsupportedReason = "no surface shader";
        }
        desc->volumeNetwork = volumeNetwork;
        desc->volume = utilityVolumeMaterialFromNetwork(volumeNetwork);
        const std::string stPrimvar = desc->stPrimvar();

        // Meshes pull the coordinate primvar their material names; they are not dirtied when only
        // the material changes, and Hydra keeps no record of which meshes bind it.
        if (stPrimvar != _stPrimvar) {
            sceneDelegate->GetRenderIndex().GetChangeTracker().MarkAllRprimsDirty(HdChangeTracker::DirtyMaterialId);
        }
        _stPrimvar = stPrimvar;
        static_cast<UtilityRenderParam*>(renderParam)->scene()->setMaterial(GetId(), desc);
        _resource = resource;
        _volumeNetwork = std::move(volumeNetwork);
        _synced = true;
    }
    *dirtyBits = HdMaterial::Clean;
}

void
UtilityMaterial::Finalize(HdRenderParam* renderParam)
{
    static_cast<UtilityRenderParam*>(renderParam)->scene()->removeMaterial(GetId());
}

const std::string&
UtilityMaterial::stPrimvar() const
{
    return _stPrimvar;
}

NATRON_NAMESPACE_EXIT
