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

#include "SceneLightKnobs.h"

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/USDLight.h"

NATRON_NAMESPACE_ENTER

KnobDoublePtr
SceneLightKnobs::makeScalarKnob(KnobHolder* holder,
                                const QString& label,
                                const char* name,
                                const QString& toolTip,
                                double defaultValue)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(toolTip);
    knob->setDefaultValue(defaultValue);

    return knob;
}

KnobBoolPtr
SceneLightKnobs::makeBoolKnob(KnobHolder* holder,
                              const QString& label,
                              const char* name,
                              const QString& toolTip,
                              bool defaultValue)
{
    KnobBoolPtr knob = AppManager::createKnob<KnobBool>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(toolTip);
    knob->setDefaultValue(defaultValue);

    return knob;
}

KnobColorPtr
SceneLightKnobs::makeColorKnob(KnobHolder* holder,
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

    return knob;
}

KnobGroupPtr
SceneLightKnobs::makeGroup(KnobHolder* holder,
                           const KnobPagePtr& page,
                           const QString& label,
                           const char* name,
                           bool opened)
{
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(holder, label);

    group->setName(name);
    group->setDefaultValue(opened);
    page->addKnob(group);

    return group;
}

void
SceneLightKnobs::createInputs(KnobHolder* holder,
                              const KnobPagePtr& page)
{
    KnobColorPtr colorKnob = makeColorKnob(holder, EffectInstance::tr("Color"), kUSDLightParamColor,
                                           EffectInstance::tr("The light's colour (inputs:color), in the project working space, written unchanged."), 1.);
    page->addKnob(colorKnob);
    color = colorKnob;

    KnobDoublePtr intensityKnob = makeScalarKnob(holder, EffectInstance::tr("Intensity"), kUSDLightParamIntensity,
                                                 EffectInstance::tr("Scales the light's brightness linearly (inputs:intensity)."), 1.);
    page->addKnob(intensityKnob);
    intensity = intensityKnob;
    KnobDoublePtr exposureKnob = makeScalarKnob(holder, EffectInstance::tr("Exposure"), kUSDLightParamExposure,
                                                EffectInstance::tr("Scales the light's brightness by 2 to the power of the exposure (inputs:exposure)."), 0.);
    page->addKnob(exposureKnob);
    exposure = exposureKnob;

    const QString normalizeToolTip = (kind == eKindLight)
        ? EffectInstance::tr("Divides the light's power by its area (for a distant light, its angular size), so resizing it keeps its "
                             "brightness and Intensity alone sets it (inputs:normalize). Off, the power grows with the area: a "
                             "distant light of the default 0.53 degrees then gives about 7e-5 of its Intensity.")
        : EffectInstance::tr("Divides the light's power by a mesh's surface area, so scaling or reshaping the mesh keeps its "
                             "brightness and Intensity alone sets it (inputs:normalize). Off, a larger mesh emits more light. "
                             "Renderers ignore it on volumes.");
    KnobBoolPtr normalizeKnob = makeBoolKnob(holder, EffectInstance::tr("Normalize"), kUSDLightParamNormalize, normalizeToolTip, true);
    page->addKnob(normalizeKnob);
    normalize = normalizeKnob;

    KnobStringPtr lightGroupKnob = AppManager::createKnob<KnobString>(holder, EffectInstance::tr("Light Group"));
    lightGroupKnob->setName(kUSDLightParamLightGroup);
    const QString lightGroupToolTip = EffectInstance::tr("The light group the light belongs to. Renderers that split lighting by group render this "
                                                         "light's contribution into the group's own AOV, which USDRenderSettings lists for every group "
                                                         "on its input stage. Line breaks are dropped. Empty, the light is in no group and nothing is authored.");
    lightGroupKnob->setHintToolTip((kind == eKindLight)
                                       ? lightGroupToolTip
                                       : lightGroupToolTip + QLatin1Char(' ')
                                           + EffectInstance::tr("Each mesh or volume also gets the group as its primvars:cycles:lightgroup "
                                                                "primvar, from which Cycles groups the light of emissive geometry."));
    lightGroupKnob->setAnimationEnabled(false);
    page->addKnob(lightGroupKnob);
    lightGroup = lightGroupKnob;
} // SceneLightKnobs::createInputs

KnobGroupPtr
SceneLightKnobs::createColorTemperature(KnobHolder* holder,
                                        const KnobPagePtr& page)
{
    KnobGroupPtr group = makeGroup(holder, page, EffectInstance::tr("Color Temperature"), kUSDLightGroupColorTemperature, true);

    KnobBoolPtr enableKnob = makeBoolKnob(holder, EffectInstance::tr("Enable Color Temperature"), kUSDLightParamEnableColorTemperature,
                                          EffectInstance::tr("Multiplies the light's colour by the colour of a blackbody at Color Temperature "
                                                             "(inputs:enableColorTemperature)."),
                                          false);
    group->addKnob(enableKnob);
    enableColorTemperature = enableKnob;
    KnobDoublePtr temperatureKnob = makeScalarKnob(holder, EffectInstance::tr("Color Temperature"), kUSDLightParamColorTemperature,
                                                   EffectInstance::tr("The blackbody temperature, in kelvin, that tints the light (inputs:colorTemperature). "
                                                                      "Authored only while Enable Color Temperature is on."),
                                                   6500.);
    temperatureKnob->setDisplayMinimum(1000.);
    temperatureKnob->setDisplayMaximum(10000.);
    group->addKnob(temperatureKnob);
    colorTemperature = temperatureKnob;

    return group;
}

KnobGroupPtr
SceneLightKnobs::createContribution(KnobHolder* holder,
                                    const KnobPagePtr& page)
{
    KnobGroupPtr group = makeGroup(holder, page, EffectInstance::tr("Contribution"), kUSDLightGroupContribution, false);

    group->setHintToolTip((kind == eKindLight)
                              ? EffectInstance::tr("How much the light adds to diffuse and specular reflection, and whether the camera sees it.")
                              : EffectInstance::tr("How much the light adds to diffuse and specular reflection."));

    KnobDoublePtr diffuseKnob = makeScalarKnob(holder, EffectInstance::tr("Diffuse"), kUSDLightParamDiffuse,
                                               EffectInstance::tr("Multiplies the light's effect on diffuse reflection (inputs:diffuse)."), 1.);
    diffuseKnob->setDisplayMinimum(0.);
    diffuseKnob->setDisplayMaximum(2.);
    group->addKnob(diffuseKnob);
    diffuse = diffuseKnob;
    KnobDoublePtr specularKnob = makeScalarKnob(holder, EffectInstance::tr("Specular"), kUSDLightParamSpecular,
                                                EffectInstance::tr("Multiplies the light's effect on specular reflection (inputs:specular)."), 1.);
    specularKnob->setDisplayMinimum(0.);
    specularKnob->setDisplayMaximum(2.);
    group->addKnob(specularKnob);
    specular = specularKnob;

    return group;
}

void
SceneLightKnobs::createShapingAndShadow(KnobHolder* holder,
                                        const KnobPagePtr& page)
{
    const QString filtersToolTip = (kind == eKindLight)
        ? EffectInstance::tr("The light filters that modify this light (the light:filters relationship). "
                             "Plain paths are authored as given, for filters other nodes author; a "
                             "pattern is matched against this node's own light. A match that is not a "
                             "light filter is left out, with a warning. The filters connected to the "
                             "Filter inputs follow these, each listed once.")
        : EffectInstance::tr("The light filters that modify the light of each matched mesh or volume (the light:filters "
                             "relationship). Plain paths are authored as given, for filters other nodes author; a pattern "
                             "is matched against the input stage. A match that is not a light filter is left out, with a "
                             "warning.");
    page->addKnob(filters.createDetached(holder, kUSDLightParamFilters, EffectInstance::tr("Filters"), filtersToolTip));

    KnobGroupPtr shaping = makeGroup(holder, page, EffectInstance::tr("Shaping"), kUSDLightParamShapingGroup, true);
    shaping->setHintToolTip((kind == eKindLight)
                                ? EffectInstance::tr("Narrows the light into a spotlight or an IES profile (ShapingAPI). Area lights only.")
                                : EffectInstance::tr("Narrows the light each mesh or volume emits into a spotlight or an IES profile (ShapingAPI). "
                                                     "The cone and the profile point along the prim's own -Z axis, whatever way its "
                                                     "surface faces. Renderers may ignore shaping on geometry lights."));
    shapingGroup = shaping;

    KnobBoolPtr enableKnob = makeBoolKnob(holder, EffectInstance::tr("Enable Shaping"), kUSDLightParamEnableShaping,
                                          EffectInstance::tr("Applies ShapingAPI to the light and authors the shaping inputs below. Off, none of them is "
                                                             "authored."),
                                          false);
    enableKnob->setAnimationEnabled(false);
    (void)shaping->addKnob(enableKnob);
    enableShaping = enableKnob;
    KnobDoublePtr coneAngle = makeScalarKnob(holder, EffectInstance::tr("Shaping Cone Angle"), kUSDLightParamShapingConeAngle,
                                             EffectInstance::tr("The angle, in degrees, between the light's -Z axis and the edge of its cone of emission "
                                                                "(inputs:shaping:cone:angle). 90 or more leaves the light unconfined."),
                                             90.);
    coneAngle->setDisplayMinimum(0.);
    coneAngle->setDisplayMaximum(90.);
    (void)shaping->addKnob(coneAngle);
    shapingConeAngle = coneAngle;
    KnobDoublePtr coneSoftness = makeScalarKnob(holder, EffectInstance::tr("Shaping Cone Softness"), kUSDLightParamShapingConeSoftness,
                                                EffectInstance::tr("How far in from the cone's edge the light starts to fade, as a fraction of Shaping Cone Angle "
                                                                   "(inputs:shaping:cone:softness)."),
                                                0.);
    coneSoftness->setDisplayMinimum(0.);
    coneSoftness->setDisplayMaximum(1.);
    (void)shaping->addKnob(coneSoftness);
    shapingConeSoftness = coneSoftness;
    KnobDoublePtr focus = makeScalarKnob(holder, EffectInstance::tr("Shaping Focus"), kUSDLightParamShapingFocus,
                                         EffectInstance::tr("Concentrates the emission towards the light's -Z axis; higher is narrower "
                                                            "(inputs:shaping:focus)."),
                                         0.);
    focus->setDisplayMinimum(0.);
    focus->setDisplayMaximum(10.);
    (void)shaping->addKnob(focus);
    shapingFocus = focus;
    KnobColorPtr focusTint = makeColorKnob(holder, EffectInstance::tr("Shaping Focus Tint"), kUSDLightParamShapingFocusTint,
                                           EffectInstance::tr("The colour the light takes off its -Z axis as Shaping Focus narrows it (inputs:shaping:focusTint)."), 0.);
    (void)shaping->addKnob(focusTint);
    shapingFocusTint = focusTint;

    KnobFilePtr iesFile = AppManager::createKnob<KnobFile>(holder, EffectInstance::tr("Shaping IES File"));
    iesFile->setName(kUSDLightParamShapingIESFile);
    iesFile->setHintToolTip(EffectInstance::tr("An IES profile that shapes the light's emission (inputs:shaping:ies:file). Authored even when it does "
                                               "not resolve here, since it may resolve on the farm or through the pipeline's resolver; the node "
                                               "then warns."));
    iesFile->setAnimationEnabled(false);
    (void)shaping->addKnob(iesFile);
    shapingIESFile = iesFile;
    KnobDoublePtr iesAngleScale = makeScalarKnob(holder, EffectInstance::tr("Shaping IES Angle Scale"), kUSDLightParamShapingIESAngleScale,
                                                 EffectInstance::tr("Scales the latitude before the IES profile is sampled, shifting the samples toward its top (positive, scaling "
                                                                    "from theta 0) or bottom (negative, scaling from 180 degrees). A magnitude below 1 shrinks the angular "
                                                                    "range the profile covers and above 1 grows it; 0 leaves it unchanged (inputs:shaping:ies:angleScale)."),
                                                 0.);
    (void)shaping->addKnob(iesAngleScale);
    shapingIESAngleScale = iesAngleScale;
    KnobBoolPtr iesNormalize = makeBoolKnob(holder, EffectInstance::tr("Shaping IES Normalize"), kUSDLightParamShapingIESNormalize,
                                            EffectInstance::tr("Scales the IES profile by its total power, integrated over all solid angle, so the profile shapes the light "
                                                               "while preserving its overall energy output (inputs:shaping:ies:normalize)."),
                                            false);
    (void)shaping->addKnob(iesNormalize);
    shapingIESNormalize = iesNormalize;

    KnobGroupPtr shadow = makeGroup(holder, page, EffectInstance::tr("Shadow"), kUSDLightParamShadowGroup, true);
    shadow->setHintToolTip(EffectInstance::tr("The shadows the light casts (ShadowAPI). Only the inputs whose toggle is on are authored, and ShadowAPI "
                                              "is applied only once one is."));

    KnobBoolPtr shadowEnableKnob = makeBoolKnob(holder, EffectInstance::tr("Shadow Enable"), kUSDLightParamShadowEnable,
                                                EffectInstance::tr("Whether the light casts shadows (inputs:shadow:enable)."), true);
    (void)shadowKnobs.add(holder, shadow, shadowEnableKnob);
    shadowEnable = shadowEnableKnob;
    KnobColorPtr shadowColorKnob = makeColorKnob(holder, EffectInstance::tr("Shadow Color"), kUSDLightParamShadowColor,
                                                 EffectInstance::tr("The colour of the light's shadows, which the renderer blends in where the light is blocked "
                                                                    "(inputs:shadow:color)."),
                                                 0.);
    (void)shadowKnobs.add(holder, shadow, shadowColorKnob);
    shadowColor = shadowColorKnob;
    KnobDoublePtr shadowDistanceKnob = makeScalarKnob(holder, EffectInstance::tr("Shadow Distance"), kUSDLightParamShadowDistance,
                                                      EffectInstance::tr("How far from a lit point blockers still cast shadow, in scene units; -1 is no limit "
                                                                         "(inputs:shadow:distance)."),
                                                      -1.);
    (void)shadowKnobs.add(holder, shadow, shadowDistanceKnob);
    shadowDistance = shadowDistanceKnob;
    KnobDoublePtr shadowFalloffKnob = makeScalarKnob(holder, EffectInstance::tr("Shadow Falloff"), kUSDLightParamShadowFalloff,
                                                     EffectInstance::tr("Over how many scene units, ending at Shadow Distance, the shadow fades out; -1 is no "
                                                                        "falloff (inputs:shadow:falloff)."),
                                                     -1.);
    (void)shadowKnobs.add(holder, shadow, shadowFalloffKnob);
    shadowFalloff = shadowFalloffKnob;
    KnobDoublePtr shadowFalloffGammaKnob = makeScalarKnob(holder, EffectInstance::tr("Shadow Falloff Gamma"), kUSDLightParamShadowFalloffGamma,
                                                          EffectInstance::tr("The gamma of the shadow's fade over Shadow Falloff (inputs:shadow:falloffGamma)."), 1.);
    (void)shadowKnobs.add(holder, shadow, shadowFalloffGammaKnob);
    shadowFalloffGamma = shadowFalloffGammaKnob;
} // SceneLightKnobs::createShapingAndShadow

bool
SceneLightKnobs::onKnobChanged(KnobI* k,
                               ValueChangedReasonEnum reason)
{
    if (shadowKnobs.onKnobChanged(k, reason)) {
        return true;
    }
    KnobBoolPtr enableKnob = enableColorTemperature.lock();
    if (enableKnob && (k == enableKnob.get())) {
        refreshVisibility();

        return true;
    }

    return false;
}

void
SceneLightKnobs::refreshVisibility() const
{
    KnobBoolPtr enableKnob = enableColorTemperature.lock();

    setSceneKnobSecret(colorTemperature.lock(),
                       !enableKnob || (!enableKnob->getValue() && !SceneNodeAuthoring::isAnimated(enableKnob)));
}

std::string
SceneLightKnobs::getIESPath() const
{
    return SceneNodeAuthoring::getAnchoredFilePath(shapingIESFile.lock());
}

NATRON_NAMESPACE_EXIT
