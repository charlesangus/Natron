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

#ifndef Engine_Nodes_Scene_PaintThrough_h
#define Engine_Nodes_Scene_PaintThrough_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"

// Free of USD, so every translation unit that includes the node headers can include it.

NATRON_NAMESPACE_ENTER

/**
 * @brief The extra 2D inputs of a texture paint node that are painted onto the surface: each is
 * projected from the paint view (Viewport) or through a scene camera (Camera).
 **/
namespace PaintThrough {
enum ProjectionEnum {
    eProjectionViewport = 0,
    eProjectionCamera
};

// The fit modes, in the order of the fit mode knob's entries.
enum FitModeEnum {
    eFitModeFill = 0,
    eFitModeHorizontal,
    eFitModeVertical
};

/**
 * @brief Where a Viewport input sits on the paint view. translate is in view heights, from the view's
 * centre; the input is rotated about its own centre and scaled before it is moved.
 **/
struct Placement {
    double translate[2] = { 0., 0. };
    double rotateDegrees = 0.;
    double scale[2] = { 1., 1. };
};

// A row-major 3x3 matrix acting on column vectors (x, y, 1).
typedef std::array<double, 9> Matrix3;

/**
 * @brief The knobs of one input. Weak: the holder owns them.
 **/
struct Knobs {
    KnobGroupWPtr group;
    KnobChoiceWPtr projection;
    SceneCameraPathKnobs camera;
    KnobChoiceWPtr fitMode;
    KnobDoubleWPtr translate;
    KnobDoubleWPtr rotate;
    KnobDoubleWPtr scale;

    ProjectionEnum getProjection() const;
    FitModeEnum getFitMode() const;
    Placement getPlacement(double time) const;
};

/**
 * @brief Builds the collapsed group bg<N> on page, holding bg<N>Projection, bg<N>Camera,
 * bg<N>CameraPath, bg<N>FitMode, bg<N>Translate, bg<N>Rotate and bg<N>Scale. inputLabel is the
 * name of the input the group places, such as "Bg2"; N is its number.
 **/
Knobs createKnobs(KnobHolder* holder,
                  const KnobPagePtr& page,
                  const std::string& inputLabel);

/**
 * @brief The matrix taking the input's normalized coordinates, (0, 0) its bottom-left corner and
 * (1, 1) its top-right one, to paint space (USDTexturePaintView::paintSpaceBounds of sessionAspect).
 *
 * The input is fitted to the view's height and centred; it is then scaled, rotated
 * counter-clockwise about its centre and translated, the translation in view heights, so the
 * placement reads the same in a view of any size. Aspects are width over height.
 **/
Matrix3 placementToPaintSpace(const Placement& placement,
                              double inputAspect,
                              double sessionAspect) WARN_UNUSED_RETURN;

/**
 * @brief The paint-space point (x, y) of the input's normalized coordinates (u, v) under matrix.
 **/
void applyMatrix(const Matrix3& matrix,
                 double u,
                 double v,
                 double* x,
                 double* y);

/**
 * @brief The inverse of matrix, an affine one (its last row 0, 0, 1). False, leaving inverse
 * unset, when it is singular.
 **/
bool invertAffine(const Matrix3& matrix,
                  Matrix3* inverse) WARN_UNUSED_RETURN;

/**
 * @brief The region input renders at time, an infinite one replaced by the project format.
 * False when input has no region of definition. The region is null when the input is empty or
 * infinite with no project format, and infiniteWithoutFormat is then set for the latter.
 **/
bool inputRegion(const EffectInstancePtr& input,
                 double time,
                 ViewIdx view,
                 RectD* region,
                 bool* infiniteWithoutFormat = nullptr) WARN_UNUSED_RETURN;

/**
 * @brief The width over the height of the project format, pixel aspect ratio included; 0 when
 * the project has none.
 **/
double projectFormatAspect(const EffectInstancePtr& effect) WARN_UNUSED_RETURN;

/**
 * @brief The width over the height of inputRegion; 0 when input has no usable region.
 **/
double inputAspect(const EffectInstancePtr& input,
                   double time,
                   ViewIdx view) WARN_UNUSED_RETURN;
} // namespace PaintThrough

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_PaintThrough_h
