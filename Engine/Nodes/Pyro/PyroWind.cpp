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

#include "PyroWind.h"

#include <cstddef>
#include <memory>

#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

PyroWind::PyroWind(NodePtr node)
    : PyroMicrosolverNode(node)
{
}

PyroWind::~PyroWind()
{
}

const NodeSpec*
PyroWind::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
PyroWind::initializeKnobs()
{
    const PyroWindSettings defaults;
    const KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _windSpeed = geoAddDoubleKnob(this, page, tr("Wind Speed").toStdString(), kPyroWindParamWindSpeed,
                                  tr("The wind's speed, in world units per second. The velocity along the wind closes on it at Join "
                                     "Speed, and the air outside the simulated tiles moves with the wind, times the control "
                                     "weight of the control field's value there.")
                                      .toStdString(),
                                  defaults.windSpeed, 0., 10.);
    KnobDoublePtr direction = AppManager::createKnob<KnobDouble>(this, tr("Wind Direction").toStdString(), 3);
    direction->setName(kPyroWindParamWindDirection);
    for (int d = 0; d < 3; ++d) {
        direction->setDisplayMinimum(-10., d);
        direction->setDisplayMaximum(10., d);
    }
    direction->setHintToolTip(tr("The direction the wind blows in. Its length does not matter.").toStdString());
    for (int d = 0; d < 3; ++d) {
        direction->setDefaultValue(defaults.windDirection[static_cast<std::size_t>(d)], d);
    }
    page->addKnob(direction);
    _windDirection = direction;

    _turnSpeed = geoAddDoubleKnob(this, page, tr("Turn Speed").toStdString(), kPyroWindParamTurnSpeed,
                                  tr("How fast, per second, the velocity across the wind dies away, turning the flow to the wind's "
                                     "direction: each substep keeps e^(-Turn Speed * dt) of it, times the control and bound "
                                     "weights. 0 leaves the cross-wind velocity alone.")
                                      .toStdString(),
                                  defaults.turnSpeed, 0., 10.);
    _joinSpeed = geoAddDoubleKnob(this, page, tr("Join Speed").toStdString(), kPyroWindParamJoinSpeed,
                                  tr("How fast, per second, the velocity along the wind closes on Wind Speed: each substep keeps "
                                     "e^(-Join Speed * dt) of the gap, times the control and bound weights. 0 leaves the "
                                     "along-wind speed alone.")
                                      .toStdString(),
                                  defaults.joinSpeed, 0., 10.);

    addControlFieldKnobs(page,
                         tr("Scales the wind's Turn Speed and Join Speed in each voxel by Control Field, mapped from Control "
                            "Range and, when Remap Control Field is on, passed through Control Ramp. The air outside the "
                            "simulated tiles gets the wind times the weight of the field's value there.")
                             .toStdString(),
                         tr("The scalar field that scales the wind. A field the solve does not hold leaves the wind at full "
                            "strength.")
                             .toStdString(),
                         tr("The share of the wind a voxel gets, by its Control Field value mapped from Control Range.").toStdString());
    addBoundControlKnobs(page, tr("the wind").toStdString());
    addStencilFieldKnob(page, tr("the wind").toStdString());
}

bool
PyroWind::knobChanged(KnobI* k,
                      ValueChangedReasonEnum /*reason*/,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    return controlKnobChanged(k) || boundKnobChanged(k);
}

void
PyroWind::onKnobsLoaded()
{
    refreshControlKnobs();
    refreshBoundKnobs();
}

// A new node loads no knobs, so its enabled states come from the defaults here.
void
PyroWind::onEffectCreated(bool /*mayCreateFileDialog*/,
                          const CreateNodeArgs& /*args*/)
{
    refreshControlKnobs();
    refreshBoundKnobs();
}

PyroWindSettings
PyroWind::readSettings(double time,
                       ViewIdx view) const
{
    PyroWindSettings s;
    s.windSpeed = geoKnobValueAt<double>(_windSpeed, s.windSpeed, time, view);
    for (int d = 0; d < 3; ++d) {
        const std::size_t i = static_cast<std::size_t>(d);
        s.windDirection[i] = geoKnobValueAt<double>(_windDirection, s.windDirection[i], time, view, d);
    }
    s.turnSpeed = geoKnobValueAt<double>(_turnSpeed, s.turnSpeed, time, view);
    s.joinSpeed = geoKnobValueAt<double>(_joinSpeed, s.joinSpeed, time, view);
    s.control = readControlSettings(time, view);
    s.bound = readBoundSettings(time, view);
    s.stencil = readStencilSettings(time, view);

    return s;
}

PyroMicrosolverStepConstPtr
PyroWind::makeStep(double substepTime,
                   ViewIdx view,
                   const PyroMicrosolverInputs& /*inputs*/) const
{
    return std::make_shared<PyroWindStep>(readSettings(substepTime, view));
}

NATRON_NAMESPACE_EXIT
