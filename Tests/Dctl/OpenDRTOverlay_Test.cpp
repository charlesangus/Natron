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
#include <iostream>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Color/OpenDRT.h"

#include "OpenDRTParity.h"
#include "OpenDRTReference.h"

NATRON_NAMESPACE_USING

namespace {
using namespace OpenDRT;
using dctl::float3;
using dctl::make_float3;

constexpr int kWidth = 64;
constexpr int kHeight = 36;

const float3 kInputs[] = {
    { 0.0f, 0.0f, 0.0f },
    { 0.18f, 0.18f, 0.18f },
    { 0.6f, 0.12f, 0.03f },
    { 4.0f, 6.0f, 9.0f },
};

OpenDRT::Settings
overlaySettings(LookPreset look,
                DisplayEotf eotf)
{
    OpenDRT::Settings s;
    applyLook(s, look);
    s.displayEotf = eotf;
    if (eotf == DisplayEotf::PQ || eotf == DisplayEotf::HLG) {
        s.displayPeakLuminance = 1000.0f;
    }
    s.tonescaleOverlay = true;
    return s;
}

float3
renderAt(const Baked& baked,
         const float3& in,
         int x,
         int y)
{
    float rgb[3] = { in.x, in.y, in.z };
    render(baked, rgb, x, y);
    return make_float3(rgb[0], rgb[1], rgb[2]);
}

TEST(OpenDRTOverlay, GridMatchesTheDctlWithRowsFlipped)
{
    const dctl::DctlProgram& stick = dctl::openDrtStickshiftProgram();
    OpenDrtResetOnExit reset(stick);
    OpenDrtErrorStats stats;
    int onCurve = 0;
    for (LookPreset look : { LookPreset::Standard, LookPreset::Umbra }) {
        for (int eotf = 0; eotf < kDisplayEotfCount; ++eotf) {
            const OpenDRT::Settings s = overlaySettings(look, static_cast<DisplayEotf>(eotf));
            setOpenDrtStickshift(stick, s);
            Frame frame;
            frame.width = kWidth;
            frame.height = kHeight;
            const Baked baked = bake(s, frame);
            OpenDRT::Settings plain = s;
            plain.tonescaleOverlay = false;
            const Baked bakedPlain = bake(plain, frame);
            for (const float3& in : kInputs) {
                const float3 background = renderOpenDrt(bakedPlain, in);
                for (int y = 0; y < kHeight; ++y) {
                    for (int x = 0; x < kWidth; ++x) {
                        const float3 want = toDisplayLight(s.displayEotf, stick.evaluateAt(kWidth, kHeight, x, kHeight - 1 - y, in));
                        const float3 gotCode = renderAt(baked, in, x, y);
                        const float3 got = toDisplayLight(s.displayEotf, gotCode);
                        const float w[3] = { want.x, want.y, want.z };
                        const float g[3] = { got.x, got.y, got.z };
                        for (int k = 0; k < 3; ++k) {
                            if (!stats.check(openDrtCpuTolerance(s), w[k], g[k]) && stats.failures <= 5) {
                                ADD_FAILURE() << lookPresetLabel(look) << " eotf " << eotf << " in (" << in.x << ", " << in.y << ", " << in.z << ") at (" << x << ", " << y << ") channel " << k << " reference " << w[k] << " port " << g[k];
                            }
                        }
                        if (std::fabs(gotCode.y - background.y) > 0.5f) {
                            ++onCurve;
                        }
                    }
                }
            }
        }
    }
    std::cout << "[ measured ] overlay grid: worst absolute " << stats.worstAbsolute << ", worst relative " << stats.worstRelative << std::endl;
    EXPECT_EQ(0, stats.failures);
    EXPECT_LT(0, onCurve);
}

TEST(OpenDRTOverlay, HalfRenderScaleDrawsTheSameCurve)
{
    int onCurve = 0;
    for (LookPreset look : { LookPreset::Standard, LookPreset::Umbra }) {
        for (int eotf = 0; eotf < kDisplayEotfCount; ++eotf) {
            const OpenDRT::Settings s = overlaySettings(look, static_cast<DisplayEotf>(eotf));
            Frame full;
            full.width = kWidth;
            full.height = kHeight;
            Frame half = full;
            half.renderScale = 0.5;
            const Baked bakedFull = bake(s, full);
            const Baked bakedHalf = bake(s, half);
            OpenDRT::Settings plain = s;
            plain.tonescaleOverlay = false;
            const Baked bakedPlain = bake(plain, full);
            for (const float3& in : kInputs) {
                const float3 background = renderOpenDrt(bakedPlain, in);
                for (int y = 0; y < kHeight; y += 2) {
                    for (int x = 0; x < kWidth; x += 2) {
                        const float3 fullRgb = renderAt(bakedFull, in, x, y);
                        if (std::fabs(fullRgb.y - background.y) <= 0.5f) {
                            continue;
                        }
                        ++onCurve;
                        const float3 halfRgb = renderAt(bakedHalf, in, x / 2, y / 2);
                        EXPECT_TRUE(openDrtSameBits(fullRgb, halfRgb)) << lookPresetLabel(look) << " eotf " << eotf << " at (" << x << ", " << y << ")";
                    }
                }
            }
        }
    }
    EXPECT_LT(0, onCurve);
}
} // namespace
