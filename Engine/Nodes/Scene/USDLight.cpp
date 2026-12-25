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

#include "USDLight.h"

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include <QStringList>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/Scene/RenderSettingsPrim.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/USDLightFilter.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/usd/usdLux/cylinderLight.h>
#include <pxr/usd/usdLux/diskLight.h>
#include <pxr/usd/usdLux/domeLight_1.h>
#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usd/usdLux/lightFilter.h>
#include <pxr/usd/usdLux/portalLight.h>
#include <pxr/usd/usdLux/shadowAPI.h>
#include <pxr/usd/usdLux/shapingAPI.h>

NATRON_NAMESPACE_ENTER

namespace {
KnobDoublePtr
makeScalarKnob(USDLight* holder,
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
makeBoolKnob(USDLight* holder,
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
makeColorKnob(USDLight* holder,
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

/**
 * @brief SceneNodeAuthoring::resolveRelationshipTargets() with each path that is on stage but fails
 * accepts skipped. *skippedCount and *firstSkipped report what was left out.
 **/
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

/**
 * @brief The portal lights expression names, for the dome light on stage; *skipped names the first
 * prim that is no PortalLight and how many were left out.
 **/
bool
resolvePortals(const PXR_NS::UsdStageRefPtr& stage,
               const std::string& expression,
               std::vector<PXR_NS::SdfPath>* targets,
               std::string* skipped,
               std::string* errorMessage)
{
    std::size_t skippedCount = 0;
    std::string firstSkipped;
    bool matchedOnStage = false;
    if (!resolveRelTargets(stage, expression, [](const PXR_NS::UsdPrim& prim) { return prim.IsA<PXR_NS::UsdLuxPortalLight>(); }, targets, &skippedCount, &firstSkipped, &matchedOnStage, errorMessage)) {
        return false;
    }
    if (skippedCount > 0) {
        *skipped = EffectInstance::tr("Portals matches %n prim(s) that are not portal lights, starting with %1; the dome leaves them out of its portals.", "", (int)skippedCount)
                       .arg(QString::fromStdString(firstSkipped))
                       .toStdString();
    }

    return true;
}

/**
 * @brief The light filters expression names; *skipped names the first prim that is no
 * LightFilter and how many were left out. inputsHoldFilters: whether the Filter inputs give the
 * light filters of their own, so that matching none here does not leave it without any.
 **/
bool
resolveFilters(const PXR_NS::UsdStageRefPtr& stage,
               const std::string& expression,
               bool inputsHoldFilters,
               std::vector<PXR_NS::SdfPath>* targets,
               std::string* skipped,
               std::string* errorMessage)
{
    std::size_t skippedCount = 0;
    std::string firstSkipped;
    bool matchedOnStage = false;
    if (!resolveRelTargets(stage, expression, [](const PXR_NS::UsdPrim& prim) { return prim.IsA<PXR_NS::UsdLuxLightFilter>(); }, targets, &skippedCount, &firstSkipped, &matchedOnStage, errorMessage)) {
        return false;
    }
    if (skippedCount > 0) {
        *skipped = EffectInstance::tr("Filters matches %n prim(s) that are not light filters, starting with %1; the light leaves them out of its filters.", "", (int)skippedCount)
                       .arg(QString::fromStdString(firstSkipped))
                       .toStdString();
    } else if (targets->empty() && matchedOnStage) {
        *skipped = (inputsHoldFilters ? EffectInstance::tr("Filters matches no light filter on this node's stage, so it adds none to those of the Filter inputs.")
                                      : EffectInstance::tr("Filters matches no light filter on this node's stage, so the light has no filters."))
                       .toStdString();
    }

    return true;
}
/**
 * @brief Writes group, without its line breaks, as the light group of the light prim, under the
 * shared input and each renderer's own; an empty group writes nothing.
 **/
bool
authorLightGroup(const PXR_NS::UsdPrim& prim,
                 std::string group)
{
    // USDRenderSettings keeps its ticked groups one a line, so it could never offer a group holding a break.
    group.erase(std::remove_if(group.begin(), group.end(), [](char c) { return (c == '\n') || (c == '\r'); }), group.end());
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

USDLight::USDLight(NodePtr node)
    : NativeEffectBase(node)
{
}

USDLight::~USDLight()
{
}

const NodeSpec*
USDLight::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDLight::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_primPath.lock(), getSceneNodeDefaultPrimPath(this, "Light"));
}

void
USDLight::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));
    KnobPagePtr shapingAndShadowPage = createKnob<KnobPage>(tr("Shaping And Shadow"));
    shapingAndShadowPage->setName(kUSDLightPageShapingAndShadow);

    const auto makeGroup = [this](const KnobPagePtr& parent, const QString& label, const char* name, bool opened) {
        KnobGroupPtr group = createKnob<KnobGroup>(label);
        group->setName(name);
        group->setDefaultValue(opened);
        parent->addKnob(group);

        return group;
    };

    _primPath = createScenePrimPathKnob(this, page, getSceneNodeDefaultPrimPath(this, "Light"), tr("The path of the light prim the node authors."));

    KnobChoicePtr lightType = createKnob<KnobChoice>(tr("Light Type"));
    lightType->setName(kUSDLightParamType);
    lightType->setHintToolTip(tr("The UsdLux light the node authors."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("distant", tr("Distant").toStdString(), tr("A light from infinitely far away along the prim's -Z axis (DistantLight).").toStdString()));
        options.push_back(ChoiceOption("sphere", tr("Sphere").toStdString(), tr("A spherical area light (SphereLight).").toStdString()));
        options.push_back(ChoiceOption("rect", tr("Rect").toStdString(), tr("A rectangular area light facing the prim's -Z axis (RectLight).").toStdString()));
        options.push_back(ChoiceOption("disk", tr("Disk").toStdString(), tr("A circular area light in the prim's XY plane, facing its -Z axis (DiskLight).").toStdString()));
        options.push_back(ChoiceOption("cylinder", tr("Cylinder").toStdString(), tr("A tube-shaped area light along the prim's X axis, emitting outwards (CylinderLight).").toStdString()));
        options.push_back(ChoiceOption("dome", tr("Dome").toStdString(), tr("Light from a sphere at infinity, optionally textured with an environment map (DomeLight).").toStdString()));
        options.push_back(ChoiceOption("portal", tr("Portal").toStdString(), tr("A rectangle in the prim's XY plane through which a dome light's environment enters, such as a window, "
                                                                                "so the renderer samples the dome where its light can reach the scene (PortalLight). It emits no light of its own.")
                                                                                 .toStdString()));
        lightType->populateChoices(options);
    }
    lightType->setDefaultValue((int)eLightTypeDistant);
    lightType->setAnimationEnabled(false);
    page->addKnob(lightType);
    _lightType = lightType;

    KnobColorPtr color = makeColorKnob(this, tr("Color"), kUSDLightParamColor,
                                       tr("The light's colour (inputs:color), in the project working space, written unchanged."), 1.);
    page->addKnob(color);
    _color = color;

    KnobDoublePtr intensity = makeScalarKnob(this, tr("Intensity"), kUSDLightParamIntensity,
                                             tr("Scales the light's brightness linearly (inputs:intensity)."), 1.);
    page->addKnob(intensity);
    _intensity = intensity;
    KnobDoublePtr exposure = makeScalarKnob(this, tr("Exposure"), kUSDLightParamExposure,
                                            tr("Scales the light's brightness by 2 to the power of the exposure (inputs:exposure)."), 0.);
    page->addKnob(exposure);
    _exposure = exposure;

    KnobBoolPtr normalize = makeBoolKnob(this, tr("Normalize"), kUSDLightParamNormalize,
                                         tr("Divides the light's power by its area (for a distant light, its angular size), so resizing it keeps its "
                                            "brightness and Intensity alone sets it (inputs:normalize). Off, the power grows with the area: a "
                                            "distant light of the default 0.53 degrees then gives about 7e-5 of its Intensity."),
                                         true);
    page->addKnob(normalize);
    _normalize = normalize;

    KnobStringPtr lightGroup = createKnob<KnobString>(tr("Light Group"));
    lightGroup->setName(kUSDLightParamLightGroup);
    lightGroup->setHintToolTip(tr("The light group the light belongs to. Renderers that split lighting by group render this "
                                  "light's contribution into the group's own AOV, which USDRenderSettings lists for every group "
                                  "on its input stage. Line breaks are dropped. Empty, the light is in no group and nothing is authored."));
    lightGroup->setAnimationEnabled(false);
    page->addKnob(lightGroup);
    _lightGroup = lightGroup;

    KnobGroupPtr shapeGroup = makeGroup(page, tr("Shape"), kUSDLightGroupShape, true);
    shapeGroup->setHintToolTip(tr("The size and form of the light, and for a dome its environment and portals. Only the "
                                  "inputs of the chosen Light Type are shown."));
    KnobGroupPtr colorTemperatureGroup = makeGroup(page, tr("Color Temperature"), kUSDLightGroupColorTemperature, true);
    KnobGroupPtr contributionGroup = makeGroup(page, tr("Contribution"), kUSDLightGroupContribution, false);
    contributionGroup->setHintToolTip(tr("How much the light adds to diffuse and specular reflection, and whether the camera sees it."));
    KnobGroupPtr transformGroup = makeGroup(page, tr("Transform"), kUSDLightGroupTransform, true);

    KnobDoublePtr diffuse = makeScalarKnob(this, tr("Diffuse"), kUSDLightParamDiffuse,
                                           tr("Multiplies the light's effect on diffuse reflection (inputs:diffuse)."), 1.);
    diffuse->setDisplayMinimum(0.);
    diffuse->setDisplayMaximum(2.);
    contributionGroup->addKnob(diffuse);
    _diffuse = diffuse;
    KnobDoublePtr specular = makeScalarKnob(this, tr("Specular"), kUSDLightParamSpecular,
                                            tr("Multiplies the light's effect on specular reflection (inputs:specular)."), 1.);
    specular->setDisplayMinimum(0.);
    specular->setDisplayMaximum(2.);
    contributionGroup->addKnob(specular);
    _specular = specular;

    KnobBoolPtr enableColorTemperature = makeBoolKnob(this, tr("Enable Color Temperature"), kUSDLightParamEnableColorTemperature,
                                                      tr("Multiplies the light's colour by the colour of a blackbody at Color Temperature "
                                                         "(inputs:enableColorTemperature)."),
                                                      false);
    colorTemperatureGroup->addKnob(enableColorTemperature);
    _enableColorTemperature = enableColorTemperature;
    KnobDoublePtr colorTemperature = makeScalarKnob(this, tr("Color Temperature"), kUSDLightParamColorTemperature,
                                                    tr("The blackbody temperature, in kelvin, that tints the light (inputs:colorTemperature). "
                                                       "Authored only while Enable Color Temperature is on."),
                                                    6500.);
    colorTemperature->setDisplayMinimum(1000.);
    colorTemperature->setDisplayMaximum(10000.);
    colorTemperatureGroup->addKnob(colorTemperature);
    _colorTemperature = colorTemperature;

    KnobChoicePtr visibleInRender = createKnob<KnobChoice>(tr("Visible In Render"));
    visibleInRender->setName(kUSDLightParamVisibleInRender);
    visibleInRender->setHintToolTip(tr("Whether the light itself shows up when a camera looks straight at it (visibleInPrimaryRay). "
                                       "Default authors nothing and leaves it to the renderer: a dome's environment shows as the "
                                       "background and every other light stays hidden. On and Off author the attribute. The light "
                                       "still illuminates the scene when hidden. A dome is hidden through the render setting, so "
                                       "Off on one dome hides the environment behind every dome of the scene."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("default", tr("Default").toStdString(), tr("Author nothing: the renderer shows domes and hides other lights.").toStdString()));
        options.push_back(ChoiceOption("on", tr("On").toStdString(), tr("The light is visible to the camera.").toStdString()));
        options.push_back(ChoiceOption("off", tr("Off").toStdString(), tr("The light is hidden from the camera.").toStdString()));
        visibleInRender->populateChoices(options);
    }
    visibleInRender->setDefaultValue((int)eVisibleInRenderDefault);
    visibleInRender->setAnimationEnabled(false);
    contributionGroup->addKnob(visibleInRender);
    _visibleInRender = visibleInRender;

    KnobBoolPtr caustics = createKnob<KnobBool>(tr("Caustics"));
    caustics->setName(kUSDLightParamCaustics);
    caustics->setHintToolTip(tr("Cycles: lets this light produce caustics through objects set as Caustics Caster onto Caustics Receiver "
                                "objects (manifold next-event estimation)."));
    caustics->setDefaultValue(false);
    caustics->setAnimationEnabled(false);
    contributionGroup->addKnob(caustics);
    _caustics = caustics;

    KnobDoublePtr angle = makeScalarKnob(this, tr("Angle"), kUSDLightParamAngle,
                                         tr("The angular diameter of a distant light, in degrees (inputs:angle)."), 0.53);
    shapeGroup->addKnob(angle);
    _angle = angle;
    KnobDoublePtr radius = makeScalarKnob(this, tr("Radius"), kUSDLightParamRadius, QString(), 0.5);
    shapeGroup->addKnob(radius);
    _radius = radius;
    KnobDoublePtr length = makeScalarKnob(this, tr("Length"), kUSDLightParamLength,
                                          tr("The length of a cylinder light along its X axis, in scene units (inputs:length)."), 1.);
    shapeGroup->addKnob(length);
    _length = length;
    KnobBoolPtr treatAsPoint = makeBoolKnob(this, tr("Treat As Point"), kUSDLightParamTreatAsPoint,
                                            tr("A hint that renderers which benefit from non-area lighting may treat the sphere light as a point, "
                                               "effectively a zero-radius sphere; renderers that only support area lights can disregard it (treatAsPoint)."),
                                            false);
    shapeGroup->addKnob(treatAsPoint);
    _treatAsPoint = treatAsPoint;
    KnobBoolPtr treatAsLine = makeBoolKnob(this, tr("Treat As Line"), kUSDLightParamTreatAsLine,
                                           tr("A hint that renderers which benefit from non-area lighting may treat the cylinder light as a line, "
                                              "effectively a zero-radius cylinder; renderers that only support area lights can disregard it (treatAsLine)."),
                                           false);
    shapeGroup->addKnob(treatAsLine);
    _treatAsLine = treatAsLine;
    KnobDoublePtr width = makeScalarKnob(this, tr("Width"), kUSDLightParamWidth, QString(), 1.);
    shapeGroup->addKnob(width);
    _width = width;
    KnobDoublePtr height = makeScalarKnob(this, tr("Height"), kUSDLightParamHeight, QString(), 1.);
    shapeGroup->addKnob(height);
    _height = height;

    KnobFilePtr textureFile = createKnob<KnobFile>(tr("Texture File"));
    textureFile->setName(kUSDLightParamTextureFile);
    textureFile->setAnimationEnabled(false);
    shapeGroup->addKnob(textureFile);
    _textureFile = textureFile;

    KnobChoicePtr textureFormat = createKnob<KnobChoice>(tr("Texture Format"));
    textureFormat->setName(kUSDLightParamTextureFormat);
    textureFormat->setHintToolTip(tr("How the dome's texture maps onto the sphere at infinity (inputs:texture:format)."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("automatic", tr("Automatic").toStdString(), tr("The renderer picks the mapping from the file.").toStdString()));
        options.push_back(ChoiceOption("latlong", tr("Lat-Long").toStdString(), tr("Latitude as Y, longitude as X.").toStdString()));
        options.push_back(ChoiceOption("mirroredBall", tr("Mirrored Ball").toStdString(), tr("A photograph of a mirrored ball, as seen from the camera.").toStdString()));
        options.push_back(ChoiceOption("angular", tr("Angular").toStdString(), tr("Like Mirrored Ball, but with the angle linear in the distance from the centre.").toStdString()));
        options.push_back(ChoiceOption("cubeMapVerticalCross", tr("Cube Map Vertical Cross").toStdString(), tr("A cube map laid out as a vertical cross.").toStdString()));
        textureFormat->populateChoices(options);
    }
    textureFormat->setDefaultValue(0);
    textureFormat->setAnimationEnabled(false);
    shapeGroup->addKnob(textureFormat);
    _textureFormat = textureFormat;

    KnobDoublePtr guideRadius = makeScalarKnob(this, tr("Guide Radius"), kUSDLightParamGuideRadius,
                                               tr("The radius of the sphere a viewer draws the dome light as, in scene units (guideRadius). "
                                                  "It does not change how the dome lights the scene."),
                                               100000.);
    shapeGroup->addKnob(guideRadius);
    _guideRadius = guideRadius;

    KnobChoicePtr poleAxis = createKnob<KnobChoice>(tr("Pole Axis"));
    poleAxis->setName(kUSDLightParamPoleAxis);
    poleAxis->setHintToolTip(tr("The axis the dome texture's poles lie on. Scene authors a DomeLight, which follows the stage's up "
                                "axis; Y and Z author a DomeLight_1 with that pole axis (poleAxis), whatever the stage's up axis."));
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("scene", tr("Scene").toStdString(), tr("The stage's up axis (DomeLight).").toStdString()));
        options.push_back(ChoiceOption("Y", tr("Y").toStdString(), tr("The Y axis (DomeLight_1).").toStdString()));
        options.push_back(ChoiceOption("Z", tr("Z").toStdString(), tr("The Z axis (DomeLight_1).").toStdString()));
        poleAxis->populateChoices(options);
    }
    poleAxis->setDefaultValue((int)ePoleAxisScene);
    poleAxis->setAnimationEnabled(false);
    shapeGroup->addKnob(poleAxis);
    _poleAxis = poleAxis;

    shapeGroup->addKnob(_portals.createDetached(this, kUSDLightParamPortals, tr("Portals"),
                                                tr("The portal lights the dome's light enters the scene through (the portals "
                                                   "relationship). Plain paths are authored as given, for portals other nodes "
                                                   "author; a pattern is matched against this node's own light. A match that is "
                                                   "not a PortalLight is left out, with a warning.")));

    _transform.create(this, transformGroup);

    shapingAndShadowPage->addKnob(_filters.createDetached(this, kUSDLightParamFilters, tr("Filters"),
                                                          tr("The light filters that modify this light (the light:filters relationship). "
                                                             "Plain paths are authored as given, for filters other nodes author; a "
                                                             "pattern is matched against this node's own light. A match that is not a "
                                                             "light filter is left out, with a warning. The filters connected to the "
                                                             "Filter inputs follow these, each listed once.")));

    KnobGroupPtr shaping = makeGroup(shapingAndShadowPage, tr("Shaping"), kUSDLightParamShapingGroup, true);
    shaping->setHintToolTip(tr("Narrows the light into a spotlight or an IES profile (ShapingAPI). Area lights only."));
    _shapingGroup = shaping;

    KnobBoolPtr enableShaping = makeBoolKnob(this, tr("Enable Shaping"), kUSDLightParamEnableShaping,
                                             tr("Applies ShapingAPI to the light and authors the shaping inputs below. Off, none of them is "
                                                "authored."),
                                             false);
    enableShaping->setAnimationEnabled(false);
    (void)shaping->addKnob(enableShaping);
    _enableShaping = enableShaping;
    KnobDoublePtr coneAngle = makeScalarKnob(this, tr("Cone Angle"), kUSDLightParamShapingConeAngle,
                                             tr("The angle, in degrees, between the light's -Z axis and the edge of its cone of emission "
                                                "(inputs:shaping:cone:angle). 90 or more leaves the light unconfined."),
                                             90.);
    coneAngle->setDisplayMinimum(0.);
    coneAngle->setDisplayMaximum(90.);
    (void)shaping->addKnob(coneAngle);
    _shapingConeAngle = coneAngle;
    KnobDoublePtr coneSoftness = makeScalarKnob(this, tr("Cone Softness"), kUSDLightParamShapingConeSoftness,
                                                tr("How far in from the cone's edge the light starts to fade, as a fraction of Cone Angle "
                                                   "(inputs:shaping:cone:softness)."),
                                                0.);
    coneSoftness->setDisplayMinimum(0.);
    coneSoftness->setDisplayMaximum(1.);
    (void)shaping->addKnob(coneSoftness);
    _shapingConeSoftness = coneSoftness;
    KnobDoublePtr focus = makeScalarKnob(this, tr("Focus"), kUSDLightParamShapingFocus,
                                         tr("Concentrates the emission towards the light's -Z axis; higher is narrower "
                                            "(inputs:shaping:focus)."),
                                         0.);
    focus->setDisplayMinimum(0.);
    focus->setDisplayMaximum(10.);
    (void)shaping->addKnob(focus);
    _shapingFocus = focus;
    KnobColorPtr focusTint = makeColorKnob(this, tr("Focus Tint"), kUSDLightParamShapingFocusTint,
                                           tr("The colour the light takes off its -Z axis as Focus narrows it (inputs:shaping:focusTint)."), 0.);
    (void)shaping->addKnob(focusTint);
    _shapingFocusTint = focusTint;

    KnobFilePtr iesFile = createKnob<KnobFile>(tr("IES File"));
    iesFile->setName(kUSDLightParamShapingIESFile);
    iesFile->setHintToolTip(tr("An IES profile that shapes the light's emission (inputs:shaping:ies:file). Authored even when it does "
                               "not resolve here, since it may resolve on the farm or through the pipeline's resolver; the node "
                               "then warns."));
    iesFile->setAnimationEnabled(false);
    (void)shaping->addKnob(iesFile);
    _shapingIESFile = iesFile;
    KnobDoublePtr iesAngleScale = makeScalarKnob(this, tr("IES Angle Scale"), kUSDLightParamShapingIESAngleScale,
                                                 tr("Scales the latitude before the IES profile is sampled, shifting the samples toward its top (positive, scaling "
                                                    "from theta 0) or bottom (negative, scaling from 180 degrees). A magnitude below 1 shrinks the angular "
                                                    "range the profile covers and above 1 grows it; 0 leaves it unchanged (inputs:shaping:ies:angleScale)."),
                                                 0.);
    (void)shaping->addKnob(iesAngleScale);
    _shapingIESAngleScale = iesAngleScale;
    KnobBoolPtr iesNormalize = makeBoolKnob(this, tr("IES Normalize"), kUSDLightParamShapingIESNormalize,
                                            tr("Scales the IES profile by its total power, integrated over all solid angle, so the profile shapes the light "
                                               "while preserving its overall energy output (inputs:shaping:ies:normalize)."),
                                            false);
    (void)shaping->addKnob(iesNormalize);
    _shapingIESNormalize = iesNormalize;

    KnobGroupPtr shadow = makeGroup(shapingAndShadowPage, tr("Shadow"), kUSDLightParamShadowGroup, true);
    shadow->setHintToolTip(tr("The shadows the light casts (ShadowAPI). Only the inputs whose toggle is on are authored, and ShadowAPI "
                              "is applied only once one is."));

    KnobBoolPtr shadowEnable = makeBoolKnob(this, tr("Shadow Enable"), kUSDLightParamShadowEnable,
                                            tr("Whether the light casts shadows (inputs:shadow:enable)."), true);
    (void)_shadowKnobs.add(this, shadow, shadowEnable);
    _shadowEnable = shadowEnable;
    KnobColorPtr shadowColor = makeColorKnob(this, tr("Shadow Color"), kUSDLightParamShadowColor,
                                             tr("The colour of the light's shadows, which the renderer blends in where the light is blocked "
                                                "(inputs:shadow:color)."),
                                             0.);
    (void)_shadowKnobs.add(this, shadow, shadowColor);
    _shadowColor = shadowColor;
    KnobDoublePtr shadowDistance = makeScalarKnob(this, tr("Shadow Distance"), kUSDLightParamShadowDistance,
                                                  tr("How far from a lit point blockers still cast shadow, in scene units; -1 is no limit "
                                                     "(inputs:shadow:distance)."),
                                                  -1.);
    (void)_shadowKnobs.add(this, shadow, shadowDistance);
    _shadowDistance = shadowDistance;
    KnobDoublePtr shadowFalloff = makeScalarKnob(this, tr("Shadow Falloff"), kUSDLightParamShadowFalloff,
                                                 tr("Over how many scene units, ending at Shadow Distance, the shadow fades out; -1 is no "
                                                    "falloff (inputs:shadow:falloff)."),
                                                 -1.);
    (void)_shadowKnobs.add(this, shadow, shadowFalloff);
    _shadowFalloff = shadowFalloff;
    KnobDoublePtr shadowFalloffGamma = makeScalarKnob(this, tr("Shadow Falloff Gamma"), kUSDLightParamShadowFalloffGamma,
                                                      tr("The gamma of the shadow's fade over Shadow Falloff (inputs:shadow:falloffGamma)."), 1.);
    (void)_shadowKnobs.add(this, shadow, shadowFalloffGamma);
    _shadowFalloffGamma = shadowFalloffGamma;

    refreshKnobVisibility();
} // USDLight::initializeKnobs

USDLight::LightTypeEnum
USDLight::getLightType() const
{
    KnobChoicePtr lightType = _lightType.lock();
    const int value = lightType ? lightType->getValue() : (int)eLightTypeDistant;

    if ((value < (int)eLightTypeDistant) || (value > (int)eLightTypePortal)) {
        return eLightTypeDistant;
    }

    return (LightTypeEnum)value;
}

bool
USDLight::isShapeable(LightTypeEnum type)
{
    return (type != eLightTypeDistant) && (type != eLightTypeDome) && (type != eLightTypePortal);
}

void
USDLight::refreshKnobVisibility()
{
    const LightTypeEnum type = getLightType();
    const bool radial = (type == eLightTypeSphere) || (type == eLightTypeDisk) || (type == eLightTypeCylinder);
    const bool rectangular = (type == eLightTypeRect) || (type == eLightTypePortal);
    const bool textured = (type == eLightTypeRect) || (type == eLightTypeDome);
    const bool dome = (type == eLightTypeDome);

    setSceneKnobSecret(_angle.lock(), type != eLightTypeDistant);
    setSceneKnobSecret(_radius.lock(), !radial);
    setSceneKnobSecret(_length.lock(), type != eLightTypeCylinder);
    setSceneKnobSecret(_treatAsPoint.lock(), type != eLightTypeSphere);
    setSceneKnobSecret(_treatAsLine.lock(), type != eLightTypeCylinder);
    setSceneKnobSecret(_width.lock(), !rectangular);
    setSceneKnobSecret(_height.lock(), !rectangular);
    setSceneKnobSecret(_textureFile.lock(), !textured);
    setSceneKnobSecret(_textureFormat.lock(), !dome);
    setSceneKnobSecret(_guideRadius.lock(), !dome);
    setSceneKnobSecret(_poleAxis.lock(), !dome);
    setSceneKnobSecret(_portals.getKnob(), !dome);
    setSceneKnobSecret(_shapingGroup.lock(), !isShapeable(type));

    KnobBoolPtr enableColorTemperature = _enableColorTemperature.lock();
    setSceneKnobSecret(_colorTemperature.lock(),
                       !enableColorTemperature || (!enableColorTemperature->getValue() && !SceneNodeAuthoring::isAnimated(enableColorTemperature)));

    if (KnobDoublePtr radius = _radius.lock()) {
        switch (type) {
        case eLightTypeDisk:
            radius->setHintToolTip(tr("The radius of a disk light in its XY plane, in scene units (inputs:radius)."));
            break;
        case eLightTypeCylinder:
            radius->setHintToolTip(tr("The radius of a cylinder light around its X axis, in scene units (inputs:radius)."));
            break;
        default:
            radius->setHintToolTip(tr("The radius of a sphere light, in scene units (inputs:radius)."));
            break;
        }
    }
    const QString rectangle = (type == eLightTypePortal) ? tr("portal") : tr("rect light");
    if (KnobDoublePtr width = _width.lock()) {
        width->setHintToolTip(tr("The width of a %1 along its X axis, in scene units (inputs:width).").arg(rectangle));
    }
    if (KnobDoublePtr height = _height.lock()) {
        height->setHintToolTip(tr("The height of a %1 along its Y axis, in scene units (inputs:height).").arg(rectangle));
    }
    if (KnobFilePtr textureFile = _textureFile.lock()) {
        textureFile->setHintToolTip(((type == eLightTypeRect) ? tr("The image a rect light emits, mapped over its area (inputs:texture:file).")
                                                              : tr("The environment map of a dome light (inputs:texture:file)."))
                                    + QLatin1Char(' ')
                                    + tr("Authored even when it does not resolve here, since it may resolve on the farm or through the "
                                         "pipeline's resolver; the node then warns."));
    }
} // USDLight::refreshKnobVisibility

bool
USDLight::knobChanged(KnobI* k,
                      ValueChangedReasonEnum reason,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    if (_shadowKnobs.onKnobChanged(k, reason)) {
        return true;
    }
    KnobChoicePtr lightType = _lightType.lock();
    KnobBoolPtr enableColorTemperature = _enableColorTemperature.lock();
    if ((lightType && (k == lightType.get())) || (enableColorTemperature && (k == enableColorTemperature.get()))) {
        refreshKnobVisibility();

        return true;
    }

    return false;
}

void
USDLight::onKnobsLoaded()
{
    refreshKnobVisibility();
}

std::string
USDLight::getTexturePath() const
{
    return SceneNodeAuthoring::getAnchoredFilePath(_textureFile.lock());
}

std::string
USDLight::getIESPath() const
{
    return SceneNodeAuthoring::getAnchoredFilePath(_shapingIESFile.lock());
}

bool
USDLight::authorLayer(const SceneLayerEdit& edit,
                      const std::vector<std::string>& inputFilters,
                      std::string* errorMessage) const
{
    {
        std::lock_guard<std::mutex> guard(_portalWarningLock);
        _portalWarning.clear();
    }
    {
        std::lock_guard<std::mutex> guard(_filterWarningLock);
        _filterWarning.clear();
    }

    PXR_NS::SdfPath path;

    if (!SceneNodeAuthoring::getPrimPath(_primPath.lock(), &path, errorMessage)) {
        return false;
    }
    PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, errorMessage);
    if (!stage) {
        return false;
    }

    KnobColorPtr color = _color.lock();
    KnobDoublePtr intensity = _intensity.lock();
    KnobDoublePtr exposure = _exposure.lock();
    KnobBoolPtr normalize = _normalize.lock();
    KnobDoublePtr diffuse = _diffuse.lock();
    KnobDoublePtr specular = _specular.lock();
    KnobBoolPtr enableColorTemperature = _enableColorTemperature.lock();
    KnobDoublePtr colorTemperature = _colorTemperature.lock();
    KnobDoublePtr angle = _angle.lock();
    KnobDoublePtr radius = _radius.lock();
    KnobDoublePtr length = _length.lock();
    KnobBoolPtr treatAsPoint = _treatAsPoint.lock();
    KnobBoolPtr treatAsLine = _treatAsLine.lock();
    KnobDoublePtr width = _width.lock();
    KnobDoublePtr height = _height.lock();
    KnobChoicePtr textureFormat = _textureFormat.lock();
    KnobDoublePtr guideRadius = _guideRadius.lock();
    KnobChoicePtr poleAxis = _poleAxis.lock();
    KnobBoolPtr enableShaping = _enableShaping.lock();
    KnobDoublePtr coneAngle = _shapingConeAngle.lock();
    KnobDoublePtr coneSoftness = _shapingConeSoftness.lock();
    KnobDoublePtr focus = _shapingFocus.lock();
    KnobColorPtr focusTint = _shapingFocusTint.lock();
    KnobDoublePtr iesAngleScale = _shapingIESAngleScale.lock();
    KnobBoolPtr iesNormalize = _shapingIESNormalize.lock();
    KnobBoolPtr shadowEnable = _shadowEnable.lock();
    KnobColorPtr shadowColor = _shadowColor.lock();
    KnobDoublePtr shadowDistance = _shadowDistance.lock();
    KnobDoublePtr shadowFalloff = _shadowFalloff.lock();
    KnobDoublePtr shadowFalloffGamma = _shadowFalloffGamma.lock();
    if (!color || !intensity || !exposure || !normalize || !diffuse || !specular || !enableColorTemperature || !colorTemperature || !angle || !radius || !length || !treatAsPoint || !treatAsLine || !width || !height || !textureFormat || !guideRadius || !poleAxis || !enableShaping || !coneAngle || !coneSoftness || !focus || !focusTint || !iesAngleScale || !iesNormalize || !shadowEnable || !shadowColor || !shadowDistance || !shadowFalloff || !shadowFalloffGamma) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return false;
    }

    using SceneNodeAuthoring::authorValue;
    using SceneNodeAuthoring::isAnimated;
    const LightTypeEnum type = getLightType();
    const std::string texturePath = getTexturePath();
    std::string portalWarning;
    std::string portalError;
    std::string filterWarning;
    std::string filterError;
    PXR_NS::UsdPrim prim;
    bool authored = true;
    const auto authorDome = [&](auto light) {
        prim = light.GetPrim();
        if (!light) {
            return false;
        }
        if (!texturePath.empty() && !light.CreateTextureFileAttr().Set(PXR_NS::SdfAssetPath(texturePath))) {
            return false;
        }
        if (!light.CreateTextureFormatAttr().Set(PXR_NS::TfToken(textureFormat->getActiveEntry().id))
            || !authorValue(light.CreateGuideRadiusAttr(), edit, isAnimated(guideRadius), floatAt(guideRadius))) {
            return false;
        }
        std::vector<PXR_NS::SdfPath> portals;
        if (!resolvePortals(stage, _portals.getExpression(), &portals, &portalWarning, &portalError)) {
            return false;
        }

        return portals.empty() || light.CreatePortalsRel().SetTargets(portals);
    };
    switch (type) {
    case eLightTypeDistant: {
        PXR_NS::UsdLuxDistantLight light = PXR_NS::UsdLuxDistantLight::Define(stage, path);
        prim = light.GetPrim();
        authored = light && authorValue(light.CreateAngleAttr(), edit, isAnimated(angle), floatAt(angle));
        break;
    }
    case eLightTypeSphere: {
        PXR_NS::UsdLuxSphereLight light = PXR_NS::UsdLuxSphereLight::Define(stage, path);
        prim = light.GetPrim();
        authored = light
            && authorValue(light.CreateRadiusAttr(), edit, isAnimated(radius), floatAt(radius))
            && authorValue(light.CreateTreatAsPointAttr(), edit, isAnimated(treatAsPoint), boolAt(treatAsPoint));
        break;
    }
    case eLightTypeRect: {
        PXR_NS::UsdLuxRectLight light = PXR_NS::UsdLuxRectLight::Define(stage, path);
        prim = light.GetPrim();
        authored = light
            && authorValue(light.CreateWidthAttr(), edit, isAnimated(width), floatAt(width))
            && authorValue(light.CreateHeightAttr(), edit, isAnimated(height), floatAt(height));
        if (authored && !texturePath.empty()) {
            authored = light.CreateTextureFileAttr().Set(PXR_NS::SdfAssetPath(texturePath));
        }
        break;
    }
    case eLightTypeDisk: {
        PXR_NS::UsdLuxDiskLight light = PXR_NS::UsdLuxDiskLight::Define(stage, path);
        prim = light.GetPrim();
        authored = light && authorValue(light.CreateRadiusAttr(), edit, isAnimated(radius), floatAt(radius));
        break;
    }
    case eLightTypeCylinder: {
        PXR_NS::UsdLuxCylinderLight light = PXR_NS::UsdLuxCylinderLight::Define(stage, path);
        prim = light.GetPrim();
        authored = light
            && authorValue(light.CreateRadiusAttr(), edit, isAnimated(radius), floatAt(radius))
            && authorValue(light.CreateLengthAttr(), edit, isAnimated(length), floatAt(length))
            && authorValue(light.CreateTreatAsLineAttr(), edit, isAnimated(treatAsLine), boolAt(treatAsLine));
        break;
    }
    case eLightTypeDome: {
        const int axis = poleAxis->getValue();
        if (axis == (int)ePoleAxisScene) {
            authored = authorDome(PXR_NS::UsdLuxDomeLight::Define(stage, path));
        } else {
            PXR_NS::UsdLuxDomeLight_1 light = PXR_NS::UsdLuxDomeLight_1::Define(stage, path);
            authored = authorDome(light)
                && light.CreatePoleAxisAttr().Set((axis == (int)ePoleAxisY) ? PXR_NS::UsdLuxTokens->Y : PXR_NS::UsdLuxTokens->Z);
        }
        break;
    }
    case eLightTypePortal: {
        PXR_NS::UsdLuxPortalLight light = PXR_NS::UsdLuxPortalLight::Define(stage, path);
        prim = light.GetPrim();
        authored = light
            && authorValue(light.CreateWidthAttr(), edit, isAnimated(width), floatAt(width))
            && authorValue(light.CreateHeightAttr(), edit, isAnimated(height), floatAt(height));
        break;
    }
    }
    if (!prim) {
        *errorMessage = tr("USD could not define a light at %1.").arg(QString::fromStdString(path.GetString())).toStdString();

        return false;
    }
    if (!portalError.empty()) {
        *errorMessage = tr("Portals: %1").arg(QString::fromStdString(portalError)).toStdString();

        return false;
    }

    KnobChoicePtr visibleInRender = _visibleInRender.lock();
    if (authored && visibleInRender && visibleInRender->getValue() != (int)eVisibleInRenderDefault) {
        authored = prim.CreateAttribute(PXR_NS::TfToken(kLightVisibleInPrimaryRayAttribute), PXR_NS::SdfValueTypeNames->Bool)
                       .Set(visibleInRender->getValue() == (int)eVisibleInRenderOn);
    }

    KnobBoolPtr caustics = _caustics.lock();
    if (authored && caustics && caustics->getValue()) {
        authored = prim.CreateAttribute(PXR_NS::TfToken(kUSDLightCyclesUseCausticsAttribute), PXR_NS::SdfValueTypeNames->Bool).Set(true);
    }

    KnobStringPtr lightGroup = _lightGroup.lock();
    if (authored && lightGroup) {
        authored = authorLightGroup(prim, lightGroup->getValue());
    }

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

    if (authored) {
        std::vector<PXR_NS::SdfPath> filters;
        if (!resolveFilters(stage, _filters.getExpression(), !inputFilters.empty(), &filters, &filterWarning, &filterError)) {
            *errorMessage = tr("Filters: %1").arg(QString::fromStdString(filterError)).toStdString();

            return false;
        }
        for (const std::string& inputFilter : inputFilters) {
            const PXR_NS::SdfPath filter(inputFilter);
            if (std::find(filters.begin(), filters.end(), filter) == filters.end()) {
                filters.push_back(filter);
            }
        }
        authored = filters.empty() || light.CreateFiltersRel().SetTargets(filters);
    }

    if (authored && isShapeable(type) && enableShaping->getValue()) {
        const PXR_NS::UsdLuxShapingAPI shaping = PXR_NS::UsdLuxShapingAPI::Apply(prim);
        const std::string iesPath = getIESPath();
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
    _shadowKnobs.forEachAuthored([&shadowInputs](const KnobIPtr& knob) { shadowInputs.push_back(knob); });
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
        *errorMessage = tr("USD could not author the light at %1.").arg(QString::fromStdString(path.GetString())).toStdString();

        return false;
    }
    {
        std::lock_guard<std::mutex> guard(_portalWarningLock);
        _portalWarning = portalWarning;
    }
    {
        std::lock_guard<std::mutex> guard(_filterWarningLock);
        _filterWarning = filterWarning;
    }

    return SceneNodeAuthoring::authorTransform(_transform, PXR_NS::UsdGeomXformable(prim), edit, errorMessage);
} // USDLight::authorLayer

SceneEvaluationContext
USDLight::getSceneInputContext(int inputNb,
                               const SceneEvaluationContext& ctx,
                               double /*time*/,
                               ViewIdx /*view*/) const
{
    KnobStringPtr primPath = _primPath.lock();

    if (!primPath || (inputNb < 0) || (inputNb >= kUSDLightFilterInputCount)) {
        return ctx;
    }

    return SceneNodeAuthoring::getLightFilterInputContext(&_graftMemo, (std::size_t)inputNb, ctx, primPath->getValue());
}

void
USDLight::mapSceneInputReach(int inputNb,
                             double /*time*/,
                             ViewIdx /*view*/,
                             const std::vector<std::string>& in,
                             std::vector<std::string>* out) const
{
    KnobStringPtr primPath = _primPath.lock();

    if (!primPath || (inputNb < 0) || (inputNb >= kUSDLightFilterInputCount)) {
        *out = in;

        return;
    }
    SceneNodeAuthoring::mapLightFilterInputReach(&_graftMemo, (std::size_t)inputNb, primPath->getValue(), in, out);
}

bool
USDLight::acceptsAutoConnectWith(const NodePtr& selected) const
{
    return selected && (selected->getPluginID() == PLUGINID_NATRON_USDLIGHTFILTER);
}

StatusEnum
USDLight::renderScene(const SceneRenderActionArgs& args,
                      ScenePayload* outputScene,
                      std::string* errorMessage)
{
    KnobStringPtr primPath = _primPath.lock();
    if (!primPath) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return eStatusFailed;
    }

    std::vector<ScenePayload> inputs;
    std::vector<SceneEvaluationContext> inputContexts;
    bool anyInput = false;
    for (int i = 0; i < kUSDLightFilterInputCount; ++i) {
        inputs.push_back(args.getInputScene(i));
        inputContexts.push_back(args.getInputContext(i));
        anyInput = anyInput || !inputs.back().isEmpty();
    }
    SceneLightFilterGraft graft;
    if (!anyInput) {
        _graftMemo.forgetGrafts(SceneEvaluationContext::current().id);
    } else if (!SceneNodeAuthoring::graftLightFilterInputs(inputs, inputContexts, primPath->getValue(), getScriptName_mt_safe(), getNode(), &_graftMemo, &graft, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    SceneLayerReads reads;
    // With no filter grafted the layer reads nothing upstream, as a light without inputs.
    reads.upstream = graft.filterPaths.empty() ? SceneLayerMemo::Key::eUpstreamReadNothing : SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = graft.filterPaths.empty() ? 0 : graft.factsDigest;
    const std::vector<std::string> inputFilters = graft.filterPaths;
    if (!emitSceneLayer(graft.payload, reads, [this, inputFilters](const SceneLayerEdit& edit, std::string* error) { return authorLayer(edit, inputFilters, error); }, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    // Checked on every evaluation, not only when the layer is authored: a file can appear or
    // vanish while the layer stays the same.
    QStringList warnings;
    const LightTypeEnum type = getLightType();
    const std::string texturePath = ((type == eLightTypeRect) || (type == eLightTypeDome)) ? getTexturePath() : std::string();
    if (!texturePath.empty() && PXR_NS::ArGetResolver().Resolve(texturePath).IsEmpty()) {
        warnings += ((type == eLightTypeRect) ? tr("The rect light texture %1 does not resolve; it is authored anyway, and the light renders "
                                                   "untextured wherever it does not resolve.")
                                              : tr("The dome texture %1 does not resolve; it is authored anyway, and the light renders "
                                                   "untextured wherever it does not resolve."))
                        .arg(QString::fromStdString(texturePath));
    }
    KnobBoolPtr enableShaping = _enableShaping.lock();
    const std::string iesPath = (isShapeable(type) && enableShaping && enableShaping->getValue()) ? getIESPath() : std::string();
    if (!iesPath.empty() && PXR_NS::ArGetResolver().Resolve(iesPath).IsEmpty()) {
        warnings += tr("The IES profile %1 does not resolve; it is authored anyway, and the light renders unshaped by it wherever it "
                       "does not resolve.")
                        .arg(QString::fromStdString(iesPath));
    }
    {
        std::lock_guard<std::mutex> guard(_portalWarningLock);
        if (!_portalWarning.empty()) {
            warnings += QString::fromStdString(_portalWarning);
        }
    }
    {
        std::lock_guard<std::mutex> guard(_filterWarningLock);
        if (!_filterWarning.empty()) {
            warnings += QString::fromStdString(_filterWarning);
        }
    }
    for (int i = 0; i < kUSDLightFilterInputCount; ++i) {
        // The graft skips empty scenes without listing them, though one connected (a disabled
        // filter, say) holds no light filter all the same.
        const bool leftOut = inputs[i].isEmpty() ? (bool)getInput(i) : (std::find(graft.leftOutInputs.begin(), graft.leftOutInputs.end(), (std::size_t)i) != graft.leftOutInputs.end());
        if (leftOut) {
            warnings += tr("Filter%1 holds no light filter, so the light leaves it out.").arg(i + 1);
        }
    }
    if (!PrimSelector::isBlank(_filters.getExpression()) || anyInput) {
        for (const std::string& line : USDLightFilter::describeIgnoringRenderers(false)) {
            warnings += QString::fromStdString(line);
        }
    }
    if (!warnings.isEmpty()) {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    } else {
        clearPersistentMessage(false);
    }

    return eStatusOK;
} // USDLight::renderScene

NATRON_NAMESPACE_EXIT
