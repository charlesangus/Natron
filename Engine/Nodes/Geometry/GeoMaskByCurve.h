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

#ifndef Engine_Nodes_Geometry_GeoMaskByCurve_h
#define Engine_Nodes_Geometry_GeoMaskByCurve_h

#include <Python.h>

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/Geometry/GeoMaskCommon.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOMASKBYCURVE "GeoMaskByCurve"
#define kGeoMaskByCurveParamThickness "thickness"
#define kGeoMaskByCurveParamRadius "radius"
#define kGeoMaskByCurveParamOffset "offset"
#define kGeoMaskByCurveParamForceOpen "forceOpen"
#define kGeoMaskByCurveParamShowCurves "showCurves"

NATRON_NAMESPACE_ENTER

struct GeoMaskCurveParams {
    double thickness = 0.;
    double radius = 0.;
    double offset = 1.;
    bool forceOpen = false;
};

/**
 * @brief The curves of a detail flattened into the plane that fits them best, as 2D polylines.
 * A closed curve's polyline ends on its first point.
 **/
struct GeoMaskCurveSet {
    typedef std::array<double, 2> Point2;

    std::array<double, 3> origin = { 0., 0., 0. };
    std::array<double, 3> u = { 1., 0., 0. };
    std::array<double, 3> v = { 0., 0., 1. };
    std::vector<std::vector<Point2>> closed;
    std::vector<std::vector<Point2>> open;

    bool empty() const
    {
        return closed.empty() && open.empty();
    }

    Point2 project(const std::array<double, 3>& p) const;
};

/**
 * @brief Reads the polylines, polygons and Bezier curves of @p curves, Beziers flattened to a
 * tolerance of a thousandth of the curves' size. Polygons and polylines whose ends meet are
 * closed, unless @p forceOpen. With two or more independent directions the plane is the least
 * squares fit through every curve point; curves along one line take the plane through it that is
 * closest to facing up the Y axis.
 **/
GeoMaskCurveSet geoMaskCurveSet(const GeoDetail& curves,
                                bool forceOpen);

/**
 * @brief The mask at @p position: from the signed distance
 * sd = max(inside ? dc : -dc, thickness - do), with dc and do the distances to the closed and
 * open curves and inside the even-odd test against the closed ones, (sd + offset * radius) / radius
 * clamped to 0..1, or a step at sd = 0 when radius is 0. An edge closed curves run along in both
 * directions, as polygons side by side share or a polygon's cut into its hole has, is no edge for
 * dc, so a triangulated or hole-bridged area keeps its soft edge on its outline only.
 **/
double geoMaskCurveValue(const GeoMaskCurveSet& set,
                         const GeoMaskCurveParams& params,
                         const std::array<double, 3>& position);

/**
 * @brief A GeoMaskCurveSet's segments in uniform grids, so each point visits only the segments
 * near it. value() gives exactly geoMaskCurveValue()'s result. Read-only once built, so one index
 * serves many threads.
 **/
class GeoMaskCurveIndex {
public:
    typedef GeoMaskCurveSet::Point2 Point2;
    typedef std::array<Point2, 2> Segment;

    explicit GeoMaskCurveIndex(const GeoMaskCurveSet& set);

    double value(const GeoMaskCurveParams& params,
                 const std::array<double, 3>& position) const;

private:
    // Each segment is listed in every square cell its bounding box overlaps.
    struct Grid {
        Point2 lo = { 0., 0. };
        double cell = 1.;
        int nx = 0;
        int ny = 0;
        std::vector<Segment> segments;
        std::vector<std::size_t> start;
        std::vector<std::uint32_t> items;

        void build(std::vector<Segment> from);
        // Infinite when there are no segments.
        double distance(const Point2& p) const;
    };

    // Each segment is listed in every horizontal band its y range overlaps.
    struct Bands {
        double lo = 0.;
        double height = 1.;
        int count = 0;
        std::vector<Segment> segments;
        std::vector<std::size_t> start;
        std::vector<std::uint32_t> items;

        void build(std::vector<Segment> from);
        bool insideEvenOdd(const Point2& p) const;
    };

    GeoMaskCurveSet _plane;
    Grid _closed;
    Grid _open;
    Bands _bands;
};

class GeoMaskByCurve
    : public NativeEffectBase,
      public GeoMaskDisplayNode {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Geometry", .kind = eDataKindGeometry },
        InputSpec { .label = "Curves", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOMASKBYCURVE,
        .label = "GeoMaskByCurve",
        .description = "Writes a 0 to 1 point mask from curves: 1 inside closed curves and near open "
                       "ones, falling off over a radius, measured in the plane the curves lie in.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoMaskByCurve.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoMaskParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoMaskByCurve(node);
    }

    explicit GeoMaskByCurve(NodePtr node);

    virtual ~GeoMaskByCurve();

    virtual void setMaskDisplayActive(bool active) OVERRIDE FINAL;
    virtual bool isMaskDisplayActive() const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual GeoDetailConstPtr getViewerDisplayDetail(const GeoDetailConstPtr& output) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual U64 getViewerDisplayRevision() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    void updateGuide();

    GeoGroupKnobs _group;
    KnobDoubleWPtr _thickness;
    KnobDoubleWPtr _radius;
    KnobDoubleWPtr _offset;
    KnobBoolWPtr _forceOpen;
    KnobBoolWPtr _showCurves;
    GeoMaskOutputKnobs _output;
    GeoMaskDisplayState _display;
    GeoMaskGuideState _guide;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoMaskByCurve_h
