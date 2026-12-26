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

#ifndef Engine_Nodes_Scene_USDLensDistortion_h
#define Engine_Nodes_Scene_USDLensDistortion_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneLensKnobs.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDLENSDISTORTION "USDLensDistortion"

#define kUSDLensDistortionParamPrimPattern "primPattern"
#define kUSDLensDistortionParamLensName "lensName"
#define kUSDLensDistortionParamAddToLenses "addToLenses"
#define kUSDLensDistortionParamSourceNode "sourceNode"
#define kUSDLensDistortionSourceNodeNone ":none"
#define kUSDLensDistortionParamCopyFromLensDistortion "copyFromLensDistortion"
#define kUSDLensDistortionParamMapType "mapType"
#define kUSDLensDistortionParamIDistortScale "idistortScale"
#define kUSDLensDistortionParamUndistortMapFile "undistortMapFile"
#define kUSDLensDistortionParamRedistortMapFile "redistortMapFile"

#define kUSDLensDistortionInputScene 0
#define kUSDLensDistortionInputUndistortMap 1
#define kUSDLensDistortionInputRedistortMap 2

NATRON_NAMESPACE_ENTER

/**
 * @brief Authors a lens on every camera a prim pattern selects in its input scene: a NatronLens
 * child named Lens Name, from the shared lens knobs, added to the camera's natron:lenses after the
 * targets the input gives it (Append) or as its only target (Replace). Matches that are not
 * cameras are skipped; a pattern that matches no prim passes the scene through and sets a node
 * warning. Copy From LensDistortion fills the lens knobs, keys included, from a LensDistortion
 * node of the same group.
 *
 * Each map direction comes from its image input, authored as a natron:// live image, or else from
 * its file knob; Model None authors a lens with maps only.
 **/
class USDLensDistortion
    : public NativeEffectBase {
public:
    enum AddToLensesEnum {
        eAddToLensesAppend = 0,
        eAddToLensesReplace
    };

    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene },
        InputSpec { .label = "Undistort Map", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
        InputSpec { .label = "Redistort Map", .kind = eDataKindImage, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDLENSDISTORTION,
        .label = "USDLensDistortion",
        .description = "Author a lens distortion on the cameras a pattern selects (a USD path expression: paths with * "
                       "and ? wildcards, // for any depth, set operators) in the input scene. Each camera gets a lens "
                       "prim named Lens Name, which nodes rendering through the camera can apply. Append adds it after "
                       "the lenses the camera already lists; Replace makes it the only one. Prims that are not cameras "
                       "are left alone. The lens may also carry an undistort and a redistort map, each from its image "
                       "input or else from its file; with Model None the maps alone describe the lens.",
        .grouping = PLUGIN_GROUP_USD_CAMERAS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDCamera.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
        .primPathKnob = kUSDLensDistortionParamPrimPattern,
        .primPathKnobTakesPattern = true,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDLensDistortion(node);
    }

    explicit USDLensDistortion(NodePtr node);

    virtual ~USDLensDistortion();

    virtual void purgeCaches() OVERRIDE FINAL;

private:
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// Shows IDistort Scale only for IDistort maps.
    void updateMapVisibility();

    /// Lists the LensDistortion nodes of this node's group in Source Node, keeping the pick when it is still listed.
    void refreshSourceMenu();

    /// Copies the model and the table's knobs, values and keys, from the chosen LensDistortion in one undo step.
    void copyFromSourceNode();

    PrimSelector _primPattern;
    KnobChoiceWPtr _sourceNode;
    KnobButtonWPtr _copyFromLensDistortion;
    KnobStringWPtr _lensName;
    KnobChoiceWPtr _addToLenses;
    SceneLensKnobs _lens;
    KnobChoiceWPtr _mapType;
    KnobDoubleWPtr _idistortScale;
    KnobFileWPtr _undistortMapFile;
    KnobFileWPtr _redistortMapFile;
    PrimPatternCache _matches;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDLensDistortion_h
