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

#ifndef Engine_Nodes_Scene_ComponentThumbnailScene_h
#define Engine_Nodes_Scene_ComponentThumbnailScene_h

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <functional>
#include <string>

#include <QString>
#include <QStringList>

#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace ComponentThumbnail {
// The scope the default lights are defined under, and their names in it.
extern const char* const kRigPath;
extern const char* const kRigFillName;
extern const char* const kRigKeyName;
// The vertical field of view, in degrees, of the camera fitted to the component.
extern const double kFittedFieldOfView;

struct SceneSettings {
    // The component's top file, already written.
    QString topPath;
    // The frame shown, and the project's frame rate it is turned into a time code of the scene with.
    double frame = 0.;
    double framesPerSecond = 24.;
    // fitFrustum()'s yaw, pitch and padding for the fitted camera.
    double yawDeg = 35.;
    double pitchDeg = 20.;
    double padding = 0.1;
    int width = 512;
    int height = 512;
    // A camera prim path of the composed scene to render through; empty for the fitted camera.
    std::string camera;
    bool defaultLights = true;
    // Whatever the Thumbnail Scene input adds: a backdrop, lights, cameras.
    ScenePayload extraScene;
    // Whether to stop building; called on the thread building the scene.
    std::function<bool()> aborted;
};

struct Scene {
    /**
     * @brief The layers of the scene: extraScene's, under a layer defining /<default prim of the
     * top file> as a reference to it, with the stage metadata of the top file, and the default
     * lights' layer on top when they are on.
     **/
    ScenePayload payload;
    // A stage composing payload, every payload loaded.
    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdTimeCode time;
    // The component's root prim on stage.
    PXR_NS::SdfPath rootPath;
    // The component's world bounds at time, render and default purposes.
    PXR_NS::GfRange3d bounds;
    // The settings' camera when it is renderable, empty for the fitted camera.
    PXR_NS::SdfPath camera;
    // The fitted camera, or the frustum of camera conformed to width / height as
    // HydraRender::eFitModeExpand conforms it.
    PXR_NS::GfFrustum frustum;
};

/**
 * @brief Builds the scene an automatic thumbnail renders the component written at
 * settings.topPath in, as USDReference would load it, its default variant selections included,
 * with every payload loaded. Returns false, adding to warnings why nothing can be rendered, when
 * the top file cannot be read, the component has nothing to frame at the frame, or a set camera
 * is not renderable; out holds as much of the scene as was built. Returns false with no warning
 * when settings.aborted stops it.
 **/
bool buildScene(const SceneSettings& settings,
                Scene* out,
                QStringList* warnings);
} // namespace ComponentThumbnail

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_ComponentThumbnailScene_h
