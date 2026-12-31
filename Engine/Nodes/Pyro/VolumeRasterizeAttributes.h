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

#ifndef Engine_Nodes_Pyro_VolumeRasterizeAttributes_h
#define Engine_Nodes_Pyro_VolumeRasterizeAttributes_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroRasterize.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeKnobRepeat.h"

#define PLUGINID_NATRON_VOLUMERASTERIZEATTRIBUTES "VolumeRasterizeAttributes"

#define kVolumeRasterizeParamGroup "group"
#define kVolumeRasterizeParamAttributes "attributes"
#define kVolumeRasterizeParamUseSourceAttribute "useSourceAttribute"
#define kVolumeRasterizeParamSourceAttribute "sourceAttribute"
#define kVolumeRasterizeParamVisibleVolumes "visibleVolumes"
#define kVolumeRasterizeParamFilterGroup "filterGroup"
#define kVolumeRasterizeParamFilter "filter"
#define kVolumeRasterizeParamVoxelSize "voxelSize"
#define kVolumeRasterizeParamParticleScale "particleScale"
#define kVolumeRasterizeParamMinimumFilterSize "minimumFilterSize"
#define kVolumeRasterizeParamVelocityBlurGroup "velocityBlurGroup"
#define kVolumeRasterizeParamVelocityBlur "velocityBlur"
#define kVolumeRasterizeParamShutter "shutter"
#define kVolumeRasterizeParamShutterOffset "shutterOffset"
#define kVolumeRasterizeParamBlurSamples "blurSamples"
#define kVolumeRasterizeParamCoverageGroup "coverage"
#define kVolumeRasterizeParamCoverageAttribute "coverageAttribute"
#define kVolumeRasterizeParamCoverageScale "coverageScale"
#define kVolumeRasterizeParamNormalizeByClampedCoverage "normalizeByClampedCoverage"
#define kVolumeRasterizeParamAttributeRules "attributeRules"
#define kVolumeRasterizeRuleGroup "rule"
#define kVolumeRasterizeRuleAttributes "ruleAttributes"
#define kVolumeRasterizeRuleMethod "ruleMethod"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kVolumeRasterizeAttributesInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindGeometry, .role = InputRole::Source, .optional = true },
};

class VolumeRasterizeAttributes
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_VOLUMERASTERIZEATTRIBUTES,
        .label = "VolumeRasterizeAttributes",
        .description = "Splat point attributes into volumes, one VDB per attribute named after it: a float grid for "
                       "one component, a vector grid for three. Each point is a sphere of radius pscale (1 without "
                       "one) times Particle Scale, shaped by Filter; Velocity Blur smears it along v over the "
                       "shutter. Where points overlap, their values are averaged by coverage, accumulated, picked "
                       "at random or maximised, per Attribute Rules. The output holds only the VDB primitives.",
        .grouping = PLUGIN_GROUP_PYRO,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/VolumeRasterizeAttributes.svg",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kVolumeRasterizeAttributesInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new VolumeRasterizeAttributes(node);
    }

    explicit VolumeRasterizeAttributes(NodePtr node);

    virtual ~VolumeRasterizeAttributes();

    /** @brief The parameters the knobs give at @p time; framesPerSecond is left at its default. */
    PyroRasterizeParams readParams(double time,
                                   ViewSpec view) const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    static RepeatedBlockSpec ruleSpec();

    NativeKnobRepeat _rules;
    GeoGroupKnobs _group;
    KnobStringWPtr _attributes;
    KnobBoolWPtr _useSourceAttribute;
    KnobStringWPtr _sourceAttribute;
    KnobStringWPtr _visibleVolumes;
    KnobChoiceWPtr _filter;
    KnobDoubleWPtr _voxelSize;
    KnobDoubleWPtr _particleScale;
    KnobDoubleWPtr _minimumFilterSize;
    KnobBoolWPtr _velocityBlur;
    KnobDoubleWPtr _shutter;
    KnobDoubleWPtr _shutterOffset;
    KnobIntWPtr _blurSamples;
    KnobStringWPtr _coverageAttribute;
    KnobDoubleWPtr _coverageScale;
    KnobBoolWPtr _normalizeByClampedCoverage;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_VolumeRasterizeAttributes_h
