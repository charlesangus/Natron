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

#include "GeoCurveArc.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <utility>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef std::array<double, 3> Vec3;

Vec3
normalized(const Vec3& v)
{
    const double length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(length > 0.)) {
        return Vec3 { 0., 0., 0. };
    }

    return Vec3 { v[0] / length, v[1] / length, v[2] / length };
}

double
distance(const Vec3& a,
         const Vec3& b)
{
    const double x = a[0] - b[0];
    const double y = a[1] - b[1];
    const double z = a[2] - b[2];

    return std::sqrt(x * x + y * y + z * z);
}

struct Blend {
    GeoOffset dst;
    GeoOffset a;
    GeoOffset b;
    double t;
};

bool
isCurveIntrinsic(GeoAttribClassEnum cls,
                 const std::string& name)
{
    return cls == eGeoAttribClassPrimitive && (name == kGeoBezierOrderAttr || name == kGeoBezierClosedAttr);
}

void
applyBlends(const GeoDetail& source,
            GeoDetailBuilder& builder,
            GeoAttribClassEnum cls,
            const std::vector<Blend>& blends)
{
    if (blends.empty()) {
        return;
    }
    const GeoAttributePairs pairs = geoCarriedAttributes(source, builder, cls, false);
    for (const Blend& blend : blends) {
        geoCarryMix(pairs, std::size_t(blend.dst), GeoElementMix { blend.a, blend.b, blend.t });
    }
    for (const std::string& name : source.groupNames(cls)) {
        const GeoElementGroup* from = source.findGroup(cls, name);
        GeoElementGroup* to = builder.groupForWriting(cls, name);
        if (!from || !to) {
            continue;
        }
        for (const Blend& blend : blends) {
            if (from->contains(blend.t < 0.5 ? blend.a : blend.b)) {
                to->set(blend.dst, true);
            }
        }
    }
}

void
dropCurveIntrinsicsIfUnused(GeoDetailBuilder& builder)
{
    bool any = false;
    const GeoDetail& detail = builder.detail();
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        any = any || detail.primitiveType(prim) == eGeoPrimitiveBezierCurve;
    });
    if (!any) {
        builder.removeAttribute(eGeoAttribClassPrimitive, kGeoBezierOrderAttr);
        builder.removeAttribute(eGeoAttribClassPrimitive, kGeoBezierClosedAttr);
    }
}
} // anonymous namespace

GeoCurveArc::GeoCurveArc(const GeoDetail& detail,
                         GeoOffset primitive,
                         bool closePolygons)
{
    if (primitive < 0 || primitive >= detail.primitiveMap().offsetSize() || !detail.primitiveMap().isLive(primitive)) {
        return;
    }
    const GeoPrimitiveTypeEnum type = detail.primitiveType(primitive);
    const GeoVertexRange range = detail.primitiveVertices(primitive);
    if (range.count < 2) {
        return;
    }
    if (type == eGeoPrimitiveBezierCurve) {
        try {
            _bezier = std::make_unique<GeoBezierCurve>(detail, primitive);
        } catch (const std::invalid_argument&) {
            return;
        }
        _closed = _bezier->closed();
        _segments = std::size_t(_bezier->spanCount());
        _vertexCount = _bezier->controlPoints().size();
        if (_segments == 0) {
            _bezier.reset();

            return;
        }
        _cumulative.assign(1, 0.);
        for (std::size_t s = 0; s < _segments; ++s) {
            _cumulative.push_back(_cumulative.back() + _bezier->spanLength(std::int32_t(s)));
        }
    } else if (type == eGeoPrimitivePolygon || type == eGeoPrimitivePolyline) {
        _vertexCount = std::size_t(range.count);
        _positions.reserve(_vertexCount);
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            _positions.push_back(detail.pointPosition(detail.vertexPoint(v)));
        }
        _closed = type == eGeoPrimitivePolygon && closePolygons && range.count >= 3;
        _segments = _closed ? _vertexCount : _vertexCount - 1;
        _loops = !_closed && type == eGeoPrimitivePolyline && range.count >= 3
            && detail.vertexPoint(range.start) == detail.vertexPoint(range.start + range.count - 1);
        _cumulative.assign(1, 0.);
        for (std::size_t s = 0; s < _segments; ++s) {
            _cumulative.push_back(_cumulative.back() + distance(_positions[s], _positions[(s + 1) % _vertexCount]));
        }
    } else {
        return;
    }
    _valid = true;
}

GeoCurveArc::~GeoCurveArc() = default;

void
GeoCurveArc::spanControls(std::size_t span,
                          std::array<GeoBezierPoint, kGeoBezierMaxOrder>& out) const
{
    const std::span<const GeoBezierPoint> controls = _bezier->controlPoints();
    const std::size_t order = std::size_t(_bezier->order());
    for (std::size_t j = 0; j < order; ++j) {
        const std::size_t index = span * (order - 1) + j;
        out[j] = controls[_closed ? index % controls.size() : index];
    }
}

double
GeoCurveArc::lengthAtParameter(double u) const
{
    if (!_valid) {
        return 0.;
    }
    u = std::clamp(u, 0., double(_segments));
    const std::size_t span = std::min(std::size_t(u), _segments - 1);
    const double t = u - double(span);
    const double spanLength = _cumulative[span + 1] - _cumulative[span];
    if (t <= 0.) {
        return _cumulative[span];
    }
    if (t >= 1.) {
        return _cumulative[span + 1];
    }
    if (!_bezier) {
        return _cumulative[span] + t * spanLength;
    }
    std::array<GeoBezierPoint, kGeoBezierMaxOrder> cp;
    spanControls(span, cp);
    const std::int32_t order = _bezier->order();

    return _cumulative[span] + geoBezierLength(std::span<const GeoBezierPoint>(cp.data(), std::size_t(order)), order, 0., t);
}

double
GeoCurveArc::parameterAtLength(double s) const
{
    if (!_valid) {
        return 0.;
    }
    s = std::clamp(s, 0., length());
    const std::size_t after = std::size_t(std::upper_bound(_cumulative.begin(), _cumulative.end(), s) - _cumulative.begin());
    const std::size_t span = std::min(after == 0 ? std::size_t(0) : after - 1, _segments - 1);
    const double wanted = s - _cumulative[span];
    const double spanLength = _cumulative[span + 1] - _cumulative[span];
    if (!(spanLength > 0.) || wanted <= 0.) {
        return double(span);
    }
    if (wanted >= spanLength) {
        return double(span + 1);
    }
    if (!_bezier) {
        return double(span) + wanted / spanLength;
    }

    std::array<GeoBezierPoint, kGeoBezierMaxOrder> cp;
    spanControls(span, cp);
    const std::int32_t order = _bezier->order();
    const std::span<const GeoBezierPoint> controls(cp.data(), std::size_t(order));
    // Newton on the span's arc length, with a bisection bracket to fall back on when a step leaves it.
    double lo = 0.;
    double hi = 1.;
    double t = wanted / spanLength;
    for (int iteration = 0; iteration < 64; ++iteration) {
        const double error = geoBezierLength(controls, order, 0., t) - wanted;
        if (std::abs(error) <= 1e-12 * spanLength) {
            break;
        }
        (error < 0. ? lo : hi) = t;
        const GeoBezierPoint d = geoBezierDerivative(controls, order, t);
        const double speed = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        const double step = speed > 0. ? t - error / speed : lo;
        t = (step > lo && step < hi) ? step : 0.5 * (lo + hi);
    }

    return double(span) + t;
}

GeoCurveSample
GeoCurveArc::atParameter(double u) const
{
    GeoCurveSample sample;
    if (!_valid) {
        return sample;
    }
    u = std::clamp(u, 0., double(_segments));
    const std::size_t span = std::min(std::size_t(u), _segments - 1);
    const double t = u - double(span);
    sample.t = t;
    sample.u = length() > 0. ? lengthAtParameter(u) / length() : 0.;
    if (_bezier) {
        const std::size_t step = std::size_t(_bezier->order() - 1);
        sample.a = GeoOffset(span * step);
        sample.b = GeoOffset(_closed ? (span + 1) * step % _vertexCount : (span + 1) * step);
        const double local = double(span) + t;
        sample.position = _bezier->position(local);
        sample.tangent = normalized(_bezier->tangent(local));
    } else {
        const std::size_t next = (span + 1) % _vertexCount;
        sample.a = GeoOffset(span);
        sample.b = GeoOffset(next);
        for (std::size_t c = 0; c < 3; ++c) {
            sample.position[c] = _positions[span][c] * (1. - t) + _positions[next][c] * t;
        }
        sample.tangent = normalized(Vec3 { _positions[next][0] - _positions[span][0],
                                           _positions[next][1] - _positions[span][1],
                                           _positions[next][2] - _positions[span][2] });
    }

    return sample;
}

GeoCurveSample
GeoCurveArc::atLength(double s) const
{
    GeoCurveSample sample = atParameter(parameterAtLength(s));
    if (length() > 0.) {
        sample.u = std::clamp(s / length(), 0., 1.);
    }

    return sample;
}

void
GeoCurveArc::interiorBreaks(double u0,
                            double u1,
                            std::vector<double>& out) const
{
    if (!_valid || !(u1 > u0)) {
        return;
    }
    const double eps = 1e-9;
    const double perUnit = _bezier ? double(kGeoDefaultCurveLod) : 1.;
    for (double k = std::floor(u0 * perUnit) + 1.;; k += 1.) {
        const double u = k / perUnit;
        if (u >= u1 - eps) {
            break;
        }
        if (u > u0 + eps) {
            out.push_back(u);
        }
    }
}

std::vector<GeoCurveSample>
GeoCurveArc::vertexSamples(bool* closed) const
{
    std::vector<GeoCurveSample> samples;
    if (!_valid) {
        *closed = false;

        return samples;
    }
    std::vector<double> parameters(1, 0.);
    interiorBreaks(0., parameterEnd(), parameters);
    if (!wraps()) {
        parameters.push_back(parameterEnd());
    }
    samples.reserve(parameters.size());
    for (const double u : parameters) {
        samples.push_back(atParameter(u));
    }
    *closed = wraps() && samples.size() >= 3;

    return samples;
}

void
geoReplaceWithSampledPolylines(GeoDetailBuilder& builder,
                               std::span<const GeoSampledCurve> curves,
                               std::span<const GeoOffset> removed,
                               const GeoSampledAttributes& attributes)
{
    const GeoDetail source = builder.detail();

    if (!curves.empty()) {
        std::size_t newPoints = 0;
        std::vector<std::int32_t> counts(curves.size());
        for (std::size_t c = 0; c < curves.size(); ++c) {
            counts[c] = std::int32_t(curves[c].samples.size());
            newPoints += curves[c].samples.size() - (curves[c].closed ? 1 : 0);
        }

        const GeoOffset firstPoint = builder.appendPoints(GeoIndex(newPoints));
        std::vector<GeoOffset> primitivePoints;
        std::vector<Blend> pointBlends;
        std::vector<std::pair<GeoOffset, const GeoCurveSample*>> pointSamples;
        GeoOffset nextPoint = firstPoint;
        for (std::size_t c = 0; c < curves.size(); ++c) {
            const GeoVertexRange range = source.primitiveVertices(curves[c].source);
            const std::vector<GeoCurveSample>& samples = curves[c].samples;
            const GeoOffset curveFirst = nextPoint;
            for (std::size_t j = 0; j < samples.size(); ++j) {
                const GeoCurveSample& s = samples[j];
                if (curves[c].closed && j + 1 == samples.size()) {
                    primitivePoints.push_back(curveFirst);
                    break;
                }
                builder.setPointPosition(nextPoint, s.position[0], s.position[1], s.position[2]);
                pointBlends.push_back({ nextPoint, source.vertexPoint(range.start + s.a), source.vertexPoint(range.start + s.b), s.t });
                pointSamples.emplace_back(nextPoint, &s);
                primitivePoints.push_back(nextPoint++);
            }
        }
        const GeoOffset firstPrim = builder.appendPrimitives(eGeoPrimitivePolyline, counts, primitivePoints);

        std::vector<Blend> vertexBlends;
        std::vector<Blend> primitiveBlends;
        for (std::size_t c = 0; c < curves.size(); ++c) {
            const GeoVertexRange range = source.primitiveVertices(curves[c].source);
            const GeoVertexRange fresh = builder.detail().primitiveVertices(firstPrim + GeoOffset(c));
            for (std::size_t j = 0; j < curves[c].samples.size(); ++j) {
                const GeoCurveSample& s = curves[c].samples[j];
                vertexBlends.push_back({ fresh.start + GeoOffset(j), range.start + s.a, range.start + s.b, s.t });
            }
            primitiveBlends.push_back({ firstPrim + GeoOffset(c), curves[c].source, curves[c].source, 0. });
        }
        applyBlends(source, builder, eGeoAttribClassPoint, pointBlends);
        applyBlends(source, builder, eGeoAttribClassVertex, vertexBlends);
        applyBlends(source, builder, eGeoAttribClassPrimitive, primitiveBlends);

        if (!attributes.curveU.empty()) {
            GeoAttributeDesc desc;
            desc.name = attributes.curveU;
            desc.storage = eGeoStorageFloat32;
            desc.tupleSize = 1;
            GeoAttribute& attribute = geoConformAttribute(builder, eGeoAttribClassPoint, desc);
            for (const auto& entry : pointSamples) {
                attribute.set<float>(std::size_t(entry.first), float(entry.second->u), 0);
            }
        }
        if (!attributes.tangentU.empty()) {
            GeoAttributeDesc desc;
            desc.name = attributes.tangentU;
            desc.storage = eGeoStorageFloat32;
            desc.tupleSize = 3;
            desc.typeInfo = eGeoTypeInfoVector;
            GeoAttribute& attribute = geoConformAttribute(builder, eGeoAttribClassPoint, desc);
            for (const auto& entry : pointSamples) {
                for (int c = 0; c < 3; ++c) {
                    attribute.set<float>(std::size_t(entry.first), float(entry.second->tangent[std::size_t(c)]), c);
                }
            }
        }
    }

    if (removed.empty()) {
        return;
    }
    std::vector<GeoOffset> oldPoints;
    for (const GeoOffset prim : removed) {
        const GeoVertexRange range = source.primitiveVertices(prim);
        for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
            oldPoints.push_back(source.vertexPoint(v));
        }
    }
    std::sort(oldPoints.begin(), oldPoints.end());
    oldPoints.erase(std::unique(oldPoints.begin(), oldPoints.end()), oldPoints.end());
    builder.deletePrimitives(removed);
    builder.deletePoints(oldPoints, eGeoPointDeleteKeepReferenced);
    dropCurveIntrinsicsIfUnused(builder);
}

GeoElementMix
geoSampleVertexMix(const GeoDetail& detail,
                   GeoOffset primitive,
                   const GeoCurveSample& sample)
{
    const GeoVertexRange range = detail.primitiveVertices(primitive);
    const GeoOffset last = std::max<GeoOffset>(range.count - 1, 0);
    GeoElementMix mix;
    mix.a = range.start + std::clamp<GeoOffset>(sample.a, 0, last);
    mix.b = range.start + std::clamp<GeoOffset>(sample.b, 0, last);
    mix.t = sample.t;

    return mix;
}

GeoElementMix
geoSamplePointMix(const GeoDetail& detail,
                  GeoOffset primitive,
                  const GeoCurveSample& sample)
{
    GeoElementMix mix = geoSampleVertexMix(detail, primitive, sample);
    mix.a = detail.vertexPoint(mix.a);
    mix.b = detail.vertexPoint(mix.b);

    return mix;
}

GeoAttributePairs
geoCarriedAttributes(const GeoDetail& from,
                     GeoDetailBuilder& builder,
                     GeoAttribClassEnum cls,
                     bool addMissing,
                     const GeoDetail* clashWith)
{
    GeoAttributePairs pairs;
    for (std::size_t i = 0; i < from.attributeCount(cls); ++i) {
        const GeoAttribute& src = from.attribute(cls, i);
        if ((cls == eGeoAttribClassPoint && src.name() == GeoDetail::kPositionName) || isCurveIntrinsic(cls, src.name())) {
            continue;
        }
        if (clashWith && clashWith->findAttribute(cls, src.name())) {
            continue;
        }
        if (addMissing && !builder.detail().findAttribute(cls, src.name())) {
            builder.addAttribute(cls, src.desc());
        }
        GeoAttribute* dst = builder.attributeForWriting(cls, src.name());
        if (dst && dst->desc() == src.desc()) {
            pairs.emplace_back(&src, dst);
        }
    }

    return pairs;
}

void
geoCopyElements(GeoDetailBuilder& builder,
                const GeoDetail& source,
                GeoAttribClassEnum cls,
                std::span<const std::pair<GeoOffset, GeoOffset>> pairs)
{
    if (pairs.empty()) {
        return;
    }
    for (std::size_t i = 0; i < source.attributeCount(cls); ++i) {
        const GeoAttribute& from = source.attribute(cls, i);
        GeoAttribute* to = (cls == eGeoAttribClassPoint && from.name() == GeoDetail::kPositionName)
            ? &builder.positionForWriting()
            : builder.attributeForWriting(cls, from.name());
        if (!to) {
            continue;
        }
        for (const auto& [destination, element] : pairs) {
            geoCopyElement(*to, std::size_t(destination), from, std::size_t(element));
        }
    }
    for (const std::string& name : source.groupNames(cls)) {
        const GeoElementGroup* from = source.findGroup(cls, name);
        GeoElementGroup* to = builder.groupForWriting(cls, name);
        if (!from || !to) {
            continue;
        }
        for (const auto& [destination, element] : pairs) {
            const bool member = from->contains(element);
            if (to->contains(destination) != member) {
                to->set(destination, member);
            }
        }
    }
}

void
geoCarryMix(const GeoAttributePairs& pairs,
            std::size_t destination,
            const GeoElementMix& mix)
{
    for (const auto& [src, dst] : pairs) {
        if (mix.a == mix.b || mix.t <= 0.) {
            geoCopyElement(*dst, destination, *src, std::size_t(mix.a));
        } else if (mix.t >= 1.) {
            geoCopyElement(*dst, destination, *src, std::size_t(mix.b));
        } else {
            const GeoOffset offsets[2] = { mix.a, mix.b };
            const double weights[2] = { 1. - mix.t, mix.t };
            geoBlendElement(*dst, destination, *src, offsets, weights);
        }
    }
}

void
geoCarryGroups(const GeoDetail& from,
               GeoDetailBuilder& builder,
               GeoAttribClassEnum cls,
               GeoOffset sourceElement,
               GeoOffset first,
               GeoOffset count)
{
    for (const std::string& name : from.groupNames(cls)) {
        const GeoElementGroup* group = from.findGroup(cls, name);
        if (!group || !group->contains(sourceElement)) {
            continue;
        }
        builder.addGroup(cls, name).addRange(first, first + count);
    }
}

NATRON_NAMESPACE_EXIT
