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

#ifndef Engine_Nodes_Generator_NoiseCore_h
#define Engine_Nodes_Generator_NoiseCore_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <type_traits>

#include "libs/noise/Noise4D.h"

NATRON_NAMESPACE_ENTER

// The noise node's sampling core: one 4D noise value per point, from a basis generator
// (libs/noise/Noise4D.h), an optional fractal sum of octaves and an optional domain warp.
// Engine/Gpu/Kernels/noisecore.slang mirrors it line for line; keep the two in step, including the
// order of every floating-point operation. No fused multiply-add is used, so the core gives the
// same result on every x86-64 machine and matches the GPU kernel compiled with -fp-mode precise.
// The CPU-only options marked below are the exception: the Noise node's choices stop short of
// them, so its GPU path never needs them.
namespace NoiseCore {

using noise4d::NoiseAxis;
using noise4d::NoiseCoord;
using noise4d::uint;

// The basis generators.
constexpr int kNoiseTypePerlin = 0;
constexpr int kNoiseTypeSimplex = 1; // SuperSimplex (OpenSimplex2S)
constexpr int kNoiseTypeValue = 2;
constexpr int kNoiseTypeCellular = 3;
constexpr int kNoiseTypeWhite = 4;

// The cellular metrics and outputs.
constexpr int kNoiseMetricEuclidean = noise4d::kNoiseMetricEuclidean;
constexpr int kNoiseMetricManhattan = noise4d::kNoiseMetricManhattan;
constexpr int kNoiseMetricChebyshev = noise4d::kNoiseMetricChebyshev;
constexpr int kNoiseCellularF1 = noise4d::kNoiseCellularF1;
constexpr int kNoiseCellularF2 = noise4d::kNoiseCellularF2;
constexpr int kNoiseCellularF2MinusF1 = noise4d::kNoiseCellularF2MinusF1;
constexpr int kNoiseCellularCellValue = noise4d::kNoiseCellularCellValue;
constexpr int kNoiseCellularDistanceToEdge = noise4d::kNoiseCellularDistanceToEdge;
constexpr int kNoiseCellularSmoothF1 = noise4d::kNoiseCellularSmoothF1;

// The fractal combiners.
constexpr int kNoiseFractalNone = 0;
constexpr int kNoiseFractalFBm = 1;
constexpr int kNoiseFractalBillow = 2; // also called turbulence
constexpr int kNoiseFractalRidged = 3;
constexpr int kNoiseFractalHybrid = 4; // hybrid multifractal

// The domain warps.
constexpr int kNoiseWarpNone = 0;
constexpr int kNoiseWarpPerlin = 1;
constexpr int kNoiseWarpSimplex = 2;

constexpr int kNoiseMaxOctaves = 16;

// The fractals add no octave whose frequency or amplitude would exceed these: a split coordinate
// scaled by up to kNoiseMaxFrequency keeps every product of axisScale finite, and up to 16
// octaves of amplitude at most kNoiseMaxAmplitude sum to a finite value.
constexpr float kNoiseMaxFrequency = 1e20f;
constexpr float kNoiseMaxAmplitude = 1e30f;

constexpr uint kNoiseWarpSeed = 0x9E3779B9u;

// CPU-only options, not in noisecore.slang.
constexpr int kNoiseTypeCubic = 5; // value noise through a Catmull-Rom spline
constexpr int kNoiseMetricNatural = 3; // Manhattan distance plus squared Euclidean distance
// Cellular outputs from the feature distances F[index0] and F[index1] of NoiseRanks, F[0] being
// the nearest.
constexpr int kNoiseCellularRanked = 6; // F[index1]
constexpr int kNoiseCellularRankedAdd = 7; // F[index0] + F[index1]
constexpr int kNoiseCellularRankedSub = 8; // F[index1] - F[index0]
constexpr int kNoiseCellularRankedMul = 9; // F[index0] * F[index1]
constexpr int kNoiseCellularRankedDiv = 10; // F[index0] / F[index1]
constexpr int kNoiseMaxRank = 3;

// The ranks the ranked cellular outputs read, each clamped to [0, kNoiseMaxRank] and ordered so
// that index0 <= index1. Kept out of NoiseParams, whose layout is shared with the GPU.
struct NoiseRanks {
    int index0;
    int index1;
};

inline NoiseRanks
defaultNoiseRanks()
{
    NoiseRanks r;
    r.index0 = 0;
    r.index1 = 1;
    return r;
}

// Everything that shapes the noise but the sample point. Plain scalars, so the struct can be
// pushed to the GPU unchanged (see noisecore.slang's NoiseParams).
struct NoiseParams {
    int type;
    uint seed;
    int fractal;
    int octaves; // clamped to [1, kNoiseMaxOctaves]
    float lacunarity; // frequency ratio between octaves
    float gain; // amplitude ratio between octaves
    float weightedStrength; // how much a low octave damps the next one's amplitude, in [0, 1]
    int cellularMetric;
    int cellularOutput;
    float jitter; // cellular feature point jitter, clamped to [0, 1]
    float smoothness; // smooth F1 blend width
    int warpType;
    float warpAmount; // displacement in noise-space units
    float warpFrequency; // warp field frequency relative to the noise
};
static_assert(std::is_trivially_copyable<NoiseParams>::value, "NoiseParams is pushed to the GPU");
static_assert(sizeof(NoiseParams) == 56, "NoiseParams must match noisecore.slang");

// Defaults: single-octave Perlin, a classic fBm setup once a fractal is chosen.
inline NoiseParams
defaultNoiseParams()
{
    NoiseParams p;
    p.type = kNoiseTypePerlin;
    p.seed = 0u;
    p.fractal = kNoiseFractalNone;
    p.octaves = 4;
    p.lacunarity = 2.0f;
    p.gain = 0.5f;
    p.weightedStrength = 0.0f;
    p.cellularMetric = kNoiseMetricEuclidean;
    p.cellularOutput = kNoiseCellularF1;
    p.jitter = 1.0f;
    p.smoothness = 0.1f;
    p.warpType = kNoiseWarpNone;
    p.warpAmount = 0.0f;
    p.warpFrequency = 1.0f;
    return p;
}

// Catmull-Rom through four lattice values a, b, c, d, between b and c.
inline float
cubicLerp(float a, float b, float c, float d, float t)
{
    float p = (d - c) - (a - b);
    return t * t * t * p + t * t * ((a - b) - p) + t * (c - a) + b;
}

// A one-dimensional Catmull-Rom spline through values in [-1, 1] stays within [-1.5, 1.5], so
// dividing by 1.5 per axis bounds the 4D result.
constexpr float kCubicBounding = 1.0f / (1.5f * 1.5f * 1.5f * 1.5f);

// Cubic noise in [-1, 1]: random lattice values joined by Catmull-Rom splines over the 4^4 cells
// around p, smoother between cells than value noise and without its grid-aligned plateaus.
inline float
cubic4(uint seed, NoiseCoord p)
{
    uint xBase = (p.cx - 1u) * noise4d::kPrimeX;
    uint yBase = (p.cy - 1u) * noise4d::kPrimeY;
    uint zBase = (p.cz - 1u) * noise4d::kPrimeZ;
    uint wBase = (p.cw - 1u) * noise4d::kPrimeW;
    float wv[4];
    for (int wi = 0; wi < 4; wi++) {
        uint wc = wBase + (uint)wi * noise4d::kPrimeW;
        float zv[4];
        for (int zi = 0; zi < 4; zi++) {
            uint zc = zBase + (uint)zi * noise4d::kPrimeZ;
            float yv[4];
            for (int yi = 0; yi < 4; yi++) {
                uint yc = yBase + (uint)yi * noise4d::kPrimeY;
                float xv[4];
                for (int xi = 0; xi < 4; xi++) {
                    uint xc = xBase + (uint)xi * noise4d::kPrimeX;
                    xv[xi] = noise4d::getValueCoord(seed, xc, yc, zc, wc) * noise4d::kTwoPowMinus31;
                }
                yv[yi] = cubicLerp(xv[0], xv[1], xv[2], xv[3], p.fx);
            }
            zv[zi] = cubicLerp(yv[0], yv[1], yv[2], yv[3], p.fy);
        }
        wv[wi] = cubicLerp(zv[0], zv[1], zv[2], zv[3], p.fz);
    }
    float v = cubicLerp(wv[0], wv[1], wv[2], wv[3], p.fw) * kCubicBounding;

    return noise4d::vmax(-1.0f, noise4d::vmin(1.0f, v));
}

// Bounds on F[kNoiseMaxRank] under each metric. The lattice point L nearest the sample and its
// four neighbours one step towards the sample along each axis all lie in the searched block, so
// the fourth-nearest feature point is no farther than the farthest of those five. Unjittered, a
// neighbour is within sqrt(3 * 0.5^2 + 1^2) in Euclidean distance, 2.5 in Manhattan and 1 in
// Chebyshev; the jitter adds at most kJitter4D (twice that in Manhattan).
constexpr float kRankedEuclideanRange = 1.32287566f + noise4d::kJitter4D;
constexpr float kRankedManhattanRange = 2.5f + 2.0f * noise4d::kJitter4D;
constexpr float kRankedChebyshevRange = 1.0f + noise4d::kJitter4D;
constexpr float kRankedNaturalRange = kRankedManhattanRange + kRankedEuclideanRange * kRankedEuclideanRange;

// Cellular noise over the same 3^4 cells as noise4d::cellular4, keeping the four nearest feature
// distances so any two ranks can be combined, and adding the Natural metric. Gives F1 and the
// cell value too, for the Natural metric that cellular4 lacks. In [-1, 1]: each output maps its
// range under the metric's bound onto it.
inline float
cellularRanked4(uint seed, NoiseCoord p, int metric, int output, NoiseRanks ranks, float gridJitter)
{
    float jitter = noise4d::kJitter4D * noise4d::vmin(noise4d::vmax(gridJitter, 0.0f), 1.0f);
    int i0 = ranks.index0 < 0 ? 0 : (ranks.index0 > kNoiseMaxRank ? kNoiseMaxRank : ranks.index0);
    int i1 = ranks.index1 < 0 ? 0 : (ranks.index1 > kNoiseMaxRank ? kNoiseMaxRank : ranks.index1);
    if (i0 > i1) {
        int t = i0;
        i0 = i1;
        i1 = t;
    }

    uint xcBase = p.cx + noise4d::selectU(p.fx >= 0.5f, 1u, 0u) - 1u;
    uint ycBase = p.cy + noise4d::selectU(p.fy >= 0.5f, 1u, 0u) - 1u;
    uint zcBase = p.cz + noise4d::selectU(p.fz >= 0.5f, 1u, 0u) - 1u;
    uint wcBase = p.cw + noise4d::selectU(p.fw >= 0.5f, 1u, 0u) - 1u;
    float xcfBase = noise4d::toFloat(xcBase - p.cx);
    float ycfBase = noise4d::toFloat(ycBase - p.cy);
    float zcfBase = noise4d::toFloat(zcBase - p.cz);
    float wcfBase = noise4d::toFloat(wcBase - p.cw);

    float distance[kNoiseMaxRank + 1];
    for (int i = 0; i <= kNoiseMaxRank; i++) {
        distance[i] = noise4d::kInfinity;
    }
    uint valueHash = 0u;

    float xcf = xcfBase;
    uint xc = xcBase * noise4d::kPrimeX;
    for (int xi = 0; xi < 3; xi++) {
        float ycf = ycfBase;
        uint yc = ycBase * noise4d::kPrimeY;
        for (int yi = 0; yi < 3; yi++) {
            float zcf = zcfBase;
            uint zc = zcBase * noise4d::kPrimeZ;
            for (int zi = 0; zi < 3; zi++) {
                float wcf = wcfBase;
                uint wc = wcBase * noise4d::kPrimeW;
                for (int wi = 0; wi < 3; wi++) {
                    uint hash = noise4d::hashPrimesHB(seed, xc, yc, zc, wc);
                    noise4d::NoiseVec4 d = noise4d::cellPoint(hash, jitter, xcf - p.fx, ycf - p.fy, zcf - p.fz, wcf - p.fw);
                    float newDistance;
                    if (metric == kNoiseMetricNatural) {
                        newDistance = noise4d::cellDistance(kNoiseMetricManhattan, d) + noise4d::cellDistance(kNoiseMetricEuclidean, d);
                    } else {
                        newDistance = noise4d::cellDistance(metric, d);
                    }

                    valueHash = noise4d::selectU(newDistance < distance[0], hash, valueHash);
                    for (int i = kNoiseMaxRank; i > 0; i--) {
                        distance[i] = noise4d::vmax(noise4d::vmin(distance[i], newDistance), distance[i - 1]);
                    }
                    distance[0] = noise4d::vmin(distance[0], newDistance);

                    wcf += 1.0f;
                    wc += noise4d::kPrimeW;
                }
                zcf += 1.0f;
                zc += noise4d::kPrimeZ;
            }
            ycf += 1.0f;
            yc += noise4d::kPrimeY;
        }
        xcf += 1.0f;
        xc += noise4d::kPrimeX;
    }

    if (output == noise4d::kNoiseCellularCellValue) {
        return noise4d::toFloat(valueHash) * noise4d::kTwoPowMinus31;
    }

    float range = kRankedEuclideanRange;
    if (metric == kNoiseMetricNatural) {
        range = kRankedNaturalRange;
    } else if (metric == kNoiseMetricManhattan) {
        range = kRankedManhattanRange;
    } else if (metric == kNoiseMetricChebyshev) {
        range = kRankedChebyshevRange;
    } else {
        for (int i = 0; i <= kNoiseMaxRank; i++) {
            distance[i] = noise4d::vsqrt(distance[i]);
        }
    }
    float d0 = distance[i0];
    float d1 = distance[i1];

    // Each value v below lies in [0, 1].
    float v = distance[0] / range;
    if (output == kNoiseCellularRanked) {
        v = d1 / range;
    } else if (output == kNoiseCellularRankedAdd) {
        v = (d0 + d1) / (2.0f * range);
    } else if (output == kNoiseCellularRankedSub) {
        v = (d1 - d0) / range;
    } else if (output == kNoiseCellularRankedMul) {
        v = (d0 * d1) / (range * range);
    } else if (output == kNoiseCellularRankedDiv) {
        // d0 <= d1, so a zero d1 means the sample sits on both feature points.
        v = noise4d::selectF(d1 > 0.0f, d0 / d1, 1.0f);
    }

    return noise4d::vmax(-1.0f, noise4d::vmin(1.0f, v * 2.0f - 1.0f));
}

// The basis generator of type at p, in [-1, 1].
inline float
noiseBasis(NoiseParams prm,
           NoiseRanks ranks,
           int type,
           uint seed,
           NoiseCoord p)
{
    if (type == kNoiseTypeSimplex) {
        return noise4d::superSimplex4(seed, p);
    }
    if (type == kNoiseTypeValue) {
        return noise4d::value4(seed, p);
    }
    if (type == kNoiseTypeCellular) {
        if ((prm.cellularMetric == kNoiseMetricNatural) || (prm.cellularOutput >= kNoiseCellularRanked)) {
            return cellularRanked4(seed, p, prm.cellularMetric, prm.cellularOutput, ranks, prm.jitter);
        }
        return noise4d::cellular4(seed, p, prm.cellularMetric, prm.cellularOutput, prm.jitter, prm.smoothness);
    }
    if (type == kNoiseTypeWhite) {
        return noise4d::white4(seed, p);
    }
    if (type == kNoiseTypeCubic) {
        return cubic4(seed, p);
    }
    return noise4d::perlin4(seed, p);
}

// p displaced by a 4D field of Perlin or SuperSimplex noise at warpFrequency times p, each
// component scaled by warpAmount.
inline NoiseCoord
noiseWarp(NoiseParams prm,
          NoiseCoord p)
{
    if ((prm.warpType != kNoiseWarpPerlin) && (prm.warpType != kNoiseWarpSimplex)) {
        return p;
    }
    NoiseCoord q = noise4d::coordScale(p, prm.warpFrequency);
    float d[4];
    for (int i = 0; i < 4; i++) {
        uint seed = prm.seed + kNoiseWarpSeed * (uint)(i + 1);
        float n;
        if (prm.warpType == kNoiseWarpSimplex) {
            n = noise4d::superSimplex4(seed, q);
        } else {
            n = noise4d::perlin4(seed, q);
        }
        d[i] = n * prm.warpAmount;
    }

    return noise4d::coordOffset(p, d[0], d[1], d[2], d[3]);
}

// The noise at p, in [-1, 1]. p is in noise space: one lattice cell per unit at the base
// frequency.
//
// The fractals sum octaves k = 0 .. octaves - 1, octave k sampling the basis at
// p * lacunarity^k (scaled from the split coordinate, so the octaves stay exact far from the
// origin) with seed + k:
// - fBm: sum of n_k * a_k, with a_0 = 1 and a_k+1 = a_k * gain * lerp(1, (n_k + 1) / 2,
//   weightedStrength) as in FastNoise2's FractalFBm.
// - Billow: fBm over |n_k| * 2 - 1.
// - Ridged: sum of (1 - 2 |n_k|) * a_k, with a_k+1 = a_k * gain * lerp(1, 1 - |n_k|,
//   weightedStrength) as in FastNoise2's FractalRidged.
// - Hybrid multifractal: sum of a_k * w_k * s_k over s_k = (n_k + 1) / 2, with a_k = gain^k,
//   w_0 = 1 and w_k+1 = min(1, 2 w_k s_k), so octaves only add detail where the lower ones are
//   high; mapped back from [0, 1].
// Each sum is divided by the sum of |gain|^k, the most it can reach for a weighted strength in
// [0, 1], and clamped to [-1, 1]. The sum stops early, at the same octave on the CPU and the GPU,
// once the next octave's frequency would pass kNoiseMaxFrequency or its amplitude
// kNoiseMaxAmplitude (a NaN in either stops it too).
inline float
noise4(NoiseParams prm,
       NoiseRanks ranks,
       NoiseCoord p)
{
    p = noiseWarp(prm, p);
    if ((prm.fractal != kNoiseFractalFBm) && (prm.fractal != kNoiseFractalBillow) && (prm.fractal != kNoiseFractalRidged) && (prm.fractal != kNoiseFractalHybrid)) {
        return noiseBasis(prm, ranks, prm.type, prm.seed, p);
    }

    int octaves = prm.octaves < 1 ? 1 : (prm.octaves > kNoiseMaxOctaves ? kNoiseMaxOctaves : prm.octaves);
    float gainBound = noise4d::vabs(prm.gain);
    uint seed = prm.seed;
    float frequency = 1.0f;
    float amp = 1.0f;
    float bound = 0.0f;
    float boundAmp = 1.0f;
    float weight = 1.0f;
    float sum = 0.0f;
    for (int k = 0; k < octaves; k++) {
        NoiseCoord q = p;
        if (k > 0) {
            q = noise4d::coordScale(p, frequency);
        }
        float n = noiseBasis(prm, ranks, prm.type, seed, q);
        if (prm.fractal == kNoiseFractalRidged) {
            float r = noise4d::vabs(n);
            sum += (1.0f - 2.0f * r) * amp;
            amp *= noise4d::lerpV(1.0f, 1.0f - r, prm.weightedStrength) * prm.gain;
        } else if (prm.fractal == kNoiseFractalHybrid) {
            float s = (n + 1.0f) * 0.5f;
            sum += amp * weight * s;
            weight = noise4d::vmin(1.0f, weight * s * 2.0f);
            amp *= prm.gain;
        } else {
            if (prm.fractal == kNoiseFractalBillow) {
                n = noise4d::vabs(n) * 2.0f - 1.0f;
            }
            sum += n * amp;
            amp *= noise4d::lerpV(1.0f, (n + 1.0f) * 0.5f, prm.weightedStrength) * prm.gain;
        }
        bound += boundAmp;
        boundAmp *= gainBound;
        seed += 1u;
        frequency *= prm.lacunarity;
        if (!(noise4d::vabs(frequency) <= kNoiseMaxFrequency) || !(boundAmp <= kNoiseMaxAmplitude) || !(noise4d::vabs(amp) <= kNoiseMaxAmplitude)) {
            break;
        }
    }

    float v = sum / bound;
    if (prm.fractal == kNoiseFractalHybrid) {
        v = v * 2.0f - 1.0f;
    }

    // A negative gain or a weighted strength outside [0, 1] can leave the bound.
    return noise4d::vmax(-1.0f, noise4d::vmin(1.0f, v));
}

// The noise at p with the default ranks, as noisecore.slang computes it.
inline float
noise4(NoiseParams prm,
       NoiseCoord p)
{
    return noise4(prm, defaultNoiseRanks(), p);
}
} // namespace NoiseCore

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Generator_NoiseCore_h
