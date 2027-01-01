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

#ifndef Engine_Nodes_Scene_USDFogBox_h
#define Engine_Nodes_Scene_USDFogBox_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/FogBoxPrimvars.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDFOGBOX "USDFogBox"

#define kUSDFogBoxParamSize "size"
#define kUSDFogBoxParamCenter "center"
#define kUSDFogBoxParamDensity "density"
#define kUSDFogBoxParamNoiseAmplitude "noiseAmplitude"
#define kUSDFogBoxParamNoiseFrequency "noiseFrequency"
#define kUSDFogBoxParamNoiseOctaves "noiseOctaves"
#define kUSDFogBoxParamNoiseOffset "noiseOffset"
#define kUSDFogBoxParamStepSize "stepSize"
#define kUSDFogBoxParamColor "color"
#define kUSDFogBoxParamEmissionStrength "emissionStrength"
#define kUSDFogBoxParamEmissionColor "emissionColor"
#define kUSDFogBoxParamPivot "pivot"

// The children USDFogBox authors under its volume prim.
#define kUSDFogBoxMaterialName "FogMaterial"
#define kUSDFogBoxShaderName "FogVolume"
#define kUSDFogBoxBoundsName "Bounds"

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;

/**
 * @brief Authors a bounded haze: a UsdVolVolume with no field bindings whose extent is the box of
 * Size about Center, its density and noise carried as the FogBoxPrimvars.h constant primvars, bound
 * to a natronVolume.glslfx material of its own for Color and Emission that a downstream material
 * assignment can replace, and a guide-purpose wire box showing the bounds in the viewer.
 **/
class USDFogBox
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDFOGBOX,
        .label = "USDFogBox",
        .description = "Create a scene holding a box of uniform haze for light shafts and atmosphere: a volume prim with "
                       "no grids, bounded by a box of Size about Center, with a Density and optional procedural noise that "
                       "breaks the haze up. The node binds the volume to a volume material of its own for Color and "
                       "Emission; a USDAssignMaterial downstream can bind another. A guide wire box shows the bounds in "
                       "the 3D viewer. Natron Utility renders the haze; the viewer's Storm preview draws only the guide.",
        .grouping = PLUGIN_GROUP_USD_PRIMS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDFogBox.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .primPathKnob = kSceneParamPrimPath,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDFogBox(node);
    }

    explicit USDFogBox(NodePtr node);
    virtual ~USDFogBox();

    // The step size the renderers use for a Step Size of 0: the placed box's diagonal over this.
    static constexpr double kAutoStepDivisions = kFogBoxAutoStepDivisions;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    bool authorLayer(const SceneLayerEdit& edit,
                     const std::string& shaderPath,
                     std::string* errorMessage) const;

    KnobStringWPtr _primPath;
    KnobDoubleWPtr _size;
    KnobDoubleWPtr _center;
    KnobDoubleWPtr _density;
    KnobDoubleWPtr _noiseAmplitude;
    KnobDoubleWPtr _noiseFrequency;
    KnobIntWPtr _noiseOctaves;
    KnobDoubleWPtr _noiseOffset;
    KnobDoubleWPtr _stepSize;
    KnobColorWPtr _color;
    KnobDoubleWPtr _emissionStrength;
    KnobColorWPtr _emissionColor;
    SceneTransformKnobs _transform;
    KnobDoubleWPtr _pivot;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDFogBox_h
