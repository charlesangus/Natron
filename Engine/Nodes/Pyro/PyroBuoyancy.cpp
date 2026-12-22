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

#include "PyroBuoyancy.h"

#include <cstddef>
#include <memory>
#include <unordered_set>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Image/CurveSnapshot.h"
#include "Engine/Nodes/Loop/LoopBegin.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"

NATRON_NAMESPACE_ENTER

namespace {

template <typename KnobT>
void
setKnobEnabled(const std::weak_ptr<KnobT>& knob,
               bool enabled)
{
    if (const std::shared_ptr<KnobT> locked = knob.lock()) {
        locked->setAllDimensionsEnabled(enabled);
    }
}

// The PyroSolvers @p node's chain reaches, through Dots, merges, other microsolvers and groups. A
// microsolver's output takes network inputs only, so the walk stays within Forces chains.
std::vector<std::shared_ptr<PyroSolver>>
solversDownstreamOf(const NodePtr& node)
{
    std::vector<std::shared_ptr<PyroSolver>> solvers;
    std::unordered_set<const Node*> visited;
    NodesList toVisit;
    node->getOutputsWithGroupRedirection(toVisit);
    while (!toVisit.empty()) {
        const NodePtr output = toVisit.front();
        toVisit.pop_front();
        if (!output || !visited.insert(output.get()).second) {
            continue;
        }
        if (const std::shared_ptr<PyroSolver> solver = std::dynamic_pointer_cast<PyroSolver>(output->getEffectInstance())) {
            solvers.push_back(solver);
            continue;
        }
        output->getOutputsWithGroupRedirection(toVisit);
    }

    return solvers;
}

} // anonymous namespace

PyroBuoyancy::PyroBuoyancy(NodePtr node)
    : PyroMicrosolverNode(node)
{
}

PyroBuoyancy::~PyroBuoyancy()
{
}

const NodeSpec*
PyroBuoyancy::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PyroBuoyancy::initializeKnobs()
{
    const PyroBuoyancySettings defaults;
    const KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _buoyancyScale = geoAddDoubleKnob(this, page, tr("Buoyancy Scale").toStdString(), kPyroBuoyancyParamBuoyancyScale,
                                      tr("Scales the lift of hot smoke. A temperature field value T stands for Ambient Temp + "
                                         "T * (Reference Temp - Ambient Temp), and lifts against gravity by Buoyancy Scale * "
                                         "Gravity Acceleration * T * (Reference Temp - Ambient Temp) / Ambient Temp.")
                                          .toStdString(),
                                      defaults.buoyancyScale, 0., 10.);
    _ambientTemp = geoAddDoubleKnob(this, page, tr("Ambient Temp").toStdString(), kPyroBuoyancyParamAmbientTemp,
                                    tr("The temperature of the surrounding air, in kelvin: a temperature field value of 0.").toStdString(),
                                    defaults.ambientTemperature, 1e-3, 1000.);
    _referenceTemp = geoAddDoubleKnob(this, page, tr("Reference Temp").toStdString(), kPyroBuoyancyParamReferenceTemp,
                                      tr("The temperature, in kelvin, a temperature field value of 1 stands for.").toStdString(),
                                      defaults.referenceTemperature, 0., 2000.);
    _gravityAcceleration = geoAddDoubleKnob(this, page, tr("Gravity Acceleration").toStdString(), kPyroBuoyancyParamGravityAcceleration,
                                            tr("The strength of gravity, in world units per second squared.").toStdString(),
                                            defaults.gravityAcceleration, 0., 20.);

    KnobDoublePtr direction = AppManager::createKnob<KnobDouble>(this, tr("Gravity Direction").toStdString(), 3);
    direction->setName(kPyroBuoyancyParamGravityDirection);
    direction->setHintToolTip(tr("The direction gravity pulls in; buoyancy lifts the other way. Its length does not matter.").toStdString());
    for (int d = 0; d < 3; ++d) {
        direction->setDefaultValue(defaults.gravityDirection[static_cast<std::size_t>(d)], d);
    }
    page->addKnob(direction);
    _gravityDirection = direction;

    _enableDensityInfluencesGravity = geoAddBoolKnob(this, page, tr("Enable Density Influences Gravity").toStdString(),
                                                     kPyroBuoyancyParamEnableDensityInfluencesGravity,
                                                     tr("Makes dense smoke fall: gravity pulls each voxel by Gravity Scale * "
                                                        "Gravity Acceleration * Density Ramp of its density remapped from Density Range.")
                                                         .toStdString(),
                                                     defaults.densityInfluencesGravity);
    _gravityScale = geoAddDoubleKnob(this, page, tr("Gravity Scale").toStdString(), kPyroBuoyancyParamGravityScale,
                                     tr("Scales the pull of gravity on dense smoke.").toStdString(), defaults.gravityScale, 0., 10.);
    _densityField = geoAddStringKnob(this, page, tr("Density Field").toStdString(), kPyroBuoyancyParamDensityField,
                                     tr("The field whose value gravity weighs.").toStdString(), defaults.densityField);

    KnobDoublePtr range = AppManager::createKnob<KnobDouble>(this, tr("Density Range").toStdString(), 2);
    range->setName(kPyroBuoyancyParamDensityRange);
    range->setHintToolTip(tr("The densities remapped to 0 and 1 before Density Ramp reads them.").toStdString());
    range->setDefaultValue(defaults.densityRange[0], 0);
    range->setDefaultValue(defaults.densityRange[1], 1);
    page->addKnob(range);
    _densityRange = range;

    KnobButtonPtr compute = createKnob<KnobButton>(tr("Compute Range").toStdString());
    compute->setName(kPyroBuoyancyParamComputeRange);
    compute->setHashExempt(true);
    compute->setHintToolTip(tr("Sets Density Range to the smallest and largest density of the last frame solved and held in "
                               "memory by the PyroSolver this node's chain feeds.")
                                .toStdString());
    page->addKnob(compute);
    _computeRange = compute;

    KnobParametricPtr ramp = createKnob<KnobParametric>(tr("Density Ramp").toStdString(), 1);
    ramp->setName(kPyroBuoyancyParamDensityRamp);
    ramp->setHintToolTip(tr("The share of gravity a voxel feels, by its density remapped from Density Range.").toStdString());
    ramp->setParametricRange(0., 1.);
    ramp->setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 1.));
    for (const double key : { 0., 1. }) {
        StatusEnum stat = ramp->addControlPoint(eValueChangedReasonPluginEdited, 0, key, key, eKeyframeTypeLinear);
        Q_UNUSED(stat);
    }
    ramp->setDefaultCurvesFromCurves();
    page->addKnob(ramp);
    _densityRamp = ramp;

    _terminalVelocity = geoAddDoubleKnob(this, page, tr("Terminal Velocity").toStdString(), kPyroBuoyancyParamTerminalVelocity,
                                         tr("The speed along gravity, in world units per second, past which gravity stops pulling "
                                            "dense smoke; 0 has no limit.")
                                             .toStdString(),
                                         defaults.terminalVelocity, 0., 20.);
} // PyroBuoyancy::initializeKnobs

PyroBuoyancySettings
PyroBuoyancy::readSettings(double time,
                           ViewIdx view) const
{
    PyroBuoyancySettings s;
    s.buoyancyScale = geoKnobValueAt<double>(_buoyancyScale, s.buoyancyScale, time, view);
    s.ambientTemperature = geoKnobValueAt<double>(_ambientTemp, s.ambientTemperature, time, view);
    s.referenceTemperature = geoKnobValueAt<double>(_referenceTemp, s.referenceTemperature, time, view);
    s.gravityAcceleration = geoKnobValueAt<double>(_gravityAcceleration, s.gravityAcceleration, time, view);
    for (int d = 0; d < 3; ++d) {
        const std::size_t i = static_cast<std::size_t>(d);
        s.gravityDirection[i] = geoKnobValueAt<double>(_gravityDirection, s.gravityDirection[i], time, view, d);
    }
    s.densityInfluencesGravity = geoKnobValueAt<bool>(_enableDensityInfluencesGravity, s.densityInfluencesGravity, time, view);
    s.gravityScale = geoKnobValueAt<double>(_gravityScale, s.gravityScale, time, view);
    const std::vector<std::string> density = pyroSplitNames(geoKnobValueAt<std::string>(_densityField, s.densityField, time, view));
    s.densityField = density.empty() ? std::string() : density.front();
    s.densityRange[0] = geoKnobValueAt<double>(_densityRange, s.densityRange[0], time, view, 0);
    s.densityRange[1] = geoKnobValueAt<double>(_densityRange, s.densityRange[1], time, view, 1);
    if (const KnobParametricPtr ramp = _densityRamp.lock()) {
        const CurveSnapshot curve(ramp->getParametricCurve(0));
        s.densityRamp.resize(kPyroDensityRampSamples);
        for (int i = 0; i < kPyroDensityRampSamples; ++i) {
            s.densityRamp[static_cast<std::size_t>(i)] = (float)curve.valueAt((double)i / (double)(kPyroDensityRampSamples - 1));
        }
    }
    s.terminalVelocity = geoKnobValueAt<double>(_terminalVelocity, s.terminalVelocity, time, view);

    return s;
} // PyroBuoyancy::readSettings

PyroMicrosolverStepConstPtr
PyroBuoyancy::makeStep(double substepTime,
                       ViewIdx view,
                       const PyroMicrosolverInputs& /*inputs*/) const
{
    return std::make_shared<PyroBuoyancyStep>(readSettings(substepTime, view));
}

void
PyroBuoyancy::refreshEnabledKnobs()
{
    const KnobBoolPtr densityGravity = _enableDensityInfluencesGravity.lock();
    const bool weighs = densityGravity && densityGravity->getValue();
    setKnobEnabled(_gravityScale, weighs);
    setKnobEnabled(_densityField, weighs);
    setKnobEnabled(_densityRange, weighs);
    setKnobEnabled(_computeRange, weighs);
    setKnobEnabled(_densityRamp, weighs);
    setKnobEnabled(_terminalVelocity, weighs);
}

void
PyroBuoyancy::computeDensityRange()
{
    const NodePtr node = getNode();
    const KnobButtonPtr button = _computeRange.lock();
    if (!node || !button) {
        return;
    }
    const std::vector<std::shared_ptr<PyroSolver>> solvers = solversDownstreamOf(node);
    if (solvers.empty()) {
        refreshLoopMessage(node, eMessageTypeInfo,
                           tr("Compute Range needs a PyroSolver downstream of this node, on whose solved frame held in "
                              "memory it reads the density: connect the chain to a Forces input and solve a frame first.")
                               .toStdString(),
                           &_posted);

        return;
    }
    refreshLoopMessage(node, eMessageTypeInfo, std::string(), &_posted);
    const KnobStringPtr densityKnob = _densityField.lock();
    const std::vector<std::string> names = pyroSplitNames(densityKnob ? densityKnob->getValue() : std::string(kPyroDensityField));
    if (names.empty()) {
        return;
    }
    // With several solvers fed by this chain, the first one found sets the range.
    solvers.front()->computeFieldRange(names.front(), _densityRange, button);
}

bool
PyroBuoyancy::knobChanged(KnobI* k,
                          ValueChangedReasonEnum /*reason*/,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    const KnobButtonPtr button = _computeRange.lock();
    if (button && (k == button.get())) {
        computeDensityRange();

        return true;
    }
    const KnobBoolPtr densityGravity = _enableDensityInfluencesGravity.lock();
    if (densityGravity && (k == densityGravity.get())) {
        refreshEnabledKnobs();

        return true;
    }

    return false;
}

void
PyroBuoyancy::onKnobsLoaded()
{
    refreshEnabledKnobs();
}

// A new node loads no knobs, so its enabled states come from the defaults here.
void
PyroBuoyancy::onEffectCreated(bool /*mayCreateFileDialog*/,
                              const CreateNodeArgs& /*args*/)
{
    refreshEnabledKnobs();
}

NATRON_NAMESPACE_EXIT
