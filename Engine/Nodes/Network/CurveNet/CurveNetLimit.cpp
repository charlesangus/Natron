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

#include "CurveNetLimit.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kLimitPage = "Controls";

const std::vector<std::string> kQuantizeChoices = { "off", "ceiling", "floor", "round" };

NetworkNodeLayout
limitLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_LIMIT;
    layout.label = "Limit";
    layout.description = "Keeps curves within a range by clamping, looping or zigzagging them, and steps their values or "
                         "their timing into even increments.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetLimit.png";
    layout.category = "Filters";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kLimitPage };
    layout.searchAliases = { "clamp", "quantize", "wrap", "loop", "zigzag", "normalize", "absolute", "step" };
    layout.buildEffect = &CurveNetLimit::BuildEffect;

    const std::string page = kLimitPage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetGenerator::choiceAttribute(kCurveNetLimitParamType, page, { "off", "clamp", "loop", "zigzag" },
                                           (int)CurveNetLimitType::Off,
                                           "How values outside Minimum to Maximum are brought back: not at all, cut to the "
                                           "nearer limit, wrapped around to the other end, or reflected back and forth."),
        CurveNetGenerator::numberAttribute(kCurveNetLimitParamMaximum, page, 1., -10., 10.,
                                           "The highest value the curves keep, when Type is not Off."),
        CurveNetGenerator::numberAttribute(kCurveNetLimitParamMinimum, page, -1., -10., 10.,
                                           "The lowest value the curves keep, when Type is not Off."),
        CurveNetOperator::switchAttribute(kCurveNetLimitParamPositiveOnly, page, false,
                                          "Make every value positive by dropping its sign, before Type limits it."),
        CurveNetOperator::switchAttribute(kCurveNetLimitParamNormalize, page, false,
                                          "Scale and shift each curve so that its lowest sample is -1 and its highest +1, "
                                          "before Positive Only and Type. A flat curve becomes 0."),
        CurveNetGenerator::choiceAttribute(kCurveNetLimitParamQuantizeValue, page, kQuantizeChoices, (int)CurveNetQuantize::Off,
                                           "Steps the values to multiples of Value Step from Value Offset, rounding up, down "
                                           "or to the nearest."),
        CurveNetGenerator::numberAttribute(kCurveNetLimitParamValueStep, page, 1., 0., 10.,
                                           "The distance between two quantized values. It must be above 0."),
        CurveNetGenerator::numberAttribute(kCurveNetLimitParamValueOffset, page, 0., -1., 1.,
                                           "A value the quantized values step from."),
        CurveNetGenerator::choiceAttribute(kCurveNetLimitParamQuantizeIndex, page, kQuantizeChoices, (int)CurveNetQuantize::Off,
                                           "Holds each curve still between steps of Index Step from Index Offset, counted from "
                                           "its first sample, which makes it change in jumps. Done first, before the values "
                                           "are quantized."),
        CurveNetGenerator::numberAttribute(kCurveNetLimitParamIndexStep, page, 1., 0., 10.,
                                           "The time between two steps of Quantize Index, in Units. It must be above 0."),
        CurveNetGenerator::numberAttribute(kCurveNetLimitParamIndexOffset, page, 0., 0., 10.,
                                           "Where the steps of Quantize Index start from, in Units after the curve's first "
                                           "sample."),
        CurveNetOperator::unitsAttribute(page),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 1, 1);
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

double
quantize(CurveNetQuantize mode,
         double value)
{
    switch (mode) {
    case CurveNetQuantize::Off:
        break;
    case CurveNetQuantize::Ceiling:

        return std::ceil(value);
    case CurveNetQuantize::Floor:

        return std::floor(value);
    case CurveNetQuantize::Round:

        return std::round(value);
    }

    return value;
}

// The remainder of value over period, in [0, period).
double
wrap(double value,
     double period)
{
    const double r = value - period * std::floor(value / period);

    return (r >= period || r < 0.) ? 0. : r;
}

double
limit(CurveNetLimitType type,
      double value,
      double minimum,
      double maximum)
{
    const double lo = std::min(minimum, maximum);
    const double hi = std::max(minimum, maximum);
    const double width = hi - lo;

    switch (type) {
    case CurveNetLimitType::Off:

        return value;
    case CurveNetLimitType::Clamp:

        return std::clamp(value, lo, hi);
    case CurveNetLimitType::Loop:

        return (width > 0.) ? lo + wrap(value - lo, width) : lo;
    case CurveNetLimitType::Zigzag: {
        if (!(width > 0.)) {
            return lo;
        }
        const double t = wrap(value - lo, 2. * width);

        return lo + ((t <= width) ? t : 2. * width - t);
    }
    }

    return value;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetLimit::BuildEffect(NodePtr node)
{
    return new CurveNetLimit(node);
}

CurveNetLimit::CurveNetLimit(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetLimit::~CurveNetLimit()
{
}

void
CurveNetLimit::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    const char* const wholeCook[] = {
        kCurveNetLimitParamType,
        kCurveNetLimitParamPositiveOnly,
        kCurveNetLimitParamNormalize,
        kCurveNetLimitParamQuantizeValue,
        kCurveNetLimitParamQuantizeIndex,
        kCurveNetLimitParamIndexStep,
        kCurveNetLimitParamIndexOffset,
        kCurveNetOperatorParamUnits,
    };
    for (const char* attribute : wholeCook) {
        disableAnimation(attribute);
    }
    refreshLimitEnabled();
}

void
CurveNetLimit::onKnobsLoaded()
{
    CurveNetNode::onKnobsLoaded();
    refreshLimitEnabled();
}

bool
CurveNetLimit::knobChanged(KnobI* k,
                           ValueChangedReasonEnum reason,
                           ViewSpec view,
                           double time,
                           bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if ((k == getAttributeKnob(kCurveNetLimitParamType).get()) || (k == getAttributeKnob(kCurveNetLimitParamQuantizeValue).get())
        || (k == getAttributeKnob(kCurveNetLimitParamQuantizeIndex).get())) {
        refreshLimitEnabled();

        return true;
    }

    return handled;
}

void
CurveNetLimit::refreshLimitEnabled()
{
    double value = 0.;

    if (readValue(kCurveNetLimitParamType, &value, nullptr)) {
        const bool limited = (int)value != (int)CurveNetLimitType::Off;
        setAttributeEnabled(kCurveNetLimitParamMaximum, limited);
        setAttributeEnabled(kCurveNetLimitParamMinimum, limited);
    }
    if (readValue(kCurveNetLimitParamQuantizeValue, &value, nullptr)) {
        const bool quantized = (int)value != (int)CurveNetQuantize::Off;
        setAttributeEnabled(kCurveNetLimitParamValueStep, quantized);
        setAttributeEnabled(kCurveNetLimitParamValueOffset, quantized);
    }
    if (readValue(kCurveNetLimitParamQuantizeIndex, &value, nullptr)) {
        const bool quantized = (int)value != (int)CurveNetQuantize::Off;
        setAttributeEnabled(kCurveNetLimitParamIndexStep, quantized);
        setAttributeEnabled(kCurveNetLimitParamIndexOffset, quantized);
    }
}

CurveNetDemand
CurveNetLimit::inputDemand(const CurveNetDemand& output,
                           int input,
                           const CurveNetDemandContext& context) const
{
    (void)input;
    double normalizeValue = 1., quantizeIndexIndex = 1.;
    if (!readValue(kCurveNetLimitParamNormalize, &normalizeValue, nullptr) || !readValue(kCurveNetLimitParamQuantizeIndex, &quantizeIndexIndex, nullptr)
        || (normalizeValue != 0.) || (std::clamp((int)quantizeIndexIndex, 0, (int)CurveNetQuantize::Round) != (int)CurveNetQuantize::Off)) {
        return CurveNetOperator::withInterval(output, context);
    }

    return output;
}

bool
CurveNetLimit::cook(const CurveNetCookContext& context,
                    CurveNetSampleSet* out,
                    std::string* error)
{
    std::string scope;
    if (!readText(kCurveNetOperatorParamScope, &scope, error)) {
        return false;
    }
    double typeIndex = 0., positiveOnlyValue = 0., normalizeValue = 0., quantizeValueIndex = 0., quantizeIndexIndex = 0.;
    double unitsIndex = 0., indexStep = 1., indexOffset = 0.;
    const std::pair<const char*, double*> wholeCook[] = {
        { kCurveNetLimitParamType, &typeIndex },
        { kCurveNetLimitParamPositiveOnly, &positiveOnlyValue },
        { kCurveNetLimitParamNormalize, &normalizeValue },
        { kCurveNetLimitParamQuantizeValue, &quantizeValueIndex },
        { kCurveNetLimitParamQuantizeIndex, &quantizeIndexIndex },
        { kCurveNetLimitParamIndexStep, &indexStep },
        { kCurveNetLimitParamIndexOffset, &indexOffset },
        { kCurveNetOperatorParamUnits, &unitsIndex },
    };
    for (const std::pair<const char*, double*>& read : wholeCook) {
        if (!readValue(read.first, read.second, error)) {
            return false;
        }
    }
    const CurveNetLimitType type = (CurveNetLimitType)std::clamp((int)typeIndex, 0, (int)CurveNetLimitType::Zigzag);
    const CurveNetQuantize quantizeValue = (CurveNetQuantize)std::clamp((int)quantizeValueIndex, 0, (int)CurveNetQuantize::Round);
    const CurveNetQuantize quantizeIndex = (CurveNetQuantize)std::clamp((int)quantizeIndexIndex, 0, (int)CurveNetQuantize::Round);
    const CurveNetUnits units = CurveNetOperator::unitsFromChoice(unitsIndex);
    const bool positiveOnly = positiveOnlyValue != 0.;
    const bool normalize = normalizeValue != 0.;
    if ((quantizeIndex != CurveNetQuantize::Off) && (!std::isfinite(indexStep) || (indexStep <= 0.) || !std::isfinite(indexOffset))) {
        *error = "The index step must be above 0";

        return false;
    }

    // Normalize reads the whole curve and Quantize Index counts from its first sample, so an
    // unbounded curve is cut to its interval, the project range, for them.
    CurveNetSampleSetConstPtr input = context.input(0);
    if ((normalize || (quantizeIndex != CurveNetQuantize::Off)) && !CurveNetOperator::boundedInput(context, context.input(0), &input, error)) {
        return false;
    }
    CurveNetOperator::CurveKnobValues maximum, minimum, valueStep, valueOffset;
    const std::pair<const char*, CurveNetOperator::CurveKnobValues*> reads[] = {
        { kCurveNetLimitParamMaximum, &maximum },
        { kCurveNetLimitParamMinimum, &minimum },
        { kCurveNetLimitParamValueStep, &valueStep },
        { kCurveNetLimitParamValueOffset, &valueOffset },
    };
    for (const std::pair<const char*, CurveNetOperator::CurveKnobValues*>& read : reads) {
        const KnobIPtr knob = getAttributeKnob(read.first);
        const CurveNetOperator::KnobRead sample = [&knob](const CurveNetCookContext& curveContext, CurveNetKnobValues* values, std::string* readError) {
            return CurveNetNode::sampleKnob(curveContext, knob, 0, values, readError);
        };
        if (!CurveNetOperator::sampleOverCurves(context, input, scope, sample, read.second, error)) {
            return false;
        }
    }

    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* outCurve, std::string* curveError) {
        std::vector<double>& y = outCurve->samples;
        const std::size_t n = y.size();
        const auto cancelledAt = [&](std::size_t i) { return (i % kCurveNetCookCancelInterval == 0) && context.isCancelled(); };

        if (quantizeIndex != CurveNetQuantize::Off) {
            const double step = CurveNetOperator::toSamples(indexStep, units, in);
            const double offset = CurveNetOperator::toSamples(indexOffset, units, in);
            // A fractional or out-of-range index reads the curve under the Curve page's modes.
            CurveNetSampleSet holder;
            if (!holder.addCurve(CurveNetDescription(*outCurve), curveError)) {
                return false;
            }
            const CurveNetSampleSet::SampledCurve& resolved = holder.curve(0);
            for (std::size_t i = 0; i < n; ++i) {
                if (cancelledAt(i)) {
                    return false;
                }
                y[i] = resolved.sampleAtIndex(offset + step * quantize(quantizeIndex, ((double)i - offset) / step));
            }
        }
        if (quantizeValue != CurveNetQuantize::Off) {
            const CurveNetKnobValues& steps = valueStep.of(in.name());
            const CurveNetKnobValues& offsets = valueOffset.of(in.name());
            for (std::size_t i = 0; i < n; ++i) {
                if (cancelledAt(i)) {
                    return false;
                }
                const double step = steps[i];
                if (!std::isfinite(step) || (step <= 0.)) {
                    *curveError = "The value step must be above 0";

                    return false;
                }
                y[i] = offsets[i] + step * quantize(quantizeValue, (y[i] - offsets[i]) / step);
            }
        }
        if (normalize && (n > 0)) {
            const auto range = std::minmax_element(y.cbegin(), y.cend());
            const double lo = *range.first;
            const double width = *range.second - lo;
            for (std::size_t i = 0; i < n; ++i) {
                if (cancelledAt(i)) {
                    return false;
                }
                y[i] = (width > 0.) ? -1. + 2. * ((y[i] - lo) / width) : 0.;
            }
        }
        if (positiveOnly) {
            for (double& value : y) {
                value = std::abs(value);
            }
        }
        if (type != CurveNetLimitType::Off) {
            const CurveNetKnobValues& maxima = maximum.of(in.name());
            const CurveNetKnobValues& minima = minimum.of(in.name());
            for (std::size_t i = 0; i < n; ++i) {
                if (cancelledAt(i)) {
                    return false;
                }
                y[i] = limit(type, y[i], minima[i], maxima[i]);
            }
        }
        for (const double value : y) {
            if (!std::isfinite(value)) {
                *curveError = "The limited curve " + in.name() + " holds a value too large for a number";

                return false;
            }
        }

        return true;
    };

    return CurveNetOperator::cookScopedCurves(context, input, scope, fn, out, error);
}

void
registerCurveNetLimitPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(limitLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
