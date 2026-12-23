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

#include "CurveNetLag.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kLagPage = "Controls";

NetworkNodeLayout
lagLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_LAG;
    layout.label = "Lag";
    layout.description = "Makes curves follow their input late and smoothly, with separate times for rising and "
                         "falling, an optional overshoot, and optional limits on speed and acceleration.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetLag.png";
    layout.category = "Filters";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kLagPage };
    layout.searchAliases = { "delay", "smooth", "follow", "inertia", "overshoot", "rate limit", "slew" };
    layout.buildEffect = &CurveNetLag::BuildEffect;

    const std::string page = kLagPage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetGenerator::choiceAttribute(kCurveNetLagParamMethod, page, { "lagValue", "lagAmplitude", "lagMagnitude" },
                                           (int)CurveNetLagMethod::LagValue,
                                           "What counts as moving up: a rising value, or a value moving away from 0. Lag "
                                           "Magnitude moves all the scoped curves together as one vector with only the up "
                                           "values, limiting the length of its speed and acceleration, and its curves must "
                                           "share their range and rate."),
        CurveNetOperator::upDownAttribute(kCurveNetLagParamLag, page, 0.1, 0., 1.,
                                          "The time, in Units, the curves take to cover 90% of a jump, moving up and "
                                          "moving down. 0 follows the input exactly."),
        CurveNetOperator::upDownAttribute(kCurveNetLagParamOvershoot, page, 0., 0., 2.,
                                          "How far the curves swing past their target before settling, moving up and "
                                          "moving down. 0 never overshoots."),
        CurveNetOperator::switchAttribute(kCurveNetLagParamClampSlope, page, false,
                                          "Limit how fast the curves may change to Max Slope."),
        CurveNetOperator::upDownAttribute(kCurveNetLagParamMaxSlope, page, 1., 0., 10.,
                                          "The fastest the curves may rise and fall, in value per unit of time (Units), "
                                          "with Clamp Slope on."),
        CurveNetOperator::switchAttribute(kCurveNetLagParamClampAcceleration, page, false,
                                          "Limit how fast the speed of the curves may change to Max Acceleration."),
        CurveNetOperator::upDownAttribute(kCurveNetLagParamMaxAcceleration, page, 1., 0., 10.,
                                          "The fastest the speed of the curves may grow and shrink, in value per unit of "
                                          "time squared, with Clamp Acceleration on."),
        CurveNetOperator::unitsAttribute(page),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 1, 1);
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

// The up (0) and down (1) value of each 2D knob, one entry per curve timing.
struct LagKnobs {
    CurveNetOperator::CurveKnobValues lag[2];
    CurveNetOperator::CurveKnobValues overshoot[2];
    CurveNetOperator::CurveKnobValues maxSlope[2];
    CurveNetOperator::CurveKnobValues maxAcceleration[2];
};

struct LagSettings {
    CurveNetLagMethod method = CurveNetLagMethod::LagValue;
    bool clampSlope = false;
    bool clampAcceleration = false;
    CurveNetUnits units = CurveNetUnits::Seconds;
};

/*
 * Limits the step and the change of step of the components ys, taken together as one vector, to the
 * lengths maxSlope and maxAcceleration allow, scaling every component alike so the direction is kept.
 */
bool
clampMagnitude(const CurveNetCookContext& context,
               const LagSettings& settings,
               const CurveNetKnobValues& maxSlope,
               const CurveNetKnobValues& maxAcceleration,
               const std::string& name,
               double samplesPerUnit,
               std::vector<std::vector<double>>* ys,
               std::string* error)
{
    const std::size_t components = ys->size();
    const std::size_t n = components ? (*ys)[0].size() : 0;
    const auto scaleToLength = [](std::vector<double>* v, double limit) {
        double squared = 0.;
        for (const double x : *v) {
            squared += x * x;
        }
        const double length = std::sqrt(squared);
        if (length > limit) {
            const double scale = limit / length;
            for (double& x : *v) {
                x *= scale;
            }
        }
    };
    std::vector<double> speed(components, 0.), step(components);
    for (std::size_t i = 1; i < n; ++i) {
        if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
            return false;
        }
        for (std::size_t c = 0; c < components; ++c) {
            step[c] = (*ys)[c][i] - (*ys)[c][i - 1];
        }
        if (settings.clampAcceleration) {
            const double limit = maxAcceleration[i];
            if (!(limit >= 0.)) {
                *error = "The maximum acceleration of the curve " + name + " must be 0 or more";

                return false;
            }
            std::vector<double> change(components);
            for (std::size_t c = 0; c < components; ++c) {
                change[c] = step[c] - speed[c];
            }
            scaleToLength(&change, limit / (samplesPerUnit * samplesPerUnit));
            for (std::size_t c = 0; c < components; ++c) {
                step[c] = speed[c] + change[c];
            }
        }
        if (settings.clampSlope) {
            const double limit = maxSlope[i];
            if (!(limit >= 0.)) {
                *error = "The maximum slope of the curve " + name + " must be 0 or more";

                return false;
            }
            scaleToLength(&step, limit / samplesPerUnit);
        }
        for (std::size_t c = 0; c < components; ++c) {
            (*ys)[c][i] = (*ys)[c][i - 1] + step[c];
        }
        speed = step;
    }

    return true;
}

/*
 * Lags the components xs, all with the timing of curve, into ys. One component unless the method
 * is Lag Magnitude.
 */
bool
lagComponents(const CurveNetCookContext& context,
              const LagSettings& settings,
              const LagKnobs& knobs,
              const CurveNetSampleSet::SampledCurve& curve,
              const std::vector<const std::vector<double>*>& xs,
              std::vector<std::vector<double>>* ys,
              std::string* error)
{
    const std::size_t components = xs.size();
    const std::size_t n = components ? xs[0]->size() : 0;
    const std::string& name = curve.name();
    const CurveNetKnobValues* lag[2] = { &knobs.lag[0].of(name), &knobs.lag[1].of(name) };
    const CurveNetKnobValues* overshoot[2] = { &knobs.overshoot[0].of(name), &knobs.overshoot[1].of(name) };
    const CurveNetKnobValues* maxSlope[2] = { &knobs.maxSlope[0].of(name), &knobs.maxSlope[1].of(name) };
    const CurveNetKnobValues* maxAcceleration[2] = { &knobs.maxAcceleration[0].of(name), &knobs.maxAcceleration[1].of(name) };
    const double samplesPerUnit = CurveNetOperator::toSamples(1., settings.units, curve);
    const bool magnitude = settings.method == CurveNetLagMethod::LagMagnitude;

    ys->assign(components, std::vector<double>(n, 0.));
    if (n == 0) {
        return true;
    }
    std::vector<double> y1(components), y2(components);
    for (std::size_t c = 0; c < components; ++c) {
        y1[c] = y2[c] = (*ys)[c][0] = (*xs[c])[0];
    }
    for (std::size_t i = 1; i < n; ++i) {
        if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
            return false;
        }
        int way = 0;
        if (settings.method == CurveNetLagMethod::LagAmplitude) {
            way = (std::abs((*xs[0])[i]) > std::abs(y1[0])) ? 0 : 1;
        } else if (settings.method == CurveNetLagMethod::LagValue) {
            way = ((*xs[0])[i] > y1[0]) ? 0 : 1;
        }
        const double lagValue = (*lag[way])[i];
        if (!(lagValue >= 0.)) {
            *error = "The lag of the curve " + name + " must be 0 or more";

            return false;
        }
        const double lagSamples = lagValue * samplesPerUnit;
        const double a = (lagSamples > 0.) ? std::exp(-std::log(10.) / lagSamples) : 0.;
        const double o = (*overshoot[way])[i];
        for (std::size_t c = 0; c < components; ++c) {
            const double x = (*xs[c])[i];
            y1[c] = x + (y1[c] - x) * a;
            y2[c] = y1[c] + (y2[c] - y1[c]) * a;
            (*ys)[c][i] = y1[c] + o * (y1[c] - y2[c]);
        }
    }

    if (!settings.clampSlope && !settings.clampAcceleration) {
        return true;
    }
    if (magnitude) {
        return clampMagnitude(context, settings, *maxSlope[0], *maxAcceleration[0], name, samplesPerUnit, ys, error);
    }
    for (std::size_t c = 0; c < components; ++c) {
        std::vector<double>& y = (*ys)[c];
        double speed = 0.;
        for (std::size_t i = 1; i < n; ++i) {
            if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                return false;
            }
            double step = y[i] - y[i - 1];
            if (settings.clampAcceleration) {
                const double up = (*maxAcceleration[0])[i];
                const double down = (*maxAcceleration[1])[i];
                if (!(up >= 0.) || !(down >= 0.)) {
                    *error = "The maximum acceleration of the curve " + name + " must be 0 or more";

                    return false;
                }
                const double perSample = samplesPerUnit * samplesPerUnit;
                step = speed + std::clamp(step - speed, -down / perSample, up / perSample);
            }
            if (settings.clampSlope) {
                const double up = (*maxSlope[0])[i];
                const double down = (*maxSlope[1])[i];
                if (!(up >= 0.) || !(down >= 0.)) {
                    *error = "The maximum slope of the curve " + name + " must be 0 or more";

                    return false;
                }
                step = std::clamp(step, -down / samplesPerUnit, up / samplesPerUnit);
            }
            y[i] = y[i - 1] + step;
            speed = step;
        }
    }

    return true;
}

bool
checkFinite(const std::vector<double>& y,
            const std::string& name,
            std::string* error)
{
    for (const double value : y) {
        if (!std::isfinite(value)) {
            *error = "The lagged curve " + name + " holds a value too large for a number";

            return false;
        }
    }

    return true;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetLag::BuildEffect(NodePtr node)
{
    return new CurveNetLag(node);
}

CurveNetLag::CurveNetLag(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetLag::~CurveNetLag()
{
}

void
CurveNetLag::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetLagParamMethod);
    disableAnimation(kCurveNetLagParamClampSlope);
    disableAnimation(kCurveNetLagParamClampAcceleration);
    disableAnimation(kCurveNetOperatorParamUnits);
    refreshLagEnabled();
}

void
CurveNetLag::onKnobsLoaded()
{
    CurveNetNode::onKnobsLoaded();
    refreshLagEnabled();
}

bool
CurveNetLag::knobChanged(KnobI* k,
                         ValueChangedReasonEnum reason,
                         ViewSpec view,
                         double time,
                         bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if ((k == getAttributeKnob(kCurveNetLagParamClampSlope).get()) || (k == getAttributeKnob(kCurveNetLagParamClampAcceleration).get())) {
        refreshLagEnabled();

        return true;
    }

    return handled;
}

void
CurveNetLag::refreshLagEnabled()
{
    double value = 0.;

    if (readValue(kCurveNetLagParamClampSlope, &value, nullptr)) {
        setAttributeEnabled(kCurveNetLagParamMaxSlope, value != 0.);
    }
    if (readValue(kCurveNetLagParamClampAcceleration, &value, nullptr)) {
        setAttributeEnabled(kCurveNetLagParamMaxAcceleration, value != 0.);
    }
}

CurveNetDemand
CurveNetLag::inputDemand(const CurveNetDemand& output,
                         int input,
                         const CurveNetDemandContext& context) const
{
    (void)input;

    return CurveNetOperator::fromIntervalStart(output, context);
}

bool
CurveNetLag::cook(const CurveNetCookContext& context,
                  CurveNetSampleSet* out,
                  std::string* error)
{
    std::string scope;
    double methodIndex = 0., clampSlope = 0., clampAcceleration = 0., unitsIndex = 0.;
    if (!readText(kCurveNetOperatorParamScope, &scope, error) || !readValue(kCurveNetLagParamMethod, &methodIndex, error)
        || !readValue(kCurveNetLagParamClampSlope, &clampSlope, error)
        || !readValue(kCurveNetLagParamClampAcceleration, &clampAcceleration, error)
        || !readValue(kCurveNetOperatorParamUnits, &unitsIndex, error)) {
        return false;
    }
    LagSettings settings;
    settings.method = (CurveNetLagMethod)std::clamp((int)methodIndex, 0, (int)CurveNetLagMethod::LagMagnitude);
    settings.clampSlope = clampSlope != 0.;
    settings.clampAcceleration = clampAcceleration != 0.;
    settings.units = CurveNetOperator::unitsFromChoice(unitsIndex);

    // Each value follows from those before it, so an unbounded curve starts where its interval,
    // the project range, does, whatever frames are asked.
    CurveNetSampleSetConstPtr input;
    if (!CurveNetOperator::startAtInterval(context, context.input(0), &input, error)) {
        return false;
    }
    LagKnobs knobs;
    const std::pair<const char*, CurveNetOperator::CurveKnobValues*> reads[] = {
        { kCurveNetLagParamLag, knobs.lag },
        { kCurveNetLagParamOvershoot, knobs.overshoot },
        { kCurveNetLagParamMaxSlope, knobs.maxSlope },
        { kCurveNetLagParamMaxAcceleration, knobs.maxAcceleration },
    };
    for (const std::pair<const char*, CurveNetOperator::CurveKnobValues*>& read : reads) {
        const KnobIPtr knob = getAttributeKnob(read.first);
        for (int dimension = 0; dimension < 2; ++dimension) {
            const CurveNetOperator::KnobRead sample = [&knob, dimension](const CurveNetCookContext& curveContext, CurveNetKnobValues* values, std::string* readError) {
                return CurveNetNode::sampleKnob(curveContext, knob, dimension, values, readError);
            };
            if (!CurveNetOperator::sampleOverCurves(context, input, scope, sample, &read.second[dimension], error)) {
                return false;
            }
        }
    }

    std::map<std::string, std::vector<double>> magnitudeResults;
    if ((settings.method == CurveNetLagMethod::LagMagnitude) && input) {
        std::vector<std::string> names;
        for (std::size_t c = 0; c < input->curveCount(); ++c) {
            names.push_back(input->curve(c).name());
        }
        const std::vector<std::string> matched = matchCurveNames(scope, names);
        const std::set<std::string> scoped(matched.begin(), matched.end());
        const CurveNetSampleSet::SampledCurve* first = nullptr;
        std::vector<const std::vector<double>*> xs;
        std::vector<std::string> order;
        for (std::size_t c = 0; c < input->curveCount(); ++c) {
            const CurveNetSampleSet::SampledCurve& curve = input->curve(c);
            if (!scoped.count(curve.name())) {
                continue;
            }
            if (!first) {
                first = &curve;
            } else if ((curve.startFrame() != first->startFrame()) || (curve.sampleRate() != first->sampleRate())
                       || (curve.fps() != first->fps()) || (curve.sampleCount() != first->sampleCount())) {
                *error = "Lag Magnitude needs every scoped curve on the same range and rate, but " + first->name() + " and "
                    + curve.name() + " differ";

                return false;
            }
            xs.push_back(&curve.samples());
            order.push_back(curve.name());
        }
        if (first) {
            std::vector<std::vector<double>> ys;
            if (!lagComponents(context, settings, knobs, *first, xs, &ys, error)) {
                return false;
            }
            for (std::size_t c = 0; c < order.size(); ++c) {
                if (!checkFinite(ys[c], order[c], error)) {
                    return false;
                }
                magnitudeResults[order[c]] = std::move(ys[c]);
            }
        }
    }

    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* outCurve, std::string* curveError) {
        if (settings.method == CurveNetLagMethod::LagMagnitude) {
            const std::map<std::string, std::vector<double>>::const_iterator found = magnitudeResults.find(in.name());
            if (found != magnitudeResults.end()) {
                outCurve->samples = found->second;
            }

            return true;
        }
        std::vector<std::vector<double>> ys;
        if (!lagComponents(context, settings, knobs, in, { &in.samples() }, &ys, curveError)) {
            return false;
        }
        outCurve->samples = std::move(ys[0]);

        return checkFinite(outCurve->samples, in.name(), curveError);
    };

    return CurveNetOperator::cookScopedCurves(context, input, scope, fn, out, error);
}

void
registerCurveNetLagPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(lagLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
