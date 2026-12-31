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

#include "GeoMaskByGeometry.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoBVH.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoWindingNumber.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/PoolParallelFor.h"
#include "Engine/TLSHolder.h"

NATRON_NAMESPACE_ENTER

namespace {
bool
hasPackedGeometry(const GeoDetail& detail)
{
    bool found = false;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) == eGeoPrimitivePackedGeometry) {
            found = true;
        }
    });

    return found;
}

double
falloff(double distance,
        double radius)
{
    if (!(radius > 0.)) {
        return (distance <= 0.) ? 1. : 0.;
    }

    return std::clamp(1. - distance / radius, 0., 1.);
}
} // anonymous namespace

GeoMaskGeometryTarget::GeoMaskGeometryTarget(const GeoDetail& maskBy,
                                             std::vector<std::string>* warnings)
{
    const GeoDetail detail = hasPackedGeometry(maskBy) ? geoUnpackPackedGeometry(maskBy, warnings) : maskBy;
    _bvh = std::make_shared<const GeoBVH>(detail);

    _points.assign(detail.elementOffsetSize(eGeoAttribClassPoint), std::array<double, 3> { 0., 0., 0. });
    detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
        _points[std::size_t(offset)] = detail.pointPosition(offset);
    });
    std::vector<std::array<double, 3>> corners;
    std::vector<GeoOffset> cornerPoints;
    std::vector<std::uint32_t> remaining;
    std::vector<std::array<std::uint32_t, 3>> triangles;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) != eGeoPrimitivePolygon) {
            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(prim);
        if (range.count < 3) {
            return;
        }
        corners.clear();
        cornerPoints.clear();
        for (GeoOffset i = 0; i < range.count; ++i) {
            const GeoOffset point = detail.vertexPoint(range.start + i);
            cornerPoints.push_back(point);
            corners.push_back(_points[std::size_t(point)]);
        }
        triangles.clear();
        geoTriangulatePolygon(corners, remaining, triangles);
        for (const std::array<std::uint32_t, 3>& t : triangles) {
            _triangles.push_back({ std::int32_t(cornerPoints[t[0]]), std::int32_t(cornerPoints[t[1]]), std::int32_t(cornerPoints[t[2]]) });
        }
    });
}

double
GeoMaskGeometryTarget::distance(const std::array<double, 3>& position) const
{
    if (!_bvh) {
        return std::numeric_limits<double>::infinity();
    }
    const GeoBVH::Hit hit = _bvh->closest(position);

    return (hit.primitive < 0) ? std::numeric_limits<double>::infinity() : hit.distance;
}

double
GeoMaskGeometryTarget::winding(const std::array<double, 3>& position) const
{
    return geoWindingNumber(std::span<const std::array<double, 3>>(_points.data(), _points.size()),
                            std::span<const std::array<std::int32_t, 3>>(_triangles.data(), _triangles.size()),
                            position);
}

bool
GeoMaskGeometryTarget::inside(GeoMaskGeometryTreatAsEnum treatAs,
                              const std::array<double, 3>& position) const
{
    const double w = winding(position);
    if (!std::isfinite(w)) {
        return false;
    }
    if (treatAs == eGeoMaskGeometrySurface) {
        return w > 0.;
    }

    return (std::llround(w) % 2) != 0;
}

double
geoMaskGeometryValue(const GeoMaskGeometryTarget& target,
                     const GeoMaskGeometryParams& params,
                     const std::array<double, 3>& position)
{
    const double d = target.distance(position);
    switch (params.method) {
    case eGeoMaskGeometryFromSurface:

        return falloff(d, params.radius);
    case eGeoMaskGeometryInside:
        if (!target.inside(params.treatAs, position)) {
            return 1.;
        }
        if (!(params.radius > 0.)) {
            return 0.;
        }

        return std::clamp(1. - d / params.radius, 0., 1.);
    case eGeoMaskGeometryOutside:
    default:
        if (target.inside(params.treatAs, position)) {
            return 1.;
        }

        return falloff(d, params.radius);
    }
}

GeoMaskByGeometry::GeoMaskByGeometry(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoMaskByGeometry::~GeoMaskByGeometry()
{
}

const NodeSpec*
GeoMaskByGeometry::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoMaskByGeometry::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    geoMaskDeclareGroup(&_group, this, page);
    std::vector<ChoiceOption> methods;
    methods.push_back(ChoiceOption("fromSurface", tr("Distance from Surface").toStdString(),
                                   tr("1 on the surface, falling to 0 at Radius from it, on either side.").toStdString()));
    methods.push_back(ChoiceOption("inside", tr("Distance Inside").toStdString(),
                                   tr("1 outside and on the surface, falling to 0 at Radius deep inside.").toStdString()));
    methods.push_back(ChoiceOption("outside", tr("Distance Outside").toStdString(),
                                   tr("1 inside and on the surface, falling to 0 at Radius outside.").toStdString()));
    _method = geoOpsAddChoiceKnob(this, page, tr("Method"), kGeoMaskByGeometryParamMethod,
                                  tr("What the mask measures from the Geometry to Mask By."),
                                  methods, (int)eGeoMaskGeometryOutside);
    std::vector<ChoiceOption> treatAs;
    treatAs.push_back(ChoiceOption("solid", tr("Solid").toStdString(),
                                   tr("Closed meshes: a point is inside when it is enclosed an odd number of times. Holes and overlaps are tolerated.").toStdString()));
    treatAs.push_back(ChoiceOption("surface", tr("Surface").toStdString(),
                                   tr("Open sheets such as a single grid: a point is inside when it lies on the side the polygons face away from.").toStdString()));
    _treatAs = geoOpsAddChoiceKnob(this, page, tr("Treat As"), kGeoMaskByGeometryParamTreatAs,
                                   tr("How Distance Inside and Distance Outside decide which points are inside the Geometry to Mask By."),
                                   treatAs, (int)eGeoMaskGeometrySolid);
    _radius = geoOpsAddDoubleKnob(this, page, tr("Radius"), kGeoMaskByGeometryParamRadius,
                                  tr("The distance over which the mask falls from 1 to 0. 0 gives a hard edge at the surface."),
                                  1, 0., 0., 10.);
    _showGeometry = geoOpsAddBoolKnob(this, page, tr("Show Geometry"), kGeoMaskByGeometryParamShowGeometry,
                                      tr("Draws the Geometry to Mask By in the viewer over the output, as a guide. The output itself does not change."),
                                      false);
    if (const KnobBoolPtr show = _showGeometry.lock()) {
        show->setEvaluateOnChange(false);
    }
    _output.declare(this, page);
    _output.updateEnabled();
}

void
GeoMaskByGeometry::onKnobsLoaded()
{
    _output.updateEnabled();
    updateGuide();
}

void
GeoMaskByGeometry::updateGuide()
{
    const KnobBoolPtr show = _showGeometry.lock();
    _guide.setShown(show && show->getValue());
}

bool
GeoMaskByGeometry::knobChanged(KnobI* k,
                               ValueChangedReasonEnum /*reason*/,
                               ViewSpec /*view*/,
                               double /*time*/,
                               bool /*originatedFromMainThread*/)
{
    const KnobBoolPtr show = _showGeometry.lock();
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
GeoMaskByGeometry::renderGeometry(const GeoRenderActionArgs& args,
                                  GeoDetailConstPtr* outputDetail,
                                  std::string* errorMessage)
{
    using GeoAttribOps::valueAt;
    GeoMaskGeometryParams params;
    params.method = (GeoMaskGeometryMethodEnum)std::clamp(valueAt<KnobChoice, int>(_method, (int)eGeoMaskGeometryOutside, args.time, args.view, 0),
                                                          (int)eGeoMaskGeometryFromSurface, (int)eGeoMaskGeometryOutside);
    params.treatAs = (GeoMaskGeometryTreatAsEnum)std::clamp(valueAt<KnobChoice, int>(_treatAs, (int)eGeoMaskGeometrySolid, args.time, args.view, 0),
                                                            (int)eGeoMaskGeometrySolid, (int)eGeoMaskGeometrySurface);
    params.radius = valueAt<KnobDouble, double>(_radius, 0., args.time, args.view, 0);
    const GeoMaskOutputParams output = _output.read(args.time, args.view);
    const double time = args.time;
    const ViewIdx view = args.view;

    const GeoDetailConstPtr maskBy = args.getInputDetail(1);
    _guide.setGuide(maskBy);
    std::vector<std::string> warnings;
    std::unique_ptr<GeoMaskGeometryTarget> target;
    if (maskBy) {
        target.reset(new GeoMaskGeometryTarget(*maskBy, &warnings));
    }
    if (!maskBy) {
        warnings.push_back(tr("Nothing is connected to the Geometry to Mask By input; the mask is unchanged.").toStdString());
    } else if (target->empty()) {
        warnings.push_back(tr("The Geometry to Mask By input holds no polygons; the mask is unchanged.").toStdString());
    }

    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& builder, std::string* error) {
        if (!geoMaskWritableAttribute(builder, output.attribute, error)) {
            return eStatusFailed;
        }
        if (!target || target->empty()) {
            return eStatusOK;
        }
        const GeoDetail& detail = builder.detail();
        GeoElementMask points;
        if (!geoMaskSelectPoints(_group, detail, time, view, &points, error)) {
            return eStatusFailed;
        }
        std::vector<GeoOffset> offsets;
        detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset offset) {
            const std::size_t o = (std::size_t)offset;
            if ((o >= points.size()) || points[o]) {
                offsets.push_back(offset);
            }
        });
        std::vector<double> values(detail.elementOffsetSize(eGeoAttribClassPoint), 0.);
        const int chunk = 256;
        const int chunks = int((offsets.size() + chunk - 1) / chunk);
        parallelForOnGlobalPool(chunks, AppTLS::currentThreadBudget(), [&](int c) {
            const std::size_t end = std::min(offsets.size(), std::size_t(c + 1) * chunk);
            for (std::size_t i = std::size_t(c) * chunk; i < end; ++i) {
                values[std::size_t(offsets[i])] = geoMaskGeometryValue(*target, params, detail.pointPosition(offsets[i]));
            }
        });

        return geoMaskApply(builder, points, values, output, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
    if (status == eStatusOK) {
        if (warnings.empty()) {
            clearPersistentMessage(false);
        } else {
            std::string text;
            for (const std::string& w : warnings) {
                text += (text.empty() ? "" : "\n") + w;
            }
            setPersistentMessage(eMessageTypeWarning, text);
        }
    }

    return status;
} // GeoMaskByGeometry::renderGeometry

void
GeoMaskByGeometry::setMaskDisplayActive(bool active)
{
    if (_display.setActive(active) && getApp()) {
        getApp()->renderAllViewers(true);
    }
}

bool
GeoMaskByGeometry::isMaskDisplayActive() const
{
    return _display.isActive();
}

U64
GeoMaskByGeometry::getViewerDisplayRevision() const
{
    return geoMaskDisplayRevision(_display, _guide);
}

GeoDetailConstPtr
GeoMaskByGeometry::getViewerDisplayDetail(const GeoDetailConstPtr& output) const
{
    const KnobStringPtr attribute = _output.attributeKnob();

    return _guide.compose(_display.displayDetail(output, attribute ? attribute->getValue() : std::string(kGeoMaskDefaultAttribute)));
}

NATRON_NAMESPACE_EXIT
