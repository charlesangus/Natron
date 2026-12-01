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

#include <gtest/gtest.h>

#include <opendcx/DcxChannelSet.h>
#include <opendcx/DcxDeepPixel.h>
#include <opendcx/DcxPixel.h>

namespace {

Dcx::Pixelf
makeSample(float r, float g, float a)
{
    Dcx::Pixelf pixel;
    pixel.erase();
    pixel.chan[Dcx::Chan_R] = r;
    pixel.chan[Dcx::Chan_G] = g;
    pixel.chan[Dcx::Chan_A] = a;
    return pixel;
}

} // namespace

TEST(OpenDCXTest, FlattenTwoSamples)
{
    Dcx::ChannelSet channels(Dcx::Mask_R);
    channels += Dcx::Chan_G;
    channels += Dcx::Chan_A;

    Dcx::DeepPixel deepPixel(channels);
    deepPixel.append(Dcx::DeepSegment(1.0f, 1.0f), makeSample(0.5f, 0.0f, 0.5f));
    deepPixel.append(Dcx::DeepSegment(2.0f, 2.0f), makeSample(0.0f, 1.0f, 1.0f));
    ASSERT_EQ(2u, deepPixel.size());

    Dcx::Pixelf out;
    out.erase();
    deepPixel.flatten(channels, out, Dcx::DeepPixel::INTERP_OFF);

    // The near sample covers half of the far one: out = near + far * (1 - near.a).
    EXPECT_NEAR(0.5f, out.chan[Dcx::Chan_R], 1e-5f);
    EXPECT_NEAR(0.5f, out.chan[Dcx::Chan_G], 1e-5f);
    EXPECT_NEAR(1.0f, out.chan[Dcx::Chan_A], 1e-5f);
}
