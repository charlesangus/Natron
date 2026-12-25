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

#ifndef Engine_Geo_GeoPinSolve_h
#define Engine_Geo_GeoPinSolve_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Geo/GeoPacked.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A pinhole camera as a USD camera describes it, and the pixel grid of the plate seen
 * through it.
 *
 * Camera space is USD's: the camera looks down -Z with +Y up. worldToCamera must be rigid, or
 * rigid times a uniform scale.
 *
 * Pixel coordinates are those of the plate's format: origin at the format's bottom-left corner,
 * x to the right, y up, one unit per pixel, so the centre of pixel (i, j) is (i + 0.5, j + 0.5).
 * They follow how the scene viewer lays a plate behind a looked-through camera: the format's
 * width spans the horizontal aperture, the format keeps its own aspect (width * pixelAspect /
 * height) and is centred vertically on the film window. The vertical aperture therefore plays no
 * part. Canonical coordinates convert to these by dividing x by pixelAspect.
 *
 * focalLength, the apertures and their offsets share one unit (USD's tenths of a scene unit, or
 * millimetres); only their ratios matter.
 **/
struct GeoPinCamera {
    GeoMatrix4 worldToCamera = geoMatrixIdentity();
    double focalLength = 50.;
    double horizontalAperture = 20.955;
    double verticalAperture = 15.2908;
    double horizontalApertureOffset = 0.;
    double verticalApertureOffset = 0.;
    int imageWidth = 1920;
    int imageHeight = 1080;
    double pixelAspect = 1.;
};

/** @brief world = scale * rotation * local + translation; rotation is row-major, for column vectors. */
struct GeoPinPose {
    std::array<double, 9> rotation { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
    std::array<double, 3> translation { 0., 0., 0. };
    double scale = 1.;
};

GeoMatrix4 geoPinPoseMatrix(const GeoPinPose& pose);
std::array<double, 3> geoPinPoseApply(const GeoPinPose& pose, const std::array<double, 3>& local);

/** @brief The pixel a world point projects to; nullopt when it is not at least minDepth in front of the camera, or the camera is unusable. */
std::optional<std::array<double, 2>> geoPinProject(const GeoPinCamera& camera,
                                                   const std::array<double, 3>& world,
                                                   double minDepth = 1e-6);

struct GeoPin {
    /** @brief In the pose's local space, before the pose applies. */
    std::array<double, 3> anchor { 0., 0., 0. };
    /** @brief Where the anchor should land, in GeoPinCamera's pixel coordinates. */
    std::array<double, 2> pixel { 0., 0. };
    /** @brief Scales the pin's squared error; a pin with weight 0 or less is not used. */
    double weight = 1.;
};

enum class GeoPinSolveTarget {
    eObjectPose,
    /**
     * @brief The geometry stays at the initial pose and the camera's worldToCamera is solved;
     * the result's camera carries it. solveScale does not apply. The pose prior and the degrees
     * of freedom by pin count are those of the object solve, with the camera turning and moving
     * the way the object would in the opposite sense.
     **/
    eCameraPose,
};

struct GeoPinSolveOptions {
    GeoPinSolveTarget target = GeoPinSolveTarget::eObjectPose;
    /**
     * @brief From three pins, a uniform scale about the pins' centroid is solved in place of their
     * depth, which stays where the initial pose puts it: a fixed camera sees the same image
     * whether an object is scaled or moved along the view, so only one of the two can be solved.
     **/
    bool solveScale = false;
    /**
     * @brief Pull towards the initial pose. Pin errors are measured in units of the focal length
     * in pixels, rotation in radians, translation relative to the pins' depth and scale as its
     * log. At a focal length of 2000 pixels the default makes a radian of turn cost about as much
     * as a fiftieth of a pixel: enough to settle what the pins leave free, too little to bias
     * what they pin down.
     **/
    double priorWeight = 1e-5;
    /**
     * @brief Camera target only: also solve the focal length, as a log factor on the camera's
     * focalLength, under the same prior and bounded to a factor of ten either way of
     * focalReference. The aperture stays fixed.
     * Needs at least four used pins; with fewer the focal is held and the result says so.
     **/
    bool solveFocal = false;
    /**
     * @brief The focal length the solveFocal bound is about; zero or less means the camera's own.
     * A caller that seeds each solve from the last one's result passes a fixed lens here: bounded
     * about the seed, every solve could multiply the focal length by ten again, and solves of
     * part-dragged, inconsistent pins, which a flatter perspective fits better, ratchet the focal
     * length and depth far past any lens. A seed outside the bound starts at its nearest end.
     **/
    double focalReference = 0.;
    int maxIterations = 50;
    /** @brief Pins nearer the camera plane than this, in camera-space units, count as behind it. */
    double minDepth = 1e-6;
    /** @brief Checked once per iteration; when set, the solve stops and returns the initial pose. */
    const std::atomic<bool>* abort = nullptr;
};

enum class GeoPinStatus {
    eUsed,
    eBehindCamera,
    eInvalid,
};

struct GeoPinResidual {
    GeoPinStatus status = GeoPinStatus::eInvalid;
    /** @brief Where the anchor projects under the solved pose; NaN when it is behind the camera. */
    std::array<double, 2> projected { std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN() };
    /** @brief Pixel distance from projected to the pin's pixel; NaN when not projected. */
    double error = std::numeric_limits<double>::quiet_NaN();
};

enum class GeoPinSolveStatus {
    eConverged,
    eIterationLimit,
    eCancelled,
    eNoUsablePins,
    eInvalidCamera,
    eFailed,
};

enum class GeoPinFocalStatus {
    /** @brief The focal was not asked for, or the target is the object pose. */
    eNotSolved,
    eSolved,
    /** @brief The focal was asked for but fewer than four pins were used, so it was held ("focal solve needs 4 pins"). */
    eHeldNeedsMorePins,
};

constexpr int kMinPinsForFocal = 4;

struct GeoPinSolveResult {
    GeoPinSolveStatus status = GeoPinSolveStatus::eFailed;
    GeoPinPose pose;
    /** @brief The input camera for the object target; the solved worldToCamera and focalLength for the camera target. */
    GeoPinCamera camera;
    GeoPinFocalStatus focal = GeoPinFocalStatus::eNotSolved;
    /** @brief One per input pin, in order. */
    std::vector<GeoPinResidual> pins;
    int usedPins = 0;
    /**
     * @brief Degrees of freedom the solve had: 2 with one pin (translation parallel to the image
     * plane), 4 with two (adding depth and roll about the view axis), 6 from three (depth traded
     * for scale when scale is solved).
     **/
    int freeParameters = 0;
    int iterations = 0;
    /** @brief Over the used pins, in pixels; NaN when none. */
    double rmsError = std::numeric_limits<double>::quiet_NaN();
};

/**
 * @brief Moves initial so the pins' anchors project onto their pixels through camera. Pins behind
 * the camera under initial are left out and reported as such. Translation and rotation are solved
 * in camera space about the used pins' centroid, which is what makes the one- and two-pin
 * freedoms screen-relative.
 **/
GeoPinSolveResult geoPinSolve(const GeoPinCamera& camera,
                              std::span<const GeoPin> pins,
                              const GeoPinPose& initial,
                              const GeoPinSolveOptions& options = GeoPinSolveOptions());

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoPinSolve_h
