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

#ifndef Engine_Nodes_Geometry_GeoPointTransform_h
#define Engine_Nodes_Geometry_GeoPointTransform_h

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
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOPOINTTRANSFORM "GeoPointTransform"

#define kGeoPointTransformParamGroup "group"
#define kGeoPointTransformParamInitializeDirection "initializeDirection"
#define kGeoPointTransformParamUp "up"
#define kGeoPointTransformParamUseUpAttribute "useUpAttribute"
#define kGeoPointTransformParamUpAttribute "upAttribute"
#define kGeoPointTransformParamDirection "direction"
#define kGeoPointTransformParamTranslate "translate"
#define kGeoPointTransformParamTranslateVariance "translateVariance"
#define kGeoPointTransformParamTranslateUseRamp "translateUseRamp"
#define kGeoPointTransformParamTranslateProbability "translateProbability"
#define kGeoPointTransformParamSnapToSurface "snapToSurface"
#define kGeoPointTransformParamMaximumPoints "maximumPoints"
#define kGeoPointTransformParamMaximumDistance "maximumDistance"
#define kGeoPointTransformParamRotation "rotation"
#define kGeoPointTransformParamRotationStep "rotationStep"
#define kGeoPointTransformParamRotationVariance "rotationVariance"
#define kGeoPointTransformParamRotationUseRamp "rotationUseRamp"
#define kGeoPointTransformParamRotationProbability "rotationProbability"
#define kGeoPointTransformParamScale "scale"
#define kGeoPointTransformParamLockRatio "lockRatio"
#define kGeoPointTransformParamScaleVariance "scaleVariance"
#define kGeoPointTransformParamScaleVarianceXZY "scaleVarianceXZY"
#define kGeoPointTransformParamScaleVarianceXYZ "scaleVarianceXYZ"
#define kGeoPointTransformParamScaleUseRamp "scaleUseRamp"
#define kGeoPointTransformParamScaleProbability "scaleProbability"
#define kGeoPointTransformParamMethod "method"
#define kGeoPointTransformParamSeedAttribute "seedAttribute"
#define kGeoPointTransformParamNoiseSize "noiseSize"
#define kGeoPointTransformParamVisualizeNoise "visualizeNoise"

NATRON_NAMESPACE_ENTER

enum GeoPointTransformLockRatioEnum {
    // One random factor scales pscale.
    eGeoPointTransformLockRatioXYZ = 0,
    // One factor for X and Z, another for Y, written to scale.
    eGeoPointTransformLockRatioXZ,
    // A factor per axis, written to scale.
    eGeoPointTransformLockRatioNone,
};

enum GeoPointTransformMethodEnum {
    eGeoPointTransformMethodRandom = 0,
    eGeoPointTransformMethodNoise,
};

/** @brief What GeoPointTransform does; the defaults are the knobs' defaults. Angles are in degrees. */
struct GeoPointTransformParams {
    typedef std::function<double(double)> Ramp;

    std::string group;

    bool initializeDirection = true;
    std::array<double, 3> up = { 0., 1., 0. };
    bool useUpAttribute = false;
    std::string upAttribute = "up";
    // From -1 (minus up) through 0 (the surface normal) to 1 (up).
    double direction = 0.;

    std::array<double, 3> translate = { 0., 0., 0. };
    std::array<double, 3> translateVariance = { 0., 0., 0. };
    bool translateUseRamp = false;
    Ramp translateRamp;
    bool snapToSurface = false;
    int maximumPoints = 10;
    double maximumDistance = 1.;

    std::array<double, 3> rotation = { 0., 0., 0. };
    // 0 leaves the axis continuous.
    std::array<double, 3> rotationStep = { 0., 0., 0. };
    std::array<double, 3> rotationVariance = { 0., 0., 0. };
    bool rotationUseRamp = false;
    Ramp rotationRamp;

    double scale = 1.;
    GeoPointTransformLockRatioEnum lockRatio = eGeoPointTransformLockRatioXYZ;
    double scaleVariance = 0.;
    // XZ, then Y.
    std::array<double, 2> scaleVarianceXZY = { 0., 0. };
    std::array<double, 3> scaleVarianceXYZ = { 0., 0., 0. };
    bool scaleUseRamp = false;
    Ramp scaleRamp;

    GeoPointTransformMethodEnum method = eGeoPointTransformMethodRandom;
    std::string seedAttribute = "P";
    double noiseSize = 0.1;
    bool visualizeNoise = false;
};

/**
 * @brief Orients and randomises the points of @p params.group in place.
 *
 * Each point gets a frame: side, up (the growth axis) and forward. With initializeDirection, up
 * blends from the point's N (direction 0) to the up vector (1) or its opposite (-1), and forward
 * is world +Z made perpendicular to it (+X when they are nearly parallel); otherwise the incoming
 * up and N are kept, from orient when the point has one. Each point also gets three random 0-1
 * numbers from its seed attribute, by Random or Noise; each section maps them through its ramp
 * when it uses one.
 *
 * Translation moves P by translate + (r - 0.5) * variance along side, up and forward; with
 * snapToSurface the sideways move is followed by averaging the nearest input points, and the
 * up move is added after. Rotation turns the frame about its own X, Y then Z axes by
 * rotation + (r - 0.5) * variance, each rounded down to its step. Scale multiplies pscale by
 * scale, and by 1 + r * variance for XYZ; XZ and None multiply scale instead.
 *
 * Writes the frame to up and N, which GeoCopyToPoints reads, and removes orient, which would
 * override them, after writing the frame of every other point from it. Visualize Noise writes the
 * random numbers to Cd. Fails, with *errorMessage set, for a missing or non-numeric seed
 * attribute or a bad group. A point without N, when its normal is needed, uses up instead; @p
 * warnings then gets one line with the count.
 **/
bool geoPointTransform(GeoDetailBuilder& builder,
                       const GeoPointTransformParams& params,
                       std::string* errorMessage,
                       std::vector<std::string>* warnings = nullptr);

/**
 * @brief Orients points and randomises their position, rotation and scale, for GeoCopyToPoints.
 **/
class GeoPointTransform
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOPOINTTRANSFORM,
        .label = "GeoPointTransform",
        .description = "Orient points between the surface normal and up, and randomise their position, rotation and scale "
                       "within each point's own frame. Writes N, up, pscale and scale for GeoCopyToPoints.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoPointTransform.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoPointTransformParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoPointTransform(node);
    }

    explicit GeoPointTransform(NodePtr node);

    virtual ~GeoPointTransform();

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

    GeoGroupKnobs _group;
    KnobBoolWPtr _initializeDirection;
    KnobDoubleWPtr _up;
    KnobBoolWPtr _useUpAttribute;
    KnobStringWPtr _upAttribute;
    KnobDoubleWPtr _direction;
    KnobDoubleWPtr _translate;
    KnobDoubleWPtr _translateVariance;
    KnobBoolWPtr _translateUseRamp;
    KnobParametricWPtr _translateProbability;
    KnobBoolWPtr _snapToSurface;
    KnobIntWPtr _maximumPoints;
    KnobDoubleWPtr _maximumDistance;
    KnobDoubleWPtr _rotation;
    KnobDoubleWPtr _rotationStep;
    KnobDoubleWPtr _rotationVariance;
    KnobBoolWPtr _rotationUseRamp;
    KnobParametricWPtr _rotationProbability;
    KnobDoubleWPtr _scale;
    KnobChoiceWPtr _lockRatio;
    KnobDoubleWPtr _scaleVariance;
    KnobDoubleWPtr _scaleVarianceXZY;
    KnobDoubleWPtr _scaleVarianceXYZ;
    KnobBoolWPtr _scaleUseRamp;
    KnobParametricWPtr _scaleProbability;
    KnobChoiceWPtr _method;
    KnobStringWPtr _seedAttribute;
    KnobDoubleWPtr _noiseSize;
    KnobBoolWPtr _visualizeNoise;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoPointTransform_h
