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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "PyroShapeForceNode.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <QString>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/Pyro/PyroNoise.h"
#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/NoiseCore.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr double kDefaultBlockSize = 0.25;
constexpr double kDefaultRoughness = 0.5;
constexpr double kDefaultPulseLength = 1.;
constexpr int kDefaultMaxOctaves = 3;
constexpr double kDefaultLacunarity = 2.;

struct ForceSpec {
    QString amountHint;
    double amountDisplayMaximum = 10.;
    bool mode = false;
    bool scale = false;
    QString scaleHint;
    double scaleDefault = 1.;
    bool blockSize = false;
    bool lacunarity = false;
    int seedDefault = 0;
    std::string thresholdFieldDefault;
    QString thresholdFieldHint;
    QString thresholdRangeHint;
    std::array<double, 2> thresholdRangeDefault = { 0., 1. };
    bool useAsRange = false;
    QString guideHint;
};

std::string
firstName(const std::string& names,
          const std::string& fallback)
{
    const std::vector<std::string> split = pyroSplitNames(names);

    return split.empty() ? fallback : split.front();
}

} // anonymous namespace

PyroShapeForceNode::PyroShapeForceNode(NodePtr node,
                                       PyroShapeForceKind force)
    : PyroMicrosolverNode(node)
    , _force(force)
{
}

PyroShapeForceNode::~PyroShapeForceNode()
{
}

void
PyroShapeForceNode::initializeKnobs()
{
    const KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());
    if (_force == PyroShapeForceKind::eShredding) {
        initializeShredKnobs(page);
    } else {
        initializeNoiseKnobs(page);
    }
}

void
PyroShapeForceNode::initializeNoiseKnobs(const KnobPagePtr& page)
{
    const QString thresholdFieldHint = tr("The scalar field that weighs the %1 voxel by voxel through Threshold Range. A field "
                                          "the solve does not hold leaves it at full strength.");
    const QString guideHint = tr("Writes the mask the %1 applies, %2, into a scalar field of the solve named after this node "
                                 "with \"_guide\" appended. The PyroSolver adds it to its output after Export Fields.");
    ForceSpec spec;
    if (_force == PyroShapeForceKind::eDisturbance) {
        const PyroDisturbanceSettings defaults;
        spec.amountHint = tr("Pushes the smoke about by noise, in world units per second squared, breaking smooth regions "
                             "into small irregular detail. 0 turns it off.");
        spec.mode = true;
        spec.scale = true;
        spec.scaleHint = tr("Continuous only: the size, in world units, of the largest noise features.");
        spec.scaleDefault = 1.;
        spec.blockSize = true;
        spec.lacunarity = true;
        spec.seedDefault = (int)defaults.noise.seed;
        spec.thresholdFieldDefault = kPyroDensityField;
        spec.thresholdFieldHint = thresholdFieldHint.arg(tr("disturbance"));
        spec.thresholdRangeHint = tr("The values of Threshold Field mapped to no and to full disturbance, clamped between; a "
                                     "first value above the second weighs low values. With both equal, values from the first "
                                     "one up give full disturbance. The default, from 0.05 down to 0, disturbs thin smoke at "
                                     "the edges and leaves dense smoke alone.");
        spec.thresholdRangeDefault = { 0.05, 0. };
        spec.guideHint = guideHint.arg(tr("disturbance")).arg(tr("the threshold weight times the control weight"));
    } else {
        const PyroTurbulenceSettings defaults;
        spec.amountHint = tr("Swirls the smoke with divergence-free curl noise, in world units per second squared. 0 turns "
                             "it off.");
        spec.scale = true;
        spec.scaleHint = tr("The size, in world units, of the largest swirls.");
        spec.scaleDefault = 0.4;
        spec.seedDefault = (int)defaults.noise.seed;
        spec.thresholdFieldDefault = kPyroDensityField;
        spec.thresholdFieldHint = thresholdFieldHint.arg(tr("turbulence"));
        spec.thresholdRangeHint = tr("With Use As Range on, the values of Threshold Field mapped to no and to full turbulence, "
                                     "clamped between. Off, turbulence is full wherever the field is above the first value "
                                     "and none elsewhere.");
        spec.thresholdRangeDefault = { 0., 1. };
        spec.useAsRange = true;
        spec.guideHint = guideHint.arg(tr("turbulence")).arg(tr("the threshold weight times the control weight"));
    }
    const bool turbulence = (_force == PyroShapeForceKind::eTurbulence);

    _amount = geoAddDoubleKnob(this, page, tr("Amount").toStdString(), kPyroShapeParamAmount, spec.amountHint.toStdString(), 0., 0.,
                               spec.amountDisplayMaximum);

    if (_force == PyroShapeForceKind::eDisturbance) {
        _rotationalForce = geoAddBoolKnob(this, page, tr("Rotational Force").toStdString(), kPyroShapeParamRotationalForce,
                                          tr("Turns the velocity toward the noise instead of pushing it, keeping its speed, so "
                                             "the smoke breaks up without speeding up. Still air stays still. With Threshold "
                                             "Field set to flame, it shreds fire.")
                                              .toStdString(),
                                          false);
    }
    if (spec.mode) {
        std::vector<ChoiceOption> modes;
        modes.push_back(ChoiceOption("continuous", tr("Continuous").toStdString(), tr("Smooth fractal noise that drifts over time.").toStdString()));
        modes.push_back(ChoiceOption("blockBased", tr("Block-Based").toStdString(),
                                     tr("Noise constant over cubes, in layers from Block Size down to finer blocks, each block "
                                        "drawing a new value once per Pulse Length.")
                                         .toStdString()));
        _mode = geoAddChoiceKnob(this, page, tr("Mode").toStdString(), kPyroShapeParamMode, tr("The kind of noise the force follows.").toStdString(),
                                 modes, (int)kPyroNoiseContinuous);
    }
    if (spec.scale) {
        _scale = geoAddDoubleKnob(this, page, tr("Scale").toStdString(), kPyroShapeParamScale, spec.scaleHint.toStdString(), spec.scaleDefault,
                                  1e-3, 5.);
    }
    if (spec.blockSize) {
        _blockSize = geoAddDoubleKnob(this, page, tr("Block Size").toStdString(), kPyroShapeParamBlockSize,
                                      tr("Block-Based only: the edge of the largest blocks, in world units. Below one voxel, one "
                                         "voxel is used, and the solver says so.")
                                          .toStdString(),
                                      kDefaultBlockSize, 1e-6, 2.);
    }
    const QString roughnessHint = spec.mode ? tr("How strong each finer octave or block layer is next to the one before: 0 "
                                                 "keeps only the first, 1 weighs them all the same.")
                                            : tr("How strong each finer octave is next to the one before: 0 keeps only the "
                                                 "first, small swirls, 1 weighs them all the same, the finest grain.");
    const QString pulseHint = spec.mode ? tr("The seconds the noise takes to change: continuous noise drifts by one noise cell, "
                                             "and block noise draws new values.")
                                        : tr("The seconds the noise takes to drift by one noise cell.");
    const QString octavesHint = spec.mode ? tr("The octaves, or block layers, from coarse to fine. Block layers smaller than a "
                                               "voxel are left out.")
                                          : tr("The octaves of noise, from coarse to fine.");
    if (turbulence) {
        _roughness = geoAddDoubleKnob(this, page, tr("Grain").toStdString(), kPyroShapeParamGrain, roughnessHint.toStdString(),
                                      kDefaultRoughness, 0., 1.);
        _attenuation = geoAddDoubleKnob(this, page, tr("Attenuation").toStdString(), kPyroShapeParamAttenuation,
                                        tr("Raises the noise the swirls are drawn from to this power, keeping its sign, before "
                                           "the curl. 1 leaves it as it is; above 1 quietens the weak swirls more than the "
                                           "strong ones; below 1 gathers the swirl into thin sheets where the noise changes sign, and "
                                           "very low values give near-discontinuous bursts there.")
                                            .toStdString(),
                                        1., 0.01, 4.);
    } else {
        _roughness = geoAddDoubleKnob(this, page, tr("Roughness").toStdString(), kPyroShapeParamRoughness, roughnessHint.toStdString(),
                                      kDefaultRoughness, 0., 1.);
    }
    _pulseLength = geoAddDoubleKnob(this, page, tr("Pulse Length").toStdString(), kPyroShapeParamPulseLength, pulseHint.toStdString(),
                                    kDefaultPulseLength, 1e-3, 5.);
    KnobIntPtr maxOctaves = geoAddKnob<KnobInt>(this, page, tr("Max Octaves").toStdString(), kPyroShapeParamMaxOctaves,
                                                octavesHint.toStdString());
    maxOctaves->setMinimum(1);
    maxOctaves->setMaximum(NoiseCore::kNoiseMaxOctaves);
    maxOctaves->setDisplayMinimum(1);
    maxOctaves->setDisplayMaximum(8);
    maxOctaves->setDefaultValue(kDefaultMaxOctaves);
    _maxOctaves = maxOctaves;
    if (spec.lacunarity) {
        _lacunarity = geoAddDoubleKnob(this, page, tr("Lacunarity").toStdString(), kPyroShapeParamLacunarity,
                                       tr("How much finer each octave or block layer is than the one before.").toStdString(),
                                       kDefaultLacunarity, 1., 4.);
    }
    KnobIntPtr seed = geoAddKnob<KnobInt>(this, page, tr("Seed").toStdString(), kPyroShapeParamSeed,
                                          tr("Picks another noise pattern of the same look. Two nodes of this type with the same "
                                             "seed draw the same noise, so give each its own seed.")
                                              .toStdString());
    seed->setMinimum(0);
    seed->setDisplayMinimum(0);
    seed->setDisplayMaximum(100);
    seed->setDefaultValue(spec.seedDefault);
    _seed = seed;

    _thresholdField = geoAddStringKnob(this, page, tr("Threshold Field").toStdString(), kPyroShapeParamThresholdField,
                                       spec.thresholdFieldHint.toStdString(), spec.thresholdFieldDefault);
    KnobDoublePtr thresholdRange = AppManager::createKnob<KnobDouble>(this, tr("Threshold Range").toStdString(), 2);
    thresholdRange->setName(kPyroShapeParamThresholdRange);
    for (int d = 0; d < 2; ++d) {
        thresholdRange->setDisplayMinimum(0., d);
        thresholdRange->setDisplayMaximum(10., d);
    }
    thresholdRange->setHintToolTip(spec.thresholdRangeHint.toStdString());
    thresholdRange->setDefaultValue(spec.thresholdRangeDefault[0], 0);
    thresholdRange->setDefaultValue(spec.thresholdRangeDefault[1], 1);
    page->addKnob(thresholdRange);
    _thresholdRange = thresholdRange;
    if (spec.useAsRange) {
        _useAsRange = geoAddBoolKnob(this, page, tr("Use As Range").toStdString(), kPyroShapeParamUseAsRange,
                                     tr("Ramps the turbulence across Threshold Range. Off, it is full wherever Threshold Field "
                                        "is above the range's first value and none elsewhere.")
                                         .toStdString(),
                                     false);
    }

    addControlFieldKnobs(page,
                         tr("Scales the force in each voxel by Control Field, mapped from Control Range and, when Remap "
                            "Control Field is on, passed through Control Ramp. Off leaves Threshold Field alone to weigh it.")
                             .toStdString(),
                         tr("The scalar field that scales the force. A field the solve does not hold leaves the force at "
                            "full strength.")
                             .toStdString(),
                         tr("The share of the force a voxel gets, by its Control Field value mapped from Control Range.").toStdString());

    addExportGuideFieldKnob(page, spec.guideHint.toStdString());
} // PyroShapeForceNode::initializeNoiseKnobs

void
PyroShapeForceNode::initializeShredKnobs(const KnobPagePtr& page)
{
    const PyroShreddingSettings defaults;
    _amount = geoAddDoubleKnob(this, page, tr("Amount").toStdString(), kPyroShapeParamAmount,
                               tr("Tears the smoke into wisps across Temperature Field: the velocity along the temperature "
                                  "gradient is stretched below Temperature Threshold and squashed above it, by this fraction "
                                  "per second for each unit of gradient up to Clip Gradient. 0 turns it off.")
                                   .toStdString(),
                               defaults.amount, 0., 10.);
    _temperatureField = geoAddStringKnob(this, page, tr("Temperature Field").toStdString(), kPyroShapeParamTemperatureField,
                                         tr("The scalar field the shredding stretches and squashes across, along its gradient. "
                                            "Where the solve does not hold it, shredding does nothing.")
                                             .toStdString(),
                                         defaults.temperatureField);
    _temperatureThreshold = geoAddDoubleKnob(this, page, tr("Temperature Threshold").toStdString(), kPyroShapeParamTemperatureThreshold,
                                             tr("The temperature where shredding turns from stretching, below it, to squashing, "
                                                "above it.")
                                                 .toStdString(),
                                             defaults.temperatureThreshold, 0., 5.);
    _thresholdWidth = geoAddDoubleKnob(this, page, tr("Threshold Width").toStdString(), kPyroShapeParamThresholdWidth,
                                       tr("The temperature span, centred on Temperature Threshold, over which the stretch blends "
                                          "into the squash. 0 switches straight from one to the other.")
                                           .toStdString(),
                                       defaults.thresholdWidth, 0., 1.);
    _squash = geoAddDoubleKnob(this, page, tr("Squash").toStdString(), kPyroShapeParamSquash,
                               tr("The strength of the squash above Temperature Threshold, times Amount.").toStdString(),
                               defaults.squash, 0., 5.);
    _stretch = geoAddDoubleKnob(this, page, tr("Stretch").toStdString(), kPyroShapeParamStretch,
                                tr("The strength of the stretch below Temperature Threshold, times Amount.").toStdString(),
                                defaults.stretch, 0., 5.);
    _clipGradient = geoAddDoubleKnob(this, page, tr("Clip Gradient").toStdString(), kPyroShapeParamClipGradient,
                                     tr("The temperature gradient, in temperature per world unit, beyond which a steeper "
                                        "gradient shreds no harder.")
                                         .toStdString(),
                                     defaults.clipGradient, 0., 10.);
    std::vector<ChoiceOption> shifts;
    shifts.push_back(ChoiceOption("off", tr("Off").toStdString(), tr("The gradient is taken from the temperature as it is.").toStdString()));
    shifts.push_back(ChoiceOption("shiftGradientOnly", tr("Shift Gradient Only").toStdString(),
                                  tr("The gradient is taken from a copy of the temperature shifted back along the velocity "
                                     "by Temp Influence Rate; the temperature itself is left alone.")
                                      .toStdString()));
    shifts.push_back(ChoiceOption("shiftTemperature", tr("Shift Temperature").toStdString(),
                                  tr("As Shift Gradient Only, and the shifted temperature replaces the temperature.").toStdString()));
    _modifyTemperature = geoAddChoiceKnob(this, page, tr("Modify Temperature").toStdString(), kPyroShapeParamModifyTemperature,
                                          tr("Lets the motion move the temperature the shredding follows, so the shredding "
                                             "runs ahead of the flow.")
                                              .toStdString(),
                                          shifts, (int)defaults.modifyTemperature);
    _tempInfluenceRate = geoAddDoubleKnob(this, page, tr("Temp Influence Rate").toStdString(), kPyroShapeParamTempInfluenceRate,
                                          tr("With Modify Temperature on, the fraction of the velocity, per second, the "
                                             "temperature is shifted back along.")
                                              .toStdString(),
                                          defaults.tempInfluenceRate, 0., 1.);

    addControlFieldKnobs(page,
                         tr("Scales the shredding in each voxel by Control Field, mapped from Control Range and, when Remap "
                            "Control Field is on, passed through Control Ramp.")
                             .toStdString(),
                         tr("The scalar field that scales the shredding. A field the solve does not hold leaves it at full "
                            "strength.")
                             .toStdString(),
                         tr("The share of the shredding a voxel gets, by its Control Field value mapped from Control Range.").toStdString());

    addExportGuideFieldKnob(page,
                            tr("Writes the mask the shredding applies, from Stretch where it stretches to minus Squash where "
                               "it squashes, times the control weight, and 0 where the temperature has no gradient, into a "
                               "scalar field of the solve named after this node with \"_guide\" appended. The PyroSolver adds "
                               "it to its output after Export Fields.")
                                .toStdString());
} // PyroShapeForceNode::initializeShredKnobs

PyroShapeSettings
PyroShapeForceNode::readSettings(double time,
                                 ViewIdx view) const
{
    PyroShapeSettings s;
    const PyroControlSettings control = readControlSettings(time, view);
    if (_force == PyroShapeForceKind::eShredding) {
        PyroShreddingSettings& shred = s.shredding;
        const auto real = [&](const KnobDoubleWPtr& knob, double fallback) {
            return std::max(0., geoKnobValueAt<double>(knob, fallback, time, view));
        };
        shred.amount = geoKnobValueAt<double>(_amount, shred.amount, time, view);
        shred.temperatureField = firstName(geoKnobValueAt<std::string>(_temperatureField, shred.temperatureField, time, view), shred.temperatureField);
        shred.temperatureThreshold = geoKnobValueAt<double>(_temperatureThreshold, shred.temperatureThreshold, time, view);
        shred.thresholdWidth = real(_thresholdWidth, shred.thresholdWidth);
        shred.squash = real(_squash, shred.squash);
        shred.stretch = real(_stretch, shred.stretch);
        shred.clipGradient = real(_clipGradient, shred.clipGradient);
        const int shift = geoKnobValueAt<int>(_modifyTemperature, (int)shred.modifyTemperature, time, view);
        shred.modifyTemperature = (shift == (int)PyroShredTemperatureShift::eShiftGradientOnly) ? PyroShredTemperatureShift::eShiftGradientOnly
            : (shift == (int)PyroShredTemperatureShift::eShiftTemperature)                      ? PyroShredTemperatureShift::eShiftTemperature
                                                                                                : PyroShredTemperatureShift::eOff;
        shred.tempInfluenceRate = real(_tempInfluenceRate, shred.tempInfluenceRate);
        shred.control = control;

        return s;
    }

    double* amount = nullptr;
    PyroNoiseSettings* noise = nullptr;
    std::string* thresholdField = nullptr;
    std::array<double, 2>* range = nullptr;
    if (_force == PyroShapeForceKind::eDisturbance) {
        amount = &s.disturbance.amount;
        noise = &s.disturbance.noise;
        thresholdField = &s.disturbance.thresholdField;
        range = &s.disturbance.thresholdRange;
        s.disturbance.rotational = geoKnobValueAt<bool>(_rotationalForce, s.disturbance.rotational, time, view);
        s.disturbance.control = control;
    } else {
        amount = &s.turbulence.amount;
        noise = &s.turbulence.noise;
        thresholdField = &s.turbulence.thresholdField;
        range = &s.turbulence.influenceRange;
        s.turbulence.useAsRange = geoKnobValueAt<bool>(_useAsRange, s.turbulence.useAsRange, time, view);
        s.turbulence.control = control;
    }

    *amount = geoKnobValueAt<double>(_amount, *amount, time, view);
    const auto real = [&](const KnobDoubleWPtr& knob, float fallback) {
        return (float)geoKnobValueAt<double>(knob, (double)fallback, time, view);
    };
    if (_mode.lock()) {
        const int mode = geoKnobValueAt<int>(_mode, (int)noise->mode, time, view);
        noise->mode = (mode == (int)kPyroNoiseBlockBased) ? kPyroNoiseBlockBased : kPyroNoiseContinuous;
    }
    noise->seed = (std::uint32_t)std::max(0, geoKnobValueAt<int>(_seed, (int)noise->seed, time, view));
    noise->octaves = std::clamp(geoKnobValueAt<int>(_maxOctaves, noise->octaves, time, view), 1, NoiseCore::kNoiseMaxOctaves);
    noise->roughness = std::max(0.f, real(_roughness, noise->roughness));
    noise->lacunarity = std::max(1.f, real(_lacunarity, noise->lacunarity));
    noise->pulseLength = std::max(1e-3f, real(_pulseLength, noise->pulseLength));
    noise->scale = std::max(1e-3f, real(_scale, noise->scale));
    noise->blockSize = std::max(1e-6f, real(_blockSize, noise->blockSize));
    noise->attenuation = std::max(0.01f, real(_attenuation, noise->attenuation));

    *thresholdField = firstName(geoKnobValueAt<std::string>(_thresholdField, *thresholdField, time, view), *thresholdField);
    (*range)[0] = geoKnobValueAt<double>(_thresholdRange, (*range)[0], time, view, 0);
    (*range)[1] = geoKnobValueAt<double>(_thresholdRange, (*range)[1], time, view, 1);

    return s;
} // PyroShapeForceNode::readSettings

PyroMicrosolverStepConstPtr
PyroShapeForceNode::makeStep(double substepTime,
                             ViewIdx view,
                             const PyroMicrosolverInputs& inputs) const
{
    std::string guideField = guideFieldAt(substepTime, view);
    const PyroShapeSettings s = readSettings(substepTime, view);
    switch (_force) {
    case PyroShapeForceKind::eDisturbance:
        return std::make_shared<PyroDisturbanceStep>(s.disturbance, inputs.clock, std::move(guideField));
    case PyroShapeForceKind::eTurbulence:
        return std::make_shared<PyroTurbulenceStep>(s.turbulence, inputs.clock, std::move(guideField));
    case PyroShapeForceKind::eShredding:
        return std::make_shared<PyroShreddingStep>(s.shredding, inputs.clock, std::move(guideField));
    }

    return PyroMicrosolverStepConstPtr();
}

void
PyroShapeForceNode::refreshEnabledKnobs()
{
    const KnobChoicePtr mode = _mode.lock();
    const bool blocks = mode && (mode->getValue() == (int)kPyroNoiseBlockBased);
    setKnobEnabled(_scale, !blocks);
    setKnobEnabled(_blockSize, blocks);
    const KnobChoicePtr shift = _modifyTemperature.lock();
    setKnobEnabled(_tempInfluenceRate, shift && (shift->getValue() != (int)PyroShredTemperatureShift::eOff));
    refreshControlKnobs();
}

bool
PyroShapeForceNode::knobChanged(KnobI* k,
                                ValueChangedReasonEnum /*reason*/,
                                ViewSpec /*view*/,
                                double /*time*/,
                                bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr mode = _mode.lock();
    const KnobChoicePtr shift = _modifyTemperature.lock();
    if ((mode && (k == mode.get())) || (shift && (k == shift.get()))) {
        refreshEnabledKnobs();

        return true;
    }

    return controlKnobChanged(k);
}

void
PyroShapeForceNode::onKnobsLoaded()
{
    refreshEnabledKnobs();
}

// A new node loads no knobs, so its enabled states come from the defaults here.
void
PyroShapeForceNode::onEffectCreated(bool /*mayCreateFileDialog*/,
                                    const CreateNodeArgs& /*args*/)
{
    refreshEnabledKnobs();
}

NATRON_NAMESPACE_EXIT
