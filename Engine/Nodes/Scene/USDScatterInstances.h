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

#ifndef Engine_Nodes_Scene_USDScatterInstances_h
#define Engine_Nodes_Scene_USDScatterInstances_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneLayerMemo.h"
#include "Engine/ScenePayload.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// USD out.

#define PLUGINID_NATRON_USDSCATTERINSTANCES "USDScatterInstances"

#define kUSDScatterInstancesInputScene 0
#define kUSDScatterInstancesInputPrototypes 1
#define kUSDScatterInstancesInputDensityMap 2
#define kUSDScatterInstancesInputScaleMap 3
#define kUSDScatterInstancesInputPeakMap 4

// Top level
#define kUSDScatterInstancesParamExecutionMode "executionMode"
#define kUSDScatterInstancesParamUpAxis "upAxis"
#define kUSDScatterInstancesParamEnableCamera "enableCamera"
#define kUSDScatterInstancesParamCameraPath "cameraPath"

// Source geometry
#define kUSDScatterInstancesParamPrimPattern "primPattern"
#define kUSDScatterInstancesParamAnimation "animation"
#define kUSDScatterInstancesParamRestPrimvar "restPrimvar"
#define kUSDScatterInstancesParamTexCoordSource "texCoordSource"
#define kUSDScatterInstancesParamTexCoordPrimvar "texCoordPrimvar"

// Scattering
#define kUSDScatterInstancesParamPointCountMethod "pointCountMethod"
#define kUSDScatterInstancesParamScatterCount "scatterCount"
#define kUSDScatterInstancesParamEnableScatterCountMap "enableScatterCountMap"
#define kUSDScatterInstancesParamScatterCountMap "scatterCountMap"
#define kUSDScatterInstancesParamEnableScatterCountPrimvar "enableScatterCountPrimvar"
#define kUSDScatterInstancesParamScatterCountPrimvar "scatterCountPrimvar"
#define kUSDScatterInstancesParamScatterDensity "scatterDensity"
#define kUSDScatterInstancesParamEnableScatterDensityMap "enableScatterDensityMap"
#define kUSDScatterInstancesParamScatterDensityMap "scatterDensityMap"
#define kUSDScatterInstancesParamEnableScatterDensityPrimvar "enableScatterDensityPrimvar"
#define kUSDScatterInstancesParamScatterDensityPrimvar "scatterDensityPrimvar"
#define kUSDScatterInstancesParamScatterInTextureSpace "scatterInTextureSpace"
#define kUSDScatterInstancesParamEnableScatterFacesMap "enableScatterFacesMap"
#define kUSDScatterInstancesParamScatterFacesMap "scatterFacesMap"
#define kUSDScatterInstancesParamEnableScatterFacesPrimvar "enableScatterFacesPrimvar"
#define kUSDScatterInstancesParamScatterFacesPrimvar "scatterFacesPrimvar"
#define kUSDScatterInstancesParamMaxPointLimit "maxPointLimit"
#define kUSDScatterInstancesParamRelaxIterations "relaxIterations"
#define kUSDScatterInstancesParamScatterSeed "scatterSeed"

// Masks
#define kUSDScatterInstancesParamUpAxisDirection "upAxisDirection"
#define kUSDScatterInstancesParamMaxAngle "maxAngle"
#define kUSDScatterInstancesParamReverseDirection "reverseDirection"
#define kUSDScatterInstancesParamCastShadows "castShadows"
#define kUSDScatterInstancesParamInvertDirection "invertDirection"
#define kUSDScatterInstancesParamAmbientOcclusion "ambientOcclusion"
#define kUSDScatterInstancesParamMaxRayDistance "maxRayDistance"
#define kUSDScatterInstancesParamInputMin "inputMin"
#define kUSDScatterInstancesParamInputMax "inputMax"
#define kUSDScatterInstancesParamOcclusionRays "occlusionRays"
#define kUSDScatterInstancesParamInvertOcclusion "invertOcclusion"
#define kUSDScatterInstancesParamEnableCameraMask "enableCameraMask"
#define kUSDScatterInstancesParamCameraMaskPadding "cameraMaskPadding"
#define kUSDScatterInstancesParamEnableCameraMaskNear "enableCameraMaskNear"
#define kUSDScatterInstancesParamCameraMaskNear "cameraMaskNear"
#define kUSDScatterInstancesParamEnableCameraMaskFar "enableCameraMaskFar"
#define kUSDScatterInstancesParamCameraMaskFar "cameraMaskFar"
#define kUSDScatterInstancesParamInvertCameraMask "invertCameraMask"
#define kUSDScatterInstancesParamEnablePointsMask "enablePointsMask"
#define kUSDScatterInstancesParamPointsMaskPrims "pointsMaskPrims"
#define kUSDScatterInstancesParamPointsMaskRadius "pointsMaskRadius"
#define kUSDScatterInstancesParamPointsMaskFalloff "pointsMaskFalloff"
#define kUSDScatterInstancesParamPointsMaskUseScales "pointsMaskUseScales"
#define kUSDScatterInstancesParamInvertPointsMask "invertPointsMask"
#define kUSDScatterInstancesParamEnableObjectsMask "enableObjectsMask"
#define kUSDScatterInstancesParamObjectsMaskPrims "objectsMaskPrims"
#define kUSDScatterInstancesParamObjectsMaskOffset "objectsMaskOffset"
#define kUSDScatterInstancesParamObjectsMaskFalloff "objectsMaskFalloff"
#define kUSDScatterInstancesParamObjectsMaskBoundingBox "objectsMaskBoundingBox"
#define kUSDScatterInstancesParamInvertObjectsMask "invertObjectsMask"

// Transforms
#define kUSDScatterInstancesParamSurfaceBlend "surfaceBlend"
#define kUSDScatterInstancesParamSurfaceBlendVariation "surfaceBlendVariation"
#define kUSDScatterInstancesParamSpreadAngle "spreadAngle"
#define kUSDScatterInstancesParamEnableDirectionPrimvar "enableDirectionPrimvar"
#define kUSDScatterInstancesParamDirectionPrimvar "directionPrimvar"
#define kUSDScatterInstancesParamSpin "spin"
#define kUSDScatterInstancesParamSpinVariation "spinVariation"
#define kUSDScatterInstancesParamSpinIncrements "spinIncrements"
#define kUSDScatterInstancesParamEnableSpinMap "enableSpinMap"
#define kUSDScatterInstancesParamSpinMap "spinMap"
#define kUSDScatterInstancesParamScaleFromScatter "scaleFromScatter"
#define kUSDScatterInstancesParamScale "scale"
#define kUSDScatterInstancesParamScaleVariation "scaleVariation"
#define kUSDScatterInstancesParamEnableScaleMap "enableScaleMap"
#define kUSDScatterInstancesParamScaleMap "scaleMap"
#define kUSDScatterInstancesParamPeakOffset "peakOffset"
#define kUSDScatterInstancesParamPeakVariation "peakVariation"
#define kUSDScatterInstancesParamEnablePeakMap "enablePeakMap"
#define kUSDScatterInstancesParamPeakMap "peakMap"
#define kUSDScatterInstancesParamAlignmentSeed "alignmentSeed"

// Prototypes
#define kUSDScatterInstancesParamAddPrototypesFromSecondInput "addPrototypesFromSecondInput"
#define kUSDScatterInstancesParamPrototypesRoot "prototypesRoot"
#define kUSDScatterInstancesParamProtoGroupMethod "protoGroupMethod"
#define kUSDScatterInstancesParamProtoGroupMap "protoGroupMap"
#define kUSDScatterInstancesParamProtoGroupPrimvar "protoGroupPrimvar"
#define kUSDScatterInstancesParamProtoGroups "protoGroups"
#define kUSDScatterInstancesProtoGroupStem "protoGroup"
#define kUSDScatterInstancesProtoGroupEntryPrimPattern "primPattern"
#define kUSDScatterInstancesProtoGroupEntryWeight "weight"

// Shading
#define kUSDScatterInstancesParamAssignMaterial "assignMaterial"
#define kUSDScatterInstancesParamMaterialPath "materialPath"
#define kUSDScatterInstancesParamMaterialPurpose "materialPurpose"
#define kUSDScatterInstancesParamMaterialStrength "materialStrength"
#define kUSDScatterInstancesParamRandomPrimvars "randomPrimvars"
#define kUSDScatterInstancesRandomPrimvarStem "randomPrimvar"
#define kUSDScatterInstancesRandomPrimvarEntryName "name"
#define kUSDScatterInstancesRandomPrimvarEntryType "type"
#define kUSDScatterInstancesRandomPrimvarEntryMin "min"
#define kUSDScatterInstancesRandomPrimvarEntryMax "max"
#define kUSDScatterInstancesParamPrimvarSeed "primvarSeed"

NATRON_NAMESPACE_ENTER

struct GeoImageSampler;

enum USDScatterInstancesUpAxisEnum {
    eUSDScatterInstancesUpAxisX = 0,
    eUSDScatterInstancesUpAxisY,
    eUSDScatterInstancesUpAxisZ,
};

enum USDScatterInstancesAnimationEnum {
    eUSDScatterInstancesAnimationNone = 0,
    eUSDScatterInstancesAnimationRigid,
    eUSDScatterInstancesAnimationDeforming,
};

enum USDScatterInstancesTexCoordSourceEnum {
    eUSDScatterInstancesTexCoordGeometry = 0,
    eUSDScatterInstancesTexCoordCameraProjection,
};

enum USDScatterInstancesPointCountEnum {
    eUSDScatterInstancesPointCountNumber = 0,
    eUSDScatterInstancesPointCountDensity,
    eUSDScatterInstancesPointCountFaceCentroids,
};

enum USDScatterInstancesProtoGroupMethodEnum {
    eUSDScatterInstancesProtoGroupWeights = 0,
    eUSDScatterInstancesProtoGroupTextureMaps,
    eUSDScatterInstancesProtoGroupPrimvars,
};

enum USDScatterInstancesMaterialPurposeEnum {
    eUSDScatterInstancesMaterialPurposeAll = 0,
    eUSDScatterInstancesMaterialPurposeFull,
    eUSDScatterInstancesMaterialPurposePreview,
};

enum USDScatterInstancesMaterialStrengthEnum {
    eUSDScatterInstancesMaterialStrengthWeaker = 0,
    eUSDScatterInstancesMaterialStrengthStronger,
};

enum USDScatterInstancesRandomPrimvarTypeEnum {
    eUSDScatterInstancesRandomPrimvarFloat = 0,
    eUSDScatterInstancesRandomPrimvarInt,
    eUSDScatterInstancesRandomPrimvarColor,
    eUSDScatterInstancesRandomPrimvarVector,
};

/**
 * @brief Scatters instances of prototype prims over the meshes of its scene and authors them as a
 * point instancer: points placed by count, density or face centroids, thinned by slope, occlusion,
 * camera and proximity masks, and given orientation, spin, scale, offset, a prototype and random
 * primvars per instance.
 **/
class USDScatterInstances
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
        InputSpec { .label = "Prototypes", .kind = eDataKindScene, .optional = true },
        InputSpec { .label = "Density Map", .optional = true },
        InputSpec { .label = "Scale Map", .optional = true },
        InputSpec { .label = "Peak Map", .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDSCATTERINSTANCES,
        .label = "USDScatterInstances",
        .description = "Scatter instances of prototype prims over the meshes of the scene, authored as a point instancer.",
        .grouping = PLUGIN_GROUP_USD_PRIMS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDScatterInstances.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDScatterInstances(node);
    }

    explicit USDScatterInstances(NodePtr node);

    virtual ~USDScatterInstances();

    static RepeatedBlockSpec protoGroupSpec();
    static RepeatedBlockSpec randomPrimvarSpec();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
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

    void updateVisibility();

    // The project format's width over height, which the camera's frame is fitted to.
    double getFormatAspect() const;

    // Where the second input's prototypes are grafted.
    std::string getPrototypesRoot() const;

    /**
     * @brief The luminance of the map a Texture Map knob names, at time: the image of the node at
     * an input when the value reads "Input N", else the image file at that path. Fails with
     * *errorMessage naming the knob for an empty value, an unconnected input or a file that cannot
     * be read.
     **/
    bool fetchMap(const std::string& value,
                  const std::string& knobLabel,
                  double time,
                  ViewIdx view,
                  GeoImageSampler* map,
                  std::string* errorMessage) const;

    // The match cache of the prototype group in block (from 1), which lives as long as the node.
    PrimPatternCache* protoGroupMatches(int block);

    KnobIPtr knobNamed(const char* name) const;
    bool boolValue(const char* name) const;
    int intValue(const char* name) const;
    double doubleValue(const char* name,
                       double time) const;
    std::string stringValue(const char* name) const;

    KnobStringWPtr _primPath;
    PrimSelector _primPattern;
    PrimSelector _pointsMaskPrims;
    PrimSelector _objectsMaskPrims;
    NativeKnobRepeat _protoGroups;
    NativeKnobRepeat _randomPrimvars;
    PrimPatternCache _meshMatches;
    PrimPatternCache _pointsMatches;
    PrimPatternCache _objectsMatches;
    std::mutex _protoGroupMatchesMutex;
    std::deque<PrimPatternCache> _protoGroupMatches;
    // Mutable for mapSceneInputReach(), which reads what the last graft of a context named.
    mutable SceneGraftMemo _graftMemo;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDScatterInstances_h
