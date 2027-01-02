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

#ifndef Engine_Nodes_Geometry_GeoScatter_h
#define Engine_Nodes_Geometry_GeoScatter_h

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
#include "Engine/Geo/GeoImageSampler.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOSCATTER "GeoScatter"

#define kGeoScatterParamGroup "group"
#define kGeoScatterParamGenerate "generate"
#define kGeoScatterParamScatterOnVoxelsIndependently "scatterOnVoxelsIndependently"
#define kGeoScatterParamForceTotalCount "forceTotalCount"
#define kGeoScatterParamTotalCount "totalCount"
#define kGeoScatterParamDensityScale "densityScale"
#define kGeoScatterParamUseDensityAttribute "useDensityAttribute"
#define kGeoScatterParamDensityAttribute "densityAttribute"
#define kGeoScatterParamOverridePrimArea "overridePrimArea"
#define kGeoScatterParamPrimArea "primArea"
#define kGeoScatterParamUseAreaFor2DVolumes "useAreaFor2DVolumes"
#define kGeoScatterParamDensityTextureChannel "densityTextureChannel"
#define kGeoScatterParamUVAttribute "UVAttribute"
#define kGeoScatterParamCountPerPrimAttribute "countPerPrimAttribute"
#define kGeoScatterParamUseMaxPointLimit "useMaxPointLimit"
#define kGeoScatterParamMaxPointLimit "maxPointLimit"
#define kGeoScatterParamGlobalSeed "globalSeed"
#define kGeoScatterParamUsePrimitiveSeedAttribute "usePrimitiveSeedAttribute"
#define kGeoScatterParamPrimitiveSeedAttribute "primitiveSeedAttribute"
#define kGeoScatterParamRandomizePointOrder "randomizePointOrder"
#define kGeoScatterParamPlaneTranslate "planeTranslate"
#define kGeoScatterParamPlaneRotate "planeRotate"
#define kGeoScatterParamPlaneScale "planeScale"
#define kGeoScatterParamShowProjectionPlane "showProjectionPlane"
#define kGeoScatterParamRelaxPoints "relaxPoints"
#define kGeoScatterParamRelaxIterations "relaxIterations"
#define kGeoScatterParamUseGeometricNormals "useGeometricNormals"
#define kGeoScatterParamScaleRadiiBy "scaleRadiiBy"
#define kGeoScatterParamUseMaxRelaxRadius "useMaxRelaxRadius"
#define kGeoScatterParamMaxRelaxRadius "maxRelaxRadius"
#define kGeoScatterParamUsePrimNumAttribute "usePrimNumAttribute"
#define kGeoScatterParamPrimNumAttribute "primNumAttribute"
#define kGeoScatterParamUsePrimUVWAttribute "usePrimUVWAttribute"
#define kGeoScatterParamPrimUVWAttribute "primUVWAttribute"
#define kGeoScatterParamUseOutputDensityAttribute "useOutputDensityAttribute"
#define kGeoScatterParamOutputDensityAttribute "outputDensityAttribute"
#define kGeoScatterParamUseOutputRadiusAttribute "useOutputRadiusAttribute"
#define kGeoScatterParamOutputRadiusAttribute "outputRadiusAttribute"
#define kGeoScatterParamUseOutputIDAttribute "useOutputIDAttribute"
#define kGeoScatterParamOutputIDAttribute "outputIDAttribute"
#define kGeoScatterParamOutputRadiusAndDensityInTextureSpace "outputRadiusAndDensityInTextureSpace"
#define kGeoScatterParamPointAttributes "pointAttributes"
#define kGeoScatterParamVertexAttributes "vertexAttributes"
#define kGeoScatterParamPrimitiveAttributes "primitiveAttributes"
#define kGeoScatterParamDetailAttributes "detailAttributes"
#define kGeoScatterParamDetailAsDetail "detailAsDetail"

NATRON_NAMESPACE_ENTER

enum GeoScatterGenerateEnum {
    eGeoScatterGenerateByDensity = 0,
    eGeoScatterGenerateCountPerPrimitive,
    eGeoScatterGenerateInTextureSpace,
    eGeoScatterGenerateOnProjectionPlane,
};

enum GeoScatterTextureChannelEnum {
    eGeoScatterTextureChannelLuminance = 0,
    eGeoScatterTextureChannelRed,
    eGeoScatterTextureChannelGreen,
    eGeoScatterTextureChannelBlue,
    eGeoScatterTextureChannelAlpha,
};

struct GeoScatterParams {
    std::string group;
    GeoScatterGenerateEnum generate = eGeoScatterGenerateByDensity;
    // By Density: each voxel of a volume rounds and places its own points, so a density change
    // elsewhere in the volume leaves them alone. Force Total Count does not apply with it.
    bool scatterOnVoxelsIndependently = false;
    bool forceTotalCount = true;
    int totalCount = 5000;
    double densityScale = 10.;
    bool useDensityAttribute = false;
    std::string densityAttribute = "density";
    bool overridePrimArea = false;
    // A number, or the name of a numeric primitive attribute.
    std::string primArea = "1";
    // A volume one voxel thick along an axis takes the density per unit of area instead of volume.
    bool useAreaFor2DVolumes = false;
    std::string uvAttribute = "uv";
    // A whole number, or the name of a numeric primitive attribute.
    std::string countPerPrimAttribute = "10";
    bool useMaxPointLimit = true;
    int maxPointLimit = 1000000;
    int globalSeed = 0;
    bool usePrimitiveSeedAttribute = false;
    std::string primitiveSeedAttribute = "primseed";
    bool randomizePointOrder = true;
    std::array<double, 3> planeTranslate { 0., 0., 0. };
    std::array<double, 3> planeRotate { 0., 0., 0. };
    std::array<double, 3> planeScale { 10., 10., 10. };
    bool relaxPoints = true;
    int relaxIterations = 10;
    bool useGeometricNormals = true;
    double scaleRadiiBy = 1.;
    bool useMaxRelaxRadius = false;
    double maxRelaxRadius = 10.;
    bool usePrimNumAttribute = false;
    std::string primNumAttribute = "sourceprim";
    bool usePrimUVWAttribute = false;
    std::string primUVWAttribute = "sourceprimuv";
    bool useOutputDensityAttribute = false;
    std::string outputDensityAttribute = "density";
    bool useOutputRadiusAttribute = false;
    std::string outputRadiusAttribute = "pscale";
    bool useOutputIDAttribute = false;
    std::string outputIDAttribute = "id";
    bool outputRadiusAndDensityInTextureSpace = false;
    std::string pointAttributes;
    std::string vertexAttributes;
    std::string primitiveAttributes;
    std::string detailAttributes;
    std::string detailAsDetail;

    bool operator==(const GeoScatterParams&) const = default;
};

/**
 * @brief The plane-to-world matrix of the On Projection Plane mode: Plane Scale, then Plane
 * Rotate (degrees, XYZ), then Plane Translate. One tile is the plane's unit square in X and Z,
 * centred on its origin, and points drop along the plane's -Y.
 **/
GeoMatrix4 geoScatterPlaneMatrix(const GeoScatterParams& params);

/**
 * @brief Appends to @p output points scattered over the polygons and curves (polylines and
 * Bezier curves) of @p input that params.group selects, by area on polygons and by length on
 * curves, and through its float and double VDB volumes, by volume times the field value where
 * that is positive, with no primitives. Volumes get points By Density and Count per Primitive
 * only, and only their active voxels and tiles are visited. @p densityTexture, when not null and valid, holds one channel that
 * scales the density through params.uvAttribute. The prim uvw output is, on a triangle, the
 * weights of corners 1 and 2; on a quad the bilinear (u, v) with corner 0 at (0, 0), 1 at (1, 0),
 * 2 at (1, 1) and 3 at (0, 1); on a larger polygon the weights of the second and third corners of
 * the fan triangle, with the triangle's place in the fan as the third component; on a curve its
 * parameter from 0 to 1, each segment or Bezier span taking an equal share; in a volume the
 * point's continuous index-space position, voxel (i, j, k) centred on (i, j, k). In the On Projection
 * Plane mode the id output is 64-bit, packing the tile and the point's number within it, so a
 * point keeps its id when the surface changes. Fails, with *errorMessage set, for a group that
 * names nothing, a missing attribute a parameter names, a Plane Scale component of 0, a tile
 * asking for more points or a surface reaching more tiles than the 64-bit id holds, or when
 * @p aborted, polled during the work, turns true. Sets *warning, when given, when Max Point
 * Limit cut the count or volumes of other value types got no points, and clears it otherwise.
 **/
bool scatterGeometry(const GeoDetail& input,
                     const GeoScatterParams& params,
                     const GeoImageSampler* densityTexture,
                     GeoDetailBuilder& output,
                     std::string* errorMessage,
                     std::string* warning = nullptr,
                     const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief Scatters points over the polygons and curves of its input and through its volumes.
 **/
class GeoScatter
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
        InputSpec { .label = "Density Texture", .kind = eDataKindImage, .optional = true },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOSCATTER,
        .label = "GeoScatter",
        .description = "Scatter points over the polygons and curves of the input geometry and through its float "
                       "volumes: by a density per unit of area, length or volume, an exact count per primitive, in texture space, or dropped from a projection "
                       "plane so they stay put when the surface changes. Density can come from an attribute and from "
                       "the Density Texture input. Points are relaxed apart, can record where they came from, their "
                       "density, radius and id, and can carry any of the input's attributes. The output is points "
                       "only. The same seed always gives the same points.",
        .grouping = PLUGIN_GROUP_GEOMETRY_CREATE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoScatter.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoScatterParamGroup,
        .geoGroupClasses = eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoScatter(node);
    }

    explicit GeoScatter(NodePtr node);

    virtual ~GeoScatter();

    /**
     * @brief With Show Projection Plane on in the On Projection Plane mode, one handle on Plane
     * Translate, Rotate and Scale, outlining the tile and a stroke along its down direction.
     **/
    virtual bool getGeoNodeHandles(double time,
                                   std::vector<GeoNodeHandle>* handles) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    GeoScatterParams readParams(double time,
                                ViewSpec view) const;
    bool fetchTexture(double time,
                      ViewIdx view,
                      GeoImageSampler* texture,
                      std::string* errorMessage) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _generate;
    KnobBoolWPtr _scatterOnVoxelsIndependently;
    KnobBoolWPtr _forceTotalCount;
    KnobIntWPtr _totalCount;
    KnobDoubleWPtr _densityScale;
    KnobBoolWPtr _useDensityAttribute;
    KnobStringWPtr _densityAttribute;
    KnobBoolWPtr _overridePrimArea;
    KnobStringWPtr _primArea;
    KnobBoolWPtr _useAreaFor2DVolumes;
    KnobChoiceWPtr _densityTextureChannel;
    KnobStringWPtr _uvAttribute;
    KnobStringWPtr _countPerPrimAttribute;
    KnobBoolWPtr _useMaxPointLimit;
    KnobIntWPtr _maxPointLimit;
    KnobIntWPtr _globalSeed;
    KnobBoolWPtr _usePrimitiveSeedAttribute;
    KnobStringWPtr _primitiveSeedAttribute;
    KnobBoolWPtr _randomizePointOrder;
    KnobDoubleWPtr _planeTranslate;
    KnobDoubleWPtr _planeRotate;
    KnobDoubleWPtr _planeScale;
    KnobBoolWPtr _showProjectionPlane;
    KnobBoolWPtr _relaxPoints;
    KnobIntWPtr _relaxIterations;
    KnobBoolWPtr _useGeometricNormals;
    KnobDoubleWPtr _scaleRadiiBy;
    KnobBoolWPtr _useMaxRelaxRadius;
    KnobDoubleWPtr _maxRelaxRadius;
    KnobBoolWPtr _usePrimNumAttribute;
    KnobStringWPtr _primNumAttribute;
    KnobBoolWPtr _usePrimUVWAttribute;
    KnobStringWPtr _primUVWAttribute;
    KnobBoolWPtr _useOutputDensityAttribute;
    KnobStringWPtr _outputDensityAttribute;
    KnobBoolWPtr _useOutputRadiusAttribute;
    KnobStringWPtr _outputRadiusAttribute;
    KnobBoolWPtr _useOutputIDAttribute;
    KnobStringWPtr _outputIDAttribute;
    KnobBoolWPtr _outputRadiusAndDensityInTextureSpace;
    KnobStringWPtr _pointAttributes;
    KnobStringWPtr _vertexAttributes;
    KnobStringWPtr _primitiveAttributes;
    KnobStringWPtr _detailAttributes;
    KnobStringWPtr _detailAsDetail;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoScatter_h
