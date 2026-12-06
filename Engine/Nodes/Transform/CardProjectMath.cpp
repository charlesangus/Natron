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

#include "CardProjectMath.h"

#include <algorithm>
#include <cmath>

NATRON_NAMESPACE_ENTER

namespace CardProjectMath {
namespace {
    bool
    isFinite(const TransformMath::Mat3& m)
    {
        for (int k = 0; k < 9; ++k) {
            if (!std::isfinite(m.m[k])) {
                return false;
            }
        }

        return true;
    }

    // The w of the camera at card point (u, v).
    double
    cardW(const TransformMath::Mat3& cardToImage,
          double u,
          double v)
    {
        return cardToImage.m[6] * u + cardToImage.m[7] * v + cardToImage.m[8];
    }

    bool
    solve2(double a,
           double b,
           double c,
           double d,
           double e,
           double f,
           double* x,
           double* y)
    {
        const double det = a * d - b * c;

        if (det == 0. || !std::isfinite(det)) {
            return false;
        }
        *x = (e * d - b * f) / det;
        *y = (a * f - e * c) / det;

        return std::isfinite(*x) && std::isfinite(*y);
    }

    // The camera-space point at depth z (negative in front) under frame point (u, v).
    bool
    unproject(const FrameMatrix& k,
              double u,
              double v,
              double z,
              std::array<double, 3>* p)
    {
        double x = 0.;
        double y = 0.;

        if (!solve2(k[0] - u * k[3], k[4] - u * k[7], k[1] - v * k[3], k[5] - v * k[7],
                    u * (z * k[11] + k[15]) - (z * k[8] + k[12]), v * (z * k[11] + k[15]) - (z * k[9] + k[13]), &x, &y)) {
            return false;
        }
        *p = { x, y, z };

        return true;
    }

    std::array<double, 3>
    rowTransform(const FrameMatrix& m,
                 const std::array<double, 3>& p)
    {
        std::array<double, 3> out;

        for (int j = 0; j < 3; ++j) {
            out[std::size_t(j)] = p[0] * m[std::size_t(j)] + p[1] * m[std::size_t(4 + j)] + p[2] * m[std::size_t(8 + j)] + m[std::size_t(12 + j)];
        }

        return out;
    }

    void
    orderAxes(GeoRotateOrderEnum order,
              int* i,
              int* j,
              int* k)
    {
        static const int kAxes[6][3] = { { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 } };
        const int o = (order >= 0 && order < 6) ? int(order) : 0;

        *i = kAxes[o][0];
        *j = kAxes[o][1];
        *k = kAxes[o][2];
    }

    bool
    translatesBeforeRotating(GeoTransformOrderEnum order)
    {
        return order == eGeoTransformOrderSTR || order == eGeoTransformOrderTSR || order == eGeoTransformOrderTRS;
    }
} // namespace

TransformMath::Mat3
cardToFrame(const FrameMatrix& c,
            const GeoMatrix4& m)
{
    static const int kOut[3] = { 0, 1, 3 };
    TransformMath::Mat3 g;

    for (int row = 0; row < 3; ++row) {
        const int j = kOut[row];
        double cu = 0.;
        double cv = 0.;
        double c1 = c[std::size_t(12 + j)];
        for (int i = 0; i < 3; ++i) {
            const double cij = c[std::size_t(i * 4 + j)];
            cu += m[std::size_t(i * 4 + 0)] * cij;
            cv += m[std::size_t(i * 4 + 1)] * cij;
            c1 += m[std::size_t(i * 4 + 3)] * cij;
        }
        g.m[row * 3 + 0] = cu;
        g.m[row * 3 + 1] = cv;
        g.m[row * 3 + 2] = c1;
    }

    return g;
}

TransformMath::Mat3
frameToCanonical(const RectD& frame)
{
    return TransformMath::Mat3(frame.width(), 0., frame.x1, 0., frame.height(), frame.y1, 0., 0., 1.);
}

Projection
build(const Camera& projection,
      const Camera& render,
      const Card& card,
      bool backFaceCull)
{
    Projection p;
    const TransformMath::Mat3 gProjection = cardToFrame(projection.worldToFrame, card.world);
    const TransformMath::Mat3 gRender = cardToFrame(render.worldToFrame, card.world);

    p.cardToSource = frameToCanonical(projection.frame) * gProjection;
    p.cardToOutput = frameToCanonical(render.frame) * gRender;
    p.halfWidth = std::abs(card.width) * 0.5;
    p.halfHeight = std::abs(card.height) * 0.5;
    // The card's normal faces the camera exactly when the card's u and v axes keep their handedness on the frame.
    p.culled = backFaceCull && !(gRender.determinant() > 0.);
    if (p.culled || p.halfWidth <= 0. || p.halfHeight <= 0. || !isFinite(p.cardToSource) || !isFinite(p.cardToOutput)) {
        return p;
    }
    TransformMath::Mat3 sourceToCard;
    if (!p.cardToOutput.inverse(&p.outputToCard) || !p.cardToSource.inverse(&sourceToCard) || !isFinite(p.outputToCard) || !isFinite(sourceToCard)) {
        return p;
    }
    bool frontOfProjection = false;
    bool frontOfRender = false;
    for (int c = 0; c < 4; ++c) {
        const double u = (c & 1) ? p.halfWidth : -p.halfWidth;
        const double v = (c & 2) ? p.halfHeight : -p.halfHeight;
        frontOfProjection = frontOfProjection || cardW(p.cardToSource, u, v) > 0.;
        frontOfRender = frontOfRender || cardW(p.cardToOutput, u, v) > 0.;
    }
    if (!frontOfProjection || !frontOfRender) {
        return p;
    }
    p.forward = p.cardToOutput * sourceToCard;
    p.inverse = p.cardToSource * p.outputToCard;
    p.valid = true;

    return p;
}

bool
outputToSource(const Projection& p,
               double ox,
               double oy,
               double* sx,
               double* sy)
{
    if (!p.valid) {
        return false;
    }
    const TransformMath::Point3 c = p.outputToCard * TransformMath::Point3(ox, oy, 1.);
    if (c.z == 0. || !std::isfinite(c.z)) {
        return false;
    }
    const double u = c.x / c.z;
    const double v = c.y / c.z;
    if (!(std::abs(u) <= p.halfWidth) || !(std::abs(v) <= p.halfHeight)) {
        return false;
    }
    if (!(cardW(p.cardToOutput, u, v) > 0.)) {
        return false;
    }
    const TransformMath::Point3 s = p.cardToSource * TransformMath::Point3(u, v, 1.);
    if (!(s.z > 0.)) {
        return false;
    }
    *sx = s.x / s.z;
    *sy = s.y / s.z;

    return std::isfinite(*sx) && std::isfinite(*sy);
}

bool
cardSourceBounds(const Projection& p,
                 RectD* bounds)
{
    if (!p.valid) {
        return false;
    }
    bool first = true;
    for (int c = 0; c < 4; ++c) {
        const double u = (c & 1) ? p.halfWidth : -p.halfWidth;
        const double v = (c & 2) ? p.halfHeight : -p.halfHeight;
        const TransformMath::Point3 s = p.cardToSource * TransformMath::Point3(u, v, 1.);
        if (!(s.z > 0.)) {
            return false;
        }
        const double x = s.x / s.z;
        const double y = s.y / s.z;
        if (first) {
            bounds->set(x, y, x, y);
            first = false;
        } else {
            bounds->x1 = std::min(bounds->x1, x);
            bounds->y1 = std::min(bounds->y1, y);
            bounds->x2 = std::max(bounds->x2, x);
            bounds->y2 = std::max(bounds->y2, y);
        }
    }

    return true;
}

bool
windowSourceBounds(const Projection& p,
                   const RectD& window,
                   RectD* bounds)
{
    if (!p.valid) {
        return false;
    }
    const TransformMath::Mat3& h = p.inverse;
    double x[4];
    double y[4];
    double w[4];
    for (int c = 0; c < 4; ++c) {
        const TransformMath::Point3 s = h * TransformMath::Point3((c & 1) ? window.x2 : window.x1, (c & 2) ? window.y2 : window.y1, 1.);
        x[c] = s.x;
        y[c] = s.y;
        w[c] = s.z;
    }
    // The denominator is linear over the window, so one sign at the corners keeps the horizon out of it.
    const bool positive = w[0] > 0. && w[1] > 0. && w[2] > 0. && w[3] > 0.;
    const bool negative = w[0] < 0. && w[1] < 0. && w[2] < 0. && w[3] < 0.;
    if (!positive && !negative) {
        return false;
    }
    for (int c = 0; c < 4; ++c) {
        const double sx = x[c] / w[c];
        const double sy = y[c] / w[c];
        if (c == 0) {
            bounds->set(sx, sy, sx, sy);
        } else {
            bounds->x1 = std::min(bounds->x1, sx);
            bounds->y1 = std::min(bounds->y1, sy);
            bounds->x2 = std::max(bounds->x2, sx);
            bounds->y2 = std::max(bounds->y2, sy);
        }
    }

    return std::isfinite(bounds->x1) && std::isfinite(bounds->y1) && std::isfinite(bounds->x2) && std::isfinite(bounds->y2);
}

GeoMatrix4
cardMatrix(const std::array<double, 3>& translate,
           const std::array<double, 3>& rotateDegrees,
           const std::array<double, 3>& scale,
           double uniformScale,
           GeoTransformOrderEnum transformOrder,
           GeoRotateOrderEnum rotateOrder)
{
    const std::array<double, 3> s = { scale[0] * uniformScale, scale[1] * uniformScale, scale[2] * uniformScale };
    const std::array<double, 3> zero = { 0., 0., 0. };

    return geoComposeTransform(translate, rotateDegrees, s, zero, zero, zero, transformOrder, rotateOrder);
}

std::array<double, 3>
eulerDegrees(const std::array<double, 9>& r,
             GeoRotateOrderEnum rotateOrder)
{
    int i = 0;
    int j = 1;
    int k = 2;

    orderAxes(rotateOrder, &i, &j, &k);
    const double s = ((j - i + 3) % 3 == 1) ? 1. : -1.;
    const auto at = [&r](int row, int col) {
        return r[std::size_t(row * 3 + col)];
    };
    const double sinBeta = std::max(-1., std::min(1., -s * at(k, i)));
    const double beta = std::asin(sinBeta);
    double alpha = 0.;
    double gamma = 0.;
    if (std::hypot(at(k, j), at(k, k)) > 1e-9) {
        alpha = std::atan2(s * at(k, j), at(k, k));
        gamma = std::atan2(s * at(j, i), at(i, i));
    } else {
        // Gimbal lock: only the sum of the first and last angles is defined, so the last is taken as 0.
        alpha = std::atan2(-s * at(j, k), at(j, j));
    }
    std::array<double, 3> out = { 0., 0., 0. };
    out[std::size_t(i)] = alpha * 180. / M_PI;
    out[std::size_t(j)] = beta * 180. / M_PI;
    out[std::size_t(k)] = gamma * 180. / M_PI;

    return out;
}

bool
placeInFront(const FrameMatrix& cameraToWorld,
             const FrameMatrix& cameraToFrame,
             double distance,
             GeoTransformOrderEnum transformOrder,
             GeoRotateOrderEnum rotateOrder,
             Placement* placement)
{
    if (!(distance > 0.)) {
        return false;
    }
    const double z = -distance;
    std::array<double, 3> centre;
    std::array<double, 3> left;
    std::array<double, 3> right;
    std::array<double, 3> bottom;
    std::array<double, 3> top;
    if (!unproject(cameraToFrame, 0.5, 0.5, z, &centre) || !unproject(cameraToFrame, 0., 0.5, z, &left) || !unproject(cameraToFrame, 1., 0.5, z, &right) || !unproject(cameraToFrame, 0.5, 0., z, &bottom) || !unproject(cameraToFrame, 0.5, 1., z, &top)) {
        return false;
    }
    placement->width = std::hypot(right[0] - left[0], right[1] - left[1]);
    placement->height = std::hypot(top[0] - bottom[0], top[1] - bottom[1]);
    if (!(placement->width > 0.) || !(placement->height > 0.)) {
        return false;
    }
    // The camera's axes, without any scale it carries, as a column-vector rotation.
    std::array<double, 9> r;
    for (int c = 0; c < 3; ++c) {
        const double len = std::sqrt(cameraToWorld[std::size_t(c * 4)] * cameraToWorld[std::size_t(c * 4)] + cameraToWorld[std::size_t(c * 4 + 1)] * cameraToWorld[std::size_t(c * 4 + 1)] + cameraToWorld[std::size_t(c * 4 + 2)] * cameraToWorld[std::size_t(c * 4 + 2)]);
        if (!(len > 0.)) {
            return false;
        }
        for (int row = 0; row < 3; ++row) {
            r[std::size_t(row * 3 + c)] = cameraToWorld[std::size_t(c * 4 + row)] / len;
        }
    }
    const std::array<double, 3> worldCentre = rowTransform(cameraToWorld, centre);
    placement->rotateDegrees = eulerDegrees(r, rotateOrder);
    const std::array<double, 3> unitScale = { 1., 1., 1. };
    const GeoMatrix4 rotation = cardMatrix({ 0., 0., 0. }, placement->rotateDegrees, unitScale, 1., eGeoTransformOrderSRT, rotateOrder);
    if (translatesBeforeRotating(transformOrder)) {
        for (int row = 0; row < 3; ++row) {
            double t = 0.;
            for (int c = 0; c < 3; ++c) {
                t += rotation[std::size_t(c * 4 + row)] * worldCentre[std::size_t(c)];
            }
            placement->translate[std::size_t(row)] = t;
        }
    } else {
        placement->translate = worldCentre;
    }

    return true;
}
} // namespace CardProjectMath

NATRON_NAMESPACE_EXIT
