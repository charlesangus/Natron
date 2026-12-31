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

#include "GeoMaskByCurve.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;
typedef GeoMaskCurveSet::Point2 Point2;

double
dot3(const Vec3& a,
     const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3
cross3(const Vec3& a,
       const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

Vec3
normalised(const Vec3& a,
           const Vec3& fallback)
{
    const double len = std::sqrt(dot3(a, a));
    if (!(len > 1e-300) || !std::isfinite(len)) {
        return fallback;
    }

    return { a[0] / len, a[1] / len, a[2] / len };
}

// Cyclic Jacobi rotations: eigenvalues on the diagonal of a, eigenvectors in the columns of v.
void
symmetricEigen(double a[3][3],
               double v[3][3])
{
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            v[i][j] = (i == j) ? 1. : 0.;
        }
    }
    for (int sweep = 0; sweep < 50; ++sweep) {
        const double off = a[0][1] * a[0][1] + a[0][2] * a[0][2] + a[1][2] * a[1][2];
        if (!(off > 1e-30 * (a[0][0] * a[0][0] + a[1][1] * a[1][1] + a[2][2] * a[2][2]))) {
            return;
        }
        for (int p = 0; p < 2; ++p) {
            for (int q = p + 1; q < 3; ++q) {
                if (a[p][q] == 0.) {
                    continue;
                }
                const double theta = (a[q][q] - a[p][p]) / (2. * a[p][q]);
                const double t = ((theta >= 0.) ? 1. : -1.) / (std::abs(theta) + std::sqrt(theta * theta + 1.));
                const double c = 1. / std::sqrt(t * t + 1.);
                const double s = t * c;
                for (int k = 0; k < 3; ++k) {
                    const double akp = a[k][p];
                    const double akq = a[k][q];
                    a[k][p] = c * akp - s * akq;
                    a[k][q] = s * akp + c * akq;
                }
                for (int k = 0; k < 3; ++k) {
                    const double apk = a[p][k];
                    const double aqk = a[q][k];
                    a[p][k] = c * apk - s * aqk;
                    a[q][k] = s * apk + c * aqk;
                }
                for (int k = 0; k < 3; ++k) {
                    const double vkp = v[k][p];
                    const double vkq = v[k][q];
                    v[k][p] = c * vkp - s * vkq;
                    v[k][q] = s * vkp + c * vkq;
                }
            }
        }
    }
}

double
segmentDistance(const Point2& p,
                const Point2& a,
                const Point2& b)
{
    const double dx = b[0] - a[0];
    const double dy = b[1] - a[1];
    const double len2 = dx * dx + dy * dy;
    double t = 0.;
    if (len2 > 0.) {
        t = std::clamp(((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / len2, 0., 1.);
    }
    const double ex = p[0] - (a[0] + t * dx);
    const double ey = p[1] - (a[1] + t * dy);

    return std::sqrt(ex * ex + ey * ey);
}

double
polylineDistance(const Point2& p,
                 const std::vector<std::vector<Point2>>& lines)
{
    double best = std::numeric_limits<double>::infinity();
    for (const std::vector<Point2>& line : lines) {
        if (line.size() == 1) {
            best = std::min(best, segmentDistance(p, line[0], line[0]));
        }
        for (std::size_t i = 1; i < line.size(); ++i) {
            best = std::min(best, segmentDistance(p, line[i - 1], line[i]));
        }
    }

    return best;
}

bool
insideEvenOdd(const Point2& p,
              const std::vector<std::vector<Point2>>& loops)
{
    bool inside = false;
    for (const std::vector<Point2>& loop : loops) {
        for (std::size_t i = 1; i < loop.size(); ++i) {
            const Point2& a = loop[i - 1];
            const Point2& b = loop[i];
            if ((a[1] > p[1]) != (b[1] > p[1])) {
                const double x = a[0] + (p[1] - a[1]) * (b[0] - a[0]) / (b[1] - a[1]);
                if (p[0] < x) {
                    inside = !inside;
                }
            }
        }
    }

    return inside;
}
} // anonymous namespace

GeoMaskCurveSet::Point2
GeoMaskCurveSet::project(const std::array<double, 3>& p) const
{
    const Vec3 d = { p[0] - origin[0], p[1] - origin[1], p[2] - origin[2] };

    return { dot3(d, u), dot3(d, v) };
}

GeoMaskCurveSet
geoMaskCurveSet(const GeoDetail& curves,
                bool forceOpen)
{
    GeoDetailBuilder flat { GeoDetail(curves) };
    bool hasBezier = false;
    double lo[3] = { std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() };
    double hi[3] = { -lo[0], -lo[1], -lo[2] };
    curves.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (curves.primitiveType(prim) != eGeoPrimitiveBezierCurve) {
            return;
        }
        hasBezier = true;
        const GeoVertexRange range = curves.primitiveVertices(prim);
        for (GeoOffset i = 0; i < range.count; ++i) {
            const Vec3 p = curves.pointPosition(curves.vertexPoint(range.start + i));
            for (int c = 0; c < 3; ++c) {
                lo[c] = std::min(lo[c], p[(std::size_t)c]);
                hi[c] = std::max(hi[c], p[(std::size_t)c]);
            }
        }
    });
    if (hasBezier) {
        const double diag = std::sqrt((hi[0] - lo[0]) * (hi[0] - lo[0]) + (hi[1] - lo[1]) * (hi[1] - lo[1]) + (hi[2] - lo[2]) * (hi[2] - lo[2]));
        GeoCurveSampling sampling;
        sampling.mode = eGeoCurveSamplingSegmentLength;
        sampling.segmentLength = (std::isfinite(diag) && (diag > 0.)) ? diag * 1e-3 : 1.;
        geoBezierToPolylines(flat, nullptr, sampling);
    }
    const GeoDetail& detail = flat.detail();

    std::vector<std::vector<Vec3>> closed3;
    std::vector<std::vector<Vec3>> open3;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        const GeoPrimitiveTypeEnum type = detail.primitiveType(prim);
        if ((type != eGeoPrimitivePolyline) && (type != eGeoPrimitivePolygon)) {
            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(prim);
        if (range.count <= 0) {
            return;
        }
        std::vector<Vec3> line;
        line.reserve((std::size_t)range.count + 1);
        for (GeoOffset i = 0; i < range.count; ++i) {
            line.push_back(detail.pointPosition(detail.vertexPoint(range.start + i)));
        }
        const GeoOffset first = detail.vertexPoint(range.start);
        const GeoOffset last = detail.vertexPoint(range.start + range.count - 1);
        bool isClosed = (type == eGeoPrimitivePolygon) && (range.count >= 3);
        if ((type == eGeoPrimitivePolyline) && (range.count >= 3)) {
            isClosed = (first == last) || (line.front() == line.back());
        }
        if (isClosed && (line.front() != line.back())) {
            line.push_back(line.front());
        }
        ((isClosed && !forceOpen) ? closed3 : open3).push_back(std::move(line));
    });

    GeoMaskCurveSet set;
    std::size_t n = 0;
    Vec3 centre = { 0., 0., 0. };
    for (const auto* group : { &closed3, &open3 }) {
        for (const std::vector<Vec3>& line : *group) {
            for (const Vec3& p : line) {
                for (int c = 0; c < 3; ++c) {
                    centre[(std::size_t)c] += p[(std::size_t)c];
                }
                ++n;
            }
        }
    }
    if (n == 0) {
        return set;
    }
    for (double& c : centre) {
        c /= (double)n;
    }
    double cov[3][3] = { { 0., 0., 0. }, { 0., 0., 0. }, { 0., 0., 0. } };
    for (const auto* group : { &closed3, &open3 }) {
        for (const std::vector<Vec3>& line : *group) {
            for (const Vec3& p : line) {
                const Vec3 d = { p[0] - centre[0], p[1] - centre[1], p[2] - centre[2] };
                for (int i = 0; i < 3; ++i) {
                    for (int j = 0; j < 3; ++j) {
                        cov[i][j] += d[(std::size_t)i] * d[(std::size_t)j];
                    }
                }
            }
        }
    }
    double vec[3][3];
    symmetricEigen(cov, vec);
    int order[3] = { 0, 1, 2 };
    std::sort(order, order + 3, [&cov](int a, int b) { return cov[a][a] > cov[b][b]; });
    const auto column = [&vec](int k) {
        return Vec3 { vec[0][k], vec[1][k], vec[2][k] };
    };
    const double largest = cov[order[0]][order[0]];
    const double second = cov[order[1]][order[1]];
    const Vec3 up = { 0., 1., 0. };
    Vec3 normal = up;
    if (largest > 0.) {
        if (second > 1e-12 * largest) {
            normal = normalised(column(order[2]), up);
        } else {
            // Curves along one line: the plane through it that faces up the most.
            const Vec3 dir = normalised(column(order[0]), Vec3 { 1., 0., 0. });
            const double along = dot3(up, dir);
            const Vec3 rest = { up[0] - along * dir[0], up[1] - along * dir[1], up[2] - along * dir[2] };
            normal = normalised(rest, normalised(cross3(dir, Vec3 { 1., 0., 0. }), Vec3 { 0., 0., 1. }));
        }
    }
    if (dot3(normal, up) < 0.) {
        normal = { -normal[0], -normal[1], -normal[2] };
    }
    const Vec3 seed = (std::abs(normal[0]) < 0.9) ? Vec3 { 1., 0., 0. } : Vec3 { 0., 0., 1. };
    const Vec3 v = normalised(cross3(seed, normal), Vec3 { 0., 0., 1. });
    set.origin = centre;
    set.u = normalised(cross3(normal, v), Vec3 { 1., 0., 0. });
    set.v = v;
    const auto flatten = [&set](const std::vector<std::vector<Vec3>>& from, std::vector<std::vector<Point2>>* to) {
        for (const std::vector<Vec3>& line : from) {
            std::vector<Point2> flatLine;
            flatLine.reserve(line.size());
            for (const Vec3& p : line) {
                flatLine.push_back(set.project(p));
            }
            to->push_back(std::move(flatLine));
        }
    };
    flatten(closed3, &set.closed);
    flatten(open3, &set.open);

    return set;
} // geoMaskCurveSet

double
geoMaskCurveValue(const GeoMaskCurveSet& set,
                  const GeoMaskCurveParams& params,
                  const std::array<double, 3>& position)
{
    const Point2 p = set.project(position);
    const double dc = polylineDistance(p, set.closed);
    const double dOpen = polylineDistance(p, set.open);
    const bool inside = insideEvenOdd(p, set.closed);
    const double sd = std::max(inside ? dc : -dc, params.thickness - dOpen);
    if (!(params.radius > 0.)) {
        return (sd >= 0.) ? 1. : 0.;
    }
    const double value = (sd + params.offset * params.radius) / params.radius;
    if (std::isnan(value)) {
        return 0.;
    }

    return std::clamp(value, 0., 1.);
}

GeoMaskByCurve::GeoMaskByCurve(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoMaskByCurve::~GeoMaskByCurve()
{
}

const NodeSpec*
GeoMaskByCurve::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoMaskByCurve::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    geoMaskDeclareGroup(&_group, this, page);
    _thickness = geoOpsAddDoubleKnob(this, page, tr("Thickness"), kGeoMaskByCurveParamThickness,
                                     tr("How far from an open curve the mask reaches 1, on each side. Closed curves are not thickened."),
                                     1, 0., 0., 10.);
    _radius = geoOpsAddDoubleKnob(this, page, tr("Radius"), kGeoMaskByCurveParamRadius,
                                  tr("The width of the falloff from 1 to 0 at the edge of the mask. 0 gives a hard edge."),
                                  1, 0., 0., 10.);
    _offset = geoOpsAddDoubleKnob(this, page, tr("Offset"), kGeoMaskByCurveParamOffset,
                                  tr("Where the falloff sits, in units of Radius: at 1 it lies outside the edge, ending one Radius away; at 0 inside, starting one Radius in."),
                                  1, 1., 0., 1.);
    _forceOpen = geoOpsAddBoolKnob(this, page, tr("Force Open"), kGeoMaskByCurveParamForceOpen,
                                   tr("Treats closed curves as open ones, so nothing is inside them and only Thickness reaches 1."),
                                   false);
    _showCurves = geoOpsAddBoolKnob(this, page, tr("Show Curves"), kGeoMaskByCurveParamShowCurves,
                                    tr("Draws the Curves input in the viewer over the output, as a guide. The output itself does not change."),
                                    false);
    if (const KnobBoolPtr show = _showCurves.lock()) {
        show->setEvaluateOnChange(false);
    }
    _output.declare(this, page);
    _output.updateEnabled();
}

void
GeoMaskByCurve::onKnobsLoaded()
{
    _output.updateEnabled();
    updateGuide();
}

void
GeoMaskByCurve::updateGuide()
{
    const KnobBoolPtr show = _showCurves.lock();
    _guide.setShown(show && show->getValue());
}

bool
GeoMaskByCurve::knobChanged(KnobI* k,
                            ValueChangedReasonEnum /*reason*/,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    const KnobBoolPtr show = _showCurves.lock();
    if (show && (k == show.get())) {
        updateGuide();
        if (getApp()) {
            getApp()->renderAllViewers(true);
        }

        return true;
    }
    if (_output.isToggle(k)) {
        _output.updateEnabled();

        return true;
    }

    return false;
}

StatusEnum
GeoMaskByCurve::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    using GeoAttribOps::valueAt;
    GeoMaskCurveParams params;
    params.thickness = valueAt<KnobDouble, double>(_thickness, 0., args.time, args.view, 0);
    params.radius = valueAt<KnobDouble, double>(_radius, 0., args.time, args.view, 0);
    params.offset = valueAt<KnobDouble, double>(_offset, 1., args.time, args.view, 0);
    params.forceOpen = valueAt<KnobBool, bool>(_forceOpen, false, args.time, args.view, 0);
    const GeoMaskOutputParams output = _output.read(args.time, args.view);
    const double time = args.time;
    const ViewIdx view = args.view;

    const GeoDetailConstPtr curves = args.getInputDetail(1);
    _guide.setGuide(curves);
    const GeoMaskCurveSet set = curves ? geoMaskCurveSet(*curves, params.forceOpen) : GeoMaskCurveSet();
    std::string warning;
    if (!curves) {
        warning = tr("Nothing is connected to the Curves input; the mask is unchanged.").toStdString();
    } else if (set.empty()) {
        warning = tr("The Curves input holds no polylines, polygons or Bezier curves; the mask is unchanged.").toStdString();
    }

    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& builder, std::string* error) {
        if (!geoMaskWritableAttribute(builder, output.attribute, error)) {
            return eStatusFailed;
        }
        if (set.empty()) {
            return eStatusOK;
        }
        const GeoDetail& detail = builder.detail();
        GeoElementMask points;
        if (!geoMaskSelectPoints(_group, detail, time, view, &points, error)) {
            return eStatusFailed;
        }
        std::vector<double> values(detail.elementOffsetSize(eGeoAttribClassPoint), 0.);
        detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            const std::size_t o = (std::size_t)offset;
            if ((o < values.size()) && ((o >= points.size()) || points[o])) {
                values[o] = geoMaskCurveValue(set, params, detail.pointPosition(offset));
            }
        });

        return geoMaskApply(builder, points, values, output, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
    if (status == eStatusOK) {
        if (warning.empty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, warning);
        }
    }

    return status;
} // GeoMaskByCurve::renderGeometry

void
GeoMaskByCurve::setMaskDisplayActive(bool active)
{
    if (_display.setActive(active) && getApp()) {
        getApp()->renderAllViewers(true);
    }
}

bool
GeoMaskByCurve::isMaskDisplayActive() const
{
    return _display.isActive();
}

U64
GeoMaskByCurve::getViewerDisplayRevision() const
{
    return geoMaskDisplayRevision(_display, _guide);
}

GeoDetailConstPtr
GeoMaskByCurve::getViewerDisplayDetail(const GeoDetailConstPtr& output) const
{
    const KnobStringPtr attribute = _output.attributeKnob();

    return _guide.compose(_display.displayDetail(output, attribute ? attribute->getValue() : std::string(kGeoMaskDefaultAttribute)));
}

NATRON_NAMESPACE_EXIT
