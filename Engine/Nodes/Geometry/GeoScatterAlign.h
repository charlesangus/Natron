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

#ifndef Engine_Nodes_Geometry_GeoScatterAlign_h
#define Engine_Nodes_Geometry_GeoScatterAlign_h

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
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOSCATTERALIGN "GeoScatterAlign"

#define kGeoScatterAlignParamMode "mode"
#define kGeoScatterAlignParamGroup "group"
#define kGeoScatterAlignParamPointGroup "pointGroup"
#define kGeoScatterAlignParamTagName "tagName"
#define kGeoScatterAlignParamGlobalSeed "globalSeed"
#define kGeoScatterAlignParamScatterAroundGroup "scatterAroundGroup"
#define kGeoScatterAlignParamScatterRadiusScale "scatterRadiusScale"
#define kGeoScatterAlignParamCoverage "coverage"
#define kGeoScatterAlignParamCoverageScaleMode "coverageScaleMode"
#define kGeoScatterAlignParamCoverageAttribute "coverageAttribute"
#define kGeoScatterAlignParamPointCountMethod "pointCountMethod"
#define kGeoScatterAlignParamTotalPoints "totalPoints"
#define kGeoScatterAlignParamMinRadius "minRadius"
#define kGeoScatterAlignParamMaxRadius "maxRadius"
#define kGeoScatterAlignParamUniformScale "uniformScale"
#define kGeoScatterAlignParamDensityScale "densityScale"
#define kGeoScatterAlignParamUseDensityAttribute "useDensityAttribute"
#define kGeoScatterAlignParamDensityAttribute "densityAttribute"
#define kGeoScatterAlignParamSpacing "spacing"
#define kGeoScatterAlignParamSpacingScaleMode "spacingScaleMode"
#define kGeoScatterAlignParamSpacingAttribute "spacingAttribute"
#define kGeoScatterAlignParamUseMinimumSpacing "useMinimumSpacing"
#define kGeoScatterAlignParamMinimumSpacing "minimumSpacing"
#define kGeoScatterAlignParamNormalDirection "normalDirection"
#define kGeoScatterAlignParamCustomNormalVector "customNormalVector"
#define kGeoScatterAlignParamForwardDirection "forwardDirection"
#define kGeoScatterAlignParamCustomForwardDirection "customForwardDirection"
#define kGeoScatterAlignParamTargetForwardVector "targetForwardVector"
#define kGeoScatterAlignParamCustomForwardVector "customForwardVector"
#define kGeoScatterAlignParamTargetForwardAttribute "targetForwardAttribute"
#define kGeoScatterAlignParamBlendNormals "blendNormals"
#define kGeoScatterAlignParamBlendNormalsWith "blendNormalsWith"
#define kGeoScatterAlignParamCustomTarget "customTarget"
#define kGeoScatterAlignParamBlendTargetAttribute "blendTargetAttribute"
#define kGeoScatterAlignParamAmount "amount"
#define kGeoScatterAlignParamScaleBlendByAttribute "scaleBlendByAttribute"
#define kGeoScatterAlignParamBlendAttribute "blendAttribute"
#define kGeoScatterAlignParamMaxRandomConeAngle "maxRandomConeAngle"
#define kGeoScatterAlignParamScaleConeByAttribute "scaleConeByAttribute"
#define kGeoScatterAlignParamConeAngleAttribute "coneAngleAttribute"
#define kGeoScatterAlignParamMinAngle "minAngle"
#define kGeoScatterAlignParamMaxAngle "maxAngle"
#define kGeoScatterAlignParamRoundRotationAroundNormal "roundRotationAroundNormal"
#define kGeoScatterAlignParamRoundToMultipleOf "roundToMultipleOf"
#define kGeoScatterAlignParamOffsetAngle "offsetAngle"
#define kGeoScatterAlignParamScaleOffsetAngleByAttribute "scaleOffsetAngleByAttribute"
#define kGeoScatterAlignParamOffsetAngleAttribute "offsetAngleAttribute"
#define kGeoScatterAlignParamRemapUsingDistributionRamp "remapUsingDistributionRamp"
#define kGeoScatterAlignParamRotationDistributionRamp "rotationDistributionRamp"
#define kGeoScatterAlignParamAddScatterNoise "addScatterNoise"
#define kGeoScatterAlignParamRoughness "roughness"
#define kGeoScatterAlignParamAmplitude "amplitude"
#define kGeoScatterAlignParamElementSize "elementSize"
#define kGeoScatterAlignParamRelaxIterations "relaxIterations"
#define kGeoScatterAlignParamRemoveOverlapping "removeOverlapping"
#define kGeoScatterAlignParamOverlapTolerance "overlapTolerance"
#define kGeoScatterAlignParamAvoidConstraintPoints "avoidConstraintPoints"
#define kGeoScatterAlignParamConstraintPointGroup "constraintPointGroup"
#define kGeoScatterAlignParamRadiusScale "radiusScale"
#define kGeoScatterAlignParamUseEmergencyLimit "useEmergencyLimit"
#define kGeoScatterAlignParamEmergencyLimit "emergencyLimit"
#define kGeoScatterAlignParamUsePrimNumAttribute "usePrimNumAttribute"
#define kGeoScatterAlignParamPrimNumAttribute "primNumAttribute"
#define kGeoScatterAlignParamUsePrimUVWAttribute "usePrimUVWAttribute"
#define kGeoScatterAlignParamPrimUVWAttribute "primUVWAttribute"
#define kGeoScatterAlignParamOutputRadiusAttribute "outputRadiusAttribute"
#define kGeoScatterAlignParamRadiusAttribute "radiusAttribute"
#define kGeoScatterAlignParamOutputOrientAttribute "outputOrientAttribute"
#define kGeoScatterAlignParamOrientAttribute "orientAttribute"
#define kGeoScatterAlignParamSurfacePointAttributes "surfacePointAttributes"
#define kGeoScatterAlignParamSurfaceVertexAttributes "surfaceVertexAttributes"
#define kGeoScatterAlignParamSurfacePrimitiveAttributes "surfacePrimitiveAttributes"
#define kGeoScatterAlignParamSurfaceDetailAttributes "surfaceDetailAttributes"
#define kGeoScatterAlignParamMatchGroups "matchGroups"

// The string point attribute every output point carries, holding Tag Name.
#define kGeoScatterAlignTagAttribute "tag"

NATRON_NAMESPACE_ENTER

enum GeoScatterAlignModeEnum {
    eGeoScatterAlignModeScatterOnSurface = 0,
    eGeoScatterAlignModeAddAttributes,
    eGeoScatterAlignModeScatterAroundPoints,
};

enum GeoScatterAlignCountEnum {
    eGeoScatterAlignCountBySize = 0,
    eGeoScatterAlignCountByDensity,
    eGeoScatterAlignCountBySpacing,
    eGeoScatterAlignCountNumberOfPoints,
};

enum GeoScatterAlignScaleModeEnum {
    eGeoScatterAlignScaleModeNone = 0,
    eGeoScatterAlignScaleModeByAttribute,
};

enum GeoScatterAlignAxisEnum {
    eGeoScatterAlignAxisX = 0,
    eGeoScatterAlignAxisY,
    eGeoScatterAlignAxisZ,
    eGeoScatterAlignAxisCustom,
};

enum GeoScatterAlignTargetEnum {
    eGeoScatterAlignTargetNone = 0,
    eGeoScatterAlignTargetX,
    eGeoScatterAlignTargetY,
    eGeoScatterAlignTargetZ,
    eGeoScatterAlignTargetCustom,
    eGeoScatterAlignTargetAttribute,
};

enum GeoScatterAlignBlendEnum {
    eGeoScatterAlignBlendX = 0,
    eGeoScatterAlignBlendY,
    eGeoScatterAlignBlendZ,
    eGeoScatterAlignBlendCustom,
    eGeoScatterAlignBlendAttribute,
};

struct GeoScatterAlignParams {
    GeoScatterAlignModeEnum mode = eGeoScatterAlignModeScatterOnSurface;
    std::string group;
    std::string pointGroup;
    // The node turns $OS into its own name before the scatter sees it.
    std::string tagName = "$OS";
    int globalSeed = 0;
    std::string scatterAroundGroup;
    double scatterRadiusScale = 2.;
    double coverage = 0.5;
    GeoScatterAlignScaleModeEnum coverageScaleMode = eGeoScatterAlignScaleModeNone;
    std::string coverageAttribute = "coverage";
    GeoScatterAlignCountEnum pointCountMethod = eGeoScatterAlignCountBySize;
    int totalPoints = 1000;
    double minRadius = 0.1;
    double maxRadius = 0.2;
    double uniformScale = 1.;
    double densityScale = 10.;
    bool useDensityAttribute = false;
    std::string densityAttribute = "density";
    double spacing = 0.1;
    GeoScatterAlignScaleModeEnum spacingScaleMode = eGeoScatterAlignScaleModeNone;
    std::string spacingAttribute = "spacing";
    bool useMinimumSpacing = true;
    double minimumSpacing = 0.01;

    GeoScatterAlignAxisEnum normalDirection = eGeoScatterAlignAxisY;
    std::array<double, 3> customNormalVector { 0., 1., 0. };
    GeoScatterAlignAxisEnum forwardDirection = eGeoScatterAlignAxisZ;
    std::array<double, 3> customForwardDirection { 0., 0., 1. };
    GeoScatterAlignTargetEnum targetForwardVector = eGeoScatterAlignTargetNone;
    std::array<double, 3> customForwardVector { 0., 0., 1. };
    std::string targetForwardAttribute = "up";
    bool blendNormals = false;
    GeoScatterAlignBlendEnum blendNormalsWith = eGeoScatterAlignBlendY;
    std::array<double, 3> customTarget { 0., 1., 0. };
    std::string blendTargetAttribute = "blendtarget";
    double amount = 0.5;
    bool scaleBlendByAttribute = false;
    std::string blendAttribute = "blend";
    double maxRandomConeAngle = 0.;
    bool scaleConeByAttribute = false;
    std::string coneAngleAttribute = "coneangle";
    double minAngle = 0.;
    double maxAngle = 360.;
    bool roundRotationAroundNormal = false;
    double roundToMultipleOf = 90.;
    double offsetAngle = 0.;
    bool scaleOffsetAngleByAttribute = false;
    std::string offsetAngleAttribute = "offsetangle";
    bool remapUsingDistributionRamp = false;
    // Maps a uniform 0 to 1 draw to the fraction of the way from Min Angle to Max Angle.
    std::function<double(double)> rotationDistributionRamp;

    bool addScatterNoise = false;
    double roughness = 0.5;
    double amplitude = 0.5;
    double elementSize = 1.;
    int relaxIterations = 10;
    bool removeOverlapping = false;
    double overlapTolerance = 0.1;
    bool avoidConstraintPoints = false;
    std::string constraintPointGroup;
    double radiusScale = 1.;
    bool useEmergencyLimit = true;
    int emergencyLimit = 1000000;

    bool usePrimNumAttribute = false;
    std::string primNumAttribute = "sourceprim";
    bool usePrimUVWAttribute = false;
    std::string primUVWAttribute = "sourceprimuv";
    bool outputRadiusAttribute = true;
    std::string radiusAttribute = "pscale";
    bool outputOrientAttribute = true;
    std::string orientAttribute = "orient";
    std::string surfacePointAttributes = "*";
    std::string surfaceVertexAttributes = "*";
    std::string surfacePrimitiveAttributes;
    std::string surfaceDetailAttributes;
    bool matchGroups = false;
};

/**
 * @brief Makes points for instancing: scattered over the polygons of @p surface (everywhere, or
 * only within the Scatter Radius of the constraint points), or taken from an existing point
 * cloud, each with a radius (pscale), an orientation quaternion (orient, x y z w, taking Normal
 * Direction onto the surface normal) and the string attribute tag. In the scatter modes the
 * candidate points come from scatterGeometry(), are relaxed apart by their radii while staying on
 * the surface, and take the surface attributes the Surface patterns name at their final place.
 * In Add Attributes to Existing Point Cloud the points are @p constraints when given, with
 * @p surface, when also given, supplying normals and attributes; otherwise the points of
 * @p surface alone. Either detail may be null. Fails, with *errorMessage set, when the mode
 * lacks the input it needs, for a malformed group, a missing attribute a parameter names, or
 * when @p aborted turns true. Sets *warning, when given, when Emergency Limit cut the count.
 **/
bool scatterAlignGeometry(const GeoDetail* surface,
                          const GeoDetail* constraints,
                          const GeoScatterAlignParams& params,
                          GeoDetail* output,
                          std::string* errorMessage,
                          std::string* warning = nullptr,
                          const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief Scatters points sized and oriented for instancing.
 **/
class GeoScatterAlign
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Scatter Surface", .kind = eDataKindGeometry, .optional = true },
        InputSpec { .label = "Constraint Points", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOSCATTERALIGN,
        .label = "GeoScatterAlign",
        .description = "Scatter points over a surface, or around the constraint points, spaced for the objects that "
                       "will be copied onto them, and give each one a radius (pscale), an orientation (orient) "
                       "along the surface normal with random tilt and spin, and a tag naming where it came from. "
                       "It can also add those attributes to an existing point cloud. The points are ready for "
                       "GeoCopyToPoints. The same seed always gives the same points.",
        .grouping = PLUGIN_GROUP_GEOMETRY_CREATE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoScatterAlign.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoScatterAlignParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoScatterAlign(node);
    }

    explicit GeoScatterAlign(NodePtr node);

    virtual ~GeoScatterAlign();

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

    GeoScatterAlignParams readParams(double time,
                                     ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _mode;
    KnobStringWPtr _pointGroup;
    KnobStringWPtr _tagName;
    KnobIntWPtr _globalSeed;
    KnobStringWPtr _scatterAroundGroup;
    KnobDoubleWPtr _scatterRadiusScale;
    KnobDoubleWPtr _coverage;
    KnobChoiceWPtr _coverageScaleMode;
    KnobStringWPtr _coverageAttribute;
    KnobChoiceWPtr _pointCountMethod;
    KnobIntWPtr _totalPoints;
    KnobDoubleWPtr _minRadius;
    KnobDoubleWPtr _maxRadius;
    KnobDoubleWPtr _uniformScale;
    KnobDoubleWPtr _densityScale;
    KnobBoolWPtr _useDensityAttribute;
    KnobStringWPtr _densityAttribute;
    KnobDoubleWPtr _spacing;
    KnobChoiceWPtr _spacingScaleMode;
    KnobStringWPtr _spacingAttribute;
    KnobBoolWPtr _useMinimumSpacing;
    KnobDoubleWPtr _minimumSpacing;
    KnobChoiceWPtr _normalDirection;
    KnobDoubleWPtr _customNormalVector;
    KnobChoiceWPtr _forwardDirection;
    KnobDoubleWPtr _customForwardDirection;
    KnobChoiceWPtr _targetForwardVector;
    KnobDoubleWPtr _customForwardVector;
    KnobStringWPtr _targetForwardAttribute;
    KnobBoolWPtr _blendNormals;
    KnobChoiceWPtr _blendNormalsWith;
    KnobDoubleWPtr _customTarget;
    KnobStringWPtr _blendTargetAttribute;
    KnobDoubleWPtr _amount;
    KnobBoolWPtr _scaleBlendByAttribute;
    KnobStringWPtr _blendAttribute;
    KnobDoubleWPtr _maxRandomConeAngle;
    KnobBoolWPtr _scaleConeByAttribute;
    KnobStringWPtr _coneAngleAttribute;
    KnobDoubleWPtr _minAngle;
    KnobDoubleWPtr _maxAngle;
    KnobBoolWPtr _roundRotationAroundNormal;
    KnobDoubleWPtr _roundToMultipleOf;
    KnobDoubleWPtr _offsetAngle;
    KnobBoolWPtr _scaleOffsetAngleByAttribute;
    KnobStringWPtr _offsetAngleAttribute;
    KnobBoolWPtr _remapUsingDistributionRamp;
    KnobParametricWPtr _rotationDistributionRamp;
    KnobBoolWPtr _addScatterNoise;
    KnobDoubleWPtr _roughness;
    KnobDoubleWPtr _amplitude;
    KnobDoubleWPtr _elementSize;
    KnobIntWPtr _relaxIterations;
    KnobBoolWPtr _removeOverlapping;
    KnobDoubleWPtr _overlapTolerance;
    KnobBoolWPtr _avoidConstraintPoints;
    KnobStringWPtr _constraintPointGroup;
    KnobDoubleWPtr _radiusScale;
    KnobBoolWPtr _useEmergencyLimit;
    KnobIntWPtr _emergencyLimit;
    KnobBoolWPtr _usePrimNumAttribute;
    KnobStringWPtr _primNumAttribute;
    KnobBoolWPtr _usePrimUVWAttribute;
    KnobStringWPtr _primUVWAttribute;
    KnobBoolWPtr _outputRadiusAttribute;
    KnobStringWPtr _radiusAttribute;
    KnobBoolWPtr _outputOrientAttribute;
    KnobStringWPtr _orientAttribute;
    KnobStringWPtr _surfacePointAttributes;
    KnobStringWPtr _surfaceVertexAttributes;
    KnobStringWPtr _surfacePrimitiveAttributes;
    KnobStringWPtr _surfaceDetailAttributes;
    KnobBoolWPtr _matchGroups;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoScatterAlign_h
