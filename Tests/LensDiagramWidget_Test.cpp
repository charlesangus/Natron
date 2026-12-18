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

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include <QImage>
#include <QPixmap>

#include <gtest/gtest.h>

#include "Engine/Optics/Glass.h"
#include "Engine/Optics/Paraxial.h"
#include "Engine/Optics/Prescription.h"
#include "Engine/Optics/Trace.h"

#include "Gui/LensDiagramWidget.h"

NATRON_NAMESPACE_USING

namespace {

const double kFullFrameCornerMm = 21.6;

std::shared_ptr<Optics::TraceSystem>
petzvalSystem(Optics::ParaxialFacts* facts)
{
    Optics::Prescription lens;
    if (!Optics::builtinLens("petzval100", &lens)) {
        return std::shared_ptr<Optics::TraceSystem>();
    }
    std::string error;
    if (!Optics::paraxialFacts(lens, facts, &error)) {
        return std::shared_ptr<Optics::TraceSystem>();
    }

    return std::make_shared<Optics::TraceSystem>(lens, Optics::GlassCatalogue::shared(), std::string(), 0.,
                                                 std::vector<double>(1, Optics::kWavelengthDNm));
}

int
countBlockedPixels(const QImage& image)
{
    const QColor blocked = lensDiagramBlockedRayColor();
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QColor c = QColor::fromRgb(image.pixel(x, y));
            if (c.red() > blocked.red() - 60 && c.green() < 90 && c.blue() < 90) {
                ++count;
            }
        }
    }

    return count;
}

// The Petzval's stop opened to f/1.4, with one fan at fieldHeight.
int
blockedPixelsAt(double fieldHeight)
{
    Optics::ParaxialFacts facts;
    const std::shared_ptr<Optics::TraceSystem> system = petzvalSystem(&facts);
    if (system == nullptr) {
        return -1;
    }
    const Optics::Prescription& lens = system->prescription();
    const Optics::Surface& stop = lens.surfaces[lens.stopIndex()];

    LensDiagramInputs inputs;
    inputs.system = system;
    inputs.fieldHeights.push_back(fieldHeight);
    inputs.cornerHeight = kFullFrameCornerMm;
    inputs.stopSemiDiameter = stop.semiDiameter * (facts.effectiveFocalLength / (2. * 1.4)) / facts.entrancePupilSemiDiameter;

    LensDiagramWidget widget;
    widget.resize(900, 500);
    widget.setInputs(inputs);

    return countBlockedPixels(widget.grab().toImage());
}

} // namespace

TEST(LensDiagramWidget, CornerFanIsBlockedWideOpen)
{
    EXPECT_GT(blockedPixelsAt(kFullFrameCornerMm), 0);
}

TEST(LensDiagramWidget, OnAxisFanIsNotBlockedWideOpen)
{
    EXPECT_EQ(0, blockedPixelsAt(0.));
}

TEST(LensDiagramWidget, GeometryIsComputedWithoutAWidget)
{
    Optics::ParaxialFacts facts;
    const std::shared_ptr<Optics::TraceSystem> system = petzvalSystem(&facts);
    ASSERT_TRUE(system != nullptr);

    LensDiagramInputs inputs;
    inputs.system = system;
    inputs.fieldHeights.push_back(0.);
    inputs.raysPerFan = 7;
    const LensDiagramGeometry g = computeLensDiagram(inputs);

    EXPECT_TRUE(g.valid);
    EXPECT_EQ(7u, g.rays.size());
    for (size_t i = 0; i < g.rays.size(); ++i) {
        EXPECT_EQ(-1, g.rays[i].blockedFrom);
    }
}
