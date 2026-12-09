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

#ifndef Engine_Nodes_Transform_CardProjectMath_h
#define Engine_Nodes_Transform_CardProjectMath_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Nodes/Image/TransformMath.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The plate → card → render camera chain of CardProject25D, free of USD.
 *
 * Cameras come as GeoCameraProjection::worldToFrame() gives them: a matrix taking world points,
 * as row vectors [x y z 1], to the camera's frame, x and y running 0 to 1 across it after the
 * divide by w, which is positive in front of the camera. The card is the rectangle of
 * width × height centred on the origin of its own XY plane, placed by a column-vector world
 * matrix. All image positions are canonical.
 **/
namespace CardProjectMath {
typedef std::array<double, 16> FrameMatrix;

struct Camera {
    FrameMatrix worldToFrame;
    // The canonical box the frame's 0..1 range spans: the format with its pixel aspect applied.
    RectD frame;
};

struct Card {
    GeoMatrix4 world;
    double width = 1.;
    double height = 1.;
};

struct Projection {
    // False when nothing of the card can show: a singular map, the card wholly behind either
    // camera, or culled. Every output pixel is then outside.
    bool valid = false;
    bool culled = false;
    // Card plane (u, v, 1) to canonical homogeneous points; the third coordinate is the camera's w.
    TransformMath::Mat3 cardToSource;
    TransformMath::Mat3 cardToOutput;
    TransformMath::Mat3 outputToCard;
    // Source canonical to output canonical, and back.
    TransformMath::Mat3 forward;
    TransformMath::Mat3 inverse;
    double halfWidth = 0.5;
    double halfHeight = 0.5;
};

/**
 * @brief The card plane (u, v, 1) to the camera's homogeneous frame point (x, y, w).
 **/
TransformMath::Mat3 cardToFrame(const FrameMatrix& worldToFrame, const GeoMatrix4& cardWorld);

/**
 * @brief Frame (0..1, 0..1, 1) to the canonical box.
 **/
TransformMath::Mat3 frameToCanonical(const RectD& frame);

Projection build(const Camera& projection, const Camera& render, const Card& card, bool backFaceCull);

/**
 * @brief The source point under an output point, false where the output point is off the card or
 * the card point is not in front of both cameras.
 **/
bool outputToSource(const Projection& p, double ox, double oy, double* sx, double* sy);

/**
 * @brief The bounding box in the source of the whole card, false when part of it is not in front
 * of the projection camera.
 **/
bool cardSourceBounds(const Projection& p, RectD* bounds);

/**
 * @brief The bounding box of the output window taken back into the source by the homography,
 * false when the window reaches the line the homography sends to infinity.
 **/
bool windowSourceBounds(const Projection& p, const RectD& window, RectD* bounds);

/**
 * @brief The world matrix of the card knobs, with no shear or pivot.
 **/
GeoMatrix4 cardMatrix(const std::array<double, 3>& translate,
                      const std::array<double, 3>& rotateDegrees,
                      const std::array<double, 3>& scale,
                      double uniformScale,
                      GeoTransformOrderEnum transformOrder,
                      GeoRotateOrderEnum rotateOrder);

struct Placement {
    std::array<double, 3> translate;
    std::array<double, 3> rotateDegrees;
    double width = 1.;
    double height = 1.;
};

/**
 * @brief The card knob values that fill the camera's frame at distance along its view axis, the
 * card facing the camera, with unit scale. The matrices are GeoCameraProjection::cameraMatrices()'
 * row-vector ones. False when the frame does not reach that distance.
 **/
bool placeInFront(const FrameMatrix& cameraToWorld,
                  const FrameMatrix& cameraToFrame,
                  double distance,
                  GeoTransformOrderEnum transformOrder,
                  GeoRotateOrderEnum rotateOrder,
                  Placement* placement);

/**
 * @brief Euler angles in degrees, in rotateOrder (first axis applied first), of a column-vector
 * rotation given row-major.
 **/
std::array<double, 3> eulerDegrees(const std::array<double, 9>& rotation, GeoRotateOrderEnum rotateOrder);
} // namespace CardProjectMath

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Transform_CardProjectMath_h
