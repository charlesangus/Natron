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

#ifndef Engine_Nodes_Geometry_GeoPolyBevel_h
#define Engine_Nodes_Geometry_GeoPolyBevel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <optional>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOPOLYBEVEL "GeoPolyBevel"

#define kGeoPolyBevelParamGroup "group"
#define kGeoPolyBevelParamGroupType "groupType"
#define kGeoPolyBevelParamIgnoreFlatEdges "ignoreFlatEdges"
#define kGeoPolyBevelParamFlatAngle "flatAngle"
#define kGeoPolyBevelParamIgnoreSharedPoints "ignoreSharedPoints"
#define kGeoPolyBevelParamOffset "offset"
#define kGeoPolyBevelParamClampOverlap "clampOverlap"
#define kGeoPolyBevelParamDivisions "divisions"
#define kGeoPolyBevelParamProfileShape "profileShape"
#define kGeoPolyBevelParamConvexity "convexity"
#define kGeoPolyBevelParamProfileScale "profileScale"
#define kGeoPolyBevelParamProfileRamp "profileRamp"
#define kGeoPolyBevelParamPointFilling "pointFilling"
#define kGeoPolyBevelParamOutputEdgeGroup "outputEdgeGroup"
#define kGeoPolyBevelParamEdgeGroupName "edgeGroupName"
#define kGeoPolyBevelParamOutputPointGroup "outputPointGroup"
#define kGeoPolyBevelParamPointGroupName "pointGroupName"
#define kGeoPolyBevelParamOutputCornerGroup "outputCornerGroup"
#define kGeoPolyBevelParamCornerGroupName "cornerGroupName"

NATRON_NAMESPACE_ENTER

enum GeoPolyBevelProfileShapeEnum {
    eGeoPolyBevelProfileShapeRound = 0,
    eGeoPolyBevelProfileShapeLinear,
    eGeoPolyBevelProfileShapeCustom,
};

enum GeoPolyBevelPointFillingEnum {
    eGeoPolyBevelPointFillingNone = 0,
    eGeoPolyBevelPointFillingFlat,
    eGeoPolyBevelPointFillingPatch,
};

struct GeoPolyBevelParams {
    // Edge or point pattern; blank selects every edge (or every point).
    std::string group;
    // Edges or points; nullopt guesses the class from the group.
    std::optional<GeoSelectionClassEnum> groupType;
    bool ignoreFlatEdges = false;
    // In degrees, between the normals of an edge's two polygons.
    double flatAngle = 2.;
    // Points mode: leave out selected points joined by an edge to another selected point.
    bool ignoreSharedPoints = false;
    double offset = 0.1;
    bool clampOverlap = true;
    int divisions = 1;
    GeoPolyBevelProfileShapeEnum profileShape = eGeoPolyBevelProfileShapeRound;
    // Round profile: 1 a circular outward bulge, 0 flat, -1 a circular inward bulge.
    double convexity = 1.;
    // Custom profile: multiplies how far the ramp moves the profile off the flat cut.
    double profileScale = 1.;
    // Custom profile: height across the profile for a position in [0, 1]; 0.5 is the flat cut,
    // 1 the original corner. Empty means flat.
    std::function<double(double)> profileRamp;
    GeoPolyBevelPointFillingEnum pointFilling = eGeoPolyBevelPointFillingPatch;
    bool outputEdgeGroup = true;
    std::string edgeGroupName = "edgeBevel";
    bool outputPointGroup = true;
    std::string pointGroupName = "pointBevel";
    bool outputCornerGroup = true;
    std::string cornerGroupName = "cornerBevel";
};

/**
 * @brief Bevels the edges or points @p params.group selects on the live polygons of @p detail.
 *
 * Edge bevel: each selected edge shared by exactly two polygons is replaced by a strip of
 * params.divisions rows along the chosen profile, between two cuts offset into its polygons by
 * params.offset; where bevelled edges meet, the hole left at the point is filled according to
 * params.pointFilling. Point bevel: each selected point's corner is cut off params.offset along
 * each of its edges and capped. With params.clampOverlap the offset is lowered until no cut
 * passes another along any edge, so no polygon turns over.
 *
 * Cut polygons keep their primitive attributes and groups, and new polygons take their source
 * polygon's. New points and vertices take point and vertex attributes interpolated from the
 * polygon they come from, so vertex attribute seams stay apart. Edges on unshared boundaries are
 * never bevelled. Fails, with *errorMessage set, for a malformed group pattern, or when a point to
 * bevel touches an edge shared by more than two polygons, an edge used twice in the same
 * direction, or polygons that meet only at the point. Sets *infoMessage when the offset was
 * clamped.
 **/
bool geoPolyBevel(GeoDetailBuilder& detail,
                  const GeoPolyBevelParams& params,
                  std::string* errorMessage,
                  std::string* infoMessage);

/**
 * @brief Rounds or chamfers edges and corners of polygon geometry.
 **/
class GeoPolyBevel
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOPOLYBEVEL,
        .label = "GeoPolyBevel",
        .description = "Round or chamfer polygon edges and cut off corners: each bevelled edge becomes a strip of polygons "
                       "following a round, straight or custom profile, and the corners where bevelled edges meet are "
                       "patched. Attributes, uv seams and groups are kept.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoPolyBevel.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoPolyBevelParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassEdges,
        .geoGroupTypeKnob = kGeoPolyBevelParamGroupType,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoPolyBevel(node);
    }

    explicit GeoPolyBevel(NodePtr node);

    virtual ~GeoPolyBevel();

    /** @brief Edges or points; a guess falls back to edges. */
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

    GeoPolyBevelParams readParams(double time,
                                  ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobBoolWPtr _ignoreFlatEdges;
    KnobDoubleWPtr _flatAngle;
    KnobBoolWPtr _ignoreSharedPoints;
    KnobDoubleWPtr _offset;
    KnobBoolWPtr _clampOverlap;
    KnobIntWPtr _divisions;
    KnobChoiceWPtr _profileShape;
    KnobDoubleWPtr _convexity;
    KnobDoubleWPtr _profileScale;
    KnobParametricWPtr _profileRamp;
    KnobChoiceWPtr _pointFilling;
    KnobBoolWPtr _outputEdgeGroup;
    KnobStringWPtr _edgeGroupName;
    KnobBoolWPtr _outputPointGroup;
    KnobStringWPtr _pointGroupName;
    KnobBoolWPtr _outputCornerGroup;
    KnobStringWPtr _cornerGroupName;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoPolyBevel_h
