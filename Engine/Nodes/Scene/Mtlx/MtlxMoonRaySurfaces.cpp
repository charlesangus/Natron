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

#include "MtlxMoonRaySurfaces.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXMOONRAYSURFACES_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/value.h>
#ifdef NATRON_MTLXMOONRAYSURFACES_CPP_RESTORE_EMIT
#undef NATRON_MTLXMOONRAYSURFACES_CPP_RESTORE_EMIT
#define emit
#endif

#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayTerminals.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
using Conversion = MtlxMoonRayConversion;
using Table = std::vector<MtlxMoonRaySurfaceInput>;
using Classes = std::shared_ptr<const std::set<std::string>>;

const float kTwoPi = 6.28318530717958647692f;

// The default lumacoeffs of ND_luminance_color3, so a folded constant matches the shader.
const GfVec3f kLumaCoeffs(0.2722287f, 0.6740818f, 0.0536895f);

const char kNoClosures[] = "MoonRay has no closure shaders to build a surface from";
const char kNoThinFilm[] = "DwaBaseMaterial's iridescence is an artistic hue ramp, not a thin film";
const char kNoVolume[] = "DwaBaseMaterial's refraction has no interior volume";
const char kNormalMapOnly[] = "DwaBaseMaterial takes a shading normal only from a normal map";
const char kTangentFromRotation[] = "the anisotropy direction comes from the rotation alone";
const char kUntintedReflection[] = "DwaBaseMaterial's dielectric reflection has no colour";
const char kAnisotropyCurve[] = "DwaBaseMaterial stretches the roughness by a different curve";
const char kIsotropicCoat[] = "DwaBaseMaterial's clearcoat is isotropic";
const char kIsotropicScattering[] = "DwaBaseMaterial's diffusion profile is isotropic";
const char kNoEnergyCompensation[] = "DwaBaseMaterial has no energy compensation control";
const char kCombinesClosures[] = "combines closures, and MoonRay has no closure shaders to compose while a DwaBaseMaterial's lobes are fixed";

// From DwaBaseMaterial's class JSON: the attributes the tables write that are not bindable.
const char* const kUnbindable[] = { "refractive_index", "clearcoat_refractive_index", "thin_geometry", "dispersion_abbe_number", "use_dispersion", "independent_transmission_refractive_index", "use_independent_transmission_refractive_index", "use_independent_transmission_roughness", "use_independent_clearcoat_normal", "bssrdf", "show_diffuse", "show_specular", "show_transmission", "show_clearcoat", "show_fuzz", "show_emission" };

const Table&
standardSurfaceTable()
{
    static const Table table = {
        { "base", "albedo", Conversion::Computed, "times base_color, for albedo and metallic_color", false },
        { "base_color", "albedo", Conversion::Computed, "times base; also the metallic_color, and mixed toward subsurface_color by the subsurface weight", false },
        { "diffuse_roughness", "diffuse_roughness", Conversion::Direct, "", false },
        { "metalness", "metallic", Conversion::Direct, "", false },
        { "specular", "specular", Conversion::Direct, "", false },
        { "specular_color", "metallic_edge_color", Conversion::Computed, "the metal's edge colour; DwaBaseMaterial's dielectric reflection has no colour", true },
        { "specular_roughness", "roughness", Conversion::Direct, "", false },
        { "specular_IOR", "refractive_index", Conversion::Direct, "", false },
        { "specular_anisotropy", "anisotropy", Conversion::Direct, kAnisotropyCurve, true },
        { "specular_rotation", "shading_tangent", Conversion::Computed, "a fraction of a turn, made a tangent-space direction; a connected value keeps the tangent", false },
        { "transmission", "transmission", Conversion::Direct, "", false },
        { "transmission_color", "transmission_color", Conversion::Direct, "", false },
        { "transmission_depth", "", Conversion::Dropped, kNoVolume, true },
        { "transmission_scatter", "", Conversion::Dropped, kNoVolume, true },
        { "transmission_scatter_anisotropy", "", Conversion::Dropped, kNoVolume, true },
        { "transmission_dispersion", "dispersion_abbe_number", Conversion::Computed, "the Abbe number, with use_dispersion on above 0; MoonRay's dispersion model differs", true },
        { "transmission_extra_roughness", "independent_transmission_roughness", Conversion::Computed, "added to specular_roughness, with use_independent_transmission_roughness on", false },
        { "subsurface", "scattering_radius", Conversion::Computed, "times subsurface_scale; DwaBaseMaterial scatters fully or not at all, so a partial weight shortens the radius instead", true },
        { "subsurface_color", "albedo", Conversion::Computed, "albedo is mixed toward it by the subsurface weight", false },
        { "subsurface_radius", "scattering_color", Conversion::Direct, "the per-channel scattering distance", false },
        { "subsurface_scale", "scattering_radius", Conversion::Computed, "times the subsurface weight", false },
        { "subsurface_anisotropy", "", Conversion::Dropped, kIsotropicScattering, true },
        { "sheen", "fuzz", Conversion::Computed, "sheen is modelled as fuzz, shown when the weight is not 0", true },
        { "sheen_color", "fuzz_albedo", Conversion::Direct, "", false },
        { "sheen_roughness", "fuzz_roughness", Conversion::Direct, "", false },
        { "coat", "clearcoat", Conversion::Computed, "shown when the weight is not 0", false },
        { "coat_color", "clearcoat_attenuation_color", Conversion::Computed, "an absorbing clearcoat of unit thickness tints what lies under it", true },
        { "coat_roughness", "clearcoat_roughness", Conversion::Direct, "", false },
        { "coat_anisotropy", "", Conversion::Dropped, kIsotropicCoat, true },
        { "coat_rotation", "", Conversion::Dropped, kIsotropicCoat, true },
        { "coat_IOR", "clearcoat_refractive_index", Conversion::Direct, "", false },
        { "coat_normal", "", Conversion::Dropped, kNormalMapOnly, false },
        { "coat_affect_color", "", Conversion::Dropped, "DwaBaseMaterial does not darken or saturate under the clearcoat", true },
        { "coat_affect_roughness", "", Conversion::Dropped, "DwaBaseMaterial does not roughen what lies under the clearcoat", true },
        { "thin_film_thickness", "", Conversion::Dropped, kNoThinFilm, true },
        { "thin_film_IOR", "", Conversion::Dropped, kNoThinFilm, true },
        { "emission", "emission", Conversion::Computed, "times emission_color; shown when not 0", false },
        { "emission_color", "emission", Conversion::Computed, "times emission", false },
        { "opacity", "presence", Conversion::Computed, "the channels' luminance; a coloured opacity cannot be kept", false },
        { "thin_walled", "thin_geometry", Conversion::Direct, "", false },
        { "normal", "", Conversion::Dropped, kNormalMapOnly, false },
        { "tangent", "", Conversion::Dropped, kTangentFromRotation, false },
    };
    return table;
}

const Table&
openPbrTable()
{
    static const Table table = {
        { "base_weight", "albedo", Conversion::Computed, "times base_color, for albedo and metallic_color", false },
        { "base_color", "albedo", Conversion::Computed, "times base_weight; also the metallic_color, and mixed toward subsurface_color by the subsurface weight", false },
        { "base_diffuse_roughness", "diffuse_roughness", Conversion::Direct, "", false },
        { "base_metalness", "metallic", Conversion::Direct, "", false },
        { "specular_weight", "specular", Conversion::Direct, "", false },
        { "specular_color", "metallic_edge_color", Conversion::Computed, "the metal's edge colour; DwaBaseMaterial's dielectric reflection has no colour", true },
        { "specular_roughness", "roughness", Conversion::Direct, "", false },
        { "specular_ior", "refractive_index", Conversion::Direct, "", false },
        { "specular_roughness_anisotropy", "anisotropy", Conversion::Direct, kAnisotropyCurve, true },
        { "transmission_weight", "transmission", Conversion::Direct, "", false },
        { "transmission_color", "transmission_color", Conversion::Direct, "", false },
        { "transmission_depth", "", Conversion::Dropped, kNoVolume, true },
        { "transmission_scatter", "", Conversion::Dropped, kNoVolume, true },
        { "transmission_scatter_anisotropy", "", Conversion::Dropped, kNoVolume, true },
        { "transmission_dispersion_scale", "use_dispersion", Conversion::Computed, "on above 0; the Abbe number is divided by it", true },
        { "transmission_dispersion_abbe_number", "dispersion_abbe_number", Conversion::Computed, "divided by transmission_dispersion_scale; MoonRay's dispersion model differs", true },
        { "subsurface_weight", "scattering_radius", Conversion::Computed, "times subsurface_radius; DwaBaseMaterial scatters fully or not at all, so a partial weight shortens the radius instead", true },
        { "subsurface_color", "albedo", Conversion::Computed, "albedo is mixed toward it by the subsurface weight", false },
        { "subsurface_radius", "scattering_radius", Conversion::Computed, "times the subsurface weight", false },
        { "subsurface_radius_scale", "scattering_color", Conversion::Direct, "the per-channel ratio of the scattering distance", false },
        { "subsurface_scatter_anisotropy", "", Conversion::Dropped, kIsotropicScattering, true },
        { "fuzz_weight", "fuzz", Conversion::Computed, "shown when not 0", false },
        { "fuzz_color", "fuzz_albedo", Conversion::Direct, "", false },
        { "fuzz_roughness", "fuzz_roughness", Conversion::Direct, "", false },
        { "coat_weight", "clearcoat", Conversion::Computed, "shown when not 0", false },
        { "coat_color", "clearcoat_attenuation_color", Conversion::Computed, "an absorbing clearcoat of unit thickness tints what lies under it", true },
        { "coat_roughness", "clearcoat_roughness", Conversion::Direct, "", false },
        { "coat_roughness_anisotropy", "", Conversion::Dropped, kIsotropicCoat, true },
        { "coat_ior", "clearcoat_refractive_index", Conversion::Direct, "", false },
        { "coat_darkening", "", Conversion::Dropped, "DwaBaseMaterial does not darken under the clearcoat", true },
        { "thin_film_weight", "", Conversion::Dropped, kNoThinFilm, true },
        { "thin_film_thickness", "", Conversion::Dropped, kNoThinFilm, true },
        { "thin_film_ior", "", Conversion::Dropped, kNoThinFilm, true },
        { "emission_luminance", "emission", Conversion::Computed, "times emission_color; shown when not 0", false },
        { "emission_color", "emission", Conversion::Computed, "times emission_luminance", false },
        { "geometry_opacity", "presence", Conversion::Direct, "", false },
        { "geometry_thin_walled", "thin_geometry", Conversion::Direct, "", false },
        { "geometry_normal", "", Conversion::Dropped, kNormalMapOnly, false },
        { "geometry_coat_normal", "", Conversion::Dropped, kNormalMapOnly, false },
        { "geometry_tangent", "", Conversion::Dropped, kTangentFromRotation, false },
        { "geometry_coat_tangent", "", Conversion::Dropped, kIsotropicCoat, false },
    };
    return table;
}

const Table&
usdPreviewSurfaceTable()
{
    static const Table table = {
        { "diffuseColor", "albedo", Conversion::Computed, "also the metallic_color", false },
        { "emissiveColor", "emission", Conversion::Computed, "shown when not black", false },
        { "useSpecularWorkflow", "metallic", Conversion::Computed, "the specular workflow turns metallic off and derives refractive_index from specularColor", true },
        { "specularColor", "refractive_index", Conversion::Computed, "only with the specular workflow: its luminance is the reflectance at normal incidence, made an index; the colour is lost", true },
        { "metallic", "metallic", Conversion::Computed, "0 with the specular workflow", false },
        { "roughness", "roughness", Conversion::Direct, "", false },
        { "clearcoat", "clearcoat", Conversion::Computed, "shown when not 0", false },
        { "clearcoatRoughness", "clearcoat_roughness", Conversion::Direct, "", false },
        { "opacity", "presence", Conversion::Computed, "presence, or a 0 or 1 cutout when opacityThreshold is above 0", false },
        { "opacityMode", "", Conversion::Dropped, "presence always cuts out; DwaBaseMaterial has no transparency that does not refract", true },
        { "opacityThreshold", "presence", Conversion::Computed, "opacity at or above it is opaque, below it clear", false },
        { "ior", "refractive_index", Conversion::Computed, "unless the specular workflow derives the index from specularColor", false },
        { "normal", "", Conversion::Dropped, kNormalMapOnly, true },
        { "displacement", "", Conversion::Dropped, "displacement is a separate terminal", true },
        { "occlusion", "", Conversion::Dropped, "MoonRay computes its own occlusion", true },
    };
    return table;
}

const Table&
gltfPbrTable()
{
    static const Table table = {
        { "base_color", "albedo", Conversion::Computed, "also the metallic_color, and the transmission_color when transmission is on", false },
        { "metallic", "metallic", Conversion::Direct, "", false },
        { "roughness", "roughness", Conversion::Direct, "", false },
        { "normal", "", Conversion::Dropped, kNormalMapOnly, false },
        { "tangent", "", Conversion::Dropped, kTangentFromRotation, false },
        { "occlusion", "", Conversion::Dropped, "glTF applies it to indirect light only; MoonRay computes its own occlusion", true },
        { "transmission", "transmission", Conversion::Direct, "", false },
        { "specular", "specular", Conversion::Direct, "", false },
        { "specular_color", "", Conversion::Dropped, kUntintedReflection, true },
        { "ior", "refractive_index", Conversion::Direct, "", false },
        { "alpha", "presence", Conversion::Computed, "used by the mask and blend modes", false },
        { "alpha_mode", "presence", Conversion::Computed, "opaque leaves presence at 1, mask cuts out at alpha_cutoff, blend uses alpha", false },
        { "alpha_cutoff", "presence", Conversion::Computed, "alpha at or above it is opaque in the mask mode", false },
        { "iridescence", "", Conversion::Dropped, kNoThinFilm, true },
        { "iridescence_ior", "", Conversion::Dropped, kNoThinFilm, true },
        { "iridescence_thickness", "", Conversion::Dropped, kNoThinFilm, true },
        { "sheen_color", "fuzz_albedo", Conversion::Computed, "fuzz is shown at full weight unless the colour is black; glTF's sheen model differs", true },
        { "sheen_roughness", "fuzz_roughness", Conversion::Direct, "", false },
        { "clearcoat", "clearcoat", Conversion::Computed, "shown when not 0", false },
        { "clearcoat_roughness", "clearcoat_roughness", Conversion::Direct, "", false },
        { "clearcoat_normal", "", Conversion::Dropped, kNormalMapOnly, false },
        { "emissive", "emission", Conversion::Computed, "times emissive_strength; shown when not black", false },
        { "emissive_strength", "emission", Conversion::Computed, "times emissive", false },
        { "thickness", "", Conversion::Dropped, kNoVolume, true },
        { "attenuation_distance", "", Conversion::Dropped, kNoVolume, true },
        { "attenuation_color", "", Conversion::Dropped, kNoVolume, true },
        { "anisotropy_strength", "anisotropy", Conversion::Direct, kAnisotropyCurve, true },
        { "anisotropy_rotation", "shading_tangent", Conversion::Computed, "radians, made a tangent-space direction; a connected value keeps the tangent", false },
        { "dispersion", "dispersion_abbe_number", Conversion::Computed, "20 over it is the Abbe number, with use_dispersion on above 0; MoonRay's dispersion model differs", true },
    };
    return table;
}

const Table&
disneyPrincipledTable()
{
    static const Table table = {
        { "baseColor", "albedo", Conversion::Computed, "also the metallic_color, the transmission_color and the tint sheenTint blends toward", false },
        { "metallic", "metallic", Conversion::Direct, "", false },
        { "roughness", "roughness", Conversion::Direct, "", false },
        { "anisotropic", "anisotropy", Conversion::Direct, kAnisotropyCurve, true },
        { "specular", "refractive_index", Conversion::Computed, "0.08 times it is the reflectance at normal incidence, made an index", false },
        { "specularTint", "", Conversion::Dropped, kUntintedReflection, true },
        { "sheen", "fuzz", Conversion::Computed, "sheen is modelled as fuzz, shown when not 0", true },
        { "sheenTint", "fuzz_albedo", Conversion::Computed, "a blend from white to the base colour", false },
        { "clearcoat", "clearcoat", Conversion::Computed, "a fainter lobe of fixed index in the source model; shown when not 0", true },
        { "clearcoatGloss", "clearcoat_roughness", Conversion::Computed, "one minus it", true },
        { "specTrans", "transmission", Conversion::Direct, "", false },
        { "ior", "independent_transmission_refractive_index", Conversion::Computed, "the refraction's own index, since specular sets the reflection's", false },
        { "subsurface", "scattering_radius", Conversion::Computed, "a diffuse blend in the source model; DwaBaseMaterial scatters this far instead", true },
        { "subsurfaceDistance", "scattering_color", Conversion::Direct, "the per-channel scattering distance", true },
    };
    return table;
}

const Table&
lamaDiffuseTable()
{
    static const Table table = {
        { "color", "albedo", Conversion::Direct, "", false },
        { "roughness", "diffuse_roughness", Conversion::Direct, "", false },
        { "normal", "", Conversion::Dropped, kNormalMapOnly, false },
        { "energyCompensation", "", Conversion::Dropped, kNoEnergyCompensation, true },
    };
    return table;
}

const Table&
lamaConductorTable()
{
    static const Table table = {
        { "tint", "metallic_color", Conversion::Computed, "multiplies the colours at normal incidence and at the edge", false },
        { "fresnelMode", "metallic_color", Conversion::Computed, "artistic reads reflectivity and edgeColor; scientific derives the colour at normal incidence from IOR and extinction", false },
        { "IOR", "metallic_color", Conversion::Computed, "scientific mode: with extinction, the reflectance at normal incidence; the edge stays white", true },
        { "extinction", "metallic_color", Conversion::Computed, "scientific mode: with IOR, the reflectance at normal incidence; the edge stays white", true },
        { "reflectivity", "metallic_color", Conversion::Computed, "artistic mode", false },
        { "edgeColor", "metallic_edge_color", Conversion::Computed, "artistic mode", false },
        { "roughness", "roughness", Conversion::Direct, "", false },
        { "normal", "", Conversion::Dropped, kNormalMapOnly, false },
        { "anisotropy", "anisotropy", Conversion::Direct, kAnisotropyCurve, true },
        { "anisotropyDirection", "", Conversion::Dropped, kTangentFromRotation, false },
        { "anisotropyRotation", "shading_tangent", Conversion::Computed, "a fraction of a clockwise turn, made a tangent-space direction; a connected value keeps the tangent", false },
    };
    return table;
}

const Table&
lamaDielectricTable()
{
    static const Table table = {
        { "reflectionTint", "", Conversion::Dropped, kUntintedReflection, true },
        { "transmissionTint", "transmission_color", Conversion::Direct, "", false },
        { "fresnelMode", "refractive_index", Conversion::Computed, "artistic derives the index from reflectivity, scientific takes IOR", false },
        { "IOR", "refractive_index", Conversion::Computed, "scientific mode", false },
        { "reflectivity", "refractive_index", Conversion::Computed, "artistic mode: the reflectance at normal incidence, made an index", false },
        { "roughness", "roughness", Conversion::Direct, "", false },
        { "normal", "", Conversion::Dropped, kNormalMapOnly, false },
        { "anisotropy", "anisotropy", Conversion::Direct, kAnisotropyCurve, true },
        { "direction", "", Conversion::Dropped, kTangentFromRotation, false },
        { "rotation", "shading_tangent", Conversion::Computed, "a fraction of a clockwise turn, made a tangent-space direction; a connected value keeps the tangent", false },
        { "absorptionColor", "", Conversion::Dropped, kNoVolume, true },
        { "absorptionRadius", "", Conversion::Dropped, kNoVolume, true },
        { "scatterColor", "", Conversion::Dropped, kNoVolume, true },
        { "scatterAnisotropy", "", Conversion::Dropped, kNoVolume, true },
    };
    return table;
}

const Table&
lamaSssTable()
{
    static const Table table = {
        { "color", "albedo", Conversion::Direct, "", false },
        { "normal", "", Conversion::Dropped, kNormalMapOnly, false },
        { "sssRadius", "scattering_color", Conversion::Computed, "millimetres per channel: its largest channel scales scattering_radius and the channels over it are the scattering colour", false },
        { "sssScale", "scattering_radius", Conversion::Computed, "times sssUnitLength and the radius' largest channel", false },
        { "sssMode", "bssrdf", Conversion::Computed, "the path-traced modes are the random walk, the diffusion modes normalized diffusion", true },
        { "sssIOR", "", Conversion::Dropped, "DwaBaseMaterial's scattering has no index of its own", true },
        { "sssAnisotropy", "", Conversion::Dropped, kIsotropicScattering, true },
        { "sssBleed", "", Conversion::Dropped, "DwaBaseMaterial has no bleed between scattering objects", true },
        { "sssFollowTopology", "", Conversion::Dropped, "DwaBaseMaterial's scattering does not follow the topology", true },
        { "sssSubset", "", Conversion::Dropped, "DwaBaseMaterial's scattering trace set is a scene object, not a name", true },
        { "sssContinuationRays", "", Conversion::Dropped, "DwaBaseMaterial has no continuation ray control", true },
        { "sssUnitLength", "scattering_radius", Conversion::Computed, "millimetres to scene units", false },
        { "mode", "", Conversion::Dropped, "DwaBaseMaterial scatters by reflection only", true },
        { "albedoInversionMethod", "", Conversion::Dropped, "DwaBaseMaterial inverts the albedo its own way", true },
    };
    return table;
}

const Table&
lamaTranslucentTable()
{
    static const Table table = {
        { "color", "diffuse_transmission_color", Conversion::Direct, "", false },
        { "roughness", "diffuse_roughness", Conversion::Direct, "", false },
        { "normal", "", Conversion::Dropped, kNormalMapOnly, false },
        { "energyCompensation", "", Conversion::Dropped, kNoEnergyCompensation, true },
    };
    return table;
}

const Table&
lamaSheenTable()
{
    static const Table table = {
        { "color", "fuzz_albedo", Conversion::Direct, "", false },
        { "roughness", "fuzz_roughness", Conversion::Direct, "DwaBaseMaterial's fuzz model differs", true },
        { "normal", "", Conversion::Dropped, kNormalMapOnly, false },
    };
    return table;
}

const Table&
lamaEmissionTable()
{
    static const Table table = {
        { "color", "emission", Conversion::Direct, "", false },
    };
    return table;
}

const Table&
surfaceUnlitTable()
{
    static const Table table = {
        { "emission", "emission", Conversion::Computed, "times emission_color; shown when not 0", false },
        { "emission_color", "emission", Conversion::Computed, "times emission", false },
        { "transmission", "", Conversion::Dropped, "DwaBaseMaterial has no transparency that does not refract", true },
        { "transmission_color", "", Conversion::Dropped, "DwaBaseMaterial has no transparency that does not refract", true },
        { "opacity", "presence", Conversion::Direct, "", false },
    };
    return table;
}

const Table&
surfaceConstructorTable()
{
    static const Table table = {
        { "bsdf", "", Conversion::Computed, "the DwaBaseMaterial of a lama lobe, or any other closure network under MoonRay's own surface shader", false },
        { "edf", "emission", Conversion::Computed, "a lama emission's colour, shown on the material", false },
        { "opacity", "presence", Conversion::Direct, "", false },
        { "thin_walled", "thin_geometry", Conversion::Direct, "", false },
    };
    return table;
}

bool
unbindable(const char* attribute)
{
    for (const char* name : kUnbindable) {
        if (std::string(name) == attribute) {
            return true;
        }
    }
    return false;
}

// A surface input or a value derived from inputs: a connection to a native output, or a constant.
struct Value {
    bool valid = false;
    bool connected = false;
    MtlxConnection connection;
    MtlxParameter parameter;
};

Value
constant(VtValue value, const char* type)
{
    Value result;
    result.valid = true;
    result.parameter = MtlxParameter { std::move(value), type, std::string() };
    return result;
}

Value
number(float v)
{
    return constant(VtValue(v), "float");
}

Value
colour(const GfVec3f& c)
{
    return constant(VtValue(c), "color3");
}

Value
flag(bool b)
{
    return constant(VtValue(b), "boolean");
}

Value
connectedTo(const MtlxConnection& connection)
{
    Value result;
    result.valid = true;
    result.connected = true;
    result.connection = connection;
    return result;
}

bool
isConstant(const Value& v)
{
    return v.valid && !v.connected;
}

bool
asFloat(const Value& v, float* out)
{
    if (!isConstant(v)) {
        return false;
    }
    const VtValue& x = v.parameter.value;
    if (x.IsHolding<float>()) {
        *out = x.UncheckedGet<float>();
    } else if (x.IsHolding<double>()) {
        *out = (float)x.UncheckedGet<double>();
    } else if (x.IsHolding<int>()) {
        *out = (float)x.UncheckedGet<int>();
    } else if (x.IsHolding<long>()) {
        *out = (float)x.UncheckedGet<long>();
    } else if (x.IsHolding<bool>()) {
        *out = x.UncheckedGet<bool>() ? 1.f : 0.f;
    } else {
        return false;
    }
    return true;
}

bool
asColour(const Value& v, GfVec3f* out)
{
    if (!isConstant(v) || !v.parameter.value.IsHolding<GfVec3f>()) {
        return false;
    }
    *out = v.parameter.value.UncheckedGet<GfVec3f>();
    return true;
}

bool
isConstantFloat(const Value& v, float expected)
{
    float f = 0.f;
    return asFloat(v, &f) && f == expected;
}

bool
grey(const GfVec3f& c)
{
    return c[0] == c[1] && c[1] == c[2];
}

// The index whose dielectric reflectance at normal incidence is f0. A reflectance of 1 has no finite
// index, so it is kept just below.
float
indexOfReflectance(float f0)
{
    const float root = std::sqrt(std::min(std::max(f0, 0.f), 0.9999f));
    return (1.f + root) / (1.f - root);
}

// MoonRay's shading normals are NormalMap scene objects bound to a material's normal attributes
// (input_normal and independent_clearcoat_normal on DwaBaseMaterial, normal on a closure leaf),
// which a Map cannot stand in for, so a normalmap node feeding input hands its decoded normal to
// an RgbToNormalMap bound to attribute on target instead. Returns whether the input was taken that
// way; a missing decoder class is left in missing, which the caller fails on.
bool
bindMoonRayNormalMap(MtlxExpansion& e,
                     const std::set<std::string>& classes,
                     const char* input,
                     MtlxNode* target,
                     const char* attribute,
                     const char* dial,
                     std::string* missing)
{
    const MtlxNode& source = e.source();
    const auto connection = source.connections.find(input);
    if (connection == source.connections.end() || source.defaulted.count(input)) {
        return false;
    }
    const MtlxNode* map = e.nativeNode(connection->second.node);
    if (!map || map->nodeDef.compare(0, 13, "ND_normalmap_") != 0) {
        return false;
    }
    static const char* const kDecoder = "ND_normalmap_vector2";
    if (!classes.count(kDecoder)) {
        if (missing->empty()) {
            *missing = kDecoder;
        }
        return true;
    }
    // MoonRay takes what a NormalMap returns as a render-space normal, so the tangent-space
    // colour goes through MoonRay's own normalmap first, which decodes it against the shading
    // normal and dPds. With no bitangent bound, that decoder's bitangent is dPds x N, where
    // MaterialX's is N x dPds, so its scale of (1, -1) mirrors the green axis back. With a dial its
    // scale is otherwise 1, because the dial carries the scale. Without one the decoder keeps the
    // map's own scale, whose y the normalmap expansion has already negated.
    MtlxNode decoder;
    decoder.nodeDef = kDecoder;
    decoder.category = "normalmap";
    decoder.type = "vector3";
    const auto colour = map->connections.find("in");
    const auto value = map->parameters.find("in");
    if (colour != map->connections.end()) {
        decoder.connections["in"] = colour->second;
    } else if (value != map->parameters.end()) {
        decoder.parameters["in"] = MtlxParameter { value->second.value, "vector3", value->second.colorSpace };
    }
    for (const char* dropped : { "normal", "tangent", "bitangent" }) {
        if (map->connections.count(dropped) && !map->defaulted.count(dropped)) {
            e.approximate(input);
        }
    }
    decoder.parameters["scale"] = MtlxParameter { VtValue(GfVec2f(1.f, -1.f)), "vector2", std::string() };
    const auto amount = map->parameters.find("scale");
    const auto amountConnection = map->connections.find("scale");
    if (!dial) {
        if (amountConnection != map->connections.end()) {
            decoder.parameters.erase("scale");
            decoder.connections["scale"] = amountConnection->second;
        } else if (amount != map->parameters.end() && amount->second.value.IsHolding<GfVec2f>()) {
            decoder.parameters["scale"] = amount->second;
        }
    }
    MtlxNode converter;
    converter.nodeDef = "RgbToNormalMap";
    converter.category = "RgbToNormalMap";
    converter.type = "vector3";
    converter.connections["input"] = MtlxConnection { e.addNode(std::string(input) + "_decode", std::move(decoder)), "out" };
    if (dial) {
        // The dial is one strength for both tangent axes, so a vector2 scale with unequal
        // components takes their mean. The normalmap expansion has already negated the y of the
        // scale, so it is negated back here.
        float scale = 1.f;
        bool uneven = false;
        if (amountConnection != map->connections.end()) {
            e.approximate(input);
        } else if (amount != map->parameters.end() && amount->second.value.IsHolding<GfVec2f>()) {
            const GfVec2f& axes = amount->second.value.UncheckedGet<GfVec2f>();
            scale = 0.5f * (axes[0] - axes[1]);
            uneven = axes[0] != -axes[1];
        }
        if (uneven) {
            e.approximate(input);
        }
        if (scale != 1.f) {
            e.approximate(input);
            target->parameters[dial] = MtlxParameter { VtValue(std::min(std::max(scale, 0.f), 1.f)), "float", std::string() };
        }
    }
    target->parameters.erase(attribute);
    target->connections[attribute] = MtlxConnection { e.addNode(std::string(input) + "_map", std::move(converter)), "out" };
    return true;
}

// A DwaBaseMaterial under construction, with the arithmetic its inputs need. Constants fold, so a
// surface whose computed inputs are all values needs no node besides the material.
class Builder {
public:
    Builder(MtlxExpansion& expansion, const std::set<std::string>& classes)
        : e(expansion)
        , _classes(classes)
        , _node(mtlxMoonRayMaterialNode())
    {
    }

    Value get(const char* input) const
    {
        Value result;
        const MtlxNode& source = e.source();
        const auto connection = source.connections.find(input);
        if (connection != source.connections.end()) {
            return connectedTo(connection->second);
        }
        const auto found = source.parameters.find(input);
        if ((found != source.parameters.end()) && !found->second.value.IsEmpty()) {
            result.valid = true;
            result.parameter = found->second;
        }
        return result;
    }

    // input names the MaterialX input a connection came from, noted when the attribute cannot take it.
    void set(const char* attribute, const Value& value, const char* input = nullptr)
    {
        if (!value.valid) {
            return;
        }
        if (value.connected) {
            if (unbindable(attribute)) {
                if (input) {
                    e.approximate(input);
                }
                return;
            }
            _node.parameters.erase(attribute);
            _node.connections[attribute] = value.connection;
        } else {
            _node.connections.erase(attribute);
            _node.parameters[attribute] = value.parameter;
        }
    }

    void applyDirect(const Table& table)
    {
        for (const MtlxMoonRaySurfaceInput& row : table) {
            if (row.conversion == Conversion::Direct) {
                set(row.attribute, get(row.input), row.input);
            }
        }
    }

    // A geometric input dropped without an approximation flag sits on its default geometric
    // property, which is connected; only a connection authored on it is worth a note. An input
    // bindNormalMap() took is not dropped, so it runs first.
    void noteAuthoredGeometry(const Table& table)
    {
        const MtlxNode& source = e.source();
        for (const MtlxMoonRaySurfaceInput& row : table) {
            if ((row.conversion != Conversion::Dropped) || row.approximate) {
                continue;
            }
            if (_normalMapped.count(row.input)) {
                continue;
            }
            if (source.connections.count(row.input) && !source.defaulted.count(row.input)) {
                e.approximate(row.input);
            }
        }
    }

    // Returns whether input was taken by a normal map; see bindMoonRayNormalMap().
    bool bindNormalMap(const char* input,
                       const char* attribute = "input_normal",
                       const char* dial = "input_normal_dial")
    {
        if (!bindMoonRayNormalMap(e, _classes, input, &_node, attribute, dial, &_missing)) {
            return false;
        }
        _normalMapped.insert(input);
        return true;
    }

    bool nonZero(const Value& v) const
    {
        float f = 0.f;
        if (asFloat(v, &f)) {
            return f != 0.f;
        }
        return v.valid && v.connected;
    }

    bool nonBlack(const Value& c) const
    {
        GfVec3f value;
        if (asColour(c, &value)) {
            return value[0] != 0.f || value[1] != 0.f || value[2] != 0.f;
        }
        return c.valid && c.connected;
    }

    // A lobe DwaBaseMaterial hides by default: its weight, and its switch on when the weight can be
    // anything but 0.
    void lobe(const char* weightAttribute, const char* showAttribute, const Value& weight, const char* input)
    {
        if (!weight.valid) {
            return;
        }
        set(weightAttribute, weight, input);
        set(showAttribute, flag(nonZero(weight)));
    }

    void emission(const Value& colourValue, const Value& strength)
    {
        const Value emitted = scaleColour("emission_weighted", colourValue, strength);
        if (!emitted.valid) {
            return;
        }
        set("emission", emitted);
        set("show_emission", flag(nonBlack(emitted)));
    }

    void clearcoatColour(const Value& c)
    {
        GfVec3f value;
        if (!c.valid || (asColour(c, &value) && value == GfVec3f(1.f))) {
            return;
        }
        set("clearcoat_attenuation_color", c);
        set("clearcoat_thickness", number(1.f));
    }

    // A rotation of turns times angle radians about the normal, as the tangent-space direction
    // shading_tangent holds.
    void rotation(const char* input, float radiansPerUnit)
    {
        const Value v = get(input);
        float amount = 0.f;
        if (asFloat(v, &amount)) {
            if (amount != 0.f) {
                const float angle = amount * radiansPerUnit;
                set("shading_tangent", constant(VtValue(GfVec2f(std::cos(angle), std::sin(angle))), "vector2"));
            }
        } else if (v.valid) {
            e.approximate(input);
        }
    }

    void dispersion(float abbe)
    {
        if (abbe > 0.f) {
            set("use_dispersion", flag(true));
            set("dispersion_abbe_number", number(abbe));
        }
    }

    Value mulFloat(const char* suffix, const Value& a, const Value& b)
    {
        if (!a.valid || !b.valid) {
            return a.valid ? a : b;
        }
        float x = 0.f;
        float y = 0.f;
        if (asFloat(a, &x) && asFloat(b, &y)) {
            return number(x * y);
        }
        if (isConstantFloat(a, 1.f)) {
            return b;
        }
        if (isConstantFloat(b, 1.f)) {
            return a;
        }
        if (isConstantFloat(a, 0.f) || isConstantFloat(b, 0.f)) {
            return number(0.f);
        }
        return op(suffix, "ND_multiply_float", "multiply", "float", { { "in1", a }, { "in2", b } });
    }

    Value addFloat(const char* suffix, const Value& a, const Value& b)
    {
        if (!a.valid || !b.valid) {
            return a.valid ? a : b;
        }
        float x = 0.f;
        float y = 0.f;
        if (asFloat(a, &x) && asFloat(b, &y)) {
            return number(x + y);
        }
        if (isConstantFloat(a, 0.f)) {
            return b;
        }
        if (isConstantFloat(b, 0.f)) {
            return a;
        }
        return op(suffix, "ND_add_float", "add", "float", { { "in1", a }, { "in2", b } });
    }

    Value oneMinus(const char* suffix, const Value& a)
    {
        float x = 0.f;
        if (!a.valid) {
            return a;
        }
        if (asFloat(a, &x)) {
            return number(1.f - x);
        }
        return op(suffix, "ND_subtract_float", "subtract", "float", { { "in1", number(1.f) }, { "in2", a } });
    }

    Value scaleColour(const char* suffix, const Value& c, const Value& weight)
    {
        if (!c.valid || !weight.valid) {
            return c;
        }
        GfVec3f value;
        float w = 0.f;
        if (asColour(c, &value) && asFloat(weight, &w)) {
            return colour(value * w);
        }
        if (isConstantFloat(weight, 1.f)) {
            return c;
        }
        if (isConstantFloat(weight, 0.f)) {
            return colour(GfVec3f(0.f));
        }
        return op(suffix, "ND_multiply_color3FA", "multiply", "color3", { { "in1", c }, { "in2", weight } });
    }

    Value mulColour(const char* suffix, const Value& a, const Value& b)
    {
        if (!a.valid || !b.valid) {
            return a.valid ? a : b;
        }
        GfVec3f x;
        GfVec3f y;
        if (asColour(a, &x) && asColour(b, &y)) {
            return colour(GfVec3f(x[0] * y[0], x[1] * y[1], x[2] * y[2]));
        }
        if (asColour(a, &x) && x == GfVec3f(1.f)) {
            return b;
        }
        if (asColour(b, &y) && y == GfVec3f(1.f)) {
            return a;
        }
        return op(suffix, "ND_multiply_color3", "multiply", "color3", { { "in1", a }, { "in2", b } });
    }

    // a lerped to b by fac.
    Value mixColour(const char* suffix, const Value& a, const Value& b, const Value& fac)
    {
        if (!a.valid || !b.valid || !fac.valid) {
            return a;
        }
        float t = 0.f;
        if (asFloat(fac, &t)) {
            if (t == 0.f) {
                return a;
            }
            if (t == 1.f) {
                return b;
            }
            GfVec3f x;
            GfVec3f y;
            if (asColour(a, &x) && asColour(b, &y)) {
                return colour(x + t * (y - x));
            }
        }
        return op(suffix, "ND_mix_color3", "mix", "color3", { { "fg", b }, { "bg", a }, { "mix", fac } });
    }

    // The luminance of c, exact for a grey constant.
    Value luminance(const char* suffix, const Value& c, const char* input)
    {
        if (!c.valid) {
            return c;
        }
        GfVec3f value;
        if (asColour(c, &value)) {
            if (grey(value)) {
                return number(value[0]);
            }
            e.approximate(input);
            return number(GfDot(value, kLumaCoeffs));
        }
        const Value luma = op(suffix, "ND_luminance_color3", "luminance", "color3", { { "in", c } });
        if (!luma.valid) {
            return luma;
        }
        return op(suffix, "ND_extract_color3", "extract", "float", { { "in", luma }, { "index", constant(VtValue(0), "integer") } });
    }

    // 1 where value is at or above threshold, else 0.
    Value cutout(const char* suffix, const Value& value, const Value& threshold)
    {
        if (!value.valid || !threshold.valid) {
            return value;
        }
        float v = 0.f;
        float t = 0.f;
        if (asFloat(value, &v) && asFloat(threshold, &t)) {
            return number(v >= t ? 1.f : 0.f);
        }
        return op(suffix, "ND_ifgreatereq_float", "ifgreatereq", "float", { { "value1", value }, { "value2", threshold }, { "in1", number(1.f) }, { "in2", number(0.f) } });
    }

    // The cutout when threshold is above 0, else value itself.
    Value cutoutAbove(const char* suffix, const Value& value, const Value& threshold)
    {
        if (!value.valid || !threshold.valid) {
            return value;
        }
        float t = 0.f;
        if (asFloat(threshold, &t)) {
            return t > 0.f ? cutout(suffix, value, threshold) : value;
        }
        const Value cut = cutout(suffix, value, threshold);
        if (!cut.valid) {
            return cut;
        }
        return op(suffix, "ND_ifgreater_float", "ifgreater", "float", { { "value1", threshold }, { "value2", number(0.f) }, { "in1", cut }, { "in2", value } });
    }

    bool finish()
    {
        if (!_missing.empty()) {
            return e.fail("MoonRay has no " + _missing + " shader for a connected input");
        }
        e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(_node)), "out" });
        return true;
    }

    MtlxExpansion& e;

private:
    Value op(const char* suffix, const char* nodeDef, const char* category, const char* type, const std::vector<std::pair<const char*, Value>>& inputs)
    {
        if (!_classes.count(nodeDef)) {
            if (_missing.empty()) {
                _missing = nodeDef;
            }
            return Value();
        }
        MtlxNode node;
        node.nodeDef = nodeDef;
        node.category = category;
        node.type = type;
        for (const auto& input : inputs) {
            if (!input.second.valid) {
                return Value();
            }
            if (input.second.connected) {
                node.connections[input.first] = input.second.connection;
            } else {
                node.parameters[input.first] = input.second.parameter;
            }
        }
        return connectedTo(MtlxConnection { e.addNode(suffix, std::move(node)), "out" });
    }

    const std::set<std::string>& _classes;
    MtlxNode _node;
    std::string _missing;
    std::set<std::string> _normalMapped;
};

void
noteUnreadable(Builder& b, const char* input)
{
    const Value v = b.get(input);
    if (v.valid && v.connected) {
        b.e.approximate(input);
    }
}

bool
expandStandardSurface(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Builder b(e, classes);
    const Table& table = standardSurfaceTable();
    b.applyDirect(table);
    b.bindNormalMap("normal");
    b.noteAuthoredGeometry(table);

    const Value base = b.scaleColour("base_weighted", b.get("base_color"), b.get("base"));
    const Value subsurface = b.get("subsurface");
    b.set("metallic_color", base);
    b.set("albedo", b.mixColour("subsurface_tint", base, b.get("subsurface_color"), subsurface));
    b.set("metallic_edge_color", b.get("specular_color"));
    b.rotation("specular_rotation", kTwoPi);

    float abbe = 0.f;
    if (asFloat(b.get("transmission_dispersion"), &abbe)) {
        b.dispersion(abbe);
    } else {
        noteUnreadable(b, "transmission_dispersion");
    }

    const Value extra = b.get("transmission_extra_roughness");
    if (b.nonZero(extra)) {
        b.set("use_independent_transmission_roughness", flag(true));
        b.set("independent_transmission_roughness", b.addFloat("transmission_roughness", b.get("specular_roughness"), extra));
    }

    b.set("scattering_radius", b.mulFloat("scattering_radius", subsurface, b.get("subsurface_scale")));
    b.lobe("fuzz", "show_fuzz", b.get("sheen"), "sheen");
    b.lobe("clearcoat", "show_clearcoat", b.get("coat"), "coat");
    b.clearcoatColour(b.get("coat_color"));
    b.emission(b.get("emission_color"), b.get("emission"));
    b.set("presence", b.luminance("opacity_luminance", b.get("opacity"), "opacity"));
    return b.finish();
}

bool
expandOpenPbrSurface(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Builder b(e, classes);
    const Table& table = openPbrTable();
    b.applyDirect(table);
    b.bindNormalMap("geometry_normal");
    if (b.bindNormalMap("geometry_coat_normal", "independent_clearcoat_normal", "clearcoat_normal_dial")) {
        b.set("use_independent_clearcoat_normal", flag(true));
    }
    b.noteAuthoredGeometry(table);

    const Value base = b.scaleColour("base_weighted", b.get("base_color"), b.get("base_weight"));
    const Value subsurface = b.get("subsurface_weight");
    b.set("metallic_color", base);
    b.set("albedo", b.mixColour("subsurface_tint", base, b.get("subsurface_color"), subsurface));
    b.set("metallic_edge_color", b.get("specular_color"));

    float scale = 0.f;
    float abbe = 0.f;
    if (asFloat(b.get("transmission_dispersion_scale"), &scale) && asFloat(b.get("transmission_dispersion_abbe_number"), &abbe)) {
        if (scale > 0.f) {
            b.dispersion(abbe / scale);
        }
    } else {
        noteUnreadable(b, "transmission_dispersion_scale");
        noteUnreadable(b, "transmission_dispersion_abbe_number");
    }

    b.set("scattering_radius", b.mulFloat("scattering_radius", subsurface, b.get("subsurface_radius")));
    b.lobe("fuzz", "show_fuzz", b.get("fuzz_weight"), "fuzz_weight");
    b.lobe("clearcoat", "show_clearcoat", b.get("coat_weight"), "coat_weight");
    b.clearcoatColour(b.get("coat_color"));
    b.emission(b.get("emission_color"), b.get("emission_luminance"));
    return b.finish();
}

bool
expandUsdPreviewSurface(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Builder b(e, classes);
    const Table& table = usdPreviewSurfaceTable();
    b.applyDirect(table);
    b.bindNormalMap("normal");
    b.noteAuthoredGeometry(table);

    const Value diffuse = b.get("diffuseColor");
    b.set("albedo", diffuse);

    const Value workflow = b.get("useSpecularWorkflow");
    float specularWorkflow = 0.f;
    if (asFloat(workflow, &specularWorkflow) && (specularWorkflow != 0.f)) {
        b.set("metallic", number(0.f));
        const Value specular = b.get("specularColor");
        GfVec3f value;
        if (asColour(specular, &value)) {
            if (!grey(value)) {
                e.approximate("specularColor");
            }
            b.set("refractive_index", number(indexOfReflectance(GfDot(value, kLumaCoeffs))));
        } else if (specular.valid) {
            e.approximate("specularColor");
        }
    } else {
        if (workflow.valid && workflow.connected) {
            e.approximate("useSpecularWorkflow");
        }
        b.set("metallic", b.get("metallic"), "metallic");
        b.set("metallic_color", diffuse);
        b.set("refractive_index", b.get("ior"), "ior");
    }

    const Value emissive = b.get("emissiveColor");
    if (emissive.valid) {
        b.set("emission", emissive);
        b.set("show_emission", flag(b.nonBlack(emissive)));
    }
    b.lobe("clearcoat", "show_clearcoat", b.get("clearcoat"), "clearcoat");
    b.set("presence", b.cutoutAbove("opacity_cutout", b.get("opacity"), b.get("opacityThreshold")));
    return b.finish();
}

bool
expandGltfPbr(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Builder b(e, classes);
    const Table& table = gltfPbrTable();
    b.applyDirect(table);
    b.bindNormalMap("normal");
    b.noteAuthoredGeometry(table);

    const Value base = b.get("base_color");
    b.set("albedo", base);
    b.set("metallic_color", base);
    if (b.nonZero(b.get("transmission"))) {
        b.set("transmission_color", base);
    }

    const Value alpha = b.get("alpha");
    float mode = 0.f;
    if (asFloat(b.get("alpha_mode"), &mode)) {
        if (mode == 1.f) {
            b.set("presence", b.cutout("alpha_cutout", alpha, b.get("alpha_cutoff")));
        } else if (mode == 2.f) {
            b.set("presence", alpha);
        }
    } else {
        noteUnreadable(b, "alpha_mode");
        b.set("presence", alpha);
    }

    const Value sheen = b.get("sheen_color");
    if (sheen.valid) {
        b.set("fuzz_albedo", sheen);
        b.set("show_fuzz", flag(b.nonBlack(sheen)));
    }
    b.lobe("clearcoat", "show_clearcoat", b.get("clearcoat"), "clearcoat");
    b.emission(b.get("emissive"), b.get("emissive_strength"));
    b.rotation("anisotropy_rotation", 1.f);

    float dispersion = 0.f;
    if (asFloat(b.get("dispersion"), &dispersion)) {
        if (dispersion > 0.f) {
            b.dispersion(20.f / dispersion);
        }
    } else {
        noteUnreadable(b, "dispersion");
    }
    return b.finish();
}

bool
expandDisneyPrincipled(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Builder b(e, classes);
    const Table& table = disneyPrincipledTable();
    b.applyDirect(table);

    const Value base = b.get("baseColor");
    b.set("albedo", base);
    b.set("metallic_color", base);

    float specular = 0.f;
    if (asFloat(b.get("specular"), &specular)) {
        b.set("refractive_index", number(indexOfReflectance(0.08f * specular)));
    } else {
        noteUnreadable(b, "specular");
    }

    b.lobe("fuzz", "show_fuzz", b.get("sheen"), "sheen");
    b.set("fuzz_albedo", b.mixColour("sheen_tint", colour(GfVec3f(1.f)), base, b.get("sheenTint")));
    b.lobe("clearcoat", "show_clearcoat", b.get("clearcoat"), "clearcoat");
    b.set("clearcoat_roughness", b.oneMinus("clearcoat_roughness", b.get("clearcoatGloss")));

    if (b.nonZero(b.get("specTrans"))) {
        b.set("transmission_color", base);
        b.set("use_independent_transmission_refractive_index", flag(true));
        b.set("independent_transmission_refractive_index", b.get("ior"), "ior");
    }
    b.set("scattering_radius", b.get("subsurface"));
    return b.finish();
}

// The lobes a lama BSDF does not have are switched off, so the material is that lobe alone.
bool
expandLamaDiffuse(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Builder b(e, classes);
    const Table& table = lamaDiffuseTable();
    b.applyDirect(table);
    b.bindNormalMap("normal");
    b.noteAuthoredGeometry(table);
    b.set("show_specular", flag(false));
    return b.finish();
}

bool
expandLamaConductor(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Builder b(e, classes);
    const Table& table = lamaConductorTable();
    b.applyDirect(table);
    b.bindNormalMap("normal");
    b.noteAuthoredGeometry(table);
    b.set("metallic", number(1.f));

    const Value tint = b.get("tint");
    float mode = 0.f;
    asFloat(b.get("fresnelMode"), &mode);
    if (mode == 1.f) {
        const Value ior = b.get("IOR");
        const Value extinction = b.get("extinction");
        GfVec3f n;
        GfVec3f k;
        if (asColour(ior, &n) && asColour(extinction, &k)) {
            GfVec3f f0;
            for (int c = 0; c < 3; ++c) {
                const float k2 = k[c] * k[c];
                f0[c] = ((n[c] - 1.f) * (n[c] - 1.f) + k2) / ((n[c] + 1.f) * (n[c] + 1.f) + k2);
            }
            b.set("metallic_color", b.mulColour("metallic_tinted", tint, colour(f0)));
        } else {
            noteUnreadable(b, "IOR");
            noteUnreadable(b, "extinction");
            b.set("metallic_color", tint);
        }
        b.set("metallic_edge_color", tint);
    } else {
        b.set("metallic_color", b.mulColour("metallic_tinted", tint, b.get("reflectivity")));
        b.set("metallic_edge_color", b.mulColour("edge_tinted", tint, b.get("edgeColor")));
    }
    b.rotation("anisotropyRotation", -kTwoPi);
    return b.finish();
}

bool
expandLamaDielectric(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Builder b(e, classes);
    const Table& table = lamaDielectricTable();
    b.applyDirect(table);
    b.bindNormalMap("normal");
    b.noteAuthoredGeometry(table);
    b.set("show_diffuse", flag(false));
    b.set("transmission", number(1.f));

    float mode = 0.f;
    asFloat(b.get("fresnelMode"), &mode);
    if (mode == 1.f) {
        b.set("refractive_index", b.get("IOR"), "IOR");
    } else {
        float reflectivity = 0.f;
        if (asFloat(b.get("reflectivity"), &reflectivity)) {
            b.set("refractive_index", number(indexOfReflectance(reflectivity)));
        } else {
            noteUnreadable(b, "reflectivity");
        }
    }
    b.rotation("rotation", -kTwoPi);
    return b.finish();
}

bool
expandLamaSss(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Builder b(e, classes);
    const Table& table = lamaSssTable();
    b.applyDirect(table);
    b.bindNormalMap("normal");
    b.noteAuthoredGeometry(table);
    b.set("show_specular", flag(false));

    const Value length = b.mulFloat("scattering_length", b.get("sssScale"), b.get("sssUnitLength"));
    const Value radius = b.get("sssRadius");
    GfVec3f value;
    if (asColour(radius, &value)) {
        const float largest = std::max(value[0], std::max(value[1], value[2]));
        if (largest > 0.f) {
            b.set("scattering_color", colour(value / largest));
            b.set("scattering_radius", b.mulFloat("scattering_radius", length, number(largest)));
        }
    } else if (radius.valid) {
        e.approximate("sssRadius");
        b.set("scattering_color", radius);
        b.set("scattering_radius", length);
    }

    float mode = 0.f;
    if (asFloat(b.get("sssMode"), &mode)) {
        b.set("bssrdf", constant(VtValue(std::string(mode >= 2.f ? "normalized diffusion" : "random walk")), "string"));
    }
    return b.finish();
}

bool
expandLamaTranslucent(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Builder b(e, classes);
    const Table& table = lamaTranslucentTable();
    b.applyDirect(table);
    b.bindNormalMap("normal");
    b.noteAuthoredGeometry(table);
    b.set("albedo", colour(GfVec3f(0.f)));
    b.set("show_specular", flag(false));
    return b.finish();
}

bool
expandLamaSheen(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Builder b(e, classes);
    const Table& table = lamaSheenTable();
    b.applyDirect(table);
    b.bindNormalMap("normal");
    b.noteAuthoredGeometry(table);
    b.set("show_diffuse", flag(false));
    b.set("show_specular", flag(false));
    b.set("show_fuzz", flag(true));
    b.set("fuzz", number(1.f));
    return b.finish();
}

bool
expandLamaEmission(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Builder b(e, classes);
    b.applyDirect(lamaEmissionTable());
    b.set("show_diffuse", flag(false));
    b.set("show_specular", flag(false));
    b.set("show_emission", flag(true));
    return b.finish();
}

bool
expandSurfaceUnlit(MtlxExpansion& e, const std::set<std::string>& classes)
{
    Builder b(e, classes);
    b.applyDirect(surfaceUnlitTable());
    b.emission(b.get("emission_color"), b.get("emission"));
    b.set("show_diffuse", flag(false));
    b.set("show_specular", flag(false));
    return b.finish();
}

const MtlxNode*
upstreamMaterial(const MtlxExpansion& e, const char* input, bool* connected)
{
    const auto connection = e.source().connections.find(input);
    *connected = connection != e.source().connections.end();
    if (!*connected) {
        return nullptr;
    }
    const MtlxNode* node = e.nativeNode(connection->second.node);
    return (node && (node->nodeDef == kMtlxMoonRayMaterial)) ? node : nullptr;
}

void
copyAttribute(const MtlxNode& from, const char* attribute, MtlxNode* to)
{
    const auto connection = from.connections.find(attribute);
    if (connection != from.connections.end()) {
        to->parameters.erase(attribute);
        to->connections[attribute] = connection->second;
        return;
    }
    const auto parameter = from.parameters.find(attribute);
    if (parameter != from.parameters.end()) {
        to->connections.erase(attribute);
        to->parameters[attribute] = parameter->second;
    }
}

// The shaders of MoonRay's own closure network, in the installed classes when it has them.
const char kClosureRoot[] = "ND_surface";
const char kClosureLayer[] = "ND_layer_bsdf";

// MoonRay's Bsdf::maxLobes: the builder drops every lobe past it at a hit.
const int kMaxLobes = 16;

struct ClosureLeaf {
    const char* nodeDef;
    // Inputs the closure shader drops or reads only approximately, noted when set away from their
    // default or connected.
    std::vector<const char*> approximate;
    bool microfacet;
};

const std::vector<ClosureLeaf>&
closureLeaves()
{
    static const std::vector<ClosureLeaf> leaves = {
        // Burley's retro-reflection rises with its roughness, and MoonRay shades Burley as Oren-Nayar.
        { "ND_burley_diffuse_bsdf", { "roughness" }, false },
        { "ND_oren_nayar_diffuse_bsdf", { "energy_compensation" }, false },
        { "ND_translucent_bsdf", {}, false },
        // MoonRay's reflection lobes take no colour, so the tint reaches transmitted light alone.
        { "ND_dielectric_bsdf", { "tint", "retroreflective", "thinfilm_thickness" }, true },
        { "ND_conductor_bsdf", { "retroreflective", "thinfilm_thickness" }, true },
        // The reflectance is a Schlick curve from color0 to white with exponent 5.
        { "ND_generalized_schlick_bsdf", { "color82", "color90", "exponent", "retroreflective", "thinfilm_thickness" }, true },
        { "ND_sheen_bsdf", { "mode" }, false },
        // NormalizedDiffusion's profile is isotropic.
        { "ND_subsurface_bsdf", { "anisotropy" }, false },
    };
    return leaves;
}

const ClosureLeaf*
closureLeaf(const std::string& nodeDef)
{
    for (const ClosureLeaf& leaf : closureLeaves()) {
        if (nodeDef == leaf.nodeDef) {
            return &leaf;
        }
    }
    return nullptr;
}

// The closure inputs of each closure combiner MoonRay ships.
std::vector<const char*>
closureChildren(const std::string& nodeDef)
{
    if (nodeDef == "ND_mix_bsdf") {
        return { "fg", "bg" };
    }
    if (nodeDef == "ND_add_bsdf") {
        return { "in1", "in2" };
    }
    if (nodeDef == "ND_multiply_bsdfC" || nodeDef == "ND_multiply_bsdfF") {
        return { "in1" };
    }
    if (nodeDef == kClosureLayer) {
        return { "top", "base" };
    }
    return {};
}

std::string
scatterMode(const MtlxNode& node)
{
    const auto mode = node.parameters.find("scatter_mode");
    if (mode == node.parameters.end() || !mode->second.value.IsHolding<std::string>()) {
        return "R";
    }
    return mode->second.value.UncheckedGet<std::string>();
}

// A leaf passes through as its closure shader, but its normal is a NormalMap scene object, so a
// normalmap feeding it is bound as the surfaces bind theirs, and any other normal is dropped.
bool
expandClosureLeaf(MtlxExpansion& e, const ClosureLeaf& kind, const std::set<std::string>& classes)
{
    const MtlxNode& source = e.source();
    MtlxNode leaf;
    leaf.nodeDef = source.nodeDef;
    leaf.category = source.category;
    leaf.type = source.type;
    leaf.parameters = source.parameters;
    leaf.connections = source.connections;
    leaf.parameters.erase("normal");
    leaf.connections.erase("normal");
    std::string missing;
    if (!bindMoonRayNormalMap(e, classes, "normal", &leaf, "normal", nullptr, &missing)) {
        if ((source.connections.count("normal") && !source.defaulted.count("normal")) || source.parameters.count("normal")) {
            e.approximate("normal");
        }
    }
    if (!missing.empty()) {
        return e.fail("MoonRay has no " + missing + " shader for a connected input");
    }
    if (kind.microfacet) {
        // MoonRay's anisotropic reflection is always Beckmann, and its anisotropic transmission
        // takes the mean of the two roughnesses.
        const auto roughness = leaf.parameters.find("roughness");
        if (roughness != leaf.parameters.end() && roughness->second.value.IsHolding<GfVec2f>()) {
            const GfVec2f& alpha = roughness->second.value.UncheckedGet<GfVec2f>();
            if (alpha[0] != alpha[1]) {
                e.approximate("roughness");
            }
        }
        // A dielectric's transmission alone has no 1 - F on its own lobe, and a Schlick one takes
        // its index from the mean of color0.
        if (source.nodeDef != "ND_conductor_bsdf" && scatterMode(leaf) == "T") {
            e.approximate("scatter_mode");
        }
    }
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(leaf)), "out" });
    return true;
}

// top as a layer over a connected base must scatter as reflection only: MoonRay shades the base as a
// branch of its own, so a top that also transmits would count the light reaching the base twice.
// Combiners on the way to a dielectric are copied with the copy below them.
MtlxConnection
reflectingTop(MtlxExpansion& e, const MtlxConnection& top)
{
    const MtlxNode* node = e.nativeNode(top.node);
    if (!node) {
        return top;
    }
    if (node->nodeDef == "ND_dielectric_bsdf") {
        if (scatterMode(*node) == "R") {
            return top;
        }
        MtlxNode reflection = *node;
        reflection.parameters["scatter_mode"] = MtlxParameter { VtValue(std::string("R")), "string", std::string() };
        return MtlxConnection { e.addNode("reflection", std::move(reflection)), "out" };
    }
    if (node->nodeDef == kClosureLayer) {
        return top;
    }
    std::map<std::string, MtlxConnection> replaced;
    for (const char* child : closureChildren(node->nodeDef)) {
        const auto connection = node->connections.find(child);
        if (connection == node->connections.end()) {
            continue;
        }
        const MtlxConnection reflecting = reflectingTop(e, connection->second);
        if (reflecting.node != connection->second.node) {
            replaced[child] = reflecting;
        }
    }
    if (replaced.empty()) {
        return top;
    }
    MtlxNode copy = *node;
    for (const auto& child : replaced) {
        copy.connections[child.first] = child.second;
    }
    return MtlxConnection { e.addNode("reflection", std::move(copy)), "out" };
}

bool
expandClosureLayer(MtlxExpansion& e)
{
    const MtlxNode& source = e.source();
    MtlxNode layer;
    layer.nodeDef = source.nodeDef;
    layer.category = source.category;
    layer.type = source.type;
    layer.parameters = source.parameters;
    layer.connections = source.connections;
    const auto top = layer.connections.find("top");
    if (top != layer.connections.end() && layer.connections.count("base")) {
        top->second = reflectingTop(e, top->second);
    }
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(layer)), "out" });
    return true;
}

// The most lobes one hit can add below connection: every side of a combiner can shade at once.
// A BSSRDF is held apart from the lobes, and a material that is no closure shader is a lama lobe
// on DwaBaseMaterial, which adds at most a reflection and a transmission.
int
lobesBelow(const MtlxExpansion& e, const MtlxConnection& connection, std::map<std::string, int>& memo)
{
    const auto known = memo.find(connection.node);
    if (known != memo.end()) {
        return known->second;
    }
    int lobes = 0;
    const MtlxNode* node = e.nativeNode(connection.node);
    if (!node) {
        lobes = 0;
    } else if (node->nodeDef == "ND_subsurface_bsdf") {
        lobes = 0;
    } else if (node->nodeDef == "ND_dielectric_bsdf" || node->nodeDef == "ND_generalized_schlick_bsdf") {
        lobes = scatterMode(*node) == "RT" ? 2 : 1;
    } else if (closureLeaf(node->nodeDef)) {
        lobes = 1;
    } else {
        const std::vector<const char*> children = closureChildren(node->nodeDef);
        if (children.empty()) {
            lobes = 2;
        }
        for (const char* child : children) {
            const auto input = node->connections.find(child);
            if (input != node->connections.end()) {
                lobes += lobesBelow(e, input->second, memo);
            }
        }
    }
    memo[connection.node] = lobes;
    return lobes;
}

// A surface whose closures are MoonRay's closure shaders: their network under MoonRay's surface,
// which takes the emission as a colour.
bool
closureSurface(MtlxExpansion& e, const MtlxNode* light, const std::set<std::string>& classes)
{
    const MtlxNode& source = e.source();
    MtlxNode root;
    root.nodeDef = kClosureRoot;
    root.category = source.category;
    root.type = source.type;
    const auto bsdf = source.connections.find("bsdf");
    if (bsdf != source.connections.end()) {
        root.connections["bsdf"] = bsdf->second;
        std::map<std::string, int> memo;
        if (lobesBelow(e, bsdf->second, memo) > kMaxLobes) {
            e.approximate("bsdf");
        }
    }
    if (light) {
        const auto colourConnection = light->connections.find("emission");
        const auto colourValue = light->parameters.find("emission");
        if (colourConnection != light->connections.end()) {
            root.connections["edf"] = colourConnection->second;
        } else if (colourValue != light->parameters.end()) {
            root.parameters["edf"] = colourValue->second;
        }
    } else if (!mtlxMoonRayCarryEmission(e, classes, "edf", &root, "edf", nullptr)) {
        return false;
    }
    const auto opacity = source.connections.find("opacity");
    if (opacity != source.connections.end()) {
        root.connections["opacity"] = opacity->second;
    }
    for (const char* input : { "opacity", "thin_walled" }) {
        const auto value = source.parameters.find(input);
        if (value != source.parameters.end() && !root.connections.count(input)) {
            root.parameters[input] = value->second;
        }
    }
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(root)), "out" });
    return true;
}

// A surface built on a lama lobe and emission takes the lobe's material whole, adding the emission,
// presence and thin geometry the constructor sets, so a single lobe renders as it always has. Any
// other closure network goes under MoonRay's own surface when it is installed; without it, the
// translator has already reported the closure, since it walks the closure input first.
bool
expandSurfaceConstructor(MtlxExpansion& e, const std::set<std::string>& classes)
{
    bool bsdfConnected = false;
    bool edfConnected = false;
    const MtlxNode* lobe = upstreamMaterial(e, "bsdf", &bsdfConnected);
    const MtlxNode* light = upstreamMaterial(e, "edf", &edfConnected);
    if ((bsdfConnected && !lobe) || (edfConnected && !light) || (!lobe && !light)) {
        if (classes.count(kClosureRoot)) {
            return closureSurface(e, light, classes);
        }
        return e.fail(kNoClosures);
    }

    const MtlxNode& source = e.source();
    const auto opacity = source.parameters.find("opacity");
    const bool opacityConnected = source.connections.count("opacity") != 0;
    const bool opaque = !opacityConnected && ((opacity == source.parameters.end()) || isConstantFloat(constant(opacity->second.value, "float"), 1.f));
    const auto thin = source.parameters.find("thin_walled");
    const bool thinWalled = (thin != source.parameters.end()) && thin->second.value.IsHolding<bool>() && thin->second.value.UncheckedGet<bool>();

    const std::string& base = source.connections.at(lobe ? "bsdf" : "edf").node;
    if (!(lobe && light) && opaque && !thinWalled) {
        e.setOutput("out", MtlxConnection { base, "out" });
        return true;
    }
    MtlxNode material = lobe ? *lobe : *light;
    if (lobe && light) {
        copyAttribute(*light, "emission", &material);
        material.parameters["show_emission"] = MtlxParameter { VtValue(true), "boolean", std::string() };
    }
    if (opacityConnected) {
        material.parameters.erase("presence");
        material.connections["presence"] = source.connections.at("opacity");
    } else if (!opaque) {
        material.connections.erase("presence");
        material.parameters["presence"] = opacity->second;
    }
    if (thinWalled) {
        material.parameters["thin_geometry"] = MtlxParameter { VtValue(true), "boolean", std::string() };
    }
    e.setOutput("out", MtlxConnection { e.addNode(std::string(), std::move(material)), "out" });
    return true;
}

using SurfaceExpandFn = bool (*)(MtlxExpansion&, const std::set<std::string>&);

struct SurfaceMapping {
    const char* nodeDef;
    const Table& (*table)();
    SurfaceExpandFn expand;
};

const std::vector<SurfaceMapping>&
surfaceMappings()
{
    static const std::vector<SurfaceMapping> mappings = {
        { "ND_open_pbr_surface_surfaceshader", openPbrTable, expandOpenPbrSurface },
        { "ND_standard_surface_surfaceshader", standardSurfaceTable, expandStandardSurface },
        { "ND_standard_surface_surfaceshader_100", standardSurfaceTable, expandStandardSurface },
        { "ND_UsdPreviewSurface_surfaceshader", usdPreviewSurfaceTable, expandUsdPreviewSurface },
        { "ND_gltf_pbr_surfaceshader", gltfPbrTable, expandGltfPbr },
        { "ND_disney_principled", disneyPrincipledTable, expandDisneyPrincipled },
        { "ND_lama_diffuse", lamaDiffuseTable, expandLamaDiffuse },
        { "ND_lama_conductor", lamaConductorTable, expandLamaConductor },
        { "ND_lama_dielectric", lamaDielectricTable, expandLamaDielectric },
        { "ND_lama_sss", lamaSssTable, expandLamaSss },
        { "ND_lama_translucent", lamaTranslucentTable, expandLamaTranslucent },
        { "ND_lama_sheen", lamaSheenTable, expandLamaSheen },
        { "ND_lama_emission", lamaEmissionTable, expandLamaEmission },
        { "ND_surface_unlit", surfaceUnlitTable, expandSurfaceUnlit },
    };
    return mappings;
}

MtlxNodeMapping
directMapping(const Table& table, MtlxExpandFn expand)
{
    MtlxNodeMapping surface;
    surface.direct = true;
    surface.expand = std::move(expand);
    for (const MtlxMoonRaySurfaceInput& row : table) {
        MtlxInputMapping input;
        input.drop = row.conversion == Conversion::Dropped;
        input.approximate = row.approximate;
        surface.inputs[row.input] = input;
    }
    return surface;
}
} // anon namespace

const std::vector<MtlxMoonRaySurfaceTable>&
mtlxMoonRaySurfaceTables()
{
    static const std::vector<MtlxMoonRaySurfaceTable> tables = []() {
        std::vector<MtlxMoonRaySurfaceTable> result;
        for (const SurfaceMapping& mapping : surfaceMappings()) {
            if (std::string(mapping.nodeDef) != "ND_standard_surface_surfaceshader_100") {
                result.push_back(MtlxMoonRaySurfaceTable { mapping.nodeDef, mapping.table() });
            }
        }
        result.push_back(MtlxMoonRaySurfaceTable { "ND_surface", surfaceConstructorTable() });
        return result;
    }();
    return tables;
}

const std::vector<MtlxMoonRayUnsupportedSurface>&
mtlxMoonRayUnsupportedSurfaces()
{
    static const std::vector<MtlxMoonRayUnsupportedSurface> unsupported = {
        { "ND_lama_layer_bsdf", "layers one closure over another, and MoonRay has no closure shaders to compose while a DwaBaseMaterial's lobes are fixed" },
        { "ND_lama_mix_bsdf", kCombinesClosures },
        { "ND_lama_mix_edf", kCombinesClosures },
        { "ND_lama_add_bsdf", kCombinesClosures },
        { "ND_lama_add_edf", kCombinesClosures },
        { "ND_lama_generalized_schlick", "a reflectance curve from reflectivity to reflectivity90 with its own profile, over a transmission; DwaBaseMaterial's dielectric reflectance comes from the refractive index alone" },
        { "ND_lama_iridescence", "a thin-film interference lobe on its own; DwaBaseMaterial's iridescence is an artistic hue ramp over its specular" },
    };
    return unsupported;
}

MtlxNode
mtlxMoonRayMaterialNode()
{
    MtlxNode node;
    node.nodeDef = kMtlxMoonRayMaterial;
    node.category = kMtlxMoonRayMaterial;
    node.type = "surfaceshader";
    return node;
}

void
mapMtlxMoonRaySurfaces(MtlxBackend& backend, const std::set<std::string>& shaderClasses)
{
    const Classes classes = std::make_shared<const std::set<std::string>>(shaderClasses);
    for (const SurfaceMapping& mapping : surfaceMappings()) {
        const SurfaceExpandFn expand = mapping.expand;
        backend.map(mapping.nodeDef, directMapping(mapping.table(), [classes, expand](MtlxExpansion& e) { return expand(e, *classes); }));
    }
    backend.map("ND_surface", directMapping(surfaceConstructorTable(), [classes](MtlxExpansion& e) { return expandSurfaceConstructor(e, *classes); }));
    for (const ClosureLeaf& leaf : closureLeaves()) {
        if (!classes->count(leaf.nodeDef)) {
            continue;
        }
        MtlxNodeMapping mapping;
        mapping.target = leaf.nodeDef;
        for (const char* input : leaf.approximate) {
            mapping.inputs[input].approximate = true;
        }
        const ClosureLeaf* kind = &leaf;
        mapping.expand = [classes, kind](MtlxExpansion& e) { return expandClosureLeaf(e, *kind, *classes); };
        backend.map(leaf.nodeDef, std::move(mapping));
    }
    if (classes->count(kClosureLayer)) {
        MtlxNodeMapping layer;
        layer.target = kClosureLayer;
        layer.expand = expandClosureLayer;
        backend.map(kClosureLayer, std::move(layer));
    }
    for (const MtlxMoonRayUnsupportedSurface& surface : mtlxMoonRayUnsupportedSurfaces()) {
        const std::string reason = surface.reason;
        MtlxNodeMapping mapping;
        mapping.direct = true;
        mapping.expand = [reason](MtlxExpansion& e) { return e.fail(reason); };
        backend.map(surface.nodeDef, std::move(mapping));
    }
}

NATRON_NAMESPACE_EXIT
