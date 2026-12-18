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
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Keyer/ColorDifferenceMath.h"

NATRON_NAMESPACE_USING

namespace {

struct Rgb {
    float c[3];
};

const float kGridValues[] = { -0.5f, 0.f, 0.1f, 0.25f, 0.5f, 0.9f, 1.f, 4.f };

std::vector<Rgb>
fgGrid()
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

struct Weights {
    float red;
    float blueGreen;
};

const Weights kWeights[] = { { 0.5f, 0.5f }, { 1.f, 0.f }, { 0.f, 1.f }, { 0.3f, 0.8f } };

double
referenceDifference(const double rgb[3],
                    int screenChannel,
                    double redWeight,
                    double blueGreenWeight)
{
    const int complement = (screenChannel == 1) ? 2 : 1;

    return rgb[screenChannel] - redWeight * rgb[0] - blueGreenWeight * rgb[complement];
}

double
referenceAlpha(const float fgF[3],
               const float screenF[3],
               int screenChannel,
               double redWeight,
               double blueGreenWeight)
{
    const double fg[3] = { fgF[0], fgF[1], fgF[2] };
    const double screen[3] = { screenF[0], screenF[1], screenF[2] };

    if (screen[screenChannel] <= 0.) {
        return 1.;
    }
    const double fgKey = referenceDifference(fg, screenChannel, redWeight, blueGreenWeight);
    if (fgKey <= 0.) {
        return 1.;
    }
    const double screenKey = referenceDifference(screen, screenChannel, redWeight, blueGreenWeight);
    if (screenKey <= 0.) {
        return 1.;
    }

    return 1. - fgKey / screenKey;
}

int
referencePick(const float screen[3])
{
    return ((double)screen[1] >= (double)screen[2]) ? 1 : 2;
}

double
referenceRamp(double x)
{
    return (std::min)(1., (std::max)(0., 2. * x - 1.));
}

double
referenceAutolevel(const float rgbF[3],
                   int screenChannel,
                   bool keepYellow,
                   bool keepCyan,
                   bool keepMagenta)
{
    const int complement = (screenChannel == 1) ? 2 : 1;
    const double s = rgbF[screenChannel];
    const double red = rgbF[0];
    const double other = rgbF[complement];
    const double p = (std::max)(red, other);
    const double l = (std::min)(red, other);

    if ((s <= p) || (s <= 0.)) {
        return s;
    }
    const bool partnerIsRed = red > other;
    const bool keep = partnerIsRed ? ((screenChannel == 2) ? keepMagenta : keepYellow) : keepCyan;
    if (keep) {
        return s;
    }
    const double weight = referenceRamp((p - l) / (s - l)) * referenceRamp((s - l) / s);

    return s - weight * (s - p);
}

void
expectNear(double reference,
           float actual,
           const char* what,
           const Rgb& fg,
           const float screen[3])
{
    ASSERT_FALSE(std::isnan(actual)) << what;
    const double tolerance = 2e-5 * (std::max)(1., std::fabs(reference));
    EXPECT_NEAR(reference, (double)actual, tolerance) << what << " fg (" << fg.c[0] << ", " << fg.c[1] << ", " << fg.c[2]
                                                      << ") screen (" << screen[0] << ", " << screen[1] << ", " << screen[2] << ")";
}

void
checkAlphaGrid(const float screen[3],
               int screenChannel)
{
    const std::vector<Rgb> grid = fgGrid();
    for (const Weights& w : kWeights) {
        for (const Rgb& fg : grid) {
            const double reference = referenceAlpha(fg.c, screen, screenChannel, w.red, w.blueGreen);
            const float actual = colorDifferenceAlphaFloat(fg.c, screen, screenChannel, w.red, w.blueGreen);
            expectNear(reference, actual, "alpha", fg, screen);
        }
    }
}

const float kPickScreens[][3] = {
    { 0.1f, 0.2f, 0.9f },
    { 0.15f, 0.8f, 0.2f },
    { 0.2f, 0.6f, 0.6f },
    { 0.5f, 3.f, 0.4f },
    { 0.3f, 0.3f, 0.3f },
    { 0.f, 0.f, 0.f },
    { 0.9f, 0.1f, 0.2f },
};

bool
isSaturatedSecondary(const float rgb[3],
                     int screenChannel)
{
    const int complement = (screenChannel == 1) ? 2 : 1;
    const double s = rgb[screenChannel];
    const double p = (std::max)(rgb[0], rgb[complement]);
    const double l = (std::min)(rgb[0], rgb[complement]);

    return (s > p) && (s > 0.) && ((p - l) / (s - l) > 0.5) && ((s - l) / s > 0.5);
}

float
autolevel(const float rgb[3],
          int screenChannel,
          bool keepYellow = false,
          bool keepCyan = false,
          bool keepMagenta = false)
{
    return colorDifferenceAutolevelScreenFloat(rgb, screenChannel, keepYellow, keepCyan, keepMagenta);
}

} // namespace

TEST(ColorDifferenceMath, BlueScreenMatchesReference)
{
    const float screen[3] = { 0.f, 0.f, 1.f };
    checkAlphaGrid(screen, eColorDifferenceChannelBlue);
    const float tinted[3] = { 0.1f, 0.2f, 0.9f };
    checkAlphaGrid(tinted, eColorDifferenceChannelBlue);
}

TEST(ColorDifferenceMath, GreenScreenMatchesReference)
{
    const float screen[3] = { 0.f, 1.f, 0.f };
    checkAlphaGrid(screen, eColorDifferenceChannelGreen);
    const float tinted[3] = { 0.15f, 0.8f, 0.2f };
    checkAlphaGrid(tinted, eColorDifferenceChannelGreen);
}

TEST(ColorDifferenceMath, PickMatchesReference)
{
    for (const float* screen : kPickScreens) {
        const int channel = colorDifferencePickScreenChannel(screen);
        EXPECT_EQ(referencePick(screen), channel);
        checkAlphaGrid(screen, channel);
    }
}

TEST(ColorDifferenceMath, PickDerivesTheScreenType)
{
    const float blue[3] = { 0.1f, 0.2f, 0.9f };
    const float green[3] = { 0.15f, 0.8f, 0.2f };
    const float tie[3] = { 0.2f, 0.6f, 0.6f };

    EXPECT_EQ(eColorDifferenceChannelBlue, colorDifferencePickScreenChannel(blue));
    EXPECT_EQ(eColorDifferenceChannelGreen, colorDifferencePickScreenChannel(green));
    EXPECT_EQ(eColorDifferenceChannelGreen, colorDifferencePickScreenChannel(tie));
}

TEST(ColorDifferenceMath, ScreenKeysToZeroAndHdrAlphaIsUnclamped)
{
    const float screen[3] = { 0.1f, 0.2f, 0.9f };

    EXPECT_NEAR(0.f, colorDifferenceAlphaFloat(screen, screen, eColorDifferenceChannelBlue, 0.5f, 0.5f), 1e-6f);
    const float brighterBlue[3] = { 0.f, 0.f, 4.f };
    const float alpha = colorDifferenceAlphaFloat(brighterBlue, screen, eColorDifferenceChannelBlue, 0.5f, 0.5f);
    EXPECT_LT(alpha, 0.f);
    const float red[3] = { 1.f, 0.f, 0.f };
    EXPECT_EQ(1.f, colorDifferenceAlphaFloat(red, screen, eColorDifferenceChannelBlue, 0.5f, 0.5f));
}

TEST(ColorDifferenceMath, ZeroDifferencesYieldOneWithoutNaN)
{
    const float black[3] = { 0.f, 0.f, 0.f };
    const float grey[3] = { 0.3f, 0.3f, 0.3f };
    const float blue[3] = { 0.f, 0.f, 1.f };

    EXPECT_EQ(1.f, colorDifferenceAlphaFloat(black, black, eColorDifferenceChannelBlue, 0.5f, 0.5f));
    EXPECT_EQ(1.f, colorDifferenceAlphaFloat(grey, grey, eColorDifferenceChannelGreen, 0.5f, 0.5f));
    EXPECT_EQ(1.f, colorDifferenceAlphaFloat(blue, grey, eColorDifferenceChannelBlue, 0.5f, 0.5f));
    EXPECT_EQ(1.f, colorDifferenceAlphaFloat(black, blue, eColorDifferenceChannelBlue, 0.5f, 0.5f));
    EXPECT_EQ(1.f, colorDifferenceAlphaFloat(blue, black, eColorDifferenceChannelBlue, 0.f, 0.f));

    const std::vector<Rgb> grid = fgGrid();
    for (const Rgb& fg : grid) {
        for (const Rgb& screen : grid) {
            for (int channel = eColorDifferenceChannelGreen; channel <= eColorDifferenceChannelBlue; ++channel) {
                const float alpha = colorDifferenceAlphaFloat(fg.c, screen.c, channel, 0.5f, 0.5f);
                ASSERT_FALSE(std::isnan(alpha));
                ASSERT_FALSE(std::isinf(alpha));
                ASSERT_FALSE(std::isnan(autolevel(fg.c, channel)));
                ASSERT_FALSE(std::isnan(colorDifferenceScreenSubtractFloat(fg.c[0], screen.c[0], alpha)));
            }
        }
    }
}

TEST(ColorDifferenceMath, ScreenSubtractionMatchesReference)
{
    const float alphas[] = { -0.5f, 0.f, 0.25f, 0.5f, 1.f };
    const std::vector<Rgb> grid = fgGrid();
    for (const Rgb& fg : grid) {
        for (float alpha : alphas) {
            for (int i = 0; i < 3; ++i) {
                const float screen = fg.c[(i + 1) % 3];
                const double reference = (double)fg.c[i] - (1. - (double)alpha) * (double)screen;
                const float actual = colorDifferenceScreenSubtractFloat(fg.c[i], screen, alpha);
                EXPECT_NEAR(reference, (double)actual, 2e-6 * (std::max)(1., std::fabs(reference)));
            }
        }
    }
    EXPECT_EQ(4.f, colorDifferenceScreenSubtractFloat(4.f, 0.9f, 1.f));
    EXPECT_FLOAT_EQ(-0.9f, colorDifferenceScreenSubtractFloat(0.f, 0.9f, 0.f));
}

TEST(ColorDifferenceMath, AutolevelsMatchesReference)
{
    const std::vector<Rgb> grid = fgGrid();
    const float noScreen[3] = { 0.f, 0.f, 0.f };
    for (int channel = eColorDifferenceChannelGreen; channel <= eColorDifferenceChannelBlue; ++channel) {
        for (int keeps = 0; keeps < 8; ++keeps) {
            const bool keepYellow = (keeps & 1) != 0;
            const bool keepCyan = (keeps & 2) != 0;
            const bool keepMagenta = (keeps & 4) != 0;
            for (const Rgb& fg : grid) {
                const double reference = referenceAutolevel(fg.c, channel, keepYellow, keepCyan, keepMagenta);
                const float actual = colorDifferenceAutolevelScreenFloat(fg.c, channel, keepYellow, keepCyan, keepMagenta);
                expectNear(reference, actual, "autolevel", fg, noScreen);
            }
        }
    }
}

TEST(ColorDifferenceMath, AutolevelsChangesOnlySaturatedSecondaries)
{
    const std::vector<Rgb> grid = fgGrid();
    for (int channel = eColorDifferenceChannelGreen; channel <= eColorDifferenceChannelBlue; ++channel) {
        for (const Rgb& fg : grid) {
            const float s = fg.c[channel];
            const float limited = autolevel(fg.c, channel);
            // Grid points can sit exactly on a ramp threshold, where float rounding may leave a
            // weight of one ulp; that is still "unchanged" for this check.
            const float slack = 1e-6f * (std::max)(1.f, std::fabs(s));
            if (!isSaturatedSecondary(fg.c, channel)) {
                EXPECT_NEAR(s, limited, slack) << "channel " << channel << " fg (" << fg.c[0] << ", " << fg.c[1] << ", " << fg.c[2] << ")";
            } else {
                const int complement = (channel == 1) ? 2 : 1;
                const float p = (std::max)(fg.c[0], fg.c[complement]);
                EXPECT_LE(limited, s);
                EXPECT_GE(limited, p - slack);
            }
        }
    }

    const float blueScreen[3] = { 0.f, 0.f, 1.f };
    const float tintedBlue[3] = { 0.1f, 0.2f, 0.9f };
    const float greyish[3] = { 0.6f, 0.5f, 0.65f };
    const float red[3] = { 1.f, 0.05f, 0.f };
    const float yellow[3] = { 0.9f, 1.f, 0.05f };
    EXPECT_EQ(1.f, autolevel(blueScreen, eColorDifferenceChannelBlue));
    EXPECT_EQ(0.9f, autolevel(tintedBlue, eColorDifferenceChannelBlue));
    EXPECT_EQ(0.65f, autolevel(greyish, eColorDifferenceChannelBlue));
    EXPECT_EQ(0.f, autolevel(red, eColorDifferenceChannelBlue));
    EXPECT_EQ(0.05f, autolevel(yellow, eColorDifferenceChannelBlue));

    const float magenta[3] = { 0.9f, 0.05f, 1.f };
    EXPECT_LT(autolevel(magenta, eColorDifferenceChannelBlue), 1.f);
    const float alphaBefore = colorDifferenceAlphaFloat(magenta, blueScreen, eColorDifferenceChannelBlue, 0.5f, 0.5f);
    const float limitedMagenta[3] = { magenta[0], magenta[1], autolevel(magenta, eColorDifferenceChannelBlue) };
    const float alphaAfter = colorDifferenceAlphaFloat(limitedMagenta, blueScreen, eColorDifferenceChannelBlue, 0.5f, 0.5f);
    EXPECT_GT(alphaAfter, alphaBefore);
}

TEST(ColorDifferenceMath, EachKeepToggleExemptsItsSecondary)
{
    const float magenta[3] = { 0.9f, 0.05f, 1.f };
    const float blueCyan[3] = { 0.05f, 0.9f, 1.f };
    const float yellow[3] = { 0.9f, 1.f, 0.05f };
    const float greenCyan[3] = { 0.05f, 1.f, 0.9f };
    const int blue = eColorDifferenceChannelBlue;
    const int green = eColorDifferenceChannelGreen;

    EXPECT_EQ(1.f, autolevel(magenta, blue, false, false, true));
    EXPECT_LT(autolevel(magenta, blue, true, true, false), 1.f);

    EXPECT_EQ(1.f, autolevel(blueCyan, blue, false, true, false));
    EXPECT_LT(autolevel(blueCyan, blue, true, false, true), 1.f);

    EXPECT_EQ(1.f, autolevel(yellow, green, true, false, false));
    EXPECT_LT(autolevel(yellow, green, false, true, true), 1.f);

    EXPECT_EQ(1.f, autolevel(greenCyan, green, false, true, false));
    EXPECT_LT(autolevel(greenCyan, green, true, false, true), 1.f);
}
