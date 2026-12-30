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

#ifndef Engine_Nodes_Geometry_GeoResample_h
#define Engine_Nodes_Geometry_GeoResample_h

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

#define PLUGINID_NATRON_GEORESAMPLE "GeoResample"

#define kGeoResampleParamGroup "group"
#define kGeoResampleParamUseMaximumSegmentLength "useMaximumSegmentLength"
#define kGeoResampleParamMaximumSegmentLength "maximumSegmentLength"
#define kGeoResampleParamUseMaximumSegments "useMaximumSegments"
#define kGeoResampleParamMaximumSegments "maximumSegments"
#define kGeoResampleParamLastSegment "lastSegment"
#define kGeoResampleParamTreatPolygonsAsClosed "treatPolygonsAsClosed"
#define kGeoResampleParamOutputCurveU "outputCurveU"
#define kGeoResampleParamCurveUAttribute "curveUAttribute"
#define kGeoResampleParamOutputTangentU "outputTangentU"
#define kGeoResampleParamTangentUAttribute "tangentUAttribute"

NATRON_NAMESPACE_ENTER

enum GeoResampleLastSegmentEnum {
    eGeoResampleLastSegmentEven = 0,
    eGeoResampleLastSegmentRemainder,
};

/** @brief How GeoResample cuts curves; the defaults are the knobs' defaults. */
struct GeoResampleParams {
    std::string group;
    bool useMaximumSegmentLength = true;
    double maximumSegmentLength = 0.1;
    bool useMaximumSegments = false;
    int maximumSegments = 10;
    GeoResampleLastSegmentEnum lastSegment = eGeoResampleLastSegmentEven;
    bool treatPolygonsAsClosed = true;
    bool outputCurveU = false;
    std::string curveUAttribute = "curveu";
    bool outputTangentU = false;
    std::string tangentUAttribute = "tangentu";
};

/**
 * @brief Replaces polygons, polylines and Bezier curves with polylines whose points are evenly
 * spaced along the curve's arc length.
 *
 * With only a maximum segment length a curve gets the fewest segments that are all at most that
 * long; with only a maximum segment count it gets exactly that many; with both, the smaller
 * count. With neither, curves pass through. The last segment is either one of equal segments
 * (even subdivisions) or what is left after segments of exactly the maximum length; the
 * remainder applies only while the length decides the count. A closed curve's polyline returns
 * to its first point.
 *
 * The resampled polylines are appended after the other primitives. Attributes of points and
 * vertices are interpolated between the vertices (control points for Bezier curves) around each
 * new point.
 **/
class GeoResample
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEORESAMPLE,
        .label = "GeoResample",
        .description = "Resample curves into polylines with evenly spaced points, by segment length or segment count.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoResample.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoResampleParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoResample(node);
    }

    explicit GeoResample(NodePtr node);
    virtual ~GeoResample();

    /** @brief False with @p error set for a malformed group pattern or parameters that cannot be satisfied. */
    static bool resample(GeoDetailBuilder& builder,
                         const GeoResampleParams& params,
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

    void updateEnabled();

    GeoGroupKnobs _group;
    KnobBoolWPtr _useMaximumSegmentLength;
    KnobDoubleWPtr _maximumSegmentLength;
    KnobBoolWPtr _useMaximumSegments;
    KnobIntWPtr _maximumSegments;
    KnobChoiceWPtr _lastSegment;
    KnobBoolWPtr _treatPolygonsAsClosed;
    KnobBoolWPtr _outputCurveU;
    KnobStringWPtr _curveUAttribute;
    KnobBoolWPtr _outputTangentU;
    KnobStringWPtr _tangentUAttribute;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoResample_h
