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

#include <cmath>
#include <utility>

#include <gtest/gtest.h>

#include "Gui/OverlayMapScale.h"

NATRON_NAMESPACE_USING

namespace {

const double kTol = 1e-12;

// Column-major 4x4 with the given 2x2 linear part and a translation that must not matter.
void
makeModelview(double a00,
              double a01,
              double a10,
              double a11,
              double* m)
{
    for (int i = 0; i < 16; ++i) {
        m[i] = 0.;
    }
    m[0] = a00;
    m[1] = a10;
    m[4] = a01;
    m[5] = a11;
    m[10] = 1.;
    m[12] = 37.;
    m[13] = -12.;
    m[15] = 1.;
}

const std::pair<double, double> kViewerScale(0.5, 0.25);

} // namespace

TEST(OverlayMapScale, IdentityKeepsViewerScale)
{
    double m[16];
    makeModelview(1., 0., 0., 1., m);
    const std::pair<double, double> s = overlayEffectivePixelScale(kViewerScale, m);
    EXPECT_NEAR(s.first, kViewerScale.first, kTol);
    EXPECT_NEAR(s.second, kViewerScale.second, kTol);
}

TEST(OverlayMapScale, UniformScaleUpHalvesPixelSize)
{
    double m[16];
    makeModelview(2., 0., 0., 2., m);
    const std::pair<double, double> s = overlayEffectivePixelScale(kViewerScale, m);
    EXPECT_NEAR(s.first, kViewerScale.first / 2., kTol);
    EXPECT_NEAR(s.second, kViewerScale.second / 2., kTol);
}

TEST(OverlayMapScale, ScaleDownDoublesPixelSize)
{
    double m[16];
    makeModelview(0.5, 0., 0., 0.5, m);
    const std::pair<double, double> s = overlayEffectivePixelScale(kViewerScale, m);
    EXPECT_NEAR(s.first, kViewerScale.first * 2., kTol);
    EXPECT_NEAR(s.second, kViewerScale.second * 2., kTol);
}

TEST(OverlayMapScale, NonUniformScalePerAxis)
{
    double m[16];
    makeModelview(4., 0., 0., 0.5, m);
    const std::pair<double, double> s = overlayEffectivePixelScale(kViewerScale, m);
    EXPECT_NEAR(s.first, kViewerScale.first / 4., kTol);
    EXPECT_NEAR(s.second, kViewerScale.second * 2., kTol);
}

TEST(OverlayMapScale, RotationKeepsLength)
{
    double m[16];
    makeModelview(0., -1., 1., 0., m);
    const std::pair<double, double> s = overlayEffectivePixelScale(kViewerScale, m);
    EXPECT_NEAR(s.first, kViewerScale.first, kTol);
    EXPECT_NEAR(s.second, kViewerScale.second, kTol);

    const double c = std::cos(M_PI / 6.);
    const double sn = std::sin(M_PI / 6.);
    makeModelview(3. * c, -2. * sn, 3. * sn, 2. * c, m);
    const std::pair<double, double> r = overlayEffectivePixelScale(kViewerScale, m);
    EXPECT_NEAR(r.first, kViewerScale.first / 3., kTol);
    EXPECT_NEAR(r.second, kViewerScale.second / 2., kTol);
}

TEST(OverlayMapScale, CollapsedAxisKeepsViewerScale)
{
    double m[16];
    makeModelview(2., 0., 0., 0., m);
    const std::pair<double, double> s = overlayEffectivePixelScale(kViewerScale, m);
    EXPECT_NEAR(s.first, kViewerScale.first / 2., kTol);
    EXPECT_NEAR(s.second, kViewerScale.second, kTol);
}
