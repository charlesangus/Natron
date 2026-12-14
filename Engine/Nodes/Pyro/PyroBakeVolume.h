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

#ifndef Engine_Nodes_Pyro_PyroBakeVolume_h
#define Engine_Nodes_Pyro_PyroBakeVolume_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <mutex>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroBake.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_PYROBAKEVOLUME "PyroBakeVolume"

#define kPyroBakeParamInitialize "initialize"
#define kPyroBakeParamAssignMaterial "assignMaterial"
#define kPyroBakeParamEnableMaxVisResolution "enableMaxVisResolution"
#define kPyroBakeParamMaxVisResolution "maxVisResolution"

#define kPyroBakeParamEnableSmoke "enableSmoke"
#define kPyroBakeParamDensityScale "densityScale"
#define kPyroBakeParamSmokeColor "smokeColor"
#define kPyroBakeParamSmokeColorMode "smokeColorMode"
#define kPyroBakeParamDensityRange "densityRange"
#define kPyroBakeParamComputeDensityRange "computeDensityRange"
#define kPyroBakeParamSmokeColorRamp "smokeColorRamp"
#define kPyroBakeParamShadowColor "shadowColor"
#define kPyroBakeParamShadowDensity "shadowDensity"
#define kPyroBakeParamAmbientShadowScale "ambientShadowScale"

#define kPyroBakeParamEnableScatter "enableScatter"
#define kPyroBakeParamHotCoreScale "hotCoreScale"

#define kPyroBakeParamBlurScatter "blurScatter"
#define kPyroBakeParamUseBlurSteps "useBlurSteps"
#define kPyroBakeParamNumberOfBlurSteps "numberOfBlurSteps"
#define kPyroBakeParamBlurStepFalloff "blurStepFalloff"
#define kPyroBakeParamUseWorldSpaceRadiusUnits "useWorldSpaceRadiusUnits"
#define kPyroBakeParamFilterVoxelRadius "filterVoxelRadius"
#define kPyroBakeParamFilterRadius "filterRadius"
#define kPyroBakeParamBlurIterations "blurIterations"
#define kPyroBakeParamDownsample "downsample"

#define kPyroBakeParamEnableFire "enableFire"
#define kPyroBakeParamEnableSecondFire "enableSecondFire"

#define kPyroBakeParamSmokeVolume "smokeVolume"
#define kPyroBakeParamDiffuseVolume "diffuseVolume"
#define kPyroBakeParamSmokeColorVolume "smokeColorVolume"
#define kPyroBakeParamScatterSourceVolume "scatterSourceVolume"
#define kPyroBakeParamScatterVolume "scatterVolume"
#define kPyroBakeParamScatterMaskVolume "scatterMaskVolume"
#define kPyroBakeParamFireIntensityVolume "fireIntensityVolume"
#define kPyroBakeParamFireColorVolume "fireColorVolume"
#define kPyroBakeParamFireMaskVolume "fireMaskVolume"
#define kPyroBakeParamSecondFireIntensityVolume "secondFireIntensityVolume"
#define kPyroBakeParamSecondFireColorVolume "secondFireColorVolume"
#define kPyroBakeParamEmissionVolume "emissionVolume"
#define kPyroBakeParamBakeEmissionVolume "bakeEmissionVolume"
#define kPyroBakeParamBakeFireDensity "bakeFireDensity"
#define kPyroBakeParamFireDensityScale "fireDensityScale"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kPyroBakeVolumeInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindGeometry, .role = InputRole::Source, .optional = false },
};

class PyroBakeVolume
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PYROBAKEVOLUME,
        .label = "PyroBakeVolume",
        .description = "Bakes the look of a pyro simulation into render-ready volumes. Smoke density is scaled and "
                       "coloured into the smoke colour volume; a scatter volume is made from a source field's colour, "
                       "blurred so the fire's light seems to spread through the smoke; fire and a second fire are "
                       "coloured from ramps or a blackbody and summed with the scatter into the emission volume. "
                       "Every volume read and written is named on the Bindings page; written volumes replace the "
                       "input's volumes of the same name, and the rest of the input passes through.",
        .grouping = PLUGIN_GROUP_VDB_PYRO,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kPyroBakeVolumeInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroBakeVolume(node);
    }

    explicit PyroBakeVolume(NodePtr node);

    virtual ~PyroBakeVolume();

    /** @brief The bake parameters the knobs give at @p time. */
    PyroBakeParams readParams(double time,
                              ViewSpec view) const;

private:
    struct MaskKnobs {
        KnobBoolWPtr enable;
        KnobDoubleWPtr center;
        KnobDoubleWPtr width;
        KnobBoolWPtr useRamp;
        KnobParametricWPtr ramp;
    };

    struct BlackbodyKnobs {
        KnobDoubleWPtr temperatureScale;
        KnobDoubleWPtr temperatureAt0;
        KnobDoubleWPtr temperatureAt1;
        KnobBoolWPtr toneMapping;
        KnobDoubleWPtr adaptation;
        KnobDoubleWPtr burn;
    };

    struct FireKnobs {
        KnobBoolWPtr enable;
        KnobDoubleWPtr intensityScale;
        KnobChoiceWPtr intensityMode;
        KnobDoubleWPtr sourceRange;
        KnobButtonWPtr computeSourceRange;
        KnobParametricWPtr intensityRamp;
        KnobChoiceWPtr colorMode;
        KnobDoubleWPtr colorRange;
        KnobButtonWPtr computeColorRange;
        KnobParametricWPtr colorRamp;
        BlackbodyKnobs blackbody;
        MaskKnobs mask;
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void initializeGeneralKnobs(const KnobPagePtr& page);
    void initializeSmokeKnobs(const KnobPagePtr& page);
    void initializeScatterKnobs(const KnobPagePtr& page);
    void initializeFireKnobs(const KnobPagePtr& page,
                             const char* prefix,
                             bool withMask,
                             FireKnobs* knobs);
    void initializeBindingKnobs(const KnobPagePtr& page);
    void addBlackbodyKnobs(const KnobPagePtr& page,
                           const char* prefix,
                           BlackbodyKnobs* knobs);
    void addMaskKnobs(const KnobPagePtr& page,
                      const char* prefix,
                      MaskKnobs* knobs);
    void applyInitialize(int preset);
    bool computeRange(KnobI* button);

    PyroBakeBlackbody readBlackbody(const BlackbodyKnobs& knobs,
                                    double time,
                                    ViewSpec view) const;
    PyroBakeMask readMask(const MaskKnobs& knobs,
                          double time,
                          ViewSpec view) const;
    PyroBakeFire readFire(const FireKnobs& knobs,
                          double time,
                          ViewSpec view) const;

    KnobChoiceWPtr _initialize;
    KnobBoolWPtr _assignMaterial;
    KnobBoolWPtr _enableMaxVisResolution;
    KnobIntWPtr _maxVisResolution;

    KnobBoolWPtr _enableSmoke;
    KnobDoubleWPtr _densityScale;
    KnobColorWPtr _smokeColor;
    KnobChoiceWPtr _smokeColorMode;
    KnobDoubleWPtr _densityRange;
    KnobButtonWPtr _computeDensityRange;
    KnobParametricWPtr _smokeColorRamp;
    KnobColorWPtr _shadowColor;
    KnobDoubleWPtr _shadowDensity;
    KnobDoubleWPtr _ambientShadowScale;

    KnobBoolWPtr _enableScatter;
    KnobDoubleWPtr _scatterIntensityScale;
    KnobDoubleWPtr _hotCoreScale;
    KnobChoiceWPtr _scatterColorMode;
    KnobDoubleWPtr _scatterSourceRange;
    KnobButtonWPtr _computeScatterSourceRange;
    KnobParametricWPtr _scatterColorRamp;
    BlackbodyKnobs _scatterBlackbody;

    KnobBoolWPtr _blurScatter;
    KnobBoolWPtr _useBlurSteps;
    KnobIntWPtr _numberOfBlurSteps;
    KnobDoubleWPtr _blurStepFalloff;
    KnobBoolWPtr _useWorldSpaceRadiusUnits;
    KnobDoubleWPtr _filterVoxelRadius;
    KnobDoubleWPtr _filterRadius;
    KnobIntWPtr _blurIterations;
    KnobIntWPtr _downsample;

    MaskKnobs _scatterMask;
    FireKnobs _fire;
    FireKnobs _secondFire;

    KnobStringWPtr _smokeVolume;
    KnobStringWPtr _diffuseVolume;
    KnobStringWPtr _smokeColorVolume;
    KnobStringWPtr _scatterSourceVolume;
    KnobStringWPtr _scatterVolume;
    KnobStringWPtr _scatterMaskVolume;
    KnobStringWPtr _fireIntensityVolume;
    KnobStringWPtr _fireColorVolume;
    KnobStringWPtr _fireMaskVolume;
    KnobStringWPtr _secondFireIntensityVolume;
    KnobStringWPtr _secondFireColorVolume;
    KnobStringWPtr _emissionVolume;
    KnobBoolWPtr _bakeEmissionVolume;
    KnobBoolWPtr _bakeFireDensity;
    KnobDoubleWPtr _fireDensityScale;

    // The last input rendered, which the Compute Range buttons read.
    mutable std::mutex _lastInputMutex;
    GeoDetailConstPtr _lastInput;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroBakeVolume_h
