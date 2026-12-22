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

#ifndef Engine_Nodes_Geometry_GeoConvert_h
#define Engine_Nodes_Geometry_GeoConvert_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOCONVERT "GeoConvert"

#define kGeoConvertParamGroup "group"
#define kGeoConvertParamConvert "convert"
#define kGeoConvertParamSampling "sampling"
#define kGeoConvertParamSegmentsPerSpan "segmentsPerSpan"
#define kGeoConvertParamSegmentLength "segmentLength"

NATRON_NAMESPACE_ENTER

enum GeoConvertDirectionEnum {
    eGeoConvertBezierToPolyline = 0,
    // Not in the Convert menu; convert() still honours it.
    eGeoConvertPolylineToBezier,
};

/** @brief What GeoConvert does; the defaults are the knobs' defaults. */
struct GeoConvertParams {
    // A primitive group pattern (see geoSelectGroupAs()); empty for every primitive.
    std::string group;
    GeoConvertDirectionEnum direction = eGeoConvertBezierToPolyline;
    GeoCurveSampling sampling;
};

/**
 * @brief Converts curves between Bezier and polyline primitives.
 *
 * Bezier to polyline cuts every span of a curve into segments, either a fixed number per span
 * or as many as fit a segment length, and puts a point on the curve at each cut. Polyline to
 * Bezier fits an open cubic through the polyline's points (Catmull-Rom tangents), keeping the
 * points as anchors. Primitive attributes are kept; point and vertex attributes are
 * interpolated along the curve. Primitives outside the group, and of the other type, are left
 * alone.
 **/
class GeoConvert
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOCONVERT,
        .label = "GeoConvert",
        .description = "Convert Bezier curves to polylines of points on the curve, by segments per span or by "
                       "segment length. Attributes are kept and interpolated.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoConvert.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoConvertParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoConvert(node);
    }

    explicit GeoConvert(NodePtr node);
    virtual ~GeoConvert();

    /** @brief False with @p error set for a malformed group pattern or a sampling that is not positive. */
    static bool convert(GeoDetailBuilder& builder,
                        const GeoConvertParams& params,
                        std::string* error);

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

    void updateVisibility();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _convert;
    KnobChoiceWPtr _sampling;
    KnobIntWPtr _segmentsPerSpan;
    KnobDoubleWPtr _segmentLength;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoConvert_h
