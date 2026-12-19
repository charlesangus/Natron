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

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/LensDiagramBuilder.h"
#include "Engine/Optics/LensDiagramData.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Trace.h"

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

// The sensor z where the RMS spot of an axial point focusDistanceMm in front of the entrance pupil
// is smallest, in green, over a 24 x 24 grid of rays through the open stop. Every ray's landing
// moves linearly with the sensor plane, so the mean squared radius is a quadratic in z whose
// minimum is solved for directly rather than searched for.
bool
bestFocusInClosedForm(const Optics::Prescription& focused,
                      const Optics::GlassCatalogue& glass,
                      const LensTableParams& p,
                      double* sensorZ)
{
    const std::vector<double> wavelengths = { p.wavelengthNm[0], p.wavelengthNm[1], p.wavelengthNm[2] };
    Optics::TraceSystem system(focused, glass, p.glassVendor, p.abbeOffset, wavelengths);
    std::vector<double> greenIor;
    for (size_t i = 0; i < focused.surfaces.size(); ++i) {
        greenIor.push_back(system.ior((int)i, 1));
    }
    Optics::ParaxialFacts facts;
    std::string error;
    if (!Optics::paraxialFacts(focused, &facts, &error, greenIor) || !(facts.entrancePupilSemiDiameter > 0.)) {
        return false;
    }
    double maxSemi = 0.;
    for (const Optics::Surface& s : focused.surfaces) {
        maxSemi = std::max(maxSemi, s.semiDiameter);
    }
    const double planeZ = focused.layout().back().vertexZ + maxSemi + 1.;
    system.setImagePlaneZ(planeZ);

    const double distance = std::max(p.focusDistanceMm, 1.01 * p.focalLengthMm);
    const Optics::Vec3 origin { 0., 0., facts.entrancePupilZ - distance };
    const double reach = 1.25 * facts.entrancePupilSemiDiameter;
    const int grid = 24;
    double ps = 0., ss = 0.;
    int n = 0;
    for (int gy = 0; gy < grid; ++gy) {
        for (int gx = 0; gx < grid; ++gx) {
            const double fx = reach * (2. * (gx + 0.5) / grid - 1.), fy = reach * (2. * (gy + 0.5) / grid - 1.);
            const double length = std::sqrt(fx * fx + fy * fy + distance * distance);
            const Optics::Ray ray { origin, Optics::Vec3 { fx / length, fy / length, distance / length } };
            const Optics::TraceResult r = system.traceSequential(ray, 1);
            if (!r.valid || (r.ray.direction.z <= 1e-12) || r.vignettedBy || (r.stopX * r.stopX + r.stopY * r.stopY > 1.)) {
                continue;
            }
            const double t = (planeZ - r.ray.position.z) / r.ray.direction.z;
            const double x = r.ray.position.x + t * r.ray.direction.x, y = r.ray.position.y + t * r.ray.direction.y;
            const double sx = r.ray.direction.x / r.ray.direction.z, sy = r.ray.direction.y / r.ray.direction.z;
            ps += x * sx + y * sy;
            ss += sx * sx + sy * sy;
            ++n;
        }
    }
    if ((n <= 4) || !(ss > 0.)) {
        return false;
    }
    *sensorZ = planeZ - ps / ss;

    return true;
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

    double bestZ = 0.;
    ASSERT_TRUE(bestFocusInClosedForm(focus.lens, glass, p, &bestZ));
    EXPECT_NEAR(bestZ, table->sensorZ(), 1e-4);
    EXPECT_NEAR(bestZ, focus.sensorZ, 1e-4);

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
