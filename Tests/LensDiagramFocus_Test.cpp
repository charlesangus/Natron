/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDiagramBuilder.h"
#include "Engine/Optics/LensDiagramData.h"
#include "Engine/Optics/Prescription.h"

using namespace Natron;
using Natron::LensTrace::LensTable;
using Natron::LensTrace::LensTableParams;
using Natron::LensTrace::LensTableQuality;

namespace {

const char* const kGlassJson = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";

const Optics::GlassCatalogue&
catalogue()
{
    static Optics::GlassCatalogue c;
    static const bool loaded = [] {
        std::string error;

        return c.load(kGlassJson, &error);
    }();
    EXPECT_TRUE(loaded);

    return c;
}

void
expectDiagramSensorIsTheRenders(double fNumber,
                                double focusDistanceMm)
{
    Optics::Prescription lens;
    ASSERT_TRUE(Optics::builtinLens("petzval100", &lens));
    const Optics::GlassCatalogue& glass = catalogue();
    ASSERT_FALSE(glass.glasses().empty());

    LensTableParams p;
    p.focalLengthMm = 100.;
    p.fNumber = fNumber;
    p.focusDistanceMm = focusDistanceMm;
    p.quality = LensTableQuality::Draft;

    std::string error;
    const std::shared_ptr<const LensTable> table = LensTable::build(lens, glass, p, &error);
    ASSERT_TRUE(table != nullptr) << error;

    LensTable::LensFocus focus;
    ASSERT_TRUE(LensTable::focus(lens, glass, p, &focus, &error)) << error;
    Optics::LensDiagramRequest request;
    request.glassVendor = p.glassVendor;
    request.abbeOffset = p.abbeOffset;
    request.wavelengthNm = p.wavelengthNm[1];
    request.fieldRadiusMm = p.fieldRadiusMm;
    const Optics::LensDiagramData data = Optics::buildLensDiagramData(focus.lens, focus.sensorZ, glass, request);
    ASSERT_TRUE(data.valid);
    ASSERT_TRUE(data.imagePlaneZ.has_value());

    EXPECT_EQ(table->sensorZ(), *data.imagePlaneZ);
    EXPECT_EQ(table->backFocusMm(), *data.imagePlaneZ - focus.lens.layout().back().vertexZ);
    const int stop = focus.lens.stopIndex();
    ASSERT_TRUE(stop >= 0);
    EXPECT_GT(data.stopSemiDiameter, 0.);
    EXPECT_EQ(data.stopSemiDiameter, focus.lens.surfaces[stop].semiDiameter);
}

} // namespace

TEST(LensDiagramFocus, WideOpenNearFocusIsTheRenderSensor)
{
    expectDiagramSensorIsTheRenders(1.8, 1500.);
}

TEST(LensDiagramFocus, StoppedDownFarFocusIsTheRenderSensor)
{
    expectDiagramSensorIsTheRenders(8., 30000.);
}
