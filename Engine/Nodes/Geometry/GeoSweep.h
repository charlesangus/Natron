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

#ifndef Engine_Nodes_Geometry_GeoSweep_h
#define Engine_Nodes_Geometry_GeoSweep_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <functional>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOSWEEP "GeoSweep"

#define kGeoSweepParamGroup "group"
#define kGeoSweepParamSurfaceShape "surfaceShape"
#define kGeoSweepParamColumns "columns"
#define kGeoSweepParamRadius "radius"
#define kGeoSweepParamWidth "width"
#define kGeoSweepParamCrossSectionOrder "crossSectionOrder"
#define kGeoSweepParamApplyScaleAlongCurve "applyScaleAlongCurve"
#define kGeoSweepParamScaleRamp "scaleRamp"
#define kGeoSweepParamApplyRollOrTwist "applyRollOrTwist"
#define kGeoSweepParamRoll "roll"
#define kGeoSweepParamFullTwists "fullTwists"
#define kGeoSweepParamPartialTwist "partialTwist"
#define kGeoSweepParamTwistRamp "twistRamp"
#define kGeoSweepParamUpVectorType "upVectorType"
#define kGeoSweepParamUpVectorAttribute "upVectorAttribute"
#define kGeoSweepParamUpVector "upVector"
#define kGeoSweepParamSurfaceType "surfaceType"
#define kGeoSweepParamEndCaps "endCaps"
#define kGeoSweepParamComputeUVs "computeUVs"
#define kGeoSweepParamScaleUVsToLength "scaleUVsToLength"

NATRON_NAMESPACE_ENTER

enum GeoSweepSurfaceShapeEnum {
    eGeoSweepSurfaceShapeSecondInput = 0,
    eGeoSweepSurfaceShapeRoundTube,
    eGeoSweepSurfaceShapeSquareTube,
    eGeoSweepSurfaceShapeRibbon,
};

enum GeoSweepCrossSectionOrderEnum {
    eGeoSweepCrossSectionOrderAll = 0,
    eGeoSweepCrossSectionOrderCycle,
};

enum GeoSweepUpVectorTypeEnum {
    eGeoSweepUpVectorRotationMinimizing = 0,
    eGeoSweepUpVectorAttribute,
    eGeoSweepUpVectorFixed,
};

enum GeoSweepSurfaceTypeEnum {
    eGeoSweepSurfaceTypeRows = 0,
    eGeoSweepSurfaceTypeColumns,
    eGeoSweepSurfaceTypeQuads,
    eGeoSweepSurfaceTypeTriangles,
};

enum GeoSweepEndCapsEnum {
    eGeoSweepEndCapsNone = 0,
    eGeoSweepEndCapsUnified,
    eGeoSweepEndCapsGrid,
};

/** @brief How GeoSweep builds its surfaces; the defaults are the knobs' defaults. */
struct GeoSweepParams {
    std::string group;
    GeoSweepSurfaceShapeEnum surfaceShape = eGeoSweepSurfaceShapeSecondInput;
    int columns = 8;
    double radius = 0.1;
    double width = 0.2;
    GeoSweepCrossSectionOrderEnum crossSectionOrder = eGeoSweepCrossSectionOrderAll;
    bool applyScaleAlongCurve = false;
    // Scale at curveu in [0, 1]; empty is 1 everywhere.
    std::function<double(double)> scaleRamp;
    bool applyRollOrTwist = false;
    double roll = 0.;
    int fullTwists = 0;
    double partialTwist = 0.;
    // Fraction of the twist reached at curveu in [0, 1]; empty is curveu itself.
    std::function<double(double)> twistRamp;
    GeoSweepUpVectorTypeEnum upVectorType = eGeoSweepUpVectorRotationMinimizing;
    std::string upVectorAttribute = "up";
    std::array<double, 3> upVector = { 0., 1., 0. };
    GeoSweepSurfaceTypeEnum surfaceType = eGeoSweepSurfaceTypeQuads;
    GeoSweepEndCapsEnum endCaps = eGeoSweepEndCapsNone;
    bool computeUVs = false;
    bool scaleUVsToLength = false;
};

/**
 * @brief Sweeps cross sections along backbone curves into surfaces.
 *
 * Every selected polygon, polyline or Bezier curve of the first input is a backbone; polygons
 * are closed backbones, and a Bezier curve is sampled at kGeoDefaultCurveLod steps per span.
 * A copy of the cross section is placed at each backbone point in a frame whose Z axis is the
 * curve's tangent, Y its up vector and X their cross product, so a cross section drawn in the
 * XY plane stands across the curve. Closed cross sections drawn clockwise are reversed so the
 * surface faces outward. The backbones are replaced by the surfaces; other primitives pass
 * through.
 **/
class GeoSweep
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Backbone", .kind = eDataKindGeometry, .optional = false },
        InputSpec { .label = "CrossSection", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOSWEEP,
        .label = "GeoSweep",
        .description = "Sweep cross sections along curves into tubes, ribbons and other surfaces.",
        .grouping = PLUGIN_GROUP_GEOMETRY_COMBINE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoSweep.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoSweepParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoSweep(node);
    }

    explicit GeoSweep(NodePtr node);
    virtual ~GeoSweep();

    /**
     * @brief Sweeps @p builder's backbones. @p crossSections is the second input's detail, or
     * null when it is not connected; with the second input shape and no curve there, the cross
     * section is one point at the origin, which traces the backbone. False with @p error set
     * for a malformed group pattern or parameters that cannot be satisfied.
     **/
    static bool sweep(GeoDetailBuilder& builder,
                      const GeoDetail* crossSections,
                      const GeoSweepParams& params,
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
    KnobChoiceWPtr _surfaceShape;
    KnobIntWPtr _columns;
    KnobDoubleWPtr _radius;
    KnobDoubleWPtr _width;
    KnobChoiceWPtr _crossSectionOrder;
    KnobBoolWPtr _applyScaleAlongCurve;
    KnobParametricWPtr _scaleRamp;
    KnobBoolWPtr _applyRollOrTwist;
    KnobDoubleWPtr _roll;
    KnobIntWPtr _fullTwists;
    KnobDoubleWPtr _partialTwist;
    KnobParametricWPtr _twistRamp;
    KnobChoiceWPtr _upVectorType;
    KnobStringWPtr _upVectorAttribute;
    KnobDoubleWPtr _upVector;
    KnobChoiceWPtr _surfaceType;
    KnobChoiceWPtr _endCaps;
    KnobBoolWPtr _computeUVs;
    KnobBoolWPtr _scaleUVsToLength;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoSweep_h
