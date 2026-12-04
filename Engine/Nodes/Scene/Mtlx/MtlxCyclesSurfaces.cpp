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

#include "MtlxCyclesSurfaces.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_MTLXCYCLESSURFACES_CPP_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/value.h>
#ifdef NATRON_MTLXCYCLESSURFACES_CPP_RESTORE_EMIT
#undef NATRON_MTLXCYCLESSURFACES_CPP_RESTORE_EMIT
#define emit
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
using Kind = MtlxCyclesKind;
using Conversion = MtlxCyclesConversion;
using Value = MtlxCyclesValue;
using Table = std::vector<MtlxCyclesSurfaceInput>;

const float kTwoPi = 6.28318530717958647692f;

// The tables are one row per nodedef input. A Direct row is applied by the generic loop; a Computed
// row names the socket its expansion code fills.
const Table&
standardSurfaceTable()
{
    static const Table table = {
        { "base", "base_color", Kind::Float, Conversion::Computed, "weight times base_color", false },
        { "base_color", "base_color", Kind::Colour3, Conversion::Computed, "times base; mixed toward subsurface_color and transmission_color by their weights", false },
        { "diffuse_roughness", "diffuse_roughness", Kind::Float, Conversion::Direct, "", false },
        { "metalness", "metallic", Kind::Float, Conversion::Direct, "", false },
        { "specular", "specular_ior_level", Kind::Float, Conversion::Computed, "half of it: a level of 0.5 is the IOR-derived reflectance", false },
        { "specular_color", "specular_tint", Kind::Colour3, Conversion::Direct, "", false },
        { "specular_roughness", "roughness", Kind::Float, Conversion::Direct, "", false },
        { "specular_IOR", "ior", Kind::Float, Conversion::Direct, "", false },
        { "specular_anisotropy", "anisotropic", Kind::Float, Conversion::Direct, "", false },
        { "specular_rotation", "anisotropic_rotation", Kind::Float, Conversion::Direct, "both are a fraction of a turn", false },
        { "transmission", "transmission_weight", Kind::Float, Conversion::Direct, "", false },
        { "transmission_color", "base_color", Kind::Colour3, Conversion::Computed, "Cycles tints glass with base_color, so base_color is mixed toward it by the transmission weight", true },
        { "transmission_depth", "", Kind::Float, Conversion::Dropped, "Principled BSDF has no volume absorption", true },
        { "transmission_scatter", "", Kind::Colour3, Conversion::Dropped, "Principled BSDF has no volume scattering", true },
        { "transmission_scatter_anisotropy", "", Kind::Float, Conversion::Dropped, "Principled BSDF has no volume scattering", true },
        { "transmission_dispersion", "", Kind::Float, Conversion::Dropped, "Principled BSDF has no dispersion", true },
        { "transmission_extra_roughness", "", Kind::Float, Conversion::Dropped, "transmission shares the specular roughness", true },
        { "subsurface", "subsurface_weight", Kind::Float, Conversion::Direct, "", false },
        { "subsurface_color", "base_color", Kind::Colour3, Conversion::Computed, "Cycles scatters with base_color, so base_color is mixed toward it by the subsurface weight", true },
        { "subsurface_radius", "subsurface_radius", Kind::Colour3, Conversion::Direct, "", false },
        { "subsurface_scale", "subsurface_scale", Kind::Float, Conversion::Direct, "", false },
        { "subsurface_anisotropy", "subsurface_anisotropy", Kind::Float, Conversion::Direct, "", false },
        { "sheen", "sheen_weight", Kind::Float, Conversion::Direct, "", false },
        { "sheen_color", "sheen_tint", Kind::Colour3, Conversion::Direct, "", false },
        { "sheen_roughness", "sheen_roughness", Kind::Float, Conversion::Direct, "", false },
        { "coat", "coat_weight", Kind::Float, Conversion::Direct, "", false },
        { "coat_color", "coat_tint", Kind::Colour3, Conversion::Direct, "", false },
        { "coat_roughness", "coat_roughness", Kind::Float, Conversion::Direct, "", false },
        { "coat_anisotropy", "", Kind::Float, Conversion::Dropped, "the Cycles coat is isotropic", true },
        { "coat_rotation", "", Kind::Float, Conversion::Dropped, "the Cycles coat is isotropic", true },
        { "coat_IOR", "coat_ior", Kind::Float, Conversion::Direct, "", false },
        { "coat_normal", "coat_normal", Kind::Vector3, Conversion::Direct, "", false },
        { "coat_affect_color", "", Kind::Float, Conversion::Dropped, "Cycles darkens and saturates under the coat by its own model", true },
        { "coat_affect_roughness", "", Kind::Float, Conversion::Dropped, "Cycles does not raise the base roughness under the coat", true },
        { "thin_film_thickness", "thin_film_thickness", Kind::Float, Conversion::Direct, "nanometres in both", false },
        { "thin_film_IOR", "thin_film_ior", Kind::Float, Conversion::Direct, "", false },
        { "emission", "emission_strength", Kind::Float, Conversion::Direct, "", false },
        { "emission_color", "emission_color", Kind::Colour3, Conversion::Direct, "", false },
        { "opacity", "alpha", Kind::Colour3, Conversion::Computed, "the channels' luminance; a coloured opacity cannot be kept", false },
        { "thin_walled", "thin_wall", Kind::Float, Conversion::Computed, "as an integer; a per-pixel value keeps the default", true },
        { "normal", "normal", Kind::Vector3, Conversion::Direct, "", false },
        { "tangent", "tangent", Kind::Vector3, Conversion::Direct, "", false },
    };
    return table;
}

const Table&
openPbrTable()
{
    static const Table table = {
        { "base_weight", "base_color", Kind::Float, Conversion::Computed, "weight times base_color", false },
        { "base_color", "base_color", Kind::Colour3, Conversion::Computed, "times base_weight; mixed toward subsurface_color and transmission_color by their weights", false },
        { "base_diffuse_roughness", "diffuse_roughness", Kind::Float, Conversion::Direct, "", false },
        { "base_metalness", "metallic", Kind::Float, Conversion::Direct, "", false },
        { "specular_weight", "specular_ior_level", Kind::Float, Conversion::Computed, "half of it: a level of 0.5 is the IOR-derived reflectance", false },
        { "specular_color", "specular_tint", Kind::Colour3, Conversion::Direct, "", false },
        { "specular_roughness", "roughness", Kind::Float, Conversion::Direct, "", false },
        { "specular_ior", "ior", Kind::Float, Conversion::Direct, "", false },
        { "specular_roughness_anisotropy", "anisotropic", Kind::Float, Conversion::Direct, "OpenPBR stretches roughness by a different curve than Cycles", true },
        { "transmission_weight", "transmission_weight", Kind::Float, Conversion::Direct, "", false },
        { "transmission_color", "base_color", Kind::Colour3, Conversion::Computed, "Cycles tints glass with base_color, so base_color is mixed toward it by the transmission weight", true },
        { "transmission_depth", "", Kind::Float, Conversion::Dropped, "Principled BSDF has no volume absorption", true },
        { "transmission_scatter", "", Kind::Colour3, Conversion::Dropped, "Principled BSDF has no volume scattering", true },
        { "transmission_scatter_anisotropy", "", Kind::Float, Conversion::Dropped, "Principled BSDF has no volume scattering", true },
        { "transmission_dispersion_scale", "", Kind::Float, Conversion::Dropped, "Principled BSDF has no dispersion", true },
        { "transmission_dispersion_abbe_number", "", Kind::Float, Conversion::Dropped, "Principled BSDF has no dispersion", true },
        { "subsurface_weight", "subsurface_weight", Kind::Float, Conversion::Direct, "", false },
        { "subsurface_color", "base_color", Kind::Colour3, Conversion::Computed, "Cycles scatters with base_color, so base_color is mixed toward it by the subsurface weight", true },
        { "subsurface_radius", "subsurface_scale", Kind::Float, Conversion::Direct, "the mean free path's length", false },
        { "subsurface_radius_scale", "subsurface_radius", Kind::Colour3, Conversion::Direct, "the mean free path's per-channel ratio", false },
        { "subsurface_scatter_anisotropy", "subsurface_anisotropy", Kind::Float, Conversion::Direct, "", false },
        { "fuzz_weight", "sheen_weight", Kind::Float, Conversion::Direct, "fuzz is modelled as sheen", true },
        { "fuzz_color", "sheen_tint", Kind::Colour3, Conversion::Direct, "fuzz is modelled as sheen", true },
        { "fuzz_roughness", "sheen_roughness", Kind::Float, Conversion::Direct, "fuzz is modelled as sheen", true },
        { "coat_weight", "coat_weight", Kind::Float, Conversion::Direct, "", false },
        { "coat_color", "coat_tint", Kind::Colour3, Conversion::Direct, "", false },
        { "coat_roughness", "coat_roughness", Kind::Float, Conversion::Direct, "", false },
        { "coat_roughness_anisotropy", "", Kind::Float, Conversion::Dropped, "the Cycles coat is isotropic", true },
        { "coat_ior", "coat_ior", Kind::Float, Conversion::Direct, "", false },
        { "coat_darkening", "", Kind::Float, Conversion::Dropped, "Cycles darkens under the coat by its own model", true },
        { "thin_film_weight", "thin_film_thickness", Kind::Float, Conversion::Computed, "scales the thickness, which only approximates a partial film", true },
        { "thin_film_thickness", "thin_film_thickness", Kind::Float, Conversion::Computed, "micrometres to nanometres, times thin_film_weight", false },
        { "thin_film_ior", "thin_film_ior", Kind::Float, Conversion::Direct, "", false },
        { "emission_luminance", "emission_strength", Kind::Float, Conversion::Direct, "", false },
        { "emission_color", "emission_color", Kind::Colour3, Conversion::Direct, "", false },
        { "geometry_opacity", "alpha", Kind::Float, Conversion::Direct, "", false },
        { "geometry_thin_walled", "thin_wall", Kind::Float, Conversion::Computed, "as an integer; a per-pixel value keeps the default", true },
        { "geometry_normal", "normal", Kind::Vector3, Conversion::Direct, "", false },
        { "geometry_coat_normal", "coat_normal", Kind::Vector3, Conversion::Direct, "", false },
        { "geometry_tangent", "tangent", Kind::Vector3, Conversion::Direct, "", false },
        { "geometry_coat_tangent", "", Kind::Vector3, Conversion::Dropped, "the Cycles coat is isotropic", true },
    };
    return table;
}

const Table&
usdPreviewSurfaceTable()
{
    static const Table table = {
        { "diffuseColor", "base_color", Kind::Colour3, Conversion::Direct, "", false },
        { "emissiveColor", "emission_color", Kind::Colour3, Conversion::Direct, "emission_strength is 1", false },
        { "useSpecularWorkflow", "metallic", Kind::Float, Conversion::Computed, "the specular workflow turns metallic off and reads specularColor as the specular tint", true },
        { "specularColor", "specular_tint", Kind::Colour3, Conversion::Computed, "only with the specular workflow; it tints the IOR-derived reflectance instead of setting it", true },
        { "metallic", "metallic", Kind::Float, Conversion::Computed, "zero with the specular workflow", false },
        { "roughness", "roughness", Kind::Float, Conversion::Direct, "", false },
        { "clearcoat", "coat_weight", Kind::Float, Conversion::Direct, "", false },
        { "clearcoatRoughness", "coat_roughness", Kind::Float, Conversion::Direct, "", false },
        { "opacity", "alpha", Kind::Float, Conversion::Computed, "alpha, or a 0 or 1 cutout when opacityThreshold is above 0", false },
        { "opacityMode", "", Kind::Float, Conversion::Dropped, "Cycles blends alpha either way", true },
        { "opacityThreshold", "alpha", Kind::Float, Conversion::Computed, "opacity at or above it is opaque, below it clear", false },
        { "ior", "ior", Kind::Float, Conversion::Direct, "", false },
        { "normal", "normal", Kind::Vector3, Conversion::Computed, "a tangent-space value, encoded to a colour for a normal map node", false },
        { "displacement", "", Kind::Float, Conversion::Dropped, "displacement is a separate terminal", true },
        { "occlusion", "", Kind::Float, Conversion::Dropped, "Cycles computes its own occlusion", true },
    };
    return table;
}

const Table&
gltfPbrTable()
{
    static const Table table = {
        { "base_color", "base_color", Kind::Colour3, Conversion::Direct, "", false },
        { "metallic", "metallic", Kind::Float, Conversion::Direct, "", false },
        { "roughness", "roughness", Kind::Float, Conversion::Direct, "", false },
        { "normal", "normal", Kind::Vector3, Conversion::Direct, "", false },
        { "tangent", "tangent", Kind::Vector3, Conversion::Direct, "", false },
        { "occlusion", "", Kind::Float, Conversion::Dropped, "glTF applies it to indirect light only; Cycles computes its own occlusion", true },
        { "transmission", "transmission_weight", Kind::Float, Conversion::Direct, "", false },
        { "specular", "specular_ior_level", Kind::Float, Conversion::Computed, "half of it: a level of 0.5 is the IOR-derived reflectance", false },
        { "specular_color", "specular_tint", Kind::Colour3, Conversion::Direct, "", false },
        { "ior", "ior", Kind::Float, Conversion::Direct, "", false },
        { "alpha", "alpha", Kind::Float, Conversion::Computed, "used by the mask and blend modes", false },
        { "alpha_mode", "alpha", Kind::Float, Conversion::Computed, "opaque leaves alpha at 1, mask cuts out at alpha_cutoff, blend uses alpha", false },
        { "alpha_cutoff", "alpha", Kind::Float, Conversion::Computed, "alpha at or above it is opaque in the mask mode", false },
        { "iridescence", "thin_film_thickness", Kind::Float, Conversion::Computed, "scales the thickness, which only approximates a partial film", true },
        { "iridescence_ior", "thin_film_ior", Kind::Float, Conversion::Direct, "", false },
        { "iridescence_thickness", "thin_film_thickness", Kind::Float, Conversion::Computed, "times iridescence; nanometres in both", false },
        { "sheen_color", "sheen_tint", Kind::Colour3, Conversion::Computed, "sheen_weight is 1 unless the colour is black; glTF's sheen model differs", true },
        { "sheen_roughness", "sheen_roughness", Kind::Float, Conversion::Direct, "", false },
        { "clearcoat", "coat_weight", Kind::Float, Conversion::Direct, "", false },
        { "clearcoat_roughness", "coat_roughness", Kind::Float, Conversion::Direct, "", false },
        { "clearcoat_normal", "coat_normal", Kind::Vector3, Conversion::Direct, "", false },
        { "emissive", "emission_color", Kind::Colour3, Conversion::Direct, "", false },
        { "emissive_strength", "emission_strength", Kind::Float, Conversion::Direct, "", false },
        { "thickness", "", Kind::Float, Conversion::Dropped, "Principled BSDF has no volume absorption", true },
        { "attenuation_distance", "", Kind::Float, Conversion::Dropped, "Principled BSDF has no volume absorption", true },
        { "attenuation_color", "", Kind::Colour3, Conversion::Dropped, "Principled BSDF has no volume absorption", true },
        { "anisotropy_strength", "anisotropic", Kind::Float, Conversion::Direct, "", false },
        { "anisotropy_rotation", "anisotropic_rotation", Kind::Float, Conversion::Computed, "radians to a fraction of a turn", false },
        { "dispersion", "", Kind::Float, Conversion::Dropped, "Principled BSDF has no dispersion", true },
    };
    return table;
}

const Table&
disneyPrincipledTable()
{
    static const Table table = {
        { "baseColor", "base_color", Kind::Colour3, Conversion::Direct, "", false },
        { "metallic", "metallic", Kind::Float, Conversion::Direct, "", false },
        { "roughness", "roughness", Kind::Float, Conversion::Direct, "", false },
        { "anisotropic", "anisotropic", Kind::Float, Conversion::Direct, "", false },
        { "specular", "specular_ior_level", Kind::Float, Conversion::Direct, "Disney's 0.5 is the same 4% reflectance as a level of 0.5", false },
        { "specularTint", "specular_tint", Kind::Float, Conversion::Computed, "a blend from white to the base colour", false },
        { "sheen", "sheen_weight", Kind::Float, Conversion::Direct, "", false },
        { "sheenTint", "sheen_tint", Kind::Float, Conversion::Computed, "a blend from white to the base colour", false },
        { "clearcoat", "coat_weight", Kind::Float, Conversion::Direct, "Disney's clearcoat is a different lobe", true },
        { "clearcoatGloss", "coat_roughness", Kind::Float, Conversion::Computed, "one minus it", true },
        { "specTrans", "transmission_weight", Kind::Float, Conversion::Direct, "", false },
        { "ior", "ior", Kind::Float, Conversion::Direct, "", false },
        { "subsurface", "subsurface_weight", Kind::Float, Conversion::Direct, "Disney's subsurface is a diffuse blend, Cycles' a scattering model", true },
        { "subsurfaceDistance", "subsurface_radius", Kind::Colour3, Conversion::Direct, "subsurface_scale is 1", true },
    };
    return table;
}

bool
isConstant(const Value& v)
{
    return v.valid && !v.connected;
}

Value
constant(float v)
{
    return mtlxCyclesConstant(Kind::Float, v);
}

Value
colour(float r, float g, float b)
{
    return mtlxCyclesConstant(Kind::Colour3, r, g, b);
}

// A principled_bsdf under construction, with the arithmetic its inputs need. Constants fold, so a
// default-valued surface needs no node besides the BSDF.
class Builder {
public:
    explicit Builder(MtlxExpansion& expansion)
        : e(expansion)
        , node(mtlxCyclesNode("principled_bsdf"))
    {
    }

    Value get(const char* input, Kind kind) const
    {
        return mtlxCyclesFolded(e, mtlxCyclesInput(e, input, kind));
    }

    void set(const char* socket, const Value& value)
    {
        mtlxCyclesSet(node, socket, value);
    }

    void setInteger(const char* socket, const Value& value)
    {
        if (isConstant(value)) {
            node.parameters[socket] = MtlxParameter { VtValue(value.constant[0] != 0.f ? 1 : 0), "integer", std::string() };
        }
    }

    void applyDirect(const Table& table)
    {
        for (const MtlxCyclesSurfaceInput& row : table) {
            if (row.conversion == Conversion::Direct) {
                set(row.socket, get(row.input, row.kind));
            }
        }
    }

    Value mulFloat(const char* suffix, const Value& a, const Value& b)
    {
        if (!a.valid || !b.valid) {
            return Value();
        }
        if (isConstant(a) && isConstant(b)) {
            return constant(a.constant[0] * b.constant[0]);
        }
        if (isConstant(a) && a.constant[0] == 1.f) {
            return b;
        }
        if (isConstant(b) && b.constant[0] == 1.f) {
            return a;
        }
        return math(suffix, "multiply", a, b);
    }

    Value scaleFloat(const char* suffix, const Value& a, float k)
    {
        return mulFloat(suffix, a, constant(k));
    }

    Value oneMinus(const char* suffix, const Value& a)
    {
        if (!a.valid) {
            return Value();
        }
        if (isConstant(a)) {
            return constant(1.f - a.constant[0]);
        }
        return math(suffix, "subtract", constant(1.f), a);
    }

    // A colour times a float weight, through a vector math scale since the math node is float only.
    Value scaleColour(const char* suffix, const Value& c, const Value& weight)
    {
        if (!c.valid || !weight.valid) {
            return Value();
        }
        if (isConstant(c) && isConstant(weight)) {
            return colour(c.constant[0] * weight.constant[0], c.constant[1] * weight.constant[0], c.constant[2] * weight.constant[0]);
        }
        if (isConstant(weight) && weight.constant[0] == 1.f) {
            return c;
        }
        MtlxNode scale = mtlxCyclesNode("vector_math");
        mtlxCyclesSetEnum(scale, "math_type", "scale");
        mtlxCyclesSet(scale, "vector1", c);
        mtlxCyclesSet(scale, "scale", weight);
        return mtlxCyclesConnected(Kind::Colour3, mtlxCyclesEmit(e, suffix, std::move(scale), "vector"));
    }

    // a lerped to b by fac.
    Value mixColour(const char* suffix, const Value& a, const Value& b, const Value& fac)
    {
        if (!a.valid || !b.valid || !fac.valid) {
            return a;
        }
        if (isConstant(fac)) {
            if (fac.constant[0] == 0.f) {
                return a;
            }
            if (fac.constant[0] == 1.f) {
                return b;
            }
            if (isConstant(a) && isConstant(b)) {
                const float t = fac.constant[0];
                return colour(a.constant[0] + t * (b.constant[0] - a.constant[0]), a.constant[1] + t * (b.constant[1] - a.constant[1]), a.constant[2] + t * (b.constant[2] - a.constant[2]));
            }
        }
        MtlxNode mix = mtlxCyclesNode("mix");
        mtlxCyclesSetEnum(mix, "mix_type", "mix");
        mtlxCyclesSet(mix, "fac", fac);
        mtlxCyclesSet(mix, "color1", a);
        mtlxCyclesSet(mix, "color2", b);
        return mtlxCyclesConnected(Kind::Colour3, mtlxCyclesEmit(e, suffix, std::move(mix), "color"));
    }

    // base_color after the lobes Cycles tints through it: scattering and glass.
    Value tintedBase(const Value& base, const Value& subsurfaceWeight, const Value& subsurfaceColour, const Value& transmissionWeight, const Value& transmissionColour)
    {
        Value result = base;
        if (subsurfaceColour.valid) {
            result = mixColour("subsurface_tint", result, subsurfaceColour, subsurfaceWeight);
        }
        if (transmissionColour.valid) {
            result = mixColour("transmission_tint", result, transmissionColour, transmissionWeight);
        }
        return result;
    }

    // 1 where value is at or above threshold. The comparison node is strictly greater, hence the
    // nudge.
    Value cutout(const char* suffix, const Value& value, const Value& threshold)
    {
        if (!value.valid || !threshold.valid) {
            return Value();
        }
        if (isConstant(value) && isConstant(threshold)) {
            return constant(value.constant[0] >= threshold.constant[0] ? 1.f : 0.f);
        }
        const Value nudged = isConstant(threshold) ? constant(threshold.constant[0] - 1e-6f) : math(suffix, "subtract", threshold, constant(1e-6f));
        return math(suffix, "greater_than", value, nudged);
    }

    // The cutout when threshold is above 0 and value as it is otherwise, for a threshold that is
    // not fixed.
    Value cutoutOrValue(const char* suffix, const Value& value, const Value& threshold)
    {
        if (!value.valid || !threshold.valid) {
            return value;
        }
        if (isConstant(threshold)) {
            return threshold.constant[0] > 0.f ? cutout(suffix, value, threshold) : value;
        }
        const Value cut = cutout(suffix, value, threshold);
        const Value active = math(suffix, "greater_than", threshold, constant(0.f));
        return math(suffix, "multiply_add", active, math(suffix, "subtract", cut, value), value);
    }

    // The alpha a glTF alpha mode gives: 0 opaque, 1 the cutout at cutoff, 2 alpha itself.
    Value alphaForMode(const Value& mode, const Value& alpha, const Value& cutoff)
    {
        if (!mode.valid || !alpha.valid) {
            return Value();
        }
        if (isConstant(mode)) {
            if (mode.constant[0] == 1.f) {
                return cutout("alpha_cutout", alpha, cutoff);
            }
            return mode.constant[0] == 2.f ? alpha : constant(1.f);
        }
        const Value cut = cutout("alpha_cutout", alpha, cutoff);
        const Value blend = math("alpha_blend", "compare", mode, constant(2.f), constant(0.5f));
        const Value mask = math("alpha_mask", "compare", mode, constant(1.f), constant(0.5f));
        const Value opaque = math("alpha_opaque", "compare", mode, constant(0.f), constant(0.5f));
        const Value masked = cut.valid ? math("alpha_masked", "multiply_add", mask, cut, opaque) : opaque;
        return math("alpha_mode", "multiply_add", blend, alpha, masked);
    }

    Value luminance(const char* suffix, const Value& c)
    {
        if (!c.valid) {
            return Value();
        }
        if (isConstant(c)) {
            return constant(0.2126f * c.constant[0] + 0.7152f * c.constant[1] + 0.0722f * c.constant[2]);
        }
        MtlxNode bw = mtlxCyclesNode("rgb_to_bw");
        mtlxCyclesSet(bw, "color", c);
        return mtlxCyclesConnected(Kind::Float, mtlxCyclesEmit(e, suffix, std::move(bw), "val"));
    }

    bool finish()
    {
        e.setOutput("out", mtlxCyclesEmit(e, std::string(), std::move(node), "BSDF"));
        return true;
    }

    MtlxExpansion& e;
    MtlxNode node;

private:
    Value math(const char* suffix, const char* type, const Value& a, const Value& b, const Value& c = Value())
    {
        MtlxNode m = mtlxCyclesNode("math");
        mtlxCyclesSetEnum(m, "math_type", type);
        mtlxCyclesSet(m, "value1", a);
        mtlxCyclesSet(m, "value2", b);
        if (c.valid) {
            mtlxCyclesSet(m, "value3", c);
        }
        return mtlxCyclesConnected(Kind::Float, mtlxCyclesEmit(e, suffix, std::move(m), "value"));
    }
};

bool
expandStandardSurface(MtlxExpansion& e)
{
    Builder b(e);
    b.applyDirect(standardSurfaceTable());
    const Value base = b.scaleColour("base_weighted", b.get("base_color", Kind::Colour3), b.get("base", Kind::Float));
    b.set("base_color", b.tintedBase(base, b.get("subsurface", Kind::Float), b.get("subsurface_color", Kind::Colour3), b.get("transmission", Kind::Float), b.get("transmission_color", Kind::Colour3)));
    b.set("specular_ior_level", b.scaleFloat("specular_level", b.get("specular", Kind::Float), 0.5f));
    b.set("alpha", b.luminance("opacity_luminance", b.get("opacity", Kind::Colour3)));
    b.setInteger("thin_wall", b.get("thin_walled", Kind::Float));
    return b.finish();
}

bool
expandOpenPbrSurface(MtlxExpansion& e)
{
    Builder b(e);
    b.applyDirect(openPbrTable());
    const Value base = b.scaleColour("base_weighted", b.get("base_color", Kind::Colour3), b.get("base_weight", Kind::Float));
    b.set("base_color", b.tintedBase(base, b.get("subsurface_weight", Kind::Float), b.get("subsurface_color", Kind::Colour3), b.get("transmission_weight", Kind::Float), b.get("transmission_color", Kind::Colour3)));
    b.set("specular_ior_level", b.scaleFloat("specular_level", b.get("specular_weight", Kind::Float), 0.5f));
    const Value thickness = b.scaleFloat("thin_film_nanometres", b.get("thin_film_thickness", Kind::Float), 1000.f);
    b.set("thin_film_thickness", b.mulFloat("thin_film_weighted", thickness, b.get("thin_film_weight", Kind::Float)));
    b.setInteger("thin_wall", b.get("geometry_thin_walled", Kind::Float));
    return b.finish();
}

// UsdPreviewSurface's normal is tangent space in [-1, 1]; the normal map node reads [0, 1].
bool
usdNormal(Builder& b)
{
    const Value normal = b.get("normal", Kind::Vector3);
    if (!normal.valid) {
        return true;
    }
    Value encoded = normal;
    if (isConstant(normal)) {
        if (normal.constant[0] == 0.f && normal.constant[1] == 0.f && normal.constant[2] == 1.f) {
            return true;
        }
        encoded = mtlxCyclesConstant(Kind::Vector3, 0.5f * normal.constant[0] + 0.5f, 0.5f * normal.constant[1] + 0.5f, 0.5f * normal.constant[2] + 0.5f);
    } else {
        MtlxNode scale = mtlxCyclesNode("vector_math");
        mtlxCyclesSetEnum(scale, "math_type", "multiply_add");
        mtlxCyclesSet(scale, "vector1", normal);
        mtlxCyclesSet(scale, "vector2", mtlxCyclesConstant(Kind::Vector3, 0.5f, 0.5f, 0.5f));
        mtlxCyclesSet(scale, "vector3", mtlxCyclesConstant(Kind::Vector3, 0.5f, 0.5f, 0.5f));
        encoded = mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(b.e, "normal_encoded", std::move(scale), "vector"));
    }
    MtlxNode map = mtlxCyclesNode("normal_map");
    mtlxCyclesSetEnum(map, "space", "tangent");
    mtlxCyclesSet(map, "color", encoded);
    b.set("normal", mtlxCyclesConnected(Kind::Vector3, mtlxCyclesEmit(b.e, "normal_map", std::move(map), "normal")));
    return true;
}

bool
expandUsdPreviewSurface(MtlxExpansion& e)
{
    Builder b(e);
    b.applyDirect(usdPreviewSurfaceTable());
    if (b.get("emissiveColor", Kind::Colour3).valid) {
        b.set("emission_strength", constant(1.f));
    }
    const Value workflow = b.get("useSpecularWorkflow", Kind::Float);
    if (isConstant(workflow) && workflow.constant[0] != 0.f) {
        b.set("metallic", constant(0.f));
        b.set("specular_tint", b.get("specularColor", Kind::Colour3));
    } else if (workflow.valid && workflow.connected) {
        b.set("metallic", b.mulFloat("metallic_workflow", b.get("metallic", Kind::Float), b.oneMinus("workflow_off", workflow)));
        b.set("specular_tint", b.mixColour("specular_workflow", colour(1.f, 1.f, 1.f), b.get("specularColor", Kind::Colour3), workflow));
    } else {
        b.set("metallic", b.get("metallic", Kind::Float));
    }
    const Value opacity = b.get("opacity", Kind::Float);
    const Value threshold = b.get("opacityThreshold", Kind::Float);
    b.set("alpha", b.cutoutOrValue("opacity_cutout", opacity, threshold));
    return usdNormal(b) && b.finish();
}

bool
expandGltfPbr(MtlxExpansion& e)
{
    Builder b(e);
    b.applyDirect(gltfPbrTable());
    b.set("specular_ior_level", b.scaleFloat("specular_level", b.get("specular", Kind::Float), 0.5f));

    const Value mode = b.get("alpha_mode", Kind::Float);
    const Value alpha = b.get("alpha", Kind::Float);
    const Value cutoff = b.get("alpha_cutoff", Kind::Float);
    b.set("alpha", b.alphaForMode(mode, alpha, cutoff));

    b.set("thin_film_thickness", b.mulFloat("iridescence_thickness", b.get("iridescence_thickness", Kind::Float), b.get("iridescence", Kind::Float)));

    const Value sheen = b.get("sheen_color", Kind::Colour3);
    b.set("sheen_tint", sheen);
    if (isConstant(sheen)) {
        const bool black = sheen.constant[0] <= 0.f && sheen.constant[1] <= 0.f && sheen.constant[2] <= 0.f;
        b.set("sheen_weight", constant(black ? 0.f : 1.f));
    } else if (sheen.valid) {
        b.set("sheen_weight", constant(1.f));
    }

    b.set("anisotropic_rotation", b.scaleFloat("anisotropy_turns", b.get("anisotropy_rotation", Kind::Float), 1.f / kTwoPi));
    return b.finish();
}

bool
expandDisneyPrincipled(MtlxExpansion& e)
{
    Builder b(e);
    b.applyDirect(disneyPrincipledTable());
    const Value base = b.get("baseColor", Kind::Colour3);
    const Value white = colour(1.f, 1.f, 1.f);
    b.set("specular_tint", b.mixColour("specular_tint", white, base, b.get("specularTint", Kind::Float)));
    b.set("sheen_tint", b.mixColour("sheen_tint", white, base, b.get("sheenTint", Kind::Float)));
    b.set("coat_roughness", b.oneMinus("coat_roughness", b.get("clearcoatGloss", Kind::Float)));
    b.set("subsurface_scale", constant(1.f));
    return b.finish();
}

void
mapSurface(MtlxBackend& backend, const char* nodeDef, const Table& table, MtlxExpandFn expand)
{
    MtlxNodeMapping surface;
    surface.direct = true;
    surface.expand = std::move(expand);
    for (const MtlxCyclesSurfaceInput& row : table) {
        MtlxInputMapping input;
        input.drop = row.conversion == Conversion::Dropped;
        input.approximate = row.approximate;
        surface.inputs[row.input] = input;
    }
    backend.map(nodeDef, std::move(surface));
}
} // anon namespace

const std::vector<MtlxCyclesSurfaceTable>&
mtlxCyclesSurfaceTables()
{
    static const std::vector<MtlxCyclesSurfaceTable> tables = {
        { "ND_open_pbr_surface_surfaceshader", openPbrTable() },
        { "ND_standard_surface_surfaceshader", standardSurfaceTable() },
        { "ND_UsdPreviewSurface_surfaceshader", usdPreviewSurfaceTable() },
        { "ND_gltf_pbr_surfaceshader", gltfPbrTable() },
        { "ND_disney_principled", disneyPrincipledTable() },
    };
    return tables;
}

void
mapMtlxCyclesSurfaces(MtlxBackend& backend)
{
    mapSurface(backend, "ND_open_pbr_surface_surfaceshader", openPbrTable(), expandOpenPbrSurface);
    mapSurface(backend, "ND_standard_surface_surfaceshader", standardSurfaceTable(), expandStandardSurface);
    mapSurface(backend, "ND_standard_surface_surfaceshader_100", standardSurfaceTable(), expandStandardSurface);
    mapSurface(backend, "ND_UsdPreviewSurface_surfaceshader", usdPreviewSurfaceTable(), expandUsdPreviewSurface);
    mapSurface(backend, "ND_gltf_pbr_surfaceshader", gltfPbrTable(), expandGltfPbr);
    mapSurface(backend, "ND_disney_principled", disneyPrincipledTable(), expandDisneyPrincipled);
}

NATRON_NAMESPACE_EXIT
