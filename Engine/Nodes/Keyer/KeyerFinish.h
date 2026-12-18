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

#ifndef Engine_Nodes_Keyer_KeyerFinish_h
#define Engine_Nodes_Keyer_KeyerFinish_h

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief How colour is filled in where a matte was raised. Source adds the foreground, Hard Color
 * the replace colour, and Soft Color the replace colour scaled to the foreground's luminance.
 **/
enum KeyerReplaceMode {
    eKeyerReplaceNone = 0,
    eKeyerReplaceSource = 1,
    eKeyerReplaceHardColor = 2,
    eKeyerReplaceSoftColor = 3
};

enum KeyerSourceAlphaMode {
    eKeyerSourceAlphaIgnore = 0,
    eKeyerSourceAlphaAddToInside = 1,
    eKeyerSourceAlphaNormal = 2
};

enum KeyerMaskComponent {
    eKeyerMaskNone = 0,
    eKeyerMaskLuminance = 1,
    eKeyerMaskInvertedLuminance = 2,
    eKeyerMaskAlpha = 3,
    eKeyerMaskInvertedAlpha = 4
};

/**
 * @brief The luminance of a colour for the given luma weights. Nothing is clamped.
 **/
inline float
keyerLuma(float r,
          float g,
          float b,
          const float weights[3])
{
    return weights[0] * r + weights[1] * g + weights[2] * b;
}

/**
 * @brief Maps a matte so that clipBlack and below give 0 and clipWhite and above give 1, linear
 * between. The black test comes first, so equal clip points make a hard step at that value that
 * takes the white side only above it. The division is reached only when black < matte < white.
 * This is the only bound the finishing maths applies; everything else passes HDR through.
 **/
inline float
keyerClipMatte(float matte,
               float clipBlack,
               float clipWhite)
{
    if (matte <= clipBlack) {
        return 0.f;
    }
    if (matte >= clipWhite) {
        return 1.f;
    }
    const float num = matte - clipBlack;
    const float den = clipWhite - clipBlack;

    return num / den;
}

/**
 * @brief The soft-replace colour: scaled so its luminance is 1, so that multiplying it by the
 * foreground's luminance matches the foreground. A colour with zero luminance becomes white
 * rather than dividing by zero. Other replace modes use the colour as it is.
 **/
inline void
keyerSoftReplaceColor(const float color[3],
                      const float weights[3],
                      float out[3])
{
    const float l = keyerLuma(color[0], color[1], color[2], weights);

    if (l == 0.f) {
        out[0] = 1.f;
        out[1] = 1.f;
        out[2] = 1.f;
        return;
    }
    out[0] = color[0] / l;
    out[1] = color[1] / l;
    out[2] = color[2] / l;
}

/**
 * @brief The colour added to one channel of the premultiplied result where the matte was raised by
 * diff. replaceColor must already be normalised by keyerSoftReplaceColor for the soft mode, and
 * fgLuma is the foreground's luminance.
 **/
inline float
keyerReplaceAdd(KeyerReplaceMode mode,
                float fg,
                float replaceColor,
                float fgLuma,
                float diff)
{
    switch (mode) {
    case eKeyerReplaceSource: {
        return fg * diff;
    }
    case eKeyerReplaceHardColor: {
        return replaceColor * diff;
    }
    case eKeyerReplaceSoftColor: {
        const float scaled = replaceColor * diff;

        return scaled * fgLuma;
    }
    case eKeyerReplaceNone:
    default:
        return 0.f;
    }
}

/**
 * @brief The inside mask after the source alpha is taken into account. Add To Inside Mask takes the
 * larger of the two; the other modes leave it. A source without alpha passes 0.
 **/
inline float
keyerInsideWithSourceAlpha(KeyerSourceAlphaMode mode,
                           float insideMask,
                           float sourceAlpha)
{
    if ((mode == eKeyerSourceAlphaAddToInside) && (sourceAlpha > insideMask)) {
        return sourceAlpha;
    }
    return insideMask;
}

struct KeyerCombined {
    float alpha; // matte after the inside and outside masks and the source alpha
    float insideDiff; // how far the inside mask raised the matte, 0 if it did not
    float colorScale; // factor on the premultiplied colour
};

/**
 * @brief Combines the screen matte with the inside and outside masks. The inside mask raises the
 * matte to at least its value, then the outside mask caps it at 1 - outside, so where both are 1
 * the pixel is outside. insideDiff is the amount the inside mask added, for the inside replace.
 * colorScale rescales colour that was premultiplied by the matte before the outside cap, and is 0
 * where a zero matte is capped below 0. Normal
 * source alpha then multiplies both the matte and the colour by the source alpha, which a source
 * without alpha passes as 1.
 **/
inline KeyerCombined
keyerCombineMasks(float alpha,
                  float insideMask,
                  float outsideMask,
                  KeyerSourceAlphaMode sourceAlphaMode,
                  float sourceAlpha)
{
    KeyerCombined r;

    r.insideDiff = 0.f;
    r.colorScale = 1.f;
    if ((insideMask > 0.f) && (alpha < insideMask)) {
        r.insideDiff = insideMask - alpha;
        alpha = insideMask;
    }
    if ((outsideMask > 0.f) && (alpha > 1.f - outsideMask)) {
        const float capped = 1.f - outsideMask;

        // A zero matte is capped only by an outside mask above 1. Its colour is scaled to nothing,
        // as an outside mask of exactly 1 does, rather than by an infinite factor.
        r.colorScale = (alpha == 0.f) ? 0.f : capped / alpha;
        alpha = capped;
    }
    if (sourceAlphaMode == eKeyerSourceAlphaNormal) {
        alpha = alpha * sourceAlpha;
        r.colorScale = r.colorScale * sourceAlpha;
    }
    r.alpha = alpha;

    return r;
}

/**
 * @brief Reads a mask value from a pixel's colour and alpha. None reads 0 whatever the pixel holds.
 * The caller passes alpha as it is for the input, with 0 for an input that has none.
 **/
inline float
keyerMaskValue(KeyerMaskComponent component,
               float r,
               float g,
               float b,
               float a,
               const float weights[3])
{
    switch (component) {
    case eKeyerMaskLuminance: {
        return keyerLuma(r, g, b, weights);
    }
    case eKeyerMaskInvertedLuminance: {
        const float l = keyerLuma(r, g, b, weights);

        return 1.f - l;
    }
    case eKeyerMaskAlpha: {
        return a;
    }
    case eKeyerMaskInvertedAlpha: {
        return 1.f - a;
    }
    case eKeyerMaskNone:
    default:
        return 0.f;
    }
}

/**
 * @brief The grey the Status view shows for a matte: black where it is 0 or below, white at 1 or
 * above, and mid grey between.
 **/
inline float
keyerStatusGrey(float alpha)
{
    if (alpha <= 0.f) {
        return 0.f;
    }
    if (alpha >= 1.f) {
        return 1.f;
    }
    return 0.5f;
}

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Keyer_KeyerFinish_h
