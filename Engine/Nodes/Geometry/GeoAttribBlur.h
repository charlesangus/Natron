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

#ifndef Engine_Nodes_Geometry_GeoAttribBlur_h
#define Engine_Nodes_Geometry_GeoAttribBlur_h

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

#define PLUGINID_NATRON_GEOATTRIBBLUR "GeoAttribBlur"

#define kGeoAttribBlurParamGroup "group"
#define kGeoAttribBlurParamAttributes "attributes"
#define kGeoAttribBlurParamMode "mode"
#define kGeoAttribBlurParamIterations "iterations"
#define kGeoAttribBlurParamStepSize "stepSize"
#define kGeoAttribBlurParamProximityRadius "proximityRadius"
#define kGeoAttribBlurParamMaxPoints "maxPoints"
#define kGeoAttribBlurParamPinBorderPoints "pinBorderPoints"
#define kGeoAttribBlurParamWeighting "weighting"

NATRON_NAMESPACE_ENTER

enum GeoAttribBlurModeEnum {
    eGeoAttribBlurConnectivity = 0,
    eGeoAttribBlurProximity,
};

enum GeoAttribBlurWeightingEnum {
    eGeoAttribBlurUniform = 0,
    eGeoAttribBlurEdgeLength,
};

struct GeoAttribBlurParams {
    // Point group pattern (see geoSelectGroupAs()): the points that are smoothed. Empty
    // selects every point; the others still count as neighbours.
    std::string group;
    // Point attribute name patterns (space-separated globs, ^ to leave out).
    std::string attributes = "Cd";
    GeoAttribBlurModeEnum mode = eGeoAttribBlurConnectivity;
    int iterations = 1;
    // The fraction of the way to the neighbours' average that one iteration moves, in [0, 1].
    double stepSize = 0.5;
    double proximityRadius = 1.;
    int maxPoints = 8;
    // Points on the open border of the polygons (and the ends of open polylines) keep their values.
    bool pinBorderPoints = false;
    // Edge Length weights a neighbour by the inverse of its distance.
    GeoAttribBlurWeightingEnum weighting = eGeoAttribBlurUniform;
};

/**
 * @brief Smooths point attributes over each point's neighbours, iterating. Connectivity mode
 * takes the neighbours from the edges of the polygons and polylines and moves every point by
 * stepSize * sum(w_ij * (x_j - x_i)) / W, with the symmetric edge weights w_ij and W the largest
 * weighted degree of any point. The same weight on both ends of every edge makes the sum of the
 * attribute over all points an invariant, as long as no point is pinned or left out of the group.
 * Proximity mode takes the points within the radius (at most maxPoints, nearest first) and moves
 * towards their weighted average; the neighbourhoods are not mutual, so the sum is not kept.
 * Results do not depend on the thread count.
 *
 * Fails, with *errorMessage set, for a malformed group pattern, when no point attribute matches
 * or when one that does holds text or arrays, naming it.
 **/
bool geoAttribBlur(GeoDetailBuilder& detail,
                   const GeoAttribBlurParams& params,
                   std::string* errorMessage);

/**
 * @brief Smooths point attributes over the geometry's connectivity or over nearby points.
 **/
class GeoAttribBlur
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOATTRIBBLUR,
        .label = "GeoAttribBlur",
        .description = "Smooth point attributes by averaging each point with its neighbours, over "
                       "several iterations. Neighbours come from the polygon edges, or from the "
                       "points within a radius.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoAttribBlur.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoAttribBlurParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoAttribBlur(node);
    }

    explicit GeoAttribBlur(NodePtr node);

    virtual ~GeoAttribBlur();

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

    GeoAttribBlurParams readParams(double time,
                                   ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobStringWPtr _attributes;
    KnobChoiceWPtr _mode;
    KnobIntWPtr _iterations;
    KnobDoubleWPtr _stepSize;
    KnobDoubleWPtr _proximityRadius;
    KnobIntWPtr _maxPoints;
    KnobBoolWPtr _pinBorderPoints;
    KnobChoiceWPtr _weighting;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribBlur_h
