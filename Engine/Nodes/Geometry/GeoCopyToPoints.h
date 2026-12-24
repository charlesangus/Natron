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

#ifndef Engine_Nodes_Geometry_GeoCopyToPoints_h
#define Engine_Nodes_Geometry_GeoCopyToPoints_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <list>
#include <optional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOCOPYTOPOINTS "GeoCopyToPoints"

#define kGeoCopyToPointsParamSourceGroup "sourceGroup"
#define kGeoCopyToPointsParamSourceGroupType "sourceGroupType"
#define kGeoCopyToPointsParamTargetGroup "targetGroup"
#define kGeoCopyToPointsParamUsePieceAttribute "usePieceAttribute"
#define kGeoCopyToPointsParamPieceAttribute "pieceAttribute"
#define kGeoCopyToPointsParamPackAndInstance "packAndInstance"
#define kGeoCopyToPointsParamPivot "pivot"
#define kGeoCopyToPointsParamDisplayAs "displayAs"
#define kGeoCopyToPointsParamUseTargetOrientations "useTargetOrientations"
#define kGeoCopyToPointsParamUseImplicitNormal "useImplicitNormal"
#define kGeoCopyToPointsParamResetAttributes "resetAttributes"
#define kGeoCopyToPointsParamTargetAttributes "targetAttributes"

NATRON_NAMESPACE_ENTER

enum GeoCopyPivotEnum {
    eGeoCopyPivotOrigin = 0,
    eGeoCopyPivotCentroid,
};

enum GeoCopyDisplayAsEnum {
    eGeoCopyDisplayAsFull = 0,
    eGeoCopyDisplayAsPoints,
    eGeoCopyDisplayAsBox,
    eGeoCopyDisplayAsCentroid,
    eGeoCopyDisplayAsHidden,
};

/** @brief The kGeoViewportLodAttr value of a Display As choice. */
const char* geoCopyDisplayAsName(GeoCopyDisplayAsEnum displayAs);

enum GeoCopyApplyToEnum {
    eGeoCopyApplyToPoints = 0,
    eGeoCopyApplyToVertices,
    eGeoCopyApplyToPrimitives,
};

enum GeoCopyApplyMethodEnum {
    eGeoCopyApplyMethodCopy = 0,
    eGeoCopyApplyMethodMultiply,
    eGeoCopyApplyMethodAdd,
    eGeoCopyApplyMethodSubtract,
    eGeoCopyApplyMethodNothing,
};

inline constexpr const char* kGeoCopyDefaultTargetAttributes = "* ^v ^Alpha ^N ^up ^pscale ^scale ^orient ^rot ^pivot ^trans ^transform";

/** @brief One row of the target attribute rules. */
struct GeoCopyAttributeRule {
    bool enabled = true;
    std::string attributes = kGeoCopyDefaultTargetAttributes;
    GeoCopyApplyToEnum applyTo = eGeoCopyApplyToPoints;
    GeoCopyApplyMethodEnum method = eGeoCopyApplyMethodCopy;
};

/** @brief The rows Reset Attributes restores: one rule copying kGeoCopyDefaultTargetAttributes onto points. */
std::vector<GeoCopyAttributeRule> geoCopyDefaultAttributeRules();

/** @brief The rules as KnobAttributeRules table rows, and back; unknown cells keep the defaults. */
std::list<std::vector<std::string>> geoCopyAttributeRulesToTable(const std::vector<GeoCopyAttributeRule>& rules);
std::vector<GeoCopyAttributeRule> geoCopyAttributeRulesFromTable(const std::list<std::vector<std::string>>& table);

struct GeoCopyToPointsParams {
    std::string sourceGroup;
    // Points or primitives; nullopt guesses the class from the group.
    std::optional<GeoSelectionClassEnum> sourceGroupType;
    std::string targetGroup;
    bool usePieceAttribute = false;
    std::string pieceAttribute = "variant";
    bool packAndInstance = false;
    GeoCopyPivotEnum pivot = eGeoCopyPivotCentroid;
    GeoCopyDisplayAsEnum displayAs = eGeoCopyDisplayAsFull;
    bool useTargetOrientations = true;
    bool useImplicitNormal = true;
    std::vector<GeoCopyAttributeRule> targetAttributes = geoCopyDefaultAttributeRules();
};

/**
 * @brief The matrix placing a copy on @p point of @p target, applied to column vectors:
 * translate by -pivot, scale by scale * pscale, align (orient, else +Z to N or v with +Y towards
 * up), rotate by rot in the aligned frame's parent, then translate by P + trans. transform, a
 * 3x3 or 4x4 matrix acting on row vectors, replaces the scale, alignment and rot; its own
 * translation is not used. Without @p useOrientations only P applies. @p implicitNormal stands
 * in for N when given, non-zero and the point has no N, orient or transform.
 **/
GeoMatrix4 geoCopyPointTransform(const GeoDetail& target,
                                 GeoOffset point,
                                 bool useOrientations,
                                 const std::array<double, 3>* implicitNormal);

/**
 * @brief The implicit normal of each point offset of @p target that geoCopyPointTransform()
 * takes when Use Implicit Normal is on: the normalized vertex N of the point's vertices, else the
 * area-weighted normals of the polygons around it. Empty when no point needs one, as when the
 * target has N, orient or transform, or has no primitives.
 **/
std::vector<std::array<double, 3>> geoCopyImplicitPointNormals(const GeoDetail& target);

/**
 * @brief Appends to @p output one copy of the part of @p source in the source group per target
 * point in the target group; with the piece attribute, only the source elements whose value
 * matches the target point's. Expanded copies carry the source's attributes and groups, with
 * positions, vectors and normals transformed, and a point v from the target's v and w. Packed,
 * each copy is one packed geometry primitive carrying v, w and viewportlod, and the copies of
 * one piece embed the same detail. The target attributes and groups the rules select are then
 * applied to the elements of each copy, material paths always to its primitives. Fails, with
 * *errorMessage set, for a malformed group pattern or an unusable piece attribute.
 **/
bool copyGeometryToPoints(const GeoDetailConstPtr& source,
                          const GeoDetail& target,
                          const GeoCopyToPointsParams& params,
                          GeoDetailBuilder& output,
                          std::string* errorMessage);

/**
 * @brief Copies geometry onto points.
 **/
class GeoCopyToPoints
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Prototype", .kind = eDataKindGeometry },
        InputSpec { .label = "Points", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOCOPYTOPOINTS,
        .label = "GeoCopyToPoints",
        .description = "Copy the Prototype geometry onto every point of the Points input. Each copy is moved to its point "
                       "and, from the point's attributes, oriented (transform, orient, or N with up), rotated "
                       "(rot), scaled (pscale, scale), offset (trans) and pivoted (pivot). A piece attribute "
                       "picks which part of the Prototype each point gets. The copies are either real geometry, "
                       "or packed primitives that share the Prototype, which costs almost nothing per copy. Rules "
                       "choose which attributes of each point land on its copy, and how.",
        .grouping = PLUGIN_GROUP_GEOMETRY_COMBINE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoCopyToPoints.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoCopyToPointsParamSourceGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
        .geoGroupTypeKnob = kGeoCopyToPointsParamSourceGroupType,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoCopyToPoints(node);
    }

    explicit GeoCopyToPoints(NodePtr node);

    virtual ~GeoCopyToPoints();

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

    GeoCopyToPointsParams readParams(double time,
                                     ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _sourceGroup;
    GeoGroupKnobs _targetGroup;
    KnobBoolWPtr _usePieceAttribute;
    KnobStringWPtr _pieceAttribute;
    KnobBoolWPtr _packAndInstance;
    KnobChoiceWPtr _pivot;
    KnobChoiceWPtr _displayAs;
    KnobBoolWPtr _useTargetOrientations;
    KnobBoolWPtr _useImplicitNormal;
    KnobButtonWPtr _resetAttributes;
    KnobAttributeRulesWPtr _targetAttributes;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoCopyToPoints_h
