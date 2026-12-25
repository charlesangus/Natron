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

#include "PyroMicrosolverNode.h"

#include <unordered_set>

#include <QtCore/QCoreApplication>

#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Image/CurveSnapshot.h"
#include "Engine/Nodes/Loop/LoopBegin.h"
#include "Engine/Nodes/Pyro/PyroMerge.h"
#include "Engine/Nodes/Pyro/PyroSolver.h"

NATRON_NAMESPACE_ENTER

PyroMicrosolverNode::PyroMicrosolverNode(NodePtr node)
    : NativeEffectBase(node)
{
}

PyroMicrosolverNode::~PyroMicrosolverNode()
{
}

std::vector<int>
PyroMicrosolverNode::sideInputs() const
{
    return std::vector<int>();
}

std::string
PyroMicrosolverNode::guideFieldName() const
{
    const NodePtr node = getNode();

    return (node ? node->getScriptName_mt_safe() : getPluginID()) + "_guide";
}

std::string
PyroMicrosolverNode::guideFieldAt(double time,
                                  ViewIdx view) const
{
    return geoKnobValueAt<bool>(_exportGuideField, false, time, view) ? guideFieldName() : std::string();
}

// Export Guide Field can be animated, so the name is folded in whatever it holds now: a rename
// must re-solve the frames that wrote the guide under the old name.
void
PyroMicrosolverNode::appendNodeContentHash(ContentHasher& h) const
{
    if (_exportGuideField.lock()) {
        h.appendString(guideFieldName());
    }
}

void
PyroMicrosolverNode::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    const NodePtr node = getNode();
    if (node && _exportGuideField.lock()) {
        node->markHashDirty();
    }
}

void
PyroMicrosolverNode::addControlFieldKnobs(const KnobPagePtr& page,
                                          const std::string& useHint,
                                          const std::string& fieldHint,
                                          const std::string& rampHint)
{
    const PyroControlSettings control;
    _useControlField = geoAddBoolKnob(this, page, tr("Use Control Field").toStdString(), kPyroMicrosolverParamUseControlField, useHint, control.use);
    _controlField = geoAddStringKnob(this, page, tr("Control Field").toStdString(), kPyroMicrosolverParamControlField, fieldHint, control.field);

    KnobDoublePtr range = AppManager::createKnob<KnobDouble>(this, tr("Control Range").toStdString(), 2);
    range->setName(kPyroMicrosolverParamControlRange);
    range->setHintToolTip(tr("The values of Control Field mapped to 0 and 1; values outside are clamped. With both equal, "
                             "values from the first one up map to 1 and the rest to 0.")
                              .toStdString());
    range->setDefaultValue(control.remap.range[0], 0);
    range->setDefaultValue(control.remap.range[1], 1);
    page->addKnob(range);
    _controlRange = range;

    KnobButtonPtr compute = createKnob<KnobButton>(tr("Compute Control Range").toStdString());
    compute->setName(kPyroMicrosolverParamComputeControlRange);
    compute->setHashExempt(true);
    compute->setHintToolTip(tr("Sets Control Range to the smallest and largest value of Control Field in the last frame "
                               "solved and held in memory by the PyroSolver this node's chain feeds.")
                                .toStdString());
    page->addKnob(compute);
    _computeControlRange = compute;

    _remapControlField = geoAddBoolKnob(this, page, tr("Remap Control Field").toStdString(), kPyroMicrosolverParamRemapControlField,
                                        tr("Passes Control Field, once mapped from Control Range, through Control Ramp. Off "
                                           "uses the mapped value as it is.")
                                            .toStdString(),
                                        control.remap.remap);

    KnobParametricPtr ramp = createKnob<KnobParametric>(tr("Control Ramp").toStdString(), 1);
    ramp->setName(kPyroMicrosolverParamControlRamp);
    ramp->setHintToolTip(rampHint);
    ramp->setParametricRange(0., 1.);
    ramp->setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 1.));
    for (const double key : { 0., 1. }) {
        StatusEnum stat = ramp->addControlPoint(eValueChangedReasonPluginEdited, 0, key, key, eKeyframeTypeLinear);
        Q_UNUSED(stat);
    }
    ramp->setDefaultCurvesFromCurves();
    page->addKnob(ramp);
    _controlRamp = ramp;
}

void
PyroMicrosolverNode::addExportGuideFieldKnob(const KnobPagePtr& page,
                                             const std::string& hint)
{
    _exportGuideField = geoAddBoolKnob(this, page, tr("Export Guide Field").toStdString(), kPyroMicrosolverParamExportGuideField, hint, false);
}

PyroControlSettings
PyroMicrosolverNode::readControlSettings(double time,
                                         ViewIdx view) const
{
    PyroControlSettings c;
    c.use = geoKnobValueAt<bool>(_useControlField, c.use, time, view);
    const std::vector<std::string> names = pyroSplitNames(geoKnobValueAt<std::string>(_controlField, c.field, time, view));
    // An empty Control Field names no field, which leaves the effect at full strength.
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

    return c;
}

void
PyroMicrosolverNode::refreshControlKnobs()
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

bool
PyroMicrosolverNode::controlKnobChanged(KnobI* k)
{
    const KnobButtonPtr button = _computeControlRange.lock();
    if (button && (k == button.get())) {
        computeRangeOnDownstreamSolver(_controlField, _controlRange, _computeControlRange,
                                       tr("Compute Control Range needs a PyroSolver downstream of this node, on whose solved "
                                          "frame held in memory it reads the control field: connect the chain to a Forces input "
                                          "and solve a frame first.")
                                           .toStdString());

        return true;
    }
    const KnobBoolPtr use = _useControlField.lock();
    const KnobBoolPtr remap = _remapControlField.lock();
    if ((use && (k == use.get())) || (remap && (k == remap.get()))) {
        refreshControlKnobs();

        return true;
    }

    return false;
}

// A microsolver's output takes network inputs only, so the walk stays within Forces chains.
std::vector<std::shared_ptr<PyroSolver>>
pyroSolversDownstreamOf(const NodePtr& node)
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

void
PyroMicrosolverNode::computeRangeOnDownstreamSolver(const KnobStringWPtr& fieldKnob,
                                                    const KnobDoubleWPtr& range,
                                                    const KnobButtonWPtr& button,
                                                    const std::string& noSolverMessage)
{
    const NodePtr node = getNode();
    const KnobButtonPtr pressed = button.lock();
    if (!node || !pressed) {
        return;
    }
    const std::vector<std::shared_ptr<PyroSolver>> solvers = pyroSolversDownstreamOf(node);
    if (solvers.empty()) {
        refreshLoopMessage(node, eMessageTypeInfo, noSolverMessage, &_rangePosted);

        return;
    }
    refreshLoopMessage(node, eMessageTypeInfo, std::string(), &_rangePosted);
    const KnobStringPtr field = fieldKnob.lock();
    const std::vector<std::string> names = pyroSplitNames(field ? field->getValue() : std::string(kPyroDensityField));
    if (names.empty()) {
        return;
    }
    // With several solvers fed by this chain, the first one found sets the range.
    solvers.front()->computeFieldRange(names.front(), range, pressed);
}

bool
pyroIsMicrosolverChainNode(const Node& node)
{
    const std::string id = node.getPluginID();

    if ((id == PLUGINID_NATRON_INPUT) || (id == PLUGINID_NATRON_PYROMERGE) || (id == PLUGINID_NATRON_GROUP)) {
        return true;
    }

    return dynamic_cast<const PyroMicrosolverNode*>(node.getEffectInstance().get()) != nullptr;
}

bool
PyroMicrosolverNode::refusesInputNode(int inputNb,
                                      const Node& upstream,
                                      std::string* reason) const
{
    // Geometry side inputs take ordinary geometry nodes; the port and data-kind checks judge them.
    if (getInputDataKind(inputNb) != eDataKindNetwork) {
        return false;
    }
    return pyroRefusesMicrosolverChainInput(upstream, reason);
}

bool
pyroRefusesMicrosolverChainInput(const Node& upstream,
                                 std::string* reason)
{
    if (pyroIsMicrosolverChainNode(upstream)) {
        return false;
    }
    if (reason) {
        *reason = QCoreApplication::translate("PyroMicrosolverNode", "it takes pyro microsolvers only").toStdString();
    }

    return true;
}

NATRON_NAMESPACE_EXIT
