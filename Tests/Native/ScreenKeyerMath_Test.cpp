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

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Keyer/KeyerFinish.h"
#include "Engine/Nodes/Keyer/ScreenKeyerMath.h"

NATRON_NAMESPACE_USING

namespace {

struct Rgb {
    float c[3];
};

const float kGridValues[] = { -0.5f, 0.f, 0.1f, 0.25f, 0.5f, 0.9f, 1.f, 4.f };

std::vector<Rgb>
rgbGrid()
{
    std::vector<Rgb> grid;
    for (float r : kGridValues) {
        for (float g : kGridValues) {
            for (float b : kGridValues) {
                grid.push_back(Rgb { { r, g, b } });
            }
        }
    }

    return grid;
}

const float kScreens[][3] = {
    { 0.1f, 0.2f, 0.9f },
    { 0.15f, 0.8f, 0.2f },
    { 0.f, 0.f, 1.f },
    { 0.f, 1.f, 0.f },
    { 0.9f, 0.1f, 0.2f },
    { 0.3f, 2.5f, 0.4f },
    { -0.1f, 0.3f, 0.7f },
};

const float kBiases[][3] = {
    { 0.5f, 0.5f, 0.5f },
    { 0.8f, 0.5f, 0.3f },
    { 0.2f, 0.2f, 0.2f },
    { 0.f, 0.6f, 0.4f },
};

const float kBalances[] = { 0.f, 0.05f, 0.5f, 0.95f, 1.f };

const float kRec709Luma[3] = { 0.2126f, 0.7152f, 0.0722f };

int
referencePrimary(const double s[3])
{
    if ((s[1] >= s[2]) && (s[1] >= s[0])) {
        return 1;
    }

    return (s[2] >= s[0]) ? 2 : 0;
}

double
referenceSaturation(const double rgb[3],
                    int primary,
                    double balance)
{
    const double a = rgb[(primary + 1) % 3];
    const double b = rgb[(primary + 2) % 3];

    return rgb[primary] - (balance * (std::min)(a, b) + (1. - balance) * (std::max)(a, b));
}

double
referenceAmount(const float fgF[3],
                const float screenF[3],
                const float biasF[3],
                double balance)
{
    double fg[3];
    double screen[3];
    for (int i = 0; i < 3; ++i) {
        const double bias = (std::max)((double)biasF[i], (double)kScreenKeyerMinBias);
        fg[i] = fgF[i] / (bias / 0.5);
        screen[i] = screenF[i] / (bias / 0.5);
    }
    const int primary = referencePrimary(screen);
    const double screenSat = referenceSaturation(screen, primary, balance);
    if (screenSat <= 0.) {
        return 0.;
    }
    const double fgSat = referenceSaturation(fg, primary, balance);
    if (fgSat <= 0.) {
        return 0.;
    }

    return fgSat / screenSat;
}

double
referenceSmoothStep(double x)
{
    const double t = (std::min)(1., (std::max)(0., x));

    return t * t * (3. - 2. * t);
}

double
referenceTonalGain(double y,
                   double m,
                   double shadow,
                   double mid,
                   double high)
{
    if (m <= 0.) {
        return (y > 0.) ? high : shadow;
    }
    const double r = y / m;
    if (r <= 1.) {
        const double s = referenceSmoothStep(r);

        return (1. - s) * shadow + s * mid;
    }
    const double s = referenceSmoothStep(r - 1.);

    return (1. - s) * mid + s * high;
}

float
amount(const float fg[3],
       const float screen[3],
       const float bias[3],
       float balance)
{
    float scale[3];
    screenKeyerBiasScale(bias, scale);

    return screenKeyerScreenAmountFloat(fg, screen, scale, balance);
}

float
matte(const float fg[3],
      const float screen[3],
      float balance = 0.5f,
      float gain = 1.f)
{
    const float grey[3] = { 0.5f, 0.5f, 0.5f };

    return screenKeyerMatteFloat(amount(fg, screen, grey, balance), gain);
}

} // namespace

TEST(ScreenKeyerMath, PrimaryTiesGoGreenThenBlueThenRed)
{
    const float black[3] = { 0.f, 0.f, 0.f };
    const float grey[3] = { 0.4f, 0.4f, 0.4f };
    const float blueGreen[3] = { 0.1f, 0.7f, 0.7f };
    const float redGreen[3] = { 0.7f, 0.7f, 0.1f };
    const float redBlue[3] = { 0.7f, 0.1f, 0.7f };
    const float red[3] = { 0.7f, 0.1f, 0.2f };
    const float blue[3] = { 0.1f, 0.2f, 0.9f };
    const float negative[3] = { -0.2f, -0.5f, -0.3f };

    EXPECT_EQ(eScreenKeyerChannelGreen, screenKeyerPrimaryChannel(black));
    EXPECT_EQ(eScreenKeyerChannelGreen, screenKeyerPrimaryChannel(grey));
    EXPECT_EQ(eScreenKeyerChannelGreen, screenKeyerPrimaryChannel(blueGreen));
    EXPECT_EQ(eScreenKeyerChannelGreen, screenKeyerPrimaryChannel(redGreen));
    EXPECT_EQ(eScreenKeyerChannelBlue, screenKeyerPrimaryChannel(redBlue));
    EXPECT_EQ(eScreenKeyerChannelRed, screenKeyerPrimaryChannel(red));
    EXPECT_EQ(eScreenKeyerChannelBlue, screenKeyerPrimaryChannel(blue));
    EXPECT_EQ(eScreenKeyerChannelRed, screenKeyerPrimaryChannel(negative));

    const std::vector<Rgb> grid = rgbGrid();
    for (const Rgb& s : grid) {
        const double d[3] = { s.c[0], s.c[1], s.c[2] };
        EXPECT_EQ(referencePrimary(d), screenKeyerPrimaryChannel(s.c));
    }
}

TEST(ScreenKeyerMath, AmountAndMatteMatchReferenceOverHdrAndNegatives)
{
    const float gains[] = { 0.5f, 1.f, 1.7f };
    const std::vector<Rgb> grid = rgbGrid();
    for (const float* screen : kScreens) {
        for (const float* bias : kBiases) {
            for (float balance : kBalances) {
                for (const Rgb& fg : grid) {
                    const double reference = referenceAmount(fg.c, screen, bias, balance);
                    const float actual = amount(fg.c, screen, bias, balance);
                    ASSERT_FALSE(std::isnan(actual));
                    ASSERT_FALSE(std::isinf(actual));
                    const double tolerance = 2e-5 * (std::max)(1., std::fabs(reference));
                    EXPECT_NEAR(reference, (double)actual, tolerance)
                        << "fg (" << fg.c[0] << ", " << fg.c[1] << ", " << fg.c[2] << ") screen (" << screen[0] << ", "
                        << screen[1] << ", " << screen[2] << ") bias (" << bias[0] << ", " << bias[1] << ", " << bias[2]
                        << ") balance " << balance;
                    for (float gain : gains) {
                        const double refMatte = 1. - (double)gain * reference;
                        EXPECT_NEAR(refMatte, (double)screenKeyerMatteFloat(actual, gain), 2e-5 * (std::max)(1., std::fabs(refMatte)));
                    }
                }
            }
        }
    }
}

TEST(ScreenKeyerMath, ScreenKeysToZeroAndHdrIsUnclamped)
{
    for (const float* screen : kScreens) {
        for (float balance : kBalances) {
            EXPECT_NEAR(0.f, matte(screen, screen, balance), 1e-6f);
        }
    }
    const float screen[3] = { 0.1f, 0.2f, 0.9f };
    const float brighter[3] = { 0.1f, 0.2f, 4.f };
    EXPECT_LT(matte(brighter, screen), 0.f);
    const float red[3] = { 1.f, 0.f, 0.f };
    EXPECT_EQ(1.f, matte(red, screen));
    const float hdrGrey[3] = { 6.f, 6.f, 6.f };
    EXPECT_EQ(1.f, matte(hdrGrey, screen));
}

TEST(ScreenKeyerMath, GreyOrBlackScreenGivesMatteOne)
{
    const float screens[][3] = {
        { 0.f, 0.f, 0.f },
        { 0.3f, 0.3f, 0.3f },
        { 4.f, 4.f, 4.f },
        { -0.5f, -0.5f, -0.5f },
    };
    const std::vector<Rgb> grid = rgbGrid();
    for (const float* screen : screens) {
        for (float balance : kBalances) {
            for (const Rgb& fg : grid) {
                EXPECT_EQ(1.f, matte(fg.c, screen, balance, 3.f));
                EXPECT_EQ(1.f, matte(fg.c, screen, balance, std::numeric_limits<float>::infinity()));
            }
        }
    }

    const float cyanish[3] = { 0.1f, 0.5f, 0.5f };
    EXPECT_EQ(0.f, screenKeyerSaturationFloat(cyanish, screenKeyerPrimaryChannel(cyanish), 0.f));
    for (const Rgb& fg : grid) {
        EXPECT_EQ(1.f, matte(fg.c, cyanish, 0.f, 3.f));
    }
}

TEST(ScreenKeyerMath, GainAboveOneKeysMore)
{
    const float screen[3] = { 0.15f, 0.8f, 0.2f };
    const float edge[3] = { 0.3f, 0.5f, 0.3f };
    const float base = matte(edge, screen, 0.5f, 1.f);

    EXPECT_GT(base, 0.f);
    EXPECT_LT(base, 1.f);
    EXPECT_LT(matte(edge, screen, 0.5f, 1.5f), base);
    EXPECT_LT(matte(edge, screen, 0.5f, 3.f), matte(edge, screen, 0.5f, 1.5f));
    EXPECT_GT(matte(edge, screen, 0.5f, 0.5f), base);
    const float opaque[3] = { 0.8f, 0.4f, 0.2f };
    EXPECT_EQ(1.f, matte(opaque, screen, 0.5f, 5.f));
}

TEST(ScreenKeyerMath, BalanceMovesTheMatte)
{
    // Higher balance compares the primary with the smaller of the other two. A pixel whose other
    // channels are further apart than the screen's gains saturation faster than the screen does,
    // so it keys more; one whose other channels are closer together keys less.
    const float screen[3] = { 0.1f, 0.2f, 0.9f };
    const float spread[3] = { 0.1f, 0.5f, 0.8f };
    const float flat[3] = { 0.3f, 0.3f, 0.7f };

    const float s05 = matte(spread, screen, 0.05f);
    const float s50 = matte(spread, screen, 0.5f);
    const float s95 = matte(spread, screen, 0.95f);
    EXPECT_GT(s05, s50);
    EXPECT_GT(s50, s95);
    EXPECT_NEAR(1. - (0.3 + 0.4 * 0.5) / (0.7 + 0.1 * 0.5), (double)s50, 1e-6);

    const float f05 = matte(flat, screen, 0.05f);
    const float f50 = matte(flat, screen, 0.5f);
    const float f95 = matte(flat, screen, 0.95f);
    EXPECT_LT(f05, f50);
    EXPECT_LT(f50, f95);
    EXPECT_NEAR(1. - 0.4 / (0.7 + 0.1 * 0.5), (double)f50, 1e-6);
}

TEST(ScreenKeyerMath, BiasNormalisesToHalfGrey)
{
    const float halfGrey[3] = { 0.5f, 0.5f, 0.5f };
    float scale[3];
    screenKeyerBiasScale(halfGrey, scale);
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(1.f, scale[i]);
    }

    const float screen[3] = { 0.1f, 0.2f, 0.9f };
    const float otherGrey[3] = { 0.2f, 0.2f, 0.2f };
    const std::vector<Rgb> grid = rgbGrid();
    for (const Rgb& fg : grid) {
        const float atHalf = amount(fg.c, screen, halfGrey, 0.5f);
        EXPECT_NEAR(atHalf, amount(fg.c, screen, otherGrey, 0.5f), 2e-6f * (std::max)(1.f, std::fabs(atHalf)));
    }

    // A skin tone that a tinted blue screen keys partly: biasing by it makes it more opaque.
    const float skin[3] = { 0.4f, 0.35f, 0.5f };
    const float tintedScreen[3] = { 0.2f, 0.3f, 0.6f };
    const float before = matte(skin, tintedScreen);
    float skinScale[3];
    screenKeyerBiasScale(skin, skinScale);
    const float after = screenKeyerMatteFloat(screenKeyerScreenAmountFloat(skin, tintedScreen, skinScale, 0.5f), 1.f);
    EXPECT_LT(before, 0.7f);
    EXPECT_NEAR(1.f, after, 1e-5f);

    const float zeroBias[3] = { 0.f, -1.f, 0.5f };
    screenKeyerBiasScale(zeroBias, scale);
    EXPECT_EQ(0.5f / kScreenKeyerMinBias, scale[0]);
    EXPECT_EQ(0.5f / kScreenKeyerMinBias, scale[1]);
    EXPECT_EQ(1.f, scale[2]);
}

TEST(ScreenKeyerMath, TonalGainMatchesReference)
{
    const float lumas[] = { -0.5f, 0.f, 0.05f, 0.18f, 0.3f, 0.5f, 0.7f, 1.f, 1.2f, 4.f };
    const float mids[] = { -0.2f, 0.f, 0.18f, 0.5f, 2.f };
    const float gainSets[][3] = { { 1.f, 1.f, 1.f }, { 2.f, 1.f, 0.5f }, { 0.f, 3.f, 1.5f }, { 0.7f, 0.7f, 0.7f } };
    const float white[3] = { 1.f, 1.f, 1.f };

    for (float y : lumas) {
        const float source[3] = { y, y, y };
        const double refY = (double)keyerLuma(y, y, y, kRec709Luma);
        for (float m : mids) {
            for (const float* g : gainSets) {
                const double reference = referenceTonalGain(refY, m, g[0], g[1], g[2]);
                const float actual = screenKeyerTonalGainFloat(source, kRec709Luma, m, g[0], g[1], g[2]);
                ASSERT_FALSE(std::isnan(actual));
                EXPECT_NEAR(reference, (double)actual, 2e-6 * (std::max)(1., std::fabs(reference)))
                    << "y " << y << " m " << m << " gains " << g[0] << " " << g[1] << " " << g[2];
            }
        }
    }

    const float m = 0.5f;
    const float black[3] = { 0.f, 0.f, 0.f };
    const float mid[3] = { m, m, m };
    const float twice[3] = { 2.f, 2.f, 2.f };
    EXPECT_EQ(2.f, screenKeyerTonalGainFloat(black, kRec709Luma, m, 2.f, 1.f, 0.5f));
    EXPECT_NEAR(1.f, screenKeyerTonalGainFloat(mid, kRec709Luma, m, 2.f, 1.f, 0.5f), 1e-6f);
    EXPECT_EQ(0.5f, screenKeyerTonalGainFloat(twice, kRec709Luma, m, 2.f, 1.f, 0.5f));
    EXPECT_EQ(0.5f, screenKeyerTonalGainFloat(white, kRec709Luma, 0.f, 2.f, 1.f, 0.5f));
    EXPECT_EQ(2.f, screenKeyerTonalGainFloat(black, kRec709Luma, 0.f, 2.f, 1.f, 0.5f));

    float previous = screenKeyerTonalGainFloat(black, kRec709Luma, m, 2.f, 1.f, 0.5f);
    for (int i = 1; i <= 400; ++i) {
        const float y = 0.005f * (float)i;
        const float source[3] = { y, y, y };
        const float current = screenKeyerTonalGainFloat(source, kRec709Luma, m, 2.f, 1.f, 0.5f);
        EXPECT_LE(current, previous + 1e-6f);
        EXPECT_LT(previous - current, 0.02f);
        previous = current;
    }
}

TEST(ScreenKeyerMath, TuningGainsAtOneAreIdentity)
{
    const float mids[] = { -0.2f, 0.f, 0.18f, 0.5f, 2.f };
    const float screen[3] = { 0.15f, 0.8f, 0.2f };
    const float grey[3] = { 0.5f, 0.5f, 0.5f };
    const std::vector<Rgb> grid = rgbGrid();

    for (const Rgb& fg : grid) {
        for (float m : mids) {
            const float tonal = screenKeyerTonalGainFloat(fg.c, kRec709Luma, m, 1.f, 1.f, 1.f);
            EXPECT_EQ(1.f, tonal);
            const float a = amount(fg.c, screen, grey, 0.5f);
            EXPECT_EQ(screenKeyerMatteFloat(a, 1.3f), screenKeyerMatteFloat(a, 1.3f * tonal));
        }
    }
}

TEST(ScreenKeyerMath, ShadowGainKeysShadowsOnly)
{
    const float screen[3] = { 0.1f, 0.2f, 0.9f };
    const float darkEdge[3] = { 0.02f, 0.03f, 0.08f };
    const float brightEdge[3] = { 0.6f, 0.7f, 1.4f };
    const float grey[3] = { 0.5f, 0.5f, 0.5f };

    const float darkGain = screenKeyerTonalGainFloat(darkEdge, kRec709Luma, 0.5f, 2.f, 1.f, 1.f);
    const float brightGain = screenKeyerTonalGainFloat(brightEdge, kRec709Luma, 0.5f, 2.f, 1.f, 1.f);
    EXPECT_GT(darkGain, 1.5f);
    EXPECT_EQ(1.f, brightGain);
    const float darkAmount = amount(darkEdge, screen, grey, 0.5f);
    EXPECT_LT(screenKeyerMatteFloat(darkAmount, darkGain), screenKeyerMatteFloat(darkAmount, 1.f));
}

TEST(ScreenKeyerMath, DespillRemovesTheScreen)
{
    const float grey[3] = { 0.5f, 0.5f, 0.5f };
    for (const float* screen : kScreens) {
        for (const float* bias : kBiases) {
            for (float balance : kBalances) {
                for (float k : { 1.f, 0.25f, 3.f }) {
                    const float fg[3] = { screen[0] * k, screen[1] * k, screen[2] * k };
                    const float a = amount(fg, screen, bias, balance);
                    for (int i = 0; i < 3; ++i) {
                        EXPECT_NEAR(0.f, screenKeyerDespillFloat(fg[i], screen[i], a), 2e-6f * (std::max)(1.f, std::fabs(fg[i])));
                    }
                }
            }
        }
    }

    const float screen[3] = { 0.15f, 0.8f, 0.2f };
    const float red[3] = { 0.9f, 0.1f, 0.05f };
    const float a = amount(red, screen, grey, 0.5f);
    EXPECT_EQ(0.f, a);
    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(red[i], screenKeyerDespillFloat(red[i], screen[i], a));
    }

    const float spill[3] = { 0.5f, 0.7f, 0.4f };
    const float spillAmount = amount(spill, screen, grey, 0.5f);
    EXPECT_GT(spillAmount, 0.f);
    EXPECT_LT(spillAmount, 1.f);
    float despilled[3];
    for (int i = 0; i < 3; ++i) {
        despilled[i] = screenKeyerDespillFloat(spill[i], screen[i], spillAmount);
        EXPECT_NEAR((double)spill[i] - (double)spillAmount * screen[i], (double)despilled[i], 1e-6);
    }
    EXPECT_LT(despilled[1] - (std::max)(despilled[0], despilled[2]), spill[1] - (std::max)(spill[0], spill[2]));
}

TEST(ScreenKeyerMath, NoNaNAnywhere)
{
    const std::vector<Rgb> grid = rgbGrid();
    const float gains[][3] = { { 1.f, 1.f, 1.f }, { 0.f, 5.f, -1.f } };
    for (const Rgb& screen : grid) {
        for (const float* bias : kBiases) {
            float scale[3];
            screenKeyerBiasScale(bias, scale);
            for (const Rgb& fg : grid) {
                for (float balance : { 0.f, 0.5f, 1.f }) {
                    const float a = screenKeyerScreenAmountFloat(fg.c, screen.c, scale, balance);
                    ASSERT_FALSE(std::isnan(a));
                    ASSERT_FALSE(std::isinf(a));
                    ASSERT_GE(a, 0.f);
                    for (const float* g : gains) {
                        for (float m : { 0.f, 0.5f }) {
                            const float tonal = screenKeyerTonalGainFloat(fg.c, kRec709Luma, m, g[0], g[1], g[2]);
                            ASSERT_FALSE(std::isnan(tonal));
                            ASSERT_FALSE(std::isnan(screenKeyerMatteFloat(a, tonal)));
                        }
                    }
                    for (int i = 0; i < 3; ++i) {
                        ASSERT_FALSE(std::isnan(screenKeyerDespillFloat(fg.c[i], screen.c[i], a)));
                    }
                }
            }
        }
    }
}
