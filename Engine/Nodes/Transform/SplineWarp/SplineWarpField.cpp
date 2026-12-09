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

#include "SplineWarpField.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <list>
#include <stdexcept>

#include "Engine/AbortPollHook.h"
#include "Engine/Nodes/Image/Resampler.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpMesh.h"
#include "Engine/Nodes/Transform/SplineWarp/SplineWarpTps.h"
#include "Engine/PoolParallelFor.h"

NATRON_NAMESPACE_ENTER

namespace {
// Grid points are a thin-plate evaluation each, far dearer than a pixel copy.
const qint64 kMinParallelGridPoints = 32 * 32;

struct Bounds {
    double x1, y1, x2, y2;

    bool contains(double x, double y) const
    {
        return x >= x1 && x <= x2 && y >= y1 && y <= y2;
    }
};

Bounds
boundsOf(const std::vector<Point>& polygon)
{
    Bounds b = { 0., 0., -1., -1. };

    for (std::size_t i = 0; i < polygon.size(); ++i) {
        if (i == 0) {
            b.x1 = b.x2 = polygon[i].x;
            b.y1 = b.y2 = polygon[i].y;
        } else {
            b.x1 = std::min(b.x1, polygon[i].x);
            b.x2 = std::max(b.x2, polygon[i].x);
            b.y1 = std::min(b.y1, polygon[i].y);
            b.y2 = std::max(b.y2, polygon[i].y);
        }
    }

    return b;
}
} // anonymous namespace

SplineWarpField::SplineWarpField()
    : _window()
    , _scaleX(1.)
    , _scaleY(1.)
    , _step(1.)
    , _identity(true)
    , _boundaries()
    , _i0(0)
    , _j0(0)
    , _nx(0)
    , _ny(0)
{
}

double
SplineWarpField::featherRamp(double t,
                             double fallOff)
{
    if (!(t > 0.)) {
        return 1.;
    }
    if (t >= 1.) {
        return 0.;
    }
    if (!(fallOff > 0.)) {
        fallOff = 1.;
    }
    // The Roto renderer's feather mesh: across the feather, position follows a cubic Bezier with
    // these inner control points while the opacity goes linearly from 1 to 0.
    const double f2 = fallOff * fallOff;
    const double c1 = 1. / (2. * f2 + 1.);
    const double c2 = 2. / (f2 + 2.);
    double lo = 0., hi = 1.;
    for (int i = 0; i < 52; ++i) {
        const double s = 0.5 * (lo + hi);
        const double u = 1. - s;
        const double x = 3. * u * u * s * c1 + 3. * u * s * s * c2 + s * s * s;
        if (x < t) {
            lo = s;
        } else {
            hi = s;
        }
    }

    return 1. - 0.5 * (lo + hi);
}

bool
SplineWarpField::insideAnyFeather(double x,
                                  double y) const
{
    for (std::size_t b = 0; b < _boundaries.size(); ++b) {
        if (splineWarpPointInPolygon(_boundaries[b].feather, x, y)) {
            return true;
        }
    }

    return false;
}

double
SplineWarpField::nodeWeight(double x,
                            double y) const
{
    double weight = 0.;

    for (std::size_t b = 0; b < _boundaries.size() && weight < 1.; ++b) {
        const SplineWarpBoundaryShape& shape = _boundaries[b];
        if (!splineWarpPointInPolygon(shape.feather, x, y)) {
            continue;
        }
        if (splineWarpPointInPolygon(shape.curve, x, y)) {
            weight = 1.;
            break;
        }
        const double dIn = splineWarpDistanceToPolyline(shape.curve, x, y);
        const double dOut = splineWarpDistanceToPolyline(shape.feather, x, y);
        const double sum = dIn + dOut;
        const double t = (sum > 0.) ? dIn / sum : 0.;
        weight = std::max(weight, featherRamp(t, shape.fallOff));
    }

    return weight;
}

SplineWarpField::SplineWarpField(const SplineWarpTps& map,
                                 const std::vector<SplineWarpBoundaryShape>& boundaries,
                                 const RectI& window,
                                 double scaleX,
                                 double scaleY,
                                 double fieldResolution,
                                 const SplineWarpAbortProbe& aborted)
    : _window(window)
    , _scaleX((scaleX > 0.) ? scaleX : 1.)
    , _scaleY((scaleY > 0.) ? scaleY : 1.)
    , _step((fieldResolution > 0.) ? fieldResolution : 1.)
    , _identity(true)
    , _boundaries(boundaries)
    , _i0(0)
    , _j0(0)
    , _nx(0)
    , _ny(0)
{
    build(&map, 0, aborted);
}

SplineWarpField::SplineWarpField(const SplineWarpMesh& mesh,
                                 const std::vector<SplineWarpBoundaryShape>& boundaries,
                                 const RectI& window,
                                 double scaleX,
                                 double scaleY,
                                 double fieldResolution,
                                 const SplineWarpAbortProbe& aborted)
    : _window(window)
    , _scaleX((scaleX > 0.) ? scaleX : 1.)
    , _scaleY((scaleY > 0.) ? scaleY : 1.)
    , _step((fieldResolution > 0.) ? fieldResolution : 1.)
    , _identity(true)
    , _boundaries(boundaries)
    , _i0(0)
    , _j0(0)
    , _nx(0)
    , _ny(0)
{
    if (mesh.usesFallback()) {
        build(&mesh.getFallback(), 0, aborted);
    } else {
        build(0, &mesh, aborted);
    }
}

SplineWarpField::SplineWarpField(const SplineWarpField& from,
                                 const RectI& window)
    : _window(window)
    , _scaleX(from._scaleX)
    , _scaleY(from._scaleY)
    , _step(from._step)
    , _identity(true)
    , _boundaries(from._boundaries)
    , _i0(0)
    , _j0(0)
    , _nx(0)
    , _ny(0)
{
    if (window.isNull()) {
        return;
    }
    if (!from._window.contains(window)) {
        throw std::invalid_argument("SplineWarpField: the window is not within the field's");
    }
    // The grid is within from's, none of whose points moved.
    if (from._identity) {
        return;
    }
    layOutGrid();
    const int di = _i0 - from._i0;
    const int dj = _j0 - from._j0;
    if ((di < 0) || (dj < 0) || (di + _nx > from._nx) || (dj + _ny > from._ny)) {
        throw std::logic_error("SplineWarpField: the grid is not within the field's");
    }
    const std::size_t count = (std::size_t)_nx * (std::size_t)_ny;
    _sourceX.resize(count);
    _sourceY.resize(count);
    _weight.resize(count);
    for (int j = 0; j < _ny; ++j) {
        const std::size_t src = (std::size_t)(dj + j) * from._nx + di;
        const std::size_t dst = (std::size_t)j * _nx;
        std::copy(from._sourceX.begin() + src, from._sourceX.begin() + src + _nx, _sourceX.begin() + dst);
        std::copy(from._sourceY.begin() + src, from._sourceY.begin() + src + _nx, _sourceY.begin() + dst);
        std::copy(from._weight.begin() + src, from._weight.begin() + src + _nx, _weight.begin() + dst);
    }
    finish();
}

void
SplineWarpField::layOutGrid()
{
    // Pixel centres of the window, in canonical coordinates; one grid point beyond them on the
    // low side and two on the high side, so every bilinear cell has central differences.
    const double cx1 = (_window.x1 + 0.5) / _scaleX;
    const double cx2 = (_window.x2 - 0.5) / _scaleX;
    const double cy1 = (_window.y1 + 0.5) / _scaleY;
    const double cy2 = (_window.y2 - 0.5) / _scaleY;
    _i0 = (int)std::floor(cx1 / _step) - 1;
    _j0 = (int)std::floor(cy1 / _step) - 1;
    _nx = (int)std::floor(cx2 / _step) + 2 - _i0 + 1;
    _ny = (int)std::floor(cy2 / _step) + 2 - _j0 + 1;
}

void
SplineWarpField::build(const SplineWarpTps* map,
                       const SplineWarpMesh* mesh,
                       const SplineWarpAbortProbe& aborted)
{
    if (_window.isNull() || (map && map->isIdentity()) || (!map && (!mesh || mesh->isIdentity()))) {
        return;
    }
    layOutGrid();

    const std::size_t count = (std::size_t)_nx * (std::size_t)_ny;
    _sourceX.resize(count);
    _sourceY.resize(count);
    _weight.assign(count, _boundaries.empty() ? 1. : 0.);

    std::vector<Bounds> featherBounds;
    for (std::size_t b = 0; b < _boundaries.size(); ++b) {
        featherBounds.push_back(boundsOf(_boundaries[b].feather));
    }
    if (!map && !mesh->rasterize(_i0, _j0, _nx, _ny, _step, _sourceX.data(), _sourceY.data(), aborted)) {
        throw SplineWarpBuildAborted();
    }

    // The probe only answers on this thread, so the bands on pool threads read its answer through
    // cancel.
    RenderCancellation cancel([&aborted]() {
        return aborted && aborted();
    });
    const std::vector<RectI> bands = rowBandsOf(RectI(0, 0, _nx, _ny), kMinParallelGridPoints);
    parallelForCancellable((int)bands.size(), (int)bands.size(), cancel, [&](int band) {
        for (int j = bands[band].y1; j < bands[band].y2; ++j) {
            AbortPollHook::reached("SplineWarpFieldRows");
            if (cancel.check()) {
                throw SplineWarpBuildAborted();
            }
            const double y = (_j0 + j) * _step;
            for (int i = 0; i < _nx; ++i) {
                const double x = (_i0 + i) * _step;
                const std::size_t idx = (std::size_t)j * _nx + i;
                double w = 1.;
                if (!_boundaries.empty()) {
                    bool near = false;
                    for (std::size_t b = 0; b < featherBounds.size() && !near; ++b) {
                        near = featherBounds[b].contains(x, y);
                    }
                    w = near ? nodeWeight(x, y) : 0.;
                    _weight[idx] = w;
                }
                if (w > 0.) {
                    const Point s = map ? map->evaluate(x, y) : splineWarpPoint(_sourceX[idx], _sourceY[idx]);
                    _sourceX[idx] = x + w * (s.x - x);
                    _sourceY[idx] = y + w * (s.y - y);
                } else {
                    _sourceX[idx] = x;
                    _sourceY[idx] = y;
                }
            }
        }
    });
    if (cancel.check()) {
        throw SplineWarpBuildAborted();
    }
    finish();
}

void
SplineWarpField::finish()
{
    bool moved = false;
    for (int j = 0; j < _ny && !moved; ++j) {
        const double y = (_j0 + j) * _step;
        for (int i = 0; i < _nx && !moved; ++i) {
            const std::size_t idx = (std::size_t)j * _nx + i;
            moved = (_sourceX[idx] != (_i0 + i) * _step) || (_sourceY[idx] != y);
        }
    }
    if (!moved) {
        _sourceX.clear();
        _sourceY.clear();
        _weight.clear();
        _nx = _ny = 0;

        return;
    }
    _identity = false;

    const std::size_t count = (std::size_t)_nx * (std::size_t)_ny;
    _jacobian.resize(count * 4);
    for (int j = 0; j < _ny; ++j) {
        const int jm = std::max(0, j - 1);
        const int jp = std::min(_ny - 1, j + 1);
        for (int i = 0; i < _nx; ++i) {
            const int im = std::max(0, i - 1);
            const int ip = std::min(_nx - 1, i + 1);
            const std::size_t idx = (std::size_t)j * _nx + i;
            const double hx = (ip - im) * _step;
            const double hy = (jp - jm) * _step;
            const std::size_t xm = (std::size_t)j * _nx + im, xp = (std::size_t)j * _nx + ip;
            const std::size_t ym = (std::size_t)jm * _nx + i, yp = (std::size_t)jp * _nx + i;
            double* J = &_jacobian[idx * 4];
            J[0] = (hx > 0.) ? (_sourceX[xp] - _sourceX[xm]) / hx : 1.;
            J[1] = (hy > 0.) ? (_sourceX[yp] - _sourceX[ym]) / hy : 0.;
            J[2] = (hx > 0.) ? (_sourceY[xp] - _sourceY[xm]) / hx : 0.;
            J[3] = (hy > 0.) ? (_sourceY[yp] - _sourceY[ym]) / hy : 1.;
        }
    }
}

void
SplineWarpField::cellOf(double x,
                        double y,
                        int* ix,
                        int* iy,
                        double* fx,
                        double* fy) const
{
    const double gx = x / _step - _i0;
    const double gy = y / _step - _j0;
    int i = (int)std::floor(gx);
    int j = (int)std::floor(gy);

    i = std::max(0, std::min(i, _nx - 2));
    j = std::max(0, std::min(j, _ny - 2));
    *ix = i;
    *iy = j;
    *fx = std::max(0., std::min(1., gx - i));
    *fy = std::max(0., std::min(1., gy - j));
}

RectD
SplineWarpField::getSourceBounds() const
{
    RectD bounds(_window.x1 / _scaleX, _window.y1 / _scaleY, _window.x2 / _scaleX, _window.y2 / _scaleY);

    // The field is bilinear between grid points, so the grid's sources bound the pixels'; each
    // grows by half the pixel footprint its Jacobian gives, which a filter may read.
    for (std::size_t k = 0; k < _sourceX.size(); ++k) {
        double hx = 0.;
        double hy = 0.;
        if (_jacobian.size() == _sourceX.size() * 4) {
            const double* J = &_jacobian[k * 4];
            hx = 0.5 * (std::fabs(J[0]) / _scaleX + std::fabs(J[1]) / _scaleY);
            hy = 0.5 * (std::fabs(J[2]) / _scaleX + std::fabs(J[3]) / _scaleY);
        }
        bounds.merge(_sourceX[k] - hx, _sourceY[k] - hy, _sourceX[k] + hx, _sourceY[k] + hy);
    }

    return bounds;
}

void
SplineWarpField::getLargestKernelScales(double* scaleX,
                                        double* scaleY) const
{
    const double ratioXY = _scaleX / _scaleY;
    const double ratioYX = _scaleY / _scaleX;

    *scaleX = 1.;
    *scaleY = 1.;
    for (std::size_t k = 0; k + 4 <= _jacobian.size(); k += 4) {
        const double* J = &_jacobian[k];
        *scaleX = std::max(*scaleX, Resampler::kernelScale(J[0], J[1] * ratioXY));
        *scaleY = std::max(*scaleY, Resampler::kernelScale(J[2] * ratioYX, J[3]));
    }
}

Point
SplineWarpField::getSource(double x,
                           double y) const
{
    if (_identity || (!_boundaries.empty() && !insideAnyFeather(x, y))) {
        return splineWarpPoint(x, y);
    }
    int i, j;
    double fx, fy;
    cellOf(x, y, &i, &j, &fx, &fy);
    const std::size_t a = (std::size_t)j * _nx + i;
    const std::size_t b = a + 1;
    const std::size_t c = a + _nx;
    const std::size_t d = c + 1;

    return splineWarpPoint((1. - fy) * ((1. - fx) * _sourceX[a] + fx * _sourceX[b]) + fy * ((1. - fx) * _sourceX[c] + fx * _sourceX[d]),
                           (1. - fy) * ((1. - fx) * _sourceY[a] + fx * _sourceY[b]) + fy * ((1. - fx) * _sourceY[c] + fx * _sourceY[d]));
}

void
SplineWarpField::getJacobian(double x,
                             double y,
                             double jacobian[4]) const
{
    if (_identity || (!_boundaries.empty() && !insideAnyFeather(x, y))) {
        jacobian[0] = 1.;
        jacobian[1] = 0.;
        jacobian[2] = 0.;
        jacobian[3] = 1.;

        return;
    }
    int i, j;
    double fx, fy;
    cellOf(x, y, &i, &j, &fx, &fy);
    const double* a = &_jacobian[((std::size_t)j * _nx + i) * 4];
    const double* b = a + 4;
    const double* c = a + (std::size_t)_nx * 4;
    const double* d = c + 4;
    for (int k = 0; k < 4; ++k) {
        jacobian[k] = (1. - fy) * ((1. - fx) * a[k] + fx * b[k]) + fy * ((1. - fx) * c[k] + fx * d[k]);
    }
}

double
SplineWarpField::getWeight(double x,
                           double y) const
{
    if (_boundaries.empty()) {
        return 1.;
    }
    if (!insideAnyFeather(x, y)) {
        return 0.;
    }
    if (_identity) {
        return nodeWeight(x, y);
    }
    int i, j;
    double fx, fy;
    cellOf(x, y, &i, &j, &fx, &fy);
    const std::size_t a = (std::size_t)j * _nx + i;
    const std::size_t b = a + 1;
    const std::size_t c = a + _nx;
    const std::size_t d = c + 1;

    return (1. - fy) * ((1. - fx) * _weight[a] + fx * _weight[b]) + fy * ((1. - fx) * _weight[c] + fx * _weight[d]);
}

void
SplineWarpField::getRow(int y,
                        int x1,
                        int x2,
                        float* sx,
                        float* sy,
                        float* jacobian) const
{
    const int n = x2 - x1;

    if (n <= 0) {
        return;
    }
    const double cy = (y + 0.5) / _scaleY;

    std::vector<unsigned char> inside;
    const bool feathers = !_identity && !_boundaries.empty();
    if (feathers) {
        rowInsideFeathers(y, x1, x2, &inside);
    }

    const double ratioXY = _scaleX / _scaleY;
    const double ratioYX = _scaleY / _scaleX;
    for (int k = 0; k < n; ++k) {
        const int x = x1 + k;
        const double cx = (x + 0.5) / _scaleX;
        const bool warped = !_identity && (!feathers || inside[k]);
        if (!warped) {
            sx[k] = (float)(x + 0.5);
            sy[k] = (float)(y + 0.5);
            if (jacobian) {
                float* J = jacobian + 4 * k;
                J[0] = 1.f;
                J[1] = 0.f;
                J[2] = 0.f;
                J[3] = 1.f;
            }
            continue;
        }
        int i, j;
        double fx, fy;
        cellOf(cx, cy, &i, &j, &fx, &fy);
        const std::size_t a = (std::size_t)j * _nx + i;
        const std::size_t b = a + 1;
        const std::size_t c = a + _nx;
        const std::size_t d = c + 1;
        const double srcX = (1. - fy) * ((1. - fx) * _sourceX[a] + fx * _sourceX[b]) + fy * ((1. - fx) * _sourceX[c] + fx * _sourceX[d]);
        const double srcY = (1. - fy) * ((1. - fx) * _sourceY[a] + fx * _sourceY[b]) + fy * ((1. - fx) * _sourceY[c] + fx * _sourceY[d]);
        sx[k] = (float)(srcX * _scaleX);
        sy[k] = (float)(srcY * _scaleY);
        if (jacobian) {
            const double* ja = &_jacobian[a * 4];
            const double* jb = &_jacobian[b * 4];
            const double* jc = &_jacobian[c * 4];
            const double* jd = &_jacobian[d * 4];
            double J[4];
            for (int m = 0; m < 4; ++m) {
                J[m] = (1. - fy) * ((1. - fx) * ja[m] + fx * jb[m]) + fy * ((1. - fx) * jc[m] + fx * jd[m]);
            }
            float* out = jacobian + 4 * k;
            out[0] = (float)J[0];
            out[1] = (float)(J[1] * ratioXY);
            out[2] = (float)(J[2] * ratioYX);
            out[3] = (float)J[3];
        }
    }
} // SplineWarpField::getRow

void
SplineWarpField::mapPoints(std::size_t n,
                           double* sx,
                           double* sy,
                           double* jacobian) const
{
    if (_identity) {
        return;
    }
    const bool feathers = !_boundaries.empty();
    const double ratioXY = _scaleX / _scaleY;
    const double ratioYX = _scaleY / _scaleX;
    for (std::size_t k = 0; k < n; ++k) {
        if (!std::isfinite(sx[k]) || !std::isfinite(sy[k])) {
            continue;
        }
        const double cx = sx[k] / _scaleX;
        const double cy = sy[k] / _scaleY;
        if (feathers && !containingPixelInsideFeathers(sx[k], sy[k])) {
            continue;
        }
        int i, j;
        double fx, fy;
        cellOf(cx, cy, &i, &j, &fx, &fy);
        const std::size_t a = (std::size_t)j * _nx + i;
        const std::size_t b = a + 1;
        const std::size_t c = a + _nx;
        const std::size_t d = c + 1;
        sx[k] = _scaleX * ((1. - fy) * ((1. - fx) * _sourceX[a] + fx * _sourceX[b]) + fy * ((1. - fx) * _sourceX[c] + fx * _sourceX[d]));
        sy[k] = _scaleY * ((1. - fy) * ((1. - fx) * _sourceY[a] + fx * _sourceY[b]) + fy * ((1. - fx) * _sourceY[c] + fx * _sourceY[d]));
        if (!jacobian) {
            continue;
        }
        const double* ja = &_jacobian[a * 4];
        const double* jb = &_jacobian[b * 4];
        const double* jc = &_jacobian[c * 4];
        const double* jd = &_jacobian[d * 4];
        double D[4];
        for (int m = 0; m < 4; ++m) {
            D[m] = (1. - fy) * ((1. - fx) * ja[m] + fx * jb[m]) + fy * ((1. - fx) * jc[m] + fx * jd[m]);
        }
        D[1] *= ratioXY;
        D[2] *= ratioYX;
        double* J = &jacobian[k * 4];
        const double j0 = J[0], j1 = J[1], j2 = J[2], j3 = J[3];
        J[0] = D[0] * j0 + D[1] * j2;
        J[1] = D[0] * j1 + D[1] * j3;
        J[2] = D[2] * j0 + D[3] * j2;
        J[3] = D[2] * j1 + D[3] * j3;
    }
} // SplineWarpField::mapPoints

bool
SplineWarpField::containingPixelInsideFeathers(double x,
                                               double y) const
{
    const double px = std::floor(x);
    const double py = std::floor(y);
    if (!(px >= _window.x1) || !(px < _window.x2) || !(py >= _window.y1) || !(py < _window.y2)) {
        return false;
    }

    return insideAnyFeather((px + 0.5) / _scaleX, (py + 0.5) / _scaleY);
}

void
SplineWarpField::rowInsideFeathers(int y,
                                   int x1,
                                   int x2,
                                   std::vector<unsigned char>* inside) const
{
    const int n = std::max(0, x2 - x1);
    const double cy = (y + 0.5) / _scaleY;

    inside->assign(n, 0);
    std::vector<double> crossings;
    for (std::size_t b = 0; b < _boundaries.size(); ++b) {
        // A pixel is inside when an odd number of the sorted crossings lie beyond it.
        crossings.clear();
        splineWarpPolygonRowCrossings(_boundaries[b].feather, cy, &crossings);
        std::sort(crossings.begin(), crossings.end());
        std::size_t passed = 0;
        for (int k = 0; k < n; ++k) {
            const double cx = (x1 + k + 0.5) / _scaleX;
            while (passed < crossings.size() && !(cx < crossings[passed])) {
                ++passed;
            }
            if ((crossings.size() - passed) % 2 == 1) {
                (*inside)[k] = 1;
            }
        }
    }
}

void
SplineWarpField::getGpuTables(std::vector<uint32_t>* words,
                              SplineWarpFieldGpuLayout* layout) const
{
    words->clear();
    *layout = SplineWarpFieldGpuLayout();
    if (_identity || _window.isNull()) {
        return;
    }
    const int width = _window.width();
    const int height = _window.height();
    const std::size_t count = (std::size_t)_nx * (std::size_t)_ny;
    const std::size_t featherStride = _boundaries.empty() ? 0 : ((std::size_t)width + 31) / 32;
    words->reserve(count * 8 + (std::size_t)(width + height) * 3 + featherStride * height);

    const auto pushFloat = [words](float v) {
        uint32_t u;
        std::memcpy(&u, &v, sizeof(u));
        words->push_back(u);
    };
    const auto pushDouble = [&pushFloat](double v) {
        const float hi = (float)v;
        pushFloat(hi);
        pushFloat((float)(v - (double)hi));
    };

    layout->nx = (uint32_t)_nx;
    layout->ny = (uint32_t)_ny;
    layout->i0 = _i0;
    layout->j0 = _j0;
    layout->step = _step;
    layout->scaleX = _scaleX;
    layout->scaleY = _scaleY;
    layout->window = _window;
    layout->nodes = (uint32_t)words->size();
    const double ratioXY = _scaleX / _scaleY;
    const double ratioYX = _scaleY / _scaleX;
    for (std::size_t k = 0; k < count; ++k) {
        pushDouble(_sourceX[k] * _scaleX);
        pushDouble(_sourceY[k] * _scaleY);
        const double* J = &_jacobian[k * 4];
        pushFloat((float)J[0]);
        pushFloat((float)(J[1] * ratioXY));
        pushFloat((float)(J[2] * ratioYX));
        pushFloat((float)J[3]);
    }

    // cellOf() is separable: its x half depends on x alone, its y half on y alone.
    layout->columns = (uint32_t)words->size();
    for (int x = _window.x1; x < _window.x2; ++x) {
        int i, j;
        double fx, fy;
        cellOf((x + 0.5) / _scaleX, 0., &i, &j, &fx, &fy);
        words->push_back((uint32_t)i);
        pushDouble(fx);
    }
    layout->rows = (uint32_t)words->size();
    for (int y = _window.y1; y < _window.y2; ++y) {
        int i, j;
        double fx, fy;
        cellOf(0., (y + 0.5) / _scaleY, &i, &j, &fx, &fy);
        words->push_back((uint32_t)j);
        pushDouble(fy);
    }

    if (featherStride > 0) {
        layout->feathers = (uint32_t)words->size();
        layout->featherStride = (uint32_t)featherStride;
        words->resize(words->size() + featherStride * height, 0u);
        std::vector<unsigned char> inside;
        for (int y = _window.y1; y < _window.y2; ++y) {
            rowInsideFeathers(y, _window.x1, _window.x2, &inside);
            uint32_t* row = &(*words)[layout->feathers + (std::size_t)(y - _window.y1) * featherStride];
            for (int k = 0; k < width; ++k) {
                if (inside[k]) {
                    row[k / 32] |= 1u << (k % 32);
                }
            }
        }
    }
} // SplineWarpField::getGpuTables

std::vector<double>
SplineWarpFieldCache::getResolutions() const
{
    std::vector<double> ret;
    const std::list<Key> keys = _cache.getKeys();

    for (std::list<Key>::const_iterator it = keys.begin(); it != keys.end(); ++it) {
        ret.push_back(it->resolution);
    }

    return ret;
}

SplineWarpFieldConstPtr
SplineWarpFieldCache::get(const Key& key,
                          const std::function<SplineWarpField()>& solve,
                          const SplineWarpAbortProbe& aborted)
{
    const std::function<bool(const Key&)> covers = [&key](const Key& cached) {
        return !key.window.isNull() && key.sameWarp(cached) && cached.window.contains(key.window);
    };

    return _cache.get(key, covers, [&](const SplineWarpFieldConstPtr& cover) {
        if (cover) {
            return SplineWarpField(*cover, key.window);
        }
        ++_solves;

        return solve();
    }, aborted);
}

SplineWarpFieldConstPtr
SplineWarpFieldCache::get(U64 warpHash,
                          const SplineWarpTps& map,
                          const std::vector<SplineWarpBoundaryShape>& boundaries,
                          const RectI& window,
                          double scaleX,
                          double scaleY,
                          double fieldResolution,
                          const SplineWarpAbortProbe& aborted)
{
    Key key;

    key.mesh = false;
    key.hash = warpHash;
    key.scaleX = scaleX;
    key.scaleY = scaleY;
    key.resolution = fieldResolution;
    key.window = window;

    return get(key, [&]() {
        return SplineWarpField(map, boundaries, window, scaleX, scaleY, fieldResolution, aborted);
    }, aborted);
}

SplineWarpFieldConstPtr
SplineWarpFieldCache::get(U64 warpHash,
                          const SplineWarpMesh& mesh,
                          const std::vector<SplineWarpBoundaryShape>& boundaries,
                          const RectI& window,
                          double scaleX,
                          double scaleY,
                          double fieldResolution,
                          const SplineWarpAbortProbe& aborted)
{
    Key key;

    key.mesh = true;
    key.hash = warpHash;
    key.scaleX = scaleX;
    key.scaleY = scaleY;
    key.resolution = fieldResolution;
    key.window = window;

    return get(key, [&]() {
        return SplineWarpField(mesh, boundaries, window, scaleX, scaleY, fieldResolution, aborted);
    }, aborted);
}

NATRON_NAMESPACE_EXIT
