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

#ifndef Engine_Nodes_Keyer_ColorDifferenceMath_h
#define Engine_Nodes_Keyer_ColorDifferenceMath_h

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

enum ColorDifferenceChannelEnum {
    eColorDifferenceChannelRed = 0,
    eColorDifferenceChannelGreen = 1,
    eColorDifferenceChannelBlue = 2,
};

/**
 * @brief The screen channel a picked screen colour keys on: green when its green is at least its
 * blue, else blue. A tie goes to green, matching the primary tie order the other keyers use.
 **/
inline int
colorDifferencePickScreenChannel(const float screen[3])
{
    return (screen[eColorDifferenceChannelGreen] >= screen[eColorDifferenceChannelBlue]) ? eColorDifferenceChannelGreen : eColorDifferenceChannelBlue;
}

/**
 * @brief The colour difference of rgb on screenChannel (green or blue): that channel minus
 * redWeight times red and blueGreenWeight times the complementary channel (blue for green, green
 * for blue). It rounds once per operation, as the GPU kernel computes it.
 **/
inline float
colorDifferenceFloat(const float rgb[3],
                     int screenChannel,
                     float redWeight,
                     float blueGreenWeight)
{
    const int complement = (eColorDifferenceChannelGreen + eColorDifferenceChannelBlue) - screenChannel;
    const float redTerm = rgb[eColorDifferenceChannelRed] * redWeight;
    const float complementTerm = rgb[complement] * blueGreenWeight;
    const float minusRed = rgb[screenChannel] - redTerm;

    return minusRed - complementTerm;
}

/**
 * @brief The colour-difference alpha: 1 minus the foreground's colour difference over the screen
 * colour's. A screen channel, foreground difference or screen difference of 0 or less yields 1, so
 * a grey or black screen keys nothing and no division by zero happens. Alpha is not clamped: a
 * foreground more saturated than the screen goes negative.
 **/
inline float
colorDifferenceAlphaFloat(const float fg[3],
                          const float screen[3],
                          int screenChannel,
                          float redWeight,
                          float blueGreenWeight)
{
    if (screen[screenChannel] <= 0.f) {
        return 1.f;
    }
    const float fgKey = colorDifferenceFloat(fg, screenChannel, redWeight, blueGreenWeight);
    if (fgKey <= 0.f) {
        return 1.f;
    }
    const float screenKey = colorDifferenceFloat(screen, screenChannel, redWeight, blueGreenWeight);
    if (screenKey <= 0.f) {
        return 1.f;
    }
    const float ratio = fgKey / screenKey;

    return 1.f - ratio;
}

/**
 * @brief Screen subtraction of one channel: fg minus (1 - alpha) times the screen. Nothing is
 * clamped, so scene-linear values above 1 and below 0 pass through.
 **/
inline float
colorDifferenceScreenSubtractFloat(float fg,
                                   float screen,
                                   float alpha)
{
    const float coverage = 1.f - alpha;
    const float spill = coverage * screen;

    return fg - spill;
}

inline float
colorDifferenceUnitRampFloat(float x)
{
    const float t = 2.f * x - 1.f;

    if (t <= 0.f) {
        return 0.f;
    }
    if (t >= 1.f) {
        return 1.f;
    }

    return t;
}

/**
 * @brief Autolevels: the screen channel of rgb after limiting it towards the larger of the other
 * two channels where the pixel is a saturated secondary colour containing the screen colour.
 *
 * A colour difference keys a secondary that contains the screen channel (magenta or cyan on blue,
 * yellow or cyan on green) as partly screen, so a saturated foreground edge against the screen
 * turns into a hard, too-transparent band. Pulling the screen channel down to its partner channel
 * there removes that band without touching the screen itself or the weights' effect elsewhere.
 *
 * With S the screen channel, P the larger and L the smaller of the other two:
 * - hue = (P - L) / (S - L) is 0 on the screen primary and 1 on the secondary S + P;
 * - saturation = (S - L) / S;
 * - weight = ramp(hue) * ramp(saturation), ramp(x) = clamp(2x - 1, 0, 1);
 * - result = S - weight * (S - P).
 * Only pixels with S > P and S > 0 change, and only once they sit nearer the secondary than the
 * primary and are more than half saturated. Both ramps are continuous, so the correction never
 * introduces a hard edge of its own. The secondary is named by P's channel; its keep switch
 * leaves it untouched.
 *
 * The corrected colour replaces the foreground everywhere downstream: the colour-difference key,
 * the luminances that luminance match and luminance level read, and screen subtraction. Keying the
 * corrected colour but subtracting from the original would leave the very screen-channel excess
 * the correction removed, a screen-coloured fringe on exactly the edges it was meant to fix.
 **/
inline float
colorDifferenceAutolevelScreenFloat(const float rgb[3],
                                    int screenChannel,
                                    bool keepYellow,
                                    bool keepCyan,
                                    bool keepMagenta)
{
    const int complement = (eColorDifferenceChannelGreen + eColorDifferenceChannelBlue) - screenChannel;
    const float s = rgb[screenChannel];
    const float red = rgb[eColorDifferenceChannelRed];
    const float other = rgb[complement];
    const bool partnerIsRed = red > other;
    const float p = partnerIsRed ? red : other;
    const float l = partnerIsRed ? other : red;

    if ((s <= p) || (s <= 0.f)) {
        return s;
    }
    bool keep;
    if (partnerIsRed) {
        keep = (screenChannel == eColorDifferenceChannelBlue) ? keepMagenta : keepYellow;
    } else {
        keep = keepCyan;
    }
    if (keep) {
        return s;
    }
    const float chroma = s - l;
    const float hue = (p - l) / chroma;
    const float saturation = chroma / s;
    const float weight = colorDifferenceUnitRampFloat(hue) * colorDifferenceUnitRampFloat(saturation);
    const float excess = s - p;
    const float limit = weight * excess;

    return s - limit;
}

/**
 * @brief Luminance match: rescales the key's transparency (1 - alpha) by how the foreground's
 * luminance compares with the screen's, so that areas brighter than the screen stay opaque.
 *
 * With Yf and Ys the foreground and screen luminances and r the screen range:
 * - gain = Ys / (r * max(Yf, Ys));
 * - result = max(1 - (1 - alpha) * gain, min(alpha, 0)).
 * A colour difference cannot tell a bright, washed-out foreground (a reflection, a highlight
 * through glass) from screen, but its luminance can. The screen range sets how bright a pixel may
 * be and still count as screen: Ys / r. Brighter pixels get a gain below 1 and move towards opaque
 * in proportion to their excess. Pixels no brighter than the screen get 1 / r, so at the default
 * range of 1 they are untouched and dark foreground keeps its key. Lowering the range raises their
 * gain, which drives the residual alpha of a noisy screen to 0 and hardens matte edges; pushed far
 * enough it also removes partly transparent dark foreground. Scaling transparency, rather than
 * adding to alpha, leaves opaque pixels exactly opaque and keeps everything continuous in Yf and r.
 * The floor stops the gain from driving alpha below 0 further than the key already was, so a range
 * at or near 0 tends to that floor instead of to minus infinity. A screen luminance of 0 or less
 * gives nothing to match, and the alpha passes through.
 **/
inline float
colorDifferenceLuminanceMatchFloat(float alpha,
                                   float fgLuma,
                                   float screenLuma,
                                   bool enabled,
                                   float screenRange)
{
    if (!enabled || (alpha >= 1.f) || (screenLuma <= 0.f)) {
        return alpha;
    }
    const float lowest = (alpha < 0.f) ? alpha : 0.f;
    const float brightest = (fgLuma > screenLuma) ? fgLuma : screenLuma;
    const float allowed = screenRange * brightest;
    if (allowed <= 0.f) {
        return lowest;
    }
    const float transparency = 1.f - alpha;
    const float scaled = transparency * screenLuma;
    const float gained = scaled / allowed;
    const float matched = 1.f - gained;

    return (matched > lowest) ? matched : lowest;
}

/**
 * @brief Luminance level: firms up the key where the foreground is lighter than the screen, by
 * dividing its transparency by one plus the level times the foreground's luminance excess over the
 * screen, measured in units of the screen's luminance:
 * - excess = max(Yf - Ys, 0) / Ys;
 * - result = 1 - (1 - alpha) / (1 + level * excess).
 * The excess is relative to the screen, so the effect does not depend on exposure. The level is a
 * strength: 0, the default, changes nothing even when enabled, and the result approaches 1 but
 * never passes it however bright the pixel. Pixels no lighter than the screen, opaque pixels, a
 * level of 0 or less and a screen luminance of 0 or less all pass through.
 **/
inline float
colorDifferenceLuminanceLevelFloat(float alpha,
                                   float fgLuma,
                                   float screenLuma,
                                   bool enabled,
                                   float level)
{
    if (!enabled || (alpha >= 1.f) || (screenLuma <= 0.f) || (level <= 0.f) || (fgLuma <= screenLuma)) {
        return alpha;
    }
    const float above = fgLuma - screenLuma;
    const float excess = above / screenLuma;
    const float boost = level * excess;
    const float divisor = 1.f + boost;
    const float transparency = 1.f - alpha;
    const float remaining = transparency / divisor;

    return 1.f - remaining;
}

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Keyer_ColorDifferenceMath_h
