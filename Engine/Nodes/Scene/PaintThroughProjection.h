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

#ifndef Engine_Nodes_Scene_PaintThroughProjection_h
#define Engine_Nodes_Scene_PaintThroughProjection_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/PaintThrough.h"
#include "Engine/Nodes/Scene/TexelSplat.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

class PaintMeshIndex;

namespace PaintThrough {
/**
 * @brief A scene camera as it projects world points onto a paint-through input.
 **/
class Projector {
public:
    /**
     * @brief Reads the camera at path on stage at time, its aperture conformed to inputAspect (width
     * over height) as fit says. On failure returns false with the reason, which names path, in error.
     **/
    bool resolve(const PXR_NS::UsdStageRefPtr& stage,
                 const std::string& path,
                 PXR_NS::UsdTimeCode time,
                 double inputAspect,
                 FitModeEnum fit,
                 std::string* error) WARN_UNUSED_RETURN;

    /**
     * @brief The input's normalized coordinates of a world point, (0, 0) its bottom-left corner.
     * False, leaving u and v unset, when the point is behind the camera or outside the input.
     **/
    bool toInput(const double worldPoint[3],
                 double* u,
                 double* v) const WARN_UNUSED_RETURN;

    /**
     * @brief What toInput() takes a world point by: to the input's clip space, where x / w and y / w
     * are its coordinates, and to the camera's view space. False when the camera never resolved.
     **/
    bool matrices(PXR_NS::GfMatrix4d* worldToProjector,
                  PXR_NS::GfMatrix4d* worldToView) const WARN_UNUSED_RETURN;

private:
    PXR_NS::GfMatrix4d _worldToProjector;
    PXR_NS::GfMatrix4d _worldToView;
    bool _resolved = false;
};

/**
 * @brief Bilinear sample of a w by h float RGBA image, row 0 at v = 0, at normalized (u, v). Texel
 * centres sit at (i + 0.5) / w; coordinates past the
 * outermost centres clamp to the edge texel.
 **/
void sampleBilinear(const float* rgba,
                    int w,
                    int h,
                    float u,
                    float v,
                    float out[4]);

/**
 * @brief A paint-through input read once: width by height float RGBA, row 0 at its bottom, and
 * the width over the height of the region it covers.
 **/
struct Plate {
    std::vector<float> rgba;
    int width = 0;
    int height = 0;
    double aspect = 1.;
};

/**
 * @brief A Screen input as a stroke reads it: the plate fitted to the paint view of sessionAspect
 * with no placement, since the stroke's own transform places it. Nothing outside the plate, and
 * nothing in the world.
 **/
class ScreenSampler
    : public TexelSplat::ThroughSampler {
public:
    ScreenSampler(const std::shared_ptr<const Plate>& plate,
                  double sessionAspect);

    virtual bool sampleWorld(const double pos[3], float rgba[4]) const OVERRIDE FINAL;

    virtual bool samplePaint(double x, double y, float rgba[4]) const OVERRIDE FINAL;

    virtual bool deviceImage(TexelSplat::ThroughImage* image) const OVERRIDE FINAL;

private:
    std::shared_ptr<const Plate> _plate;
    Matrix3 _paintToPlate;
    bool _valid = false;
};

/**
 * @brief A Camera input as a stroke reads it: the plate projected by projector. A paint-space
 * point is first taken to the surface the session camera, view of viewWidth by viewHeight paint
 * units, sees there in index, which must outlive the sampler; without an index it reads nothing.
 **/
class CameraSampler
    : public TexelSplat::ThroughSampler {
public:
    CameraSampler(const std::shared_ptr<const Plate>& plate,
                  const Projector& projector,
                  const PaintMeshIndex* index,
                  const PXR_NS::GfFrustum& view,
                  double viewWidth,
                  double viewHeight);

    virtual bool sampleWorld(const double pos[3], float rgba[4]) const OVERRIDE FINAL;

    virtual bool samplePaint(double x, double y, float rgba[4]) const OVERRIDE FINAL;

    virtual bool deviceImage(TexelSplat::ThroughImage* image) const OVERRIDE FINAL;

private:
    std::shared_ptr<const Plate> _plate;
    Projector _projector;
    const PaintMeshIndex* _index;
    PXR_NS::GfFrustum _view;
    double _viewWidth;
    double _viewHeight;
};

/**
 * @brief Reads nothing anywhere: a source that is not connected, or whose camera does not resolve.
 **/
class EmptySampler
    : public TexelSplat::ThroughSampler {
public:
    virtual bool sampleWorld(const double pos[3], float rgba[4]) const OVERRIDE FINAL;

    virtual bool samplePaint(double x, double y, float rgba[4]) const OVERRIDE FINAL;

    virtual bool deviceImage(TexelSplat::ThroughImage* image) const OVERRIDE FINAL;
};
} // namespace PaintThrough

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_PaintThroughProjection_h
