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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "GeoCameraProjection.h"

#include <functional>

#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

namespace GeoCameraProjection {
namespace {
    typedef std::function<bool(const PXR_NS::UsdStageRefPtr& stage,
                               const PXR_NS::SdfPath& path,
                               PXR_NS::UsdTimeCode time,
                               HydraRender::FitModeEnum fit)>
        CameraBody;

    bool
    withCamera(const ScenePayload& scene,
               const std::string& cameraPath,
               double frame,
               double framesPerSecond,
               int fitMode,
               std::string* usedPath,
               std::string* errorMessage,
               const SceneLoadSetPtr& loadSet,
               const std::function<bool()>& aborted,
               const CameraBody& body)
    {
        if (scene.isEmpty()) {
            *errorMessage = "The camera input holds no scene.";

            return false;
        }
        const SceneLoadSetPtr cameraLoadSet = cameraPath.empty() ? loadSet : SceneLoadSet::withPaths(loadSet, std::vector<std::string>(1, cameraPath));
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(scene, cameraLoadSet, errorMessage, aborted);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (errorMessage->empty() && !lease.wasAborted()) {
                *errorMessage = "USD could not compose the camera scene.";
            }

            return false;
        }
        std::string path = cameraPath;
        if (path.empty()) {
            const std::vector<PXR_NS::SdfPath> cameras = HydraRender::cameraPaths(stage);
            if (cameras.empty()) {
                *errorMessage = "The camera input has no camera to project through.";

                return false;
            }
            path = cameras.front().GetString();
        }
        if (!PXR_NS::SdfPath::IsValidPathString(path)) {
            *errorMessage = "\"" + path + "\" is not a valid prim path.";

            return false;
        }
        const HydraRender::FitModeEnum fit = (fitMode >= (int)HydraRender::eFitModeFill) && (fitMode <= (int)HydraRender::eFitModeVertical)
            ? (HydraRender::FitModeEnum)fitMode
            : HydraRender::eFitModeFill;
        const PXR_NS::UsdTimeCode time(SceneOps::frameToTimeCode(scene, frame, framesPerSecond));
        if (!body(stage, PXR_NS::SdfPath(path), time, fit)) {
            return false;
        }
        *usedPath = path;

        return true;
    } // withCamera

    void
    copyMatrix(const PXR_NS::GfMatrix4d& from,
               std::array<double, 16>* to)
    {
        const double* data = from.GetArray();
        for (int i = 0; i < 16; ++i) {
            (*to)[(std::size_t)i] = data[i];
        }
    }
} // anonymous namespace

bool
worldToFrame(const ScenePayload& scene,
             const std::string& cameraPath,
             double frame,
             double framesPerSecond,
             double aspect,
             int fitMode,
             std::array<double, 16>* matrix,
             std::string* usedPath,
             std::string* errorMessage,
             const SceneLoadSetPtr& loadSet,
             const std::function<bool()>& aborted)
{
    return withCamera(scene, cameraPath, frame, framesPerSecond, fitMode, usedPath, errorMessage, loadSet, aborted,
                      [aspect, matrix, errorMessage](const PXR_NS::UsdStageRefPtr& stage, const PXR_NS::SdfPath& path,
                                                     PXR_NS::UsdTimeCode time, HydraRender::FitModeEnum fit) {
                          PXR_NS::GfMatrix4d worldToProjector;
                          PXR_NS::GfVec4f origin;
                          if (!SceneProjectionCameras::computeProjector(stage, path, time, aspect, fit, &worldToProjector, &origin, errorMessage)) {
                              return false;
                          }
                          copyMatrix(worldToProjector, matrix);

                          return true;
                      });
}

bool
cameraMatrices(const ScenePayload& scene,
               const std::string& cameraPath,
               double frame,
               double framesPerSecond,
               double aspect,
               int fitMode,
               std::array<double, 16>* cameraToWorld,
               std::array<double, 16>* cameraToFrame,
               std::string* usedPath,
               std::string* errorMessage,
               const SceneLoadSetPtr& loadSet,
               const std::function<bool()>& aborted)
{
    return withCamera(scene, cameraPath, frame, framesPerSecond, fitMode, usedPath, errorMessage, loadSet, aborted,
                      [aspect, cameraToWorld, cameraToFrame, errorMessage](const PXR_NS::UsdStageRefPtr& stage, const PXR_NS::SdfPath& path,
                                                                           PXR_NS::UsdTimeCode time, HydraRender::FitModeEnum fit) {
                          PXR_NS::GfMatrix4d worldToProjector;
                          PXR_NS::GfVec4f origin;
                          PXR_NS::GfMatrix4d viewInverse;
                          if (!SceneProjectionCameras::computeProjector(stage, path, time, aspect, fit, &worldToProjector, &origin, errorMessage, &viewInverse)) {
                              return false;
                          }
                          copyMatrix(viewInverse, cameraToWorld);
                          copyMatrix(viewInverse * worldToProjector, cameraToFrame);

                          return true;
                      });
}

bool
pinholeCamera(const ScenePayload& scene,
              const std::string& cameraPath,
              double frame,
              double framesPerSecond,
              GeoPinCamera* camera,
              std::string* usedPath,
              std::string* errorMessage,
              const SceneLoadSetPtr& loadSet,
              std::array<double, 2>* clippingRange)
{
    return withCamera(scene, cameraPath, frame, framesPerSecond, (int)HydraRender::eFitModeFill, usedPath, errorMessage, loadSet, std::function<bool()>(),
                      [camera, errorMessage, clippingRange](const PXR_NS::UsdStageRefPtr& stage, const PXR_NS::SdfPath& path,
                                                            PXR_NS::UsdTimeCode time, HydraRender::FitModeEnum /*fit*/) {
                          const PXR_NS::UsdGeomCamera usdCamera(stage->GetPrimAtPath(path));
                          if (!usdCamera) {
                              *errorMessage = "\"" + path.GetString() + "\" is not a camera.";

                              return false;
                          }
                          const PXR_NS::GfCamera gf = usdCamera.GetCamera(time);
                          if (gf.GetProjection() != PXR_NS::GfCamera::Perspective) {
                              *errorMessage = "\"" + path.GetString() + "\" is not a perspective camera.";

                              return false;
                          }
                          // Gf matrices act on row vectors; GeoMatrix4 acts on column vectors.
                          const PXR_NS::GfMatrix4d worldToCamera = gf.GetTransform().GetInverse();
                          for (int r = 0; r < 4; ++r) {
                              for (int c = 0; c < 4; ++c) {
                                  camera->worldToCamera[(std::size_t)(r * 4 + c)] = worldToCamera[c][r];
                              }
                          }
                          camera->focalLength = gf.GetFocalLength();
                          camera->horizontalAperture = gf.GetHorizontalAperture();
                          camera->verticalAperture = gf.GetVerticalAperture();
                          camera->horizontalApertureOffset = gf.GetHorizontalApertureOffset();
                          camera->verticalApertureOffset = gf.GetVerticalApertureOffset();
                          if (clippingRange) {
                              const PXR_NS::GfRange1f clipping = gf.GetClippingRange();
                              *clippingRange = { clipping.GetMin(), clipping.GetMax() };
                          }

                          return true;
                      });
}

std::vector<std::string>
cameraPaths(const ScenePayload& scene,
            const SceneLoadSetPtr& loadSet)
{
    std::vector<std::string> out;
    if (scene.isEmpty()) {
        return out;
    }
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(scene, loadSet, &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        return out;
    }
    for (const PXR_NS::SdfPath& path : HydraRender::cameraPaths(stage)) {
        out.push_back(path.GetString());
    }

    return out;
}
} // namespace GeoCameraProjection

NATRON_NAMESPACE_EXIT
