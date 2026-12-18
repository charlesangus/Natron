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

#ifndef Engine_Nodes_Keyer_ScreenKeyerMath_h
#define Engine_Nodes_Keyer_ScreenKeyerMath_h

#include "Global/Macros.h"

#include "Engine/Nodes/Keyer/KeyerFinish.h"

NATRON_NAMESPACE_ENTER

enum ScreenKeyerChannelEnum {
    eScreenKeyerChannelRed = 0,
    eScreenKeyerChannelGreen = 1,
    eScreenKeyerChannelBlue = 2,
};

/**
 * @brief The smallest bias channel the bias scale divides by. A bias picked from real foreground
 * can hold a 0 channel; flooring it keeps the scale finite and continuous instead of dividing by
 * zero.
 **/
const float kScreenKeyerMinBias = 1e-3f;

/**
 * @brief The primary channel of a screen colour: its largest channel, with ties going to green,
 * then blue, then red, so a grey or black screen resolves to green on the CPU and the GPU alike.
 **/
inline int
screenKeyerPrimaryChannel(const float screen[3])
{
    const float r = screen[eScreenKeyerChannelRed];
    const float g = screen[eScreenKeyerChannelGreen];
    const float b = screen[eScreenKeyerChannelBlue];

    if ((g >= b) && (g >= r)) {
        return eScreenKeyerChannelGreen;
    }
    if (b >= r) {
        return eScreenKeyerChannelBlue;
    }

    return eScreenKeyerChannelRed;
}

/**
 * @brief The balanced saturation of rgb on the primary channel: the primary minus a mix of the
 * other two, balance * min + (1 - balance) * max. A balance of 1 compares the primary with the
 * smaller of the other two, 0 with the larger, 0.5 with their average. The min and max are taken by
 * value, not by channel index, so the balance means the same thing whichever channel is primary.
 * A grey colour has a saturation of 0 at any balance.
 **/
inline float
screenKeyerSaturationFloat(const float rgb[3],
                           int primary,
                           float balance)
{
    const float a = rgb[(primary + 1) % 3];
    const float b = rgb[(primary + 2) % 3];
    const float lo = (a < b) ? a : b;
    const float hi = (a < b) ? b : a;
    const float loTerm = balance * lo;
    const float hiTerm = (1.f - balance) * hi;
    const float mix = loTerm + hiTerm;

    return rgb[primary] - mix;
}

/**
 * @brief The per-channel scale a bias colour applies: 0.5 / bias, so that 0.5 grey is identity.
 * Multiplying fg and screen by it divides both by the bias normalised to 0.5. The screen amount is
 * a ratio of saturations that scale together, so any grey bias is identity, and only the bias's
 * hue changes the key: the picked colour is treated as if it were neutral.
 **/
inline void
screenKeyerBiasScale(const float bias[3],
                     float scale[3])
{
    for (int i = 0; i < 3; ++i) {
        const float b = (bias[i] > kScreenKeyerMinBias) ? bias[i] : kScreenKeyerMinBias;
        scale[i] = 0.5f / b;
    }
}

/**
 * @brief The amount of screen in fg: saturation(fg') / saturation(screen'), where ' is the colour
 * times biasScale and both saturations are taken on the biased screen's primary channel. A screen
 * saturation of 0 or less (a grey or black screen) or a foreground saturation of 0 or less gives
 * 0, never a division. The amount is not clamped above: a pixel more saturated than the screen
 * holds more than 1, which drives the matte below 0 and lets the despill remove a brighter screen
 * completely.
 **/
inline float
screenKeyerScreenAmountFloat(const float fg[3],
                             const float screen[3],
                             const float biasScale[3],
                             float balance)
{
    const float fgBiased[3] = { fg[0] * biasScale[0], fg[1] * biasScale[1], fg[2] * biasScale[2] };
    const float screenBiased[3] = { screen[0] * biasScale[0], screen[1] * biasScale[1], screen[2] * biasScale[2] };
    const int primary = screenKeyerPrimaryChannel(screenBiased);
    const float screenSat = screenKeyerSaturationFloat(screenBiased, primary, balance);

    if (screenSat <= 0.f) {
        return 0.f;
    }
    const float fgSat = screenKeyerSaturationFloat(fgBiased, primary, balance);
    if (fgSat <= 0.f) {
        return 0.f;
    }

    return fgSat / screenSat;
}

/**
 * @brief The screen matte: 1 - gain * amount, where gain is the screen gain times the tonal gain.
 * A gain above 1 keys more. An amount of 0 gives exactly 1 at any gain, so opaque foreground and a
 * keyless screen stay opaque. Not clamped; the clip points bound it later.
 **/
inline float
screenKeyerMatteFloat(float amount,
                      float gain)
{
    // An infinite gain times an amount of 0 would be NaN.
    if (amount == 0.f) {
        return 1.f;
    }
    const float removed = gain * amount;

    return 1.f - removed;
}

inline float
screenKeyerSmoothStepFloat(float x)
{
    const float t = (x <= 0.f) ? 0.f : ((x >= 1.f) ? 1.f : x);
    const float ramp = 3.f - 2.f * t;

    return t * t * ramp;
}

/**
 * @brief The tonal gain for a Source pixel: shadowGain, midtonesGain or highlightsGain, blended by
 * where the Source's luminance Y sits relative to midtonesAt (m).
 *
 * With r = Y / m and s(x) the smoothstep 3x^2 - 2x^3 on x clamped to [0, 1]:
 * - r <= 1: gain = mid + (shadow - mid) * (1 - s(r));
 * - r > 1: gain = mid + (high - mid) * s(r - 1).
 * So black and below is all shadow, m is all midtone, 2m and above is all highlight.
 *
 * The weighting is on Y / m rather than on Y - m so that the bands scale with exposure: midtones
 * at 0.18 put the highlights from 0.36 up, which works for scene-linear plates where values above
 * 1 are ordinary. Smoothstep has zero slope at each band's centre and edge, so the gain and its
 * first derivative are continuous and a gradient across the plate shows no Mach band where one
 * band hands over to the next. Each side is written as mid plus an offset, so gains all equal to g
 * return exactly g and gains of 1 are an exact identity. A midtonesAt of 0 or less has no shadow
 * band above black: positive Y is highlight, the rest shadow.
 *
 * The result multiplies the screen gain rather than the matte, so a tonal gain above 1 keys more
 * in its band, as the screen gain does, and opaque foreground stays exactly opaque.
 **/
inline float
screenKeyerTonalGainFloat(const float source[3],
                          const float lumaWeights[3],
                          float midtonesAt,
                          float shadowGain,
                          float midtonesGain,
                          float highlightsGain)
{
    const float y = keyerLuma(source[0], source[1], source[2], lumaWeights);

    if (midtonesAt <= 0.f) {
        return (y > 0.f) ? highlightsGain : shadowGain;
    }
    const float r = y / midtonesAt;
    if (r <= 1.f) {
        const float weight = 1.f - screenKeyerSmoothStepFloat(r);
        const float offset = (shadowGain - midtonesGain) * weight;

        return midtonesGain + offset;
    }
    const float weight = screenKeyerSmoothStepFloat(r - 1.f);
    const float offset = (highlightsGain - midtonesGain) * weight;

    return midtonesGain + offset;
}

/**
 * @brief Screen subtraction of one channel: fg minus the screen times the amount of screen in the
 * pixel. The amount comes from screenKeyerScreenAmountFloat with the despill bias's scale (the
 * alpha bias's when they are ganged), without the screen or tonal gains, which shape the matte
 * only. A pure screen pixel, or one that is the screen times any positive factor, goes to 0.
 * Nothing is clamped.
 **/
inline float
screenKeyerDespillFloat(float fg,
                        float screen,
                        float amount)
{
    const float spill = amount * screen;

    return fg - spill;
}

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Keyer_ScreenKeyerMath_h
