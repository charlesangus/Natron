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

#ifndef Engine_Nodes_Geometry_GeoPolyExtrude_h
#define Engine_Nodes_Geometry_GeoPolyExtrude_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoExtrudeFronts.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOPOLYEXTRUDE "GeoPolyExtrude"

#define kGeoPolyExtrudeParamGroup "group"
#define kGeoPolyExtrudeParamDivideInto "divideInto"
#define kGeoPolyExtrudeParamUseSplitGroup "useSplitGroup"
#define kGeoPolyExtrudeParamSplitGroup "splitGroup"
#define kGeoPolyExtrudeParamExtrusionMode "extrusionMode"
#define kGeoPolyExtrudeParamDistance "distance"
#define kGeoPolyExtrudeParamInset "inset"
#define kGeoPolyExtrudeParamTwist "twist"
#define kGeoPolyExtrudeParamDivisions "divisions"
#define kGeoPolyExtrudeParamSpineShape "spineShape"

#define kGeoPolyExtrudeParamTransformExtrudedFront "transformExtrudedFront"
#define kGeoPolyExtrudeParamTransformSpace "transformSpace"
#define kGeoPolyExtrudeParamTransformOrder "transformOrder"
#define kGeoPolyExtrudeParamRotateOrder "rotateOrder"
#define kGeoPolyExtrudeParamTranslate "translate"
#define kGeoPolyExtrudeParamRotate "rotate"
#define kGeoPolyExtrudeParamScale "scale"
#define kGeoPolyExtrudeParamShear "shear"
#define kGeoPolyExtrudeParamPivotTranslate "pivotTranslate"
#define kGeoPolyExtrudeParamPivotRotation "pivotRotation"
#define kGeoPolyExtrudeParamPreTransformOrder "preTransformOrder"
#define kGeoPolyExtrudeParamPreRotateOrder "preRotateOrder"
#define kGeoPolyExtrudeParamPreTranslate "preTranslate"
#define kGeoPolyExtrudeParamPreRotate "preRotate"
#define kGeoPolyExtrudeParamPreScale "preScale"
#define kGeoPolyExtrudeParamPreShear "preShear"

#define kGeoPolyExtrudeParamOutputFront "outputFront"
#define kGeoPolyExtrudeParamUseFrontGroup "useFrontGroup"
#define kGeoPolyExtrudeParamFrontGroup "frontGroup"
#define kGeoPolyExtrudeParamOutputBack "outputBack"
#define kGeoPolyExtrudeParamUseBackGroup "useBackGroup"
#define kGeoPolyExtrudeParamBackGroup "backGroup"
#define kGeoPolyExtrudeParamOutputSide "outputSide"
#define kGeoPolyExtrudeParamUseSideGroup "useSideGroup"
#define kGeoPolyExtrudeParamSideGroup "sideGroup"
#define kGeoPolyExtrudeParamUseFrontBoundaryGroup "useFrontBoundaryGroup"
#define kGeoPolyExtrudeParamFrontBoundaryGroup "frontBoundaryGroup"
#define kGeoPolyExtrudeParamUseBackBoundaryGroup "useBackBoundaryGroup"
#define kGeoPolyExtrudeParamBackBoundaryGroup "backBoundaryGroup"
#define kGeoPolyExtrudeParamPreserveGroups "preserveGroups"
#define kGeoPolyExtrudeParamCopyEdgeGroups "copyEdgeGroups"
#define kGeoPolyExtrudeParamCopyPointGroups "copyPointGroups"
#define kGeoPolyExtrudeParamCopyPrimitiveGroups "copyPrimitiveGroups"

#define kGeoPolyExtrudeParamLimitInsetting "limitInsetting"
#define kGeoPolyExtrudeParamUseCommonLimit "useCommonLimit"
#define kGeoPolyExtrudeParamAddVertexNormals "addVertexNormals"
#define kGeoPolyExtrudeParamCuspAngle "cuspAngle"
#define kGeoPolyExtrudeParamCuspFrontBoundary "cuspAllFrontBoundaryEdges"
#define kGeoPolyExtrudeParamCuspBackBoundary "cuspAllBackBoundaryEdges"
#define kGeoPolyExtrudeParamGenerateSideUVs "generateUnwrappedTextureCoordinatesForSides"
#define kGeoPolyExtrudeParamUVStyle "style"
#define kGeoPolyExtrudeParamUVScaling "scaling"

#define kGeoPolyExtrudeParamFrontMagnitude "frontMagnitude"
#define kGeoPolyExtrudeParamBackMagnitude "backMagnitude"
#define kGeoPolyExtrudeParamFrontStiffness "frontStiffness"
#define kGeoPolyExtrudeParamBackStiffness "backStiffness"
#define kGeoPolyExtrudeParamSpacing "spacing"
#define kGeoPolyExtrudeParamReverseDirection "reverseDirection"
#define kGeoPolyExtrudeParamAxialRotation "axialRotation"
#define kGeoPolyExtrudeParamFrontBlend "frontBlend"
#define kGeoPolyExtrudeParamBackBlend "backBlend"

#define kGeoPolyExtrudeParamThicknessScale "thicknessScale"
#define kGeoPolyExtrudeParamUseThicknessAttribute "useThicknessAttribute"
#define kGeoPolyExtrudeParamThicknessAttribute "thicknessAttribute"
#define kGeoPolyExtrudeParamUseThicknessRamp "thicknessRamp"
#define kGeoPolyExtrudeParamThicknessRampCurve "thicknessRampCurve"
#define kGeoPolyExtrudeParamRangeHalfWidth "rangeHalfWidth"
#define kGeoPolyExtrudeParamUseTwistAttribute "useTwistAttribute"
#define kGeoPolyExtrudeParamTwistAttribute "twistAttribute"
#define kGeoPolyExtrudeParamUseLocalTwistRamp "localTwistRamp"
#define kGeoPolyExtrudeParamLocalTwistRampCurve "localTwistRampCurve"

#define kGeoPolyExtrudeParamUseDistanceScale "useDistanceScale"
#define kGeoPolyExtrudeParamDistanceScale "distanceScale"
#define kGeoPolyExtrudeParamUseInsetScale "useInsetScale"
#define kGeoPolyExtrudeParamInsetScale "insetScale"
#define kGeoPolyExtrudeParamUseTwistScale "useTwistScale"
#define kGeoPolyExtrudeParamTwistScale "twistScale"
#define kGeoPolyExtrudeParamUseDivisionsScale "useDivisionsScale"
#define kGeoPolyExtrudeParamDivisionsScale "divisionsScale"
#define kGeoPolyExtrudeParamUseXDirection "useXDirection"
#define kGeoPolyExtrudeParamXDirection "xDirection"
#define kGeoPolyExtrudeParamUseZDirection "useZDirection"
#define kGeoPolyExtrudeParamZDirection "zDirection"
#define kGeoPolyExtrudeParamUseCenter "useCenter"
#define kGeoPolyExtrudeParamCenter "center"

NATRON_NAMESPACE_ENTER

enum GeoPolyExtrudeModeEnum {
    eGeoPolyExtrudeModePrimitiveNormal = 0,
    eGeoPolyExtrudeModePointNormal,
};

enum GeoPolyExtrudeSpineShapeEnum {
    eGeoPolyExtrudeSpineStraight = 0,
    eGeoPolyExtrudeSpineCurved,
    eGeoPolyExtrudeSpineFromSecondInput,
};

enum GeoPolyExtrudeTransformSpaceEnum {
    eGeoPolyExtrudeTransformSpaceLocal = 0,
    eGeoPolyExtrudeTransformSpaceGlobal,
};

enum GeoPolyExtrudeUVStyleEnum {
    eGeoPolyExtrudeUVStyleRectangular = 0,
    eGeoPolyExtrudeUVStyleUnitSquare,
    eGeoPolyExtrudeUVStyleProportional,
};

enum GeoPolyExtrudeUVScalingEnum {
    eGeoPolyExtrudeUVScalingMatch3D = 0,
    eGeoPolyExtrudeUVScalingFitUnitSquare,
    eGeoPolyExtrudeUVScalingMatchIncident,
};

enum GeoPolyExtrudeSpacingEnum {
    eGeoPolyExtrudeSpacingUniform = 0,
    eGeoPolyExtrudeSpacingCurvatureSensitive,
};

/** @brief What GeoPolyExtrude does; the defaults are the knobs' defaults. */
struct GeoPolyExtrudeParams {
    std::string group;
    GeoExtrudeDivideEnum divideInto = eGeoExtrudeDivideConnectedComponents;
    bool useSplitGroup = false;
    std::string splitGroup;
    GeoPolyExtrudeModeEnum extrusionMode = eGeoPolyExtrudeModePrimitiveNormal;
    double distance = 0.;
    double inset = 0.;
    double twist = 0.;
    int divisions = 1;
    GeoPolyExtrudeSpineShapeEnum spineShape = eGeoPolyExtrudeSpineStraight;

    bool transformExtrudedFront = false;
    GeoPolyExtrudeTransformSpaceEnum transformSpace = eGeoPolyExtrudeTransformSpaceLocal;
    GeoTransformOrderEnum transformOrder = eGeoTransformOrderSRT;
    GeoRotateOrderEnum rotateOrder = eGeoRotateOrderXYZ;
    std::array<double, 3> translate = { 0., 0., 0. };
    std::array<double, 3> rotate = { 0., 0., 0. };
    std::array<double, 3> scale = { 1., 1., 1. };
    std::array<double, 3> shear = { 0., 0., 0. };
    std::array<double, 3> pivotTranslate = { 0., 0., 0. };
    std::array<double, 3> pivotRotation = { 0., 0., 0. };
    GeoTransformOrderEnum preTransformOrder = eGeoTransformOrderSRT;
    GeoRotateOrderEnum preRotateOrder = eGeoRotateOrderXYZ;
    std::array<double, 3> preTranslate = { 0., 0., 0. };
    std::array<double, 3> preRotate = { 0., 0., 0. };
    std::array<double, 3> preScale = { 1., 1., 1. };
    std::array<double, 3> preShear = { 0., 0., 0. };

    bool outputFront = true;
    bool useFrontGroup = false;
    std::string frontGroup = "extrudeFront";
    bool outputBack = false;
    bool useBackGroup = false;
    std::string backGroup = "extrudeBack";
    bool outputSide = true;
    bool useSideGroup = false;
    std::string sideGroup = "extrudeSide";
    bool useFrontBoundaryGroup = false;
    std::string frontBoundaryGroup = "extrudeFrontSeam";
    bool useBackBoundaryGroup = false;
    std::string backBoundaryGroup = "extrudeBackSeam";
    bool preserveGroups = true;
    bool copyEdgeGroups = false;
    bool copyPointGroups = false;
    bool copyPrimitiveGroups = false;

    bool limitInsetting = true;
    bool useCommonLimit = true;
    bool addVertexNormals = false;
    double cuspAngle = 60.;
    bool cuspAllFrontBoundaryEdges = true;
    bool cuspAllBackBoundaryEdges = true;
    bool generateSideUVs = true;
    GeoPolyExtrudeUVStyleEnum uvStyle = eGeoPolyExtrudeUVStyleRectangular;
    GeoPolyExtrudeUVScalingEnum uvScaling = eGeoPolyExtrudeUVScalingMatch3D;

    double frontMagnitude = 1.;
    double backMagnitude = 1.;
    double frontStiffness = 0.;
    double backStiffness = 0.;
    GeoPolyExtrudeSpacingEnum spacing = eGeoPolyExtrudeSpacingUniform;
    bool reverseDirection = false;
    double axialRotation = 0.;
    double frontBlend = 0.1;
    double backBlend = 0.1;

    double thicknessScale = 1.;
    bool useThicknessAttribute = true;
    std::string thicknessAttribute = "thickness";
    bool useThicknessRamp = true;
    // The ramp's value v at a fraction of the way from the back to the front; it scales by 2v.
    // Empty reads as the flat 0.5 the knob starts at.
    std::function<double(double)> thicknessRamp;
    double rangeHalfWidth = 180.;
    bool useTwistAttribute = true;
    std::string twistAttribute = "twist";
    bool useLocalTwistRamp = true;
    // The ramp's value v turns by (2v - 1) Range Half-Widths; empty reads as 0.5, no turn.
    std::function<double(double)> localTwistRamp;

    bool useDistanceScale = false;
    std::string distanceScale = "zscale";
    bool useInsetScale = false;
    std::string insetScale = "insetscale";
    bool useTwistScale = false;
    std::string twistScale = "twistscale";
    bool useDivisionsScale = false;
    std::string divisionsScale = "divsscale";
    bool useXDirection = false;
    std::string xDirection = "localx";
    bool useZDirection = false;
    std::string zDirection = "localz";
    bool useCenter = false;
    std::string center = "localctr";
};

/**
 * @brief Extrudes polygons or edges of the Source geometry along their normals.
 *
 * The selected polygons gather into fronts (see geoExtrudeFronts()). Each front gets new points
 * and its faces move onto them: along the front's normal by Distance, inward by Inset across
 * the front's boundary, and turned by Twist about the normal through the front's centre. Side
 * quads join every boundary edge of a front to its moved copy, Divisions rows of them; the
 * original faces, reversed, can stay behind as the back. Points of the front that nothing uses
 * afterwards are deleted.
 *
 * When Group resolves to edges, the edges gather into fronts instead (see geoExtrudeEdgeFronts()),
 * each point moving along the directions of its edges, and only side quads are made. Point
 * Normal mode moves every point along its own N instead, and Transform Extruded Front adds a
 * transform of the moved front on top of Distance and Twist.
 *
 * A curved spine carries the rows along a Hermite curve from the front's place and normal to
 * where Distance and the transform put it; a spine from the second input carries them along that
 * curve, moved to start at each front's centre (see GeoExtrudeSpine). Thickness and twist ramps
 * scale and turn each row about the spine, and local attributes scale a front's distance, inset,
 * twist and divisions or replace its frame.
 **/
class GeoPolyExtrude
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
        InputSpec { .label = "Spine", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOPOLYEXTRUDE,
        .label = "GeoPolyExtrude",
        .description = "Extrude polygons or edges along their normals, insetting, twisting and transforming the moved "
                       "fronts and joining them to the rest of the geometry with side faces.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoPolyExtrude.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoPolyExtrudeParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives | eGeoGroupClassEdges,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoPolyExtrude(node);
    }

    explicit GeoPolyExtrude(NodePtr node);
    virtual ~GeoPolyExtrude();

    /**
     * @brief Extrudes the polygons or edges of @p builder's detail. @p spine is the second input's
     * detail or null. False with @p error set for a malformed pattern, a Group mixing polygons
     * and edges, or an invalid output group name. A name nothing has selects nothing.
     **/
    static bool extrude(GeoDetailBuilder& builder,
                        const GeoDetail* spine,
                        const GeoPolyExtrudeParams& params,
                        std::string* error,
                        std::vector<std::string>* warnings);

    /** @brief Primitives or edges, guessed from the group with no menu; a guess falls back to primitives. */
    static const GeoGroupSelectionRules& groupRules();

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
    GeoPolyExtrudeParams readParams(double time, ViewSpec view) const;

    GeoGroupKnobs _group;
    KnobChoiceWPtr _divideInto;
    KnobBoolWPtr _useSplitGroup;
    KnobStringWPtr _splitGroup;
    KnobChoiceWPtr _extrusionMode;
    KnobDoubleWPtr _distance;
    KnobDoubleWPtr _inset;
    KnobDoubleWPtr _twist;
    KnobIntWPtr _divisions;
    KnobChoiceWPtr _spineShape;
    KnobGroupWPtr _spineCurveGroup;
    KnobGroupWPtr _spineInputGroup;

    KnobBoolWPtr _transformExtrudedFront;
    KnobChoiceWPtr _transformSpace;
    KnobChoiceWPtr _transformOrder;
    KnobChoiceWPtr _rotateOrder;
    KnobDoubleWPtr _translate;
    KnobDoubleWPtr _rotate;
    KnobDoubleWPtr _scale;
    KnobDoubleWPtr _shear;
    KnobDoubleWPtr _pivotTranslate;
    KnobDoubleWPtr _pivotRotation;
    KnobChoiceWPtr _preTransformOrder;
    KnobChoiceWPtr _preRotateOrder;
    KnobDoubleWPtr _preTranslate;
    KnobDoubleWPtr _preRotate;
    KnobDoubleWPtr _preScale;
    KnobDoubleWPtr _preShear;

    KnobBoolWPtr _outputFront;
    KnobBoolWPtr _useFrontGroup;
    KnobStringWPtr _frontGroup;
    KnobBoolWPtr _outputBack;
    KnobBoolWPtr _useBackGroup;
    KnobStringWPtr _backGroup;
    KnobBoolWPtr _outputSide;
    KnobBoolWPtr _useSideGroup;
    KnobStringWPtr _sideGroup;
    KnobBoolWPtr _useFrontBoundaryGroup;
    KnobStringWPtr _frontBoundaryGroup;
    KnobBoolWPtr _useBackBoundaryGroup;
    KnobStringWPtr _backBoundaryGroup;
    KnobBoolWPtr _preserveGroups;
    KnobBoolWPtr _copyEdgeGroups;
    KnobBoolWPtr _copyPointGroups;
    KnobBoolWPtr _copyPrimitiveGroups;

    KnobBoolWPtr _limitInsetting;
    KnobBoolWPtr _useCommonLimit;
    KnobBoolWPtr _addVertexNormals;
    KnobDoubleWPtr _cuspAngle;
    KnobBoolWPtr _cuspFrontBoundary;
    KnobBoolWPtr _cuspBackBoundary;
    KnobBoolWPtr _generateSideUVs;
    KnobChoiceWPtr _uvStyle;
    KnobChoiceWPtr _uvScaling;

    KnobDoubleWPtr _frontMagnitude;
    KnobDoubleWPtr _backMagnitude;
    KnobDoubleWPtr _frontStiffness;
    KnobDoubleWPtr _backStiffness;
    KnobChoiceWPtr _spacing;
    KnobBoolWPtr _reverseDirection;
    KnobDoubleWPtr _axialRotation;
    KnobDoubleWPtr _frontBlend;
    KnobDoubleWPtr _backBlend;

    KnobDoubleWPtr _thicknessScale;
    KnobBoolWPtr _useThicknessAttribute;
    KnobStringWPtr _thicknessAttribute;
    KnobBoolWPtr _useThicknessRamp;
    KnobParametricWPtr _thicknessRamp;
    KnobDoubleWPtr _rangeHalfWidth;
    KnobBoolWPtr _useTwistAttribute;
    KnobStringWPtr _twistAttribute;
    KnobBoolWPtr _useLocalTwistRamp;
    KnobParametricWPtr _localTwistRamp;

    KnobBoolWPtr _useDistanceScale;
    KnobStringWPtr _distanceScale;
    KnobBoolWPtr _useInsetScale;
    KnobStringWPtr _insetScale;
    KnobBoolWPtr _useTwistScale;
    KnobStringWPtr _twistScale;
    KnobBoolWPtr _useDivisionsScale;
    KnobStringWPtr _divisionsScale;
    KnobBoolWPtr _useXDirection;
    KnobStringWPtr _xDirection;
    KnobBoolWPtr _useZDirection;
    KnobStringWPtr _zDirection;
    KnobBoolWPtr _useCenter;
    KnobStringWPtr _center;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoPolyExtrude_h
