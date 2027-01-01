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
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Color/CameraColour.h"
#include "Engine/Nodes/Color/OpenDRT.h"

#include "CameraColourParity.h"
#include "OpenDRTReference.h"

NATRON_NAMESPACE_USING

namespace {
using namespace OpenDRT;
using dctl::float3;

class OpenDRTInputGamut : public ::testing::TestWithParam<int> { };

TEST_P(OpenDRTInputGamut, MatrixMatchesTheDctl)
{
    const int g = GetParam();
    const dctl::OpenDrtMat3 ref = dctl::openDrtHelpers().inputToP3(g);
    const CameraColour::Mat3 lib = inputToP3(static_cast<InputGamut>(g));
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            EXPECT_TRUE(kGamutTolerance.accepts(static_cast<float>(ref[r][c]), static_cast<float>(lib[r][c])))
                << "in_gamut " << g << " [" << r << "][" << c << "] reference " << ref[r][c] << " library " << lib[r][c];
        }
    }

    // Both sides are scaled by the input magnitude, since the entry error grows with it.
    for (const float3& s : dctl::syntheticSamples()) {
        const float in[3] = { s.x, s.y, s.z };
        const float scale = std::max({ 1.f, std::fabs(s.x), std::fabs(s.y), std::fabs(s.z) });
        if (!std::isfinite(scale)) {
            continue;
        }
        for (int r = 0; r < 3; ++r) {
            const double want = ref[r][0] * in[0] + ref[r][1] * in[1] + ref[r][2] * in[2];
            const double got = lib[r][0] * in[0] + lib[r][1] * in[1] + lib[r][2] * in[2];
            EXPECT_TRUE(kGamutTolerance.accepts(static_cast<float>(want / scale), static_cast<float>(got / scale)))
                << "in_gamut " << g << " row " << r << " input (" << s.x << ", " << s.y << ", " << s.z << ") reference " << want << " library " << got;
        }
    }
}

INSTANTIATE_TEST_CASE_P(AllInputGamuts, OpenDRTInputGamut, ::testing::Range(0, kInputGamutCount));

class OpenDRTInputTransfer : public ::testing::TestWithParam<int> { };

TEST_P(OpenDRTInputTransfer, CurveMatchesTheDctl)
{
    const int tf = GetParam();
    for (const float3& s : dctl::syntheticSamples()) {
        const float3 want = dctl::openDrtHelpers().linearize(s, tf);
        const float in[3] = { s.x, s.y, s.z };
        const float expected[3] = { want.x, want.y, want.z };
        for (int k = 0; k < 3; ++k) {
            const float got = linearize(static_cast<InputTransfer>(tf), in[k]);
            EXPECT_TRUE(kCurveTolerance.accepts(expected[k], got))
                << "in_oetf " << tf << " input " << in[k] << " reference " << expected[k] << " library " << got;
        }
    }
}

INSTANTIATE_TEST_CASE_P(AllInputTransfers, OpenDRTInputTransfer, ::testing::Range(0, kInputTransferCount));
} // namespace
