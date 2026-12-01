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

#ifndef Engine_Nodes_Scene_USDBakeTextures_h
#define Engine_Nodes_Scene_USDBakeTextures_h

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
#include "Engine/Nodes/Scene/PrimSelector.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDBAKETEXTURES "USDBakeTextures"

// The same name as Write's file knob, which `NatronRenderer -w <node> <file>` overrides.
#define kUSDBakeTexturesParamFile "filename"
#define kUSDBakeTexturesParamPrimPattern "primPattern"
#define kUSDBakeTexturesParamBakeGrouping "bakeGrouping"
#define kUSDBakeTexturesParamUvPrimvar "uvPrimvar"
#define kUSDBakeTexturesParamResolution "resolution"
#define kUSDBakeTexturesParamPadding "padding"
#define kUSDBakeTexturesParamAmbientOcclusion "ambientOcclusion"
#define kUSDBakeTexturesParamOcclusionSamples "occlusionSamples"
#define kUSDBakeTexturesParamOcclusionDistance "occlusionDistance"
#define kUSDBakeTexturesParamOcclusionScope "occlusionScope"
#define kUSDBakeTexturesParamNormal "normal"
#define kUSDBakeTexturesParamNormalSpace "normalSpace"
#define kUSDBakeTexturesParamFrameRange "frameRange"
#define kUSDBakeTexturesParamFirstFrame "firstFrame"
#define kUSDBakeTexturesParamLastFrame "lastFrame"

NATRON_NAMESPACE_ENTER

/**
 * @brief Bakes the look of the materials bound to the meshes of its input scene that Prim Pattern
 * selects into UDIM texture files, one half-float OpenEXR file per channel, UDIM tile and frame,
 * laid out by the meshes' UV Primvar. Each channel is a toggle named after the UsdPreviewSurface
 * input it bakes, plus Ambient Occlusion and Normal, which are computed from the meshes. The file
 * names come from Filename, with <UDIM> for the tile number and a frame token such as ####. Each
 * group of Bake Grouping, a mesh or a material, bakes its own files, in the folder <group> names
 * (MaterialBake::groupPathPatterns()), and <channel> names the channel (MaterialBake::purposePath()).
 *
 * Render, the render queue and `NatronRenderer -w` run it as a single render that bakes every frame
 * of the range on the render thread, which an abort stops between and within meshes. Its output is
 * its input, unchanged.
 **/
class USDBakeTextures
    : public NativeEffectBase {
public:
    enum BakeGroupingEnum {
        eBakeGroupingPerMesh = 0,
        eBakeGroupingPerMaterial
    };

    enum OcclusionScopeEnum {
        eOcclusionScopeScene = 0,
        eOcclusionScopeSelf
    };

    enum NormalSpaceEnum {
        eNormalSpaceTangent = 0,
        eNormalSpaceObject,
        eNormalSpaceWorld
    };

    enum FrameRangeEnum {
        eFrameRangeProject = 0,
        eFrameRangeManual
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDBAKETEXTURES,
        .label = "USDBakeTextures",
        .description = "Bake the look of the materials bound to the meshes Prim Pattern selects into UDIM texture "
                       "files, one OpenEXR file per channel, tile and frame, laid out by the meshes' UV Primvar. "
                       "Each channel is a toggle; Ambient Occlusion and Normal are computed from the meshes.",
        .grouping = PLUGIN_GROUP_USD_MATERIALS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDBakeTextures.png",
        .isWriter = true,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        .primPathKnob = kUSDBakeTexturesParamPrimPattern,
        .primPathKnobTakesPattern = true,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDBakeTextures(node);
    }

    explicit USDBakeTextures(NodePtr node);

    virtual ~USDBakeTextures();

    // The material channels a toggle of its own bakes, which are also the toggles' script names.
    static const std::vector<std::string>& materialChannels() WARN_UNUSED_RETURN;

    virtual bool writesFrameRangeAtOnce() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    /**
     * @brief Bakes every frame of [firstFrame, lastFrame] in turn. Once the render is aborted it
     * stops, keeping the files already written, and returns eStatusOK with no message.
     **/
    virtual StatusEnum writeFrameRange(int firstFrame,
                                       int lastFrame,
                                       ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void getFrameRange(double* first,
                               double* last) OVERRIDE FINAL;
    virtual bool dependsOnProjectFrameRange() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void refreshKnobStates();

    KnobOutputFileWPtr _filename;
    PrimSelector _primPattern;
    KnobChoiceWPtr _bakeGrouping;
    KnobStringWPtr _uvPrimvar;
    KnobIntWPtr _resolution;
    KnobIntWPtr _padding;
    std::vector<KnobBoolWPtr> _channels;
    KnobBoolWPtr _ambientOcclusion;
    KnobIntWPtr _occlusionSamples;
    KnobDoubleWPtr _occlusionDistance;
    KnobChoiceWPtr _occlusionScope;
    KnobBoolWPtr _normal;
    KnobChoiceWPtr _normalSpace;
    KnobChoiceWPtr _frameRange;
    KnobIntWPtr _firstFrame;
    KnobIntWPtr _lastFrame;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDBakeTextures_h
