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

#ifndef Engine_Nodes_Geometry_GeoRemesh_h
#define Engine_Nodes_Geometry_GeoRemesh_h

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

#define PLUGINID_NATRON_GEOREMESH "GeoRemesh"

#define kGeoRemeshParamGroup "group"
#define kGeoRemeshParamHardEdgesGroup "hardEdgesGroup"
#define kGeoRemeshParamHardPointsGroup "hardPointsGroup"
#define kGeoRemeshParamHardenByAngle "hardenByAngle"
#define kGeoRemeshParamHardAngle "hardAngle"
#define kGeoRemeshParamPreserveBoundary "preserveBoundary"
#define kGeoRemeshParamUVSeams "UVSeams"
#define kGeoRemeshParamUVAttribute "UVAttribute"
#define kGeoRemeshParamIterations "iterations"
#define kGeoRemeshParamSmoothing "smoothing"
#define kGeoRemeshParamBoundaryDeviation "boundaryDeviation"
#define kGeoRemeshParamBoundaryDeviationMode "boundaryDeviationMode"
#define kGeoRemeshParamBoundaryDeviationAttribute "boundaryDeviationAttribute"
#define kGeoRemeshParamUseInputPointsOnly "useInputPointsOnly"
#define kGeoRemeshParamDetachFromNongroupGeometry "detachFromNongroupGeometry"
#define kGeoRemeshParamRecomputeNormals "recomputeNormals"
#define kGeoRemeshParamEdgeLengths "edgeLengths"
#define kGeoRemeshParamSizeRelativeToMean "sizeRelativeToMean"
#define kGeoRemeshParamTargetSize "targetSize"
#define kGeoRemeshParamUseMaxSize "useMaxSize"
#define kGeoRemeshParamMaxSize "maxSize"
#define kGeoRemeshParamUseMinSize "useMinSize"
#define kGeoRemeshParamMinSize "minSize"
#define kGeoRemeshParamRelativeDensity "relativeDensity"
#define kGeoRemeshParamGradation "gradation"
#define kGeoRemeshParamMeshSizeAttribute "meshSizeAttribute"
#define kGeoRemeshParamMinSizeAttribute "minSizeAttribute"
#define kGeoRemeshParamMaxSizeAttribute "maxSizeAttribute"
#define kGeoRemeshParamOutputHardEdges "outputHardEdges"
#define kGeoRemeshParamHardEdgesName "hardEdgesName"
#define kGeoRemeshParamOutputMeshSize "outputMeshSize"
#define kGeoRemeshParamMeshSizeName "meshSizeName"
#define kGeoRemeshParamOutputMeshQuality "outputMeshQuality"
#define kGeoRemeshParamMeshQualityName "meshQualityName"

NATRON_NAMESPACE_ENTER

enum GeoRemeshUVSeamsEnum {
    eGeoRemeshUVSeamsResample = 0,
    eGeoRemeshUVSeamsHarden,
};

enum GeoRemeshEdgeLengthsEnum {
    eGeoRemeshEdgeLengthsUniform = 0,
    eGeoRemeshEdgeLengthsAdaptive,
};

enum GeoRemeshBoundaryDeviationModeEnum {
    eGeoRemeshBoundaryDeviationUniform = 0,
    eGeoRemeshBoundaryDeviationScaleByAttribute,
};

struct GeoRemeshParams {
    // Primitive group pattern of the polygons to remesh; empty remeshes every polygon.
    std::string group;
    // Edge pattern and point group pattern; empty selects nothing.
    std::string hardEdgesGroup;
    std::string hardPointsGroup;
    bool hardenByAngle = true;
    // In degrees: the dihedral angle past which an edge is hard, and the turn along a boundary or
    // hard-edge line past which a point stays where it is.
    double hardAngle = 60.;
    bool preserveBoundary = true;
    GeoRemeshUVSeamsEnum uvSeams = eGeoRemeshUVSeamsResample;
    std::string uvAttribute = "uv";
    int iterations = 3;
    // Strength of the tangential relaxation, 0 to 1.
    double smoothing = 0.5;
    // A point of a boundary or hard-edge line stays where it is when its turn exceeds this times
    // the line's mean turn.
    double boundaryDeviation = 2.;
    GeoRemeshBoundaryDeviationModeEnum boundaryDeviationMode = eGeoRemeshBoundaryDeviationUniform;
    std::string boundaryDeviationAttribute;
    bool useInputPointsOnly = false;
    bool detachFromNongroupGeometry = false;
    bool recomputeNormals = true;
    GeoRemeshEdgeLengthsEnum edgeLengths = eGeoRemeshEdgeLengthsUniform;
    // Target, min and max sizes are multiples of the input's mean edge length.
    bool sizeRelativeToMean = true;
    double targetSize = 1.;
    bool useMaxSize = false;
    double maxSize = 4.;
    bool useMinSize = false;
    double minSize = 0.25;
    double relativeDensity = 1.;
    double gradation = 0.25;
    std::string meshSizeAttribute;
    std::string minSizeAttribute;
    std::string maxSizeAttribute;
    bool outputHardEdges = false;
    std::string hardEdgesName = "hardedges";
    bool outputMeshSize = false;
    std::string meshSizeName = "meshsize";
    bool outputMeshQuality = false;
    std::string meshQualityName = "quality";
};

/**
 * @brief Remeshes the polygons @p params.group selects into nearly equilateral triangles of the
 * target edge length. The polygons are triangulated, then each iteration splits long edges,
 * collapses short ones, flips edges towards valence 6 (4 on a boundary), relaxes the points
 * tangentially and projects them back onto the input surface. Boundaries and hard edges are kept
 * as lines the points slide along; their corners stay put.
 *
 * Point and vertex attributes are re-sampled from the input at each output point, keeping vertex
 * seams apart; primitive attributes and groups come from the input polygon under each output
 * triangle. @p rest, when not null, must have the input's point count; its positions measure the
 * edge lengths. The result does not depend on the thread count.
 *
 * Fails, with *errorMessage set, for a malformed pattern, a missing attribute named in the
 * parameters, a rest detail of another point count, or non-manifold polygons to remesh.
 **/
bool geoRemesh(GeoDetailBuilder& detail,
               const GeoDetail* rest,
               const GeoRemeshParams& params,
               std::string* errorMessage,
               std::string* infoMessage);

/**
 * @brief Rebuilds a polygon surface as evenly sized, nearly equilateral triangles.
 **/
class GeoRemesh
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
        InputSpec { .label = "Rest", .kind = eDataKindGeometry, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOREMESH,
        .label = "GeoRemesh",
        .description = "Rebuild polygons as nearly equilateral triangles of an even or curvature-adaptive size. Boundaries, "
                       "hard edges and uv seams are kept, and point, vertex and primitive attributes are re-sampled from "
                       "the input.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoRemesh.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoRemeshParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoRemesh(node);
    }

    explicit GeoRemesh(NodePtr node);

    virtual ~GeoRemesh();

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

    GeoRemeshParams readParams(double time,
                               ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobStringWPtr _hardEdgesGroup;
    KnobStringWPtr _hardPointsGroup;
    KnobBoolWPtr _hardenByAngle;
    KnobDoubleWPtr _hardAngle;
    KnobBoolWPtr _preserveBoundary;
    KnobChoiceWPtr _uvSeams;
    KnobStringWPtr _uvAttribute;
    KnobIntWPtr _iterations;
    KnobDoubleWPtr _smoothing;
    KnobDoubleWPtr _boundaryDeviation;
    KnobChoiceWPtr _boundaryDeviationMode;
    KnobStringWPtr _boundaryDeviationAttribute;
    KnobBoolWPtr _useInputPointsOnly;
    KnobBoolWPtr _detachFromNongroupGeometry;
    KnobBoolWPtr _recomputeNormals;
    KnobChoiceWPtr _edgeLengths;
    KnobBoolWPtr _sizeRelativeToMean;
    KnobDoubleWPtr _targetSize;
    KnobBoolWPtr _useMaxSize;
    KnobDoubleWPtr _maxSize;
    KnobBoolWPtr _useMinSize;
    KnobDoubleWPtr _minSize;
    KnobDoubleWPtr _relativeDensity;
    KnobDoubleWPtr _gradation;
    KnobStringWPtr _meshSizeAttribute;
    KnobStringWPtr _minSizeAttribute;
    KnobStringWPtr _maxSizeAttribute;
    KnobBoolWPtr _outputHardEdges;
    KnobStringWPtr _hardEdgesName;
    KnobBoolWPtr _outputMeshSize;
    KnobStringWPtr _meshSizeName;
    KnobBoolWPtr _outputMeshQuality;
    KnobStringWPtr _meshQualityName;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoRemesh_h
