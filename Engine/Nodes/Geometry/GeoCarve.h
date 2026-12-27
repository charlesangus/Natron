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

#ifndef Engine_Nodes_Geometry_GeoCarve_h
#define Engine_Nodes_Geometry_GeoCarve_h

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

#define PLUGINID_NATRON_GEOCARVE "GeoCarve"

#define kGeoCarveParamGroup "group"
#define kGeoCarveParamUseFirstU "useFirstU"
#define kGeoCarveParamFirstU "firstU"
#define kGeoCarveParamUseSecondU "useSecondU"
#define kGeoCarveParamSecondU "secondU"
#define kGeoCarveParamDomain "domain"
#define kGeoCarveParamOperation "operation"
#define kGeoCarveParamBreakPoints "breakPoints"
#define kGeoCarveParamTreatPolygonsAsClosed "treatPolygonsAsClosed"

NATRON_NAMESPACE_ENTER

enum GeoCarveDomainEnum {
    eGeoCarveDomainNormalized = 0,
    eGeoCarveDomainParametric,
};

enum GeoCarveOperationEnum {
    eGeoCarveOperationExtract = 0,
    eGeoCarveOperationCut,
};

/** @brief Where GeoCarve cuts; the defaults are the knobs' defaults. */
struct GeoCarveParams {
    std::string group;
    bool useFirstU = true;
    double firstU = 0.;
    bool useSecondU = true;
    double secondU = 1.;
    GeoCarveDomainEnum domain = eGeoCarveDomainNormalized;
    GeoCarveOperationEnum operation = eGeoCarveOperationExtract;
    // U values, separated by spaces or commas, at which the result is split into separate curves.
    std::string breakPoints;
    bool treatPolygonsAsClosed = true;
};

/**
 * @brief Keeps or removes the part of each curve between two U values, and splits curves at
 * break points.
 *
 * U is a fraction of the curve's arc length (normalized), or the curve's own parameter
 * (parametric): the number of segments from the start along a polygon or polyline, the number
 * of spans along a Bezier curve. A disabled bound is the curve's start (first) or end (second).
 * On a closed curve (and on a polyline that ends where it starts) a first U past the second U
 * keeps the part through the start; on an open curve the two values are put in order.
 *
 * Curves the carve changes come out as polylines, appended after the other primitives; a Bezier
 * curve is cut at the exact U and its kept part is sampled at kGeoDefaultCurveLod steps per
 * span, with the cut points on the curve. A curve whose kept part is all of it and that no
 * break point splits passes through untouched. Break points split what Extract or Cut keeps;
 * a loop with a break point and nothing cut opens at the first one.
 **/
class GeoCarve
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOCARVE,
        .label = "GeoCarve",
        .description = "Keep or remove the part of each curve between two U values, and split curves at break points.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoCarve.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoCarveParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoCarve(node);
    }

    explicit GeoCarve(NodePtr node);
    virtual ~GeoCarve();

    /** @brief False with @p error set for a malformed group pattern or break point. */
    static bool carve(GeoDetailBuilder& builder,
                      const GeoCarveParams& params,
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
    KnobBoolWPtr _useFirstU;
    KnobDoubleWPtr _firstU;
    KnobBoolWPtr _useSecondU;
    KnobDoubleWPtr _secondU;
    KnobChoiceWPtr _domain;
    KnobChoiceWPtr _operation;
    KnobStringWPtr _breakPoints;
    KnobBoolWPtr _treatPolygonsAsClosed;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoCarve_h
