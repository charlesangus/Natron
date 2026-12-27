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

#ifndef Engine_Nodes_Geometry_GeoSmooth_h
#define Engine_Nodes_Geometry_GeoSmooth_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOSMOOTH "GeoSmooth"

#define kGeoSmoothParamGroup "group"
#define kGeoSmoothParamAttribute "attribute"
#define kGeoSmoothParamMethod "method"
#define kGeoSmoothParamStrength "strength"
#define kGeoSmoothParamMu "mu"
#define kGeoSmoothParamIterations "iterations"
#define kGeoSmoothParamLockBoundary "lockBoundary"

NATRON_NAMESPACE_ENTER

enum GeoSmoothMethodEnum {
    eGeoSmoothMethodLaplacian = 0,
    eGeoSmoothMethodTaubin,
};

/** @brief What GeoSmooth does; the defaults are the knobs' defaults. */
struct GeoSmoothParams {
    // A point group pattern (see geoSelectGroupAs()); empty for every point.
    std::string group;
    // A float point attribute; P smooths the shape.
    std::string attribute = "P";
    GeoSmoothMethodEnum method = eGeoSmoothMethodTaubin;
    // Laplacian weight (lambda): how far each point moves toward the average of its neighbours per pass.
    double strength = 0.5;
    // Taubin's second, negative weight; it undoes the shrinkage of the first.
    double mu = -0.53;
    int iterations = 10;
    bool lockBoundary = false;
};

/**
 * @brief Moves each selected point toward the average of its neighbours, the points it shares an
 * edge with in a polygon or polyline. Each pass reads the values the previous pass left, so the
 * result does not depend on point order. A Taubin iteration is a pass with strength followed by
 * a pass with mu; a Laplacian iteration is the first pass alone.
 *
 * Points outside the group never move and still count as neighbours. A point with no neighbours
 * stays. Locking the boundary also fixes the points on a polygon edge only one polygon uses and
 * the ends of polylines.
 **/
class GeoSmooth
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOSMOOTH,
        .label = "GeoSmooth",
        .description = "Relax points toward the average of their neighbours, with Laplacian or "
                       "shrink-free Taubin smoothing, on the positions or on any float point attribute.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoSmooth.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoSmoothParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoSmooth(node);
    }

    explicit GeoSmooth(NodePtr node);
    virtual ~GeoSmooth();

    /** @brief False with @p error set for a malformed group pattern or a missing or non-float attribute. */
    static bool smooth(GeoDetailBuilder& builder,
                       const GeoSmoothParams& params,
                       std::string* error);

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

    void updateEnabled();

    GeoGroupKnobs _group;
    KnobStringWPtr _attribute;
    KnobChoiceWPtr _method;
    KnobDoubleWPtr _strength;
    KnobDoubleWPtr _mu;
    KnobIntWPtr _iterations;
    KnobBoolWPtr _lockBoundary;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoSmooth_h
