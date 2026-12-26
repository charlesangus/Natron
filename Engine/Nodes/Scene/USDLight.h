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

#ifndef Engine_Nodes_Scene_USDLight_h
#define Engine_Nodes_Scene_USDLight_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/AuthoredKnobSet.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDLIGHT "USDLight"

#define kUSDLightParamType "lightType"
#define kUSDLightParamColor "color"
#define kUSDLightParamIntensity "intensity"
#define kUSDLightParamExposure "exposure"
#define kUSDLightParamNormalize "normalize"
#define kUSDLightParamDiffuse "diffuse"
#define kUSDLightParamSpecular "specular"
#define kUSDLightParamEnableColorTemperature "enableColorTemperature"
#define kUSDLightParamColorTemperature "colorTemperature"
#define kUSDLightParamVisibleInRender "visibleInRender"
#define kUSDLightParamAngle "angle"
#define kUSDLightParamRadius "radius"
#define kUSDLightParamLength "length"
#define kUSDLightParamTreatAsPoint "treatAsPoint"
#define kUSDLightParamTreatAsLine "treatAsLine"
#define kUSDLightParamWidth "width"
#define kUSDLightParamHeight "height"
#define kUSDLightParamTextureFile "textureFile"
#define kUSDLightParamCaustics "caustics"
#define kUSDLightParamLightGroup "lightGroup"

#define kUSDLightParamTextureFormat "textureFormat"
#define kUSDLightParamGuideRadius "guideRadius"
#define kUSDLightParamPoleAxis "poleAxis"
#define kUSDLightParamPortals "portals"
#define kUSDLightParamFilters "filters"

#define kUSDLightFilterInputCount 16

// The Cycles light input the delegate reads into Light::use_caustics.
#define kUSDLightCyclesUseCausticsAttribute "inputs:cycles:light:use_caustics"

// A light's group, by which renderers split its lighting into a light-group AOV: the shared input,
// read by the Utility renderer, and beside it each renderer's own, so no renderer's private name
// becomes the one the others must read. MoonRay's is the RDL light's label, which hdMoonray reads
// from "moonray:<attribute>" without the inputs: namespace.
#define kUSDLightGroupAttribute "inputs:lightgroup"
#define kUSDLightCyclesGroupAttribute "inputs:cycles:lightgroup"
#define kUSDLightMoonRayGroupAttribute "moonray:label"
// Geometry's emission group, which Cycles reads from a primvar.
#define kUSDLightCyclesGeometryGroupPrimvar "primvars:cycles:lightgroup"

#define kUSDLightPageShapingAndShadow "shapingAndShadowPage"
#define kUSDLightGroupShape "shapeGroup"
#define kUSDLightGroupColorTemperature "colorTemperatureGroup"
#define kUSDLightGroupContribution "contributionGroup"
#define kUSDLightGroupTransform "transformGroup"

#define kUSDLightParamShapingGroup "shaping"
#define kUSDLightParamEnableShaping "enableShaping"
#define kUSDLightParamShapingConeAngle "shapingConeAngle"
#define kUSDLightParamShapingConeSoftness "shapingConeSoftness"
#define kUSDLightParamShapingFocus "shapingFocus"
#define kUSDLightParamShapingFocusTint "shapingFocusTint"
#define kUSDLightParamShapingIESFile "shapingIESFile"
#define kUSDLightParamShapingIESAngleScale "shapingIESAngleScale"
#define kUSDLightParamShapingIESNormalize "shapingIESNormalize"

#define kUSDLightParamShadowGroup "shadow"
#define kUSDLightParamShadowEnable "shadowEnable"
#define kUSDLightParamShadowColor "shadowColor"
#define kUSDLightParamShadowDistance "shadowDistance"
#define kUSDLightParamShadowFalloff "shadowFalloff"
#define kUSDLightParamShadowFalloffGamma "shadowFalloffGamma"

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;

/**
 * @brief Authors a UsdLux light prim -- distant, sphere, rect, disk, cylinder, dome or portal -- as
 * a scene source, with every input of its schema. The light's inputs are written unchanged: the
 * colour is in the project working space, with no transform. Boundable lights other than portals
 * can apply ShapingAPI; ShadowAPI is applied once any shadow input is set. Texture and IES paths
 * are authored whether or not they resolve (they may on the farm or through a pipeline resolver);
 * one that does not resolve here sets a node warning naming it.
 *
 * Each Filter input's light filters are grafted under the light (SceneNodeAuthoring::
 * graftLightFilterInputs()), so they move with it, and appended to light:filters after the ones
 * the Filters knob names, each listed once.
 **/
class USDLight
    : public NativeEffectBase {
public:
    enum LightTypeEnum {
        eLightTypeDistant = 0,
        eLightTypeSphere,
        eLightTypeRect,
        eLightTypeDisk,
        eLightTypeCylinder,
        eLightTypeDome,
        eLightTypePortal
    };

    enum PoleAxisEnum {
        ePoleAxisScene = 0,
        ePoleAxisY,
        ePoleAxisZ
    };

    enum VisibleInRenderEnum {
        eVisibleInRenderDefault = 0,
        eVisibleInRenderOn,
        eVisibleInRenderOff
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Filter", .kind = eDataKindScene, .role = InputRole::Variadic, .optional = true, .count = kUSDLightFilterInputCount, .firstNumber = 1 },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDLIGHT,
        .label = "USDLight",
        .description = "Create a scene holding one UsdLux light (distant, sphere, rect, disk, cylinder, dome or portal). "
                       "Every input of the light's schema is written unchanged; the colour is in the project working space. "
                       "Area lights can be shaped into spotlights or IES profiles, and any light can carry shadow settings. "
                       "Texture and IES files are authored even when they do not resolve, with a warning. "
                       "Light filters connected to the Filter inputs are placed under the light and attached to it. "
                       "Animated knobs are written as time samples.",
        .grouping = PLUGIN_GROUP_USD_LIGHTS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDLight.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        .primPathKnob = kSceneParamPrimPath,
        .disabledOutputsNothing = true,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDLight(node);
    }

    explicit USDLight(NodePtr node);

    virtual ~USDLight();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual SceneEvaluationContext getSceneInputContext(int inputNb,
                                                        const SceneEvaluationContext& ctx,
                                                        double time,
                                                        ViewIdx view) const OVERRIDE FINAL;

    virtual void mapSceneInputReach(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    const std::vector<std::string>& in,
                                    std::vector<std::string>* out) const OVERRIDE FINAL;

    // Only a USDLightFilter: the Filter inputs are the light's only inputs, and any other scene
    // there is left out with a warning.
    virtual bool acceptsAutoConnectWith(const NodePtr& selected) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    void refreshKnobVisibility();

    LightTypeEnum getLightType() const;

    // The rect or dome texture the knob names, anchored (SceneNodeAuthoring::getAnchoredFilePath), empty for none.
    std::string getTexturePath() const;

    // The IES profile the knob names, anchored, empty for none.
    std::string getIESPath() const;

    static bool isShapeable(LightTypeEnum type);

    // inputFilters: the grafted light filters of the Filter inputs, listed after the knob's.
    bool authorLayer(const SceneLayerEdit& edit,
                     const std::vector<std::string>& inputFilters,
                     std::string* errorMessage) const;

    KnobStringWPtr _primPath;
    KnobChoiceWPtr _lightType;
    KnobColorWPtr _color;
    KnobDoubleWPtr _intensity;
    KnobDoubleWPtr _exposure;
    KnobBoolWPtr _normalize;
    KnobStringWPtr _lightGroup;
    KnobChoiceWPtr _visibleInRender;
    KnobDoubleWPtr _diffuse;
    KnobDoubleWPtr _specular;
    KnobBoolWPtr _enableColorTemperature;
    KnobDoubleWPtr _colorTemperature;
    KnobDoubleWPtr _angle;
    KnobDoubleWPtr _radius;
    KnobDoubleWPtr _length;
    KnobBoolWPtr _treatAsPoint;
    KnobBoolWPtr _treatAsLine;
    KnobDoubleWPtr _width;
    KnobDoubleWPtr _height;
    KnobFileWPtr _textureFile;
    KnobBoolWPtr _caustics;
    KnobChoiceWPtr _textureFormat;
    KnobDoubleWPtr _guideRadius;
    KnobChoiceWPtr _poleAxis;
    PrimSelector _portals;
    PrimSelector _filters;
    SceneTransformKnobs _transform;

    KnobGroupWPtr _shapingGroup;
    KnobBoolWPtr _enableShaping;
    KnobDoubleWPtr _shapingConeAngle;
    KnobDoubleWPtr _shapingConeSoftness;
    KnobDoubleWPtr _shapingFocus;
    KnobColorWPtr _shapingFocusTint;
    KnobFileWPtr _shapingIESFile;
    KnobDoubleWPtr _shapingIESAngleScale;
    KnobBoolWPtr _shapingIESNormalize;

    KnobBoolWPtr _shadowEnable;
    KnobColorWPtr _shadowColor;
    KnobDoubleWPtr _shadowDistance;
    KnobDoubleWPtr _shadowFalloff;
    KnobDoubleWPtr _shadowFalloffGamma;
    AuthoredKnobSet _shadowKnobs;

    // What the last authored layer's portal resolution skipped: the layer is re-emitted unchanged
    // until a knob changes, so the warning holds as long as that layer does.
    mutable std::mutex _portalWarningLock;
    mutable std::string _portalWarning;
    mutable std::mutex _filterWarningLock;
    mutable std::string _filterWarning;
    // Mutable for mapSceneInputReach(), which reads what the last graft of a context named.
    mutable SceneGraftMemo _graftMemo;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDLight_h
