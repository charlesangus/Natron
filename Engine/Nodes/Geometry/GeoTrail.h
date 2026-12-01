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

#ifndef Engine_Nodes_Geometry_GeoTrail_h
#define Engine_Nodes_Geometry_GeoTrail_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOTRAIL "GeoTrail"

#define kGeoTrailParamResultType "resultType"
#define kGeoTrailParamTrailLength "trailLength"
#define kGeoTrailParamTrailIncrement "trailIncrement"
#define kGeoTrailParamEvaluateWithinFrameRange "evaluateWithinFrameRange"
#define kGeoTrailParamVelocityScale "velocityScale"
#define kGeoTrailParamVelocityApproximation "velocityApproximation"
#define kGeoTrailParamVelocityAttribute "velocityAttribute"
#define kGeoTrailParamComputeAcceleration "computeAcceleration"
#define kGeoTrailParamAccelerationAttribute "accelerationAttribute"
#define kGeoTrailParamComputeAngularVelocity "computeAngularVelocity"
#define kGeoTrailParamMatchByAttribute "matchByAttribute"
#define kGeoTrailParamAttributeToMatch "attributeToMatch"

// The point attribute numbering the copies of Preserve Original and Connect as Polylines.
#define kGeoTrailFrameAttr "trailframe"
// The angular velocity point attribute Compute Angular Velocity writes.
#define kGeoTrailAngularVelocityAttr "w"

NATRON_NAMESPACE_ENTER

enum GeoTrailResultEnum {
    eGeoTrailResultPreserveOriginal = 0,
    eGeoTrailResultConnectAsPolylines,
    eGeoTrailResultComputeVelocity,
};

enum GeoTrailVelocityApproximationEnum {
    eGeoTrailVelocityBackward = 0,
    eGeoTrailVelocityCentral,
    eGeoTrailVelocityForward,
};

struct GeoTrailParams {
    GeoTrailResultEnum resultType = eGeoTrailResultPreserveOriginal;
    // Copies at earlier frames, besides the current frame's.
    int trailLength = 10;
    // Frames between successive copies.
    int trailIncrement = 1;
    // Clamps every frame read to [firstFrame, lastFrame], the project frame range.
    bool evaluateWithinFrameRange = false;
    double firstFrame = 1.;
    double lastFrame = 100.;
    double velocityScale = 1.;
    GeoTrailVelocityApproximationEnum velocityApproximation = eGeoTrailVelocityCentral;
    std::string velocityAttribute = "v";
    bool computeAcceleration = false;
    std::string accelerationAttribute = "accel";
    bool computeAngularVelocity = false;
    // Matches points across frames by this integer or string point attribute when the current
    // frame has it, by point number otherwise.
    bool matchByAttribute = true;
    std::string attributeToMatch = "id";
};

/** @brief The input geometry by frame. */
typedef std::map<double, GeoDetailConstPtr> GeoTrailInputs;

/** @brief Every frame geoTrail() reads at @p time, ascending, each once. */
std::vector<double> geoTrailFrames(const GeoTrailParams& params,
                                   double time);

/**
 * @brief Builds the trail at @p time from the input at every frame geoTrailFrames() lists.
 *
 * Compute Velocity writes the velocity attribute (float vector, units per second at
 * @p framesPerSecond, times the velocity scale) on the current frame's geometry from the
 * backward, central or forward difference of matched point positions; optionally the
 * acceleration (central difference only, zero otherwise) and the angular velocity w, in radians
 * per second about the axis turning N, zero without N. Points without a match at a frame they
 * need get zeros, with a warning.
 *
 * Preserve Original merges the current frame's geometry with trailLength copies taken
 * trailIncrement frames apart going back, each point carrying its copy's number in trailframe,
 * 0 for the current frame. Connect as Polylines keeps those points without their primitives
 * and joins each current point's matches into one polyline, oldest first; points no polyline
 * uses are deleted.
 *
 * Fails, with *errorMessage set, for a missing input frame or an invalid attribute name.
 **/
bool geoTrail(const GeoTrailParams& params,
              double time,
              double framesPerSecond,
              const GeoTrailInputs& inputs,
              GeoDetailConstPtr* output,
              std::vector<std::string>* warnings,
              std::string* errorMessage);

/**
 * @brief Computes velocities from neighbouring frames or keeps copies of earlier frames as a trail.
 **/
class GeoTrail
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOTRAIL,
        .label = "GeoTrail",
        .description = "Compute point velocities from neighbouring frames, keep copies of earlier frames as a "
                       "trail, or connect each point's positions over earlier frames into a polyline.",
        .grouping = PLUGIN_GROUP_GEOMETRY,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoTrail(node);
    }

    explicit GeoTrail(NodePtr node);

    virtual ~GeoTrail();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool dependsOnProjectFrameRange() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    GeoTrailParams readParams(double time,
                              ViewSpec view) const;
    void updateEnabled();

    KnobChoiceWPtr _resultType;
    KnobIntWPtr _trailLength;
    KnobIntWPtr _trailIncrement;
    KnobBoolWPtr _evaluateWithinFrameRange;
    KnobDoubleWPtr _velocityScale;
    KnobChoiceWPtr _velocityApproximation;
    KnobStringWPtr _velocityAttribute;
    KnobBoolWPtr _computeAcceleration;
    KnobStringWPtr _accelerationAttribute;
    KnobBoolWPtr _computeAngularVelocity;
    KnobBoolWPtr _matchByAttribute;
    KnobStringWPtr _attributeToMatch;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoTrail_h
