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

#include <string>

#include "Engine/Nodes/Scene/StormLightUnitsFilter.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
RenderSettingsKnobs::Curated
make()
{
    RenderSettingsKnobs::Curated c;

    c.tooltip = "How many passes Storm renders each frame in, and whether they spread over the camera's shutter.";
    c.classifyLeftover = true;
    c.groups = { { "lights", std::string(), true, "How lights and shadows are sampled, and how bright they are." } };

    RenderSettingsKnobs::CuratedSetting samples;

    samples.key = kStormSettingSamples;
    samples.name = "samples";
    samples.tooltip = "How many passes Storm renders and averages into each frame, each sampling its pixels at another "
                      "place within them, which smooths the edges of what it draws. At 1, the frame is one pass through "
                      "pixel centres. The last pass samples the centres, and the depth, primId and other AOVs are that "
                      "pass's alone.";
    samples.defaultValue = VtValue(int(1));
    samples.hasRange = true;
    samples.minimum = 1;
    samples.displayMaximum = 64;
    c.settings.push_back(samples);

    RenderSettingsKnobs::CuratedSetting motionBlur;

    motionBlur.key = kStormSettingMotionBlur;
    motionBlur.name = "motionBlur";
    motionBlur.tooltip = "Spreads Storm's passes over the render camera's shutter, from its shutter:open to its shutter:close "
                         "around the frame (USDCamera's Shutter and Shutter Position), so that what moves within it blurs. "
                         "Each pass is at its own time and place in its pixels, so Samples counts both. Needs Samples above "
                         "1: the more passes, the smoother the blur. The pass nearest the frame gives the depth, primId and "
                         "other AOVs. A shutter that is closed blurs nothing, and USDRender warns of it unless Disable "
                         "Motion Blur is on.";
    motionBlur.defaultValue = VtValue(false);
    c.settings.push_back(motionBlur);

    RenderSettingsKnobs::CuratedSetting parity;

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
