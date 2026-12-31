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

#ifndef Engine_Nodes_Scene_USDFrustumCull_h
#define Engine_Nodes_Scene_USDFrustumCull_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/PrimSelector.h"

#define PLUGINID_NATRON_USDFRUSTUMCULL "USDFrustumCull"

#define kUSDFrustumCullParamPointInstancers "pointInstancers"
#define kUSDFrustumCullParamCameraPath "cameraPath"
#define kUSDFrustumCullParamPadding "padding"
#define kUSDFrustumCullParamBackOffset "backOffset"
#define kUSDFrustumCullParamLimitDistance "limitDistance"
#define kUSDFrustumCullParamMinDistance "minDistance"
#define kUSDFrustumCullParamMaxDistance "maxDistance"

NATRON_NAMESPACE_ENTER

/**
 * @brief Hides the instances of point instancers that the scene's camera does not see, by adding
 * their ids to each instancer's invisibleIds.
 **/
class USDFrustumCull
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scene", .kind = eDataKindScene, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDFRUSTUMCULL,
        .label = "USDFrustumCull",
        .description = "Hide the instances of point instancers that lie outside a camera's view, or beyond a distance from it.",
        .grouping = PLUGIN_GROUP_USD_EDIT,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDFrustumCull.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDFrustumCull(node);
    }

    explicit USDFrustumCull(NodePtr node);

    virtual ~USDFrustumCull();

private:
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

    void updateVisibility();

    // The project format's width over height, which the camera's frame is fitted to.
    double getFormatAspect() const;

    PrimSelector _pointInstancers;
    KnobStringWPtr _cameraPath;
    KnobDoubleWPtr _padding;
    KnobDoubleWPtr _backOffset;
    KnobChoiceWPtr _limitDistance;
    KnobDoubleWPtr _minDistance;
    KnobDoubleWPtr _maxDistance;
    PrimPatternCache _matches;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDFrustumCull_h
