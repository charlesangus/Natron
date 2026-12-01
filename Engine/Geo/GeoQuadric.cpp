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

#include "GeoQuadric.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

NATRON_NAMESPACE_ENTER

GeoQuadric
GeoQuadric::fromPlane(const Vec3& n,
                      double d,
                      double weight)
{
    GeoQuadric q;
    q._a00 = weight * n[0] * n[0];
    q._a01 = weight * n[0] * n[1];
    q._a02 = weight * n[0] * n[2];
    q._a11 = weight * n[1] * n[1];
    q._a12 = weight * n[1] * n[2];
    q._a22 = weight * n[2] * n[2];
    q._b0 = weight * d * n[0];
    q._b1 = weight * d * n[1];
    q._b2 = weight * d * n[2];
    q._c = weight * d * d;

    return q;
}

GeoQuadric
GeoQuadric::fromPoint(const Vec3& point,
                      double weight)
{
    GeoQuadric q;
    q._a00 = weight;
    q._a11 = weight;
    q._a22 = weight;
    q._b0 = -weight * point[0];
    q._b1 = -weight * point[1];
    q._b2 = -weight * point[2];
    q._c = weight * (point[0] * point[0] + point[1] * point[1] + point[2] * point[2]);

    return q;
}

GeoQuadric&
GeoQuadric::operator+=(const GeoQuadric& o)
{
    _a00 += o._a00;
    _a01 += o._a01;
    _a02 += o._a02;
    _a11 += o._a11;
    _a12 += o._a12;
    _a22 += o._a22;
    _b0 += o._b0;
    _b1 += o._b1;
    _b2 += o._b2;
    _c += o._c;

    return *this;
}

double
GeoQuadric::evaluate(const Vec3& p) const
{
    const double x = p[0];
    const double y = p[1];
    const double z = p[2];

    return _a00 * x * x + _a11 * y * y + _a22 * z * z + 2. * (_a01 * x * y + _a02 * x * z + _a12 * y * z)
        + 2. * (_b0 * x + _b1 * y + _b2 * z) + _c;
}

bool
GeoQuadric::minimize(Vec3* p) const
{
    const double c00 = _a11 * _a22 - _a12 * _a12;
    const double c01 = _a02 * _a12 - _a01 * _a22;
    const double c02 = _a01 * _a12 - _a02 * _a11;
    const double det = _a00 * c00 + _a01 * c01 + _a02 * c02;
    const double scale = std::max({ std::abs(_a00), std::abs(_a11), std::abs(_a22), std::abs(_a01), std::abs(_a02), std::abs(_a12) });
    if (!(scale > 0.) || !(std::abs(det) > 1e-10 * scale * scale * scale)) {
        return false;
    }
    const double c11 = _a00 * _a22 - _a02 * _a02;
    const double c12 = _a01 * _a02 - _a00 * _a12;
    const double c22 = _a00 * _a11 - _a01 * _a01;
    const double inv = -1. / det;
    (*p)[0] = inv * (c00 * _b0 + c01 * _b1 + c02 * _b2);
    (*p)[1] = inv * (c01 * _b0 + c11 * _b1 + c12 * _b2);
    (*p)[2] = inv * (c02 * _b0 + c12 * _b1 + c22 * _b2);

    return std::isfinite((*p)[0]) && std::isfinite((*p)[1]) && std::isfinite((*p)[2]);
}

double
GeoQuadric::minimizeOnSegment(const Vec3& a,
                              const Vec3& b) const
{
    const Vec3 d { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
    auto applyA = [this](const Vec3& v) {
        return Vec3 { _a00 * v[0] + _a01 * v[1] + _a02 * v[2],
                      _a01 * v[0] + _a11 * v[1] + _a12 * v[2],
                      _a02 * v[0] + _a12 * v[1] + _a22 * v[2] };
    };
    const Vec3 ad = applyA(d);
    const double dAd = ad[0] * d[0] + ad[1] * d[1] + ad[2] * d[2];
    if (!(dAd > 0.)) {
        return 0.5;
    }
    const double aAd = ad[0] * a[0] + ad[1] * a[1] + ad[2] * a[2];
    const double bd = _b0 * d[0] + _b1 * d[1] + _b2 * d[2];
    const double t = -(aAd + bd) / dAd;

    return std::isfinite(t) ? std::clamp(t, 0., 1.) : 0.5;
}

GeoAttributeQuadric
GeoAttributeQuadric::fromTriangle(const Vec3& p0,
                                  const Vec3& p1,
                                  const Vec3& p2,
                                  double a0,
                                  double a1,
                                  double a2,
                                  double weight)
{
    GeoAttributeQuadric q;
    const Vec3 e1 { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
    const Vec3 e2 { p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2] };
    const Vec3 n { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
    const double n2 = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
    if (!(n2 > 0.) || !std::isfinite(n2)) {
        return q;
    }
    // g·e1 = a1 − a0 and g·e2 = a2 − a0 with g in the triangle's plane.
    const Vec3 e2xn { e2[1] * n[2] - e2[2] * n[1], e2[2] * n[0] - e2[0] * n[2], e2[0] * n[1] - e2[1] * n[0] };
    const Vec3 nxe1 { n[1] * e1[2] - n[2] * e1[1], n[2] * e1[0] - n[0] * e1[2], n[0] * e1[1] - n[1] * e1[0] };
    const double da1 = a1 - a0;
    const double da2 = a2 - a0;
    std::array<double, 4> h;
    for (int i = 0; i < 3; ++i) {
        h[(std::size_t)i] = (da1 * e2xn[(std::size_t)i] + da2 * nxe1[(std::size_t)i]) / n2;
    }
    h[3] = a0 - (h[0] * p0[0] + h[1] * p0[1] + h[2] * p0[2]);
    std::size_t k = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        for (std::size_t j = i; j < 4; ++j) {
            q._m[k++] = weight * h[i] * h[j];
        }
        q._b[i] = weight * h[i];
    }
    q._c = weight;

    return q;
}

GeoAttributeQuadric&
GeoAttributeQuadric::operator+=(const GeoAttributeQuadric& o)
{
    for (std::size_t i = 0; i < _m.size(); ++i) {
        _m[i] += o._m[i];
    }
    for (std::size_t i = 0; i < _b.size(); ++i) {
        _b[i] += o._b[i];
    }
    _c += o._c;

    return *this;
}

double
GeoAttributeQuadric::evaluate(const Vec3& p,
                              double a) const
{
    const std::array<double, 4> x { p[0], p[1], p[2], 1. };
    double quadratic = 0.;
    std::size_t k = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        for (std::size_t j = i; j < 4; ++j) {
            quadratic += (i == j ? 1. : 2.) * _m[k++] * x[i] * x[j];
        }
    }
    const double linear = _b[0] * x[0] + _b[1] * x[1] + _b[2] * x[2] + _b[3];

    return std::max(0., quadratic - 2. * a * linear + a * a * _c);
}

NATRON_NAMESPACE_EXIT
