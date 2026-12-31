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

#ifndef Engine_Nodes_Geometry_GeoMaskByFeature_h
#define Engine_Nodes_Geometry_GeoMaskByFeature_h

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
#include "Engine/Nodes/Geometry/GeoMaskCommon.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NodeBackgroundJobs.h"

#define PLUGINID_NATRON_GEOMASKBYFEATURE "GeoMaskByFeature"
#define kGeoMaskByFeatureParamEnableSlope "enableSlope"
#define kGeoMaskByFeatureParamSlopeOperation "slopeOperation"
#define kGeoMaskByFeatureParamSlopeBlend "slopeBlend"
#define kGeoMaskByFeatureParamUp "up"
#define kGeoMaskByFeatureParamUseUpAttribute "useUpAttribute"
#define kGeoMaskByFeatureParamUpAttribute "upAttribute"
#define kGeoMaskByFeatureParamComputeSlopeRange "computeSlopeRange"
#define kGeoMaskByFeatureParamSlopeInputMin "slopeInputMin"
#define kGeoMaskByFeatureParamSlopeInputMax "slopeInputMax"
#define kGeoMaskByFeatureParamSlopeUseRamp "slopeUseRamp"
#define kGeoMaskByFeatureParamSlopeRemap "slopeRemap"
#define kGeoMaskByFeatureParamEnableAltitude "enableAltitude"
#define kGeoMaskByFeatureParamAltitudeOperation "altitudeOperation"
#define kGeoMaskByFeatureParamAltitudeBlend "altitudeBlend"
#define kGeoMaskByFeatureParamUseAltitudeAttribute "useAltitudeAttribute"
#define kGeoMaskByFeatureParamAltitudeAttribute "altitudeAttribute"
#define kGeoMaskByFeatureParamComputeAltitudeRange "computeAltitudeRange"
#define kGeoMaskByFeatureParamAltitudeInputMin "altitudeInputMin"
#define kGeoMaskByFeatureParamAltitudeInputMax "altitudeInputMax"
#define kGeoMaskByFeatureParamAltitudeUseRamp "altitudeUseRamp"
#define kGeoMaskByFeatureParamAltitudeRemap "altitudeRemap"

NATRON_NAMESPACE_ENTER

enum GeoMaskFeatureEnum {
    eGeoMaskFeatureSlope = 0,
    eGeoMaskFeatureAltitude,
};

struct GeoMaskFeatureSection {
    bool enable = false;
    GeoMaskOperationEnum operation = eGeoMaskOperationSet;
    double blend = 1.;
    double inputMin = 0.;
    double inputMax = 1.;
    // Empty when Use Ramp is off.
    std::function<double(double)> remap;
    // Slope: the per-point up vector attribute; Altitude: the per-point height attribute.
    bool useAttribute = false;
    std::string attribute;
};

struct GeoMaskByFeatureParams {
    std::string attribute = kGeoMaskDefaultAttribute;
    GeoMaskFeatureSection slope;
    std::array<double, 3> up = { 0., 1., 0. };
    GeoMaskFeatureSection altitude;
};

/**
 * @brief @p value fitted from [@p inputMin, @p inputMax] to 0..1 and clamped there. Equal ends give
 * a hard step: 1 from @p inputMin up, 0 below.
 **/
double geoMaskFeatureFit(double value,
                         double inputMin,
                         double inputMax);

/**
 * @brief The raw feature value of every point of @p detail, indexed by point offset: dot(N, up)
 * with both normalised for Slope, P.y or the attribute's first component for Altitude. Point
 * normals are computed when the detail has no point N. NaN where a value is undefined, such as a
 * zero normal. Fails when a chosen attribute is missing or not numeric.
 **/
bool geoMaskFeatureValues(const GeoDetail& detail,
                          GeoMaskFeatureEnum feature,
                          const GeoMaskByFeatureParams& params,
                          std::vector<double>* values,
                          std::string* error);

/**
 * @brief The lowest and highest finite feature value over the points set in @p points (every point
 * when it is empty). False, with *error set, when there is none.
 **/
bool geoMaskFeatureRange(const GeoDetail& detail,
                         GeoMaskFeatureEnum feature,
                         const GeoMaskByFeatureParams& params,
                         const GeoElementMask& points,
                         std::array<double, 2>* range,
                         std::string* error);

/**
 * @brief Writes the mask over the points set in @p points: Slope then Altitude, each enabled one
 * fitted, remapped, then combined with the attribute by its own Operation and Blend.
 **/
bool geoMaskByFeatureApply(GeoDetailBuilder& builder,
                           const GeoElementMask& points,
                           const GeoMaskByFeatureParams& params,
                           std::string* error);

/**
 * @brief Masks points by the slope of the surface under them and by their altitude.
 **/
class GeoMaskByFeature
    : public NativeEffectBase,
      public GeoMaskDisplayNode {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOMASKBYFEATURE,
        .label = "GeoMaskByFeature",
        .description = "Writes a 0 to 1 point mask from the slope of the surface against an up "
                       "direction and from the altitude of each point, each fitted from an input "
                       "range and combined in turn.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoMaskByFeature.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoMaskParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoMaskByFeature(node);
    }

    explicit GeoMaskByFeature(NodePtr node);

    virtual ~GeoMaskByFeature();

    virtual void setMaskDisplayActive(bool active) OVERRIDE FINAL;
    virtual bool isMaskDisplayActive() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief The range Compute Range sets for @p feature: the input evaluated at @p time, over the
     * points the Group selects. Any thread.
     **/
    bool computeRange(GeoMaskFeatureEnum feature,
                      double time,
                      std::array<double, 2>* range,
                      std::string* error) const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual GeoDetailConstPtr getViewerDisplayDetail(const GeoDetailConstPtr& output) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual U64 getViewerDisplayRevision() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    struct SectionKnobs {
        KnobBoolWPtr enable;
        KnobChoiceWPtr operation;
        KnobDoubleWPtr blend;
        KnobBoolWPtr useAttribute;
        KnobStringWPtr attribute;
        KnobButtonWPtr computeRange;
        KnobDoubleWPtr inputMin;
        KnobDoubleWPtr inputMax;
        KnobBoolWPtr useRamp;
        KnobParametricWPtr remap;
    };

    GeoMaskByFeatureParams readParams(double time,
                                      ViewSpec view) const;
    static void readSection(const SectionKnobs& knobs,
                            double time,
                            ViewSpec view,
                            GeoMaskFeatureSection* section);
    void updateEnabled();
    void startComputeRange(GeoMaskFeatureEnum feature);

    GeoGroupKnobs _group;
    KnobStringWPtr _attribute;
    SectionKnobs _slope;
    KnobDoubleWPtr _up;
    SectionKnobs _altitude;
    GeoMaskDisplayState _display;
    NodeBackgroundJobs _jobs { this };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoMaskByFeature_h
