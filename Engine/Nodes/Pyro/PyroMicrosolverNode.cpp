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

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <stdexcept>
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
    for (int d = 0; d < 2; ++d) {
        range->setDisplayMinimum(0., d);
        range->setDisplayMaximum(10., d);
    }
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

namespace {

QString
microsolverTr(const char* text)
{
    return QCoreApplication::translate("PyroMicrosolverNode", text);
}

template <typename KnobT>
std::shared_ptr<KnobT>
lookUp(const PyroKnobLookup& getKnob,
       const char* stem)
{
    return getKnob ? std::dynamic_pointer_cast<KnobT>(getKnob(stem)) : std::shared_ptr<KnobT>();
}

} // anonymous namespace

std::vector<RepeatedKnobSpec>
pyroBoundKnobSpecs(const std::string& what)
{
    using Type = RepeatedKnobSpec::Type;
    const PyroBoundSettings defaults;
    const QString w = QString::fromStdString(what);
    std::vector<RepeatedKnobSpec> specs;

    RepeatedKnobSpec use;
    use.type = Type::Bool;
    use.stem = kPyroBoundParamUseBoundControl;
    use.label = microsolverTr("Use Bound Control").toStdString();
    use.hint = microsolverTr("Scales %1 in each voxel by the position of its centre along Bound Direction, mapped from "
                             "Bound Range and passed through Bound Control Ramp. It multiplies any control field.")
                   .arg(w)
                   .toStdString();
    use.defaults = { defaults.use ? 1. : 0. };
    use.animates = false;
    specs.push_back(use);

    RepeatedKnobSpec direction;
    direction.type = Type::Choice;
    direction.stem = kPyroBoundParamBoundDirection;
    direction.label = microsolverTr("Bound Direction").toStdString();
    direction.hint = microsolverTr("The world axis whose coordinate Bound Range maps.").toStdString();
    direction.choices = {
        ChoiceOption("x", "X", std::string()),
        ChoiceOption("y", "Y", std::string()),
        ChoiceOption("z", "Z", std::string()),
    };
    direction.defaults = { (double)defaults.axis };
    direction.animates = false;
    specs.push_back(direction);

    RepeatedKnobSpec range;
    range.type = Type::Double;
    range.stem = kPyroBoundParamBoundRange;
    range.label = microsolverTr("Bound Range").toStdString();
    range.hint = microsolverTr("The world coordinates along Bound Direction mapped to 0 and 1; coordinates outside are "
                               "clamped. With the second at or below the first, coordinates from the first one up map to 1 "
                               "and the rest to 0.")
                     .toStdString();
    range.dimension = 2;
    range.defaults = { defaults.remap.range[0], defaults.remap.range[1] };
    specs.push_back(range);

    RepeatedKnobSpec ramp;
    ramp.type = Type::Parametric;
    ramp.stem = kPyroBoundParamBoundControlRamp;
    ramp.label = microsolverTr("Bound Control Ramp").toStdString();
    ramp.hint = microsolverTr("The share of %1 a voxel gets, by its coordinate mapped from Bound Range.").arg(w).toStdString();
    ramp.configure = [](const KnobIPtr& knob, int /*block*/) {
        if (const KnobParametricPtr k = std::dynamic_pointer_cast<KnobParametric>(knob)) {
            k->setParametricRange(0., 1.);
            k->setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 1.));
            for (const double key : { 0., 1. }) {
                StatusEnum stat = k->addControlPoint(eValueChangedReasonPluginEdited, 0, key, key, eKeyframeTypeLinear);
                Q_UNUSED(stat);
            }
            k->setDefaultCurvesFromCurves();
        }
    };
    specs.push_back(ramp);

    return specs;
} // pyroBoundKnobSpecs

PyroBoundSettings
pyroReadBound(const PyroKnobLookup& getKnob,
              double time,
              ViewIdx view)
{
    PyroBoundSettings b;
    if (const KnobBoolPtr use = lookUp<KnobBool>(getKnob, kPyroBoundParamUseBoundControl)) {
        b.use = use->getValueAtTime(time, 0, view);
    }
    if (const KnobChoicePtr direction = lookUp<KnobChoice>(getKnob, kPyroBoundParamBoundDirection)) {
        b.axis = std::clamp(direction->getValueAtTime(time, 0, view), 0, 2);
    }
    if (const KnobDoublePtr range = lookUp<KnobDouble>(getKnob, kPyroBoundParamBoundRange)) {
        b.remap.range[0] = range->getValueAtTime(time, 0, view);
        b.remap.range[1] = range->getValueAtTime(time, 1, view);
    }
    if (const KnobParametricPtr ramp = lookUp<KnobParametric>(getKnob, kPyroBoundParamBoundControlRamp)) {
        const CurveSnapshot curve(ramp->getParametricCurve(0));
        b.remap.ramp.resize(kPyroControlRampSamples);
        for (int i = 0; i < kPyroControlRampSamples; ++i) {
            b.remap.ramp[static_cast<std::size_t>(i)] = (float)curve.valueAt((double)i / (double)(kPyroControlRampSamples - 1));
        }
    }

    return b;
}

void
pyroRefreshBoundKnobs(const PyroKnobLookup& getKnob)
{
    const KnobBoolPtr use = lookUp<KnobBool>(getKnob, kPyroBoundParamUseBoundControl);
    const bool bounded = use && use->getValue();
    for (const char* stem : { kPyroBoundParamBoundDirection, kPyroBoundParamBoundRange, kPyroBoundParamBoundControlRamp }) {
        if (const KnobIPtr knob = getKnob ? getKnob(stem) : KnobIPtr()) {
            knob->setAllDimensionsEnabled(bounded);
        }
    }
}

namespace {

// Named before any value is set, as NativeKnobRepeat names its knobs, so that knobs set during
// creation are told apart by name.
KnobIPtr
createSpecKnob(KnobHolder* holder,
               const RepeatedKnobSpec& spec)
{
    const int dimension = std::max(1, spec.dimension);
    const auto defaultOf = [&spec](int i) {
        return spec.defaults.empty() ? 0. : spec.defaults[static_cast<std::size_t>(std::min(i, (int)spec.defaults.size() - 1))];
    };
    KnobIPtr knob;
    switch (spec.type) {
    case RepeatedKnobSpec::Type::Bool: {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(holder, spec.label);
        k->setName(spec.stem);
        k->setDefaultValue(defaultOf(0) != 0.);
        knob = k;
        break;
    }
    case RepeatedKnobSpec::Type::Choice: {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(holder, spec.label);
        k->setName(spec.stem);
        (void)k->populateChoices(spec.choices);
        k->setDefaultValue((int)std::lround(defaultOf(0)));
        knob = k;
        break;
    }
    case RepeatedKnobSpec::Type::Double: {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(holder, spec.label, dimension);
        k->setName(spec.stem);
        for (int i = 0; i < dimension; ++i) {
            k->setDefaultValue(defaultOf(i), i);
            if (spec.minimum) {
                k->setMinimum(*spec.minimum, i);
            }
            if (spec.maximum) {
                k->setMaximum(*spec.maximum, i);
            }
            if (spec.displayMinimum) {
                k->setDisplayMinimum(*spec.displayMinimum, i);
            }
            if (spec.displayMaximum) {
                k->setDisplayMaximum(*spec.displayMaximum, i);
            }
        }
        knob = k;
        break;
    }
    case RepeatedKnobSpec::Type::Parametric: {
        KnobParametricPtr k = AppManager::createKnob<KnobParametric>(holder, spec.label, dimension);
        k->setName(spec.stem);
        knob = k;
        break;
    }
    case RepeatedKnobSpec::Type::Int:
    case RepeatedKnobSpec::Type::String:
    case RepeatedKnobSpec::Type::Color:
    case RepeatedKnobSpec::Type::Button:
        throw std::logic_error("pyro bound control: unsupported knob type for " + spec.stem);
    }
    if (!spec.hint.empty()) {
        knob->setHintToolTip(spec.hint);
    }
    if (!spec.animates) {
        knob->setAnimationEnabled(false);
    }
    knob->setAddNewLine(spec.newLine);
    if (spec.configure) {
        spec.configure(knob, 0);
    }

    return knob;
} // createSpecKnob

} // anonymous namespace

void
PyroMicrosolverNode::addBoundControlKnobs(const KnobPagePtr& page,
                                          const std::string& what)
{
    for (const RepeatedKnobSpec& spec : pyroBoundKnobSpecs(what)) {
        page->addKnob(createSpecKnob(this, spec));
    }
}

PyroBoundSettings
PyroMicrosolverNode::readBoundSettings(double time,
                                       ViewIdx view) const
{
    return pyroReadBound([this](const char* stem) { return getKnobByName(stem); }, time, view);
}

void
PyroMicrosolverNode::refreshBoundKnobs()
{
    pyroRefreshBoundKnobs([this](const char* stem) { return getKnobByName(stem); });
}

bool
PyroMicrosolverNode::boundKnobChanged(KnobI* k)
{
    const KnobIPtr use = getKnobByName(kPyroBoundParamUseBoundControl);
    if (!use || (k != use.get())) {
        return false;
    }
    refreshBoundKnobs();

    return true;
}

void
PyroMicrosolverNode::addExportGuideFieldKnob(const KnobPagePtr& page,
                                             const std::string& hint)
{
    _exportGuideField = geoAddBoolKnob(this, page, tr("Export Guide Field").toStdString(), kPyroMicrosolverParamExportGuideField, hint, false);
}

void
PyroMicrosolverNode::addStencilFieldKnob(const KnobPagePtr& page,
                                         const std::string& what)
{
    _stencilField = geoAddStringKnob(this, page, tr("Stencil Field").toStdString(), kPyroMicrosolverParamStencilField,
                                     tr("The scalar field that limits %1 to part of the domain: a voxel or face gets it only where "
                                        "the field is above 0.5, and is left unchanged elsewhere. Empty applies %1 everywhere; a "
                                        "field the solve does not hold, or a vector field, applies it everywhere too and says so "
                                        "in the node's status.")
                                         .arg(QString::fromStdString(what))
                                         .toStdString(),
                                     std::string());
}

PyroStencilSettings
PyroMicrosolverNode::readStencilSettings(double time,
                                         ViewIdx view) const
{
    PyroStencilSettings s;
    const std::vector<std::string> names = pyroSplitNames(geoKnobValueAt<std::string>(_stencilField, s.field, time, view));
    s.field = names.empty() ? std::string() : names.front();

    return s;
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
