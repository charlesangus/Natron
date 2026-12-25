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

#include "EditModeRuler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

namespace {

const double kGears[kEditModeGearCount] = { 0.01, 0.1, 1.0, 4.0 };
// Pixels wanted between labelled ticks and between minor ticks, per gear: the finer gears zoom
// the tape in and get the extra subdivisions.
const double kLabelSpacing[kEditModeGearCount] = { 120., 100., 80., 56. };
const double kMinorSpacing[kEditModeGearCount] = { 3.0, 4.5, 6.5, 10. };
const double kCompactLabelScale = 0.3;
const double kCompactMinorScale = 0.8;
// Ticks are laid this far past each end so the tape never shows a gap while it slides.
const double kOverhang = 4.;
// The start mark stays this far inside the ends when the start is off the tape.
const double kStartInset = 6.;
// More ticks than this means the value is too large for its step to be told apart.
const double kMaxTicks = 4000.;
const double kMaxTickIndex = std::ldexp(1., 52);
// Below this many pixels per decade every log tick is drawn, 1-2-5 at most above.
const double kLogFineDecade = 300.;
const double kLogMaxDecade = 1500.;

const double kAngleSteps[] = { 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1., 2., 5., 10., 15., 30., 45., 90., 180., 360. };

const char* const kMinusSign = "\xE2\x88\x92";
const char* const kDegreeSign = "\xC2\xB0";

double
niceAtLeast(double x)
{
    const double n = std::floor(std::log10(x));
    const double p = std::pow(10., n);
    const double mantissas[3] = { 1., 2., 5. };

    for (double m : mantissas) {
        if (m * p >= x * (1. - 1e-9)) {
            return m * p;
        }
    }

    return 10. * p;
}

double
pickStep(double x,
         bool angle)
{
    if (angle && (x <= 360.)) {
        for (double v : kAngleSteps) {
            if (v >= x * (1. - 1e-9)) {
                return v;
            }
        }
    }

    return niceAtLeast(x);
}

int
subdivisions(double step,
             bool angle)
{
    if (angle) {
        const struct {
            double step;
            int div;
        } angleDivs[] = { { 15., 3 }, { 30., 6 }, { 45., 3 }, { 90., 6 }, { 180., 6 }, { 360., 12 } };

        for (const auto& a : angleDivs) {
            if (std::abs(step - a.step) < 1e-9) {
                return a.div;
            }
        }
    }

    const int mantissa = (int)std::lround(step / std::pow(10., std::floor(std::log10(step))));

    return (mantissa == 2) ? 4 : ((mantissa == 5) ? 5 : 10);
}

bool
isWhole(double v)
{
    return std::abs(v - std::round(v)) < 1e-9 * std::max(1., std::abs(v));
}

std::string
withMinusSign(const std::string& text)
{
    if (text.empty() || (text[0] != '-')) {
        return text;
    }

    return std::string(kMinusSign) + text.substr(1);
}

std::string
formatFixed(double v,
            int decimals)
{
    char buf[64];

    std::snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    std::string text(buf);
    if ((text[0] == '-') && (text.find_first_not_of("-0.") == std::string::npos)) {
        text = text.substr(1);
    }

    return withMinusSign(text);
}

std::string
formatGeneral(double v)
{
    char buf[64];

    std::snprintf(buf, sizeof(buf), "%g", std::round(v * 1e6) / 1e6);

    return withMinusSign(std::string(buf));
}

double
labelSpacing(const EditModeRulerInput& in)
{
    return kLabelSpacing[editModeGearIndex(in.gear)] * (in.compact ? kCompactLabelScale : 1.);
}

double
minorSpacing(const EditModeRulerInput& in)
{
    return kMinorSpacing[editModeGearIndex(in.gear)] * (in.compact ? kCompactMinorScale : 1.);
}

double
reach(const EditModeRulerInput& in)
{
    return 0.5 * in.width + kOverhang;
}

bool
isLogTape(const EditModeRulerInput& in)
{
    return (in.kind == eEditModeKindScale) && (in.current != 0.) && (in.logPerPixel > 0.) && std::isfinite(in.current);
}

bool
isFrozenTape(const EditModeRulerInput& in)
{
    return (in.kind == eEditModeKindScale) && (in.current == 0.);
}

double
linearRate(const EditModeRulerInput& in)
{
    return isFrozenTape(in) ? in.logPerPixel : in.valuePerPixel;
}

/**
 * Labelled ticks every `step` in value space, at least the gear's label spacing apart, split
 * into as many minor ticks as fit the gear's minor spacing. unitsPerPixel is the tape's value
 * per pixel near the needle; toX maps a value to its offset.
 **/
template <typename ToX>
void
linearTicks(const EditModeRulerInput& in,
            double lo,
            double hi,
            double unitsPerPixel,
            ToX toX,
            std::vector<EditModeRulerTick>* ticks)
{
    const bool angle = (in.kind == eEditModeKindRotate);
    const double minMinor = minorSpacing(in);
    double step = pickStep(labelSpacing(in) * unitsPerPixel, angle);

    if (in.isInt && (step < 1.)) {
        step = 1.;
    }

    int div = subdivisions(step, angle);
    while ((div > 1) && (step / div / unitsPerPixel < minMinor)) {
        if (div % 2 == 0) {
            div /= 2;
        } else if (div % 5 == 0) {
            div /= 5;
        } else if (div % 3 == 0) {
            div /= 3;
        } else {
            div = 1;
        }
    }
    while ((step / div / unitsPerPixel >= 2. * minMinor) && ((div % 5 == 0) || (div % 2 == 0) || (div == 1)) && (div < 1000)) {
        div *= 2;
    }
    if (in.isInt) {
        while ((div > 1) && !isWhole(step / div)) {
            --div;
        }
    }

    const double minor = step / div;
    const double k0 = std::floor(lo / minor) - 1.;
    const double k1 = std::ceil(hi / minor) + 1.;
    // Past 2^52 consecutive tick indices stop being distinct doubles, so the tape has no ticks.
    if (!(k1 - k0 < kMaxTicks) || !(std::abs(k0) < kMaxTickIndex) || !(std::abs(k1) < kMaxTickIndex)) {
        return;
    }

    const int decimals = (step < 1.) ? std::max(0, (int)std::ceil(-std::log10(step) - 1e-9)) : 0;
    const std::string unit = angle ? kDegreeSign : "";

    const int count = (int)(k1 - k0);
    for (int i = 0; i <= count; ++i) {
        const double k = k0 + i;
        EditModeRulerTick t;
        const double kd = std::fmod(k, (double)div);

        t.value = k * minor;
        if (std::abs(t.value) < 1e-9 * minor) {
            t.value = 0.;
        }
        t.x = toX(t.value);
        if (kd == 0.) {
            t.level = eEditModeRulerTickMajor;
            t.label = formatFixed(t.value, decimals) + unit;
        } else if ((div % 2 == 0) && (std::fmod(k, div / 2.) == 0.)) {
            t.level = eEditModeRulerTickMid;
        } else {
            t.level = eEditModeRulerTickMinor;
        }
        ticks->push_back(t);
    }
}

void
logTicks(const EditModeRulerInput& in,
         std::vector<EditModeRulerTick>* ticks)
{
    const double rate = in.logPerPixel;
    const double sign = (in.current < 0.) ? -1. : 1.;
    const double mag = std::abs(in.current);
    const bool coarse = (std::log(10.) / rate < kLogFineDecade);
    // Widened by the largest ratio between neighbouring mantissas so a tick lies past each end.
    const double widen = coarse ? 2.5 : 1.25;
    const double lo = mag * std::exp(-reach(in) * rate) / widen;
    const double hi = mag * std::exp(reach(in) * rate) * widen;
    std::vector<double> mantissas;

    if (coarse) {
        mantissas = { 1., 2., 5. };
    } else {
        for (int i = 0; i <= 10; ++i) {
            mantissas.push_back(1. + 0.1 * i);
        }
        for (double m : { 2.5, 3., 3.5, 4., 4.5, 5., 6., 7., 8., 9. }) {
            mantissas.push_back(m);
        }
    }

    if (!(lo > 0.) || !std::isfinite(hi) || !(std::log10(hi) - std::log10(lo) < kMaxTicks / (double)mantissas.size())) {
        return;
    }

    const int n0 = (int)std::floor(std::log10(lo)) - 1;
    const int n1 = (int)std::ceil(std::log10(hi)) + 1;
    for (int n = n0; n <= n1; ++n) {
        const double p = std::pow(10., n);
        for (double m : mantissas) {
            const double v = m * p;
            if ((v < lo) || (v > hi)) {
                continue;
            }
            if (in.isInt && !isWhole(v)) {
                continue;
            }

            EditModeRulerTick t;
            t.value = sign * v;
            t.x = std::log(v / mag) / rate;

            const bool major = (m == 1.) || (m == 2.) || (m == 5.);
            if (major) {
                t.level = eEditModeRulerTickMajor;
            } else if (m == 3.) {
                t.level = eEditModeRulerTickMid;
            } else {
                t.level = eEditModeRulerTickMinor;
            }
            if (major || (m == 3.)) {
                t.label = formatGeneral(t.value);
            }
            ticks->push_back(t);
        }
    }
}

double
strokeIncrement(const EditModeValueStrokeSpec& spec,
                int dimension)
{
    if ((dimension >= 0) && (dimension < (int)spec.increments.size()) && (spec.increments[dimension] > 0.)) {
        return spec.increments[dimension];
    }

    return 1.;
}

} // namespace

bool
editModeKindUsesRuler(EditModeKindEnum kind)
{
    return (kind == eEditModeKindSize) || (kind == eEditModeKindScale) || (kind == eEditModeKindGeneric) || (kind == eEditModeKindRotate);
}

double
editModeGearValue(int index)
{
    return kGears[std::max(0, std::min(kEditModeGearCount - 1, index))];
}

int
editModeGearIndex(double gear)
{
    int best = 0;

    for (int i = 1; i < kEditModeGearCount; ++i) {
        if (std::abs(std::log(gear / kGears[i])) < std::abs(std::log(gear / kGears[best]))) {
            best = i;
        }
    }

    return best;
}

double
editModeRulerOffset(const EditModeRulerInput& input,
                    double value)
{
    if (isLogTape(input)) {
        const double ratio = value / input.current;

        return (ratio > 0.) ? std::log(ratio) / input.logPerPixel : 0.;
    }
    if (isFrozenTape(input)) {
        return 0.;
    }

    const double rate = linearRate(input);

    return (rate != 0.) ? (value - input.current) / rate : 0.;
}

EditModeRulerLayout
layoutEditModeRuler(const EditModeRulerInput& input)
{
    EditModeRulerLayout layout;

    layout.logarithmic = isLogTape(input);
    layout.frozen = isFrozenTape(input);
    layout.reversed = layout.logarithmic ? (input.current < 0.) : (linearRate(input) < 0.);

    const double m = reach(input);
    if (layout.logarithmic) {
        if (std::log(10.) / input.logPerPixel < kLogMaxDecade) {
            logTicks(input, &layout.ticks);
        } else {
            const double a = input.current * std::exp(-m * input.logPerPixel);
            const double b = input.current * std::exp(m * input.logPerPixel);
            linearTicks(input, std::min(a, b), std::max(a, b), std::abs(input.current) * input.logPerPixel, [&input](double v) { return editModeRulerOffset(input, v); }, &layout.ticks);
        }
    } else {
        const double rate = linearRate(input);
        const double cur = input.current;

        if ((rate != 0.) && std::isfinite(rate) && std::isfinite(cur)) {
            const double span = m * std::abs(rate);
            linearTicks(input, cur - span, cur + span, std::abs(rate), [cur, rate](double v) { return (v - cur) / rate; }, &layout.ticks);
        }
    }
    std::sort(layout.ticks.begin(), layout.ticks.end(), [](const EditModeRulerTick& a, const EditModeRulerTick& b) { return a.x < b.x; });

    const double limit = std::max(0., 0.5 * input.width - kStartInset);
    const double sx = editModeRulerOffset(input, input.start);
    layout.startX = std::max(-limit, std::min(limit, sx));
    layout.startOffTape = (sx > limit) ? 1 : ((sx < -limit) ? -1 : 0);

    return layout;
}

EditModeRulerInput
makeEditModeRulerInput(const EditModeValueStrokeSpec& spec,
                       const EditModeValueRates& rates,
                       int dimension,
                       double start,
                       double travel,
                       double gear)
{
    EditModeRulerInput in;

    in.kind = spec.kind;
    in.start = start;
    in.gear = gear;
    in.isInt = spec.isInt;

    double perPixel = 0.;
    switch (spec.kind) {
    case eEditModeKindScale:
        in.logPerPixel = std::log1p(rates.scaleFractionPerPixel) * gear;
        in.valuePerPixel = start * rates.scaleFractionPerPixel * gear;
        in.current = start * std::pow(1. + rates.scaleFractionPerPixel, travel);

        return in;
    case eEditModeKindRotate:
        perPixel = rates.rotateDegreesPerPixel;
        if (spec.clockwisePositive != spec.turnClockwise) {
            perPixel = -perPixel;
        }
        break;
    case eEditModeKindTranslate:
    case eEditModeKindGenericSpatial2D:
        perPixel = rates.translateUnitsPerPixel;
        break;
    default:
        perPixel = strokeIncrement(spec, dimension);
        break;
    }
    in.valuePerPixel = perPixel * gear;
    in.current = start + travel * perPixel;

    return in;
}

int
editModeRulerDimension(int lockDimension,
                       const std::vector<bool>& writable)
{
    if ((lockDimension >= 0) && (lockDimension < (int)writable.size())) {
        return lockDimension;
    }
    for (std::size_t i = 0; i < writable.size(); ++i) {
        if (writable[i]) {
            return (int)i;
        }
    }

    return 0;
}

NATRON_NAMESPACE_EXIT
