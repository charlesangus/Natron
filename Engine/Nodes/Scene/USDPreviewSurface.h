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

#ifndef Engine_Nodes_Scene_USDPreviewSurface_h
#define Engine_Nodes_Scene_USDPreviewSurface_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDPREVIEWSURFACE "USDPreviewSurface"

#define kUSDPreviewSurfaceParamDiffuseColor "diffuseColor"
#define kUSDPreviewSurfaceParamDiffuseTexture "diffuseTexture"
#define kUSDPreviewSurfaceParamMetallic "metallic"
#define kUSDPreviewSurfaceParamMetallicTexture "metallicTexture"
#define kUSDPreviewSurfaceParamRoughness "roughness"
#define kUSDPreviewSurfaceParamRoughnessTexture "roughnessTexture"
#define kUSDPreviewSurfaceParamEmissiveColor "emissiveColor"
#define kUSDPreviewSurfaceParamEmissiveTexture "emissiveTexture"
#define kUSDPreviewSurfaceParamUseSpecularWorkflow "useSpecularWorkflow"
#define kUSDPreviewSurfaceParamSpecularColor "specularColor"
#define kUSDPreviewSurfaceParamClearcoat "clearcoat"
#define kUSDPreviewSurfaceParamClearcoatRoughness "clearcoatRoughness"
#define kUSDPreviewSurfaceParamOpacity "opacity"
#define kUSDPreviewSurfaceParamOpacityMode "opacityMode"
#define kUSDPreviewSurfaceParamOpacityThreshold "opacityThreshold"
#define kUSDPreviewSurfaceParamIor "ior"
#define kUSDPreviewSurfaceParamOcclusion "occlusion"
#define kUSDPreviewSurfaceParamDisplacement "displacement"
#define kUSDPreviewSurfaceParamDisplacementTexture "displacementTexture"
#define kUSDPreviewSurfaceParamUseAlpha "useAlpha"
#define kUSDPreviewSurfaceParamDiffuseMultiplyByPrimvar "diffuseMultiplyByPrimvar"
#define kUSDPreviewSurfaceParamDiffusePrimvar "diffusePrimvar"
#define kUSDPreviewSurfaceParamEmissiveMultiplyByPrimvar "emissiveMultiplyByPrimvar"
#define kUSDPreviewSurfaceParamEmissivePrimvar "emissivePrimvar"

// The optional image inputs, each driving the surface input of the same name through a live texture.
#define kUSDPreviewSurfaceInputDiffuseColor 0
#define kUSDPreviewSurfaceInputRoughness 1
#define kUSDPreviewSurfaceInputMetallic 2
#define kUSDPreviewSurfaceInputNormal 3
#define kUSDPreviewSurfaceInputEmissiveColor 4
#define kUSDPreviewSurfaceInputDisplacement 5
#define kUSDPreviewSurfaceInputCount 6

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;
struct LiveTextureSource;
typedef std::vector<LiveTextureSource> LiveTextureSourceList;

/**
 * @brief Authors a UsdPreviewSurface material at its prim path (the node's name under the root by
 * default), as a scene source. A geometry node binds it by taking it on its Material input, which
 * grafts it under the geometry's prim (SceneNodeAuthoring::graftMaterialInput). Every knob sets the
 * surface input of its name. Diffuse Color, Metallic, Roughness and Emissive Color each have a
 * texture file that, when set, drives the input from a UsdUVTexture read through the "st" primvar
 * instead. Colours
 * are in the project working space and written unchanged. A texture path that does not resolve
 * is authored anyway, with a node warning naming it.
 *
 * The surface is lit only by the scene's own lights (and a renderer's optional headlight): with
 * none, only Emissive Color shows. USDEmissiveMaterial is the unlit material for images on cards.
 *
 * Optional image inputs (Diffuse Color, Roughness, Metallic, Normal, Emissive Color) drive the
 * same surface inputs, and Normal the surface's normal, from the image of the node connected,
 * live: the texture file is a natron:// URI (LiveTextureStore) per frame, or one for an image
 * that does not change over time, which consumers render before Hydra reads it. A connected
 * input wins over the texture file.
 **/
class USDPreviewSurface
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[kUSDPreviewSurfaceInputCount] = {
        InputSpec { .label = "Diffuse Color", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Roughness", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Metallic", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Normal", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Emissive Color", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Displacement", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDPREVIEWSURFACE,
        .label = "USDPreviewSurface",
        .description = "Author a UsdPreviewSurface material: diffuse colour, metallic, roughness and emissive colour, each "
                       "optionally from a texture file, and the specular workflow, clearcoat, opacity, index of "
                       "refraction, occlusion and displacement. Metallic 1 with Roughness 0 is a mirror; Opacity below 1 "
                       "with an IOR other than 1 is glass. Connect it to the Material input of a geometry node, which "
                       "places the material under its own prim and binds itself to it. Colours are in the project "
                       "working space and written unchanged. An image connected to an input of the same name drives "
                       "it instead, live and animated with no file on disk; the Normal input takes a tangent-space "
                       "normal map encoded in 0..1. For an unlit image on a card or a projection, use "
                       "USDEmissiveMaterial.",
        .grouping = PLUGIN_GROUP_USD_MATERIALS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDPreviewSurface.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        .primPathKnob = kSceneParamPrimPath,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDPreviewSurface(node);
    }

    explicit USDPreviewSurface(NodePtr node);

    virtual ~USDPreviewSurface();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual void onInputSourceDeleted(int inputNo,
                                      const std::string& sourceName) OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // The path a texture file knob holds, anchored (SceneNodeAuthoring::getAnchoredFilePath), empty for none.
    static std::string getTexturePath(const KnobFilePtr& knob);

    // Authors the material into edit's layer, the image inputs from liveTextures (one per input,
    // a null node for one not connected).
    bool authorLayer(const SceneLayerEdit& edit,
                     const LiveTextureSourceList& liveTextures,
                     std::string* errorMessage) const;

    KnobStringWPtr _primPath;
    KnobColorWPtr _diffuseColor;
    KnobFileWPtr _diffuseTexture;
    KnobDoubleWPtr _metallic;
    KnobFileWPtr _metallicTexture;
    KnobDoubleWPtr _roughness;
    KnobFileWPtr _roughnessTexture;
    KnobColorWPtr _emissiveColor;
    KnobFileWPtr _emissiveTexture;
    KnobBoolWPtr _useSpecularWorkflow;
    KnobColorWPtr _specularColor;
    KnobDoubleWPtr _clearcoat;
    KnobDoubleWPtr _clearcoatRoughness;
    KnobDoubleWPtr _opacity;
    KnobChoiceWPtr _opacityMode;
    KnobDoubleWPtr _opacityThreshold;
    KnobDoubleWPtr _ior;
    KnobDoubleWPtr _occlusion;
    KnobDoubleWPtr _displacement;
    KnobFileWPtr _displacementTexture;
    KnobBoolWPtr _useAlpha;
    KnobBoolWPtr _diffuseMultiplyByPrimvar;
    KnobStringWPtr _diffusePrimvar;
    KnobBoolWPtr _emissiveMultiplyByPrimvar;
    KnobStringWPtr _emissivePrimvar;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDPreviewSurface_h
