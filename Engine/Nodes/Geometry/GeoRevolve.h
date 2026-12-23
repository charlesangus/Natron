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

#ifndef Engine_Nodes_Geometry_GeoRevolve_h
#define Engine_Nodes_Geometry_GeoRevolve_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOREVOLVE "GeoRevolve"

#define kGeoRevolveParamGroup "group"
#define kGeoRevolveParamOrigin "origin"
#define kGeoRevolveParamDirection "direction"
#define kGeoRevolveParamDivisions "divisions"
#define kGeoRevolveParamStartAngle "startAngle"
#define kGeoRevolveParamEndAngle "endAngle"
#define kGeoRevolveParamRevolveType "revolveType"
#define kGeoRevolveParamEndCaps "endCaps"
#define kGeoRevolveParamComputeUVs "computeUVs"

NATRON_NAMESPACE_ENTER

enum GeoRevolveTypeEnum {
    eGeoRevolveTypeClosed = 0,
    eGeoRevolveTypeOpen,
};

/** @brief How GeoRevolve spins its profiles; the defaults are the knobs' defaults. */
struct GeoRevolveParams {
    std::string group;
    std::array<double, 3> origin = { 0., 0., 0. };
    std::array<double, 3> direction = { 0., 1., 0. };
    int divisions = 12;
    double startAngle = 0.;
    double endAngle = 360.;
    GeoRevolveTypeEnum revolveType = eGeoRevolveTypeClosed;
    bool endCaps = false;
    bool computeUVs = false;
};

/**
 * @brief Spins profile curves about an axis into surfaces of revolution.
 *
 * Every selected polygon, polyline or Bezier curve is a profile; a Bezier curve is sampled at
 * kGeoDefaultCurveLod steps per span. The profile turns from the start angle to the end angle,
 * right-handed about the axis direction, in Divisions equal steps. A closed revolution, one
 * whole number of turns, joins its last step to its first. A profile point on the axis becomes
 * one point shared by every step, so the faces there are triangles. A face's normal is the
 * direction of turning crossed with the direction along the profile. The profiles are replaced
 * by the surfaces; other primitives pass through.
 **/
class GeoRevolve
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOREVOLVE,
        .label = "GeoRevolve",
        .description = "Spin curves about an axis into surfaces of revolution.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoRevolve.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoRevolveParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoRevolve(node);
    }

    explicit GeoRevolve(NodePtr node);
    virtual ~GeoRevolve();

    /** @brief False with @p error set for a malformed group pattern or parameters that cannot be satisfied. */
    static bool revolve(GeoDetailBuilder& builder,
                        const GeoRevolveParams& params,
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
    KnobDoubleWPtr _origin;
    KnobDoubleWPtr _direction;
    KnobIntWPtr _divisions;
    KnobDoubleWPtr _startAngle;
    KnobDoubleWPtr _endAngle;
    KnobChoiceWPtr _revolveType;
    KnobBoolWPtr _endCaps;
    KnobBoolWPtr _computeUVs;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoRevolve_h
