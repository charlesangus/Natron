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

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <vector>

#include <QColor>

#include <gtest/gtest.h>

#include "Gui/CurveWidget.h"

NATRON_NAMESPACE_USING

namespace {
double
srgbDecode(double encoded)
{
    return (encoded <= 0.04045) ? (encoded / 12.92) : std::pow((encoded + 0.055) / 1.055, 2.4);
}

double
relativeLuminance(const QColor& colour)
{
    return 0.2126 * srgbDecode(colour.redF()) + 0.7152 * srgbDecode(colour.greenF()) + 0.0722 * srgbDecode(colour.blueF());
}

// The OKLab hue of colour, in degrees from 0 to 360.
double
perceptualHue(const QColor& colour)
{
    const double r = srgbDecode(colour.redF());
    const double g = srgbDecode(colour.greenF());
    const double b = srgbDecode(colour.blueF());
    const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    const double a = 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s;
    const double bb = 0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s;
    const double degrees = std::atan2(bb, a) * 180. / M_PI;

    return (degrees < 0.) ? (degrees + 360.) : degrees;
}

double
hueGap(const std::string& first,
       const std::string& second)
{
    const double difference = std::fabs(perceptualHue(CurveWidget::colourForName(first)) - perceptualHue(CurveWidget::colourForName(second)));

    return std::min(difference, 360. - difference);
}

std::vector<std::string>
manyNames()
{
    std::vector<std::string> names;
    for (int i = 0; i < 4000; ++i) {
        names.push_back("curve" + std::to_string(i));
    }
    for (const char* name : { "x", "y", "z", "w", "tx", "ty", "tz", "rx", "ry", "rz", "sx", "sy", "sz", "r", "g", "b", "a", "V", "" }) {
        names.push_back(name);
    }

    return names;
}
} // anonymous namespace

TEST(CurveNameColour, SameNameSameColour)
{
    EXPECT_EQ(CurveWidget::colourForName("tx"), CurveWidget::colourForName("tx"));
    EXPECT_EQ(CurveWidget::colourForName("chan1"), CurveWidget::colourForName(std::string("chan") + "1"));
    EXPECT_EQ(1., CurveWidget::colourForName("tx").alphaF());
}

TEST(CurveNameColour, EveryHueIsWellAboveTheBackground)
{
    // The editor background is 0.12 grey by default.
    const double background = relativeLuminance(QColor::fromRgbF(0.12f, 0.12f, 0.12f));
    std::set<int> hueSextants;
    for (const std::string& name : manyNames()) {
        const QColor colour = CurveWidget::colourForName(name);
        const double luminance = relativeLuminance(colour);
        EXPECT_GE(luminance, 0.3) << name;
        EXPECT_GE((luminance + 0.05) / (background + 0.05), 4.5) << name;
        hueSextants.insert(static_cast<int>(perceptualHue(colour) / 60.) % 6);
    }
    EXPECT_EQ(std::size_t(6), hueSextants.size());
}

TEST(CurveNameColour, SimilarNamesGetClearlyDifferentHues)
{
    EXPECT_GE(hueGap("x", "z"), 45.);
    EXPECT_GE(hueGap("sx", "sz"), 45.);
    EXPECT_GE(hueGap("tx", "tz"), 45.);
    EXPECT_GE(hueGap("x", "y"), 45.);
    EXPECT_GE(hueGap("y", "z"), 45.);
}
