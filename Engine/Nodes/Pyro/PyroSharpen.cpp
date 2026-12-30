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

#include "PyroSharpen.h"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Image/CurveSnapshot.h"

NATRON_NAMESPACE_ENTER

namespace {

std::string
joinedNames(const std::vector<std::string>& names)
{
    std::string text;
    for (const std::string& name : names) {
        text += (text.empty() ? "" : " ") + name;
    }

    return text;
}

} // anonymous namespace

PyroSharpen::PyroSharpen(NodePtr node)
    : PyroMicrosolverNode(node)
{
}

PyroSharpen::~PyroSharpen()
{
}

const NodeSpec*
PyroSharpen::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PyroSharpen::initializeKnobs()
{
    const PyroSharpenSettings defaults;
    const PyroControlSettings& control = defaults.control;
    const KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _fields = geoAddStringKnob(this, page, tr("Fields").toStdString(), kPyroSharpenParamFields,
                               tr("The fields to sharpen, separated by spaces: scalar fields such as density, vector fields "
                                  "such as Cd, and vel for the velocity, each of whose components is sharpened on its own. "
                                  "A field the solve does not hold is left out.")
                                   .toStdString(),
                               joinedNames(defaults.fields));

    _amount = geoAddDoubleKnob(this, page, tr("Amount").toStdString(), kPyroSharpenParamAmount,
                               tr("How fast the fields sharpen: each second, every voxel gains this much of its difference "
                                  "from the fields blurred over Radius. 0 does not sharpen.")
                                   .toStdString(),
                               defaults.amount, 0., 5.);

    _radius = geoAddDoubleKnob(this, page, tr("Radius").toStdString(), kPyroSharpenParamRadius,
                               tr("The blur, in world units, Amount measures detail against: the standard deviation of a "
                                  "gaussian. Detail much larger than it is left as it is.")
                                   .toStdString(),
                               defaults.radius, 0., 1.);

    _threshold = geoAddDoubleKnob(this, page, tr("Threshold").toStdString(), kPyroSharpenParamThreshold,
                                  tr("Only voxels of scalar fields and velocity components that differ from their blur by more "
                                     "than this are sharpened, so flat areas and noise stay as they are. 0 sharpens everywhere.")
                                      .toStdString(),
                                  defaults.threshold, 0., 1.);

    _colorThreshold = geoAddDoubleKnob(this, page, tr("Color Threshold").toStdString(), kPyroSharpenParamColorThreshold,
                                       tr("Threshold for vector fields such as Cd: only voxels whose colour differs from the "
                                          "blurred colour by more than this, measured as the length of the difference, are "
                                          "sharpened. 0 sharpens everywhere.")
                                           .toStdString(),
                                       defaults.colorThreshold, 0., 1.);

    _useControlField = geoAddBoolKnob(this, page, tr("Use Control Field").toStdString(), kPyroSharpenParamUseControlField,
                                      tr("Scales the sharpening in each voxel by Control Field, mapped from Control Range and, "
                                         "when Remap Control Field is on, passed through Control Ramp.")
                                          .toStdString(),
                                      control.use);
    _controlField = geoAddStringKnob(this, page, tr("Control Field").toStdString(), kPyroSharpenParamControlField,
                                     tr("The scalar field that scales the sharpening. A field the solve does not hold leaves the "
                                        "sharpening at full strength.")
                                         .toStdString(),
                                     control.field);

    KnobDoublePtr range = AppManager::createKnob<KnobDouble>(this, tr("Control Range").toStdString(), 2);
    range->setName(kPyroSharpenParamControlRange);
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
    compute->setName(kPyroSharpenParamComputeControlRange);
    compute->setHashExempt(true);
    compute->setHintToolTip(tr("Sets Control Range to the smallest and largest value of Control Field in the last frame "
                               "solved and held in memory by the PyroSolver this node's chain feeds.")
                                .toStdString());
    page->addKnob(compute);
    _computeControlRange = compute;

    _remapControlField = geoAddBoolKnob(this, page, tr("Remap Control Field").toStdString(), kPyroSharpenParamRemapControlField,
                                        tr("Passes Control Field, once mapped from Control Range, through Control Ramp. Off "
                                           "uses the mapped value as it is.")
                                            .toStdString(),
                                        control.remap.remap);

    KnobParametricPtr ramp = createKnob<KnobParametric>(tr("Control Ramp").toStdString(), 1);
    ramp->setName(kPyroSharpenParamControlRamp);
    ramp->setHintToolTip(tr("The share of the sharpening a voxel gets, by its Control Field value mapped from Control Range.").toStdString());
    ramp->setParametricRange(0., 1.);
    ramp->setDisplayMinimumsAndMaximums(std::vector<double>(1, 0.), std::vector<double>(1, 1.));
    for (const double key : { 0., 1. }) {
        StatusEnum stat = ramp->addControlPoint(eValueChangedReasonPluginEdited, 0, key, key, eKeyframeTypeLinear);
        Q_UNUSED(stat);
    }
    ramp->setDefaultCurvesFromCurves();
    page->addKnob(ramp);
    _controlRamp = ramp;
} // PyroSharpen::initializeKnobs

PyroSharpenSettings
PyroSharpen::readSettings(double time,
                          ViewIdx view) const
{
    PyroSharpenSettings s;
    s.fields = pyroSplitNames(geoKnobValueAt<std::string>(_fields, joinedNames(s.fields), time, view));
    s.amount = geoKnobValueAt<double>(_amount, s.amount, time, view);
    s.radius = geoKnobValueAt<double>(_radius, s.radius, time, view);
    s.threshold = geoKnobValueAt<double>(_threshold, s.threshold, time, view);
    s.colorThreshold = geoKnobValueAt<double>(_colorThreshold, s.colorThreshold, time, view);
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
} // PyroSharpen::readSettings

PyroMicrosolverStepConstPtr
PyroSharpen::makeStep(double substepTime,
                      ViewIdx view,
                      const PyroMicrosolverInputs& /*inputs*/) const
{
    return std::make_shared<PyroSharpenStep>(readSettings(substepTime, view));
}

void
PyroSharpen::refreshEnabledKnobs()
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
PyroSharpen::computeControlRange()
{
    computeRangeOnDownstreamSolver(_controlField, _controlRange, _computeControlRange,
                                   tr("Compute Control Range needs a PyroSolver downstream of this node, on whose solved frame "
                                      "held in memory it reads the control field: connect the chain to a Forces input and solve a "
                                      "frame first.")
                                       .toStdString());
}

bool
PyroSharpen::knobChanged(KnobI* k,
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
PyroSharpen::onKnobsLoaded()
{
    refreshEnabledKnobs();
}

// A new node loads no knobs, so its enabled states come from the defaults here.
void
PyroSharpen::onEffectCreated(bool /*mayCreateFileDialog*/,
                             const CreateNodeArgs& /*args*/)
{
    refreshEnabledKnobs();
}

NATRON_NAMESPACE_EXIT
