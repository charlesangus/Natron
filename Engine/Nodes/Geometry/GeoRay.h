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

#ifndef Engine_Nodes_Geometry_GeoRay_h
#define Engine_Nodes_Geometry_GeoRay_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEORAY "GeoRay"

#define kGeoRayParamGroup "group"
#define kGeoRayParamMethod "method"
#define kGeoRayParamDirectionFrom "directionFrom"
#define kGeoRayParamDirection "direction"
#define kGeoRayParamReverseRays "reverseRays"
#define kGeoRayParamIntersectFarthestSurface "intersectFarthestSurface"
#define kGeoRayParamPointIntersectionNormal "pointIntersectionNormal"
#define kGeoRayParamTransformPoints "transformPoints"
#define kGeoRayParamScale "scale"
#define kGeoRayParamLift "lift"
#define kGeoRayParamBias "bias"
#define kGeoRayParamUseMaxDistance "useMaxDistance"
#define kGeoRayParamMaxDistance "maxDistance"
#define kGeoRayParamPutHitDistance "putHitDistance"
#define kGeoRayParamPutHitPrimitive "putHitPrimitive"
#define kGeoRayParamPutHitUVW "putHitUVW"
#define kGeoRayParamImportAttributes "importAttributes"

NATRON_NAMESPACE_ENTER

enum GeoRayMethodEnum {
    eGeoRayMethodMinimumDistance = 0,
    eGeoRayMethodProjection,
};

enum GeoRayDirectionFromEnum {
    eGeoRayDirectionFromVector = 0,
    eGeoRayDirectionFromNormal,
};

struct GeoRayParams {
    // A point group pattern (see geoSelectGroupAs()); empty selects every point.
    std::string group;
    GeoRayMethodEnum method = eGeoRayMethodProjection;
    GeoRayDirectionFromEnum directionFrom = eGeoRayDirectionFromVector;
    std::array<double, 3> direction = { 0., -1., 0. };
    bool reverseRays = false;
    bool intersectFarthestSurface = false;
    bool pointIntersectionNormal = false;
    bool transformPoints = true;
    // The fraction of the way to the hit that points move.
    double scale = 1.;
    // How far, back along the ray towards where it started, points are lifted off the hit.
    double lift = 0.;
    // How far along the ray its origin is moved before it is cast.
    double bias = 0.;
    bool useMaxDistance = false;
    double maxDistance = 1.;
    // Writes the distance from the point to its hit as "dist".
    bool putHitDistance = false;
    // Writes the hit primitive number as "hitprim" (-1 for a miss).
    bool putHitPrimitive = false;
    // Writes the parametric uv of the hit as "hitprimuv" (u, v, 0).
    bool putHitUVW = false;
    // Collision attributes, as name patterns, interpolated at each hit and written to the point.
    std::string importAttributes;
};

/**
 * @brief Casts a ray from each point @p group selects at @p collision's polygons, and moves the
 * point to the hit. Projection casts along a direction, from the vector or the point's N
 * (reversed by reverseRays) and takes the nearest surface hit, or the farthest with
 * intersectFarthestSurface. Minimum distance takes the closest surface point whatever the
 * direction. Points that miss are not moved and have no attributes imported; with the hit
 * attributes on, they get hitprim -1 and dist -1.
 *
 * pointIntersectionNormal writes N at the hit: the collision's point N interpolated when it has
 * one, else the polygon's face normal.
 *
 * Fails, with *errorMessage set, for a malformed group pattern, collision geometry without
 * polygons, a Normal direction with no point N, or an imported attribute that cannot share the
 * description of the point attribute of its name (named in the message).
 **/
bool geoRay(GeoDetailBuilder& detail,
            const GeoDetail& collision,
            const GeoRayParams& params,
            std::string* errorMessage);

/**
 * @brief Projects points onto collision geometry along rays.
 **/
class GeoRay
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Geometry", .kind = eDataKindGeometry },
        InputSpec { .label = "Collision", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEORAY,
        .label = "GeoRay",
        .description = "Move the points of the Geometry onto the surface of the Collision geometry, along rays "
                       "or to the closest surface point. Optionally records the hit distance, primitive and "
                       "parametric position, and imports collision attributes at the hit.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoRay.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoRayParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoRay(node);
    }

    explicit GeoRay(NodePtr node);

    virtual ~GeoRay();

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

    GeoRayParams readParams(double time,
                            ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _method;
    KnobChoiceWPtr _directionFrom;
    KnobDoubleWPtr _direction;
    KnobBoolWPtr _reverseRays;
    KnobBoolWPtr _intersectFarthestSurface;
    KnobBoolWPtr _pointIntersectionNormal;
    KnobBoolWPtr _transformPoints;
    KnobDoubleWPtr _scale;
    KnobDoubleWPtr _lift;
    KnobDoubleWPtr _bias;
    KnobBoolWPtr _useMaxDistance;
    KnobDoubleWPtr _maxDistance;
    KnobBoolWPtr _putHitDistance;
    KnobBoolWPtr _putHitPrimitive;
    KnobBoolWPtr _putHitUVW;
    KnobStringWPtr _importAttributes;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoRay_h
