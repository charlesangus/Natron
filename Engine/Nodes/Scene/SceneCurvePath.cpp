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

#include "SceneCurvePath.h"

#include <algorithm>
#include <cmath>

#include <pxr/usd/usdGeom/basisCurves.h>

NATRON_NAMESPACE_ENTER

namespace {
using PXR_NS::GfVec3d;
using PXR_NS::GfVec3f;

constexpr int kCubicTableSteps = 32;

GfVec3d
cubicPoint(const GfVec3d* b,
           double t)
{
    const double s = 1. - t;

    return (s * s * s) * b[0] + (3. * s * s * t) * b[1] + (3. * s * t * t) * b[2] + (t * t * t) * b[3];
}

GfVec3d
cubicTangent(const GfVec3d* b,
             double t)
{
    const double s = 1. - t;
    GfVec3d d = (3. * s * s) * (b[1] - b[0]) + (6. * s * t) * (b[2] - b[1]) + (3. * t * t) * (b[3] - b[2]);
    if (d.GetLengthSq() > 1e-24) {
        return d.GetNormalized();
    }
    // Coincident control points zero the derivative at the ends; the chord to the nearest
    // distinct control point still gives the direction the curve leaves or arrives in.
    const GfVec3d candidates[3] = { t < 0.5 ? b[1] - b[0] : b[3] - b[2],
                                    t < 0.5 ? b[2] - b[0] : b[3] - b[1],
                                    b[3] - b[0] };
    for (const GfVec3d& c : candidates) {
        if (c.GetLengthSq() > 1e-24) {
            return c.GetNormalized();
        }
    }

    return GfVec3d(0.);
}

double
wrapUnit(double v)
{
    return v - std::floor(v);
}

template <typename T>
bool
readPrimvarArray(const PXR_NS::UsdPrim& prim,
                 const std::string& name,
                 PXR_NS::UsdTimeCode time,
                 PXR_NS::VtArray<T>* out)
{
    const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(PXR_NS::TfToken(name));
    if (!primvar) {
        return false;
    }
    PXR_NS::VtValue value;
    if (!primvar.ComputeFlattened(&value, time) || !value.IsHolding<PXR_NS::VtArray<T>>()) {
        return false;
    }
    *out = value.UncheckedGet<PXR_NS::VtArray<T>>();

    return true;
}
} // namespace

bool
SceneCurvePath::build(const PXR_NS::UsdPrim& prim,
                      PXR_NS::UsdTimeCode time,
                      PXR_NS::UsdGeomXformCache& xforms,
                      SceneCurvePath* path,
                      std::string* error)
{
    using namespace PXR_NS;

    if (!prim) {
        *error = "the path prim does not exist";

        return false;
    }
    const std::string typeName = prim.GetTypeName().GetString();
    if (typeName == "NurbsCurves" || typeName == "HermiteCurves") {
        *error = "a " + typeName + " prim cannot be a path; only BasisCurves prims are supported";

        return false;
    }
    if (!prim.IsA<UsdGeomBasisCurves>()) {
        *error = "the path prim is a " + (typeName.empty() ? std::string("typeless prim") : typeName) + ", not a BasisCurves prim";

        return false;
    }
    const UsdGeomBasisCurves curves(prim);
    VtIntArray counts;
    VtVec3fArray points;
    curves.GetCurveVertexCountsAttr().Get(&counts, time);
    curves.GetPointsAttr().Get(&points, time);
    if (counts.empty() || counts[0] <= 0 || points.empty()) {
        *error = "the path curve is empty";

        return false;
    }
    if (counts[0] == 1) {
        *error = "the path curve has only one point";

        return false;
    }
    const size_t n = size_t(counts[0]);
    if (points.size() < n) {
        *error = "curveVertexCounts does not match the point count";

        return false;
    }

    TfToken curveType(UsdGeomTokens->cubic);
    curves.GetTypeAttr().Get(&curveType, time);
    TfToken basis(UsdGeomTokens->bezier);
    curves.GetBasisAttr().Get(&basis, time);
    TfToken wrap(UsdGeomTokens->nonperiodic);
    curves.GetWrapAttr().Get(&wrap, time);

    const bool linear = curveType == UsdGeomTokens->linear;
    const bool bezier = basis == UsdGeomTokens->bezier;
    const bool periodic = wrap == UsdGeomTokens->periodic;
    // Pinned has no meaning for linear or bezier curves, which already end on their first and last point.
    const bool pinned = wrap == UsdGeomTokens->pinned && !linear && !bezier;

    const GfMatrix4d localToWorld = xforms.GetLocalToWorldTransform(prim);
    std::vector<GfVec3d> p(n);
    for (size_t i = 0; i < n; ++i) {
        p[i] = localToWorld.Transform(GfVec3d(points[i]));
    }

    SceneCurvePath result;
    result._localToWorld = localToWorld;
    result._vertexCount = n;
    result._periodic = periodic;
    result._linear = linear;
    result._bezier = bezier;
    result._pinned = pinned;

    if (bezier && !linear) {
        if (periodic) {
            if (n < 3 || n % 3 != 0) {
                *error = "a periodic bezier curve needs a multiple of three vertices";

                return false;
            }
        } else if (n < 4 || (n - 4) % 3 != 0) {
            *error = "a nonperiodic bezier curve needs 3n + 1 vertices";

            return false;
        }
    } else if (!linear) {
        if (basis != UsdGeomTokens->bspline && basis != UsdGeomTokens->catmullRom) {
            *error = "the path curve basis " + basis.GetString() + " is not supported";

            return false;
        }
        result._catmull = basis == UsdGeomTokens->catmullRom;
        const size_t m = pinned ? n + 2 : n;
        if (!periodic && m < 4) {
            *error = "a nonperiodic cubic curve needs at least four vertices";

            return false;
        }
        if (periodic && m < 3) {
            *error = "a periodic cubic curve needs at least three vertices";

            return false;
        }
    }
    result._segments = result.toSegments(p);

    result._tableU.push_back(0.);
    result._tableLength.push_back(0.);
    for (size_t s = 0; s < result._segments.size(); ++s) {
        const int steps = linear ? 1 : kCubicTableSteps;
        GfVec3d prev = result._segments[s].b[0];
        for (int j = 1; j <= steps; ++j) {
            const double t = double(j) / steps;
            const GfVec3d cur = cubicPoint(result._segments[s].b, t);
            result._length += (cur - prev).GetLength();
            result._tableU.push_back(double(s) + t);
            result._tableLength.push_back(result._length);
            prev = cur;
        }
    }

    *path = std::move(result);

    return true;
}

std::vector<SceneCurvePath::Segment>
SceneCurvePath::toSegments(const std::vector<GfVec3d>& p) const
{
    std::vector<Segment> segments;
    const size_t n = p.size();

    if (_linear) {
        const size_t count = _periodic ? n : n - 1;
        for (size_t s = 0; s < count; ++s) {
            const GfVec3d a = p[s];
            const GfVec3d b = p[(s + 1) % n];
            Segment seg;
            seg.b[0] = a;
            seg.b[1] = a + (b - a) / 3.;
            seg.b[2] = a + (b - a) * (2. / 3.);
            seg.b[3] = b;
            segments.push_back(seg);
        }

        return segments;
    }
    if (_bezier) {
        const size_t count = _periodic ? n / 3 : (n - 4) / 3 + 1;
        for (size_t s = 0; s < count; ++s) {
            Segment seg;
            for (size_t k = 0; k < 4; ++k) {
                seg.b[k] = p[(3 * s + k) % n];
            }
            segments.push_back(seg);
        }

        return segments;
    }
    std::vector<GfVec3d> ctl = p;
    if (_pinned) {
        // Reflected phantom points make the spline start and end exactly on the first and last vertex.
        ctl.insert(ctl.begin(), 2. * p.front() - p[1]);
        ctl.push_back(2. * p.back() - p[n - 2]);
    }
    const size_t m = ctl.size();
    const size_t count = _periodic ? m : m - 3;
    for (size_t s = 0; s < count; ++s) {
        const GfVec3d& q0 = ctl[s % m];
        const GfVec3d& q1 = ctl[(s + 1) % m];
        const GfVec3d& q2 = ctl[(s + 2) % m];
        const GfVec3d& q3 = ctl[(s + 3) % m];
        Segment seg;
        if (_catmull) {
            seg.b[0] = q1;
            seg.b[1] = q1 + (q2 - q0) / 6.;
            seg.b[2] = q2 - (q3 - q1) / 6.;
            seg.b[3] = q2;
        } else {
            seg.b[0] = (q0 + 4. * q1 + q2) / 6.;
            seg.b[1] = (2. * q1 + q2) / 3.;
            seg.b[2] = (q1 + 2. * q2) / 3.;
            seg.b[3] = (q1 + 4. * q2 + q3) / 6.;
        }
        segments.push_back(seg);
    }

    return segments;
}

double
SceneCurvePath::wrapOrClampU(double u) const
{
    const double count = double(_segments.size());
    if (_periodic) {
        return count * wrapUnit(u / count);
    }

    return std::clamp(u, 0., count);
}

SceneCurvePath::Sample
SceneCurvePath::sampleU(double u) const
{
    Sample out;
    if (_segments.empty()) {
        return out;
    }
    u = wrapOrClampU(u);
    const size_t s = std::min(size_t(std::floor(u)), _segments.size() - 1);
    const double t = u - double(s);
    out.u = u;
    out.position = cubicPoint(_segments[s].b, t);
    out.tangent = cubicTangent(_segments[s].b, t);

    return out;
}

double
SceneCurvePath::uAtLength(double distance) const
{
    if (_length <= 0.) {
        return 0.;
    }
    if (_periodic) {
        distance = _length * wrapUnit(distance / _length);
    } else {
        distance = std::clamp(distance, 0., _length);
    }
    const size_t hi = std::min<size_t>(std::upper_bound(_tableLength.begin(), _tableLength.end(), distance) - _tableLength.begin(),
                                       _tableLength.size() - 1);
    const size_t lo = hi > 0 ? hi - 1 : 0;
    const double span = _tableLength[hi] - _tableLength[lo];
    const double f = span > 0. ? (distance - _tableLength[lo]) / span : 0.;

    return _tableU[lo] + f * (_tableU[hi] - _tableU[lo]);
}

SceneCurvePath::Sample
SceneCurvePath::sample(Parametrization mode,
                       double value) const
{
    switch (mode) {
    case eNormalizedDistance:
        return sampleU(uAtLength(value * _length));
    case eNormalizedKnots: {
        const double t = _periodic ? wrapUnit(value) : std::clamp(value, 0., 1.);

        return sampleU(t * double(_segments.size()));
    }
    case eDistanceFromStart:
        return sampleU(uAtLength(value));
    case eDistanceFromEnd:
        return sampleU(uAtLength(_length - value));
    }

    return Sample();
}

double
SceneCurvePath::vertexToU(double vertex) const
{
    if (_linear) {
        return vertex;
    }
    if (_bezier) {
        return vertex / 3.;
    }

    // Segment s of a bspline or catmullRom curve runs from near vertex s + 1 to near vertex s + 2;
    // the pinned phantom vertex shifts that back by one.
    return _pinned ? vertex : vertex - 1.;
}

bool
SceneCurvePath::loadDistanceAttribute(const PXR_NS::UsdPrim& prim,
                                      const std::string& name,
                                      PXR_NS::UsdTimeCode time,
                                      std::string* error)
{
    std::vector<double> values;
    PXR_NS::VtArray<float> f;
    PXR_NS::VtArray<double> d;
    PXR_NS::VtArray<GfVec3f> v;
    if (readPrimvarArray(prim, name, time, &f)) {
        values.assign(f.begin(), f.end());
    } else if (readPrimvarArray(prim, name, time, &d)) {
        values.assign(d.begin(), d.end());
    } else if (readPrimvarArray(prim, name, time, &v)) {
        for (const GfVec3f& x : v) {
            values.push_back(x[0]);
        }
    } else {
        *error = "the distance attribute '" + name + "' is not a float or float3 primvar on the path";

        return false;
    }
    if (values.size() < _vertexCount) {
        *error = "the distance attribute '" + name + "' has fewer values than the path has vertices";

        return false;
    }
    values.resize(_vertexCount);
    _distanceNotIncreasing = false;
    for (size_t i = 1; i < values.size(); ++i) {
        if (values[i] < values[i - 1]) {
            _distanceNotIncreasing = true;
            break;
        }
    }
    _distanceValues = std::move(values);

    return true;
}

bool
SceneCurvePath::sampleDistanceAttribute(double value,
                                        Sample* sample,
                                        bool* inRange) const
{
    if (_distanceValues.empty()) {
        return false;
    }
    double vertex = value < _distanceValues.front() ? 0. : double(_vertexCount - 1);
    bool found = false;
    for (size_t i = 0; i + 1 < _distanceValues.size(); ++i) {
        const double lo = _distanceValues[i];
        const double hi = _distanceValues[i + 1];
        if (value >= lo && value <= hi) {
            vertex = double(i) + (hi > lo ? (value - lo) / (hi - lo) : 0.);
            found = true;
            break;
        }
    }
    if (inRange) {
        *inRange = found;
    }
    *sample = sampleU(vertexToU(vertex));

    return true;
}

bool
SceneCurvePath::loadDirectionPrimvar(const PXR_NS::UsdPrim& prim,
                                     const std::string& name,
                                     PXR_NS::UsdTimeCode time,
                                     std::string* error)
{
    PXR_NS::VtArray<GfVec3f> v;
    if (!readPrimvarArray(prim, name, time, &v) || v.empty()) {
        *error = "the attribute '" + name + "' is not a float3 primvar on the path";

        return false;
    }
    if (v.size() != _vertexCount && v.size() != 1) {
        *error = "the attribute '" + name + "' needs one value per path vertex";

        return false;
    }
    std::vector<GfVec3d> world;
    for (size_t i = 0; i < _vertexCount; ++i) {
        world.push_back(_localToWorld.TransformDir(GfVec3d(v[v.size() == 1 ? 0 : i])));
    }
    // A vertex primvar follows the curve's basis, as the points do.
    _directions[name] = toSegments(world);

    return true;
}

bool
SceneCurvePath::direction(const std::string& name,
                          double u,
                          GfVec3d* value) const
{
    const auto it = _directions.find(name);
    if (it == _directions.end() || _segments.empty()) {
        return false;
    }
    const std::vector<Segment>& segments = it->second;
    const double at = wrapOrClampU(u);
    const size_t s = std::min(size_t(std::floor(at)), segments.size() - 1);
    *value = cubicPoint(segments[s].b, at - double(s));

    return true;
}

NATRON_NAMESPACE_EXIT
