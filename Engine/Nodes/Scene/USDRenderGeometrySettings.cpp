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

#include "USDRenderGeometrySettings.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/NoMaterialFallback.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ScenePayload.h"

#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/specializes.h>
#include <pxr/usd/usdGeom/gprim.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/subset.h>
#include <pxr/usd/usdGeom/tokens.h>

NATRON_NAMESPACE_ENTER

enum class GeometrySettingType {
    Bool,
    Int,
    Float,
    Enum,
};

enum class GeometryPrimvarValue {
    Bool,
    Int,
    Float,
    // MoonRay's motion_blur_type: on is best (-1), the attribute's default, and off is static (0).
    MotionBlurType,
};

struct GeometryPrimvar {
    std::string name;
    GeometryPrimvarValue value;
};

struct GeometrySettingChoice {
    std::string name;
    std::string label;
};

struct GeometrySetting {
    std::string scriptName;
    std::string label;
    GeometrySettingType type;
    double defaultValue;
    bool hasMinimum;
    double minimum;
    bool hasDisplayRange;
    double displayMinimum;
    double displayMaximum;
    std::vector<GeometrySettingChoice> choices;
    bool animates;
    std::string hint;
    std::vector<GeometryPrimvar> primvars;
};

namespace {
const U64 kImageableFilterKey = 0x47454f4d534554ULL;

const char kStormIgnores[] = " Storm ignores it.";

struct GeometryGroup {
    const char* name;
    const char* label;
    const char* hint;
    std::vector<GeometrySetting> settings;
};

GeometryPrimvar
boolPrimvar(const char* name)
{
    return GeometryPrimvar { name, GeometryPrimvarValue::Bool };
}

GeometrySetting
toggle(const char* scriptName,
       const char* label,
       bool defaultValue,
       const std::string& hint,
       const std::vector<GeometryPrimvar>& primvars)
{
    return GeometrySetting { scriptName, label, GeometrySettingType::Bool, defaultValue ? 1. : 0., false, 0., false, 0., 0., {}, true, hint + kStormIgnores, primvars };
}

GeometrySetting
number(const char* scriptName,
       const char* label,
       GeometrySettingType type,
       double defaultValue,
       double minimum,
       double displayMaximum,
       const std::string& hint,
       const GeometryPrimvar& primvar)
{
    return GeometrySetting { scriptName, label, type, defaultValue, true, minimum, true, minimum, displayMaximum, {}, true, hint + kStormIgnores, { primvar } };
}

std::vector<GeometryGroup>
buildGroups()
{
    std::vector<GeometryGroup> groups;

    GeometryGroup visibility { "visibility", "Visibility", "Which rays see the prims. A prim hidden from a ray type is skipped by those rays only: hidden "
                                                           "from the camera it still casts shadows and shows in reflections.",
                               {} };
    visibility.settings.push_back(toggle("camera", "Camera", true,
                                         "Whether camera rays see the prims. Off, they are not in the image but still cast "
                                         "shadows and show in reflections. Cycles and MoonRay.",
                                         { boolPrimvar("cycles:object:visibility:camera"), boolPrimvar("moonray:visible_in_camera") }));
    visibility.settings.push_back(toggle("shadow", "Shadow", true,
                                         "Whether the prims cast shadows. Cycles and MoonRay.",
                                         { boolPrimvar("cycles:object:visibility:shadow"), boolPrimvar("moonray:visible_shadow") }));
    visibility.settings.push_back(toggle("diffuse", "Diffuse", true,
                                         "Whether diffuse bounces see the prims, so they light other surfaces indirectly. "
                                         "Cycles and MoonRay; MoonRay sets diffuse reflection and diffuse transmission.",
                                         { boolPrimvar("cycles:object:visibility:diffuse"), boolPrimvar("moonray:visible_diffuse_reflection"),
                                           boolPrimvar("moonray:visible_diffuse_transmission") }));
    visibility.settings.push_back(toggle("glossy", "Glossy", true,
                                         "Whether the prims show in glossy and mirror reflections. Cycles and MoonRay; MoonRay "
                                         "sets glossy reflection and mirror reflection.",
                                         { boolPrimvar("cycles:object:visibility:glossy"), boolPrimvar("moonray:visible_glossy_reflection"),
                                           boolPrimvar("moonray:visible_mirror_reflection") }));
    visibility.settings.push_back(toggle("transmission", "Transmission", true,
                                         "Whether the prims show through refractive surfaces. Cycles and MoonRay; MoonRay sets "
                                         "glossy transmission and mirror transmission.",
                                         { boolPrimvar("cycles:object:visibility:transmission"), boolPrimvar("moonray:visible_glossy_transmission"),
                                           boolPrimvar("moonray:visible_mirror_transmission") }));
    visibility.settings.push_back(toggle("volumeScatter", "Volume Scatter", true,
                                         "Whether rays scattered inside volumes see the prims. Cycles and MoonRay.",
                                         { boolPrimvar("cycles:object:visibility:scatter"), boolPrimvar("moonray:visible_volume") }));
    groups.push_back(visibility);

    GeometryGroup matte { "holdoutAndShadowCatcher", "Holdout And Shadow Catcher", "Cut the prims out of the image, or make them catch shadows only.", {} };
    GeometrySetting holdout = toggle(kUSDRenderGeometrySettingsParamHoldout, "Holdout", false,
                                     "Cuts the prims out of the image: where the camera sees them the image is transparent, "
                                     "while shadows, reflections and bounces keep their look. Cycles and MoonRay. For "
                                     "MoonRay, each gprim at or under a matched prim is bound to a variant of its material, "
                                     "named after it with _holdout, that specializes it and marks it as a holdout; a gprim "
                                     "bound to no material gets a holdout material with the look each renderer gives a gprim "
                                     "with no material. Gprims inside native instances cannot be rebound; a warning names "
                                     "them. Turning the toggle off does not undo a holdout an upstream node set for MoonRay. It cannot be animated.",
                                     { boolPrimvar("cycles:object:use_holdout") });
    holdout.animates = false;
    matte.settings.push_back(holdout);
    matte.settings.push_back(toggle("shadowCatcher", "Shadow Catcher", false,
                                    "Makes the prims catch the shadows other objects cast on them and hides them otherwise, "
                                    "for compositing shadows over a plate. The caught shadow is in the Cycles AOV "
                                    "cycles:shadow_catcher. Cycles only: MoonRay has no shadow catcher yet.",
                                    { boolPrimvar("cycles:object:is_shadow_catcher") }));
    groups.push_back(matte);

    GeometryGroup motion { "motion", "Motion", "Motion blur of the prims.", {} };
    motion.settings.push_back(toggle("motionBlur", "Motion Blur", true,
                                     "Off, the prims render without motion blur even when the render has it on. In Cycles "
                                     "the prims' deformation and transform blur both stop; in MoonRay only the deformation "
                                     "blur stops, and a moving transform still blurs.",
                                     { boolPrimvar("cycles:geometry:use_motion_blur"),
                                       GeometryPrimvar { "moonray:motion_blur_type", GeometryPrimvarValue::MotionBlurType } }));
    groups.push_back(motion);

    GeometryGroup subdivision { "subdivision", "Subdivision", "How finely subdivided meshes are tessellated, overriding the render's subdivision "
                                                              "settings for these prims. They apply only to meshes the render subdivides.",
                                {} };
    subdivision.settings.push_back(number("dicingRate", "Dicing Rate", GeometrySettingType::Float, 1., 0.01, 4.,
                                          "Multiplies the render's Dicing Rate for the prims: below 1 is finer, above 1 coarser. "
                                          "Cycles only, and only on a mesh that is subdivided.",
                                          GeometryPrimvar { "cycles:dicing_rate", GeometryPrimvarValue::Float }));
    subdivision.settings.push_back(number("maxSubdivisionLevel", "Max Subdivision Level", GeometrySettingType::Int, 12., 0., 16.,
                                          "Replaces the render's Max Subdivision Level for the prims: the most times a face "
                                          "may be split in half along each side. Cycles only, and only on a mesh that is "
                                          "subdivided.",
                                          GeometryPrimvar { "cycles:max_level", GeometryPrimvarValue::Int }));
    subdivision.settings.push_back(number("meshResolution", "Mesh Resolution", GeometrySettingType::Float, 2., 1., 16.,
                                          "Replaces the render's Mesh Resolution for the prims: how many times each side of a "
                                          "face is split, at most. MoonRay only.",
                                          GeometryPrimvar { "moonray:mesh_resolution", GeometryPrimvarValue::Float }));
    subdivision.settings.push_back(number("adaptiveError", "Adaptive Error", GeometrySettingType::Float, 0., 0., 4.,
                                          "Replaces the render's Adaptive Error for the prims: the largest distance, in pixels, "
                                          "the tessellation may stray from the smooth surface. 0 splits every face Mesh "
                                          "Resolution times. MoonRay only.",
                                          GeometryPrimvar { "moonray:adaptive_error", GeometryPrimvarValue::Float }));
    groups.push_back(subdivision);

    GeometryGroup cycles { "cycles", "Cycles", "Settings only Cycles reads.", {} };
    cycles.settings.push_back(number("shadowTerminatorShadingOffset", "Shadow Terminator Shading Offset", GeometrySettingType::Float, 0., 0., 1.,
                                     "Pushes the shading of the prims towards the light to soften the faceted terminator "
                                     "low-polygon smooth-shaded meshes show where light turns to shadow. Cycles only.",
                                     GeometryPrimvar { "cycles:object:shadow_terminator_shading_offset", GeometryPrimvarValue::Float }));
    cycles.settings.push_back(number("shadowTerminatorGeometryOffset", "Shadow Terminator Geometry Offset", GeometrySettingType::Float, 0.1, 0., 1.,
                                     "Moves the start of shadow rays off the surface of the prims, as if the mesh were "
                                     "smooth, which removes the jagged shadow terminator on low-polygon meshes. Cycles only.",
                                     GeometryPrimvar { "cycles:object:shadow_terminator_geometry_offset", GeometryPrimvarValue::Float }));
    cycles.settings.push_back(toggle("causticsCaster", "Caustics Caster", false,
                                     "Lets the prims cast caustics, refracting or reflecting light into sharp patterns on a "
                                     "caustics receiver. A light lights caustics only with its Caustics toggle on. Cycles "
                                     "only.",
                                     { boolPrimvar("cycles:object:is_caustics_caster") }));
    cycles.settings.push_back(toggle("causticsReceiver", "Caustics Receiver", false,
                                     "Lets the prims receive the caustics casters cast. A light lights caustics only with "
                                     "its Caustics toggle on. Cycles only.",
                                     { boolPrimvar("cycles:object:is_caustics_receiver") }));
    groups.push_back(cycles);

    GeometryGroup moonRay { "moonRay", "MoonRay", "Settings only MoonRay reads.", {} };
    GeometrySetting doubleSided { "doubleSided", "Double Sided", GeometrySettingType::Enum, 0., false, 0., false, 0., 0., { { "twoSided", "Two Sided" }, { "singleSided", "Single Sided" }, { "meshDefault", "Mesh Default" } }, true, std::string("Which sides of the prims' surfaces render. Two Sided renders both, Single Sided "
                                                                                                                                                                                                                                                   "only the side the normals face, and Mesh Default follows each mesh's own Double "
                                                                                                                                                                                                                                                   "Sided flag. MoonRay only.")
                                      + kStormIgnores,
                                  { GeometryPrimvar { "moonray:side_type", GeometryPrimvarValue::Int } } };
    moonRay.settings.push_back(doubleSided);
    groups.push_back(moonRay);

    return groups;
} // buildGroups

const std::vector<GeometryGroup>&
geometryGroups()
{
    static const std::vector<GeometryGroup> groups = buildGroups();

    return groups;
}

bool
isImageable(const PXR_NS::UsdPrim& prim)
{
    return prim.IsA<PXR_NS::UsdGeomImageable>();
}

KnobIPtr
createValueKnob(NativeEffectBase* effect,
                const GeometrySetting& setting)
{
    const QString label = QString::fromStdString(setting.label);
    KnobIPtr ret;

    switch (setting.type) {
    case GeometrySettingType::Bool: {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(effect, label);
        k->setDefaultValue(setting.defaultValue != 0.);
        ret = k;
        break;
    }
    case GeometrySettingType::Int: {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(effect, label);
        k->setDefaultValue((int)setting.defaultValue);
        if (setting.hasMinimum) {
            k->setMinimum((int)setting.minimum);
        }
        if (setting.hasDisplayRange) {
            k->setDisplayMinimum((int)setting.displayMinimum);
            k->setDisplayMaximum((int)setting.displayMaximum);
        }
        ret = k;
        break;
    }
    case GeometrySettingType::Float: {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(effect, label);
        k->setDefaultValue(setting.defaultValue);
        if (setting.hasMinimum) {
            k->setMinimum(setting.minimum);
        }
        if (setting.hasDisplayRange) {
            k->setDisplayMinimum(setting.displayMinimum);
            k->setDisplayMaximum(setting.displayMaximum);
        }
        ret = k;
        break;
    }
    case GeometrySettingType::Enum: {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(effect, label);
        std::vector<ChoiceOption> options;
        for (const GeometrySettingChoice& choice : setting.choices) {
            options.push_back(ChoiceOption(choice.name, choice.label, ""));
        }
        k->populateChoices(options);
        k->setDefaultValue((int)setting.defaultValue);
        ret = k;
        break;
    }
    }
    if (ret) {
        ret->setName(setting.scriptName);
        ret->setHintToolTip(setting.hint);
        if (!setting.animates) {
            ret->setAnimationEnabled(false);
        }
    }

    return ret;
} // createValueKnob

PXR_NS::SdfValueTypeName
primvarType(GeometryPrimvarValue value)
{
    switch (value) {
    case GeometryPrimvarValue::Bool:
        return PXR_NS::SdfValueTypeNames->Bool;
    case GeometryPrimvarValue::Int:
    case GeometryPrimvarValue::MotionBlurType:
        return PXR_NS::SdfValueTypeNames->Int;
    case GeometryPrimvarValue::Float:
        return PXR_NS::SdfValueTypeNames->Float;
    }

    return PXR_NS::SdfValueTypeName();
}

PXR_NS::VtValue
primvarValue(GeometryPrimvarValue value,
             const KnobIPtr& knob,
             double frame)
{
    switch (value) {
    case GeometryPrimvarValue::Bool: {
        const KnobBoolPtr k = std::dynamic_pointer_cast<KnobBool>(knob);

        return k ? PXR_NS::VtValue((bool)k->getValueAtTime(frame)) : PXR_NS::VtValue();
    }
    case GeometryPrimvarValue::Int: {
        if (const KnobChoicePtr choice = std::dynamic_pointer_cast<KnobChoice>(knob)) {
            return PXR_NS::VtValue((int)choice->getValueAtTime(frame));
        }
        const KnobIntPtr k = std::dynamic_pointer_cast<KnobInt>(knob);

        return k ? PXR_NS::VtValue((int)k->getValueAtTime(frame)) : PXR_NS::VtValue();
    }
    case GeometryPrimvarValue::Float: {
        const KnobDoublePtr k = std::dynamic_pointer_cast<KnobDouble>(knob);

        return k ? PXR_NS::VtValue((float)k->getValueAtTime(frame)) : PXR_NS::VtValue();
    }
    case GeometryPrimvarValue::MotionBlurType: {
        const KnobBoolPtr k = std::dynamic_pointer_cast<KnobBool>(knob);

        return k ? PXR_NS::VtValue(k->getValueAtTime(frame) ? -1 : 0) : PXR_NS::VtValue();
    }
    }

    return PXR_NS::VtValue();
}

struct Authored {
    const GeometrySetting* setting = nullptr;
    KnobIPtr knob;
    bool animated = false;
};

struct HoldoutVariant {
    PXR_NS::SdfPath path;
    // The material the variant specializes; empty for the default material.
    PXR_NS::SdfPath original;
    // For the default material, whether its surface reads the prim's displayColor and
    // displayOpacity.
    bool readsColor = false;
    bool readsOpacity = false;
};

struct HoldoutBinding {
    PXR_NS::SdfPath prim;
    PXR_NS::SdfPath material;
    PXR_NS::TfToken purpose;
    PXR_NS::TfToken strength;
};

// A collection binding on the owner of a winning collection binding, ordered ahead of it, that
// takes over the gprims in includes with the same purpose and strength.
struct HoldoutCollection {
    PXR_NS::SdfPath owner;
    std::string name;
    std::vector<PXR_NS::SdfPath> includes;
    PXR_NS::SdfPath material;
    PXR_NS::TfToken purpose;
    PXR_NS::TfToken strength;
    // The owner's collection bindings this one is ordered ahead of, strongest first.
    std::vector<PXR_NS::TfToken> existingBindings;
};

struct HoldoutPlan {
    std::vector<HoldoutVariant> variants;
    std::vector<HoldoutBinding> bindings;
    std::vector<HoldoutCollection> collections;
    std::vector<PXR_NS::SdfPath> unbound;
    PXR_NS::SdfPath scope;
    bool defineScope = false;
};

const char kDisplayColorReader[] = "displayColorReader";
const char kDisplayOpacityReader[] = "displayOpacityReader";

bool
hasPrimvarValue(const PXR_NS::UsdPrim& prim,
                const PXR_NS::TfToken& name)
{
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(prim).FindPrimvarWithInheritance(name);

    return primvar && primvar.HasValue();
}

std::string
defaultHoldoutName(const HoldoutVariant& variant)
{
    if (!variant.readsColor && !variant.readsOpacity) {
        return kUSDRenderGeometrySettingsDefaultHoldout;
    }

    return std::string("default") + (variant.readsColor ? "Color" : "") + (variant.readsOpacity ? "Opacity" : "") + "Material" + kUSDRenderGeometrySettingsHoldoutSuffix;
}

// The purpose of a binding relationship from its name: material:binding[:purpose] for a direct
// binding and material:binding:collection[:purpose]:<name> for a collection binding.
PXR_NS::TfToken
bindingPurpose(const PXR_NS::UsdRelationship& rel)
{
    std::vector<std::string> parts;
    const std::string& name = rel.GetName().GetString();
    std::string::size_type start = 0;
    for (;;) {
        const std::string::size_type colon = name.find(':', start);
        parts.push_back(name.substr(start, colon == std::string::npos ? std::string::npos : colon - start));
        if (colon == std::string::npos) {
            break;
        }
        start = colon + 1;
    }
    const bool collection = (parts.size() > 2) && (parts[2] == "collection");
    if (collection && (parts.size() == 5)) {
        return PXR_NS::TfToken(parts[3]);
    }
    if (!collection && (parts.size() == 3)) {
        return PXR_NS::TfToken(parts[2]);
    }

    return PXR_NS::UsdShadeTokens->allPurpose;
}

bool
isHoldoutMaterial(const PXR_NS::UsdPrim& material)
{
    const PXR_NS::UsdAttribute config = material.GetAttribute(PXR_NS::TfToken(kUSDRenderGeometrySettingsHoldoutConfig));
    bool holdout = false;

    return config && config.Get(&holdout) && holdout;
}

// Whether prim is a holdout variant of original, or of the default material reading the primvars
// variant names when original is empty, as this node or an upstream one defines it.
bool
isHoldoutVariantOf(const PXR_NS::UsdPrim& prim,
                   const HoldoutVariant& variant)
{
    const PXR_NS::SdfPath& original = variant.original;
    if (!prim.IsA<PXR_NS::UsdShadeMaterial>() || !isHoldoutMaterial(prim)) {
        return false;
    }
    bool specializesAny = false;
    bool specializesOriginal = false;
    for (const PXR_NS::UsdPrimCompositionQueryArc& arc : PXR_NS::UsdPrimCompositionQuery(prim).GetCompositionArcs()) {
        if ((arc.GetArcType() != PXR_NS::PcpArcTypeSpecialize) || arc.IsAncestral()) {
            continue;
        }
        specializesAny = true;
        specializesOriginal = specializesOriginal || (arc.GetTargetPrimPath() == original);
    }

    if (!original.IsEmpty()) {
        return specializesOriginal;
    }

    return !specializesAny && (prim.GetChild(PXR_NS::TfToken(kDisplayColorReader)).IsValid() == variant.readsColor)
        && (prim.GetChild(PXR_NS::TfToken(kDisplayOpacityReader)).IsValid() == variant.readsOpacity);
}

PXR_NS::SdfPath
holdoutScope(const PXR_NS::UsdStageRefPtr& stage)
{
    const PXR_NS::UsdPrim defaultPrim = stage->GetDefaultPrim();
    // Children authored under an instance do not compose.
    const bool under = defaultPrim && !defaultPrim.IsInstance() && !defaultPrim.IsInstanceProxy();

    return (under ? defaultPrim.GetPath() : PXR_NS::SdfPath::AbsoluteRootPath()).AppendChild(PXR_NS::TfToken(kUSDRenderGeometrySettingsHoldoutScope));
}

class HoldoutPlanner {
public:
    HoldoutPlanner(const PXR_NS::UsdStageRefPtr& stage,
                   const std::vector<PXR_NS::SdfPath>& matches,
                   const std::string& collectionName,
                   HoldoutPlan* plan)
        : _stage(stage)
        , _matches(matches)
        , _collectionName(collectionName)
        , _plan(plan)
    {
        _plan->scope = holdoutScope(stage);
    }

    void plan()
    {
        for (const PXR_NS::SdfPath& path : _matches) {
            addMatch(path);
        }
    }

private:
    void addMatch(const PXR_NS::SdfPath& path)
    {
        const PXR_NS::UsdPrim matched = _stage->GetPrimAtPath(path);
        if (!matched) {
            return;
        }
        for (const PXR_NS::UsdPrim& prim : PXR_NS::UsdPrimRange(matched, PXR_NS::UsdTraverseInstanceProxies())) {
            if (!prim.IsA<PXR_NS::UsdGeomGprim>() || !_visited.insert(prim.GetPath()).second) {
                continue;
            }
            addPrim(prim, false);
            if (prim.IsInstanceProxy()) {
                continue;
            }
            for (const PXR_NS::UsdGeomSubset& subset : PXR_NS::UsdGeomSubset::GetAllGeomSubsets(PXR_NS::UsdGeomImageable(prim))) {
                addPrim(subset.GetPrim(), true);
            }
        }
    }

    bool isMatched(const PXR_NS::SdfPath& path) const
    {
        for (const PXR_NS::SdfPath& match : _matches) {
            if (path.HasPrefix(match)) {
                return true;
            }
        }

        return false;
    }

    /**
     * A direct binding authored on prim wins over a weaker binding of an ancestor, but not over a
     * stronger one, nor over a collection binding on prim itself. A winning collection binding is
     * overtaken on its own prim instead, by a collection binding of the same purpose and strength
     * ordered ahead of it, which leaves the prims the pattern does not match to the original. A
     * stronger direct binding on a matched ancestor is rebound there, since every prim it reaches is
     * matched too. A subset that does not bind a material of its own follows its gprim, which is
     * rebound already. An instance proxy takes its binding from the prototype, which an over on its
     * path cannot change.
     **/
    void addPrim(const PXR_NS::UsdPrim& prim,
                 bool subset)
    {
        PXR_NS::UsdRelationship winner;
        const PXR_NS::UsdShadeMaterial bound = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(PXR_NS::UsdShadeTokens->full, &winner);
        const bool own = winner && (winner.GetPrim() == prim);
        if (subset && !own) {
            return;
        }
        if (bound && isHoldoutMaterial(bound.GetPrim())) {
            return;
        }
        if (prim.IsInstanceProxy()) {
            _plan->unbound.push_back(prim.GetPath());

            return;
        }
        HoldoutBinding binding;
        binding.prim = prim.GetPath();
        binding.purpose = PXR_NS::UsdShadeTokens->allPurpose;
        if (winner) {
            const PXR_NS::TfToken strength = PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(winner);
            const bool stronger = (strength == PXR_NS::UsdShadeTokens->strongerThanDescendants);
            const bool collection = PXR_NS::UsdShadeMaterialBindingAPI::CollectionBinding::IsCollectionBindingRel(winner);
            if (collection && (own || stronger)) {
                addToCollection(prim, winner, bound);

                return;
            }
            if (!own && stronger) {
                const PXR_NS::UsdPrim owner = winner.GetPrim();
                if (owner.IsInstanceProxy() || !isMatched(owner.GetPath())) {
                    _plan->unbound.push_back(prim.GetPath());

                    return;
                }
                if (!_reboundOwners.insert(winner.GetPath()).second) {
                    return;
                }
                binding.prim = owner.GetPath();
            }
            binding.purpose = bindingPurpose(winner);
            if (stronger) {
                binding.strength = strength;
            }
        }
        binding.material = variantFor(bound, prim);
        _plan->bindings.push_back(binding);
    }

    /**
     * At one prim the first collection binding in property order that includes a prim decides it, so
     * the new binding is ordered ahead of the owner's others, the holdout ones this node adds there
     * included. Each prim the original reached keeps resolving through the owner as before, now to
     * the variant.
     **/
    void addToCollection(const PXR_NS::UsdPrim& prim,
                         const PXR_NS::UsdRelationship& winner,
                         const PXR_NS::UsdShadeMaterial& bound)
    {
        const std::pair<std::map<PXR_NS::SdfPath, std::size_t>::iterator, bool> added = _collections.emplace(winner.GetPath(), _plan->collections.size());
        if (added.second) {
            const PXR_NS::UsdPrim owner = winner.GetPrim();
            std::map<PXR_NS::SdfPath, std::vector<PXR_NS::TfToken>>::iterator order = _ownerOrders.find(owner.GetPath());
            if (order == _ownerOrders.end()) {
                order = _ownerOrders.emplace(owner.GetPath(), SceneNodeAuthoring::getCollectionBindingNames(owner)).first;
            }
            HoldoutCollection holdout;
            holdout.owner = owner.GetPath();
            holdout.purpose = bindingPurpose(winner);
            holdout.strength = PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(winner);
            holdout.material = variantFor(bound, prim);
            PXR_NS::TfToken relName;
            for (int i = 0;; ++i) {
                holdout.name = i ? (_collectionName + std::to_string(i)) : _collectionName;
                const PXR_NS::TfToken name(holdout.name);
                relName = PXR_NS::UsdShadeMaterialBindingAPI(owner).GetCollectionBindingRel(name, holdout.purpose).GetName();
                const bool taken = owner.HasAPI<PXR_NS::UsdCollectionAPI>(name)
                    || (std::find(order->second.begin(), order->second.end(), relName) != order->second.end())
                    || !_names.insert(holdout.owner.AppendProperty(name)).second;
                if (!taken) {
                    break;
                }
            }
            holdout.existingBindings = order->second;
            order->second.insert(order->second.begin(), relName);
            _plan->collections.push_back(holdout);
        }
        _plan->collections[added.first->second].includes.push_back(prim.GetPath());
    }

    /**
     * A prim bound to no material gets the default variant that reads the same primvars as the
     * surface NoMaterialFallback would give it, so that its shadows, reflections and bounces keep
     * the look it had before the holdout.
     **/
    PXR_NS::SdfPath variantFor(const PXR_NS::UsdShadeMaterial& bound,
                               const PXR_NS::UsdPrim& prim)
    {
        HoldoutVariant variant;
        variant.original = bound ? bound.GetPath() : PXR_NS::SdfPath();
        if (!bound) {
            const PXR_NS::UsdPrim gprim = prim.IsA<PXR_NS::UsdGeomSubset>() ? prim.GetParent() : prim;
            variant.readsColor = hasPrimvarValue(gprim, PXR_NS::UsdGeomTokens->primvarsDisplayColor);
            variant.readsOpacity = hasPrimvarValue(gprim, PXR_NS::UsdGeomTokens->primvarsDisplayOpacity);
        }
        const VariantKey key(variant.original, (variant.readsColor ? 1 : 0) + (variant.readsOpacity ? 2 : 0));
        const std::map<VariantKey, PXR_NS::SdfPath>::const_iterator found = _variants.find(key);
        if (found != _variants.end()) {
            return found->second;
        }
        const PXR_NS::SdfPath& original = variant.original;
        // A material inside an instance is an instance proxy whose siblings come from the prototype,
        // so a variant defined next to it would not compose.
        const bool sibling = bound && !bound.GetPrim().IsInstanceProxy();
        const PXR_NS::SdfPath parent = sibling ? original.GetParentPath() : _plan->scope;
        const std::string base = bound ? (original.GetName() + kUSDRenderGeometrySettingsHoldoutSuffix) : defaultHoldoutName(variant);
        PXR_NS::SdfPath path;
        for (int i = 0;; ++i) {
            path = parent.AppendChild(PXR_NS::TfToken(i ? (base + std::to_string(i)) : base));
            if (_taken.count(path)) {
                continue;
            }
            const PXR_NS::UsdPrim existing = _stage->GetPrimAtPath(path);
            if (!existing) {
                break;
            }
            if (isHoldoutVariantOf(existing, variant)) {
                _variants[key] = path;

                return path;
            }
        }
        _taken.insert(path);
        if ((parent == _plan->scope) && !_stage->GetPrimAtPath(parent)) {
            _plan->defineScope = true;
        }
        _variants[key] = path;
        variant.path = path;
        _plan->variants.push_back(variant);

        return path;
    }

    PXR_NS::UsdStageRefPtr _stage;
    std::vector<PXR_NS::SdfPath> _matches;
    std::string _collectionName;
    HoldoutPlan* _plan;
    std::set<PXR_NS::SdfPath> _visited;
    std::set<PXR_NS::SdfPath> _taken;
    std::set<PXR_NS::SdfPath> _reboundOwners;
    // The original material, and for the default one which primvars it reads.
    typedef std::pair<PXR_NS::SdfPath, int> VariantKey;
    std::map<VariantKey, PXR_NS::SdfPath> _variants;
    // Keyed by the winning binding relationship's path.
    std::map<PXR_NS::SdfPath, std::size_t> _collections;
    // Each owner's collection bindings in the order the authored ones leave them, strongest first.
    std::map<PXR_NS::SdfPath, std::vector<PXR_NS::TfToken>> _ownerOrders;
    std::set<PXR_NS::SdfPath> _names;
};

PXR_NS::UsdShadeShader
defineShader(const PXR_NS::UsdStageRefPtr& stage,
             const PXR_NS::SdfPath& material,
             const char* name,
             const char* id)
{
    PXR_NS::UsdShadeShader shader = PXR_NS::UsdShadeShader::Define(stage, material.AppendChild(PXR_NS::TfToken(name)));
    if (shader && !shader.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken(id)))) {
        return PXR_NS::UsdShadeShader();
    }

    return shader;
}

bool
connectOpacity(const PXR_NS::UsdStageRefPtr& stage,
               const PXR_NS::SdfPath& material,
               PXR_NS::UsdShadeShader surface)
{
    PXR_NS::UsdShadeShader opacity = defineShader(stage, material, kDisplayOpacityReader, "UsdPrimvarReader_float");
    if (!opacity || !opacity.CreateInput(PXR_NS::TfToken("varname"), PXR_NS::SdfValueTypeNames->String).Set(std::string("displayOpacity"))
        || !opacity.CreateInput(PXR_NS::TfToken("fallback"), PXR_NS::SdfValueTypeNames->Float).Set(1.f)) {
        return false;
    }
    const PXR_NS::UsdShadeOutput opacityOut = opacity.CreateOutput(PXR_NS::TfToken("result"), PXR_NS::SdfValueTypeNames->Float);

    return opacityOut && surface.CreateInput(PXR_NS::TfToken("opacity"), PXR_NS::SdfValueTypeNames->Float).ConnectToSource(opacityOut);
}

/**
 * The surface NoMaterialFallback gives a prim bound to no material in every renderer, so that a
 * holdout keeps the prim's look in shadows, reflections and bounces: a UsdPreviewSurface at its
 * defaults whose diffuseColor reads displayColor, or is a constant grey where the prims have none,
 * and whose opacity reads displayOpacity only where they have it.
 **/
bool
authorDefaultSurface(const PXR_NS::UsdStageRefPtr& stage,
                     const PXR_NS::UsdShadeMaterial& material,
                     const HoldoutVariant& variant)
{
    const PXR_NS::SdfPath path = material.GetPath();
    PXR_NS::UsdShadeShader surface = defineShader(stage, path, "surface", "UsdPreviewSurface");
    const PXR_NS::UsdShadeOutput surfaceOut = surface ? surface.CreateOutput(PXR_NS::TfToken("surface"), PXR_NS::SdfValueTypeNames->Token) : PXR_NS::UsdShadeOutput();
    if (!surfaceOut || !material.CreateSurfaceOutput().ConnectToSource(surfaceOut)) {
        return false;
    }
    const PXR_NS::UsdShadeInput diffuseColor = surface.CreateInput(PXR_NS::TfToken("diffuseColor"), PXR_NS::SdfValueTypeNames->Color3f);
    if (!variant.readsColor) {
        return diffuseColor.Set(PXR_NS::GfVec3f(NoMaterialFallback::kDiffuseGrey)) && (!variant.readsOpacity || connectOpacity(stage, path, surface));
    }
    PXR_NS::UsdShadeShader color = defineShader(stage, path, kDisplayColorReader, "UsdPrimvarReader_float3");
    if (!color || !color.CreateInput(PXR_NS::TfToken("varname"), PXR_NS::SdfValueTypeNames->String).Set(std::string("displayColor"))
        || !color.CreateInput(PXR_NS::TfToken("fallback"), PXR_NS::SdfValueTypeNames->Float3).Set(PXR_NS::GfVec3f(NoMaterialFallback::kDiffuseGrey))) {
        return false;
    }
    const PXR_NS::UsdShadeOutput colorOut = color.CreateOutput(PXR_NS::TfToken("result"), PXR_NS::SdfValueTypeNames->Float3);

    return colorOut && diffuseColor.ConnectToSource(colorOut) && (!variant.readsOpacity || connectOpacity(stage, path, surface));
} // authorDefaultSurface

bool
authorHoldout(const PXR_NS::UsdStageRefPtr& stage,
              const HoldoutPlan& plan,
              std::string* error)
{
    if (plan.defineScope && !PXR_NS::UsdGeomScope::Define(stage, plan.scope)) {
        *error = EffectInstance::tr("USD could not define %1.").arg(QString::fromStdString(plan.scope.GetString())).toStdString();

        return false;
    }
    for (const HoldoutVariant& variant : plan.variants) {
        const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterial::Define(stage, variant.path);
        bool authored = bool(material);
        if (authored && variant.original.IsEmpty()) {
            authored = authorDefaultSurface(stage, material, variant);
        } else if (authored) {
            // A specialize is the weakest arc, so the config authored here wins over the original's.
            authored = material.GetPrim().GetSpecializes().AddSpecialize(variant.original);
        }
        const PXR_NS::UsdAttribute config = authored ? material.GetPrim().CreateAttribute(PXR_NS::TfToken(kUSDRenderGeometrySettingsHoldoutConfig), PXR_NS::SdfValueTypeNames->Bool) : PXR_NS::UsdAttribute();
        if (!config || !config.Set(true)) {
            *error = EffectInstance::tr("USD could not define the holdout material %1.").arg(QString::fromStdString(variant.path.GetString())).toStdString();

            return false;
        }
    }
    for (const HoldoutBinding& binding : plan.bindings) {
        const PXR_NS::UsdPrim prim = stage->OverridePrim(binding.prim);
        if (!SceneNodeAuthoring::authorMaterialBinding(prim, binding.material.GetString(), error, binding.purpose, binding.strength)) {
            if (error->empty()) {
                *error = EffectInstance::tr("USD could not bind %1 to %2.")
                             .arg(QString::fromStdString(binding.prim.GetString()))
                             .arg(QString::fromStdString(binding.material.GetString()))
                             .toStdString();
            }

            return false;
        }
    }
    for (const HoldoutCollection& holdout : plan.collections) {
        SceneNodeAuthoring::SceneCollectionBinding binding;
        binding.includes = holdout.includes;
        binding.materialPath = holdout.material.GetString();
        binding.bindingName = holdout.name;
        binding.purpose = holdout.purpose;
        binding.strength = holdout.strength;
        binding.existingBindings = holdout.existingBindings;
        if (!SceneNodeAuthoring::authorCollectionBinding(stage->OverridePrim(holdout.owner), binding, error)) {
            return false;
        }
    }

    return true;
} // authorHoldout
} // anonymous namespace

USDRenderGeometrySettings::USDRenderGeometrySettings(NodePtr node)
    : NativeEffectBase(node)
{
}

USDRenderGeometrySettings::~USDRenderGeometrySettings()
{
}

const NodeSpec*
USDRenderGeometrySettings::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDRenderGeometrySettings::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _primPattern.create(this, page, kUSDRenderGeometrySettingsParamPrimPattern, tr("Prim Pattern"),
                        tr("The prims the settings apply to. They are written as constant primvars, which the "
                           "descendants of a matched prim inherit unless they set their own. Prims that are not "
                           "imageable, such as materials and shaders, are left out."));

    for (const GeometryGroup& groupSpec : geometryGroups()) {
        KnobGroupPtr group = createKnob<KnobGroup>(QString::fromUtf8(groupSpec.label));
        group->setName(groupSpec.name);
        group->setHintToolTip(QString::fromUtf8(groupSpec.hint));
        group->setDefaultValue(true);
        page->addKnob(group);

        for (const GeometrySetting& setting : groupSpec.settings) {
            KnobIPtr value = createValueKnob(this, setting);
            if (!value) {
                continue;
            }
            KnobBoolPtr authored = _authored.add(this, page, value);
            // add() puts the pair on the page; the group takes them over in the same order.
            group->addKnob(authored);
            group->addKnob(value);
            Entry entry;
            entry.setting = &setting;
            entry.value = value;
            _entries.push_back(entry);
        }
    }
}

bool
USDRenderGeometrySettings::knobChanged(KnobI* k,
                                       ValueChangedReasonEnum reason,
                                       ViewSpec /*view*/,
                                       double /*time*/,
                                       bool /*originatedFromMainThread*/)
{
    return _authored.onKnobChanged(k, reason);
}

StatusEnum
USDRenderGeometrySettings::renderScene(const SceneRenderActionArgs& args,
                                       ScenePayload* outputScene,
                                       std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);

    // Taken before any knob is read, so that values read across an edit are not memoized under
    // the edited key.
    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return eStatusFailed;
    }

    const std::string pattern = _primPattern.getExpression();
    std::vector<Authored> authored;
    bool holdout = false;
    bool animated = false;
    for (const Entry& entry : _entries) {
        const KnobIPtr value = entry.value.lock();
        const KnobBoolPtr companion = value ? _authored.getCompanion(value.get()) : KnobBoolPtr();
        if (!companion || !companion->getValue()) {
            continue;
        }
        Authored setting;
        setting.setting = entry.setting;
        setting.knob = value;
        setting.animated = SceneNodeAuthoring::isAnimated(value);
        animated = animated || setting.animated;
        authored.push_back(setting);
        if (entry.setting->scriptName == kUSDRenderGeometrySettingsParamHoldout) {
            const KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(value);
            holdout = knob && knob->getValue();
        }
    }

    if (!PrimSelector::validate(pattern, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (upstream.isEmpty() || PrimSelector::isBlank(pattern) || authored.empty()) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }

    SceneNodeAuthoring::PatternMatches found;
    HoldoutPlan holdoutPlan;
    {
        SceneQueryPool::Lease lease;
        if (!SceneNodeAuthoring::matchPattern(&_matches, upstream, pattern, args.context, kImageableFilterKey, isImageable, &lease, &found, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (holdout && !found.paths.empty()) {
            if (!lease.isValid()) {
                lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
            }
            const PXR_NS::UsdStageRefPtr stage = lease.getStage();
            if (!stage) {
                if (errorMessage->empty()) {
                    *errorMessage = tr("USD could not compose the input scene.").toStdString();
                }
                setPersistentMessage(eMessageTypeError, *errorMessage);

                return eStatusFailed;
            }
            HoldoutPlanner planner(stage, found.paths, USDAssignMaterial::getBindingName(getFullyQualifiedName()) + "_holdout", &holdoutPlan);
            planner.plan();
        }
    }
    if (found.paths.empty()) {
        *outputScene = upstream;
        setPersistentMessage(eMessageTypeWarning,
                             SceneNodeAuthoring::describeNoMatch(pattern, found, tr("no imageable prim matched, so the scene is passed through unchanged").toStdString()));

        return eStatusOK;
    }

    const std::vector<PXR_NS::SdfPath> prims = found.paths;
    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(prims.size());
    for (const PXR_NS::SdfPath& path : prims) {
        facts.appendString(path.GetString());
    }
    facts.appendString(holdoutPlan.scope.GetString());
    facts.appendBool(holdoutPlan.defineScope);
    facts.appendU64(holdoutPlan.variants.size());
    for (const HoldoutVariant& variant : holdoutPlan.variants) {
        facts.appendString(variant.path.GetString());
        facts.appendString(variant.original.GetString());
    }
    facts.appendU64(holdoutPlan.bindings.size());
    for (const HoldoutBinding& binding : holdoutPlan.bindings) {
        facts.appendString(binding.prim.GetString());
        facts.appendString(binding.material.GetString());
        facts.appendString(binding.purpose.GetString());
        facts.appendString(binding.strength.GetString());
    }
    facts.appendU64(holdoutPlan.collections.size());
    for (const HoldoutCollection& holdout : holdoutPlan.collections) {
        facts.appendString(holdout.owner.GetString());
        facts.appendString(holdout.name);
        facts.appendString(holdout.material.GetString());
        facts.appendString(holdout.purpose.GetString());
        facts.appendString(holdout.strength.GetString());
        facts.appendU64(holdout.includes.size());
        for (const PXR_NS::SdfPath& path : holdout.includes) {
            facts.appendString(path.GetString());
        }
        facts.appendU64(holdout.existingBindings.size());
        for (const PXR_NS::TfToken& name : holdout.existingBindings) {
            facts.appendString(name.GetString());
        }
    }
    SceneLayerMemo::AuthorFunc author = [prims, authored, holdoutPlan](const SceneLayerEdit& edit,
                                                                       std::string* error) {
        PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!stage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        for (const PXR_NS::SdfPath& path : prims) {
            const PXR_NS::UsdPrim prim = stage->OverridePrim(path);
            const PXR_NS::UsdGeomPrimvarsAPI primvars(prim);
            for (const Authored& setting : authored) {
                for (const GeometryPrimvar& primvar : setting.setting->primvars) {
                    const PXR_NS::UsdAttribute attribute = prim
                        ? primvars.CreatePrimvar(PXR_NS::TfToken(primvar.name), primvarType(primvar.value), PXR_NS::UsdGeomTokens->constant).GetAttr()
                        : PXR_NS::UsdAttribute();
                    const KnobIPtr knob = setting.knob;
                    const GeometryPrimvarValue kind = primvar.value;
                    const auto valueAt = [knob, kind](double frame) {
                        return primvarValue(kind, knob, frame);
                    };
                    if (!SceneNodeAuthoring::authorValue(attribute, edit, setting.animated, valueAt)) {
                        *error = tr("USD could not author primvars:%1 on %2.")
                                     .arg(QString::fromStdString(primvar.name))
                                     .arg(QString::fromStdString(path.GetString()))
                                     .toStdString();

                        return false;
                    }
                }
            }
        }

        return authorHoldout(stage, holdoutPlan, error);
    };

    // Of the input, the layer reads only the metadata, the matched prims and the holdout bindings.
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = animated;
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (holdoutPlan.unbound.empty()) {
        clearPersistentMessage(false);
    } else {
        QStringList paths;
        for (const PXR_NS::SdfPath& path : holdoutPlan.unbound) {
            paths += QString::fromStdString(path.GetString());
        }
        setPersistentMessage(eMessageTypeWarning,
                             tr("MoonRay holds out none of %1: each is inside a native instance, or its material is decided "
                                "by a direct binding stronger than descendants on an ancestor the pattern does not match, "
                                "so the node cannot rebind it.")
                                 .arg(paths.join(QString::fromUtf8(", ")))
                                 .toStdString());
    }

    return eStatusOK;
} // USDRenderGeometrySettings::renderScene

NATRON_NAMESPACE_EXIT
