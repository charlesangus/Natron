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

#ifndef Engine_Nodes_Geometry_GeoFuse_h
#define Engine_Nodes_Geometry_GeoFuse_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoAttribReduce.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeKnobRepeat.h"

#define PLUGINID_NATRON_GEOFUSE "GeoFuse"

#define kGeoFuseParamGroup "group"
#define kGeoFuseParamUseTargetGroup "useTargetGroup"
#define kGeoFuseParamTargetGroup "targetGroup"
#define kGeoFuseParamModifyTarget "modifyTarget"
#define kGeoFuseParamPositionAttribute "positionAttribute"
#define kGeoFuseParamSnapTo "snapTo"
#define kGeoFuseParamUsing "using"
#define kGeoFuseParamSnapDistance "snapDistance"
#define kGeoFuseParamOutputPositions "outputPositions"
#define kGeoFuseParamWeightAttribute "weightAttribute"
#define kGeoFuseParamUseRadiusAttribute "useRadiusAttribute"
#define kGeoFuseParamRadiusAttribute "radiusAttribute"
#define kGeoFuseParamUseMatchAttribute "useMatchAttribute"
#define kGeoFuseParamMatchAttribute "matchAttribute"
#define kGeoFuseParamMatchCondition "matchCondition"
#define kGeoFuseParamMatchTolerance "matchTolerance"
#define kGeoFuseParamGridType "gridType"
#define kGeoFuseParamGridSpacing "gridSpacing"
#define kGeoFuseParamGridLines "gridLines"
#define kGeoFuseParamGridPower2 "gridPowerTwo"
#define kGeoFuseParamGridOffset "gridOffset"
#define kGeoFuseParamGridRounding "gridRounding"
#define kGeoFuseParamGridTolerance "gridTolerance"
#define kGeoFuseParamTargetPointsAttribute "targetPointsAttribute"
#define kGeoFuseParamTargetClass "targetClass"
#define kGeoFuseParamFuseSnappedPoints "fuseSnappedPoints"
#define kGeoFuseParamKeepFusedPoints "keepFusedPoints"
#define kGeoFuseParamRemoveDegenerate "removeRepeatedVerticesAndDegeneratePrimitives"
#define kGeoFuseParamRemoveDegenerateUnusedPoints "removeUnusedPointsFromDegeneratePrimitives"
#define kGeoFuseParamRemoveAllUnusedPoints "removeAllUnusedPoints"
#define kGeoFuseParamRecomputeNormals "recomputeAffectedNormals"
#define kGeoFuseParamUseSnappedPointsGroup "useSnappedPointsGroup"
#define kGeoFuseParamSnappedPointsGroup "snappedPointsGroup"
#define kGeoFuseParamUseSnappedDestinationAttribute "useSnappedDestinationAttribute"
#define kGeoFuseParamSnappedDestinationAttribute "snappedDestinationAttribute"

#define kGeoFuseParamAttributesToSnap "attributesToSnap"
#define kGeoFuseParamAttributeSnapGroup "attributeSnap"
#define kGeoFuseParamAttributeSnapOutputValues "outputValues"
#define kGeoFuseParamAttributeSnapPointAttributes "pointAttributes"
#define kGeoFuseParamAttributeSnapWeightAttribute "weightAttribute"

#define kGeoFuseParamGroupsToSnap "groupsToSnap"
#define kGeoFuseParamGroupSnapGroup "groupSnap"
#define kGeoFuseParamGroupSnapPropagation "groupPropagation"
#define kGeoFuseParamGroupSnapPointGroupNames "pointGroupNames"

NATRON_NAMESPACE_ENTER

enum GeoFuseSnapToEnum {
    eGeoFuseSnapToNearPoints = 0,
    eGeoFuseSnapToGrid,
    eGeoFuseSnapToSpecifiedPoints,
};

enum GeoFuseUsingEnum {
    eGeoFuseUsingLeastTargetPointNumber = 0,
    eGeoFuseUsingClosestTargetPoint,
};

enum GeoFuseMatchConditionEnum {
    eGeoFuseMatchEqual = 0,
    eGeoFuseMatchUnequal,
};

enum GeoFuseGridTypeEnum {
    eGeoFuseGridSpacing = 0,
    eGeoFuseGridLines,
    eGeoFuseGridPowerOf2Lines,
};

enum GeoFuseGridRoundingEnum {
    eGeoFuseGridRoundNearest = 0,
    eGeoFuseGridRoundDown,
    eGeoFuseGridRoundUp,
};

enum GeoFuseGroupPropagationEnum {
    eGeoFuseGroupUnion = 0,
    eGeoFuseGroupLeastPointNumber,
    eGeoFuseGroupGreatestPointNumber,
    eGeoFuseGroupIntersect,
    eGeoFuseGroupMostCommon,
};

/** @brief One Attributes to Snap entry. */
struct GeoFuseAttributeSnap {
    // An Output Values choice index, see GeoFuse::outputMethod().
    int outputValues = 0;
    std::string pointAttributes;
    std::string weightAttribute = "weight";
};

/** @brief One Groups to Snap entry. */
struct GeoFuseGroupSnap {
    GeoFuseGroupPropagationEnum propagation = eGeoFuseGroupUnion;
    std::string pointGroupNames;
};

/** @brief Output Positions offers the first 14 choices; Attributes to Snap offers all 16. */
inline constexpr int kGeoFuseOutputPositionCount = 14;
inline constexpr int kGeoFuseOutputValueCount = 16;

/** @brief What GeoFuse does; the defaults are the knobs' defaults. */
struct GeoFuseParams {
    std::string group;
    bool useTargetGroup = false;
    std::string targetGroup;
    bool modifyTarget = false;
    std::string positionAttribute = "P";
    GeoFuseSnapToEnum snapTo = eGeoFuseSnapToNearPoints;

    GeoFuseUsingEnum snapUsing = eGeoFuseUsingLeastTargetPointNumber;
    double snapDistance = 0.001;
    // An Output Positions choice index, see GeoFuse::outputMethod().
    int outputPositions = 0;
    std::string weightAttribute = "weight";
    bool useRadiusAttribute = false;
    std::string radiusAttribute = "pscale";
    bool useMatchAttribute = false;
    std::string matchAttribute = "name";
    GeoFuseMatchConditionEnum matchCondition = eGeoFuseMatchEqual;
    double matchTolerance = 0.;

    GeoFuseGridTypeEnum gridType = eGeoFuseGridSpacing;
    std::array<double, 3> gridSpacing = { 0.1, 0.1, 0.1 };
    std::array<int, 3> gridLines = { 10, 10, 10 };
    std::array<int, 3> gridPower2 = { 3, 3, 3 };
    std::array<double, 3> gridOffset = { 0., 0., 0. };
    GeoFuseGridRoundingEnum gridRounding = eGeoFuseGridRoundNearest;
    double gridTolerance = 10.;

    std::string targetPointsAttribute = "snap_to";
    GeoAttribClassEnum targetClass = eGeoAttribClassPoint;

    bool fuseSnappedPoints = true;
    bool keepFusedPoints = false;
    bool removeDegenerate = true;
    bool removeDegenerateUnusedPoints = true;
    bool removeAllUnusedPoints = false;
    bool recomputeNormals = true;
    bool useSnappedPointsGroup = false;
    std::string snappedPointsGroup = "snapped_points";
    bool useSnappedDestinationAttribute = false;
    std::string snappedDestinationAttribute = "snapped_to";

    std::vector<GeoFuseAttributeSnap> attributesToSnap;
    std::vector<GeoFuseGroupSnap> groupsToSnap;
};

/**
 * @brief Snaps points of the Source geometry onto nearby points and fuses the points that meet.
 *
 * Near Points without a target geometry clusters the Group's points with the target points
 * within the snap distance: with Least Target Point Number each snap point joins the
 * lowest-numbered target point within reach, with Closest Target Point the nearest one, and the
 * joins chain into clusters. A cluster's position is the Output Positions reduction of its
 * members' positions in point-number order, and every member that moves takes it; target points
 * outside the Group move only with Modify Target. Fusing rewires every vertex of a cluster to its
 * lowest-numbered target point.
 *
 * Grid snaps each point of the Group to a grid position and gathers the points sharing one;
 * Specified Points gathers each point with the point its Target Points Attribute names, following
 * chains of such points to their end. Both ignore a target geometry. Attributes to Snap and
 * Groups to Snap combine the attribute values and group memberships of each gathered set.
 *
 * With a target geometry each snap point snaps to one target point and takes its position;
 * points snapping to the same target point fuse into the lowest-numbered of them.
 *
 * Every result is independent of the thread count.
 **/
class GeoFuse
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
        InputSpec { .label = "Target", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOFUSE,
        .label = "GeoFuse",
        .description = "Snap points onto nearby points, optionally of a target geometry, and fuse the points that meet into one, "
                       "removing the repeated vertices and degenerate primitives this leaves.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoFuse.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoFuseParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoFuse(node);
    }

    explicit GeoFuse(NodePtr node);
    virtual ~GeoFuse();

    /** @brief The reduction an Output Positions or Output Values choice index stands for. */
    static GeoReduceMethodEnum outputMethod(int choice);

    /** @brief The label of an Output Positions or Output Values choice index. */
    static const char* outputMethodLabel(int choice);

    /**
     * @brief Snaps and fuses the points of @p builder's detail, onto the points of @p target when
     * it is not null. False with @p error set for a malformed group pattern, a missing or
     * unsuitable attribute, or an invalid name; warnings go to @p warnings.
     **/
    static bool fusePoints(GeoDetailBuilder& builder,
                           const GeoDetail* target,
                           const GeoFuseParams& params,
                           std::string* error,
                           std::vector<std::string>* warnings);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onInputChanged(int inputNo) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    static RepeatedBlockSpec attributeSnapSpec();
    static RepeatedBlockSpec groupSnapSpec();

    void updateVisibility();
    GeoFuseParams readParams(double time, ViewSpec view) const;

    GeoGroupKnobs _group;
    KnobBoolWPtr _useTargetGroup;
    GeoGroupKnobs _targetGroup;
    KnobBoolWPtr _modifyTarget;
    KnobStringWPtr _positionAttribute;
    KnobChoiceWPtr _snapTo;
    KnobChoiceWPtr _using;
    KnobDoubleWPtr _snapDistance;
    KnobChoiceWPtr _outputPositions;
    KnobStringWPtr _weightAttribute;
    KnobBoolWPtr _useRadius;
    KnobStringWPtr _radius;
    KnobBoolWPtr _useMatch;
    KnobStringWPtr _match;
    KnobChoiceWPtr _matchCondition;
    KnobDoubleWPtr _matchTolerance;
    KnobChoiceWPtr _gridType;
    KnobDoubleWPtr _gridSpacing;
    KnobIntWPtr _gridLines;
    KnobIntWPtr _gridPower2;
    KnobDoubleWPtr _gridOffset;
    KnobChoiceWPtr _gridRounding;
    KnobDoubleWPtr _gridTolerance;
    KnobStringWPtr _targetPointsAttribute;
    KnobChoiceWPtr _targetClass;
    KnobBoolWPtr _fuse;
    KnobBoolWPtr _keepFused;
    KnobBoolWPtr _removeDegenerate;
    KnobBoolWPtr _removeDegenerateUnused;
    KnobBoolWPtr _removeAllUnused;
    KnobBoolWPtr _recomputeNormals;
    KnobBoolWPtr _useSnappedGroup;
    KnobStringWPtr _snappedGroup;
    KnobBoolWPtr _useSnappedDestination;
    KnobStringWPtr _snappedDestination;

    KnobGroupWPtr _nearPointsGroup;
    KnobGroupWPtr _gridGroup;
    KnobGroupWPtr _specifiedPointsGroup;
    KnobGroupWPtr _attributeMatchingGroup;

    NativeKnobRepeat _attributesToSnap;
    NativeKnobRepeat _groupsToSnap;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoFuse_h
