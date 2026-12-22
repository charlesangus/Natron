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
                                  tr("The wind's speed, in world units per second. The velocity is pulled toward the wind, closing "
                                     "1 - 1/e of the gap per second, and the air outside the simulated tiles moves with it.")
                                      .toStdString(),
                                  defaults.windSpeed, 0., 10.);
    KnobDoublePtr direction = AppManager::createKnob<KnobDouble>(this, tr("Wind Direction").toStdString(), 3);
    direction->setName(kPyroWindParamWindDirection);
    direction->setHintToolTip(tr("The direction the wind blows in. Its length does not matter.").toStdString());
    for (int d = 0; d < 3; ++d) {
        direction->setDefaultValue(defaults.windDirection[static_cast<std::size_t>(d)], d);
    }
    page->addKnob(direction);
    _windDirection = direction;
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
