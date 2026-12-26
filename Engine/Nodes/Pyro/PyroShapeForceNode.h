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

#ifndef Engine_Nodes_Pyro_PyroShapeForceNode_h
#define Engine_Nodes_Pyro_PyroShapeForceNode_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroShape.h"
#include "Engine/Nodes/Pyro/PyroMicrosolverNode.h"

#define kPyroShapeParamAmount "amount"
#define kPyroShapeParamMode "mode"
#define kPyroShapeParamScale "scale"
#define kPyroShapeParamBlockSize "blockSize"
#define kPyroShapeParamRoughness "roughness"
#define kPyroShapeParamGrain "grain"
#define kPyroShapeParamAttenuation "attenuation"
#define kPyroShapeParamRotationalForce "rotationalForce"
#define kPyroShapeParamPulseLength "pulseLength"
#define kPyroShapeParamMaxOctaves "maxOctaves"
#define kPyroShapeParamLacunarity "lacunarity"
#define kPyroShapeParamSeed "seed"
#define kPyroShapeParamThresholdField "thresholdField"
#define kPyroShapeParamThresholdRange "thresholdRange"
#define kPyroShapeParamUseAsRange "useAsRange"
#define kPyroShapeParamTemperatureField "temperatureField"
#define kPyroShapeParamTemperatureThreshold "temperatureThreshold"
#define kPyroShapeParamThresholdWidth "thresholdWidth"
#define kPyroShapeParamSquash "squash"
#define kPyroShapeParamStretch "stretch"
#define kPyroShapeParamClipGradient "clipGradient"
#define kPyroShapeParamModifyTemperature "modifyTemperature"
#define kPyroShapeParamTempInfluenceRate "tempInfluenceRate"
#define kPyroShapeParamUseControlField kPyroMicrosolverParamUseControlField
#define kPyroShapeParamControlField kPyroMicrosolverParamControlField
#define kPyroShapeParamControlRange kPyroMicrosolverParamControlRange
#define kPyroShapeParamComputeControlRange kPyroMicrosolverParamComputeControlRange
#define kPyroShapeParamRemapControlField kPyroMicrosolverParamRemapControlField
#define kPyroShapeParamControlRamp kPyroMicrosolverParamControlRamp
#define kPyroShapeParamExportGuideField kPyroMicrosolverParamExportGuideField

NATRON_NAMESPACE_ENTER

/**
 * @brief The base of PyroDisturb, PyroTurbulence and PyroShred: the knobs of one shaping force and
 * the step that applies it. Each force has only the controls it reads; PyroShred has no noise.
 **/
class PyroShapeForceNode
    : public PyroMicrosolverNode {
public:
    virtual PyroMicrosolverStepConstPtr makeStep(double substepTime,
                                                 ViewIdx view,
                                                 const PyroMicrosolverInputs& inputs) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    PyroShapeForceKind force() const { return _force; }

    /** @brief The settings the knobs hold at @p time, in the member of force(); the others keep their defaults. */
    PyroShapeSettings readSettings(double time,
                                   ViewIdx view) const WARN_UNUSED_RETURN;

protected:
    PyroShapeForceNode(NodePtr node,
                       PyroShapeForceKind force);

    virtual ~PyroShapeForceNode();

private:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE FINAL;

    void refreshEnabledKnobs();

    void initializeNoiseKnobs(const KnobPagePtr& page);

    void initializeShredKnobs(const KnobPagePtr& page);

    PyroShapeForceKind _force;
    KnobDoubleWPtr _amount;
    KnobBoolWPtr _rotationalForce;
    KnobChoiceWPtr _mode;
    KnobDoubleWPtr _scale;
    KnobDoubleWPtr _blockSize;
    // Grain on PyroTurbulence.
    KnobDoubleWPtr _roughness;
    KnobDoubleWPtr _attenuation;
    KnobDoubleWPtr _pulseLength;
    KnobIntWPtr _maxOctaves;
    KnobDoubleWPtr _lacunarity;
    KnobIntWPtr _seed;
    KnobStringWPtr _thresholdField;
    KnobDoubleWPtr _thresholdRange;
    KnobBoolWPtr _useAsRange;
    KnobStringWPtr _temperatureField;
    KnobDoubleWPtr _temperatureThreshold;
    KnobDoubleWPtr _thresholdWidth;
    KnobDoubleWPtr _squash;
    KnobDoubleWPtr _stretch;
    KnobDoubleWPtr _clipGradient;
    KnobChoiceWPtr _modifyTemperature;
    KnobDoubleWPtr _tempInfluenceRate;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroShapeForceNode_h
