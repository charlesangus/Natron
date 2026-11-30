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

#include "GeoRevolve.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoCurveArc.h"
#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef std::array<double, 3> Vec3;

constexpr double kPi = 3.14159265358979323846;

Vec3
operator+(const Vec3& a,
          const Vec3& b)
{
    return { a[0] + b[0], a[1] + b[1], a[2] + b[2] };
}

Vec3
operator-(const Vec3& a,
          const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

Vec3
operator*(double s,
          const Vec3& a)
{
    return { s * a[0], s * a[1], s * a[2] };
}

double
dot(const Vec3& a,
    const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

double
norm(const Vec3& a)
{
    return std::sqrt(dot(a, a));
}

template <typename T>
T
valueAt(const std::weak_ptr<Knob<T>>& knob,
        T fallback,
        double time,
        ViewSpec view,
        int dimension = 0)
{
    if (const std::shared_ptr<Knob<T>> locked = knob.lock()) {
        return locked->getValueAtTime(time, dimension, view);
    }

    return fallback;
}

bool
isSelected(const GeoElementMask& mask,
           GeoOffset prim)
{
    return std::size_t(prim) < mask.size() && mask[std::size_t(prim)];
}

/** The distinct points of a curve primitive in order; a closed curve does not repeat its first point. */
bool
readProfile(const GeoDetail& detail,
            GeoOffset prim,
            std::vector<Vec3>* points,
            std::vector<GeoElementMix>* pointMix,
            std::vector<GeoElementMix>* vertexMix,
            bool* closed)
{
    const GeoCurveArc arc(detail, prim, true);
    if (!arc.valid()) {
        return false;
    }
    std::vector<double> parameters(1, 0.);
    arc.interiorBreaks(0., arc.parameterEnd(), parameters);
    if (!arc.wraps()) {
        parameters.push_back(arc.parameterEnd());
    }
    points->clear();
    pointMix->clear();
    vertexMix->clear();
    for (const double u : parameters) {
        const GeoCurveSample sample = arc.atParameter(u);
        points->push_back(sample.position);
        pointMix->push_back(geoSamplePointMix(detail, prim, sample));
        vertexMix->push_back(geoSampleVertexMix(detail, prim, sample));
    }
    *closed = arc.wraps() && points->size() >= 3;

    return points->size() >= 2;
}

struct Corner {
    GeoOffset point;
    double u;
    double v;
    // The profile point the corner lies on.
    std::size_t profilePoint = 0;
};

/** Drops corners that repeat the point before them, around the polygon; false when fewer than three remain. */
bool
removeRepeats(std::vector<Corner>* polygon)
{
    std::vector<Corner> kept;
    for (std::size_t j = 0; j < polygon->size(); ++j) {
        if (kept.empty() || kept.back().point != (*polygon)[j].point) {
            kept.push_back((*polygon)[j]);
        }
    }
    while (kept.size() > 1 && kept.back().point == kept.front().point) {
        kept.pop_back();
    }
    *polygon = std::move(kept);

    return polygon->size() >= 3;
}

} // anonymous namespace

bool
GeoRevolve::revolve(GeoDetailBuilder& builder,
                    const GeoRevolveParams& params,
                    std::string* error)
{
    const auto fail = [error](const char* message) {
        if (error) {
            *error = message;
        }

        return false;
    };
    if (params.divisions < 1) {
        return fail("Divisions must be at least 1");
    }
    const double axisLength = norm(params.direction);
    if (!(axisLength > 0.) || !std::isfinite(axisLength)) {
        return fail("The axis direction must not be zero");
    }
    const double sweep = params.endAngle - params.startAngle;
    if (!(std::abs(sweep) > 0.)) {
        return fail("The start and end angles must differ");
    }
    const Vec3 axis = (1. / axisLength) * params.direction;
    const Vec3& origin = params.origin;
    const std::size_t d = std::size_t(params.divisions);
    const bool wrap = params.revolveType == eGeoRevolveTypeClosed
        && std::abs(std::remainder(sweep, 360.)) <= 1e-9 * std::max(1., std::abs(sweep));
    const std::size_t rings = wrap ? d : d + 1;
    std::vector<double> angles(d + 1);
    for (std::size_t k = 0; k <= d; ++k) {
        angles[k] = (params.startAngle + sweep * double(k) / double(d)) * kPi / 180.;
    }

    const GeoDetail source = builder.detail();
    GeoElementMask mask(source.elementOffsetSize(eGeoAttribClassPrimitive), 0);
    if (!geoSelectElements(source, eGeoAttribClassPrimitive, params.group, &mask, error)) {
        return false;
    }

    std::vector<std::int32_t> counts;
    std::vector<Corner> corners;
    // The profile primitive and the vertex mixes behind each polygon's corners.
    std::vector<GeoOffset> origins;
    std::vector<std::vector<GeoElementMix>> vertexMixes;
    std::vector<std::size_t> profileOfPolygon;
    GeoOffset currentOrigin = 0;
    std::size_t currentProfile = 0;
    const auto addPolygon = [&](std::vector<Corner> polygon) {
        if (removeRepeats(&polygon)) {
            origins.push_back(currentOrigin);
            profileOfPolygon.push_back(currentProfile);
            counts.push_back(std::int32_t(polygon.size()));
            corners.insert(corners.end(), polygon.begin(), polygon.end());
        }
    };
    std::vector<GeoOffset> removed;
    std::vector<Vec3> profile;
    std::vector<GeoElementMix> pointMix;
    std::vector<GeoElementMix> vertexMix;
    source.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        bool closed = false;
        if (!isSelected(mask, prim) || !readProfile(source, prim, &profile, &pointMix, &vertexMix, &closed)) {
            return;
        }
        const std::size_t n = profile.size();
        std::vector<double> heights(n);
        std::vector<double> radii(n);
        std::vector<Vec3> radial(n);
        double extent = 0.;
        for (std::size_t i = 0; i < n; ++i) {
            const Vec3 v = profile[i] - origin;
            heights[i] = dot(v, axis);
            radial[i] = v - heights[i] * axis;
            radii[i] = norm(radial[i]);
            extent = std::max(extent, norm(v));
        }
        // Relative to the profile's size, so float32 positions that sit on the axis up to rounding still fuse.
        const double tolerance = 1e-6 * extent;
        std::vector<char> onAxis(n, 0);
        std::size_t pointCount = 0;
        for (std::size_t i = 0; i < n; ++i) {
            onAxis[i] = radii[i] <= tolerance;
            pointCount += onAxis[i] ? 1 : rings;
        }
        if (std::count(onAxis.begin(), onAxis.end(), 1) == std::ptrdiff_t(n)) {
            return;
        }

        const GeoOffset first = builder.appendPoints(GeoIndex(pointCount));
        std::vector<std::vector<GeoOffset>> ids(n);
        std::vector<std::vector<Vec3>> placed(n);
        GeoOffset next = first;
        for (std::size_t i = 0; i < n; ++i) {
            if (onAxis[i]) {
                ids[i].assign(rings, next);
                placed[i].assign(rings, profile[i]);
                builder.setPointPosition(next, profile[i][0], profile[i][1], profile[i][2]);
                ++next;
                continue;
            }
            const Vec3 along = origin + heights[i] * axis;
            const Vec3 turned = cross(axis, radial[i]);
            for (std::size_t k = 0; k < rings; ++k) {
                const Vec3 q = along + std::cos(angles[k]) * radial[i] + std::sin(angles[k]) * turned;
                ids[i].push_back(next);
                placed[i].push_back(q);
                builder.setPointPosition(next, q[0], q[1], q[2]);
                ++next;
            }
        }

        const GeoAttributePairs pointPairs = geoCarriedAttributes(source, builder, eGeoAttribClassPoint, false);
        for (std::size_t i = 0; i < n; ++i) {
            const GeoOffset origin = pointMix[i].t < 0.5 ? pointMix[i].a : pointMix[i].b;
            if (onAxis[i]) {
                geoCarryMix(pointPairs, std::size_t(ids[i][0]), pointMix[i]);
                geoCarryGroups(source, builder, eGeoAttribClassPoint, origin, ids[i][0], 1);
                continue;
            }
            for (std::size_t k = 0; k < rings; ++k) {
                geoCarryMix(pointPairs, std::size_t(ids[i][k]), pointMix[i]);
            }
            geoCarryGroups(source, builder, eGeoAttribClassPoint, origin, ids[i][0], GeoOffset(rings));
        }

        currentOrigin = prim;
        currentProfile = vertexMixes.size();
        vertexMixes.push_back(vertexMix);
        std::vector<double> v(1, 0.);
        const std::size_t segments = closed ? n : n - 1;
        for (std::size_t j = 0; j < segments; ++j) {
            v.push_back(v.back() + norm(profile[(j + 1) % n] - profile[j]));
        }
        const double profileLength = v.back();
        for (double& value : v) {
            value = profileLength > 0. ? value / profileLength : 0.;
        }
        const auto corner = [&](std::size_t i, std::size_t k) {
            return Corner { ids[i % n][k % rings], double(k) / double(d), v[i], i % n };
        };

        for (std::size_t i = 0; i < segments; ++i) {
            const std::size_t i1 = (i + 1) % n;
            if (!(norm(profile[i1] - profile[i]) > 0.) || (onAxis[i] && onAxis[i1])) {
                continue;
            }
            for (std::size_t k = 0; k < d; ++k) {
                addPolygon({ corner(i, k), corner(i, k + 1), corner(i + 1, k + 1), corner(i + 1, k) });
            }
        }

        if (params.endCaps && !wrap) {
            double minR = radii[0], maxR = radii[0], minH = heights[0], maxH = heights[0];
            for (std::size_t i = 0; i < n; ++i) {
                minR = std::min(minR, radii[i]);
                maxR = std::max(maxR, radii[i]);
                minH = std::min(minH, heights[i]);
                maxH = std::max(maxH, heights[i]);
            }
            const double capExtent = std::max(maxR - minR, maxH - minH) > 0. ? std::max(maxR - minR, maxH - minH) : 1.;
            for (int end = 0; end < 2; ++end) {
                const std::size_t ring = end == 0 ? 0 : d;
                std::vector<Corner> cap;
                Vec3 normal = { 0., 0., 0. };
                Vec3 centre = { 0., 0., 0. };
                for (std::size_t i = 0; i < n; ++i) {
                    cap.push_back(Corner { ids[i][ring], (radii[i] - minR) / capExtent, (heights[i] - minH) / capExtent, i });
                    const Vec3& a = placed[i][ring];
                    const Vec3& b = placed[(i + 1) % n][ring];
                    normal = normal + cross(a, b);
                    centre = centre + a;
                }
                centre = (1. / double(n)) * centre;
                // The start cap faces back against the turning, the end cap on along it.
                const double sign = (sweep > 0. ? 1. : -1.) * (end == 0 ? -1. : 1.);
                const Vec3 facing = sign * cross(axis, centre - origin);
                if (dot(normal, facing) < 0.) {
                    std::reverse(cap.begin(), cap.end());
                }
                if (norm(normal) > 0.) {
                    addPolygon(std::move(cap));
                }
            }
        }
        removed.push_back(prim);
    });

    if (!counts.empty()) {
        std::vector<GeoOffset> points;
        points.reserve(corners.size());
        for (const Corner& c : corners) {
            points.push_back(c.point);
        }
        const GeoOffset firstVertex = builder.detail().vertexMap().offsetSize();
        const GeoOffset firstPrimitive = builder.detail().primitiveMap().offsetSize();
        builder.appendPrimitives(eGeoPrimitivePolygon, counts, points);
        const GeoAttributePairs primitivePairs = geoCarriedAttributes(source, builder, eGeoAttribClassPrimitive, false);
        const GeoAttributePairs vertexPairs = geoCarriedAttributes(source, builder, eGeoAttribClassVertex, false);
        std::size_t corner = 0;
        for (std::size_t p = 0; p < counts.size(); ++p) {
            GeoElementMix whole;
            whole.a = whole.b = origins[p];
            geoCarryMix(primitivePairs, std::size_t(firstPrimitive) + p, whole);
            geoCarryGroups(source, builder, eGeoAttribClassPrimitive, origins[p], firstPrimitive + GeoOffset(p), 1);
            for (std::int32_t j = 0; j < counts[p]; ++j, ++corner) {
                geoCarryMix(vertexPairs, std::size_t(firstVertex) + corner, vertexMixes[profileOfPolygon[p]][corners[corner].profilePoint]);
            }
        }
        if (params.computeUVs) {
            GeoAttribute* uv = builder.attributeForWriting(eGeoAttribClassVertex, "uv");
            if (!uv || uv->isArray() || uv->tupleSize() < 2
                || (uv->storage() != eGeoStorageFloat32 && uv->storage() != eGeoStorageFloat64)) {
                GeoAttributeDesc desc;
                desc.name = "uv";
                desc.storage = eGeoStorageFloat32;
                desc.tupleSize = 3;
                uv = &builder.addAttribute(eGeoAttribClassVertex, desc);
            }
            for (std::size_t j = 0; j < corners.size(); ++j) {
                const std::size_t vertex = std::size_t(firstVertex) + j;
                if (uv->storage() == eGeoStorageFloat64) {
                    uv->set<double>(vertex, corners[j].u, 0);
                    uv->set<double>(vertex, corners[j].v, 1);
                } else {
                    uv->set<float>(vertex, float(corners[j].u), 0);
                    uv->set<float>(vertex, float(corners[j].v), 1);
                }
            }
        }
    }
    builder.deletePrimitives(removed, true);

    return true;
}

GeoRevolve::GeoRevolve(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoRevolve::~GeoRevolve()
{
}

const NodeSpec*
GeoRevolve::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoRevolve::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kGeoRevolveParamGroup);
    group->setHintToolTip(tr("The profile curves to revolve: element numbers and ranges (0-10, 0-20:2), group names or "
                             "globs, * for everything, @attribute comparisons, and the prefixes ! (everything the term does "
                             "not select) and ^ (remove the term's elements). Blank means every primitive. Primitives that "
                             "are not curves pass through.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    KnobDoublePtr origin = createKnob<KnobDouble>(tr("Origin").toStdString(), 3);
    origin->setName(kGeoRevolveParamOrigin);
    origin->setHintToolTip(tr("A point on the axis of revolution.").toStdString());
    for (int i = 0; i < 3; ++i) {
        origin->setDefaultValue(0., i);
        origin->setDisplayMinimum(-10., i);
        origin->setDisplayMaximum(10., i);
    }
    page->addKnob(origin);
    _origin = origin;

    KnobDoublePtr direction = createKnob<KnobDouble>(tr("Direction").toStdString(), 3);
    direction->setName(kGeoRevolveParamDirection);
    direction->setHintToolTip(tr("The direction of the axis of revolution. Positive angles turn right-handed about it.").toStdString());
    const double directionDefaults[3] = { 0., 1., 0. };
    for (int i = 0; i < 3; ++i) {
        direction->setDefaultValue(directionDefaults[i], i);
        direction->setDisplayMinimum(-1., i);
        direction->setDisplayMaximum(1., i);
    }
    page->addKnob(direction);
    _direction = direction;

    KnobIntPtr divisions = createKnob<KnobInt>(tr("Divisions").toStdString());
    divisions->setName(kGeoRevolveParamDivisions);
    divisions->setHintToolTip(tr("The steps the turn from the start angle to the end angle is cut into.").toStdString());
    divisions->setDefaultValue(12);
    divisions->setMinimum(1);
    divisions->setDisplayMinimum(1);
    divisions->setDisplayMaximum(64);
    divisions->setAnimationEnabled(false);
    page->addKnob(divisions);
    _divisions = divisions;

    KnobDoublePtr startAngle = createKnob<KnobDouble>(tr("Start Angle").toStdString());
    startAngle->setName(kGeoRevolveParamStartAngle);
    startAngle->setHintToolTip(tr("Where the turn starts, in degrees about the axis from the profile as it is drawn.").toStdString());
    startAngle->setDefaultValue(0.);
    startAngle->setDisplayMinimum(-360.);
    startAngle->setDisplayMaximum(360.);
    page->addKnob(startAngle);
    _startAngle = startAngle;

    KnobDoublePtr endAngle = createKnob<KnobDouble>(tr("End Angle").toStdString());
    endAngle->setName(kGeoRevolveParamEndAngle);
    endAngle->setHintToolTip(tr("Where the turn ends, in degrees about the axis from the profile as it is drawn.").toStdString());
    endAngle->setDefaultValue(360.);
    endAngle->setDisplayMinimum(-360.);
    endAngle->setDisplayMaximum(360.);
    page->addKnob(endAngle);
    _endAngle = endAngle;

    KnobChoicePtr type = createKnob<KnobChoice>(tr("Revolve Type").toStdString());
    type->setName(kGeoRevolveParamRevolveType);
    type->setHintToolTip(tr("Whether a whole turn joins up.").toStdString());
    std::vector<ChoiceOption> typeOptions;
    typeOptions.push_back(ChoiceOption("closed", tr("Closed").toStdString(),
                                       tr("When the turn is a whole number of revolutions, the last step joins the first, "
                                          "with no seam of doubled points. Other turns stay open.")
                                           .toStdString()));
    typeOptions.push_back(ChoiceOption("open", tr("Open").toStdString(),
                                       tr("The surface always has a start and an end edge, even after a whole turn.").toStdString()));
    type->populateChoices(typeOptions);
    type->setDefaultValue((int)eGeoRevolveTypeClosed);
    type->setAnimationEnabled(false);
    page->addKnob(type);
    _revolveType = type;

    KnobBoolPtr caps = createKnob<KnobBool>(tr("End Caps").toStdString());
    caps->setName(kGeoRevolveParamEndCaps);
    caps->setHintToolTip(tr("Closes an open revolution with a polygon through the profile at the start and at the end.").toStdString());
    caps->setDefaultValue(false);
    caps->setAnimationEnabled(false);
    page->addKnob(caps);
    _endCaps = caps;

    KnobBoolPtr computeUVs = createKnob<KnobBool>(tr("Compute UVs").toStdString());
    computeUVs->setName(kGeoRevolveParamComputeUVs);
    computeUVs->setHintToolTip(tr("Writes the uv vertex attribute: U from 0 to 1 around the turn and V from 0 to 1 along the "
                                  "profile by length. Caps are mapped flat from the profile.")
                                   .toStdString());
    computeUVs->setDefaultValue(false);
    computeUVs->setAnimationEnabled(false);
    page->addKnob(computeUVs);
    _computeUVs = computeUVs;

    updateEnabled();
}

void
GeoRevolve::updateEnabled()
{
    const KnobBoolPtr caps = _endCaps.lock();
    const KnobChoicePtr type = _revolveType.lock();
    const KnobDoublePtr start = _startAngle.lock();
    const KnobDoublePtr end = _endAngle.lock();
    if (!caps || !type || !start || !end) {
        return;
    }
    const double sweep = end->getValue() - start->getValue();
    const bool whole = std::abs(sweep) > 0. && std::abs(std::remainder(sweep, 360.)) <= 1e-9 * std::max(1., std::abs(sweep));
    caps->setAllDimensionsEnabled(type->getValue() == eGeoRevolveTypeOpen || !whole);
}

void
GeoRevolve::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoRevolve::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    const KnobIWPtr watched[] = { _revolveType, _startAngle, _endAngle };
    for (const KnobIWPtr& knob : watched) {
        const KnobIPtr locked = knob.lock();
        if (locked && k == locked.get()) {
            updateEnabled();

            return true;
        }
    }

    return false;
}

StatusEnum
GeoRevolve::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    GeoRevolveParams p;
    p.group = valueAt<std::string>(_group, p.group, args.time, args.view);
    for (int i = 0; i < 3; ++i) {
        p.origin[std::size_t(i)] = valueAt<double>(_origin, p.origin[std::size_t(i)], args.time, args.view, i);
        p.direction[std::size_t(i)] = valueAt<double>(_direction, p.direction[std::size_t(i)], args.time, args.view, i);
    }
    p.divisions = valueAt<int>(_divisions, p.divisions, args.time, args.view);
    p.startAngle = valueAt<double>(_startAngle, p.startAngle, args.time, args.view);
    p.endAngle = valueAt<double>(_endAngle, p.endAngle, args.time, args.view);
    const int type = valueAt<int>(_revolveType, (int)p.revolveType, args.time, args.view);
    if (type >= eGeoRevolveTypeClosed && type <= eGeoRevolveTypeOpen) {
        p.revolveType = (GeoRevolveTypeEnum)type;
    }
    p.endCaps = valueAt<bool>(_endCaps, p.endCaps, args.time, args.view);
    p.computeUVs = valueAt<bool>(_computeUVs, p.computeUVs, args.time, args.view);

    return renderGeometryFromInput(args, 0, [&p](GeoDetailBuilder& detail, std::string* error) {
        try {
            return revolve(detail, p, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
