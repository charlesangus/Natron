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

#include "USDPreviewSurface.h"

#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/usd/usdShade/udimUtils.h>
#ifdef emit
#define NATRON_USDPREVIEWSURFACE_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hio/image.h>
#ifdef NATRON_USDPREVIEWSURFACE_RESTORE_EMIT
#undef NATRON_USDPREVIEWSURFACE_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_ENTER

namespace {
// The names of the prims the node authors under the material.
const char* const kSurfaceName = "PreviewSurface";
const char* const kReaderName = "TexCoordReader";
const char* const kCyclesSurfaceName = "CyclesSurface";
const char* const kMtlxSurfaceName = "MtlxSurface";
// The layer of an image input a live texture reads.
const char* const kLiveTextureLayer = "rgba";

// How a texture's file input is authored: a fixed path, or a live texture's URI per frame.
typedef std::function<bool(const PXR_NS::UsdAttribute& file)> AuthorFileFunc;

KnobFilePtr
makeTextureKnob(USDPreviewSurface* holder,
                const KnobPagePtr& page,
                const QString& label,
                const char* name,
                const QString& toolTip)
{
    KnobFilePtr knob = AppManager::createKnob<KnobFile>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(toolTip);
    knob->setAnimationEnabled(false);
    // The formats USD's Hio image plugins read, since Storm, not a Natron reader, loads the texture.
    knob->setFileExtensions({ "exr", "tif", "tiff", "tx", "png", "jpg", "jpeg", "tga", "bmp", "hdr", "avif" });
    page->addKnob(knob);

    return knob;
}

KnobDoublePtr
makeUnitKnob(USDPreviewSurface* holder,
             const KnobPagePtr& page,
             const QString& label,
             const char* name,
             const QString& toolTip,
             double defaultValue)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(toolTip);
    knob->setDefaultValue(defaultValue);
    knob->setMinimum(0.);
    knob->setMaximum(1.);
    knob->setDisplayMinimum(0.);
    knob->setDisplayMaximum(1.);
    page->addKnob(knob);

    return knob;
}

KnobColorPtr
makeColorKnob(USDPreviewSurface* holder,
              const KnobPagePtr& page,
              const QString& label,
              const char* name,
              const QString& toolTip,
              double defaultValue)
{
    KnobColorPtr knob = AppManager::createKnob<KnobColor>(holder, label, 3);

    knob->setName(name);
    knob->setHintToolTip(toolTip);
    for (int d = 0; d < 3; ++d) {
        knob->setDefaultValue(defaultValue, d);
    }
    page->addKnob(knob);

    return knob;
}

// The texture shader that feeds a surface input: a UsdUVTexture whose file authorFile authors,
// read at the "st" primvar (through the window transform of live, when it shows one), whose output
// output (rgb or r) is connected to input. Scalar inputs
// and normals read the file's values as they are; colour inputs let the renderer pick the file's
// colour space. A normal map encodes -1..1 in 0..1, which the texture's scale and bias undo.
bool
connectTexture(const PXR_NS::UsdStageRefPtr& stage,
               const PXR_NS::SdfPath& materialPath,
               const PXR_NS::UsdShadeShader& reader,
               const std::string& inputName,
               const AuthorFileFunc& authorFile,
               const SceneLayerEdit& edit,
               const LiveTextureSource* live,
               bool isColor,
               bool isNormal,
               PXR_NS::UsdShadeInput& input)
{
    PXR_NS::UsdShadeShader texture = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(inputName + "Texture")));

    if (!texture || !texture.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdUVTexture")))) {
        return false;
    }
    const PXR_NS::UsdShadeInput fileInput = texture.CreateInput(PXR_NS::TfToken("file"), PXR_NS::SdfValueTypeNames->Asset);
    const PXR_NS::UsdShadeInput st = texture.CreateInput(PXR_NS::TfToken("st"), PXR_NS::SdfValueTypeNames->Float2);
    const PXR_NS::UsdShadeInput colorSpace = texture.CreateInput(PXR_NS::TfToken("sourceColorSpace"), PXR_NS::SdfValueTypeNames->Token);
    const bool isVector = isColor || isNormal;
    const PXR_NS::UsdShadeOutput output = texture.CreateOutput(PXR_NS::TfToken(isVector ? "rgb" : "r"), isVector ? PXR_NS::SdfValueTypeNames->Float3 : PXR_NS::SdfValueTypeNames->Float);
    const PXR_NS::UsdShadeOutput readerOutput = reader.GetOutput(PXR_NS::TfToken("result"));
    if (isNormal) {
        const PXR_NS::UsdShadeInput scale = texture.CreateInput(PXR_NS::TfToken("scale"), PXR_NS::SdfValueTypeNames->Float4);
        const PXR_NS::UsdShadeInput bias = texture.CreateInput(PXR_NS::TfToken("bias"), PXR_NS::SdfValueTypeNames->Float4);
        if (!scale || !scale.Set(PXR_NS::GfVec4f(2.f, 2.f, 2.f, 1.f)) || !bias || !bias.Set(PXR_NS::GfVec4f(-1.f, -1.f, -1.f, 0.f))) {
            return false;
        }
    }

    const bool coordinates = live
        ? SceneNodeAuthoring::connectLiveTextureCoordinates(stage, edit, materialPath.AppendChild(PXR_NS::TfToken(inputName + "Transform")), *live, readerOutput, st)
        : (st && readerOutput && st.ConnectToSource(readerOutput));

    return fileInput && authorFile(fileInput.GetAttr())
        && colorSpace && colorSpace.Set(PXR_NS::TfToken(isColor ? "auto" : "raw"))
        && coordinates
        && output && input.ConnectToSource(output);
}

// The live texture of image input inputNb, or null when it has none. Its node is null too when the
// source was deleted, which still authors the texture.
const LiveTextureSource*
getLiveTexture(const LiveTextureSourceList& liveTextures,
               int inputNb)
{
    if ((inputNb < 0) || (inputNb >= (int)liveTextures.size()) || liveTextures[inputNb].nodeName.empty()) {
        return nullptr;
    }

    return &liveTextures[inputNb];
}

// A colour input whose authored colour a primvar multiplies.
struct PrimvarMultiply {
    std::string inputName;
    std::string primvar;
    bool animated;
    std::function<PXR_NS::GfVec3f(double)> colorAt;
};

// value as the type of target holds it. MaterialX declares the preview surface's tokens as strings,
// except opacityMode, an integer enum whose 1 is presence.
PXR_NS::VtValue
convertValue(const PXR_NS::VtValue& value,
             const PXR_NS::UsdAttribute& target)
{
    if (!value.IsHolding<PXR_NS::TfToken>()) {
        return value;
    }
    const PXR_NS::TfToken& token = value.UncheckedGet<PXR_NS::TfToken>();
    if (target.GetTypeName() == PXR_NS::SdfValueTypeNames->String) {
        return PXR_NS::VtValue(token.GetString());
    }
    if (target.GetTypeName() == PXR_NS::SdfValueTypeNames->Int) {
        return PXR_NS::VtValue(token == PXR_NS::TfToken("presence") ? 1 : 0);
    }

    return value;
}

// Copies the value and time samples of from onto target.
bool
copyValue(const PXR_NS::UsdAttribute& from,
          const PXR_NS::UsdAttribute& target)
{
    std::vector<double> times;
    PXR_NS::VtValue value;

    if (from.GetTimeSamples(&times)) {
        for (double time : times) {
            if (from.Get(&value, time) && !target.Set(convertValue(value, target), time)) {
                return false;
            }
        }
    }

    return !from.Get(&value) || target.Set(convertValue(value, target));
}

// Copies input, its value, time samples and connection, onto a same-named input of target.
bool
copyInput(const PXR_NS::UsdShadeInput& input,
          PXR_NS::UsdShadeShader& target)
{
    PXR_NS::UsdShadeInput copy = target.CreateInput(input.GetBaseName(), input.GetTypeName());
    PXR_NS::UsdShadeConnectableAPI source;
    PXR_NS::TfToken sourceName;
    PXR_NS::UsdShadeAttributeType sourceType;

    if (!copy) {
        return false;
    }
    if (input.GetConnectedSource(&source, &sourceName, &sourceType)) {
        return copy.ConnectToSource(source, sourceName, sourceType);
    }

    return copyValue(input.GetAttr(), copy.GetAttr());
}

// The surface the Cycles delegate reads in place of the universal one: a copy of surface whose
// colour inputs of multiplies go through a Cycles mix node in multiply mode of the primvar's
// colour and what the input had. hdCycles reads the "cycles" render context network before the
// universal one and builds a "cycles_"-prefixed id as the Cycles node it names, so Cycles
// multiplies there; UsdPreviewSurface has no multiply shader, so the universal network stays as
// it is.
bool
authorCyclesSurface(const PXR_NS::UsdStageRefPtr& stage,
                    const PXR_NS::UsdShadeMaterial& material,
                    const PXR_NS::UsdShadeShader& surface,
                    const PXR_NS::SdfPath& materialPath,
                    const SceneLayerEdit& edit,
                    const std::vector<PrimvarMultiply>& multiplies)
{
    PXR_NS::UsdShadeShader cycles = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(kCyclesSurfaceName)));
    const PXR_NS::UsdShadeOutput output = cycles ? cycles.CreateOutput(PXR_NS::TfToken("surface"), PXR_NS::SdfValueTypeNames->Token) : PXR_NS::UsdShadeOutput();

    if (!output || !cycles.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPreviewSurface")))
        || !material.CreateSurfaceOutput(PXR_NS::TfToken("cycles")).ConnectToSource(output)) {
        return false;
    }
    for (const PXR_NS::UsdShadeInput& input : surface.GetInputs(false)) {
        if (!copyInput(input, cycles)) {
            return false;
        }
    }
    for (const PrimvarMultiply& m : multiplies) {
        const PXR_NS::TfToken inputToken(m.inputName);
        PXR_NS::UsdShadeShader reader = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(m.inputName + "Primvar")));
        PXR_NS::UsdShadeShader mix = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(m.inputName + "Multiply")));
        if (!reader || !mix) {
            return false;
        }
        const PXR_NS::UsdShadeInput varname = reader.CreateInput(PXR_NS::TfToken("varname"), PXR_NS::SdfValueTypeNames->String);
        const PXR_NS::UsdShadeOutput readerOutput = reader.CreateOutput(PXR_NS::TfToken("result"), PXR_NS::SdfValueTypeNames->Float3);
        const PXR_NS::UsdShadeInput type = mix.CreateInput(PXR_NS::TfToken("mix_type"), PXR_NS::SdfValueTypeNames->String);
        const PXR_NS::UsdShadeInput fac = mix.CreateInput(PXR_NS::TfToken("fac"), PXR_NS::SdfValueTypeNames->Float);
        const PXR_NS::UsdShadeInput color1 = mix.CreateInput(PXR_NS::TfToken("color1"), PXR_NS::SdfValueTypeNames->Color3f);
        PXR_NS::UsdShadeInput color2 = mix.CreateInput(PXR_NS::TfToken("color2"), PXR_NS::SdfValueTypeNames->Color3f);
        const PXR_NS::UsdShadeOutput mixOutput = mix.CreateOutput(PXR_NS::TfToken("color"), PXR_NS::SdfValueTypeNames->Color3f);
        PXR_NS::UsdShadeInput cyclesInput = cycles.GetInput(inputToken);
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        if (!reader.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPrimvarReader_float3"))) || !varname || !varname.Set(m.primvar) || !readerOutput
            || !mix.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("cycles_mix"))) || !type || !type.Set(std::string("multiply")) || !fac || !fac.Set(1.f)
            || !color1 || !color1.ConnectToSource(readerOutput) || !color2 || !mixOutput || !cyclesInput) {
            return false;
        }
        const bool wired = cyclesInput.GetConnectedSource(&source, &sourceName, &sourceType)
            ? color2.ConnectToSource(source, sourceName, sourceType)
            : SceneNodeAuthoring::authorValue(color2.GetAttr(), edit, m.animated, m.colorAt);
        if (!wired || !cyclesInput.ConnectToSource(mixOutput)) {
            return false;
        }
    }

    return true;
}

// A port of a universal shader and the port of its MaterialX node it maps to.
struct MtlxPort {
    const char* universalName;
    const char* mtlxName;
    PXR_NS::SdfValueTypeName type;
};

// The MaterialX node definition a universal shader maps to, port for port.
struct MtlxNodeMapping {
    const char* mtlxId;
    std::vector<MtlxPort> inputs;
    std::vector<MtlxPort> outputs;
};

bool
getMtlxNodeMapping(const PXR_NS::TfToken& universalId,
                   MtlxNodeMapping* mapping)
{
    const PXR_NS::Sdf_ValueTypeNamesType& types = *PXR_NS::SdfValueTypeNames;

    if (universalId == PXR_NS::TfToken("UsdUVTexture")) {
        *mapping = MtlxNodeMapping {
            "ND_UsdUVTexture_23",
            {
                { "file", "file", types.Asset },
                { "st", "st", types.Float2 },
                { "wrapS", "wrapS", types.String },
                { "wrapT", "wrapT", types.String },
                { "fallback", "fallback", types.Color4f },
                { "scale", "scale", types.Color4f },
                { "bias", "bias", types.Color4f },
            },
            {
                { "rgb", "rgb", types.Color3f },
                { "r", "r", types.Float },
                { "g", "g", types.Float },
                { "b", "b", types.Float },
                { "a", "a", types.Float },
            },
        };

        return true;
    }
    if (universalId == PXR_NS::TfToken("UsdTransform2d")) {
        *mapping = MtlxNodeMapping {
            "ND_UsdTransform2d",
            {
                { "in", "in", types.Float2 },
                { "rotation", "rotation", types.Float },
                { "scale", "scale", types.Float2 },
                { "translation", "translation", types.Float2 },
            },
            { { "result", "out", types.Float2 } },
        };

        return true;
    }
    // Storm's MaterialX path registers the primvars a network reads from its geompropvalue nodes,
    // so the texture coordinates are read by one, not by ND_UsdPrimvarReader_vector2.
    if (universalId == PXR_NS::TfToken("UsdPrimvarReader_float2")) {
        *mapping = MtlxNodeMapping {
            "ND_geompropvalue_vector2",
            {
                { "varname", "geomprop", types.String },
                { "fallback", "default", types.Float2 },
            },
            { { "result", "out", types.Float2 } },
        };

        return true;
    }

    return false;
}

// The MaterialX colour space of the file a universal texture reads, empty for none. "auto" is
// settled here as Hio settles it for the universal network; a live texture is linear.
std::string
getMtlxColorSpace(const PXR_NS::UsdShadeShader& texture)
{
    PXR_NS::TfToken colorSpace;
    PXR_NS::SdfAssetPath file;
    const PXR_NS::UsdShadeInput colorSpaceInput = texture.GetInput(PXR_NS::TfToken("sourceColorSpace"));
    const PXR_NS::UsdShadeInput fileInput = texture.GetInput(PXR_NS::TfToken("file"));

    if (!colorSpaceInput || !colorSpaceInput.Get(&colorSpace) || (colorSpace == PXR_NS::TfToken("raw"))) {
        return std::string();
    }
    if (colorSpace == PXR_NS::TfToken("sRGB")) {
        return "srgb_texture";
    }
    if (!fileInput || !fileInput.GetAttr().Get(&file, PXR_NS::UsdTimeCode::EarliestTime())) {
        return std::string();
    }
    const std::string assetPath = file.GetAssetPath();
    if (assetPath.empty() || (assetPath.compare(0, std::strlen(kLiveTextureScheme ":"), kLiveTextureScheme ":") == 0)) {
        return std::string();
    }

    // Every cook authors the network again, and opening the file each time is synchronous I/O on
    // the evaluating thread; the modification time keeps a file overwritten since from being stale.
    struct Probed {
        std::filesystem::file_time_type modified;
        bool srgb = false;
    };
    static std::mutex probedMutex;
    static std::map<std::string, Probed> probed;
    std::error_code ec;
    std::filesystem::file_time_type modified = std::filesystem::last_write_time(assetPath, ec);
    if (ec) {
        modified = std::filesystem::file_time_type::min();
    }
    {
        std::lock_guard<std::mutex> lock(probedMutex);
        const auto found = probed.find(assetPath);
        if ((found != probed.end()) && (found->second.modified == modified)) {
            return found->second.srgb ? std::string("srgb_texture") : std::string();
        }
    }
    const PXR_NS::HioImageSharedPtr image = PXR_NS::HioImage::OpenForReading(assetPath, 0, 0, PXR_NS::HioImage::SourceColorSpace::Auto, true);
    const bool srgb = image && image->IsColorSpaceSRGB();
    {
        std::lock_guard<std::mutex> lock(probedMutex);
        probed[assetPath] = Probed { modified, srgb };
    }

    return srgb ? std::string("srgb_texture") : std::string();
}

// Builds the MaterialX copy of a universal network, one MaterialX node per universal shader.
class MtlxNetworkBuilder {
public:
    MtlxNetworkBuilder(const PXR_NS::UsdStageRefPtr& stage,
                       const PXR_NS::SdfPath& materialPath)
        : _stage(stage)
        , _materialPath(materialPath)
    {
    }

    // Gives target what input has: its value and time samples, or a connection to the MaterialX
    // copy of the shader output it is connected to.
    bool copyInput(const PXR_NS::UsdShadeInput& input,
                   PXR_NS::UsdShadeInput& target)
    {
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;

        if (!input.GetConnectedSource(&source, &sourceName, &sourceType)) {
            return copyValue(input.GetAttr(), target.GetAttr());
        }
        PXR_NS::UsdShadeOutput output;

        return (sourceType == PXR_NS::UsdShadeAttributeType::Output) && getOutput(PXR_NS::UsdShadeShader(source.GetPrim()), sourceName, &output)
            && target.ConnectToSource(output);
    }

    // The output of the MaterialX copy of shader standing in for its output outputName.
    bool getOutput(const PXR_NS::UsdShadeShader& shader,
                   const PXR_NS::TfToken& outputName,
                   PXR_NS::UsdShadeOutput* output)
    {
        PXR_NS::TfToken universalId;
        MtlxNodeMapping mapping;

        if (!shader || !shader.GetShaderId(&universalId) || !getMtlxNodeMapping(universalId, &mapping)) {
            return false;
        }
        PXR_NS::UsdShadeShader copy;
        if (!getCopy(shader, mapping, &copy)) {
            return false;
        }
        for (const MtlxPort& port : mapping.outputs) {
            if (outputName.GetString() == port.universalName) {
                *output = copy.CreateOutput(PXR_NS::TfToken(port.mtlxName), port.type);

                return bool(*output);
            }
        }

        return false;
    }

private:
    bool getCopy(const PXR_NS::UsdShadeShader& shader,
                 const MtlxNodeMapping& mapping,
                 PXR_NS::UsdShadeShader* copy)
    {
        const std::map<PXR_NS::SdfPath, PXR_NS::UsdShadeShader>::const_iterator found = _copies.find(shader.GetPath());

        if (found != _copies.end()) {
            *copy = found->second;

            return true;
        }
        *copy = PXR_NS::UsdShadeShader::Define(_stage, _materialPath.AppendChild(PXR_NS::TfToken(shader.GetPath().GetName() + "Mtlx")));
        if (!*copy || !copy->CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken(mapping.mtlxId)))) {
            return false;
        }
        _copies[shader.GetPath()] = *copy;
        for (const MtlxPort& port : mapping.inputs) {
            const PXR_NS::UsdShadeInput input = shader.GetInput(PXR_NS::TfToken(port.universalName));
            if (!input) {
                continue;
            }
            PXR_NS::UsdShadeInput target = copy->CreateInput(PXR_NS::TfToken(port.mtlxName), port.type);
            if (!target || !copyInput(input, target)) {
                return false;
            }
        }
        if (mapping.mtlxId == std::string("ND_UsdUVTexture_23")) {
            const std::string colorSpace = getMtlxColorSpace(shader);
            const PXR_NS::UsdShadeInput file = copy->GetInput(PXR_NS::TfToken("file"));
            if (!colorSpace.empty()) {
                if (!file) {
                    return false;
                }
                file.GetAttr().SetColorSpace(PXR_NS::TfToken(colorSpace));
            }
        }

        return true;
    }

    PXR_NS::UsdStageRefPtr _stage;
    PXR_NS::SdfPath _materialPath;
    std::map<PXR_NS::SdfPath, PXR_NS::UsdShadeShader> _copies;
};

// The surface Storm reads in place of the universal one: Storm's render contexts are glslfx and
// mtlx, so a MaterialX copy of surface on the material's mtlx output is what it renders, and
// MaterialX has the multiply UsdPreviewSurface lacks. Each colour input of multiplies is a
// multiply of the primvar's colour and what the input had.
bool
authorMtlxSurface(const PXR_NS::UsdStageRefPtr& stage,
                  const PXR_NS::UsdShadeMaterial& material,
                  const PXR_NS::UsdShadeShader& surface,
                  const PXR_NS::SdfPath& materialPath,
                  const SceneLayerEdit& edit,
                  const std::vector<PrimvarMultiply>& multiplies)
{
    PXR_NS::UsdShadeShader mtlx = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(kMtlxSurfaceName)));
    const PXR_NS::UsdShadeOutput output = mtlx ? mtlx.CreateOutput(PXR_NS::TfToken("out"), PXR_NS::SdfValueTypeNames->Token) : PXR_NS::UsdShadeOutput();

    if (!output || !mtlx.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("ND_UsdPreviewSurface_surfaceshader")))
        || !material.CreateSurfaceOutput(PXR_NS::TfToken("mtlx")).ConnectToSource(output)) {
        return false;
    }
    MtlxNetworkBuilder builder(stage, materialPath);
    for (const PXR_NS::UsdShadeInput& input : surface.GetInputs(false)) {
        const PXR_NS::TfToken name = input.GetBaseName();
        const bool isNormal = (name == PXR_NS::TfToken("normal"));
        const PXR_NS::SdfValueTypeName type = isNormal ? PXR_NS::SdfValueTypeNames->Vector3f
            : (name == PXR_NS::TfToken("opacityMode")) ? PXR_NS::SdfValueTypeNames->Int
                                                       : input.GetTypeName();
        PXR_NS::UsdShadeInput copy = mtlx.CreateInput(name, type);
        if (!copy) {
            return false;
        }
        if (!isNormal || !input.HasConnectedSource()) {
            if (!builder.copyInput(input, copy)) {
                return false;
            }
            continue;
        }
        // The texture's rgb is a color3, the surface's normal a vector3.
        PXR_NS::UsdShadeShader convert = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(name.GetString() + "MtlxConvert")));
        PXR_NS::UsdShadeInput convertInput = convert ? convert.CreateInput(PXR_NS::TfToken("in"), PXR_NS::SdfValueTypeNames->Color3f) : PXR_NS::UsdShadeInput();
        const PXR_NS::UsdShadeOutput convertOutput = convert ? convert.CreateOutput(PXR_NS::TfToken("out"), PXR_NS::SdfValueTypeNames->Vector3f) : PXR_NS::UsdShadeOutput();
        if (!convertInput || !convertOutput || !convert.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("ND_convert_color3_vector3")))
            || !builder.copyInput(input, convertInput) || !copy.ConnectToSource(convertOutput)) {
            return false;
        }
    }
    for (const PrimvarMultiply& m : multiplies) {
        PXR_NS::UsdShadeShader reader = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(m.inputName + "MtlxPrimvar")));
        PXR_NS::UsdShadeShader multiply = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(m.inputName + "MtlxMultiply")));
        if (!reader || !multiply) {
            return false;
        }
        const PXR_NS::UsdShadeInput geomprop = reader.CreateInput(PXR_NS::TfToken("geomprop"), PXR_NS::SdfValueTypeNames->String);
        const PXR_NS::UsdShadeOutput readerOutput = reader.CreateOutput(PXR_NS::TfToken("out"), PXR_NS::SdfValueTypeNames->Color3f);
        const PXR_NS::UsdShadeInput in1 = multiply.CreateInput(PXR_NS::TfToken("in1"), PXR_NS::SdfValueTypeNames->Color3f);
        PXR_NS::UsdShadeInput in2 = multiply.CreateInput(PXR_NS::TfToken("in2"), PXR_NS::SdfValueTypeNames->Color3f);
        const PXR_NS::UsdShadeOutput multiplyOutput = multiply.CreateOutput(PXR_NS::TfToken("out"), PXR_NS::SdfValueTypeNames->Color3f);
        PXR_NS::UsdShadeInput mtlxInput = mtlx.GetInput(PXR_NS::TfToken(m.inputName));
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        if (!reader.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("ND_geompropvalue_color3"))) || !geomprop || !geomprop.Set(m.primvar) || !readerOutput
            || !multiply.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("ND_multiply_color3"))) || !in1 || !in1.ConnectToSource(readerOutput)
            || !in2 || !multiplyOutput || !mtlxInput) {
            return false;
        }
        const bool wired = mtlxInput.GetConnectedSource(&source, &sourceName, &sourceType)
            ? in2.ConnectToSource(source, sourceName, sourceType)
            : SceneNodeAuthoring::authorValue(in2.GetAttr(), edit, m.animated, m.colorAt);
        if (!wired || !mtlxInput.ConnectToSource(multiplyOutput)) {
            return false;
        }
    }

    return true;
} // authorMtlxSurface
} // anonymous namespace

USDPreviewSurface::USDPreviewSurface(NodePtr node)
    : NativeEffectBase(node)
{
}

USDPreviewSurface::~USDPreviewSurface()
{
}

const NodeSpec*
USDPreviewSurface::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDPreviewSurface::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_primPath.lock(), getSceneNodeDefaultPrimPath(this, "Material"));
}

void
USDPreviewSurface::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _primPath = createScenePrimPathKnob(this, page, getSceneNodeDefaultPrimPath(this, "Material"),
                                        tr("The path of the material prim the node authors. Its shaders are authored under it."));

    _diffuseColor = makeColorKnob(this, page, tr("Diffuse Color"), kUSDPreviewSurfaceParamDiffuseColor,
                                  tr("The surface's base colour (inputs:diffuseColor), in the project working space, written "
                                     "unchanged."),
                                  0.18);
    _diffuseTexture = makeTextureKnob(this, page, tr("Diffuse Texture"), kUSDPreviewSurfaceParamDiffuseTexture,
                                      tr("An image file whose colour replaces Diffuse Color, read at the prims' st texture "
                                         "coordinates. Authored even when it does not resolve."));
    _metallic = makeUnitKnob(this, page, tr("Metallic"), kUSDPreviewSurfaceParamMetallic,
                             tr("0 for a dielectric surface, 1 for a metal (inputs:metallic)."), 0.);
    _metallicTexture = makeTextureKnob(this, page, tr("Metallic Texture"), kUSDPreviewSurfaceParamMetallicTexture,
                                       tr("An image file whose first channel replaces Metallic, read as raw values at the "
                                          "prims' st texture coordinates. Authored even when it does not resolve."));
    _roughness = makeUnitKnob(this, page, tr("Roughness"), kUSDPreviewSurfaceParamRoughness,
                              tr("0 for a mirror-like surface, 1 for a fully rough one (inputs:roughness)."), 0.5);
    _roughnessTexture = makeTextureKnob(this, page, tr("Roughness Texture"), kUSDPreviewSurfaceParamRoughnessTexture,
                                        tr("An image file whose first channel replaces Roughness, read as raw values at the "
                                           "prims' st texture coordinates. Authored even when it does not resolve."));

    KnobBoolPtr useSpecularWorkflow = createKnob<KnobBool>(tr("Use Specular Workflow"));
    useSpecularWorkflow->setName(kUSDPreviewSurfaceParamUseSpecularWorkflow);
    useSpecularWorkflow->setHintToolTip(tr("When on, Specular Color sets the colour of the reflection facing the viewer and "
                                           "Metallic is ignored; when off, Metallic and IOR set it "
                                           "(inputs:useSpecularWorkflow)."));
    useSpecularWorkflow->setDefaultValue(false);
    page->addKnob(useSpecularWorkflow);
    _useSpecularWorkflow = useSpecularWorkflow;
    _specularColor = makeColorKnob(this, page, tr("Specular Color"), kUSDPreviewSurfaceParamSpecularColor,
                                   tr("The colour of the reflection facing the viewer in the specular workflow "
                                      "(inputs:specularColor), in the project working space, written unchanged."),
                                   0.);
    _clearcoat = makeUnitKnob(this, page, tr("Clearcoat"), kUSDPreviewSurfaceParamClearcoat,
                              tr("The strength of a second, clear reflective layer over the surface (inputs:clearcoat)."), 0.);
    _clearcoatRoughness = makeUnitKnob(this, page, tr("Clearcoat Roughness"), kUSDPreviewSurfaceParamClearcoatRoughness,
                                       tr("The roughness of the clearcoat layer (inputs:clearcoatRoughness)."), 0.01);
    _emissiveColor = makeColorKnob(this, page, tr("Emissive Color"), kUSDPreviewSurfaceParamEmissiveColor,
                                   tr("Light the surface gives off (inputs:emissiveColor), in the project working space, "
                                      "written unchanged."),
                                   0.);
    _emissiveTexture = makeTextureKnob(this, page, tr("Emissive Texture"), kUSDPreviewSurfaceParamEmissiveTexture,
                                       tr("An image file whose colour replaces Emissive Color, read at the prims' st texture "
                                          "coordinates. Authored even when it does not resolve."));

    _opacity = makeUnitKnob(this, page, tr("Opacity"), kUSDPreviewSurfaceParamOpacity,
                            tr("How much of the surface is there (inputs:opacity). Below 1 in the Transparent mode the "
                               "surface is glass: what is behind it shows through, bent by IOR. In the Presence mode the "
                               "rest is a hole. An image whose alpha Use Alpha takes replaces it."),
                            1.);
    KnobChoicePtr opacityMode = createKnob<KnobChoice>(tr("Opacity Mode"));
    opacityMode->setName(kUSDPreviewSurfaceParamOpacityMode);
    opacityMode->setHintToolTip(tr("What Opacity below 1 means (inputs:opacityMode). An image whose alpha Use Alpha takes "
                                   "is always read in the Presence mode."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("transparent", tr("Transparent").toStdString(),
                                       tr("A clear surface that still reflects, and refracts by IOR.").toStdString()));
        options.push_back(ChoiceOption("presence", tr("Presence").toStdString(),
                                       tr("Partial coverage: where it is transparent there is no surface at all.").toStdString()));
        opacityMode->populateChoices(options);
    }
    opacityMode->setDefaultValue(0);
    opacityMode->setAnimationEnabled(false);
    page->addKnob(opacityMode);
    _opacityMode = opacityMode;
    _opacityThreshold = makeUnitKnob(this, page, tr("Opacity Threshold"), kUSDPreviewSurfaceParamOpacityThreshold,
                                     tr("Above 0, the surface is cut out wherever Opacity is below it and fully opaque "
                                        "elsewhere (inputs:opacityThreshold)."),
                                     0.);

    KnobDoublePtr ior = createKnob<KnobDouble>(tr("IOR"));
    ior->setName(kUSDPreviewSurfaceParamIor);
    ior->setHintToolTip(tr("The index of refraction (inputs:ior): how strongly a dielectric reflects, and how far light "
                           "bends through a surface whose Opacity is below 1. 1.5 is glass, 1.33 water, 1 bends nothing."));
    ior->setDefaultValue(1.5);
    ior->setMinimum(0.);
    ior->setDisplayMinimum(1.);
    ior->setDisplayMaximum(3.);
    page->addKnob(ior);
    _ior = ior;
    _occlusion = makeUnitKnob(this, page, tr("Occlusion"), kUSDPreviewSurfaceParamOcclusion,
                              tr("Ambient occlusion, 1 for none (inputs:occlusion). Renderers that compute their own "
                                 "shadowing ignore it."),
                              1.);

    KnobDoublePtr displacement = createKnob<KnobDouble>(tr("Displacement"));
    displacement->setName(kUSDPreviewSurfaceParamDisplacement);
    displacement->setHintToolTip(tr("How far the surface moves along its normal, in scene units (inputs:displacement)."));
    displacement->setDefaultValue(0.);
    displacement->setDisplayMinimum(-1.);
    displacement->setDisplayMaximum(1.);
    page->addKnob(displacement);
    _displacement = displacement;
    _displacementTexture = makeTextureKnob(this, page, tr("Displacement Texture"), kUSDPreviewSurfaceParamDisplacementTexture,
                                           tr("An image file whose first channel replaces Displacement, read as raw values at the "
                                              "prims' st texture coordinates. Authored even when it does not resolve."));

    auto makeMultiplyKnobs = [this, &page](const char* toggleName, const char* primvarName, const QString& colorLabel, KnobBoolWPtr* toggleOut, KnobStringWPtr* primvarOut) {
        KnobBoolPtr toggle = createKnob<KnobBool>(tr("%1 Multiply By Primvar").arg(colorLabel));
        toggle->setName(toggleName);
        toggle->setHintToolTip(tr("When on, the %1 is multiplied by the colour of the primvar named by the knob below, so a prim's "
                                  "per-point colour (Cd is exported as displayColor) tints the knob colour or the texture "
                                  "instead of being ignored. Rendered by Storm and the Cycles delegate; other renderers show "
                                  "the unmultiplied %1.")
                                   .arg(colorLabel.toLower()));
        toggle->setDefaultValue(false);
        toggle->setAnimationEnabled(false);
        page->addKnob(toggle);
        KnobStringPtr primvar = createKnob<KnobString>(tr("%1 Primvar").arg(colorLabel));
        primvar->setName(primvarName);
        primvar->setHintToolTip(tr("The colour primvar to multiply by, without its primvars: prefix. displayColor is where Cd is exported."));
        primvar->setDefaultValue("displayColor");
        primvar->setAnimationEnabled(false);
        page->addKnob(primvar);
        *toggleOut = toggle;
        *primvarOut = primvar;
    };
    makeMultiplyKnobs(kUSDPreviewSurfaceParamDiffuseMultiplyByPrimvar, kUSDPreviewSurfaceParamDiffusePrimvar, tr("Diffuse"), &_diffuseMultiplyByPrimvar, &_diffusePrimvar);
    makeMultiplyKnobs(kUSDPreviewSurfaceParamEmissiveMultiplyByPrimvar, kUSDPreviewSurfaceParamEmissivePrimvar, tr("Emissive"), &_emissiveMultiplyByPrimvar, &_emissivePrimvar);

    KnobBoolPtr useAlpha = createKnob<KnobBool>(tr("Use Alpha"));
    useAlpha->setName(kUSDPreviewSurfaceParamUseAlpha);
    useAlpha->setHintToolTip(tr("When on, the alpha of the image connected to the Diffuse Color input, or to the Emissive "
                                "Color input when Diffuse Color has none, is the surface's opacity (inputs:opacity, in "
                                "the presence mode): where it is transparent the surface shows what is behind it, as "
                                "the image would composited over it. A transparent surface is drawn in the renderer's "
                                "translucent pass, which writes no depth or prim id. When off, the surface is opaque."));
    useAlpha->setDefaultValue(true);
    useAlpha->setAnimationEnabled(false);
    page->addKnob(useAlpha);
    _useAlpha = useAlpha;

    SceneNodeAuthoring::createDeletedTextureSourcesKnob(this, page);
} // USDPreviewSurface::initializeKnobs

void
USDPreviewSurface::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    SceneNodeAuthoring::forgetDeletedTextureSourceIfConnected(*this, inputNo);
}

void
USDPreviewSurface::onInputSourceDeleted(int inputNo,
                                        const std::string& sourceName)
{
    SceneNodeAuthoring::recordDeletedTextureSource(*this, inputNo, sourceName);
}

std::string
USDPreviewSurface::getTexturePath(const KnobFilePtr& knob)
{
    return SceneNodeAuthoring::getAnchoredFilePath(knob);
}

bool
USDPreviewSurface::authorLayer(const SceneLayerEdit& edit,
                               const LiveTextureSourceList& liveTextures,
                               std::string* errorMessage) const
{
    PXR_NS::SdfPath path;

    if (!SceneNodeAuthoring::getPrimPath(_primPath.lock(), &path, errorMessage)) {
        return false;
    }
    PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, errorMessage);
    if (!stage) {
        return false;
    }
    KnobColorPtr diffuseColor = _diffuseColor.lock();
    KnobDoublePtr metallic = _metallic.lock();
    KnobDoublePtr roughness = _roughness.lock();
    KnobColorPtr emissiveColor = _emissiveColor.lock();
    KnobBoolPtr useAlpha = _useAlpha.lock();
    KnobBoolPtr useSpecularWorkflow = _useSpecularWorkflow.lock();
    KnobColorPtr specularColor = _specularColor.lock();
    KnobDoublePtr clearcoat = _clearcoat.lock();
    KnobDoublePtr clearcoatRoughness = _clearcoatRoughness.lock();
    KnobDoublePtr opacity = _opacity.lock();
    KnobChoicePtr opacityMode = _opacityMode.lock();
    KnobDoublePtr opacityThreshold = _opacityThreshold.lock();
    KnobDoublePtr ior = _ior.lock();
    KnobDoublePtr occlusion = _occlusion.lock();
    KnobDoublePtr displacement = _displacement.lock();
    if (!diffuseColor || !metallic || !roughness || !emissiveColor || !useAlpha || !useSpecularWorkflow || !specularColor || !clearcoat
        || !clearcoatRoughness || !opacity || !opacityMode || !opacityThreshold || !ior || !occlusion || !displacement) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return false;
    }

    const QString pathString = QString::fromStdString(path.GetString());
    PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterial::Define(stage, path);
    PXR_NS::UsdShadeShader surface = material ? PXR_NS::UsdShadeShader::Define(stage, path.AppendChild(PXR_NS::TfToken(kSurfaceName))) : PXR_NS::UsdShadeShader();
    if (!material || !surface || !surface.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPreviewSurface")))) {
        *errorMessage = tr("USD could not define a material at %1.").arg(pathString).toStdString();

        return false;
    }
    const PXR_NS::UsdShadeOutput surfaceOutput = surface.CreateOutput(PXR_NS::TfToken("surface"), PXR_NS::SdfValueTypeNames->Token);
    bool authored = surfaceOutput && material.CreateSurfaceOutput().ConnectToSource(surfaceOutput);

    using SceneNodeAuthoring::authorValue;
    using SceneNodeAuthoring::isAnimated;
    auto colorAt = [](const KnobColorPtr& knob) {
        return [knob](double frame) {
            return PXR_NS::GfVec3f(knobValueAsFloat(knob->getValueAtTime(frame, 0)), knobValueAsFloat(knob->getValueAtTime(frame, 1)), knobValueAsFloat(knob->getValueAtTime(frame, 2)));
        };
    };
    auto floatAt = [](const KnobDoublePtr& knob) {
        return [knob](double frame) {
            return knobValueAsFloat(knob->getValueAtTime(frame, 0));
        };
    };
    PXR_NS::UsdShadeInput diffuseInput = surface.CreateInput(PXR_NS::TfToken("diffuseColor"), PXR_NS::SdfValueTypeNames->Color3f);
    PXR_NS::UsdShadeInput metallicInput = surface.CreateInput(PXR_NS::TfToken("metallic"), PXR_NS::SdfValueTypeNames->Float);
    PXR_NS::UsdShadeInput roughnessInput = surface.CreateInput(PXR_NS::TfToken("roughness"), PXR_NS::SdfValueTypeNames->Float);
    PXR_NS::UsdShadeInput emissiveInput = surface.CreateInput(PXR_NS::TfToken("emissiveColor"), PXR_NS::SdfValueTypeNames->Color3f);
    authored = authored && diffuseInput && metallicInput && roughnessInput && emissiveInput
        && authorValue(diffuseInput.GetAttr(), edit, isAnimated(diffuseColor), colorAt(diffuseColor))
        && authorValue(metallicInput.GetAttr(), edit, isAnimated(metallic), floatAt(metallic))
        && authorValue(roughnessInput.GetAttr(), edit, isAnimated(roughness), floatAt(roughness))
        && authorValue(emissiveInput.GetAttr(), edit, isAnimated(emissiveColor), colorAt(emissiveColor));

    const struct {
        const char* name;
        KnobDoublePtr knob;
    } scalars[] = {
        { "clearcoat", clearcoat },
        { "clearcoatRoughness", clearcoatRoughness },
        { "opacity", opacity },
        { "opacityThreshold", opacityThreshold },
        { "ior", ior },
        { "occlusion", occlusion },
        { "displacement", displacement },
    };
    PXR_NS::UsdShadeInput displacementInput;
    for (const auto& scalar : scalars) {
        const PXR_NS::UsdShadeInput input = surface.CreateInput(PXR_NS::TfToken(scalar.name), PXR_NS::SdfValueTypeNames->Float);
        authored = authored && input && authorValue(input.GetAttr(), edit, isAnimated(scalar.knob), floatAt(scalar.knob));
        if (std::string(scalar.name) == "displacement") {
            displacementInput = input;
        }
    }
    const PXR_NS::UsdShadeInput specularInput = surface.CreateInput(PXR_NS::TfToken("specularColor"), PXR_NS::SdfValueTypeNames->Color3f);
    const PXR_NS::UsdShadeInput workflowInput = surface.CreateInput(PXR_NS::TfToken("useSpecularWorkflow"), PXR_NS::SdfValueTypeNames->Int);
    const PXR_NS::UsdShadeInput modeInput = surface.CreateInput(PXR_NS::TfToken("opacityMode"), PXR_NS::SdfValueTypeNames->Token);
    authored = authored && specularInput && workflowInput && modeInput
        && authorValue(specularInput.GetAttr(), edit, isAnimated(specularColor), colorAt(specularColor))
        && authorValue(workflowInput.GetAttr(), edit, isAnimated(useSpecularWorkflow),
                       [&useSpecularWorkflow](double frame) { return useSpecularWorkflow->getValueAtTime(frame) ? 1 : 0; })
        && modeInput.Set(PXR_NS::TfToken(opacityMode->getValue() == 1 ? "presence" : "transparent"));
    if (!authored) {
        *errorMessage = tr("USD could not author the surface of the material at %1.").arg(pathString).toStdString();

        return false;
    }

    // Authored only for a connected Normal input: the surface's own default is the geometry's.
    PXR_NS::UsdShadeInput normalInput;
    const LiveTextureSource* normalSource = getLiveTexture(liveTextures, kUSDPreviewSurfaceInputNormal);
    if (normalSource) {
        normalInput = surface.CreateInput(PXR_NS::TfToken("normal"), PXR_NS::SdfValueTypeNames->Normal3f);
        if (!normalInput) {
            *errorMessage = tr("USD could not author the surface of the material at %1.").arg(pathString).toStdString();

            return false;
        }
    }

    // The textures, all read at the "st" primvar through one reader; a connected image input wins
    // over the file.
    struct TexturedInput {
        std::string name;
        std::string file;
        const LiveTextureSource* live;
        bool isColor;
        bool isNormal;
        PXR_NS::UsdShadeInput* input;
    };
    const TexturedInput textured[] = {
        { "diffuseColor", getTexturePath(_diffuseTexture.lock()), getLiveTexture(liveTextures, kUSDPreviewSurfaceInputDiffuseColor), true, false, &diffuseInput },
        { "metallic", getTexturePath(_metallicTexture.lock()), getLiveTexture(liveTextures, kUSDPreviewSurfaceInputMetallic), false, false, &metallicInput },
        { "roughness", getTexturePath(_roughnessTexture.lock()), getLiveTexture(liveTextures, kUSDPreviewSurfaceInputRoughness), false, false, &roughnessInput },
        { "emissiveColor", getTexturePath(_emissiveTexture.lock()), getLiveTexture(liveTextures, kUSDPreviewSurfaceInputEmissiveColor), true, false, &emissiveInput },
        { "displacement", getTexturePath(_displacementTexture.lock()), getLiveTexture(liveTextures, kUSDPreviewSurfaceInputDisplacement), false, false, &displacementInput },
        { "normal", std::string(), normalSource, false, true, &normalInput },
    };
    // The image whose alpha is the opacity: the diffuse one, the colour a lit surface shows, or
    // failing that the emissive one.
    std::string opacityFrom;
    if (useAlpha->getValue()) {
        if (getLiveTexture(liveTextures, kUSDPreviewSurfaceInputDiffuseColor)) {
            opacityFrom = "diffuseColor";
        } else if (getLiveTexture(liveTextures, kUSDPreviewSurfaceInputEmissiveColor)) {
            opacityFrom = "emissiveColor";
        }
    }
    PXR_NS::UsdShadeShader reader;
    for (const TexturedInput& t : textured) {
        AuthorFileFunc authorFile;
        LiveTextureSource live;
        if (t.live) {
            // Storm multiplies a colour by the alpha its opacity reads, so only a texture whose alpha is not the opacity is served premultiplied.
            LiveTextureSource input = *t.live;
            input.premultiplied = (t.name != opacityFrom) && SceneNodeAuthoring::isPremultipliedPaintSource(input);
            live = SceneNodeAuthoring::recordLiveTexture(edit, input);
            authorFile = [&edit, &live](const PXR_NS::UsdAttribute& file) {
                return authorValue(file, edit, live.varying, [&live](double frame) { return PXR_NS::SdfAssetPath(live.getUri(frame)); })
                    && SceneNodeAuthoring::markLiveTexture(file.GetPrim(), live);
            };
        } else if (!t.file.empty()) {
            const std::string path = t.file;
            authorFile = [path](const PXR_NS::UsdAttribute& file) {
                return file.Set(PXR_NS::SdfAssetPath(path));
            };
        } else {
            continue;
        }
        if (!reader) {
            reader = PXR_NS::UsdShadeShader::Define(stage, path.AppendChild(PXR_NS::TfToken(kReaderName)));
            const PXR_NS::UsdShadeInput varname = reader ? reader.CreateInput(PXR_NS::TfToken("varname"), PXR_NS::SdfValueTypeNames->String) : PXR_NS::UsdShadeInput();
            if (!reader || !reader.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPrimvarReader_float2"))) || !varname || !varname.Set(std::string("st"))
                || !reader.CreateOutput(PXR_NS::TfToken("result"), PXR_NS::SdfValueTypeNames->Float2)) {
                *errorMessage = tr("USD could not author the texture coordinate reader of the material at %1.").arg(pathString).toStdString();

                return false;
            }
        }
        if (!connectTexture(stage, path, reader, t.name, authorFile, edit, t.live ? &live : nullptr, t.isColor, t.isNormal, *t.input)) {
            *errorMessage = tr("USD could not author the %1 texture of the material at %2.").arg(QString::fromStdString(t.name)).arg(pathString).toStdString();

            return false;
        }
        if (t.live && (t.name == opacityFrom)
            && !SceneNodeAuthoring::connectOpacityToAlpha(surface, PXR_NS::UsdShadeShader::Get(stage, path.AppendChild(PXR_NS::TfToken(t.name + "Texture"))))) {
            *errorMessage = tr("USD could not author the opacity of the material at %1.").arg(pathString).toStdString();

            return false;
        }
    }

    // Left unauthored when the displacement is zero and untextured, so a renderer that honours the
    // material's displacement output sees none by default.
    const bool displaced = displacement->getValue() != 0. || isAnimated(displacement)
        || getLiveTexture(liveTextures, kUSDPreviewSurfaceInputDisplacement) || !getTexturePath(_displacementTexture.lock()).empty();
    if (displaced) {
        const PXR_NS::UsdShadeOutput displacementOutput = surface.CreateOutput(PXR_NS::TfToken("displacement"), PXR_NS::SdfValueTypeNames->Token);
        if (!displacementOutput || !material.CreateDisplacementOutput().ConnectToSource(displacementOutput)) {
            *errorMessage = tr("USD could not author the displacement of the material at %1.").arg(pathString).toStdString();

            return false;
        }
    }

    std::vector<PrimvarMultiply> multiplies;
    const std::pair<KnobBoolPtr, KnobStringPtr> primvarKnobs[] = {
        { _diffuseMultiplyByPrimvar.lock(), _diffusePrimvar.lock() },
        { _emissiveMultiplyByPrimvar.lock(), _emissivePrimvar.lock() },
    };
    const char* const primvarInputs[] = { "diffuseColor", "emissiveColor" };
    const KnobColorPtr primvarColors[] = { diffuseColor, emissiveColor };
    for (int i = 0; i < 2; ++i) {
        if (primvarKnobs[i].first && primvarKnobs[i].second && primvarKnobs[i].first->getValue() && !primvarKnobs[i].second->getValue().empty()) {
            const KnobColorPtr color = primvarColors[i];
            multiplies.push_back(PrimvarMultiply { primvarInputs[i], primvarKnobs[i].second->getValue(), isAnimated(color), colorAt(color) });
        }
    }
    if (!multiplies.empty()
        && (!authorCyclesSurface(stage, material, surface, path, edit, multiplies) || !authorMtlxSurface(stage, material, surface, path, edit, multiplies))) {
        *errorMessage = tr("USD could not author the primvar multiply of the material at %1.").arg(pathString).toStdString();

        return false;
    }

    return true;
} // USDPreviewSurface::authorLayer

StatusEnum
USDPreviewSurface::renderScene(const SceneRenderActionArgs& args,
                               ScenePayload* outputScene,
                               std::string* errorMessage)
{
    // The image inputs' identities and hashes, without rendering them: the layer reads nothing
    // else of them, so an upstream image edit re-authors this layer and no other.
    LiveTextureSourceList liveTextures(kUSDPreviewSurfaceInputCount);
    QStringList warnings;
    ContentHasher facts;
    for (int i = 0; i < kUSDPreviewSurfaceInputCount; ++i) {
        std::string udimError;
        const bool connected = SceneNodeAuthoring::getLiveTextureSource(*this, i, kLiveTextureLayer, &liveTextures[i], &udimError);
        if (!udimError.empty()) {
            warnings.push_back(tr("The UDIM tiles declared by the image on the %1 input are ignored, and it is read as a single texture: %2.")
                                   .arg(QString::fromUtf8(kInputs[i].label))
                                   .arg(QString::fromStdString(udimError)));
        }
        facts.appendBool(connected);
        if (connected) {
            SceneNodeAuthoring::appendLiveTextureSource(liveTextures[i], &facts);
        }
    }
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    if (!emitSceneLayer(ScenePayload(), reads, [this, &liveTextures](const SceneLayerEdit& edit, std::string* error) { return authorLayer(edit, liveTextures, error); }, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    // Checked on every evaluation, not only when the layer is authored: a file can appear or
    // vanish while the layer stays the same.
    const std::pair<KnobFilePtr, int> textureKnobs[] = {
        { _diffuseTexture.lock(), kUSDPreviewSurfaceInputDiffuseColor },
        { _metallicTexture.lock(), kUSDPreviewSurfaceInputMetallic },
        { _roughnessTexture.lock(), kUSDPreviewSurfaceInputRoughness },
        { _emissiveTexture.lock(), kUSDPreviewSurfaceInputEmissiveColor },
        { _displacementTexture.lock(), kUSDPreviewSurfaceInputDisplacement },
    };
    for (const std::pair<KnobFilePtr, int>& knob : textureKnobs) {
        if (getLiveTexture(liveTextures, knob.second)) {
            continue;
        }
        const std::string texturePath = getTexturePath(knob.first);
        if (texturePath.empty()) {
            continue;
        }
        const bool resolves = PXR_NS::UsdShadeUdimUtils::IsUdimIdentifier(texturePath)
            ? !PXR_NS::UsdShadeUdimUtils::ResolveUdimPath(texturePath, PXR_NS::SdfLayerHandle()).empty()
            : !PXR_NS::ArGetResolver().Resolve(texturePath).IsEmpty();
        if (!resolves) {
            warnings.push_back(tr("The texture %1 does not resolve; it is authored anyway, and the surface renders without it "
                                  "wherever it does not resolve.")
                                   .arg(QString::fromStdString(texturePath)));
        }
    }
    // Repeated here because a consumer's prepare() warns once, and this clears messages.
    for (const LiveTextureSource& source : liveTextures) {
        if (source.nodeName.empty()) {
            continue;
        }
        for (const std::string& warning : SceneNodeAuthoring::getLiveTextureWarnings(source, args.time)) {
            warnings.push_back(QString::fromStdString(warning));
        }
    }
    if (warnings.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QString::fromUtf8("\n")).toStdString());
    }

    return eStatusOK;
} // USDPreviewSurface::renderScene

NATRON_NAMESPACE_EXIT
