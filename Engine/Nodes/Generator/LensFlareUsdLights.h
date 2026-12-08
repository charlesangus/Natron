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

#ifndef Engine_Nodes_Generator_LensFlareUsdLights_h
#define Engine_Nodes_Generator_LensFlareUsdLights_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/RectD.h"
#include "Engine/ViewIdx.h"
#include "Global/Enums.h"
#include "Global/GlobalDefines.h"

// Free of USD, as LensFlare.h, which includes it, must be: the stage is read in the .cpp.

#define kLensFlareParamUsdLights "usdLights"
#define kLensFlareParamCamera "camera"
#define kLensFlareParamCameraPath "cameraPath"
#define kLensFlareParamLightPattern "lightPattern"
#define kLensFlareParamUsdIntensityScale "usdIntensityScale"
#define kLensFlareParamDepthLayer "depthLayer"
#define kLensFlareParamOcclusionSamples "occlusionSamples"
#define kLensFlareParamOcclusionTolerance "occlusionTolerance"
#define kLensFlareDefaultLightPattern "//{hasAPI:LightAPI}"
#define kLensFlareDefaultDepthLayer "depth.Z"
#define kLensFlareDefaultOcclusionSamples 8
#define kLensFlareDefaultOcclusionTolerance 0.01

NATRON_NAMESPACE_ENTER

class ScenePayload;

/**
 * @brief The lights LensFlare takes from the UsdLux lights of a scene, seen through one of its
 * cameras, and the knobs and camera menu that choose them.
 *
 * Each light is placed where the camera images its centre, on the format the camera's aperture is
 * conformed to by expanding it, as USDRender does without render settings, so that it lands on the
 * light in USDRender's image. Its brightness is the UsdLux emission, intensity times two to the
 * exposure times its colour (times its colour temperature's colour when that is enabled), times
 * usdIntensityScale. Distant and dome lights have no position and are skipped, as are portals and
 * lights behind the camera; a light outside the frame is kept.
 *
 * Occlusion compares a fixed pattern of points over the light's shape with a depth pass holding
 * the distance along the camera's view axis, USDRender's depth.Z: a point is visible where the
 * depth is at least its own distance times (1 - tolerance), and the light is scaled by the
 * fraction of its points that are.
 **/
class LensFlareUsdLights {
public:
    // A point the occlusion test looks at: where it lands on the format, in canonical
    // coordinates, and its distance along the camera's view axis.
    struct Sample {
        double x = 0.;
        double y = 0.;
        double depth = 0.;
    };

    struct Light {
        std::string path;
        // Where the light's centre lands, in canonical coordinates over the format.
        double x = 0.;
        double y = 0.;
        double depth = 0.;
        // Unit, in the camera's frame with x right, y up and z along the view axis: (0, 0, 1) on
        // the axis, and for every light of an orthographic camera.
        std::array<double, 3> direction { 0., 0., 1. };
        double intensity = 0.;
        std::array<double, 3> tint { 1., 1., 1. };
        // One for a point, occlusionSamples over a sphere's silhouette, a disk, a rect or a
        // cylinder's axis.
        std::vector<Sample> samples;
    };

    struct Settings {
        // Empty for the scene's first camera.
        std::string cameraPath;
        std::string pattern = kLensFlareDefaultLightPattern;
        double frame = 0.;
        double framesPerSecond = 24.;
        // The format, in canonical coordinates.
        RectD format;
        double intensityScale = 1.;
        int occlusionSamples = kLensFlareDefaultOcclusionSamples;
    };

    struct Result {
        std::string cameraPath;
        // The width of the camera's aperture once conformed to the format, which spans it.
        double sensorWidthMm = 0.;
        std::vector<Light> lights;
    };

    /**
     * @brief The lights of scene that settings.pattern selects, as seen through settings'
     * camera at settings.frame. False, with *errorMessage set, when the scene has no such camera
     * or the pattern does not parse.
     **/
    static bool collect(const ScenePayload& scene,
                        const Settings& settings,
                        Result* result,
                        std::string* errorMessage);

    // The depth at a canonical point; not finite or not above 0 where nothing was hit.
    typedef std::function<float(double x, double y)> DepthSampler;

    /**
     * @brief The fraction of light's samples the depth leaves visible. A sample at or behind the
     * camera, or where the depth holds nothing, is visible.
     **/
    static double visibleFraction(const Light& light,
                                  const DepthSampler& depthAt,
                                  double tolerance);

    // The canonical rectangle holding every sample of lights; false when there is none.
    static bool sampleBounds(const std::vector<Light>& lights,
                             RectD* bounds);

    LensFlareUsdLights(EffectInstance* effect,
                       int sceneInput,
                       int depthInput);
    ~LensFlareUsdLights();

    LensFlareUsdLights(const LensFlareUsdLights&) = delete;
    LensFlareUsdLights& operator=(const LensFlareUsdLights&) = delete;

    /**
     * @brief Creates the knobs on a page of their own. sensorSize is the knob the camera's
     * aperture overrides, disabled while it does.
     **/
    void createKnobs(const KnobDoublePtr& sensorSize);

    // True when k is one of the knobs.
    bool knobChanged(KnobI* k,
                     ValueChangedReasonEnum reason);

    void onInputChanged(int inputNb);
    void onNodeHashChanged();
    void quitBackgroundWork(bool blocking);

    // Whether the lights come from the Scene input: usdLights is on and something is connected.
    bool isActive() const;

    /**
     * @brief collect() over the Scene input at time and view with the knobs' values. The last
     * answer is kept for renderHash, time and view. False, with *errorMessage set, on an error the
     * node must show.
     **/
    bool lightsAt(U64 renderHash,
                  double time,
                  ViewIdx view,
                  const RectD& format,
                  Result* result,
                  std::string* errorMessage);

    // The channel of the Depth input that holds the depth, when it is connected and has it.
    bool depthChannel(double time,
                      ViewIdx view,
                      ImageLayerDesc* layer,
                      int* channel) const;

    double occlusionTolerance(double time,
                              ViewIdx view) const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Generator_LensFlareUsdLights_h
