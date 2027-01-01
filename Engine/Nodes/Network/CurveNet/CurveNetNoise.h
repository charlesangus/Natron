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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetNoise_h
#define Engine_Nodes_Network_CurveNet_CurveNetNoise_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_NOISE "curve_Noise"

#define kCurveNetNoiseParamCurveName "curveName"
#define kCurveNetNoiseParamNoiseType "noiseType"
#define kCurveNetNoiseParamSeed "seed"
#define kCurveNetNoiseParamPeriod "period"
#define kCurveNetNoiseParamHarmonics "harmonics"
#define kCurveNetNoiseParamHarmonicSpread "harmonicSpread"
#define kCurveNetNoiseParamRoughness "roughness"
#define kCurveNetNoiseParamExponent "exponent"
#define kCurveNetNoiseParamIntegrals "integrals"
#define kCurveNetNoiseParamAmplitude "amplitude"
#define kCurveNetNoiseParamNormalize "normalize"
#define kCurveNetNoiseParamConstraint "constraint"
#define kCurveNetNoiseParamStartValue "startValue"
#define kCurveNetNoiseParamEndValue "endValue"
#define kCurveNetNoiseParamMeanValue "meanValue"
#define kCurveNetNoiseParamIn "in"

NATRON_NAMESPACE_ENTER

// The choices of noiseType, in order.
enum class CurveNetNoiseType {
    Sparse,
    Hermite,
    HarmonicSummation,
    Brownian,
    Random,
};

// The choices of constraint, in order.
enum class CurveNetNoiseConstraint {
    None,
    Start,
    StartAndEnd,
    Mean,
};

/**
 * @brief Makes one curve per name of curveName, each holding its own noise.
 *
 * Definitions. A sample has a frame f, a time t = f / fps in seconds (frame 0 is time 0 whatever
 * the range), u = t / period, with the period of that sample, and a sample number
 * k = llround(f * sampleRate / fps), which counts samples from frame 0 and so does not depend on
 * the range. A curve has a hash h = splitmix64(fnv1a64(name) ^ splitmix64(seed)), which
 * depends on the seed and the curve's name only: adding, removing or renaming other curves
 * leaves it alone, and so do the thread count and the order the curves are cooked in.
 *   - splitmix64(x): z = x + 0x9E3779B97F4A7C15; z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9;
 *     z = (z ^ (z >> 27)) * 0x94D049BB133111EB; z ^ (z >> 31); all on 64 bits, the seed taken
 *     as a 64-bit two's complement integer.
 *   - fnv1a64(name): the 64-bit FNV-1a hash of the bytes of the name.
 *   - unit(h, n) = (splitmix64(h ^ splitmix64(n)) >> 11) * 2^-52 - 1, in [-1, 1), with n a
 *     64-bit integer.
 *   - offset(h) = (h & 0xFFFFF) + ((h >> 20) & 0xFFFFF) / 2^20, in [0, 2^20).
 *   - N(x): the one-dimensional gradient noise Noise<1, 1, double> of Engine/Noise.h, 0 at every
 *     whole x, within -1 and 1.
 *
 * The base signal s of each type:
 *   - Sparse:            s = N(u + offset(h)).
 *   - Hermite:           with j = floor(u), p = u - j, v(j) = unit(h, 2j) and m(j) = unit(h, 2j + 1),
 *                        s = (2p^3 - 3p^2 + 1) v(j) + (p^3 - 2p^2 + p) m(j) + (-2p^3 + 3p^2) v(j+1)
 *                        + (p^3 - p^2) m(j+1): a cubic through a random value, with a random slope,
 *                        at each whole u.
 *   - Harmonic Summation: s = sum over i = 0 .. harmonics-1 of roughness^i * N(u * spread^i +
 *                        offset(h) + 1000 i), where spread is harmonicSpread. harmonics, spread and
 *                        roughness are used by this type only.
 *   - Random:            s = unit(h, k). White noise, one value per sample, which does not depend on
 *                        the period.
 *   - Brownian:          a random walk: s = 0 at the first sample, and at each later sample
 *                        s = s(previous) + sqrt(3) * unit(h, k) * sqrt(dt / period), dt being
 *                        1 / sampleRate seconds. After t seconds its variance is t / period.
 *
 * Applied to the whole curve, in this order:
 *   1. exponent: s = sign(s) * |s|^exponent.
 *   2. integrals, as many times as it says: y(0) = 0 and y(i) = y(i-1) + (x(i-1) + x(i)) / 2 *
 *      dt / period, x being the signal before it, at sample i.
 *   3. normalize, when on: s = 2 (s - min) / (max - min) - 1, which spans -1 to 1, or 0 where the
 *      curve is flat.
 *   4. amplitude: s = s * amplitude.
 *   5. constraint:
 *        None:         nothing.
 *        Start:        s(i) += startValue - s(0).
 *        Start And End: s(i) += (startValue - s(0)) + ((endValue - startValue) - (s(last) - s(0))) *
 *                      i / last, so the first sample is startValue and the last endValue; with one
 *                      sample only the start is met.
 *        Mean:         s(i) += meanValue - mean(s), the mean taken in sample order.
 *    The constraint comes last, so it holds whatever the amplitude and normalize.
 *
 * Range: Sparse, Hermite, Harmonic Summation and Random with no integrals, no normalize and no
 * constraint depend on the frame alone, so the samples at the frames two ranges share are equal
 * as long as the sample rate is. Brownian starts at its first sample, and integrals, normalize and
 * constraints use the whole curve, so changing the range changes them (a Brownian walk keeps its
 * steps at shared frames, but sits at another height). An Unbounded range is therefore the
 * project range for those: frames asked of the node beyond it would move every value.
 *
 * period (seconds, above 0), the harmonic spread (above 0), roughness, exponent (above 0) and
 * amplitude may be animated; their value at a sample's frame is used there. The others are one
 * value for the whole cook. harmonics must be at least 1 and integrals at least 0.
 *
 * An input, when connected, is added to the curves of the same name, and its other curves
 * pass through.
 **/
class CurveNetNoise
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetNoise(NodePtr node);

    virtual ~CurveNetNoise();

    virtual bool resolveCookSettings(CurveNetCookSettings* settings,
                                     std::string* error) const OVERRIDE FINAL;

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    // Disables the knobs the current noise type, integrals and constraint do not use.
    void refreshNoiseEnabled();
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetNoisePlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetNoise_h
