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

#include "MaterialSettings.h"

#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

MaterialSetting
setting(const std::string& renderer,
        const std::string& key,
        const std::string& scriptName,
        const std::string& label,
        MaterialSettingType type,
        const std::string& hint)
{
    MaterialSetting ret;

    ret.renderer = renderer;
    ret.key = key;
    ret.configKey = renderer + ":" + key;
    ret.scriptName = scriptName;
    ret.label = label;
    ret.type = type;
    ret.hint = hint;

    return ret;
}

MaterialSettingChoice
choice(const std::string& name,
       const std::string& label,
       int value)
{
    MaterialSettingChoice ret;

    ret.name = name;
    ret.label = label;
    ret.value = value;

    return ret;
}

std::vector<MaterialSetting>
makeCycles()
{
    std::vector<MaterialSetting> ret;

    MaterialSetting displacement = setting(kShaderTargetCycles, "displacement_method", "displacementMethod", "Displacement Method", MaterialSettingType::Enum,
                                           "How the Cycles Displacement terminal moves the surface. Bump only shades as if "
                                           "displaced, True moves the geometry's vertices, so the mesh needs vertices dense "
                                           "enough to show it, and Both moves them and bumps the detail between them.");
    displacement.choices = { choice("bump", "Bump", 0), choice("true", "True", 1), choice("both", "Both", 2) };
    ret.push_back(displacement);

    MaterialSetting emission = setting(kShaderTargetCycles, "emission_sampling_method", "emissionSamplingMethod", "Emission Sampling Method", MaterialSettingType::Enum,
                                       "Which sides of an emissive surface Cycles samples as a light. Auto picks from "
                                       "the emission, None treats the surface as a plain emitter that lights the scene "
                                       "only where rays happen to hit it.");
    emission.choices = { choice("none", "None", 0), choice("auto", "Auto", 1), choice("front", "Front", 2), choice("back", "Back", 3), choice("front_back", "Front Back", 4) };
    emission.defaultChoice = 1;
    ret.push_back(emission);

    MaterialSetting shadow = setting(kShaderTargetCycles, "use_transparent_shadow", "useTransparentShadow", "Use Transparent Shadow", MaterialSettingType::Bool,
                                     "Shadow rays pass through the surface where it is transparent. Off, the "
                                     "surface casts a full shadow whatever its transparency.");
    shadow.defaultValue = 1.;
    ret.push_back(shadow);

    MaterialSetting bump = setting(kShaderTargetCycles, "use_bump_map_correction", "useBumpMapCorrection", "Use Bump Map Correction", MaterialSettingType::Bool,
                                   "Corrects the shading normals a bump map gives at grazing angles, where they "
                                   "would face away from the camera and turn black.");
    bump.defaultValue = 1.;
    ret.push_back(bump);

    MaterialSetting volumeSampling = setting(kShaderTargetCycles, "volume_sampling_method", "volumeSamplingMethod", "Volume Sampling Method", MaterialSettingType::Enum,
                                             "How Cycles picks the points it shades along a ray through the volume. "
                                             "Distance suits dense volumes, Equiangular volumes lit by nearby small "
                                             "lights, and Multiple Importance mixes the two.");
    volumeSampling.choices = { choice("distance", "Distance", 0), choice("equiangular", "Equiangular", 1), choice("multiple_importance", "Multiple Importance", 2) };
    volumeSampling.defaultChoice = 2;
    ret.push_back(volumeSampling);

    MaterialSetting interpolation = setting(kShaderTargetCycles, "volume_interpolation_method", "volumeInterpolationMethod", "Volume Interpolation Method", MaterialSettingType::Enum,
                                            "How the volume's grids are read between their voxels: Linear, or Cubic, "
                                            "which is smoother and slower.");
    interpolation.choices = { choice("linear", "Linear", 0), choice("cubic", "Cubic", 1) };
    ret.push_back(interpolation);

    MaterialSetting stepRate = setting(kShaderTargetCycles, "volume_step_rate", "volumeStepRate", "Volume Step Rate", MaterialSettingType::Float,
                                       "Scales the distance between the steps Cycles takes through a volume whose "
                                       "density varies. Lower is more accurate and slower.");
    stepRate.defaultValue = 1.;
    // Cycles divides the volume into steps of this times the voxel size and does not clamp it.
    stepRate.hasMinimum = true;
    stepRate.minimum = 0.01;
    stepRate.hasDisplayMinimum = true;
    stepRate.displayMinimum = 0.01;
    stepRate.hasDisplayMaximum = true;
    stepRate.displayMaximum = 10.;
    ret.push_back(stepRate);

    MaterialSetting passId = setting(kShaderTargetCycles, "pass_id", "passId", "Pass Id", MaterialSettingType::Int,
                                     "The material's index, which the material index pass writes for every pixel the "
                                     "material covers.");
    passId.hasDisplayMinimum = true;
    passId.displayMinimum = 0.;
    passId.hasDisplayMaximum = true;
    passId.displayMaximum = 100.;
    ret.push_back(passId);

    return ret;
} // makeCycles

std::vector<MaterialSetting>
makeMoonRay()
{
    std::vector<MaterialSetting> ret;

    MaterialSetting priority = setting(kShaderTargetMoonRay, "priority", "priority", "Priority", MaterialSettingType::Int,
                                       "The material's precedence where overlapping dielectrics meet. A lower number "
                                       "overrides a higher one, and 0 ignores priority. A non-zero priority also lets "
                                       "MoonRay remove the geometry's overlap with itself automatically.");
    priority.hasDisplayMinimum = true;
    priority.displayMinimum = 0.;
    priority.hasDisplayMaximum = true;
    priority.displayMaximum = 10.;
    ret.push_back(priority);

    MaterialSetting label = setting(kShaderTargetMoonRay, "label", "materialLabel", "Material Label", MaterialSettingType::String,
                                    "The name material and light AOVs select the material by.");
    ret.push_back(label);

    ret.push_back(setting(kShaderTargetMoonRay, "record_reflected_cryptomatte", "recordReflectedCryptomatte", "Record Reflected Cryptomatte", MaterialSettingType::Bool,
                          "The next surface the material reflects appears in the reflected cryptomatte layers."));

    ret.push_back(setting(kShaderTargetMoonRay, "record_refracted_cryptomatte", "recordRefractedCryptomatte", "Record Refracted Cryptomatte", MaterialSettingType::Bool,
                          "The next surface seen through the material appears in the refracted cryptomatte layers."));

    MaterialSetting caustics = setting(kShaderTargetMoonRay, "casts_caustics", "castsCaustics", "Casts Caustics", MaterialSettingType::Bool,
                                       "Light paths continue through the material's specular reflection and "
                                       "transmission, so it casts caustics onto the surfaces around it.");
    caustics.dwaBaseOnly = true;
    ret.push_back(caustics);

    MaterialSetting selfIntersections = setting(kShaderTargetMoonRay, "resolve_self_intersections", "resolveSelfIntersections", "Resolve Self Intersections", MaterialSettingType::Bool,
                                                "Random walk subsurface scattering evaluates only the intersections where a "
                                                "path exits the surface, which resolves self-intersecting geometry.");
    selfIntersections.defaultValue = 1.;
    selfIntersections.dwaBaseOnly = true;
    ret.push_back(selfIntersections);

    MaterialSetting sssNormal = setting(kShaderTargetMoonRay, "enable_sss_input_normal", "enableSSSInputNormal", "Enable SSS Input Normal", MaterialSettingType::Bool,
                                        "Subsurface scattering samples read the normal map too: more accurate, and "
                                        "possibly slower.");
    sssNormal.dwaBaseOnly = true;
    ret.push_back(sssNormal);

    MaterialSetting strategy = setting(kShaderTargetMoonRay, "normal_AA_strategy", "normalAAStrategy", "Normal AA Strategy", MaterialSettingType::Enum,
                                       "How the normal map is anti-aliased. None uses plain mip-mapping. Toksvig "
                                       "raises the specular roughness to make up for the detail mip-mapping filters "
                                       "out.");
    strategy.choices = { choice("none", "None", 0), choice("toksvig", "Toksvig", 1) };
    strategy.dwaBaseOnly = true;
    ret.push_back(strategy);

    MaterialSetting dial = setting(kShaderTargetMoonRay, "normal_AA_dial", "normalAADial", "Normal AA Dial", MaterialSettingType::Float,
                                   "How much roughness the Toksvig normal AA strategy adds.");
    dial.defaultValue = 1.;
    dial.hasDisplayMinimum = true;
    dial.displayMinimum = 0.;
    dial.hasDisplayMaximum = true;
    dial.displayMaximum = 2.;
    dial.dwaBaseOnly = true;
    ret.push_back(dial);

    return ret;
} // makeMoonRay

NATRON_NAMESPACE_ANONYMOUS_EXIT

namespace MaterialSettings {
const std::vector<MaterialSetting>&
cycles()
{
    static const std::vector<MaterialSetting> settings = makeCycles();

    return settings;
}

const std::vector<MaterialSetting>&
moonray()
{
    static const std::vector<MaterialSetting> settings = makeMoonRay();

    return settings;
}
} // namespace MaterialSettings

NATRON_NAMESPACE_EXIT
