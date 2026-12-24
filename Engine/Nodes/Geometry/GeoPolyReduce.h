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

#ifndef Engine_Nodes_Geometry_GeoPolyReduce_h
#define Engine_Nodes_Geometry_GeoPolyReduce_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOPOLYREDUCE "GeoPolyReduce"

#define kGeoPolyReduceParamGroup "group"
#define kGeoPolyReduceParamTarget "target"
#define kGeoPolyReduceParamPercentage "percentage"
#define kGeoPolyReduceParamFinalCount "finalCount"
#define kGeoPolyReduceParamContinueReducing "continueReducing"
#define kGeoPolyReduceParamTolerance "tolerance"
#define kGeoPolyReduceParamUseNormalDeviation "useNormalDeviation"
#define kGeoPolyReduceParamNormalDeviation "normalDeviation"
#define kGeoPolyReduceParamUseOriginalPositions "useOriginalPositions"
#define kGeoPolyReduceParamKeepQuads "keepQuads"
#define kGeoPolyReduceParamEqualizeLengths "equalizeLengths"
#define kGeoPolyReduceParamBoundaryWeight "boundaryWeight"
#define kGeoPolyReduceParamLockBoundary "lockBoundary"
#define kGeoPolyReduceParamSeamWeight "seamWeight"
#define kGeoPolyReduceParamSeamAttributes "seamAttributes"
#define kGeoPolyReduceParamLockPoints "lockPoints"
#define kGeoPolyReduceParamLockEdges "lockEdges"
#define kGeoPolyReduceParamSoftPoints "softPoints"
#define kGeoPolyReduceParamSoftPointWeight "softPointWeight"
#define kGeoPolyReduceParamSoftEdges "softEdges"
#define kGeoPolyReduceParamSoftEdgeWeight "softEdgeWeight"
#define kGeoPolyReduceParamRetainAttribute "retainAttribute"
#define kGeoPolyReduceParamRetainWeight "retainWeight"
#define kGeoPolyReduceParamUseUV "useUV"
#define kGeoPolyReduceParamUVWeight "UVWeight"
#define kGeoPolyReduceParamUseN "useN"
#define kGeoPolyReduceParamNWeight "nWeight"
#define kGeoPolyReduceParamUseCd "useCd"
#define kGeoPolyReduceParamCdWeight "cdWeight"
#define kGeoPolyReduceParamAttributes "attributes"
#define kGeoPolyReduceParamAttributeWeight "attributeWeight"
#define kGeoPolyReduceParamSilhouetteWeight "silhouetteWeight"
#define kGeoPolyReduceParamFrontFacingWeight "frontFacingWeight"

NATRON_NAMESPACE_ENTER

enum GeoPolyReduceTargetEnum {
    eGeoPolyReduceTargetPercentPolygons = 0,
    eGeoPolyReduceTargetPercentPoints,
    eGeoPolyReduceTargetPolygonCount,
    eGeoPolyReduceTargetPointCount,
};

struct GeoPolyReduceParams {
    // Primitive group pattern of the polygons to reduce; empty reduces every polygon.
    std::string group;
    GeoPolyReduceTargetEnum target = eGeoPolyReduceTargetPercentPolygons;
    double percentage = 25.;
    int finalCount = 1000;
    // Past the target, keep collapsing while a collapse costs at most tolerance times the
    // reduced surface's area.
    bool continueReducing = false;
    double tolerance = 1e-5;
    // In degrees, against each triangle's normal before any reduction.
    bool useNormalDeviation = false;
    double normalDeviation = 30.;
    bool useOriginalPositions = false;
    bool keepQuads = false;
    double equalizeLengths = 1e-10;
    double boundaryWeight = 1.;
    bool lockBoundary = false;
    double seamWeight = 1.;
    // Vertex attributes whose differing values across an edge make it a seam.
    std::string seamAttributes = "* ^N";
    // Point group and edge patterns; empty selects nothing.
    std::string lockPoints;
    std::string lockEdges;
    std::string softPoints;
    double softPointWeight = 1.;
    std::string softEdges;
    double softEdgeWeight = 1.;
    std::string retainAttribute;
    double retainWeight = 1.;
    bool useUV = true;
    double uvWeight = 1.;
    bool useN = false;
    double nWeight = 1.;
    bool useCd = false;
    double cdWeight = 1.;
    // Further point or vertex attribute names (globs, ^ to leave out) weighted by attributeWeight.
    std::string attributes;
    double attributeWeight = 1.;
    // Only used with view geometry.
    double silhouetteWeight = 1.;
    double frontFacingWeight = 0.;
};

/**
 * @brief Reduces the polygons @p params.group selects by edge collapses ordered by a quadric
 * error, extended with the weighted attributes' own error. Polygons are triangulated first and
 * the surviving triangles keep their source polygon's primitive attributes and groups;
 * points keep their offsets, moved and with point and vertex attributes interpolated at the
 * collapse position. Seams (vertex attribute values that differ across an edge), locked points
 * and edges, points shared with polygons outside the group, and non-manifold edges and points
 * are preserved. Single-threaded, so the result does not depend on the thread count.
 *
 * When the target cannot be reached, stops at the lowest count the locks and topology allow and
 * sets *infoMessage. Fails, with *errorMessage set, for a malformed group pattern.
 **/
bool geoPolyReduce(GeoDetailBuilder& detail,
                   const GeoPolyReduceParams& params,
                   std::string* errorMessage,
                   std::string* infoMessage);

/**
 * @brief As above, with optional rest and view geometry; either may be null.
 *
 * @p rest must have the input's point count. Its positions, matched by point number, stand in
 * for the input's in everything the reduction measures: the triangulation, the error of each
 * collapse, the fold and normal deviation checks and quad pairing. A merged point takes the
 * input position interpolated at the collapse's parameter along its edge, so the same
 * collapses happen whatever shape the input is deformed into. Fails, with *errorMessage set,
 * when the point counts differ.
 *
 * @p view gives the places the input is seen from: its points, every segment of its curves and
 * every edge of its polygons, so anywhere inside a closed surface counts through its boundary.
 * Seen from any of them, collapses at points on an edge where a triangle turned toward the
 * view meets one turned away cost more by params.silhouetteWeight, and collapses at points of
 * triangles turned toward it by params.frontFacingWeight. Facing is measured on the input's own
 * positions, the space the view geometry lives in, and does not test occlusion.
 **/
bool geoPolyReduce(GeoDetailBuilder& detail,
                   const GeoDetail* rest,
                   const GeoDetail* view,
                   const GeoPolyReduceParams& params,
                   std::string* errorMessage,
                   std::string* infoMessage);

/**
 * @brief Reduces the number of polygons while keeping the shape, seams and attributes.
 **/
class GeoPolyReduce
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
        InputSpec { .label = "Rest", .kind = eDataKindGeometry, .optional = true },
        InputSpec { .label = "View", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOPOLYREDUCE,
        .label = "GeoPolyReduce",
        .description = "Reduce the number of polygons while keeping the shape: edges are collapsed in order of the "
                       "error they add, measured on the surface and on weighted attributes such as uv, N and Cd. "
                       "Boundaries, uv seams and locked points and edges are kept, and triangles can be paired "
                       "back into quads. A Rest input measures the reduction on undeformed positions so it holds "
                       "steady across frames; a View input keeps more detail on the silhouette and front as seen "
                       "from its points.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoPolyReduce.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoPolyReduceParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoPolyReduce(node);
    }

    explicit GeoPolyReduce(NodePtr node);

    virtual ~GeoPolyReduce();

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

    GeoPolyReduceParams readParams(double time,
                                   ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _target;
    KnobDoubleWPtr _percentage;
    KnobIntWPtr _finalCount;
    KnobBoolWPtr _continueReducing;
    KnobDoubleWPtr _tolerance;
    KnobBoolWPtr _useNormalDeviation;
    KnobDoubleWPtr _normalDeviation;
    KnobBoolWPtr _useOriginalPositions;
    KnobBoolWPtr _keepQuads;
    KnobDoubleWPtr _equalizeLengths;
    KnobDoubleWPtr _boundaryWeight;
    KnobBoolWPtr _lockBoundary;
    KnobDoubleWPtr _seamWeight;
    KnobStringWPtr _seamAttributes;
    KnobStringWPtr _lockPoints;
    KnobStringWPtr _lockEdges;
    KnobStringWPtr _softPoints;
    KnobDoubleWPtr _softPointWeight;
    KnobStringWPtr _softEdges;
    KnobDoubleWPtr _softEdgeWeight;
    KnobStringWPtr _retainAttribute;
    KnobDoubleWPtr _retainWeight;
    KnobBoolWPtr _useUV;
    KnobDoubleWPtr _uvWeight;
    KnobBoolWPtr _useN;
    KnobDoubleWPtr _nWeight;
    KnobBoolWPtr _useCd;
    KnobDoubleWPtr _cdWeight;
    KnobStringWPtr _attributes;
    KnobDoubleWPtr _attributeWeight;
    KnobDoubleWPtr _silhouetteWeight;
    KnobDoubleWPtr _frontFacingWeight;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoPolyReduce_h
