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

#include "StormSettings.h"

#include "Engine/Nodes/Scene/StormLightUnitsFilter.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
RenderSettingsKnobs::Curated
make()
{
    RenderSettingsKnobs::Curated c;
    RenderSettingsKnobs::CuratedSetting parity;

    c.tooltip = "Settings Natron applies to Storm's lights.";
    c.classifyLeftovers = true;
    c.groups = { { "lights", std::string(), true, "How lights and shadows are sampled, and how bright they are." } };
    parity.key = StormLightUnitsFilter::matchLightLevelsKey().GetString();
    parity.name = "lightUnitParity";
    parity.tooltip = "Lights normalized sphere lights at the levels their USD intensity, exposure and normalization describe. Turn it off to pass light values to the renderer unchanged, at the levels it gives on its own: normalized sphere lights 4 times brighter.";
    parity.defaultValue = VtValue(true);
    parity.group = "lights";
    c.settings.push_back(parity);

    return c;
}
} // anon namespace

namespace StormSettings {
const RenderSettingsKnobs::Curated&
curated()
{
    static const RenderSettingsKnobs::Curated c = make();

    return c;
}
} // namespace StormSettings

NATRON_NAMESPACE_EXIT
