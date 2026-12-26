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

#include "SceneLightAuthoring.h"

#include <algorithm>

#include <QString>

#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/USDLight.h"

#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usd/usdLux/lightFilter.h>
#include <pxr/usd/usdLux/shadowAPI.h>
#include <pxr/usd/usdLux/shapingAPI.h>

NATRON_NAMESPACE_ENTER

namespace SceneLightAuthoring {
namespace {
    /**
     * @brief Writes group as the light group of the light prim, under the shared input and each
     * renderer's own; an empty group writes nothing.
     **/
    bool
    authorLightGroup(const PXR_NS::UsdPrim& prim,
                     const std::string& group)
    {
        if (group.empty()) {
            return true;
        }
        for (const char* name : { kUSDLightGroupAttribute, kUSDLightCyclesGroupAttribute, kUSDLightMoonRayGroupAttribute }) {
            if (!prim.CreateAttribute(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->String).Set(group)) {
                return false;
            }
        }

        return true;
    }
} // anonymous namespace

std::function<float(double)>
floatAt(const KnobDoublePtr& knob)
{
    return [knob](double frame) {
        return knobValueAsFloat(knob->getValueAtTime(frame, 0));
    };
}

std::function<bool(double)>
boolAt(const KnobBoolPtr& knob)
{
    return [knob](double frame) {
        return knob->getValueAtTime(frame, 0);
    };
}

std::function<PXR_NS::GfVec3f(double)>
colorAt(const KnobColorPtr& knob)
{
    return [knob](double frame) {
        return PXR_NS::GfVec3f(knobValueAsFloat(knob->getValueAtTime(frame, 0)), knobValueAsFloat(knob->getValueAtTime(frame, 1)), knobValueAsFloat(knob->getValueAtTime(frame, 2)));
    };
}

bool
resolveRelTargets(const PXR_NS::UsdStageRefPtr& stage,
                  const std::string& expression,
                  const std::function<bool(const PXR_NS::UsdPrim&)>& accepts,
                  std::vector<PXR_NS::SdfPath>* targets,
                  std::size_t* skippedCount,
                  std::string* firstSkipped,
                  bool* matchedOnStage,
                  std::string* errorMessage)
{
    *skippedCount = 0;
    std::vector<PXR_NS::SdfPath> candidates;
    if (!SceneNodeAuthoring::resolveRelationshipTargets(stage, expression, &candidates, matchedOnStage, errorMessage)) {
        return false;
    }

    for (const PXR_NS::SdfPath& candidate : candidates) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(candidate);
        if (prim && !accepts(prim)) {
            if (*skippedCount == 0) {
                *firstSkipped = candidate.GetString();
            }
            ++*skippedCount;
            continue;
        }
        targets->push_back(candidate);
    }

    return true;
}

std::string
getLightGroup(const SceneLightKnobs& knobs)
{
    KnobStringPtr lightGroup = knobs.lightGroup.lock();
    std::string group = lightGroup ? lightGroup->getValue() : std::string();

    // USDRenderSettings keeps its ticked groups one a line, so it could never offer a group holding a break.
    group.erase(std::remove_if(group.begin(), group.end(), [](char c) { return (c == '\n') || (c == '\r'); }), group.end());

    return group;
}

bool
resolveLightFilters(const SceneLightKnobs& knobs,
                    const PXR_NS::UsdStageRefPtr& stage,
                    bool inputsHoldFilters,
                    std::vector<PXR_NS::SdfPath>* filters,
                    std::string* warning,
                    std::string* errorMessage)
{
    warning->clear();

    std::size_t skippedCount = 0;
    std::string firstSkipped;
    bool matchedOnStage = false;
    if (!resolveRelTargets(stage, knobs.filters.getExpression(), [](const PXR_NS::UsdPrim& prim) { return prim.IsA<PXR_NS::UsdLuxLightFilter>(); }, filters, &skippedCount, &firstSkipped, &matchedOnStage, errorMessage)) {
        return false;
    }
    if (skippedCount > 0) {
        *warning = EffectInstance::tr("Filters matches %n prim(s) that are not light filters, starting with %1; the light leaves them out of its filters.", "", (int)skippedCount)
                       .arg(QString::fromStdString(firstSkipped))
                       .toStdString();
    } else if (filters->empty() && matchedOnStage) {
        if (knobs.kind == SceneLightKnobs::eKindGeometry) {
            *warning = EffectInstance::tr("Filters matches no light filter on the input stage, so the lights have no filters.").toStdString();
        } else {
            *warning = (inputsHoldFilters ? EffectInstance::tr("Filters matches no light filter on this node's stage, so it adds none to those of the Filter inputs.")
                                          : EffectInstance::tr("Filters matches no light filter on this node's stage, so the light has no filters."))
                           .toStdString();
        }
    }

    return true;
}

bool
authorLightInputs(const SceneLightKnobs& knobs,
                  const PXR_NS::UsdPrim& prim,
                  const SceneLayerEdit& edit,
                  const PXR_NS::UsdStageRefPtr& filterStage,
                  const std::vector<std::string>& extraFilters,
                  bool shapeable,
                  std::string* warning,
                  std::string* errorMessage)
{
    std::vector<PXR_NS::SdfPath> filters;
    std::string filterError;
    if (!resolveLightFilters(knobs, filterStage, !extraFilters.empty(), &filters, warning, &filterError)) {
        *errorMessage = EffectInstance::tr("Filters: %1").arg(QString::fromStdString(filterError)).toStdString();

        return false;
    }
    for (const std::string& extraFilter : extraFilters) {
        const PXR_NS::SdfPath filter(extraFilter);
        if (std::find(filters.begin(), filters.end(), filter) == filters.end()) {
            filters.push_back(filter);
        }
    }

    return authorLightInputs(knobs, prim, edit, filters, shapeable, errorMessage);
}

bool
authorLightInputs(const SceneLightKnobs& knobs,
                  const PXR_NS::UsdPrim& prim,
                  const SceneLayerEdit& edit,
                  const std::vector<PXR_NS::SdfPath>& filters,
                  bool shapeable,
                  std::string* errorMessage)
{
    KnobColorPtr color = knobs.color.lock();
    KnobDoublePtr intensity = knobs.intensity.lock();
    KnobDoublePtr exposure = knobs.exposure.lock();
    KnobBoolPtr normalize = knobs.normalize.lock();
    KnobStringPtr lightGroup = knobs.lightGroup.lock();
    KnobDoublePtr diffuse = knobs.diffuse.lock();
    KnobDoublePtr specular = knobs.specular.lock();
    KnobBoolPtr enableColorTemperature = knobs.enableColorTemperature.lock();
    KnobDoublePtr colorTemperature = knobs.colorTemperature.lock();
    KnobBoolPtr enableShaping = knobs.enableShaping.lock();
    KnobDoublePtr coneAngle = knobs.shapingConeAngle.lock();
    KnobDoublePtr coneSoftness = knobs.shapingConeSoftness.lock();
    KnobDoublePtr focus = knobs.shapingFocus.lock();
    KnobColorPtr focusTint = knobs.shapingFocusTint.lock();
    KnobDoublePtr iesAngleScale = knobs.shapingIESAngleScale.lock();
    KnobBoolPtr iesNormalize = knobs.shapingIESNormalize.lock();
    KnobBoolPtr shadowEnable = knobs.shadowEnable.lock();
    KnobColorPtr shadowColor = knobs.shadowColor.lock();
    KnobDoublePtr shadowDistance = knobs.shadowDistance.lock();
    KnobDoublePtr shadowFalloff = knobs.shadowFalloff.lock();
    KnobDoublePtr shadowFalloffGamma = knobs.shadowFalloffGamma.lock();
    if (!color || !intensity || !exposure || !normalize || !lightGroup || !diffuse || !specular || !enableColorTemperature || !colorTemperature || !enableShaping || !coneAngle || !coneSoftness || !focus || !focusTint || !iesAngleScale || !iesNormalize || !shadowEnable || !shadowColor || !shadowDistance || !shadowFalloff || !shadowFalloffGamma) {
        *errorMessage = EffectInstance::tr("The node is being destroyed").toStdString();

        return false;
    }

    using SceneNodeAuthoring::authorValue;
    using SceneNodeAuthoring::isAnimated;
    bool authored = authorLightGroup(prim, getLightGroup(knobs));

    const PXR_NS::UsdLuxLightAPI light(prim);
    authored = authored
        && authorValue(light.CreateColorAttr(), edit, isAnimated(color), colorAt(color))
        && authorValue(light.CreateIntensityAttr(), edit, isAnimated(intensity), floatAt(intensity))
        && authorValue(light.CreateExposureAttr(), edit, isAnimated(exposure), floatAt(exposure))
        && authorValue(light.CreateNormalizeAttr(), edit, isAnimated(normalize), boolAt(normalize))
        && authorValue(light.CreateDiffuseAttr(), edit, isAnimated(diffuse), floatAt(diffuse))
        && authorValue(light.CreateSpecularAttr(), edit, isAnimated(specular), floatAt(specular))
        && authorValue(light.CreateEnableColorTemperatureAttr(), edit, isAnimated(enableColorTemperature), boolAt(enableColorTemperature));
    // An animated toggle may turn on at some frame, so the temperature must be there for it.
    if (authored && (enableColorTemperature->getValue() || isAnimated(enableColorTemperature))) {
        authored = authorValue(light.CreateColorTemperatureAttr(), edit, isAnimated(colorTemperature), floatAt(colorTemperature));
    }

    authored = authored && (filters.empty() || light.CreateFiltersRel().SetTargets(filters));

    if (authored && shapeable && enableShaping->getValue()) {
        const PXR_NS::UsdLuxShapingAPI shaping = PXR_NS::UsdLuxShapingAPI::Apply(prim);
        const std::string iesPath = knobs.getIESPath();
        authored = shaping
            && authorValue(shaping.CreateShapingConeAngleAttr(), edit, isAnimated(coneAngle), floatAt(coneAngle))
            && authorValue(shaping.CreateShapingConeSoftnessAttr(), edit, isAnimated(coneSoftness), floatAt(coneSoftness))
            && authorValue(shaping.CreateShapingFocusAttr(), edit, isAnimated(focus), floatAt(focus))
            && authorValue(shaping.CreateShapingFocusTintAttr(), edit, isAnimated(focusTint), colorAt(focusTint))
            && authorValue(shaping.CreateShapingIesAngleScaleAttr(), edit, isAnimated(iesAngleScale), floatAt(iesAngleScale))
            && authorValue(shaping.CreateShapingIesNormalizeAttr(), edit, isAnimated(iesNormalize), boolAt(iesNormalize))
            && (iesPath.empty() || shaping.CreateShapingIesFileAttr().Set(PXR_NS::SdfAssetPath(iesPath)));
    }

    std::vector<KnobIPtr> shadowInputs;
    knobs.shadowKnobs.forEachAuthored([&shadowInputs](const KnobIPtr& knob) { shadowInputs.push_back(knob); });
    if (authored && !shadowInputs.empty()) {
        const PXR_NS::UsdLuxShadowAPI shadowAPI = PXR_NS::UsdLuxShadowAPI::Apply(prim);
        authored = bool(shadowAPI);
        for (const KnobIPtr& knob : shadowInputs) {
            if (!authored) {
                break;
            }
            if (knob == shadowEnable) {
                authored = authorValue(shadowAPI.CreateShadowEnableAttr(), edit, isAnimated(shadowEnable), boolAt(shadowEnable));
            } else if (knob == shadowColor) {
                authored = authorValue(shadowAPI.CreateShadowColorAttr(), edit, isAnimated(shadowColor), colorAt(shadowColor));
            } else if (knob == shadowDistance) {
                authored = authorValue(shadowAPI.CreateShadowDistanceAttr(), edit, isAnimated(shadowDistance), floatAt(shadowDistance));
            } else if (knob == shadowFalloff) {
                authored = authorValue(shadowAPI.CreateShadowFalloffAttr(), edit, isAnimated(shadowFalloff), floatAt(shadowFalloff));
            } else if (knob == shadowFalloffGamma) {
                authored = authorValue(shadowAPI.CreateShadowFalloffGammaAttr(), edit, isAnimated(shadowFalloffGamma), floatAt(shadowFalloffGamma));
            }
        }
    }

    if (!authored) {
        *errorMessage = EffectInstance::tr("USD could not author the light at %1.").arg(QString::fromStdString(prim.GetPath().GetString())).toStdString();

        return false;
    }

    return true;
} // authorLightInputs

std::string
describeUnresolvedIES(const SceneLightKnobs& knobs,
                      bool shapeable)
{
    KnobBoolPtr enableShaping = knobs.enableShaping.lock();
    const std::string iesPath = (shapeable && enableShaping && enableShaping->getValue()) ? knobs.getIESPath() : std::string();

    if (iesPath.empty() || !PXR_NS::ArGetResolver().Resolve(iesPath).IsEmpty()) {
        return std::string();
    }

    return EffectInstance::tr("The IES profile %1 does not resolve; it is authored anyway, and the light renders unshaped by it wherever it "
                              "does not resolve.")
        .arg(QString::fromStdString(iesPath))
        .toStdString();
}
} // namespace SceneLightAuthoring

NATRON_NAMESPACE_EXIT
