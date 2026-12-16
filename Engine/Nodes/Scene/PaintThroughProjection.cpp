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

#include "Engine/Nodes/Scene/PaintThroughProjection.h"

#include <algorithm>
#include <cmath>

#include "Engine/Nodes/Scene/PaintMeshIndex.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"

NATRON_NAMESPACE_ENTER

namespace PaintThrough {
bool
Projector::resolve(const PXR_NS::UsdStageRefPtr& stage,
                   const std::string& path,
                   PXR_NS::UsdTimeCode time,
                   double inputAspect,
                   FitModeEnum fit,
                   std::string* error)
{
    _resolved = false;
    const PXR_NS::SdfPath cameraPath = PXR_NS::SdfPath::IsValidPathString(path) ? PXR_NS::SdfPath(path) : PXR_NS::SdfPath();
    if (!stage || !cameraPath.IsAbsolutePath() || !PXR_NS::UsdGeomCamera(stage->GetPrimAtPath(cameraPath))) {
        if (error) {
            *error = "No camera at \"" + path + "\"";
        }
        return false;
    }
    const HydraRender::FitModeEnum hydraFit = (fit == eFitModeHorizontal) ? HydraRender::eFitModeHorizontal : (fit == eFitModeVertical) ? HydraRender::eFitModeVertical
                                                                                                                                         : HydraRender::eFitModeFill;
    PXR_NS::GfVec4f origin;
    std::string message;
    if (!SceneProjectionCameras::computeProjector(stage, cameraPath, time, inputAspect, hydraFit, &_worldToProjector, &origin, &message)) {
        if (error) {
            *error = "Camera \"" + path + "\": " + message;
        }
        return false;
    }
    PXR_NS::GfFrustum frustum;
    if (!HydraRender::cameraFrustum(stage, cameraPath, time, inputAspect, hydraFit, &frustum, &message)) {
        if (error) {
            *error = "Camera \"" + path + "\": " + message;
        }
        return false;
    }
    _worldToView = frustum.ComputeViewMatrix();
    _resolved = true;

    return true;
}

bool
Projector::toInput(const double worldPoint[3],
                   double* u,
                   double* v) const
{
    if (!_resolved) {
        return false;
    }
    const PXR_NS::GfVec4d p = PXR_NS::GfVec4d(worldPoint[0], worldPoint[1], worldPoint[2], 1.) * _worldToProjector;
    // An orthographic projector keeps w at 1 everywhere, so only the view-space depth tells
    // what lies behind it; the camera looks down its -z.
    const PXR_NS::GfVec4d view = PXR_NS::GfVec4d(worldPoint[0], worldPoint[1], worldPoint[2], 1.) * _worldToView;
    if (!(p[3] > 0.) || !(view[2] < 0.)) {
        return false;
    }
    const double x = p[0] / p[3];
    const double y = p[1] / p[3];
    if (!(x >= 0. && x <= 1. && y >= 0. && y <= 1.)) {
        return false;
    }
    *u = x;
    *v = y;

    return true;
}

bool
Projector::matrices(PXR_NS::GfMatrix4d* worldToProjector,
                    PXR_NS::GfMatrix4d* worldToView) const
{
    *worldToProjector = _worldToProjector;
    *worldToView = _worldToView;

    return _resolved;
}

void
sampleBilinear(const float* rgba,
               int w,
               int h,
               float u,
               float v,
               float out[4])
{
    const double fx = std::clamp((double)u * w - 0.5, 0., (double)(w - 1));
    const double fy = std::clamp((double)v * h - 0.5, 0., (double)(h - 1));
    const int x0 = (int)std::floor(fx);
    const int y0 = (int)std::floor(fy);
    const int x1 = std::min(x0 + 1, w - 1);
    const int y1 = std::min(y0 + 1, h - 1);
    const double tx = fx - x0;
    const double ty = fy - y0;
    for (int c = 0; c < 4; ++c) {
        const double a = rgba[((size_t)y0 * w + x0) * 4 + c] * (1. - tx) + rgba[((size_t)y0 * w + x1) * 4 + c] * tx;
        const double b = rgba[((size_t)y1 * w + x0) * 4 + c] * (1. - tx) + rgba[((size_t)y1 * w + x1) * 4 + c] * tx;
        out[c] = (float)(a * (1. - ty) + b * ty);
    }
}

ScreenSampler::ScreenSampler(const std::shared_ptr<const Plate>& plate,
                             double sessionAspect)
    : _plate(plate)
{
    if (_plate && (_plate->width > 0) && (_plate->height > 0)) {
        _valid = invertAffine(placementToPaintSpace(Placement(), _plate->aspect, sessionAspect), &_paintToPlate);
    }
}

bool
ScreenSampler::sampleWorld(const double /*pos*/[3],
                           float /*rgba*/[4]) const
{
    return false;
}

bool
ScreenSampler::samplePaint(double x,
                           double y,
                           float rgba[4]) const
{
    if (!_valid) {
        return false;
    }
    double u = 0.;
    double v = 0.;
    applyMatrix(_paintToPlate, x, y, &u, &v);
    if (!(u >= 0. && u <= 1. && v >= 0. && v <= 1.)) {
        return false;
    }
    sampleBilinear(_plate->rgba.data(), _plate->width, _plate->height, (float)u, (float)v, rgba);

    return true;
}

CameraSampler::CameraSampler(const std::shared_ptr<const Plate>& plate,
                             const Projector& projector,
                             const PaintMeshIndex* index,
                             const PXR_NS::GfFrustum& view,
                             double viewWidth,
                             double viewHeight)
    : _plate(plate)
    , _projector(projector)
    , _index(index)
    , _view(view)
    , _viewWidth(viewWidth)
    , _viewHeight(viewHeight)
{
}

bool
CameraSampler::sampleWorld(const double pos[3],
                           float rgba[4]) const
{
    if (!_plate || (_plate->width <= 0) || (_plate->height <= 0)) {
        return false;
    }
    double u = 0.;
    double v = 0.;
    if (!_projector.toInput(pos, &u, &v)) {
        return false;
    }
    sampleBilinear(_plate->rgba.data(), _plate->width, _plate->height, (float)u, (float)v, rgba);

    return true;
}

bool
ScreenSampler::deviceImage(TexelSplat::ThroughImage* image) const
{
    *image = TexelSplat::ThroughImage();
    if (!_valid) {
        return true;
    }
    image->kind = TexelSplat::ThroughImage::eKindPlaced;
    image->owner = _plate;
    image->rgba = _plate->rgba.data();
    image->width = _plate->width;
    image->height = _plate->height;
    for (int i = 0; i < 6; ++i) {
        image->paintToImage[i] = _paintToPlate[i];
    }

    return true;
}

bool
CameraSampler::deviceImage(TexelSplat::ThroughImage* image) const
{
    *image = TexelSplat::ThroughImage();
    PXR_NS::GfMatrix4d worldToProjector;
    PXR_NS::GfMatrix4d worldToView;
    if (!_plate || (_plate->width <= 0) || (_plate->height <= 0) || !_projector.matrices(&worldToProjector, &worldToView)) {
        return true;
    }
    image->kind = TexelSplat::ThroughImage::eKindProjected;
    image->owner = _plate;
    image->rgba = _plate->rgba.data();
    image->width = _plate->width;
    image->height = _plate->height;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            image->worldToImage[4 * r + c] = worldToProjector[r][c];
            image->worldToView[4 * r + c] = worldToView[r][c];
        }
    }
    image->index = _index;
    image->view = _view;
    image->viewWidth = _viewWidth;
    image->viewHeight = _viewHeight;

    return true;
}

bool
CameraSampler::samplePaint(double x,
                           double y,
                           float rgba[4]) const
{
    if (!_index || !(_viewWidth > 0.) || !(_viewHeight > 0.)) {
        return false;
    }
    PaintMeshIndex::Hit hit;
    if (!_index->raycast(_view, x / _viewWidth, y / _viewHeight, &hit)) {
        return false;
    }
    const double pos[3] = { hit.position[0], hit.position[1], hit.position[2] };

    return sampleWorld(pos, rgba);
}

bool
EmptySampler::sampleWorld(const double /*pos*/[3],
                          float /*rgba*/[4]) const
{
    return false;
}

bool
EmptySampler::samplePaint(double /*x*/,
                          double /*y*/,
                          float /*rgba*/[4]) const
{
    return false;
}

bool
EmptySampler::deviceImage(TexelSplat::ThroughImage* image) const
{
    *image = TexelSplat::ThroughImage();

    return true;
}
} // namespace PaintThrough

NATRON_NAMESPACE_EXIT
