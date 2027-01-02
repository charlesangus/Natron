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

#include "CurveNetOperator.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <exception>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"

NATRON_NAMESPACE_ENTER

namespace CurveNetOperator {
namespace {
    NetworkAttribute
    portAttribute(const std::string& name,
                  const std::string& page,
                  const std::string& hint)
    {
        NetworkAttribute in;

        in.name = name;
        in.label = shaderLabelFromScriptName(name);
        in.hint = hint;
        in.page = page;
        in.linkable = true;
        in.port.attribute = name;
        in.port.type = kCurveNetPortType;
        in.port.typeClass = PortTypeClass::Curve;
        in.port.page = page;

        return in;
    }

    // Copies the samples a block at a time, so that a cancel is seen within one interval.
    bool
    copySamples(const CurveNetCookContext& context,
                const std::vector<double>& from,
                std::vector<double>* to)
    {
        to->clear();
        to->reserve(from.size());
        for (std::size_t first = 0; first < from.size(); first += kCurveNetCookCancelInterval) {
            if (context.isCancelled()) {
                return false;
            }
            const std::size_t last = std::min(from.size(), first + (std::size_t)kCurveNetCookCancelInterval);
            to->insert(to->end(), from.begin() + first, from.begin() + last);
        }

        return true;
    }
} // namespace

NetworkAttribute
scopeAttribute(const std::string& page)
{
    return CurveNetGenerator::curveNameAttribute(kCurveNetOperatorParamScope, page, "*",
                                                 "The input curves the node changes: names separated by spaces, where * matches "
                                                 "any run of characters and ? any one character. The other curves pass through "
                                                 "unchanged.");
}

NetworkAttribute
unitsAttribute(const std::string& page)
{
    return CurveNetGenerator::choiceAttribute(kCurveNetOperatorParamUnits, page, { "seconds", "frames", "samples" },
                                              (int)CurveNetUnits::Seconds,
                                              "What the node's times are measured in: seconds, project frames, or samples of "
                                              "each curve at its own sample rate. Changing it does not convert the values.");
}

NetworkAttribute
rateMatchAttribute(const std::string& page)
{
    return CurveNetGenerator::choiceAttribute(kCurveNetOperatorParamRateMatch, page, { "firstInput", "maximum", "minimum", "error" },
                                              (int)CurveNetRateMatch::FirstInput,
                                              "The sample rate the inputs are read at when their rates differ: the first input's, "
                                              "the highest, the lowest, or none, which is an error.");
}

NetworkAttribute
switchAttribute(const std::string& name,
                const std::string& page,
                bool defaultValue,
                const std::string& hint)
{
    NetworkAttribute attribute = CurveNetGenerator::numberAttribute(name, page, defaultValue ? 1. : 0., 0., 1., hint);

    attribute.knob = NetworkKnobKind::Bool;
    attribute.hasDisplayMinimum = false;
    attribute.hasDisplayMaximum = false;

    return attribute;
}

NetworkAttribute
integerAttribute(const std::string& name,
                 const std::string& page,
                 int defaultValue,
                 int minimum,
                 int displayMaximum,
                 const std::string& hint)
{
    NetworkAttribute attribute = CurveNetGenerator::numberAttribute(name, page, defaultValue, minimum, displayMaximum, hint);

    attribute.knob = NetworkKnobKind::Int;
    attribute.hasMinimum = true;
    attribute.minimum = minimum;

    return attribute;
}

NetworkAttribute
upDownAttribute(const std::string& name,
                const std::string& page,
                double defaultValue,
                double displayMinimum,
                double displayMaximum,
                const std::string& hint)
{
    NetworkAttribute attribute = CurveNetGenerator::numberAttribute(name, page, defaultValue, displayMinimum, displayMaximum, hint);

    attribute.dimensions = 2;
    attribute.defaults = { defaultValue, defaultValue };
    attribute.dimensionNames = { "up", "down" };

    return attribute;
}

NetworkAttribute
tupleAttribute(const std::string& name,
               const std::string& page,
               const std::vector<double>& defaults,
               const std::vector<std::string>& dimensionNames,
               double displayMinimum,
               double displayMaximum,
               const std::string& hint)
{
    NetworkAttribute attribute = CurveNetGenerator::numberAttribute(name, page, defaults.empty() ? 0. : defaults.front(), displayMinimum, displayMaximum, hint);

    attribute.dimensions = (int)defaults.size();
    attribute.defaults = defaults;
    attribute.dimensionNames = dimensionNames;

    return attribute;
}

std::string
inputName(int index)
{
    return (index == 0) ? std::string(kCurveNetOperatorParamInput) : std::string(kCurveNetOperatorParamInput) + std::to_string(index);
}

std::vector<CurveNetSampleSetConstPtr>
inputsByPort(const CurveNetCookContext& context,
             const std::vector<std::string>& ports,
             int count)
{
    std::vector<CurveNetSampleSetConstPtr> ret((std::size_t)std::max(0, count));

    for (int k = 0; k < count; ++k) {
        const std::vector<std::string>::const_iterator found = std::find(ports.begin(), ports.end(), inputName(k));
        if (found != ports.end()) {
            ret[(std::size_t)k] = context.input((std::size_t)(found - ports.begin()));
        }
    }

    return ret;
}

void
addInputAttributes(NetworkNodeLayout* layout,
                   const std::string& page,
                   int count,
                   int shown)
{
    for (int i = 0; i < count; ++i) {
        const std::string name = inputName(i);
        NetworkAttribute in = portAttribute(name, page, (i == 0) ? "The curves the node changes." : "More curves the node combines with the first input's.");
        // Port-only attributes are always shown, so only the first one is: the others must be
        // hidden until the user shows them.
        in.portOnly = (i == 0);
        layout->attributes.push_back(in);
        if (i < std::max(1, shown)) {
            layout->defaultPorts.push_back(name);
        }
    }
}

double
toSamples(double value,
          CurveNetUnits units,
          double sampleRate,
          double fps)
{
    switch (units) {
    case CurveNetUnits::Seconds:
        return value * sampleRate;
    case CurveNetUnits::Frames:
        return value * sampleRate / fps;
    case CurveNetUnits::Samples:
        break;
    }

    return value;
}

double
toSamples(double value,
          CurveNetUnits units,
          const CurveNetSampleSet::SampledCurve& curve)
{
    return toSamples(value, units, curve.sampleRate(), curve.fps());
}

double
toFrames(double value,
         CurveNetUnits units,
         double sampleRate,
         double fps)
{
    switch (units) {
    case CurveNetUnits::Seconds:
        return value * fps;
    case CurveNetUnits::Frames:
        break;
    case CurveNetUnits::Samples:
        return value * fps / sampleRate;
    }

    return value;
}

double
toFrames(double value,
         CurveNetUnits units,
         const CurveNetSampleSet::SampledCurve& curve)
{
    return toFrames(value, units, curve.nativeSampleRate(), curve.fps());
}

double
unitsPerSample(CurveNetUnits units,
               const CurveNetSampleSet::SampledCurve& curve)
{
    return 1. / toSamples(1., units, curve);
}

CurveNetCookContext
curveContext(const CurveNetCookContext& context,
             const CurveNetSampleSet::SampledCurve& curve)
{
    CurveNetCookSettings settings = context.settings();

    settings.startFrame = curve.startFrame();
    settings.sampleRate = curve.sampleRate();
    settings.sampleStride = curve.sampleStride();
    settings.fps = curve.fps();
    settings.sampleCount = std::max<std::size_t>(1, curve.sampleCount());
    settings.endFrame = curve.frameAtIndex((double)(settings.sampleCount - 1));

    return context.withSettings(settings);
}

const CurveNetKnobValues&
CurveKnobValues::of(const std::string& curve) const
{
    static const CurveNetKnobValues zero = { { 0. } };
    const std::unordered_map<std::string, std::size_t>::const_iterator found = readOfCurve.find(curve);

    return (found == readOfCurve.end()) ? zero : reads[found->second];
}

bool
sampleOverCurves(const CurveNetCookContext& context,
                 const CurveNetSampleSetConstPtr& input,
                 const std::string& scope,
                 const KnobRead& read,
                 CurveKnobValues* values,
                 std::string* error)
{
    values->reads.clear();
    values->readOfCurve.clear();
    if (!input) {
        return !context.isCancelled();
    }
    std::vector<std::string> names;
    names.reserve(input->curveCount());
    for (std::size_t c = 0; c < input->curveCount(); ++c) {
        names.push_back(input->curve(c).name());
    }
    const std::vector<std::string> matched = matchCurveNames(scope, names);
    const std::set<std::string> scoped(matched.begin(), matched.end());

    typedef std::tuple<double, double, double, std::size_t> Timing;
    std::map<Timing, std::size_t> readOfTiming;
    for (std::size_t c = 0; c < input->curveCount(); ++c) {
        const CurveNetSampleSet::SampledCurve& curve = input->curve(c);
        if (!scoped.count(curve.name())) {
            continue;
        }
        const Timing timing(curve.startFrame(), curve.sampleRate(), curve.fps(), curve.sampleCount());
        std::map<Timing, std::size_t>::const_iterator found = readOfTiming.find(timing);
        if (found == readOfTiming.end()) {
            CurveNetKnobValues once;
            if (!read(curveContext(context, curve), &once, error)) {
                return false;
            }
            values->reads.push_back(std::move(once));
            found = readOfTiming.insert(std::make_pair(timing, values->reads.size() - 1)).first;
        }
        values->readOfCurve[curve.name()] = found->second;
    }

    return !context.isCancelled();
}

CurveNetUnits
unitsFromChoice(double index)
{
    return (CurveNetUnits)std::clamp((int)index, 0, (int)CurveNetUnits::Samples);
}

CurveNetRateMatch
rateMatchFromChoice(double index)
{
    return (CurveNetRateMatch)std::clamp((int)index, 0, (int)CurveNetRateMatch::Error);
}

CurveNetUnitValues
unitValuesFromChoice(double index)
{
    return (CurveNetUnitValues)std::clamp((int)index, 0, (int)CurveNetUnitValues::RelativeToStartEnd);
}

namespace {
    CurveNetDescription
    describeSettings(const CurveNetSampleSet::SampledCurve& curve)
    {
        CurveNetDescription description;

        description.name = curve.name();
        description.startFrame = curve.startFrame();
        description.sampleRate = curve.sampleRate();
        description.fps = curve.fps();
        description.interpolation = curve.interpolation();
        description.extendLeft = curve.extendLeft();
        description.extendRight = curve.extendRight();
        description.defaultValue = curve.defaultValue();
        description.unbounded = curve.isUnbounded();
        description.sampleStride = curve.sampleStride();

        return description;
    }
} // namespace

CurveNetDescription
describe(const CurveNetSampleSet::SampledCurve& curve)
{
    CurveNetDescription description = describeSettings(curve);

    description.samples = curve.samples();

    return description;
}

bool
describe(const CurveNetCookContext& context,
         const CurveNetSampleSet::SampledCurve& curve,
         CurveNetDescription* description)
{
    *description = describeSettings(curve);

    return copySamples(context, curve.samples(), &description->samples);
}

void
applyCurvePage(const CurveNetCookSettings& settings,
               CurveNetDescription* description)
{
    if (!settings.interpolationFromInput) {
        description->interpolation = settings.interpolation;
    }
    if (!settings.extendLeftFromInput) {
        description->extendLeft = settings.extendLeft;
    }
    if (!settings.extendRightFromInput) {
        description->extendRight = settings.extendRight;
    }
    if (!settings.defaultValueFromInput) {
        description->defaultValue = settings.defaultValue;
    }
}

bool
cookScopedCurves(const CurveNetCookContext& context,
                 const CurveNetSampleSetConstPtr& input,
                 const std::string& scope,
                 const CurveFunction& fn,
                 CurveNetSampleSet* out,
                 std::string* error)
{
    if (!input) {
        return !context.isCancelled();
    }
    const std::size_t count = input->curveCount();
    std::vector<std::string> names;
    names.reserve(count);
    for (std::size_t c = 0; c < count; ++c) {
        names.push_back(input->curve(c).name());
    }
    const std::vector<std::string> matched = matchCurveNames(scope, names);
    const std::set<std::string> scoped(matched.begin(), matched.end());

    std::vector<CurveNetDescription> results(count);
    std::vector<std::string> errors(count);
    std::vector<char> failed(count, 0);
    std::atomic<bool> stop(false);
    std::exception_ptr thrown;
    std::mutex thrownMutex;

    const auto work = [&](std::size_t c) {
        if (stop.load()) {
            return;
        }
        try {
            const CurveNetSampleSet::SampledCurve& from = input->curve(c);
            CurveNetDescription& to = results[c];
            to = describeSettings(from);
            if (!copySamples(context, from.samples(), &to.samples)) {
                failed[c] = 1;
                stop.store(true);

                return;
            }
            if (!scoped.count(from.name())) {
                return;
            }
            applyCurvePage(context.settings(), &to);
            if (!fn(from, &to, &errors[c])) {
                failed[c] = 1;
                stop.store(true);

                return;
            }
            to.name = from.name();
        } catch (...) {
            stop.store(true);
            std::lock_guard<std::mutex> lock(thrownMutex);
            if (!thrown) {
                thrown = std::current_exception();
            }
        }
    };

    CurveNetGenerator::forEachCurve(count, work);
    if (thrown) {
        std::rethrow_exception(thrown);
    }
    for (std::size_t c = 0; c < count; ++c) {
        if (failed[c]) {
            if (!errors[c].empty()) {
                *error = errors[c];
            }

            return false;
        }
    }
    if (context.isCancelled()) {
        return false;
    }
    for (std::size_t c = 0; c < count; ++c) {
        if (!out->addCurve(std::move(results[c]), error)) {
            return false;
        }
    }

    return true;
} // cookScopedCurves

double
intervalStart(const CurveNetSampleSet::SampledCurve& curve,
              const CurveNetCookSettings& settings)
{
    return curve.isUnbounded() ? settings.projectStartFrame : curve.startFrame();
}

double
intervalEnd(const CurveNetSampleSet::SampledCurve& curve,
            const CurveNetCookSettings& settings)
{
    if (!curve.isUnbounded()) {
        return curve.endFrame();
    }
    const double start = settings.projectStartFrame;
    const double length = std::max(0., settings.projectEndFrame - start);
    if (curve.sampleRate() == curve.fps()) {
        return start + std::ceil(length - 1e-9);
    }
    const double steps = std::ceil(length * curve.sampleRate() / curve.fps() - 1e-9);

    return start + steps * curve.fps() / curve.sampleRate();
}

bool
window(const CurveNetCookContext& context,
       const CurveNetSampleSet::SampledCurve& curve,
       double start,
       double end,
       CurveNetDescription* out,
       std::string* error)
{
    const double first = std::ceil(curve.indexAtFrame(start) - 1e-9);
    const double last = std::max(first, std::ceil(curve.indexAtFrame(end) - 1e-9));
    if (!std::isfinite(first) || !std::isfinite(last) || !(last - first < 9007199254740992.)) {
        *error = "The curve " + curve.name() + " is too long to cut";

        return false;
    }
    *out = describeSettings(curve);
    out->unbounded = false;
    out->startFrame = curve.frameAtIndex(first);
    const std::size_t count = (std::size_t)(last - first) + 1;
    out->samples.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
            return false;
        }
        out->samples[i] = curve.sampleAtIndex(first + (double)i);
    }

    return true;
}

namespace {
    // input with each unbounded curve replaced by cut(curve, &description), and the others copied.
    bool
    cutUnbounded(const CurveNetCookContext& context,
                 const CurveNetSampleSetConstPtr& input,
                 const std::function<bool(const CurveNetSampleSet::SampledCurve&, CurveNetDescription*, std::string*)>& cut,
                 CurveNetSampleSetConstPtr* out,
                 std::string* error)
    {
        *out = input;
        if (!input) {
            return true;
        }
        bool any = false;
        for (std::size_t c = 0; c < input->curveCount(); ++c) {
            any = any || input->curve(c).isUnbounded();
        }
        if (!any) {
            return true;
        }
        const std::shared_ptr<CurveNetSampleSet> set = std::make_shared<CurveNetSampleSet>();
        for (std::size_t c = 0; c < input->curveCount(); ++c) {
            const CurveNetSampleSet::SampledCurve& curve = input->curve(c);
            CurveNetDescription description;
            if (curve.isUnbounded()) {
                if (!cut(curve, &description, error)) {
                    return false;
                }
            } else if (!describe(context, curve, &description)) {
                return false;
            }
            if (!set->addCurve(std::move(description), error)) {
                return false;
            }
        }
        *out = set;

        return true;
    }
} // namespace

bool
boundedInput(const CurveNetCookContext& context,
             const CurveNetSampleSetConstPtr& input,
             CurveNetSampleSetConstPtr* out,
             std::string* error)
{
    return cutUnbounded(context, input, [&context](const CurveNetSampleSet::SampledCurve& curve, CurveNetDescription* description, std::string* cutError) { return window(context, curve, intervalStart(curve, context.settings()), intervalEnd(curve, context.settings()), description, cutError); }, out, error);
}

bool
startAtInterval(const CurveNetCookContext& context,
                const CurveNetSampleSetConstPtr& input,
                CurveNetSampleSetConstPtr* out,
                std::string* error)
{
    return cutUnbounded(context, input, [&context](const CurveNetSampleSet::SampledCurve& curve, CurveNetDescription* description, std::string* cutError) {
        const double start = intervalStart(curve, context.settings());
        if (!window(context, curve, start, std::max(start, curve.endFrame()), description, cutError)) {
            return false;
        }
        description->unbounded = true;

        return true; }, out, error);
}

int
portOfInput(const std::vector<std::string>& ports,
            int input)
{
    if ((input < 0) || ((std::size_t)input >= ports.size())) {
        return -1;
    }
    const std::string& port = ports[(std::size_t)input];
    if (port == inputName(0)) {
        return 0;
    }
    const std::string prefix = kCurveNetOperatorParamInput;
    if ((port.size() <= prefix.size()) || (port.compare(0, prefix.size(), prefix) != 0)) {
        return -1;
    }
    int k = 0;
    for (std::size_t i = prefix.size(); i < port.size(); ++i) {
        if ((port[i] < '0') || (port[i] > '9') || (k > 1000000)) {
            return -1;
        }
        k = k * 10 + (port[i] - '0');
    }

    return (inputName(k) == port) ? k : -1;
}

CurveNetDemand
fromIntervalStart(const CurveNetDemand& output,
                  const CurveNetDemandContext& context)
{
    if (output.isEmpty()) {
        return output;
    }
    const double start = context.projectStartFrame;

    return CurveNetDemand::frames(start, std::max(start, output.endFrame));
}

CurveNetDemand
withInterval(const CurveNetDemand& output,
             const CurveNetDemandContext& context)
{
    // Inputs read at another curve's frames fall between their own samples, and a cubic read
    // takes two on either side.
    const double margin = context.framesOfSamples(2.);

    return output.united(context.projectRange()).widened(margin, margin);
}
} // namespace CurveNetOperator

NATRON_NAMESPACE_EXIT
