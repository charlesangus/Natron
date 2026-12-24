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

#include <cmath>

#include <gtest/gtest.h>

#include "Engine/Nodes/Keyer/KeyerFinish.h"

NATRON_NAMESPACE_USING

namespace {

const double kWeights[3] = { 0.2126729, 0.7151522, 0.0721750 };
const float kWeightsF[3] = { 0.2126729f, 0.7151522f, 0.0721750f };
const float kValues[] = { -0.5f, 0.f, 0.5f, 1.f, 4.f };
const int kNumValues = 5;

double
refLuma(double r,
        double g,
        double b)
{
    return kWeights[0] * r + kWeights[1] * g + kWeights[2] * b;
}

double
refClip(double m,
        double black,
        double white)
{
    if (m <= black) {
        return 0.;
    }
    if (m >= white) {
        return 1.;
    }
    return (m - black) / (white - black);
}

double
refReplace(int mode,
           double fg,
           double color,
           double fgLuma,
           double diff)
{
    if (mode == 1) {
        return fg * diff;
    }
    if (mode == 2) {
        return color * diff;
    }
    if (mode == 3) {
        return color * diff * fgLuma;
    }
    return 0.;
}

void
expectNear(double expected,
           float actual)
{
    EXPECT_NEAR(expected, (double)actual, 1e-5 * (1. + std::fabs(expected)));
}

} // namespace

TEST(KeyerFinish, ClipMatteMatchesReference)
{
    const float blacks[] = { 0.f, 0.2f, 0.5f };
    const float whites[] = { 0.5f, 1.f, 2.f };

    for (int bi = 0; bi < 3; ++bi) {
        for (int wi = 0; wi < 3; ++wi) {
            if (blacks[bi] > whites[wi]) {
                continue;
            }
            for (int i = 0; i < kNumValues; ++i) {
                expectNear(refClip(kValues[i], blacks[bi], whites[wi]), keyerClipMatte(kValues[i], blacks[bi], whites[wi]));
            }
        }
    }
}

TEST(KeyerFinish, ClipDefaultsBoundTheMatte)
{
    EXPECT_EQ(0.f, keyerClipMatte(-0.5f, 0.f, 1.f));
    EXPECT_EQ(0.f, keyerClipMatte(0.f, 0.f, 1.f));
    EXPECT_EQ(0.5f, keyerClipMatte(0.5f, 0.f, 1.f));
    EXPECT_EQ(1.f, keyerClipMatte(1.f, 0.f, 1.f));
    EXPECT_EQ(1.f, keyerClipMatte(4.f, 0.f, 1.f));
}

TEST(KeyerFinish, ClipEqualPointsIsAHardStepWithoutNaN)
{
    EXPECT_EQ(0.f, keyerClipMatte(0.5f, 0.5f, 0.5f));
    EXPECT_EQ(0.f, keyerClipMatte(0.4f, 0.5f, 0.5f));
    EXPECT_EQ(1.f, keyerClipMatte(0.6f, 0.5f, 0.5f));
}

TEST(KeyerFinish, SoftReplaceColorHasUnitLuminance)
{
    const float colors[][3] = { { 0.5f, 0.5f, 0.5f }, { 4.f, 1.f, 0.f }, { 1.f, 0.5f, -0.5f }, { 0.f, 0.f, 0.f } };

    for (int c = 0; c < 4; ++c) {
        float out[3];

        keyerSoftReplaceColor(colors[c], kWeightsF, out);
        const double l = refLuma(colors[c][0], colors[c][1], colors[c][2]);

        for (int i = 0; i < 3; ++i) {
            expectNear(l == 0. ? 1. : colors[c][i] / l, out[i]);
        }
    }
}

TEST(KeyerFinish, ReplaceAddMatchesReferenceAndPassesHdr)
{
    for (int mode = 0; mode < 4; ++mode) {
        for (int a = 0; a < kNumValues; ++a) {
            for (int b = 0; b < kNumValues; ++b) {
                for (int c = 0; c < kNumValues; ++c) {
                    const float fg = kValues[a];
                    const float color = kValues[b];
                    const float diff = kValues[c];
                    const float fgLuma = 4.f;

                    expectNear(refReplace(mode, fg, color, fgLuma, diff), keyerReplaceAdd((KeyerReplaceMode)mode, fg, color, fgLuma, diff));
                }
            }
        }
    }
}

TEST(KeyerFinish, ReplaceAddKeepsValuesAboveOne)
{
    EXPECT_EQ(4.f, keyerReplaceAdd(eKeyerReplaceSource, 4.f, 0.f, 0.f, 1.f));
    EXPECT_EQ(4.f, keyerReplaceAdd(eKeyerReplaceHardColor, 0.f, 4.f, 0.f, 1.f));
    EXPECT_EQ(8.f, keyerReplaceAdd(eKeyerReplaceSoftColor, 0.f, 2.f, 4.f, 1.f));
    EXPECT_EQ(0.f, keyerReplaceAdd(eKeyerReplaceNone, 4.f, 4.f, 4.f, 4.f));
}

TEST(KeyerFinish, SoftReplaceMatchesForegroundLuminance)
{
    const float fg[3] = { 4.f, 2.f, 1.f };
    const float color[3] = { 0.2f, 0.5f, 0.9f };
    float soft[3];

    keyerSoftReplaceColor(color, kWeightsF, soft);
    const float l = keyerLuma(fg[0], fg[1], fg[2], kWeightsF);
    float added[3];

    for (int i = 0; i < 3; ++i) {
        added[i] = keyerReplaceAdd(eKeyerReplaceSoftColor, fg[i], soft[i], l, 1.f);
    }
    expectNear(l, keyerLuma(added[0], added[1], added[2], kWeightsF));
}

TEST(KeyerFinish, MaskValueMatchesReference)
{
    for (int a = 0; a < kNumValues; ++a) {
        for (int b = 0; b < kNumValues; ++b) {
            const float r = kValues[a];
            const float g = kValues[b];
            const float bl = kValues[(a + b) % kNumValues];
            const float al = kValues[(a * 2 + b) % kNumValues];
            const double l = refLuma(r, g, bl);

            EXPECT_EQ(0.f, keyerMaskValue(eKeyerMaskNone, r, g, bl, al, kWeightsF));
            expectNear(l, keyerMaskValue(eKeyerMaskLuminance, r, g, bl, al, kWeightsF));
            expectNear(1. - l, keyerMaskValue(eKeyerMaskInvertedLuminance, r, g, bl, al, kWeightsF));
            expectNear(al, keyerMaskValue(eKeyerMaskAlpha, r, g, bl, al, kWeightsF));
            expectNear(1. - al, keyerMaskValue(eKeyerMaskInvertedAlpha, r, g, bl, al, kWeightsF));
        }
    }
}

TEST(KeyerFinish, InsideWithSourceAlpha)
{
    for (int a = 0; a < kNumValues; ++a) {
        for (int b = 0; b < kNumValues; ++b) {
            const float inside = kValues[a];
            const float alpha = kValues[b];

            EXPECT_EQ(inside, keyerInsideWithSourceAlpha(eKeyerSourceAlphaIgnore, inside, alpha));
            EXPECT_EQ(inside, keyerInsideWithSourceAlpha(eKeyerSourceAlphaNormal, inside, alpha));
            EXPECT_EQ(inside > alpha ? inside : alpha, keyerInsideWithSourceAlpha(eKeyerSourceAlphaAddToInside, inside, alpha));
        }
    }
}

TEST(KeyerFinish, CombineMatchesReference)
{
    for (int a = 0; a < kNumValues; ++a) {
        for (int i = 0; i < kNumValues; ++i) {
            for (int o = 0; o < kNumValues; ++o) {
                const double alpha = kValues[a];
                const double inside = kValues[i];
                const double outside = kValues[o];
                double ra = alpha;
                double rdiff = 0.;
                double rscale = 1.;

                if (inside > 0. && ra < inside) {
                    rdiff = inside - ra;
                    ra = inside;
                }
                if (outside > 0. && ra > 1. - outside) {
                    rscale = (ra == 0.) ? 0. : (1. - outside) / ra;
                    ra = 1. - outside;
                }
                const KeyerCombined c = keyerCombineMasks(kValues[a], kValues[i], kValues[o], eKeyerSourceAlphaIgnore, 0.f);

                expectNear(ra, c.alpha);
                expectNear(rdiff, c.insideDiff);
                expectNear(rscale, c.colorScale);
            }
        }
    }
}

TEST(KeyerFinish, OutsideWinsOverInside)
{
    const KeyerCombined c = keyerCombineMasks(0.f, 1.f, 1.f, eKeyerSourceAlphaIgnore, 0.f);

    EXPECT_EQ(0.f, c.alpha);
    EXPECT_EQ(1.f, c.insideDiff);
}

TEST(KeyerFinish, NormalSourceAlphaMultiplies)
{
    const KeyerCombined c = keyerCombineMasks(0.5f, 0.f, 0.f, eKeyerSourceAlphaNormal, 0.5f);

    EXPECT_EQ(0.25f, c.alpha);
    EXPECT_EQ(0.5f, c.colorScale);

    const KeyerCombined one = keyerCombineMasks(0.5f, 0.f, 0.f, eKeyerSourceAlphaNormal, 1.f);

    EXPECT_EQ(0.5f, one.alpha);
    EXPECT_EQ(1.f, one.colorScale);

    const KeyerCombined ignored = keyerCombineMasks(0.5f, 0.f, 0.f, eKeyerSourceAlphaIgnore, 0.f);

    EXPECT_EQ(0.5f, ignored.alpha);
}

TEST(KeyerFinish, StatusGrey)
{
    for (int i = 0; i < kNumValues; ++i) {
        const double a = kValues[i];
        const double expected = a <= 0. ? 0. : (a >= 1. ? 1. : 0.5);

        EXPECT_EQ((float)expected, keyerStatusGrey(kValues[i]));
    }
    EXPECT_EQ(0.5f, keyerStatusGrey(0.25f));
    EXPECT_EQ(0.5f, keyerStatusGrey(0.999f));
}
