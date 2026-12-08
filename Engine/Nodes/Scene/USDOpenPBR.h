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

#ifndef Engine_Nodes_Scene_USDOpenPBR_h
#define Engine_Nodes_Scene_USDOpenPBR_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDOPENPBR "USDOpenPBR"

// The node id of the MaterialX surface the node authors.
#define kUSDOpenPBRNodeDef "ND_open_pbr_surface_surfaceshader"

#define kUSDOpenPBRParamUseAlpha "useAlpha"

// The script name of an input's value knob is the input's own name (base_color); its texture file
// knob and, for a colour input, its colourspace menu append these.
#define kUSDOpenPBRTextureSuffix "_texture"
#define kUSDOpenPBRColorSpaceSuffix "_colorspace"

// The optional image inputs, each driving the surface input of the same name through a live texture.
#define kUSDOpenPBRInputBaseColor 0
#define kUSDOpenPBRInputBaseMetalness 1
#define kUSDOpenPBRInputSpecularRoughness 2
#define kUSDOpenPBRInputGeometryNormal 3
#define kUSDOpenPBRInputCoatWeight 4
#define kUSDOpenPBRInputGeometryCoatNormal 5
#define kUSDOpenPBRInputEmissionColor 6
#define kUSDOpenPBRInputGeometryOpacity 7
#define kUSDOpenPBRInputCount 8

#define kUSDOpenPBRSurfaceInputCount 41

NATRON_NAMESPACE_ENTER

struct LiveTextureSource;
typedef std::vector<LiveTextureSource> LiveTextureSourceList;
struct SceneLayerEdit;

enum USDOpenPBRValueTypeEnum {
    eUSDOpenPBRValueTypeFloat,
    eUSDOpenPBRValueTypeColor3,
    eUSDOpenPBRValueTypeVector3,
    eUSDOpenPBRValueTypeBoolean
};

/**
 * @brief One input of the open_pbr_surface nodedef, as the node's knob for it is made: its name,
 * MaterialX type, default and uifolder, the knob's range, and its tooltip. An input whose nodedef
 * default is a geometric property (fromGeometry) has no value default: its knob holds zero, which
 * leaves the input unauthored so the renderer takes the geometry's.
 **/
struct USDOpenPBRInputSpec {
    const char* name;
    USDOpenPBRValueTypeEnum type;
    double value[3];
    bool fromGeometry;
    const char* folder;
    double minimum;
    double maximum;
    double displayMinimum;
    double displayMaximum;
    const char* hint;
};

// In the nodedef's order.
extern const USDOpenPBRInputSpec kUSDOpenPBRInputSpecs[kUSDOpenPBRSurfaceInputCount];

/**
 * @brief Authors one OpenPBR material at its prim path (the node's name under the root by default),
 * as a scene source a geometry node binds by taking it on its Material input. The material's
 * MaterialX surface (outputs:mtlx:surface) is an ND_open_pbr_surface_surfaceshader whose inputs
 * are the node's knobs, authored only where they differ from the nodedef's defaults. Every input but
 * Thin Walled has a texture file read at the prims' st texture coordinates, and eight have image
 * inputs that drive them live, winning over the file. A UsdPreviewSurface approximating the material
 * sits on the universal surface output for readers that take no MaterialX.
 **/
class USDOpenPBR
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[kUSDOpenPBRInputCount] = {
        InputSpec { .label = "Base Color", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Base Metalness", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Specular Roughness", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Geometry Normal", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Coat Weight", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Geometry Coat Normal", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Emission Color", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Geometry Opacity", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDOPENPBR,
        .label = "USDOpenPBR",
        .description = "Author an OpenPBR material for quick lookdev: every input of the OpenPBR surface as a control, "
                       "each but Thin Walled optionally from a texture file, and eight image inputs that drive Base "
                       "Color, Base Metalness, Specular Roughness, Geometry Normal, Coat Weight, Geometry Coat Normal, "
                       "Emission Color and Geometry Opacity live. Connect it to the Material input of a geometry node, "
                       "which places the material under its own prim and binds itself to it. The material is authored "
                       "as MaterialX, with a UsdPreviewSurface approximation for applications that read no MaterialX. "
                       "Colours are in the project working space and written unchanged. For layered or procedural "
                       "shading, use USDMaterialBuilder.",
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
        return new USDOpenPBR(node);
    }

    explicit USDOpenPBR(NodePtr node);

    virtual ~USDOpenPBR();

private:
    struct Knobs;

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual void onInputSourceDeleted(int inputNo,
                                      const std::string& sourceName) OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    // Authors the material into edit's layer, the image inputs from liveTextures (one per input,
    // with an empty node name for one not connected).
    bool authorLayer(const SceneLayerEdit& edit,
                     const LiveTextureSourceList& liveTextures,
                     std::string* errorMessage) const;

    std::unique_ptr<Knobs> _knobs;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDOpenPBR_h
