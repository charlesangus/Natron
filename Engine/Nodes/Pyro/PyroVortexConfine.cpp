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

#include "PyroVortexConfine.h"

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

constexpr double kDefaultAmount = 0.5;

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

PyroVortexConfine::PyroVortexConfine(NodePtr node)
    : PyroMicrosolverNode(node)
{
}

PyroVortexConfine::~PyroVortexConfine()
{
}

const NodeSpec*
PyroVortexConfine::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PyroVortexConfine::initializeKnobs()
{
    const PyroControlSettings control;
    const KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _amount = geoAddDoubleKnob(this, page, tr("Amount").toStdString(), kPyroVortexConfineParamAmount,
                               tr("The strength of the push around each vortex core: the acceleration is Amount * voxel size * "
                                  "the vorticity, turned to point around the core. 0 leaves the velocity as it is.")
                                   .toStdString(),
                               kDefaultAmount, 0., 2.);

    _useControlField = geoAddBoolKnob(this, page, tr("Use Control Field").toStdString(), kPyroVortexConfineParamUseControlField,
                                      tr("Scales the push in each voxel by Control Field, mapped from Control Range and, when "
                                         "Remap Control Field is on, passed through Control Ramp.")
                                          .toStdString(),
                                      control.use);
    _controlField = geoAddStringKnob(this, page, tr("Control Field").toStdString(), kPyroVortexConfineParamControlField,
                                     tr("The scalar field that scales the push. A field the solve does not hold leaves the push "
                                        "at full strength.")
                                         .toStdString(),
                                     control.field);

    KnobDoublePtr range = AppManager::createKnob<KnobDouble>(this, tr("Control Range").toStdString(), 2);
    range->setName(kPyroVortexConfineParamControlRange);
    range->setHintToolTip(tr("The values of Control Field mapped to 0 and 1; values outside are clamped. With both equal, "
                             "values from the first one up map to 1 and the rest to 0.")
                              .toStdString());
    range->setDefaultValue(control.remap.range[0], 0);
    range->setDefaultValue(control.remap.range[1], 1);
    page->addKnob(range);
    _controlRange = range;

    KnobButtonPtr compute = createKnob<KnobButton>(tr("Compute Control Range").toStdString());
    compute->setName(kPyroVortexConfineParamComputeControlRange);
    compute->setHashExempt(true);
    compute->setHintToolTip(tr("Sets Control Range to the smallest and largest value of Control Field in the last frame "
                               "solved and held in memory by the PyroSolver this node's chain feeds.")
                                .toStdString());
    page->addKnob(compute);
    _computeControlRange = compute;

    _remapControlField = geoAddBoolKnob(this, page, tr("Remap Control Field").toStdString(), kPyroVortexConfineParamRemapControlField,
                                        tr("Passes Control Field, once mapped from Control Range, through Control Ramp. Off "
                                           "uses the mapped value as it is.")
                                            .toStdString(),
                                        control.remap.remap);

    KnobParametricPtr ramp = createKnob<KnobParametric>(tr("Control Ramp").toStdString(), 1);
    ramp->setName(kPyroVortexConfineParamControlRamp);
    ramp->setHintToolTip(tr("The share of the push a voxel gets, by its Control Field value mapped from Control Range.").toStdString());
    ramp->setParametricRange(0., 1.);
    ramp->setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 1.));
    for (const double key : { 0., 1. }) {
        StatusEnum stat = ramp->addControlPoint(eValueChangedReasonPluginEdited, 0, key, key, eKeyframeTypeLinear);
        Q_UNUSED(stat);
    }
    ramp->setDefaultCurvesFromCurves();
    page->addKnob(ramp);
    _controlRamp = ramp;

    _exportGuideField = geoAddBoolKnob(this, page, tr("Export Guide Field").toStdString(), kPyroVortexConfineParamExportGuideField,
                                       tr("Writes the vorticity magnitude, the size of the swirl the push works from, into a "
                                          "scalar field named after this node with \"_guide\" appended.")
                                           .toStdString(),
                                       false);
} // PyroVortexConfine::initializeKnobs

PyroVortexSettings
PyroVortexConfine::readSettings(double time,
                                ViewIdx view) const
{
    PyroVortexSettings s;
    s.amount = geoKnobValueAt<double>(_amount, kDefaultAmount, time, view);
    PyroControlSettings& c = s.control;
    c.use = geoKnobValueAt<bool>(_useControlField, c.use, time, view);
    const std::vector<std::string> names = pyroSplitNames(geoKnobValueAt<std::string>(_controlField, c.field, time, view));
    c.field = names.empty() ? std::string() : names.front();
    c.remap.range[0] = geoKnobValueAt<double>(_controlRange, c.remap.range[0], time, view, 0);
    c.remap.range[1] = geoKnobValueAt<double>(_controlRange, c.remap.range[1], time, view, 1);
    c.remap.remap = geoKnobValueAt<bool>(_remapControlField, c.remap.remap, time, view);
    if (const KnobParametricPtr ramp = _controlRamp.lock()) {
        const CurveSnapshot curve(ramp->getParametricCurve(0));
        c.remap.ramp.resize(kPyroControlRampSamples);
        for (int i = 0; i < kPyroControlRampSamples; ++i) {
            c.remap.ramp[static_cast<std::size_t>(i)] = (float)curve.valueAt((double)i / (double)(kPyroControlRampSamples - 1));
        }
    }

    return s;
} // PyroVortexConfine::readSettings

std::string
PyroVortexConfine::guideFieldName() const
{
    const NodePtr node = getNode();

    return (node ? node->getScriptName_mt_safe() : std::string(PLUGINID_NATRON_PYROVORTEXCONFINE)) + "_guide";
}

PyroMicrosolverStepConstPtr
PyroVortexConfine::makeStep(double substepTime,
                            ViewIdx view,
                            const PyroMicrosolverInputs& /*inputs*/) const
{
    const bool guide = geoKnobValueAt<bool>(_exportGuideField, false, substepTime, view);

    return std::make_shared<PyroVortexConfineStep>(readSettings(substepTime, view), guide ? guideFieldName() : std::string());
}

void
PyroVortexConfine::refreshEnabledKnobs()
{
    const KnobBoolPtr use = _useControlField.lock();
    const KnobBoolPtr remap = _remapControlField.lock();
    const bool controlled = use && use->getValue();
    setKnobEnabled(_controlField, controlled);
    setKnobEnabled(_controlRange, controlled);
    setKnobEnabled(_computeControlRange, controlled);
    setKnobEnabled(_remapControlField, controlled);
    setKnobEnabled(_controlRamp, controlled && remap && remap->getValue());
}

void
PyroVortexConfine::computeControlRange()
{
    const NodePtr node = getNode();
    const KnobButtonPtr button = _computeControlRange.lock();
    if (!node || !button) {
        return;
    }
    const std::vector<std::shared_ptr<PyroSolver>> solvers = solversDownstreamOf(node);
    if (solvers.empty()) {
        refreshLoopMessage(node, eMessageTypeInfo,
                           tr("Compute Control Range needs a PyroSolver downstream of this node, on whose solved frame "
                              "held in memory it reads the control field: connect the chain to a Forces input and solve a "
                              "frame first.")
                               .toStdString(),
                           &_posted);

        return;
    }
    refreshLoopMessage(node, eMessageTypeInfo, std::string(), &_posted);
    const KnobStringPtr fieldKnob = _controlField.lock();
    const std::vector<std::string> names = pyroSplitNames(fieldKnob ? fieldKnob->getValue() : std::string(kPyroDensityField));
    if (names.empty()) {
        return;
    }
    // With several solvers fed by this chain, the first one found sets the range.
    solvers.front()->computeFieldRange(names.front(), _controlRange, button);
}

bool
PyroVortexConfine::knobChanged(KnobI* k,
                               ValueChangedReasonEnum /*reason*/,
                               ViewSpec /*view*/,
                               double /*time*/,
                               bool /*originatedFromMainThread*/)
{
    const KnobButtonPtr button = _computeControlRange.lock();
    if (button && (k == button.get())) {
        computeControlRange();

        return true;
    }
    const KnobBoolPtr use = _useControlField.lock();
    const KnobBoolPtr remap = _remapControlField.lock();
    if ((use && (k == use.get())) || (remap && (k == remap.get()))) {
        refreshEnabledKnobs();

        return true;
    }

    return false;
}

void
PyroVortexConfine::onKnobsLoaded()
{
    refreshEnabledKnobs();
}

// A new node loads no knobs, so its enabled states come from the defaults here.
void
PyroVortexConfine::onEffectCreated(bool /*mayCreateFileDialog*/,
                                   const CreateNodeArgs& /*args*/)
{
    refreshEnabledKnobs();
}

NATRON_NAMESPACE_EXIT
