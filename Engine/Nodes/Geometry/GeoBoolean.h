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

#ifndef Engine_Nodes_Geometry_GeoBoolean_h
#define Engine_Nodes_Geometry_GeoBoolean_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOBOOLEAN "GeoBoolean"

#define kGeoBooleanParamAGroup "aGroup"
#define kGeoBooleanParamATreatAs "aTreatAs"
#define kGeoBooleanParamAResolveSelfIntersections "aResolveSelfIntersections"
#define kGeoBooleanParamBGroup "bGroup"
#define kGeoBooleanParamBTreatAs "bTreatAs"
#define kGeoBooleanParamBResolveSelfIntersections "bResolveSelfIntersections"

#define kGeoBooleanParamOperation "operation"
#define kGeoBooleanParamSubtract "subtract"
#define kGeoBooleanParamShatter "shatter"
#define kGeoBooleanParamDetriangulate "detriangulate"

#define kGeoBooleanParamAssumeSeamPolygonsAreFlat "assumeSeamPolygonsAreFlat"
#define kGeoBooleanParamUniquePointsAlongSeams "uniquePointsAlongSeams"
#define kGeoBooleanParamCollapseTinySeamAdjacentEdges "collapseTinySeamAdjacentEdges"
#define kGeoBooleanParamEdgeLengthThreshold "edgeLengthThreshold"

#define kGeoBooleanParamADepthMin "aDepthMin"
#define kGeoBooleanParamADepthMax "aDepthMax"
#define kGeoBooleanParamBDepthMin "bDepthMin"
#define kGeoBooleanParamBDepthMax "bDepthMax"
#define kGeoBooleanParamOutputPiecesMatching "outputPiecesMatching"
#define kGeoBooleanParamMergeAdjacentPieces "mergeAdjacentPieces"

#define kGeoBooleanParamGenerateAASeams "generateAASeams"
#define kGeoBooleanParamGenerateBBSeams "generateBBSeams"
#define kGeoBooleanParamGenerateABSeams "generateABSeams"

#define kGeoBooleanParamAxAPolygons "AAPolygons"
#define kGeoBooleanParamAxAPolygonsName "AAPolygonsName"
#define kGeoBooleanParamAxBPolygons "ABPolygons"
#define kGeoBooleanParamAxBPolygonsName "ABPolygonsName"
#define kGeoBooleanParamAxAList "AAList"
#define kGeoBooleanParamAxAListName "AAListName"
#define kGeoBooleanParamAxBList "ABList"
#define kGeoBooleanParamAxBListName "ABListName"

#define kGeoBooleanParamAInsideB "aInsideB"
#define kGeoBooleanParamAInsideBName "aInsideBName"
#define kGeoBooleanParamAOutsideB "aOutsideB"
#define kGeoBooleanParamAOutsideBName "aOutsideBName"
#define kGeoBooleanParamBInsideA "bInsideA"
#define kGeoBooleanParamBInsideAName "bInsideAName"
#define kGeoBooleanParamBOutsideA "bOutsideA"
#define kGeoBooleanParamBOutsideAName "bOutsideAName"
#define kGeoBooleanParamAASeams "AASeams"
#define kGeoBooleanParamAASeamsName "AASeamsName"
#define kGeoBooleanParamBBSeams "BBSeams"
#define kGeoBooleanParamBBSeamsName "BBSeamsName"
#define kGeoBooleanParamABSeams "ABSeams"
#define kGeoBooleanParamABSeamsName "ABSeamsName"

NATRON_NAMESPACE_ENTER

enum GeoBooleanTreatAsEnum {
    eGeoBooleanTreatAsSolid = 0,
    eGeoBooleanTreatAsSurface,
};

enum GeoBooleanOperationEnum {
    eGeoBooleanOperationUnion = 0,
    eGeoBooleanOperationIntersect,
    eGeoBooleanOperationSubtract,
    eGeoBooleanOperationShatter,
    eGeoBooleanOperationCustom,
    eGeoBooleanOperationSeam,
    eGeoBooleanOperationDetect,
    eGeoBooleanOperationResolve,
};

enum GeoBooleanSubtractEnum {
    eGeoBooleanSubtractAMinusB = 0,
    eGeoBooleanSubtractBMinusA,
    eGeoBooleanSubtractBoth,
};

enum GeoBooleanShatterEnum {
    eGeoBooleanShatterAPieces = 0,
    eGeoBooleanShatterBPieces,
    eGeoBooleanShatterBoth,
};

enum GeoBooleanDetriangulateEnum {
    eGeoBooleanDetriangulateAll = 0,
    eGeoBooleanDetriangulateOnlyUnchanged,
    eGeoBooleanDetriangulateNone,
};

enum GeoBooleanPiecesMatchingEnum {
    eGeoBooleanPiecesMatchingBoth = 0,
    eGeoBooleanPiecesMatchingA,
    eGeoBooleanPiecesMatchingB,
    eGeoBooleanPiecesMatchingExactlyOne,
};

struct GeoBooleanParams {
    std::string aGroup;
    GeoBooleanTreatAsEnum aTreatAs = eGeoBooleanTreatAsSolid;
    bool aResolveSelfIntersections = true;
    std::string bGroup;
    GeoBooleanTreatAsEnum bTreatAs = eGeoBooleanTreatAsSolid;
    bool bResolveSelfIntersections = true;

    GeoBooleanOperationEnum operation = eGeoBooleanOperationUnion;
    GeoBooleanSubtractEnum subtract = eGeoBooleanSubtractAMinusB;
    GeoBooleanShatterEnum shatter = eGeoBooleanShatterAPieces;
    GeoBooleanDetriangulateEnum detriangulate = eGeoBooleanDetriangulateAll;

    bool assumeSeamPolygonsAreFlat = true;
    bool uniquePointsAlongSeams = false;
    bool collapseTinySeamAdjacentEdges = true;
    double edgeLengthThreshold = 1e-5;

    int aDepthMin = 1;
    int aDepthMax = 1000;
    int bDepthMin = 1;
    int bDepthMax = 1000;
    GeoBooleanPiecesMatchingEnum outputPiecesMatching = eGeoBooleanPiecesMatchingBoth;
    bool mergeAdjacentPieces = true;

    bool generateAASeams = true;
    bool generateBBSeams = true;
    bool generateABSeams = true;

    bool axaPolygons = true;
    std::string axaPolygonsName = "axapolys";
    bool axbPolygons = true;
    std::string axbPolygonsName = "axbpolys";
    bool axaList = false;
    std::string axaListName = "axalist";
    bool axbList = false;
    std::string axbListName = "axblist";

    bool aInsideB = false;
    std::string aInsideBName = "ainsideb";
    bool aOutsideB = false;
    std::string aOutsideBName = "aoutsideb";
    bool bInsideA = false;
    std::string bInsideAName = "binsidea";
    bool bOutsideA = false;
    std::string bOutsideAName = "boutsidea";
    bool aaSeams = false;
    std::string aaSeamsName = "aaseams";
    bool bbSeams = false;
    std::string bbSeamsName = "bbseams";
    bool abSeams = false;
    std::string abSeamsName = "abseams";
};

class GeoBoolean
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "A", .kind = eDataKindGeometry, .optional = false },
        InputSpec { .label = "B", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOBOOLEAN,
        .label = "GeoBoolean",
        .description = "Combine, intersect, subtract or split polygon solids and surfaces: the union, intersection or "
                       "difference of the polygons of A and B, the pieces they cut each other into, or the regions "
                       "picked by how deeply A and B nest.",
        .grouping = PLUGIN_GROUP_GEOMETRY_COMBINE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoBoolean.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoBooleanParamAGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
        // B is the optional operand, not the main stream it would be on a merge.
        .mainInput = 0,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoBoolean(node);
    }

    explicit GeoBoolean(NodePtr node);
    virtual ~GeoBoolean();

    /**
     * @brief Runs the operation on @p a and @p b (null when B is not connected) into @p out.
     * Problems with the input (not closed solids, failed triangulations) add lines to
     * @p warnings; primitives that are not polygons pass through and add a line to @p notes.
     * False with @p error set for a malformed group pattern or an invalid output group or
     * attribute name. Seam outputs only the intersection polylines, Detect only A.
     **/
    static bool apply(const GeoDetailConstPtr& a,
                      const GeoDetailConstPtr& b,
                      const GeoBooleanParams& params,
                      GeoDetail* out,
                      std::string* error,
                      std::vector<std::string>* warnings,
                      std::vector<std::string>* notes);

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
    GeoBooleanParams readParams(double time, ViewSpec view) const;

    GeoGroupKnobs _aGroup;
    KnobChoiceWPtr _aTreatAs;
    KnobBoolWPtr _aResolveSelfIntersections;
    GeoGroupKnobs _bGroup;
    KnobChoiceWPtr _bTreatAs;
    KnobBoolWPtr _bResolveSelfIntersections;

    KnobChoiceWPtr _operation;
    KnobGroupWPtr _depthMatchingGroup;
    KnobGroupWPtr _seamCurvesGroup;
    KnobGroupWPtr _detectGroupsGroup;
    KnobChoiceWPtr _subtract;
    KnobChoiceWPtr _shatter;
    KnobChoiceWPtr _detriangulate;

    KnobBoolWPtr _assumeSeamPolygonsAreFlat;
    KnobBoolWPtr _uniquePointsAlongSeams;
    KnobBoolWPtr _collapseTinySeamAdjacentEdges;
    KnobDoubleWPtr _edgeLengthThreshold;

    KnobIntWPtr _aDepthMin;
    KnobIntWPtr _aDepthMax;
    KnobIntWPtr _bDepthMin;
    KnobIntWPtr _bDepthMax;
    KnobChoiceWPtr _outputPiecesMatching;
    KnobBoolWPtr _mergeAdjacentPieces;

    KnobBoolWPtr _generateAASeams;
    KnobBoolWPtr _generateBBSeams;
    KnobBoolWPtr _generateABSeams;

    KnobBoolWPtr _axaPolygons;
    KnobStringWPtr _axaPolygonsName;
    KnobBoolWPtr _axbPolygons;
    KnobStringWPtr _axbPolygonsName;
    KnobBoolWPtr _axaList;
    KnobStringWPtr _axaListName;
    KnobBoolWPtr _axbList;
    KnobStringWPtr _axbListName;

    KnobBoolWPtr _aInsideB;
    KnobStringWPtr _aInsideBName;
    KnobBoolWPtr _aOutsideB;
    KnobStringWPtr _aOutsideBName;
    KnobBoolWPtr _bInsideA;
    KnobStringWPtr _bInsideAName;
    KnobBoolWPtr _bOutsideA;
    KnobStringWPtr _bOutsideAName;
    KnobBoolWPtr _aaSeams;
    KnobStringWPtr _aaSeamsName;
    KnobBoolWPtr _bbSeams;
    KnobStringWPtr _bbSeamsName;
    KnobBoolWPtr _abSeams;
    KnobStringWPtr _abSeamsName;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoBoolean_h
