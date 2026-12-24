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

#ifndef Engine_Nodes_Scene_SceneOverlayBindings_h
#define Engine_Nodes_Scene_SceneOverlayBindings_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A node image that reaches geometry through a live texture: projected onto it through a
 * camera (USDProject3D) or read at a texture coordinate primvar (any UsdUVTexture on a natron://
 * URI, such as USDPreviewSurface's). What an overlay of the image needs to map its points onto
 * the surfaces showing it.
 **/
struct SceneOverlayBinding {
    enum KindEnum {
        eKindProjection = 0,
        eKindUv
    };

    KindEnum kind = eKindProjection;

    // The node whose image the texture shows, null when it was deleted, and its name.
    NodeWPtr source;
    std::string sourceName;
    // The scene node that authored the texture, and its input the image is connected to (-1 when
    // not recorded). When one image feeds several consumers under one URI, the first one recorded.
    NodeWPtr consumer;
    int inputNb = -1;

    PXR_NS::SdfPath material;
    PXR_NS::SdfPath texture;
    // The meshes the material is bound to (all purposes), in stage order.
    std::vector<PXR_NS::SdfPath> prims;

    // eKindUv: the float2 primvar the texture reads, 0 to 1 across the image's format.
    std::string primvar;

    // eKindProjection, from the Storm surface and what USDProject3D records beside it. cameraPath
    // names the camera in the Camera input's scene, or on this stage when cameraOnStage (a camera
    // path deferred until the scene is composed).
    std::string cameraPath;
    bool cameraOnStage = false;
    HydraRender::FitModeEnum fitMode = HydraRender::eFitModeFill;
    bool held = false;
    double holdFrame = 0.;
    // USDProject3D::ProjectOnEnum and ProjectionSpaceEnum.
    int projectOn = 0;
    int projectionSpace = 0;
    bool clipNearFar = false;
    bool crop = true;
    // In geometry space, the constant matrix primvar placing each prim (SceneGeometryProjection).
    std::string framePrimvar;
    // At the listed time. projectorResolved is false while a camera on the stage is unresolved,
    // whose projector is the zero matrix.
    PXR_NS::GfMatrix4d worldToProjector { 0. };
    PXR_NS::GfVec4f projectorOrigin { 0.f, 0.f, 0.f, 1.f };
    // Scale u, scale v, offset u, offset v: the format's frame coordinates to the texture's.
    PXR_NS::GfVec4f plateTransform { 1.f, 1.f, 0.f, 0.f };
    bool projectorResolved = false;
};

typedef std::vector<SceneOverlayBinding> SceneOverlayBindingList;

namespace SceneOverlayBindings {
/**
 * @brief Every binding of a live texture payload records to the meshes of stage, which composes
 * payload (SceneQueryPool, SceneStage), at time. Matched by URI against the payload's records, so
 * a scene without live textures returns at once without traversing the stage. One binding per
 * material, image and kind; a material bound to nothing is listed with no prims.
 **/
SceneOverlayBindingList list(const ScenePayload& payload,
                             const PXR_NS::UsdStageRefPtr& stage,
                             PXR_NS::UsdTimeCode time);

/**
 * @brief The same on a stage borrowed from SceneQueryPool with loadSet, whose deferred projection
 * cameras are resolved. Empty with *errorMessage set when no stage can be composed.
 **/
SceneOverlayBindingList list(const ScenePayload& payload,
                             const SceneLoadSetPtr& loadSet,
                             PXR_NS::UsdTimeCode time,
                             std::string* errorMessage);
} // namespace SceneOverlayBindings

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneOverlayBindings_h
