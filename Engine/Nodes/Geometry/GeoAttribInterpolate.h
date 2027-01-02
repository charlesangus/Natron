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

#ifndef Engine_Nodes_Geometry_GeoAttribInterpolate_h
#define Engine_Nodes_Geometry_GeoAttribInterpolate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOATTRIBINTERPOLATE "GeoAttribInterpolate"

#define kGeoAttribInterpolateParamGroup "group"
#define kGeoAttribInterpolateParamInterpolateTo "interpolateTo"
#define kGeoAttribInterpolateParamInterpolateBy "interpolateBy"
#define kGeoAttribInterpolateParamElementNumbersAttribute "elementNumbersAttribute"
#define kGeoAttribInterpolateParamWeightsAttribute "weightsAttribute"
#define kGeoAttribInterpolateParamPointAttributes "pointAttributes"
#define kGeoAttribInterpolateParamVertexAttributes "vertexAttributes"
#define kGeoAttribInterpolateParamPrimitiveAttributes "primitiveAttributes"
#define kGeoAttribInterpolateParamDetailAttributes "detailAttributes"
#define kGeoAttribInterpolateParamMatchGroups "matchGroups"
#define kGeoAttribInterpolateParamComputeWeights "computeWeights"
#define kGeoAttribInterpolateParamComputedNumbersAttribute "computedNumbersAttribute"
#define kGeoAttribInterpolateParamComputedWeightsAttribute "computedWeightsAttribute"
#define kGeoAttribInterpolateParamPreScale "preScale"
#define kGeoAttribInterpolateParamNormalizeWeights "normalizeWeights"
#define kGeoAttribInterpolateParamThreshold "threshold"
#define kGeoAttribInterpolateParamBlend "blend"

NATRON_NAMESPACE_ENTER

enum GeoAttribInterpolateByEnum {
    // One source primitive number and a position in its parametric space.
    eGeoAttribInterpolateByPrimitiveUVW = 0,
    // Arrays of source element numbers with an array of weights each.
    eGeoAttribInterpolateByPointWeights,
    eGeoAttribInterpolateByVertexWeights,
    eGeoAttribInterpolateByPrimitiveWeights,
};

enum GeoAttribInterpolateComputeEnum {
    eGeoAttribInterpolateComputeNone = 0,
    eGeoAttribInterpolateComputePointNumbers,
    eGeoAttribInterpolateComputeVertexNumbers,
};

struct GeoAttribInterpolateParams {
    // Group pattern over the Interpolate To class (see geoSelectGroupAs()); empty selects all.
    std::string group;
    GeoAttribClassEnum interpolateTo = eGeoAttribClassPoint;
    GeoAttribInterpolateByEnum interpolateBy = eGeoAttribInterpolateByPrimitiveUVW;
    // Attributes of the Interpolate To class on the destination. Element numbers count live
    // elements of the source in order, as point, vertex and primitive numbers do elsewhere.
    std::string elementNumbersAttribute = "sourceprim";
    std::string weightsAttribute = "sourceprimuv";
    // Source attribute name patterns (space-separated globs, ^ to leave out); empty takes none.
    std::string pointAttributes = "*";
    std::string vertexAttributes = "*";
    std::string primitiveAttributes = "*";
    std::string detailAttributes;
    // Source groups matching the point, vertex and primitive patterns become destination groups.
    bool matchGroups = false;
    // Primitive Number and UVW only: writes the equivalent numbers and weights arrays.
    GeoAttribInterpolateComputeEnum computeWeights = eGeoAttribInterpolateComputeNone;
    std::string computedNumbersAttribute = "sourceelemnums";
    std::string computedWeightsAttribute = "sourceelemweights";
    double preScale = 1.;
    bool normalizeWeights = false;
    // With Normalize Weights: a total weight below this takes a proportional share of the new
    // values, and Blend keeps that fraction of the existing ones.
    double threshold = 1.;
    double blend = 0.;
};

/**
 * @brief Interpolates the Source's attributes onto the elements of @p destination of the
 * Interpolate To class, at the places their number and weight attributes name. Elements whose
 * numbers fall outside the source, whose attributes are missing or whose arrays differ in length
 * keep their values, counted in @p warningMessage, as do elements whose weights sum to zero or
 * less under Normalize Weights. False with @p errorMessage set for number or weight attributes of
 * the wrong kind, an attribute whose kind differs between the inputs, or when @p aborted returns
 * true.
 **/
bool geoAttribInterpolate(GeoDetailBuilder& destination,
                          const GeoDetail& source,
                          const GeoAttribInterpolateParams& params,
                          std::string* errorMessage,
                          std::string* warningMessage,
                          const std::function<bool()>& aborted = std::function<bool()>());

class GeoAttribInterpolate
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Destination", .kind = eDataKindGeometry },
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOATTRIBINTERPOLATE,
        .label = "GeoAttribInterpolate",
        .description = "Interpolate attributes of the Source geometry onto the Destination at places the "
                       "Destination records: a primitive number and a position on that primitive, as "
                       "GeoScatter writes, or arrays of point, vertex or primitive numbers with weights. "
                       "Scattered points then follow the Source as it deforms.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoAttribInterpolate.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoAttribInterpolateParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
        // Source only lends its attributes; Destination is the geometry that gets them.
        .mainInput = 0,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoAttribInterpolate(node);
    }

    explicit GeoAttribInterpolate(NodePtr node);

    virtual ~GeoAttribInterpolate();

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

    GeoAttribInterpolateParams readParams(double time,
                                          ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobChoiceWPtr _interpolateTo;
    KnobChoiceWPtr _interpolateBy;
    KnobStringWPtr _elementNumbersAttribute;
    KnobStringWPtr _weightsAttribute;
    KnobStringWPtr _pointAttributes;
    KnobStringWPtr _vertexAttributes;
    KnobStringWPtr _primitiveAttributes;
    KnobStringWPtr _detailAttributes;
    KnobBoolWPtr _matchGroups;
    KnobChoiceWPtr _computeWeights;
    KnobStringWPtr _computedNumbersAttribute;
    KnobStringWPtr _computedWeightsAttribute;
    KnobDoubleWPtr _preScale;
    KnobBoolWPtr _normalizeWeights;
    KnobDoubleWPtr _threshold;
    KnobDoubleWPtr _blend;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribInterpolate_h
