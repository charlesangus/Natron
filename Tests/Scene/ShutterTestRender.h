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

#ifndef NATRON_TESTS_SCENE_SHUTTERTESTRENDER_H
#define NATRON_TESTS_SCENE_SHUTTERTESTRENDER_H

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/GlobalDefines.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

namespace ShutterTestRender {
constexpr const char* kCamera = "/World/Cam";

inline NATRON_NAMESPACE::KnobDouble*
doubleKnob(const NATRON_NAMESPACE::NodePtr& node,
           const char* name)
{
    return dynamic_cast<NATRON_NAMESPACE::KnobDouble*>(node->getKnobByName(name).get());
}

// A white two-unit mesh cube under /World at the origin on frame 1, moving speed units a frame
// along +x, as a body for renderThroughCamera(). light adds a distant light shining down -z,
// normalized so its intensity is the irradiance it gives.
inline std::string
movingCube(double speed,
           bool light)
{
    const std::string left = "(" + std::to_string(-speed) + ", 0, 0)";
    const std::string right = "(" + std::to_string(speed) + ", 0, 0)";
    std::string text = "over \"World\"\n"
                       "{\n";
    if (light) {
        text += "    def DistantLight \"Sun\"\n"
                "    {\n"
                "        float inputs:intensity = 1\n"
                "        bool inputs:normalize = 1\n"
                "    }\n";
    }

    return text + "    def Mesh \"Cube\"\n"
                  "    {\n"
                  "        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]\n"
                  "        int[] faceVertexIndices = [0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6, 6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4]\n"
                  "        point3f[] points = [(-1, -1, 1), (1, -1, 1), (-1, 1, 1), (1, 1, 1), (-1, 1, -1), (1, 1, -1), (-1, -1, -1), (1, -1, -1)]\n"
                  "        color3f[] primvars:displayColor = [(1, 1, 1)]\n"
                  "        double3 xformOp:translate.timeSamples = { 0: "
        + left + ", 1: (0, 0, 0), 2: " + right + " }\n"
                                                 "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                                 "    }\n"
                                                 "}\n";
}

// Natron Utility on the CPU tracing pixelSamples rays a pixel through a box filter a pixel wide,
// so that its alpha is the coverage of each pixel.
inline std::map<std::string, PXR_NS::VtValue>
utilitySettings(int pixelSamples)
{
    std::map<std::string, PXR_NS::VtValue> settings;
    settings[kUtilitySettingDevice] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityDeviceCpu));
    settings[kUtilitySettingRenderMode] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityRenderModeRay));
    settings[kUtilitySettingPixelSamples] = PXR_NS::VtValue(pixelSamples);
    settings[kUtilitySettingMaxRayDepth] = PXR_NS::VtValue(0);
    settings[kUtilitySettingPixelFilter] = PXR_NS::VtValue(PXR_NS::TfToken(kUtilityFilterBox));
    settings[kUtilitySettingFilterWidth] = PXR_NS::VtValue(1.f);

    return settings;
}

// Sets a USDCamera node to kCamera, ten units up +z looking down -z through a 24 x 18 mm film
// back behind a 35 mm lens, with the given shutter. False after a gtest failure.
inline bool
setUpCamera(const NATRON_NAMESPACE::NodePtr& camera,
            double shutterOpen,
            double shutterClose)
{
    NATRON_NAMESPACE::KnobString* primPath = dynamic_cast<NATRON_NAMESPACE::KnobString*>(camera->getKnobByName(kSceneParamPrimPath).get());
    NATRON_NAMESPACE::KnobDouble* translate = doubleKnob(camera, kSceneParamTranslate);
    NATRON_NAMESPACE::KnobDouble* focalLength = doubleKnob(camera, kUSDCameraParamFocalLength);
    NATRON_NAMESPACE::KnobDouble* horizontalAperture = doubleKnob(camera, kUSDCameraParamHorizontalAperture);
    NATRON_NAMESPACE::KnobDouble* verticalAperture = doubleKnob(camera, kUSDCameraParamVerticalAperture);
    NATRON_NAMESPACE::KnobDouble* nearKnob = doubleKnob(camera, kUSDCameraParamNear);
    NATRON_NAMESPACE::KnobDouble* farKnob = doubleKnob(camera, kUSDCameraParamFar);
    NATRON_NAMESPACE::KnobDouble* open = doubleKnob(camera, kUSDCameraParamShutterOpen);
    NATRON_NAMESPACE::KnobDouble* close = doubleKnob(camera, kUSDCameraParamShutterClose);
    if (!primPath || !translate || !focalLength || !horizontalAperture || !verticalAperture || !nearKnob || !farKnob || !open || !close) {
        ADD_FAILURE() << "the camera node lacks a knob";

        return false;
    }
    primPath->setValue(std::string(kCamera));
    translate->setValue(10., NATRON_NAMESPACE::ViewSpec::all(), 2);
    focalLength->setValue(35.);
    horizontalAperture->setValue(24.);
    verticalAperture->setValue(18.);
    nearKnob->setValue(0.5);
    farKnob->setValue(50.);
    open->setValue(shutterOpen);
    close->setValue(shutterClose);

    return true;
}

// node's scene at frame 1. False after a gtest failure.
inline bool
evaluateNode(const NATRON_NAMESPACE::NodePtr& node,
             NATRON_NAMESPACE::ScenePayload* payload)
{
    std::string error;
    const bool ok = node->getEffectInstance()->evaluateScene(NATRON_NAMESPACE::EffectInstance::EvaluateSceneArgs(1., NATRON_NAMESPACE::ViewIdx(0)), payload, &error) == NATRON_NAMESPACE::EffectInstance::eRenderRoIRetCodeOk;

    EXPECT_TRUE(ok) << error;

    return ok;
}

// body, a usda layer without its header, on top of cameraScene, rendered by renderer at frame 1
// through kCamera by its path, with the shutter the composed camera has, as USDRender reads it.
// False after a gtest failure.
inline bool
renderThroughCamera(const NATRON_NAMESPACE::ScenePayload& cameraScene,
                    const std::string& body,
                    const std::string& renderer,
                    const std::map<std::string, PXR_NS::VtValue>& settings,
                    int width,
                    int height,
                    std::vector<float>* rgba)
{
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    if (!layer->ImportFromString("#usda 1.0\n" + body)) {
        ADD_FAILURE() << "the body does not parse:\n"
                      << body;

        return false;
    }
    static const int owner = 0;
    NATRON_NAMESPACE::HydraRender::Request request;
    request.owner = &owner;
    request.scene = NATRON_NAMESPACE::SceneOps::appendLayer(cameraScene, layer, (U64)std::hash<std::string>()(body) | 1);
    request.time = PXR_NS::UsdTimeCode(1.);
    request.width = width;
    request.height = height;
    request.renderer = renderer;
    request.settings = settings;
    const PXR_NS::UsdStageRefPtr stage = NATRON_NAMESPACE::SceneOps::compose(request.scene);
    if (!stage) {
        ADD_FAILURE() << "the scene did not compose";

        return false;
    }
    const PXR_NS::UsdGeomCamera camera(stage->GetPrimAtPath(PXR_NS::SdfPath(kCamera)));
    if (!camera) {
        ADD_FAILURE() << "the scene has no camera at " << kCamera;

        return false;
    }
    (void)camera.GetShutterOpenAttr().Get(&request.shutterOpen, request.time);
    (void)camera.GetShutterCloseAttr().Get(&request.shutterClose, request.time);
    std::string error;
    const NATRON_NAMESPACE::HydraRender::FitModeEnum fit = NATRON_NAMESPACE::HydraRender::eFitModeExpand;
    if (!NATRON_NAMESPACE::HydraRender::cameraFrustum(stage, PXR_NS::SdfPath(kCamera), request.time, (double)width / height, fit, &request.frustum, &error)) {
        ADD_FAILURE() << error;

        return false;
    }
    request.camera = PXR_NS::SdfPath(kCamera);
    request.fit = fit;
    request.pixelAspect = 1.;
    NATRON_NAMESPACE::HydraRender::Result result;
    const bool rendered = NATRON_NAMESPACE::HydraRender::render(request, &result, &error);
    NATRON_NAMESPACE::HydraRender::release(&owner);
    if (!rendered) {
        ADD_FAILURE() << renderer << ": " << error;

        return false;
    }
    if (result.rgba.size() != (std::size_t)width * (std::size_t)height * 4) {
        ADD_FAILURE() << renderer << " rendered " << result.rgba.size() << " values";

        return false;
    }
    *rgba = result.rgba;

    return true;
}

// The pixels of the middle three rows' mean that the geometry only partly covers, by alpha, or by
// the mean of red, green and blue against the brightest pixel where byAlpha is false: a lit cube
// facing the light is evenly bright, so the fraction of it a pixel sees sets how bright it is.
inline int
partlyCoveredAlongX(const std::vector<float>& rgba,
                    int width,
                    int height,
                    bool byAlpha)
{
    std::vector<double> profile((std::size_t)width, 0.);
    for (int y = height / 2 - 1; y <= height / 2 + 1; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::size_t i = ((std::size_t)y * (std::size_t)width + (std::size_t)x) * 4;
            profile[(std::size_t)x] += (byAlpha ? rgba[i + 3] : (rgba[i] + rgba[i + 1] + rgba[i + 2]) / 3.) / 3.;
        }
    }
    double brightest = 0.;
    for (double v : profile) {
        brightest = std::max(brightest, v);
    }
    const double full = byAlpha ? 1. : brightest;
    if (!(full > 0.)) {
        return 0;
    }
    int partly = 0;
    for (double v : profile) {
        if ((v > 0.05 * full) && (v < 0.95 * full)) {
            ++partly;
        }
    }

    return partly;
}
} // namespace ShutterTestRender

#endif // NATRON_TESTS_SCENE_SHUTTERTESTRENDER_H
