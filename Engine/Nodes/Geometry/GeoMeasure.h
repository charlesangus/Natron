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

#ifndef Engine_Nodes_Geometry_GeoMeasure_h
#define Engine_Nodes_Geometry_GeoMeasure_h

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

#define PLUGINID_NATRON_GEOMEASURE "GeoMeasure"

#define kGeoMeasureParamGroup "group"
#define kGeoMeasureParamElementType "elementType"
#define kGeoMeasureParamMeasure "measure"
#define kGeoMeasureParamCurvatureType "curvatureType"
#define kGeoMeasureParamAttribute "attribute"
#define kGeoMeasureParamAccumulate "accumulate"
#define kGeoMeasureParamPieceAttribute "pieceAttribute"
#define kGeoMeasureParamOutputName "outputName"

NATRON_NAMESPACE_ENTER

enum GeoMeasureElementEnum {
    eGeoMeasureElementPoints = 0,
    eGeoMeasureElementPrimitives,
};

enum GeoMeasureKindEnum {
    eGeoMeasurePerimeter = 0,
    eGeoMeasureArea,
    eGeoMeasureVolume,
    eGeoMeasureCurvature,
    eGeoMeasureGradient,
    eGeoMeasureLaplacian,
};

enum GeoMeasureCurvatureEnum {
    eGeoMeasureCurvatureGaussian = 0,
    eGeoMeasureCurvatureMean,
    eGeoMeasureCurvatureCurvedness,
    eGeoMeasureCurvatureMinPrincipal,
    eGeoMeasureCurvatureMaxPrincipal,
};

enum GeoMeasureAccumulateEnum {
    eGeoMeasureAccumulateElement = 0,
    eGeoMeasureAccumulatePiece,
    eGeoMeasureAccumulateDetail,
};

struct GeoMeasureParams {
    // Group pattern over the element type (see geoSelectGroupAs()); empty selects every element.
    std::string group;
    GeoMeasureElementEnum elementType = eGeoMeasureElementPrimitives;
    GeoMeasureKindEnum measure = eGeoMeasureArea;
    GeoMeasureCurvatureEnum curvatureType = eGeoMeasureCurvatureMean;
    // The point attribute Gradient and Laplacian differentiate; "name.component" picks a
    // component of a tuple.
    std::string attribute = "P.y";
    GeoMeasureAccumulateEnum accumulate = eGeoMeasureAccumulateElement;
    // Elements sharing a value of this attribute of the element type are one piece; empty
    // uses the connected pieces of the geometry.
    std::string pieceAttribute;
    // Empty uses the measure's own name: perimeter, area, volume, curvature, gradient, laplacian.
    std::string outputName;
};

/** @brief The attribute name a measure writes when the output name is empty. */
std::string geoMeasureDefaultName(GeoMeasureKindEnum measure);

/**
 * @brief Measures the polygons and polylines and writes the result as an attribute.
 *
 * Perimeter, Area and Volume are per primitive: the length of the closed (polygon) or open
 * (polyline) edge loop, the area of the polygon (from its edge cross products, so non-planar
 * polygons work), and the signed volume of the tetrahedra the polygon's triangle fan spans with
 * the origin. A closed surface's volume is the sum of its polygons' values, whatever the origin;
 * it is positive when the polygons face outward by their winding. On points, each primitive's
 * value is shared equally among its vertices.
 *
 * Curvature, Gradient and Laplacian are per point, from the cotangent weights of the polygons
 * (each triangulated as a fan from its first vertex) and the mixed Voronoi area of each point.
 * Mean curvature is signed by the winding normal: positive where the surface bulges along it.
 * Gaussian curvature is the angle deficit over the point's area; points on an open border use
 * pi instead of 2 pi. Gradient of a scalar point attribute is a vector, the area-weighted mean
 * of its triangles' gradients. On primitives, each is the mean over the primitive's vertices.
 *
 * Accumulate sums the values per element, per piece (written to every selected element of the
 * piece) or over the whole detail (written to a detail attribute). Results do not depend on
 * the thread count.
 *
 * Fails, with *errorMessage set, for a malformed group pattern, a missing or non-numeric
 * attribute or piece attribute, or an output name that is empty after defaulting or "P".
 **/
bool geoMeasure(GeoDetailBuilder& detail,
                const GeoMeasureParams& params,
                std::string* errorMessage);

/**
 * @brief Writes the length, area, volume, curvature, gradient or Laplacian of the geometry to an attribute.
 **/
class GeoMeasure
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOMEASURE,
        .label = "GeoMeasure",
        .description = "Measure the perimeter, area, volume, curvature, gradient or Laplacian "
                       "of the geometry and store it as an attribute, per element, per piece "
                       "or for the whole geometry.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoMeasure.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoMeasureParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoMeasure(node);
    }

    explicit GeoMeasure(NodePtr node);

    virtual ~GeoMeasure();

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

    GeoMeasureParams readParams(double time,
                                ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _elementType;
    KnobChoiceWPtr _measure;
    KnobChoiceWPtr _curvatureType;
    KnobStringWPtr _attribute;
    KnobChoiceWPtr _accumulate;
    KnobStringWPtr _pieceAttribute;
    KnobStringWPtr _outputName;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoMeasure_h
