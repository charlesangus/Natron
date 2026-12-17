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

#include "USDOpenPBR.h"

#include <cctype>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include <OpenImageIO/imageio.h>

#include <QObject>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/IO/IoColorSpace.h"
#include "Engine/Nodes/IO/OcioSpaceKnobs.h"
#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr double kUnbounded = std::numeric_limits<double>::infinity();
} // anonymous namespace

const USDOpenPBRInputSpec kUSDOpenPBRInputSpecs[kUSDOpenPBRSurfaceInputCount] = {
    { "base_weight", eUSDOpenPBRValueTypeFloat, { 1., 0., 0. }, false, "Base", 0., 1., 0., 1., "Multiplier on the intensity of the reflection from the diffuse and metallic base." },
    { "base_color", eUSDOpenPBRValueTypeColor3, { 0.8, 0.8, 0.8 }, false, "Base", 0., 1., 0., 1., "Color of the reflection from the diffuse and metallic base." },
    { "base_diffuse_roughness", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Base", 0., 1., 0., 1., "Roughness of the diffuse reflection. Higher values cause the surface to appear flatter." },
    { "base_metalness", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Base", 0., 1., 0., 1., "Specifies how metallic the base material appears (dials the base from pure dielectric to pure metal)." },
    { "specular_weight", eUSDOpenPBRValueTypeFloat, { 1., 0., 0. }, false, "Specular", 0., kUnbounded, 0., 1., "Multiplies the specular reflectivity." },
    { "specular_color", eUSDOpenPBRValueTypeColor3, { 1., 1., 1. }, false, "Specular", 0., 1., 0., 1., "Color of the specular reflection (controls the physical edge-tint for metals, and a non-physical overall tint "
                                                                                                       "for dielectrics)." },
    { "specular_roughness", eUSDOpenPBRValueTypeFloat, { 0.3, 0., 0. }, false, "Specular", 0., 1., 0., 1., "The roughness of the specular reflection. Lower numbers produce sharper reflections, higher numbers produce "
                                                                                                           "blurrier reflections." },
    { "specular_ior", eUSDOpenPBRValueTypeFloat, { 1.5, 0., 0. }, false, "Specular", 0., kUnbounded, 1., 3., "Index of refraction of the dielectric base." },
    { "specular_roughness_anisotropy", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Specular", 0., 1., 0., 1., "The directional bias of the roughness of the metal/dielectric base, resulting in increasingly stretched "
                                                                                                                     "highlights along the tangent direction." },
    { "transmission_weight", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Transmission", 0., 1., 0., 1., "Mixture weight between the transparent and opaque dielectric base. The greater the value the more transparent "
                                                                                                               "the material." },
    { "transmission_color", eUSDOpenPBRValueTypeColor3, { 1., 1., 1. }, false, "Transmission", 0., 1., 0., 1., "Controls color of the transparent base due to Beer's law volumetric absorption under the surface (reverts to a "
                                                                                                               "non-physical tint when Transmission Depth is zero)." },
    { "transmission_depth", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Transmission", 0., kUnbounded, 0., 1., "Specifies the distance light travels inside the transparent base before it becomes exactly the Transmission "
                                                                                                                      "Color according to Beer's law." },
    { "transmission_scatter", eUSDOpenPBRValueTypeColor3, { 0., 0., 0. }, false, "Transmission", 0., 1., 0., 1., "Controls the color of light volumetrically scattered inside the transparent base. Suitable for materials with "
                                                                                                                 "visually significant scattering such as honey, fruit juice, murky water, opalescent glass, or milky glass." },
    { "transmission_scatter_anisotropy", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Transmission", -1., 1., -1., 1., "The amount of directional bias, or anisotropy, of the volumetric scattering in the transparent base." },
    { "transmission_dispersion_scale", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Transmission", 0., 1., 0., 1., "Linearly scales the amount of dispersion." },
    { "transmission_dispersion_abbe_number", eUSDOpenPBRValueTypeFloat, { 20., 0., 0. }, false, "Transmission", 0., kUnbounded, 9., 91., "Physical Abbe number of the dielectric medium, describing how much the dielectric index of refraction varies "
                                                                                                                                         "across wavelengths." },
    { "subsurface_weight", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Subsurface", 0., 1., 0., 1., "Mixture weight which dials the opaque dielectric base between diffuse reflection and subsurface scattering. A "
                                                                                                           "value of 1 indicates full subsurface scattering and a value of 0 diffuse reflection only." },
    { "subsurface_color", eUSDOpenPBRValueTypeColor3, { 0.8, 0.8, 0.8 }, false, "Subsurface", 0., 1., 0., 1., "The observed reflection color of the subsurface scattering medium." },
    { "subsurface_radius", eUSDOpenPBRValueTypeFloat, { 1., 0., 0. }, false, "Subsurface", 0., kUnbounded, 0., 1., "Length scale of the subsurface scattering mean free path." },
    { "subsurface_radius_scale", eUSDOpenPBRValueTypeColor3, { 1., 0.5, 0.25 }, false, "Subsurface", 0., 1., 0., 1., "RGB multiplier to Subsurface Radius, giving the per-channel scattering mean-free-paths." },
    { "subsurface_scatter_anisotropy", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Subsurface", -1., 1., -1., 1., "Controls the phase-function of subsurface scattering, where zero scatters light evenly, positive values scatter "
                                                                                                                         "forwards, and negative values scatter backwards." },
    { "fuzz_weight", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Fuzz", 0., 1., 0., 1., "The presence weight of a fuzz layer that can be used to approximate microfibers, for fabrics such as velvet and "
                                                                                               "satin as well as dust grains." },
    { "fuzz_color", eUSDOpenPBRValueTypeColor3, { 1., 1., 1. }, false, "Fuzz", 0., 1., 0., 1., "The color of the fuzz layer." },
    { "fuzz_roughness", eUSDOpenPBRValueTypeFloat, { 0.5, 0., 0. }, false, "Fuzz", 0., 1., 0., 1., "The roughness of the fuzz layer." },
    { "coat_weight", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Coat", 0., 1., 0., 1., "The presence weight of a reflective clear-coat layer on top of the material. Use for materials such as car "
                                                                                               "paint or an oily layer." },
    { "coat_color", eUSDOpenPBRValueTypeColor3, { 1., 1., 1. }, false, "Coat", 0., 1., 0., 1., "The color of the clear-coat layer's transparency, due to absorption in the coat." },
    { "coat_roughness", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Coat", 0., 1., 0., 1., "The roughness of the clear-coat reflections. The lower the value, the sharper the reflection." },
    { "coat_roughness_anisotropy", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Coat", 0., 1., 0., 1., "The directional bias of the roughness of the clear-coat layer, resulting in increasingly stretched highlights "
                                                                                                             "along the coat tangent direction." },
    { "coat_ior", eUSDOpenPBRValueTypeFloat, { 1.6, 0., 0. }, false, "Coat", 0., kUnbounded, 1., 3., "The index of refraction of the clear-coat layer." },
    { "coat_darkening", eUSDOpenPBRValueTypeFloat, { 1., 0., 0. }, false, "Coat", 0., 1., 0., 1., "Modulates the physical coat darkening effect." },
    { "thin_film_weight", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Thin Film", 0., 1., 0., 1., "Coverage weight of the thin-film. Use for materials such as multi-tone car paint or soap bubbles." },
    { "thin_film_thickness", eUSDOpenPBRValueTypeFloat, { 0.5, 0., 0. }, false, "Thin Film", 0., kUnbounded, 0., 1., "The thickness of the thin-film layer on the base (in micrometers)." },
    { "thin_film_ior", eUSDOpenPBRValueTypeFloat, { 1.4, 0., 0. }, false, "Thin Film", 0., kUnbounded, 1., 3., "The index of refraction of the thin-film." },
    { "emission_luminance", eUSDOpenPBRValueTypeFloat, { 0., 0., 0. }, false, "Emission", 0., kUnbounded, 0., 1000., "The amount of emitted light, as a luminance in nits." },
    { "emission_color", eUSDOpenPBRValueTypeColor3, { 1., 1., 1. }, false, "Emission", 0., 1., 0., 1., "The color of the emitted light." },
    { "geometry_opacity", eUSDOpenPBRValueTypeFloat, { 1., 0., 0. }, false, "Geometry", 0., 1., 0., 1., "The opacity of the entire material." },
    { "geometry_thin_walled", eUSDOpenPBRValueTypeBoolean, { 0., 0., 0. }, false, "Geometry", 0., 1., 0., 1., "If on, the surface is double-sided and represents an infinitesimally thin shell. Suitable for extremely "
                                                                                                              "geometrically thin objects such as leaves or paper." },
    { "geometry_normal", eUSDOpenPBRValueTypeVector3, { 0., 0., 0. }, true, "Geometry", -kUnbounded, kUnbounded, -1., 1., "The shading normal." },
    { "geometry_coat_normal", eUSDOpenPBRValueTypeVector3, { 0., 0., 0. }, true, "Geometry", -kUnbounded, kUnbounded, -1., 1., "The shading normal of the coat layer." },
    { "geometry_tangent", eUSDOpenPBRValueTypeVector3, { 0., 0., 0. }, true, "Geometry", -kUnbounded, kUnbounded, -1., 1., "The tangent the specular anisotropy follows." },
    { "geometry_coat_tangent", eUSDOpenPBRValueTypeVector3, { 0., 0., 0. }, true, "Geometry", -kUnbounded, kUnbounded, -1., 1., "The tangent the coat's anisotropy follows." },
};

namespace {
// The names of the prims the node authors under the material.
const char* const kSurfaceName = "OpenPBR";
const char* const kTexCoordName = "TexCoord";
const char* const kPreviewName = "PreviewSurface";
const char* const kPreviewReaderName = "PreviewTexCoordReader";
// The layer of an image input a live texture reads.
const char* const kLiveTextureLayer = "rgba";

// The surface input each image input drives, in the inputs' order.
const char* const kLiveInputNames[kUSDOpenPBRInputCount] = {
    "base_color",
    "base_metalness",
    "specular_roughness",
    "geometry_normal",
    "coat_weight",
    "geometry_coat_normal",
    "emission_color",
    "geometry_opacity",
};

typedef std::function<bool(const PXR_NS::UsdAttribute& file)> AuthorFileFunc;

int
inputIndexOf(const std::string& name)
{
    for (int i = 0; i < kUSDOpenPBRSurfaceInputCount; ++i) {
        if (name == kUSDOpenPBRInputSpecs[i].name) {
            return i;
        }
    }

    return -1;
}

// The image input driving surface input name, or -1.
int
liveInputOf(const std::string& name)
{
    for (int i = 0; i < kUSDOpenPBRInputCount; ++i) {
        if (name == kLiveInputNames[i]) {
            return i;
        }
    }

    return -1;
}

bool
isNormalInput(const std::string& name)
{
    return (name == "geometry_normal") || (name == "geometry_coat_normal");
}

// The readable form of a script name: base_color is "Base Color", specular_ior "Specular IOR".
std::string
labelOf(const std::string& name)
{
    std::string label;
    std::size_t start = 0;

    while (start <= name.size()) {
        std::size_t end = name.find('_', start);
        if (end == std::string::npos) {
            end = name.size();
        }
        std::string word = name.substr(start, end - start);
        if (word == "ior") {
            word = "IOR";
        } else if (!word.empty()) {
            word[0] = (char)std::toupper((unsigned char)word[0]);
        }
        if (!label.empty()) {
            label += ' ';
        }
        label += word;
        start = end + 1;
    }

    return label;
}

// The script name of a folder's tab: thinFilm for Thin Film.
std::string
tabNameOf(const std::string& folder)
{
    std::string name;

    for (char c : folder) {
        if (c != ' ') {
            name += name.empty() ? (char)std::tolower((unsigned char)c) : c;
        }
    }

    return name;
}

PXR_NS::SdfValueTypeName
valueTypeOf(USDOpenPBRValueTypeEnum type)
{
    switch (type) {
    case eUSDOpenPBRValueTypeFloat:
        return PXR_NS::SdfValueTypeNames->Float;
    case eUSDOpenPBRValueTypeColor3:
        return PXR_NS::SdfValueTypeNames->Color3f;
    case eUSDOpenPBRValueTypeVector3:
        return PXR_NS::SdfValueTypeNames->Vector3f;
    case eUSDOpenPBRValueTypeBoolean:
        return PXR_NS::SdfValueTypeNames->Bool;
    }

    return PXR_NS::SdfValueTypeNames->Float;
}

const char*
mtlxTypeOf(USDOpenPBRValueTypeEnum type)
{
    switch (type) {
    case eUSDOpenPBRValueTypeColor3:
        return "color3";
    case eUSDOpenPBRValueTypeVector3:
        return "vector3";
    case eUSDOpenPBRValueTypeFloat:
    case eUSDOpenPBRValueTypeBoolean:
        break;
    }

    return "float";
}

PXR_NS::VtValue
defaultValueOf(const USDOpenPBRInputSpec& spec)
{
    switch (spec.type) {
    case eUSDOpenPBRValueTypeFloat:
        return PXR_NS::VtValue((float)spec.value[0]);
    case eUSDOpenPBRValueTypeColor3:
    case eUSDOpenPBRValueTypeVector3:
        return PXR_NS::VtValue(PXR_NS::GfVec3f((float)spec.value[0], (float)spec.value[1], (float)spec.value[2]));
    case eUSDOpenPBRValueTypeBoolean:
        return PXR_NS::VtValue(spec.value[0] != 0.);
    }

    return PXR_NS::VtValue();
}

PXR_NS::VtValue
knobValueOf(const USDOpenPBRInputSpec& spec,
            const KnobIPtr& knob,
            double frame)
{
    if (spec.type == eUSDOpenPBRValueTypeBoolean) {
        KnobBool* toggle = dynamic_cast<KnobBool*>(knob.get());

        return PXR_NS::VtValue(toggle && toggle->getValueAtTime(frame));
    }
    KnobDoubleBase* values = dynamic_cast<KnobDoubleBase*>(knob.get());
    if (!values) {
        return defaultValueOf(spec);
    }
    if (spec.type == eUSDOpenPBRValueTypeFloat) {
        return PXR_NS::VtValue(knobValueAsFloat(values->getValueAtTime(frame, 0)));
    }

    return PXR_NS::VtValue(PXR_NS::GfVec3f(knobValueAsFloat(values->getValueAtTime(frame, 0)),
                                           knobValueAsFloat(values->getValueAtTime(frame, 1)),
                                           knobValueAsFloat(values->getValueAtTime(frame, 2))));
}

// The space the node's automatic default stands for: that of the file's type and tags. No value
// while the file cannot be read, which keeps the one taken before.
std::optional<std::string>
automaticTextureSpace(const EffectInstance& effect,
                      const KnobFilePtr& knob)
{
    const std::string path = knob ? SceneNodeAuthoring::getAnchoredFilePath(knob) : std::string();

    if (path.empty()) {
        return std::string();
    }
    AppInstancePtr app = effect.getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    if (!project) {
        return std::nullopt;
    }
    std::string error;
    const std::shared_ptr<const OiioReadSupport::Header> header = OiioReadSupport::readHeader(path, &error);
    if (!header || header->subimages.empty()) {
        return std::nullopt;
    }
    const std::string guess = IoColorSpace::defaultInputSpace(*project, path, header->subimages[0]);
    if (guess.empty()) {
        return std::nullopt;
    }

    return guess;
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

PXR_NS::UsdShadeShader
defineShader(const PXR_NS::UsdStageRefPtr& stage,
             const PXR_NS::SdfPath& materialPath,
             const std::string& name,
             const std::string& id)
{
    PXR_NS::UsdShadeShader shader = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(name)));

    if (!shader || !shader.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken(id)))) {
        return PXR_NS::UsdShadeShader();
    }

    return shader;
}

// The live texture's window as MaterialX nodes: the coordinates scaled, then offset, as
// UsdTransform2d does for the preview, sampled per frame when the window moves.
bool
connectMtlxLiveCoordinates(const PXR_NS::UsdStageRefPtr& stage,
                           const SceneLayerEdit& edit,
                           const PXR_NS::SdfPath& materialPath,
                           const std::string& inputName,
                           const LiveTextureSource& recorded,
                           const PXR_NS::UsdShadeOutput& coordinates,
                           const PXR_NS::UsdShadeInput& texcoord)
{
    PXR_NS::UsdShadeShader scale = defineShader(stage, materialPath, inputName + "_window_scale", "ND_multiply_vector2");
    PXR_NS::UsdShadeShader offset = defineShader(stage, materialPath, inputName + "_window_offset", "ND_add_vector2");

    if (!scale || !offset) {
        return false;
    }
    const PXR_NS::UsdShadeInput scaleIn = scale.CreateInput(PXR_NS::TfToken("in1"), PXR_NS::SdfValueTypeNames->Float2);
    const PXR_NS::UsdShadeInput scaleBy = scale.CreateInput(PXR_NS::TfToken("in2"), PXR_NS::SdfValueTypeNames->Float2);
    const PXR_NS::UsdShadeOutput scaleOut = scale.CreateOutput(PXR_NS::TfToken("out"), PXR_NS::SdfValueTypeNames->Float2);
    const PXR_NS::UsdShadeInput offsetIn = offset.CreateInput(PXR_NS::TfToken("in1"), PXR_NS::SdfValueTypeNames->Float2);
    const PXR_NS::UsdShadeInput offsetBy = offset.CreateInput(PXR_NS::TfToken("in2"), PXR_NS::SdfValueTypeNames->Float2);
    const PXR_NS::UsdShadeOutput offsetOut = offset.CreateOutput(PXR_NS::TfToken("out"), PXR_NS::SdfValueTypeNames->Float2);
    if (!scaleIn || !scaleBy || !scaleOut || !offsetIn || !offsetBy || !offsetOut || !coordinates || !texcoord) {
        return false;
    }

    const bool windowVaries = SceneNodeAuthoring::liveTextureWindowVaries(recorded);
    const auto scaleAt = [&recorded](double frame) {
        double s[2];
        double t[2];
        recorded.getWindow(frame).getUvTransform(s, t);

        return PXR_NS::GfVec2f((float)s[0], (float)s[1]);
    };
    const auto translationAt = [&recorded](double frame) {
        double s[2];
        double t[2];
        recorded.getWindow(frame).getUvTransform(s, t);

        return PXR_NS::GfVec2f((float)t[0], (float)t[1]);
    };

    return scaleIn.ConnectToSource(coordinates)
        && SceneNodeAuthoring::authorValue(scaleBy.GetAttr(), edit, windowVaries, scaleAt)
        && offsetIn.ConnectToSource(scaleOut)
        && SceneNodeAuthoring::authorValue(offsetBy.GetAttr(), edit, windowVaries, translationAt)
        && texcoord.ConnectToSource(offsetOut);
} // connectMtlxLiveCoordinates

// The ND_image node named after inputName reading the texture authorFile authors, of type imageType,
// at coordinates (through the live texture's window when live is set). colorSpace, when not
// empty, is the file's. Its output is *imageOutput.
bool
authorMtlxImage(const PXR_NS::UsdStageRefPtr& stage,
                const SceneLayerEdit& edit,
                const PXR_NS::SdfPath& materialPath,
                const std::string& inputName,
                const std::string& imageType,
                const PXR_NS::SdfValueTypeName& outputType,
                const AuthorFileFunc& authorFile,
                const LiveTextureSource* live,
                const std::string& colorSpace,
                const PXR_NS::UsdShadeOutput& coordinates,
                PXR_NS::UsdShadeOutput* imageOutput)
{
    PXR_NS::UsdShadeShader image = defineShader(stage, materialPath, inputName + "_image", "ND_image_" + imageType);

    if (!image) {
        return false;
    }
    const PXR_NS::UsdShadeInput file = image.CreateInput(PXR_NS::TfToken("file"), PXR_NS::SdfValueTypeNames->Asset);
    const PXR_NS::UsdShadeInput texcoord = image.CreateInput(PXR_NS::TfToken("texcoord"), PXR_NS::SdfValueTypeNames->Float2);
    *imageOutput = image.CreateOutput(PXR_NS::TfToken("out"), outputType);
    if (!file || !texcoord || !*imageOutput || !authorFile(file.GetAttr())) {
        return false;
    }
    if (!colorSpace.empty()) {
        file.GetAttr().SetColorSpace(PXR_NS::TfToken(colorSpace));
    }

    return live
        ? connectMtlxLiveCoordinates(stage, edit, materialPath, inputName, *live, coordinates, texcoord)
        : texcoord.ConnectToSource(coordinates);
}

// A one-input MaterialX node named name of nodedef id, fed by source, whose output of outputType
// is *output.
bool
authorMtlxConversion(const PXR_NS::UsdStageRefPtr& stage,
                     const PXR_NS::SdfPath& materialPath,
                     const std::string& name,
                     const std::string& id,
                     const PXR_NS::SdfValueTypeName& inType,
                     const PXR_NS::UsdShadeOutput& source,
                     const PXR_NS::SdfValueTypeName& outputType,
                     PXR_NS::UsdShadeShader* shader,
                     PXR_NS::UsdShadeOutput* output)
{
    *shader = defineShader(stage, materialPath, name, id);
    if (!*shader) {
        return false;
    }
    const PXR_NS::UsdShadeInput in = shader->CreateInput(PXR_NS::TfToken("in"), inType);
    *output = shader->CreateOutput(PXR_NS::TfToken("out"), outputType);

    return in && *output && in.ConnectToSource(source);
}

// The preview's texture of a surface input: a UsdUVTexture named after previewInput, read at
// coordinates (through the live texture's window when live is set), its rgb or r output connected
// to input. Its values are multiplied by scaleAt's, its alpha by alphaScaleAt's, and a normal map's
// -1..1 in 0..1 is undone.
// A colour file's colorSpace, when not empty, is carried onto the file as its metadata, and
// colorSpaceIsLinear reads it raw.
bool
authorPreviewTexture(const PXR_NS::UsdStageRefPtr& stage,
                     const SceneLayerEdit& edit,
                     const PXR_NS::SdfPath& materialPath,
                     const std::string& previewInput,
                     const AuthorFileFunc& authorFile,
                     const LiveTextureSource* live,
                     bool isColor,
                     bool isNormal,
                     const std::string& fileColorSpace,
                     bool colorSpaceIsLinear,
                     bool scaleAnimated,
                     const std::function<float(double)>& scaleAt,
                     const std::function<float(double)>& alphaScaleAt,
                     const PXR_NS::UsdShadeOutput& coordinates,
                     PXR_NS::UsdShadeInput& input,
                     PXR_NS::UsdShadeShader* texture)
{
    *texture = defineShader(stage, materialPath, previewInput + "Texture", "UsdUVTexture");
    if (!*texture) {
        return false;
    }
    const PXR_NS::UsdShadeInput file = texture->CreateInput(PXR_NS::TfToken("file"), PXR_NS::SdfValueTypeNames->Asset);
    const PXR_NS::UsdShadeInput st = texture->CreateInput(PXR_NS::TfToken("st"), PXR_NS::SdfValueTypeNames->Float2);
    const PXR_NS::UsdShadeInput colorSpace = texture->CreateInput(PXR_NS::TfToken("sourceColorSpace"), PXR_NS::SdfValueTypeNames->Token);
    const bool isVector = isColor || isNormal;
    const PXR_NS::UsdShadeOutput output = texture->CreateOutput(PXR_NS::TfToken(isVector ? "rgb" : "r"), isVector ? PXR_NS::SdfValueTypeNames->Float3 : PXR_NS::SdfValueTypeNames->Float);
    const PXR_NS::UsdShadeInput scale = texture->CreateInput(PXR_NS::TfToken("scale"), PXR_NS::SdfValueTypeNames->Float4);
    if (!file || !st || !colorSpace || !output || !scale) {
        return false;
    }
    if (isNormal) {
        const PXR_NS::UsdShadeInput bias = texture->CreateInput(PXR_NS::TfToken("bias"), PXR_NS::SdfValueTypeNames->Float4);
        if (!scale.Set(PXR_NS::GfVec4f(2.f, 2.f, 2.f, 1.f)) || !bias || !bias.Set(PXR_NS::GfVec4f(-1.f, -1.f, -1.f, 0.f))) {
            return false;
        }
    } else if (scaleAt || alphaScaleAt) {
        const bool scaled = SceneNodeAuthoring::authorValue(scale.GetAttr(), edit, scaleAnimated, [&scaleAt, &alphaScaleAt](double frame) {
            const float s = scaleAt ? scaleAt(frame) : 1.f;

            return PXR_NS::GfVec4f(s, s, s, alphaScaleAt ? alphaScaleAt(frame) : 1.f);
        });
        if (!scaled) {
            return false;
        }
    }

    const bool coordinatesConnected = live
        ? SceneNodeAuthoring::connectLiveTextureCoordinates(stage, edit, materialPath.AppendChild(PXR_NS::TfToken(previewInput + "Transform")), *live, coordinates, st)
        : st.ConnectToSource(coordinates);

    const bool raw = !isColor || (!fileColorSpace.empty() && colorSpaceIsLinear);
    if (!authorFile(file.GetAttr())) {
        return false;
    }
    if (isColor && !fileColorSpace.empty()) {
        file.GetAttr().SetColorSpace(PXR_NS::TfToken(fileColorSpace));
    }

    return colorSpace.Set(PXR_NS::TfToken(raw ? "raw" : "auto"))
        && coordinatesConnected
        && input.ConnectToSource(output);
} // authorPreviewTexture
} // anonymous namespace

struct USDOpenPBR::Knobs {
    KnobStringWPtr primPath;
    KnobBoolWPtr useAlpha;
    KnobIWPtr values[kUSDOpenPBRSurfaceInputCount];
    KnobFileWPtr textures[kUSDOpenPBRSurfaceInputCount];
    // Set only for the colour inputs.
    std::unique_ptr<OcioSpaceKnobs> spaces[kUSDOpenPBRSurfaceInputCount];
};

USDOpenPBR::USDOpenPBR(NodePtr node)
    : NativeEffectBase(node)
    , _knobs(new Knobs)
{
}

USDOpenPBR::~USDOpenPBR()
{
}

const NodeSpec*
USDOpenPBR::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDOpenPBR::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_knobs->primPath.lock(), getSceneNodeDefaultPrimPath(this, "Material"));
}

void
USDOpenPBR::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _knobs->primPath = createScenePrimPathKnob(this, page, getSceneNodeDefaultPrimPath(this, "Material"),
                                               tr("The path of the material prim the node authors. Its shaders are authored under it."));

    KnobBoolPtr useAlpha = createKnob<KnobBool>(tr("Use Alpha").toStdString());
    useAlpha->setName(kUSDOpenPBRParamUseAlpha);
    useAlpha->setHintToolTip(tr("When on, the alpha of the image connected to the Base Color input, or to the Emission "
                                "Color input when Base Color has none, is the surface's Geometry Opacity: where it is "
                                "transparent the surface shows what is behind it, as the image would composited over it. "
                                "The Geometry Opacity control multiplies that alpha. An image connected to the Geometry Opacity input, or a texture file set on it, wins "
                                "over it. When off, the alpha is not read.")
                                 .toStdString());
    useAlpha->setDefaultValue(true);
    useAlpha->setAnimationEnabled(false);
    page->addKnob(useAlpha);
    _knobs->useAlpha = useAlpha;

    // The colourspace menus are made here and moved into their tabs below, so the context group
    // they share sits on the page ahead of the tabs instead of splitting them.
    const OcioSpaceKnobs* firstSpace = nullptr;
    for (int i = 0; i < kUSDOpenPBRSurfaceInputCount; ++i) {
        const USDOpenPBRInputSpec& spec = kUSDOpenPBRInputSpecs[i];
        if (spec.type != eUSDOpenPBRValueTypeColor3) {
            continue;
        }
        const QString label = QString::fromStdString(labelOf(spec.name));
        OcioSpaceKnobs::Description description;
        description.name = std::string(spec.name) + kUSDOpenPBRColorSpaceSuffix;
        description.label = tr("%1 Colorspace").arg(label);
        description.hint = tr("The colorspace of the %1 Texture file, which the renderer converts from. An image "
                              "connected to the input is in the project working space.")
                               .arg(label);
        description.defaultHint = tr("The colorspace the config's file rules give the file, else the colorspace tagged in "
                                     "the file, else the project's default for files of its kind, following them as they "
                                     "change.");
        std::unique_ptr<OcioSpaceKnobs> space(new OcioSpaceKnobs);
        const OcioSpaceKnobs::AutomaticSpace automatic = [this, i]() {
            return automaticTextureSpace(*this, _knobs->textures[i].lock());
        };
        if (firstSpace) {
            space->createSharing(*firstSpace, this, page, description, automatic);
        } else {
            space->create(this, page, description, automatic);
            firstSpace = space.get();
        }
        _knobs->spaces[i] = std::move(space);
    }

    SceneNodeAuthoring::createDeletedTextureSourcesKnob(this, page);

    KnobGroupPtr tab;
    std::string folder;
    for (int i = 0; i < kUSDOpenPBRSurfaceInputCount; ++i) {
        const USDOpenPBRInputSpec& spec = kUSDOpenPBRInputSpecs[i];
        if (!tab || (folder != spec.folder)) {
            folder = spec.folder;
            tab = createKnob<KnobGroup>(tr(spec.folder).toStdString());
            tab->setName(tabNameOf(folder));
            tab->setAsTab();
            page->addKnob(tab);
        }
        const std::string label = labelOf(spec.name);
        QString hint = QString::fromUtf8(spec.hint);
        KnobIPtr value;
        switch (spec.type) {
        case eUSDOpenPBRValueTypeBoolean: {
            KnobBoolPtr toggle = createKnob<KnobBool>(label);
            toggle->setDefaultValue(spec.value[0] != 0.);
            toggle->setAnimationEnabled(false);
            value = toggle;
            break;
        }
        case eUSDOpenPBRValueTypeColor3: {
            KnobColorPtr color = createKnob<KnobColor>(label, 3);
            for (int d = 0; d < 3; ++d) {
                color->setDefaultValue(spec.value[d], d);
            }
            hint += tr(" In the project working space, written unchanged.");
            value = color;
            break;
        }
        case eUSDOpenPBRValueTypeFloat:
        case eUSDOpenPBRValueTypeVector3: {
            const int dimensions = (spec.type == eUSDOpenPBRValueTypeFloat) ? 1 : 3;
            KnobDoublePtr number = createKnob<KnobDouble>(label, dimensions);
            for (int d = 0; d < dimensions; ++d) {
                number->setDefaultValue(spec.value[d], d);
                if (std::isfinite(spec.minimum)) {
                    number->setMinimum(spec.minimum, d);
                }
                if (std::isfinite(spec.maximum)) {
                    number->setMaximum(spec.maximum, d);
                }
                number->setDisplayMinimum(spec.displayMinimum, d);
                number->setDisplayMaximum(spec.displayMaximum, d);
            }
            if (spec.fromGeometry) {
                hint += tr(" Zero, the default, leaves it to the geometry's.");
            }
            value = number;
            break;
        }
        }
        value->setName(spec.name);
        value->setHintToolTip(tr("%1 (inputs:%2)").arg(hint).arg(QString::fromUtf8(spec.name)).toStdString());
        tab->addKnob(value);
        _knobs->values[i] = value;

        if (spec.type == eUSDOpenPBRValueTypeBoolean) {
            continue;
        }
        QString textureHint;
        if (spec.type == eUSDOpenPBRValueTypeColor3) {
            textureHint = tr("An image file whose colour replaces %1, read in the colorspace below at the prims' st "
                             "texture coordinates.");
        } else if (isNormalInput(spec.name)) {
            textureHint = tr("A tangent-space normal map whose normals replace %1, read as raw values at the prims' st "
                             "texture coordinates.");
        } else if (spec.type == eUSDOpenPBRValueTypeVector3) {
            textureHint = tr("An image file whose first three channels replace %1, read as raw values at the prims' st "
                             "texture coordinates.");
        } else {
            textureHint = tr("An image file whose first channel replaces %1, read as raw values at the prims' st texture "
                             "coordinates.");
        }
        textureHint = textureHint.arg(QString::fromStdString(label));
        if (liveInputOf(spec.name) >= 0) {
            textureHint += tr(" An image connected to the %1 input wins over it.").arg(QString::fromStdString(label));
        }
        textureHint += tr(" Authored even when it does not resolve.");
        KnobFilePtr texture = createKnob<KnobFile>(label + " Texture");
        texture->setName(std::string(spec.name) + kUSDOpenPBRTextureSuffix);
        texture->setHintToolTip(textureHint.toStdString());
        texture->setAnimationEnabled(false);
        // The formats USD's Hio image plugins read, since the renderer, not a Natron reader, loads the texture.
        texture->setFileExtensions({ "exr", "tif", "tiff", "tx", "png", "jpg", "jpeg", "tga", "bmp", "hdr", "avif" });
        tab->addKnob(texture);
        _knobs->textures[i] = texture;

        if (_knobs->spaces[i]) {
            KnobIPtr menu = getKnobByName(std::string(spec.name) + kUSDOpenPBRColorSpaceSuffix);
            if (menu) {
                tab->addKnob(menu);
            }
        }
    }

    AppInstancePtr app = getApp();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    NodePtr node = getNode();
    if (project && node) {
        // As in NativeRead: the node scopes the connection, and the slot skips once the node no
        // longer holds this effect, since a render can keep the effect alive past its node.
        NodeWPtr weakNode = node;
        QObject::connect(project.get(), &Project::fileColorSpacesChanged, node.get(), [this, weakNode]() {
            NodePtr aliveNode = weakNode.lock();
            EffectInstancePtr alive = aliveNode ? aliveNode->getEffectInstance() : EffectInstancePtr();
            if (alive.get() != this) {
                return;
            }
            for (const std::unique_ptr<OcioSpaceKnobs>& space : _knobs->spaces) {
                if (space) {
                    space->sourceChanged();
                }
            }
        });
    }
} // USDOpenPBR::initializeKnobs

bool
USDOpenPBR::knobChanged(KnobI* k,
                        ValueChangedReasonEnum reason,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    bool handled = false;

    for (int i = 0; i < kUSDOpenPBRSurfaceInputCount; ++i) {
        OcioSpaceKnobs* space = _knobs->spaces[i].get();
        if (!space) {
            continue;
        }
        KnobFilePtr texture = _knobs->textures[i].lock();
        if (texture && (k == texture.get())) {
            if (reason != eValueChangedReasonTimeChanged) {
                space->sourceChanged();
            }

            return false;
        }
        // Every set shares the first's config and working space knobs, so each one handles them.
        handled = space->knobChanged(k, reason) || handled;
    }

    return handled;
}

void
USDOpenPBR::onKnobsLoaded()
{
    for (const std::unique_ptr<OcioSpaceKnobs>& space : _knobs->spaces) {
        if (space) {
            space->refreshMenu();
            space->refreshProjectDefault();
        }
    }
}

void
USDOpenPBR::appendNodeContentHash(ContentHasher& h) const
{
    for (const std::unique_ptr<OcioSpaceKnobs>& space : _knobs->spaces) {
        if (space) {
            space->appendHash(h);
        }
    }
}

void
USDOpenPBR::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    SceneNodeAuthoring::forgetDeletedTextureSourceIfConnected(*this, inputNo);
}

void
USDOpenPBR::onInputSourceDeleted(int inputNo,
                                 const std::string& sourceName)
{
    SceneNodeAuthoring::recordDeletedTextureSource(*this, inputNo, sourceName);
}

bool
USDOpenPBR::authorLayer(const SceneLayerEdit& edit,
                        const LiveTextureSourceList& liveTextures,
                        std::string* errorMessage) const
{
    PXR_NS::SdfPath path;

    if (!SceneNodeAuthoring::getPrimPath(_knobs->primPath.lock(), &path, errorMessage)) {
        return false;
    }
    PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, errorMessage);
    if (!stage) {
        return false;
    }
    KnobIPtr values[kUSDOpenPBRSurfaceInputCount];
    for (int i = 0; i < kUSDOpenPBRSurfaceInputCount; ++i) {
        values[i] = _knobs->values[i].lock();
        if (!values[i]) {
            *errorMessage = tr("The node is being destroyed").toStdString();

            return false;
        }
    }
    KnobBoolPtr useAlpha = _knobs->useAlpha.lock();
    if (!useAlpha) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return false;
    }

    using SceneNodeAuthoring::authorValue;
    using SceneNodeAuthoring::isAnimated;
    const QString pathString = QString::fromStdString(path.GetString());
    PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterial::Define(stage, path);
    PXR_NS::UsdShadeShader surface = material ? defineShader(stage, path, kSurfaceName, kUSDOpenPBRNodeDef) : PXR_NS::UsdShadeShader();
    const PXR_NS::UsdShadeOutput surfaceOutput = surface ? surface.CreateOutput(PXR_NS::TfToken("out"), PXR_NS::SdfValueTypeNames->Token) : PXR_NS::UsdShadeOutput();
    if (!material || !surfaceOutput || !material.CreateSurfaceOutput(PXR_NS::TfToken("mtlx")).ConnectToSource(surfaceOutput)) {
        *errorMessage = tr("USD could not define a material at %1.").arg(pathString).toStdString();

        return false;
    }

    // Each image input recorded once, for both networks to read.
    LiveTextureSource recorded[kUSDOpenPBRInputCount];
    bool isLive[kUSDOpenPBRInputCount];
    for (int n = 0; n < kUSDOpenPBRInputCount; ++n) {
        const LiveTextureSource* source = getLiveTexture(liveTextures, n);
        isLive[n] = source != nullptr;
        if (source) {
            recorded[n] = SceneNodeAuthoring::recordLiveTexture(edit, *source);
        }
    }
    // Where each surface input's texture comes from; neither for an untextured one.
    struct TextureSource {
        const LiveTextureSource* live = nullptr;
        std::string file;
    };
    TextureSource sources[kUSDOpenPBRSurfaceInputCount];
    for (int i = 0; i < kUSDOpenPBRSurfaceInputCount; ++i) {
        const int liveInput = liveInputOf(kUSDOpenPBRInputSpecs[i].name);
        if ((liveInput >= 0) && isLive[liveInput]) {
            sources[i].live = &recorded[liveInput];
        } else if (KnobFilePtr texture = _knobs->textures[i].lock()) {
            sources[i].file = SceneNodeAuthoring::getAnchoredFilePath(texture);
        }
    }
    // The image input whose alpha, times Geometry Opacity, is the opacity: the base colour, the colour
    // a lit surface shows, or failing that the emission colour. Only while Geometry Opacity has
    // neither an image nor a texture file of its own.
    const int opacityIndex = inputIndexOf("geometry_opacity");
    int alphaFrom = -1;
    if (useAlpha->getValue() && (opacityIndex >= 0) && !sources[opacityIndex].live && sources[opacityIndex].file.empty()) {
        if (isLive[kUSDOpenPBRInputBaseColor]) {
            alphaFrom = kUSDOpenPBRInputBaseColor;
        } else if (isLive[kUSDOpenPBRInputEmissionColor]) {
            alphaFrom = kUSDOpenPBRInputEmissionColor;
        }
    }

    // Geometry Opacity multiplies the image alpha; left out while it is a constant 1.
    const KnobIPtr opacityKnob = (alphaFrom >= 0) ? values[opacityIndex] : KnobIPtr();
    const bool opacityScales = opacityKnob
        && (isAnimated(opacityKnob) || (knobValueOf(kUSDOpenPBRInputSpecs[opacityIndex], opacityKnob, edit.firstFrame) != defaultValueOf(kUSDOpenPBRInputSpecs[opacityIndex])));

    auto fileAuthor = [&edit](const TextureSource& source) -> AuthorFileFunc {
        if (source.live) {
            const LiveTextureSource* live = source.live;

            return [&edit, live](const PXR_NS::UsdAttribute& file) {
                return authorValue(file, edit, live->varying, [live](double frame) { return PXR_NS::SdfAssetPath(live->getUri(frame)); });
            };
        }
        const std::string texturePath = source.file;

        return [texturePath](const PXR_NS::UsdAttribute& file) {
            return file.Set(PXR_NS::SdfAssetPath(texturePath));
        };
    };

    // The colour space a file colour input is read in; empty for any other input.
    auto fileColorSpaceOf = [this](int i, const TextureSource& source) {
        std::string space;
        if ((kUSDOpenPBRInputSpecs[i].type == eUSDOpenPBRValueTypeColor3) && !source.live && _knobs->spaces[i]) {
            space = _knobs->spaces[i]->space();
            if (space.empty()) {
                space = _knobs->spaces[i]->workingSpace();
            }
        }

        return space;
    };

    PXR_NS::UsdShadeOutput texcoord;
    auto mtlxCoordinates = [&]() {
        if (!texcoord) {
            PXR_NS::UsdShadeShader reader = defineShader(stage, path, kTexCoordName, "ND_texcoord_vector2");
            if (reader) {
                texcoord = reader.CreateOutput(PXR_NS::TfToken("out"), PXR_NS::SdfValueTypeNames->Float2);
            }
        }

        return texcoord;
    };

    for (int i = 0; i < kUSDOpenPBRSurfaceInputCount; ++i) {
        const USDOpenPBRInputSpec& spec = kUSDOpenPBRInputSpecs[i];
        const TextureSource& source = sources[i];
        const PXR_NS::TfToken inputName(spec.name);
        const bool textured = source.live || !source.file.empty();
        if ((i == opacityIndex) && (alphaFrom >= 0)) {
            continue;
        }
        if (!textured) {
            const bool animated = isAnimated(values[i]);
            const KnobIPtr knob = values[i];
            if (!animated && (knobValueOf(spec, knob, edit.firstFrame) == defaultValueOf(spec))) {
                continue;
            }
            PXR_NS::UsdShadeInput input = surface.CreateInput(inputName, valueTypeOf(spec.type));
            bool authored = input && authorValue(input.GetAttr(), edit, animated, [&spec, &knob](double frame) { return knobValueOf(spec, knob, frame); });
            if (authored && (spec.type == eUSDOpenPBRValueTypeBoolean)) {
                authored = input.GetAttr().SetVariability(PXR_NS::SdfVariabilityUniform);
            }
            if (!authored) {
                *errorMessage = tr("USD could not author %1 on the material at %2.").arg(QString::fromUtf8(spec.name)).arg(pathString).toStdString();

                return false;
            }
            continue;
        }

        const std::string name = spec.name;
        const bool alphaSource = (alphaFrom >= 0) && (name == kLiveInputNames[alphaFrom]);
        const std::string colorSpace = fileColorSpaceOf(i, source);
        const std::string imageType = alphaSource ? "color4" : mtlxTypeOf(spec.type);
        const PXR_NS::SdfValueTypeName imageOutputType = alphaSource ? PXR_NS::SdfValueTypeNames->Color4f : valueTypeOf(spec.type);
        PXR_NS::UsdShadeOutput imageOutput;
        PXR_NS::UsdShadeOutput connected;
        PXR_NS::UsdShadeShader conversion;
        PXR_NS::UsdShadeInput input = surface.CreateInput(inputName, valueTypeOf(spec.type));
        bool authored = input && mtlxCoordinates()
            && authorMtlxImage(stage, edit, path, name, imageType, imageOutputType, fileAuthor(source), source.live, colorSpace, texcoord, &imageOutput);
        if (authored && alphaSource) {
            PXR_NS::UsdShadeShader alpha = defineShader(stage, path, name + "_alpha", "ND_extract_color4");
            const PXR_NS::UsdShadeInput alphaIn = alpha ? alpha.CreateInput(PXR_NS::TfToken("in"), PXR_NS::SdfValueTypeNames->Color4f) : PXR_NS::UsdShadeInput();
            const PXR_NS::UsdShadeInput alphaIndex = alpha ? alpha.CreateInput(PXR_NS::TfToken("index"), PXR_NS::SdfValueTypeNames->Int) : PXR_NS::UsdShadeInput();
            const PXR_NS::UsdShadeOutput alphaOut = alpha ? alpha.CreateOutput(PXR_NS::TfToken("out"), PXR_NS::SdfValueTypeNames->Float) : PXR_NS::UsdShadeOutput();
            const PXR_NS::UsdShadeInput opacity = surface.CreateInput(PXR_NS::TfToken("geometry_opacity"), PXR_NS::SdfValueTypeNames->Float);
            PXR_NS::UsdShadeOutput opacityOut = alphaOut;
            bool opacityAuthored = alphaIn && alphaIndex && alphaOut && opacity && alphaIn.ConnectToSource(imageOutput) && alphaIndex.Set(3);
            if (opacityAuthored && opacityScales) {
                PXR_NS::UsdShadeShader product = defineShader(stage, path, name + "_opacity", "ND_multiply_float");
                const PXR_NS::UsdShadeInput knobIn = product ? product.CreateInput(PXR_NS::TfToken("in1"), PXR_NS::SdfValueTypeNames->Float) : PXR_NS::UsdShadeInput();
                const PXR_NS::UsdShadeInput alphaProduct = product ? product.CreateInput(PXR_NS::TfToken("in2"), PXR_NS::SdfValueTypeNames->Float) : PXR_NS::UsdShadeInput();
                opacityOut = product ? product.CreateOutput(PXR_NS::TfToken("out"), PXR_NS::SdfValueTypeNames->Float) : PXR_NS::UsdShadeOutput();
                const USDOpenPBRInputSpec& opacitySpec = kUSDOpenPBRInputSpecs[opacityIndex];
                opacityAuthored = knobIn && alphaProduct && opacityOut && alphaProduct.ConnectToSource(alphaOut)
                    && authorValue(knobIn.GetAttr(), edit, isAnimated(opacityKnob), [&opacitySpec, &opacityKnob](double frame) { return knobValueOf(opacitySpec, opacityKnob, frame); });
            }
            authored = opacityAuthored && opacity.ConnectToSource(opacityOut)
                && authorMtlxConversion(stage, path, name + "_rgb", "ND_convert_color4_color3", PXR_NS::SdfValueTypeNames->Color4f,
                                        imageOutput, PXR_NS::SdfValueTypeNames->Color3f, &conversion, &connected);
        } else if (authored && isNormalInput(name)) {
            authored = authorMtlxConversion(stage, path, name + "_normalmap", "ND_normalmap_float", PXR_NS::SdfValueTypeNames->Vector3f,
                                            imageOutput, PXR_NS::SdfValueTypeNames->Vector3f, &conversion, &connected);
        } else {
            connected = imageOutput;
        }
        if (!authored || !input.ConnectToSource(connected)) {
            *errorMessage = tr("USD could not author the %1 texture of the material at %2.").arg(QString::fromStdString(name)).arg(pathString).toStdString();

            return false;
        }
    }

    // The universal preview, for readers with no MaterialX.
    PXR_NS::UsdShadeShader preview = defineShader(stage, path, kPreviewName, "UsdPreviewSurface");
    const PXR_NS::UsdShadeOutput previewOutput = preview ? preview.CreateOutput(PXR_NS::TfToken("surface"), PXR_NS::SdfValueTypeNames->Token) : PXR_NS::UsdShadeOutput();
    const PXR_NS::UsdShadeInput previewMode = preview ? preview.CreateInput(PXR_NS::TfToken("opacityMode"), PXR_NS::SdfValueTypeNames->Token) : PXR_NS::UsdShadeInput();
    // Geometry Opacity is coverage, a cutout, not glass.
    if (!previewOutput || !material.CreateSurfaceOutput().ConnectToSource(previewOutput) || !previewMode || !previewMode.Set(PXR_NS::TfToken("presence"))) {
        *errorMessage = tr("USD could not author the preview surface of the material at %1.").arg(pathString).toStdString();

        return false;
    }
    const struct {
        const char* previewInput;
        const char* input;
        // The input multiplying it, or null.
        const char* weight;
        bool isColor;
        bool isNormal;
    } mappings[] = {
        { "diffuseColor", "base_color", "base_weight", true, false },
        { "metallic", "base_metalness", nullptr, false, false },
        { "roughness", "specular_roughness", nullptr, false, false },
        { "ior", "specular_ior", nullptr, false, false },
        { "clearcoat", "coat_weight", nullptr, false, false },
        { "clearcoatRoughness", "coat_roughness", nullptr, false, false },
        { "emissiveColor", "emission_color", "emission_luminance", true, false },
        { "opacity", "geometry_opacity", nullptr, false, false },
        { "normal", "geometry_normal", nullptr, false, true },
    };
    PXR_NS::UsdShadeOutput previewCoordinates;
    auto previewReader = [&]() {
        if (!previewCoordinates) {
            PXR_NS::UsdShadeShader reader = defineShader(stage, path, kPreviewReaderName, "UsdPrimvarReader_float2");
            const PXR_NS::UsdShadeInput varname = reader ? reader.CreateInput(PXR_NS::TfToken("varname"), PXR_NS::SdfValueTypeNames->String) : PXR_NS::UsdShadeInput();
            if (varname && varname.Set(std::string("st"))) {
                previewCoordinates = reader.CreateOutput(PXR_NS::TfToken("result"), PXR_NS::SdfValueTypeNames->Float2);
            }
        }

        return previewCoordinates;
    };
    PXR_NS::UsdShadeShader alphaTexture;
    for (const auto& mapping : mappings) {
        const int index = inputIndexOf(mapping.input);
        if ((index < 0) || ((index == opacityIndex) && (alphaFrom >= 0))) {
            continue;
        }
        const USDOpenPBRInputSpec& spec = kUSDOpenPBRInputSpecs[index];
        const TextureSource& source = sources[index];
        const bool textured = source.live || !source.file.empty();
        if (mapping.isNormal && !textured) {
            continue;
        }
        const KnobIPtr knob = values[index];
        const int weightIndex = mapping.weight ? inputIndexOf(mapping.weight) : -1;
        const KnobIPtr weight = (weightIndex >= 0) ? values[weightIndex] : KnobIPtr();
        const PXR_NS::SdfValueTypeName previewType = mapping.isNormal ? PXR_NS::SdfValueTypeNames->Normal3f
            : mapping.isColor                                         ? PXR_NS::SdfValueTypeNames->Color3f
                                                                      : PXR_NS::SdfValueTypeNames->Float;
        PXR_NS::UsdShadeInput input = preview.CreateInput(PXR_NS::TfToken(mapping.previewInput), previewType);
        bool authored = bool(input);
        if (authored && textured) {
            std::function<float(double)> scaleAt;
            if (weight) {
                const USDOpenPBRInputSpec& weightSpec = kUSDOpenPBRInputSpecs[weightIndex];
                scaleAt = [&weightSpec, weight](double frame) { return knobValueOf(weightSpec, weight, frame).Get<float>(); };
            }
            const bool alphaSource = (alphaFrom >= 0) && (std::string(mapping.input) == kLiveInputNames[alphaFrom]);
            std::function<float(double)> alphaScaleAt;
            if (alphaSource && opacityScales) {
                const USDOpenPBRInputSpec& opacitySpec = kUSDOpenPBRInputSpecs[opacityIndex];
                alphaScaleAt = [&opacitySpec, opacityKnob](double frame) { return knobValueOf(opacitySpec, opacityKnob, frame).Get<float>(); };
            }
            PXR_NS::UsdShadeShader texture;
            const std::string fileColorSpace = fileColorSpaceOf(index, source);
            const bool linear = !fileColorSpace.empty() && _knobs->spaces[index] && (fileColorSpace == _knobs->spaces[index]->workingSpace());
            authored = previewReader()
                && authorPreviewTexture(stage, edit, path, mapping.previewInput, fileAuthor(source), source.live, mapping.isColor, mapping.isNormal,
                                        fileColorSpace, linear, (weight && isAnimated(weight)) || (alphaSource && isAnimated(opacityKnob)), scaleAt, alphaScaleAt,
                                        previewCoordinates, input, &texture);
            if (authored && alphaSource) {
                alphaTexture = texture;
            }
        } else if (authored) {
            const bool animated = isAnimated(knob) || (weight && isAnimated(weight));
            authored = authorValue(input.GetAttr(), edit, animated, [&spec, &knob, &weight, weightIndex](double frame) {
                PXR_NS::VtValue value = knobValueOf(spec, knob, frame);
                if (!weight) {
                    return value;
                }
                const float w = knobValueOf(kUSDOpenPBRInputSpecs[weightIndex], weight, frame).Get<float>();

                return PXR_NS::VtValue(value.Get<PXR_NS::GfVec3f>() * w);
            });
        }
        if (!authored) {
            *errorMessage = tr("USD could not author %1 on the preview surface of the material at %2.").arg(QString::fromUtf8(mapping.previewInput)).arg(pathString).toStdString();

            return false;
        }
    }
    if (alphaTexture && !SceneNodeAuthoring::connectOpacityToAlpha(preview, alphaTexture)) {
        *errorMessage = tr("USD could not author the opacity of the preview surface of the material at %1.").arg(pathString).toStdString();

        return false;
    }

    return true;
} // USDOpenPBR::authorLayer

StatusEnum
USDOpenPBR::renderScene(const SceneRenderActionArgs& args,
                        ScenePayload* outputScene,
                        std::string* errorMessage)
{
    // The image inputs' identities and hashes, without rendering them: the layer reads nothing
    // else of them, so an upstream image edit re-authors this layer and no other.
    LiveTextureSourceList liveTextures(kUSDOpenPBRInputCount);
    ContentHasher facts;
    for (int i = 0; i < kUSDOpenPBRInputCount; ++i) {
        const bool connected = SceneNodeAuthoring::getLiveTextureSource(*this, i, kLiveTextureLayer, &liveTextures[i]);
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
    QStringList warnings;
    for (int i = 0; i < kUSDOpenPBRSurfaceInputCount; ++i) {
        KnobFilePtr texture = _knobs->textures[i].lock();
        if (!texture || getLiveTexture(liveTextures, liveInputOf(kUSDOpenPBRInputSpecs[i].name))) {
            continue;
        }
        const std::string texturePath = SceneNodeAuthoring::getAnchoredFilePath(texture);
        if (!texturePath.empty() && PXR_NS::ArGetResolver().Resolve(texturePath).IsEmpty()) {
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
        const std::string uri = source.getUri(args.time);
        const std::string failure = SceneNodeAuthoring::getLiveTextureFailure(source, args.time);
        if (!failure.empty()) {
            warnings.push_back(tr("The live texture %1 shows magenta, the missing-texture colour: %2.").arg(QString::fromStdString(uri)).arg(QString::fromStdString(failure)));
        }
    }
    if (warnings.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QString::fromUtf8("\n")).toStdString());
    }

    return eStatusOK;
} // USDOpenPBR::renderScene

NATRON_NAMESPACE_EXIT
