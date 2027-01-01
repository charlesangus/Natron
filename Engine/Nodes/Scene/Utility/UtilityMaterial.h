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

#ifndef Engine_Nodes_Scene_Utility_UtilityMaterial_h
#define Engine_Nodes_Scene_Utility_UtilityMaterial_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/sceneIndex.h>

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief One UsdUVTexture read, with the UsdTransform2d and UsdPrimvarReader_float2 before it.
 **/
struct UtilityTextureRef {
    // The values of Kernels/UtilityTypes.slang's kWrap constants, and useMetadata, which the loaded
    // image resolves to one of them before a kernel sees it.
    enum Wrap {
        eWrapBlack,
        eWrapClamp,
        eWrapRepeat,
        eWrapMirror,
        eWrapUseMetadata,
    };

    enum ColorSpace {
        eColorSpaceAuto,
        eColorSpaceRaw,
        eColorSpaceSRGB,
    };

    // The resolved path or URI; empty when no file is authored. May hold <UDIM>.
    std::string asset;
    PXR_NS::GfVec4f scale = PXR_NS::GfVec4f(1.f);
    PXR_NS::GfVec4f bias = PXR_NS::GfVec4f(0.f);
    PXR_NS::GfVec4f fallback = PXR_NS::GfVec4f(0.f, 0.f, 0.f, 1.f);
    PXR_NS::GfVec2f uvScale = PXR_NS::GfVec2f(1.f);
    PXR_NS::GfVec2f uvTranslation = PXR_NS::GfVec2f(0.f);
    float uvRotationDegrees = 0.f;
    Wrap wrapS = eWrapUseMetadata;
    Wrap wrapT = eWrapUseMetadata;
    ColorSpace colorSpace = eColorSpaceAuto;
    // The channel the output starts at: 0 for r, rgb and rgba, 1 for g, and so on.
    int firstChannel = 0;
    std::string primvar = "st";
};

/**
 * @brief The inputs of natronProject3D.glslfx, the surface USDProject3D authors.
 **/
struct UtilityProjection {
    PXR_NS::GfMatrix4d worldToProjector = PXR_NS::GfMatrix4d(1.);
    PXR_NS::GfMatrix4d geometryFrame = PXR_NS::GfMatrix4d(1.);
    PXR_NS::GfVec4f plateTransform = PXR_NS::GfVec4f(1.f, 1.f, 0.f, 0.f);
    PXR_NS::GfVec4f projectorOrigin = PXR_NS::GfVec4f(0.f, 0.f, 0.f, 1.f);
    int projectionSpace = 0;
    int projectOn = 0;
    int crop = 1;
    int clip = 0;
    int outside = 0;
    // Into UtilityMaterialDesc::textureRefs, -1 without a plate.
    int plate = -1;
};

/**
 * @brief What a volume is drawn with: the density, colour and emission inputs of natronVolume.glslfx,
 * the volume shader USDVolumeMaterial gives Storm. The volume's extinction is its density field x
 * density, it scatters color, and it emits emissionStrength x its emission field x emissionColor
 * per unit length, or emissionStrength x the ramp's colour at the field.
 **/
struct UtilityVolumeMaterialDesc {
    float density = 1.f;
    PXR_NS::GfVec3f color = PXR_NS::GfVec3f(0.5f);
    float emissionStrength = 0.f;
    PXR_NS::GfVec3f emissionColor = PXR_NS::GfVec3f(1.f);
    // The Henyey-Greenstein asymmetry of the scattering, 0 for the isotropic phase.
    float anisotropy = 0.f;
    // Black, the default, leaves the extinction grey; otherwise the colour the volume lets through where it absorbs.
    PXR_NS::GfVec3f absorptionColor = PXR_NS::GfVec3f(0.f);
    // With useEmissionRamp, the emission colour is the ramp's at the emission field's value, its 16 evenly spaced stops
    // spanning emissionRangeMin to emissionRangeMax, and emissionColor is not read.
    bool useEmissionRamp = false;
    float emissionRangeMin = 0.f;
    float emissionRangeMax = 1.f;
    PXR_NS::GfVec3f emissionRamp[16];
    // The names of the volume's field:<name> bindings the density and emission are read from; empty
    // for none, which natronVolume.glslfx reads as 0.
    PXR_NS::TfToken densityField;
    PXR_NS::TfToken emissionField;

    // Whether any emission can come out: an emission field, a strength above 0 and, without the ramp, a colour that is not black.
    bool emits() const;
    // Whether drawing the volume reads its binding of that name.
    bool reads(const PXR_NS::TfToken& binding) const;
};

// A volume field as StormVolumeDefaultMaterial chooses among them.
struct UtilityVolumeFieldInfo {
    PXR_NS::TfToken name;
    // The field's fieldDataType, empty where it is not authored.
    PXR_NS::TfToken dataType;
};

/**
 * @brief The values of the natronVolume.glslfx shader at the network's volume terminal, the file's own
 * defaults where an input is not authored, and the field names the field readers connected to its
 * densityField and emissionField inputs read. Empty when the terminal is not that shader.
 **/
std::optional<UtilityVolumeMaterialDesc> utilityVolumeMaterialFromNetwork(const PXR_NS::HdMaterialNetwork2& network);

/**
 * @brief What a volume with no natronVolume material is drawn with, the material StormVolumeDefaultMaterial
 * binds it to in the viewer: a 0.8 grey of density 1 reading the field chooseField() takes, and when
 * chooseEmissionField() finds one, emission of strength 1 from it in the fire ramp's last colour. With an
 * emission field and no density field, it only glows, at density 0.
 **/
UtilityVolumeMaterialDesc utilityVolumeDefaultMaterial(const std::vector<UtilityVolumeFieldInfo>& fields);

/**
 * @brief A material as the utility renderer shades it: the UsdPreviewSurface subset as constants and
 * texture reads, USDProject3D's projection, or nothing it understands.
 **/
struct UtilityMaterialDesc {
    // The values of Kernels/UtilityTypes.slang's kMaterial kinds.
    enum Kind {
        eKindPreviewSurface,
        eKindUnsupported,
        eKindProject3D,
    };

    // The values of Kernels/UtilityTypes.slang's kSlot constants.
    enum Slot {
        eSlotDiffuseColor,
        eSlotEmissiveColor,
        eSlotSpecularColor,
        eSlotMetallic,
        eSlotRoughness,
        eSlotClearcoat,
        eSlotClearcoatRoughness,
        eSlotOpacity,
        eSlotNormal,
        eSlotIor,
        eSlotCount,
    };

    Kind kind = eKindPreviewSurface;
    PXR_NS::GfVec3f diffuseColor = PXR_NS::GfVec3f(0.18f);
    PXR_NS::GfVec3f emissiveColor = PXR_NS::GfVec3f(0.f);
    PXR_NS::GfVec3f specularColor = PXR_NS::GfVec3f(0.f);
    bool useSpecularWorkflow = false;
    float metallic = 0.f;
    float roughness = 0.5f;
    float clearcoat = 0.f;
    float clearcoatRoughness = 0.01f;
    float opacity = 1.f;
    float opacityThreshold = 0.f;
    float ior = 1.5f;
    // opacityMode "presence": what opacity leaves out is a hole that goes straight through, not glass.
    bool opacityPresence = false;
    // Tangent space, in [-1, 1].
    PXR_NS::GfVec3f normal = PXR_NS::GfVec3f(0.f, 0.f, 1.f);
    // Inputs read from the displayColor and displayOpacity primvars, as for geometry with no material. The
    // input's constant then holds what it reads on geometry without that primvar: the reader's fallback.
    bool diffuseFromDisplayColor = false;
    bool emissiveFromDisplayColor = false;
    bool opacityFromDisplayOpacity = false;
    // Into textureRefs, -1 for the constant.
    int textures[eSlotCount] = { -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
    std::vector<UtilityTextureRef> textureRefs;
    // From the shader at the material's displacement terminal, along the normal in object units. The
    // texture replaces the constant, which is 0 without a terminal. It stays out of textureRefs, which the
    // device binds and uploads, as only the host reads it, at dice time.
    float displacement = 0.f;
    std::optional<UtilityTextureRef> displacementTexture;
    UtilityProjection projection;
    // Why the material is unsupported: the shader ids not understood.
    std::string unsupportedReason;
    // The volume terminal and the nodes upstream of it, with no terminals when the material has no
    // volume. It comes from the glslfx render context before the universal one, as Storm picks, while
    // the surface fields above come from the universal context alone.
    PXR_NS::HdMaterialNetwork2 volumeNetwork;
    // volumeNetwork read; empty when it is not natronVolume.glslfx's.
    std::optional<UtilityVolumeMaterialDesc> volume;

    // What geometry without a material shades as: displayColor and displayOpacity through the
    // UsdPreviewSurface defaults.
    static const UtilityMaterialDesc& fallback();

    // The texture coordinate primvar the textures read.
    std::string stPrimvar() const;
    bool readsTextureCoordinates() const;
};

/**
 * @brief Folds the network from its surface terminal into a material record. Anything outside the
 * UsdPreviewSurface subset or USDProject3D's surface makes it unsupported.
 **/
UtilityMaterialDesc utilityMaterialFromNetwork(const PXR_NS::HdMaterialNetwork2& network);

/**
 * @brief The volume network of the material prim at path in the scene index: its volume terminal from
 * the first of the glslfx and universal render contexts that has one, with the nodes upstream of it.
 * Empty when neither has a volume terminal.
 **/
PXR_NS::HdMaterialNetwork2 utilityVolumeNetwork(const PXR_NS::HdSceneIndexBaseRefPtr& sceneIndex,
                                                const PXR_NS::SdfPath& path);

// Whether a shader node is natronProject3D.glslfx, which has no shader id of its own: Sdr names a
// source-asset node by a hash of its asset path.
bool utilityIsProject3DShader(const PXR_NS::TfToken& nodeTypeId);

/**
 * @brief The material Sprim: hands its record to the UtilityScene each sync.
 **/
class UtilityMaterial : public PXR_NS::HdMaterial {
public:
    explicit UtilityMaterial(const PXR_NS::SdfPath& id);
    virtual ~UtilityMaterial();

    virtual void Sync(PXR_NS::HdSceneDelegate* sceneDelegate,
                      PXR_NS::HdRenderParam* renderParam,
                      PXR_NS::HdDirtyBits* dirtyBits) OVERRIDE;
    virtual PXR_NS::HdDirtyBits GetInitialDirtyBitsMask() const OVERRIDE;
    virtual void Finalize(PXR_NS::HdRenderParam* renderParam) OVERRIDE;

    // The texture coordinate primvar of the last sync, which meshes bound to it read.
    const std::string& stPrimvar() const;

private:
    std::string _stPrimvar = "st";
    // The network the scene holds the record of; a sync that pulls the same one leaves the scene alone.
    PXR_NS::VtValue _resource;
    PXR_NS::HdMaterialNetwork2 _volumeNetwork;
    bool _synced = false;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityMaterial_h
