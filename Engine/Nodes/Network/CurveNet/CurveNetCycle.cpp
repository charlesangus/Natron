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

#include "CurveNetCycle.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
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

const char* const kCyclePage = "Controls";

// Past 2^53 a double no longer holds every whole sample index.
const double kLargestIndex = 9007199254740992.;

NetworkNodeLayout
cycleLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_CYCLE;
    layout.label = "Cycle";
    layout.description = "Repeats curves before and after themselves, optionally mirrored, stepped so each cycle "
                         "carries on from the last, or blended so the cycles join without a jump.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetCycle.png";
    layout.category = "Timing";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kCyclePage };
    layout.searchAliases = { "loop", "repeat", "cycle", "ping pong", "mirror", "seamless loop" };
    layout.buildEffect = &CurveNetCycle::BuildEffect;

    const std::string page = kCyclePage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetGenerator::numberAttribute(kCurveNetCycleParamCyclesBefore, page, 0., 0., 10.,
                                           "How many cycles are added before each curve. A fraction adds that part of "
                                           "a cycle, rounded to whole samples."),
        CurveNetGenerator::numberAttribute(kCurveNetCycleParamCyclesAfter, page, 0., 0., 10.,
                                           "How many cycles are added after each curve. A fraction adds that part of "
                                           "a cycle, rounded to whole samples."),
        CurveNetOperator::switchAttribute(kCurveNetCycleParamMirrorCycles, page, false,
                                          "Play every other cycle backwards, so the cycles meet without a jump. The "
                                          "input curve itself always plays forwards."),
        CurveNetOperator::switchAttribute(kCurveNetCycleParamBlendStartToEnd, page, false,
                                          "Join the end of every cycle smoothly to the start of the next over Region. "
                                          "The cycles are blended as if they carried on forever, so the ends of the "
                                          "output are blended too and it loops without a jump."),
        CurveNetGenerator::choiceAttribute(kCurveNetCycleParamBlendMethod, page,
                                           { "preserveLength", "overlapSequences", "insertBlendRegion" },
                                           (int)CurveNetCycleBlendMethod::PreserveLength,
                                           "Where the blend goes. Preserve Length blends the last Region of each cycle "
                                           "into the next, keeping the cycle's length. Overlap Sequences starts each "
                                           "cycle Region early and blends the two where they overlap, so the cycles "
                                           "are shorter. Insert Blend Region adds Region of new samples between the "
                                           "cycles, so they are longer."),
        CurveNetGenerator::choiceAttribute(kCurveNetCycleParamShape, page,
                                           { "linear", "easeIn", "easeOut", "easeInEaseOut", "cubic", "add" },
                                           (int)CurveNetCycleShape::Linear,
                                           "How the blend moves from one cycle to the next. Linear mixes at an even "
                                           "pace, Ease In starts slowly, Ease Out ends slowly, and Ease In Ease Out "
                                           "does both, which keeps the slope smooth at both ends. Cubic replaces the "
                                           "blend with a smooth curve leaving one cycle and arriving at the next with "
                                           "their slopes. Add keeps the end of the cycle and adds the jump to the next "
                                           "one in a ramp."),
        CurveNetGenerator::numberAttribute(kCurveNetCycleParamRegion, page, 0., 0., 10.,
                                           "How long each blend lasts, in Units: at most a cycle, or half a cycle with "
                                           "Overlap Sequences. 0 blends nothing."),
        CurveNetGenerator::numberAttribute(kCurveNetCycleParamBias, page, 0., -1., 1.,
                                           "Moves the blend towards the next cycle (above 0) or the cycle it leaves "
                                           "(below 0), from -1 to 1."),
        CurveNetOperator::switchAttribute(kCurveNetCycleParamStep, page, false,
                                          "Offset each cycle so that it starts where the one before it ends, so a "
                                          "curve that rises over a cycle keeps rising. Mirrored cycles already meet, "
                                          "so Step changes nothing with Mirror Cycles on."),
        CurveNetGenerator::curveNameAttribute(kCurveNetCycleParamStepScope, page, "*",
                                              "The curves Step applies to, a pattern of curve names. The other scoped "
                                              "curves repeat without an offset."),
        CurveNetOperator::unitsAttribute(page),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 1, 1);
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

// a / b rounded down, for b > 0.
long long
floorDiv(long long a,
         long long b)
{
    const long long q = a / b;

    return (a % b < 0) ? q - 1 : q;
}

/*
 * The cycles of one curve of n >= 2 samples x. Cycle c holds the samples at c * period + j for j
 * in [0, L], L = n - 1; cycle 0 is the curve itself. Outside [0, L] a cycle carries on along the
 * slope of its end samples, which is what a blend reaching past a cycle's end reads.
 */
class Cycles {
public:
    Cycles(const std::vector<double>& x,
           bool mirror,
           bool stepped)
        : _x(x)
        , _lastIndex((long long)x.size() - 1)
        , _mirror(mirror)
        , _stepped(stepped && !mirror)
        , _step(x.back() - x.front())
    {
    }

    long long lastIndex() const { return _lastIndex; }

    double value(long long c,
                 long long j) const
    {
        double v = 0.;
        if (j < 0) {
            const double first = raw(c, 0);
            v = first + (double)j * (raw(c, 1) - first);
        } else if (j > _lastIndex) {
            const double last = raw(c, _lastIndex);
            v = last + (double)(j - _lastIndex) * (last - raw(c, _lastIndex - 1));
        } else {
            v = raw(c, j);
        }
        // Skipping a zero offset keeps cycle 0, and every cycle without Step, bit for bit.
        if (_stepped && (c != 0)) {
            v += (double)c * _step;
        }

        return v;
    }

private:
    double raw(long long c,
               long long j) const
    {
        const bool backwards = _mirror && ((c % 2) != 0);

        return _x[(std::size_t)(backwards ? _lastIndex - j : j)];
    }

    const std::vector<double>& _x;
    const long long _lastIndex;
    const bool _mirror;
    const bool _stepped;
    const double _step;
};

struct BlendSettings {
    bool on = false;
    CurveNetCycleBlendMethod method = CurveNetCycleBlendMethod::PreserveLength;
    CurveNetCycleShape shape = CurveNetCycleShape::Linear;
    double bias = 0.;
};

/*
 * The value at index w of the cycled curve, index 0 being the first sample of the input. Each
 * seam between cycles c and c + 1 is blended over the indices regionStart(c) + i, i in [0, R]:
 * i = 0 is the earlier cycle's own value and i = R the later one's, so both sides meet the
 * cycles around them.
 */
class CycledCurve {
public:
    CycledCurve(const Cycles& cycles,
                const BlendSettings& blend,
                long long region)
        : _cycles(cycles)
        , _blend(blend)
        , _region(region)
        , _period(cycles.lastIndex())
        , _regionOffset(0)
        , _blendStart(0)
        , _blendEnd(0)
    {
        const long long lastIndex = cycles.lastIndex();
        if (!_blend.on || (_region <= 0)) {
            _blend.on = false;

            return;
        }
        switch (_blend.method) {
        case CurveNetCycleBlendMethod::PreserveLength:
            _period = lastIndex;
            _regionOffset = lastIndex - _region;
            _blendStart = lastIndex - _region;
            _blendEnd = -_region;
            break;
        case CurveNetCycleBlendMethod::OverlapSequences:
            _period = lastIndex - _region;
            _regionOffset = lastIndex - _region;
            _blendStart = lastIndex - _region;
            _blendEnd = 0;
            break;
        case CurveNetCycleBlendMethod::InsertBlendRegion:
            _period = lastIndex + _region;
            _regionOffset = lastIndex;
            _blendStart = lastIndex;
            _blendEnd = -_region;
            break;
        }
    }

    // The distance between the starts of two cycles in a row.
    long long period() const { return _period; }

    double value(long long w) const
    {
        const long long lastIndex = _cycles.lastIndex();
        if (!_blend.on) {
            // Cycles before the input end one sample short of the next and those after start one
            // sample in, so the input's own first and last samples are kept.
            if (w < 0) {
                const long long c = floorDiv(w, lastIndex);

                return _cycles.value(c, w - c * lastIndex);
            }
            if (w <= lastIndex) {
                return _cycles.value(0, w);
            }
            const long long c = (w - 1) / lastIndex;

            return _cycles.value(c, w - c * lastIndex);
        }
        const long long c = floorDiv(w - _regionOffset, _period);
        const long long i = w - _regionOffset - c * _period;
        if (i > _region) {
            return _cycles.value(c + 1, w - (c + 1) * _period);
        }

        return blended(c, i);
    }

private:
    double blended(long long c,
                   long long i) const
    {
        const double from = _cycles.value(c, _blendStart + i);
        const double to = _cycles.value(c + 1, _blendEnd + i);
        if (i == 0) {
            return from;
        }
        if (i == _region) {
            return to;
        }
        const double u = (double)i / (double)_region;
        const double t = u + _blend.bias * u * (1. - u);
        double s = t;
        switch (_blend.shape) {
        case CurveNetCycleShape::Linear:
            break;
        case CurveNetCycleShape::EaseIn:
            s = t * t;
            break;
        case CurveNetCycleShape::EaseOut:
            s = 1. - (1. - t) * (1. - t);
            break;
        case CurveNetCycleShape::EaseInEaseOut:
            s = t * t * (3. - 2. * t);
            break;
        case CurveNetCycleShape::Cubic: {
            const double p0 = _cycles.value(c, _blendStart);
            const double m0 = (p0 - _cycles.value(c, _blendStart - 1)) * (double)_region;
            const double p1 = _cycles.value(c + 1, _blendEnd + _region);
            const double m1 = (_cycles.value(c + 1, _blendEnd + _region + 1) - p1) * (double)_region;
            const double t2 = t * t;
            const double t3 = t2 * t;

            return (2. * t3 - 3. * t2 + 1.) * p0 + (t3 - 2. * t2 + t) * m0 + (3. * t2 - 2. * t3) * p1 + (t3 - t2) * m1;
        }
        case CurveNetCycleShape::Add: {
            const double jump = _cycles.value(c + 1, _blendEnd + _region) - _cycles.value(c, _blendStart + _region);

            return from + t * jump;
        }
        }

        return (1. - s) * from + s * to;
    }

    const Cycles& _cycles;
    BlendSettings _blend;
    long long _region;
    long long _period;
    long long _regionOffset;
    long long _blendStart;
    long long _blendEnd;
};

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetCycle::BuildEffect(NodePtr node)
{
    return new CurveNetCycle(node);
}

CurveNetCycle::CurveNetCycle(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetCycle::~CurveNetCycle()
{
}

void
CurveNetCycle::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    const char* const wholeCook[] = {
        kCurveNetCycleParamCyclesBefore,
        kCurveNetCycleParamCyclesAfter,
        kCurveNetCycleParamMirrorCycles,
        kCurveNetCycleParamBlendStartToEnd,
        kCurveNetCycleParamBlendMethod,
        kCurveNetCycleParamShape,
        kCurveNetCycleParamRegion,
        kCurveNetCycleParamBias,
        kCurveNetCycleParamStep,
        kCurveNetOperatorParamUnits,
    };
    for (const char* attribute : wholeCook) {
        disableAnimation(attribute);
    }
    refreshCycleEnabled();
}

void
CurveNetCycle::onKnobsLoaded()
{
    CurveNetNode::onKnobsLoaded();
    refreshCycleEnabled();
}

bool
CurveNetCycle::knobChanged(KnobI* k,
                           ValueChangedReasonEnum reason,
                           ViewSpec view,
                           double time,
                           bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if ((k == getAttributeKnob(kCurveNetCycleParamBlendStartToEnd).get()) || (k == getAttributeKnob(kCurveNetCycleParamStep).get())) {
        refreshCycleEnabled();

        return true;
    }

    return handled;
}

void
CurveNetCycle::refreshCycleEnabled()
{
    double value = 0.;

    if (readValue(kCurveNetCycleParamBlendStartToEnd, &value, nullptr)) {
        const bool blend = value != 0.;
        const char* const blendKnobs[] = {
            kCurveNetCycleParamBlendMethod,
            kCurveNetCycleParamShape,
            kCurveNetCycleParamRegion,
            kCurveNetCycleParamBias,
        };
        for (const char* attribute : blendKnobs) {
            setAttributeEnabled(attribute, blend);
        }
    }
    if (readValue(kCurveNetCycleParamStep, &value, nullptr)) {
        setAttributeEnabled(kCurveNetCycleParamStepScope, value != 0.);
    }
}

CurveNetDemand
CurveNetCycle::inputDemand(const CurveNetDemand& output,
                           int input,
                           const CurveNetDemandContext& context) const
{
    (void)input;

    return CurveNetOperator::withInterval(output, context);
}

bool
CurveNetCycle::cook(const CurveNetCookContext& context,
                    CurveNetSampleSet* out,
                    std::string* error)
{
    std::string scope, stepScope;
    if (!readText(kCurveNetOperatorParamScope, &scope, error) || !readText(kCurveNetCycleParamStepScope, &stepScope, error)) {
        return false;
    }
    double before = 0., after = 0., mirrorValue = 0., blendValue = 0., methodIndex = 0., shapeIndex = 0., region = 0.,
           bias = 0., stepValue = 0., unitsIndex = 0.;
    const std::pair<const char*, double*> wholeCook[] = {
        { kCurveNetCycleParamCyclesBefore, &before },
        { kCurveNetCycleParamCyclesAfter, &after },
        { kCurveNetCycleParamMirrorCycles, &mirrorValue },
        { kCurveNetCycleParamBlendStartToEnd, &blendValue },
        { kCurveNetCycleParamBlendMethod, &methodIndex },
        { kCurveNetCycleParamShape, &shapeIndex },
        { kCurveNetCycleParamRegion, &region },
        { kCurveNetCycleParamBias, &bias },
        { kCurveNetCycleParamStep, &stepValue },
        { kCurveNetOperatorParamUnits, &unitsIndex },
    };
    for (const std::pair<const char*, double*>& read : wholeCook) {
        if (!readValue(read.first, read.second, error)) {
            return false;
        }
    }
    if (!(before >= 0.) || !(after >= 0.) || !std::isfinite(before) || !std::isfinite(after)) {
        *error = "Cycles Before and Cycles After must be numbers of at least 0";

        return false;
    }
    const bool mirror = mirrorValue != 0.;
    BlendSettings blend;
    blend.on = blendValue != 0.;
    if (blend.on && (!(region >= 0.) || !std::isfinite(region) || !std::isfinite(bias))) {
        *error = "Region must be a number of at least 0 and Bias a number";

        return false;
    }
    blend.method = (CurveNetCycleBlendMethod)std::clamp((int)methodIndex, 0, (int)CurveNetCycleBlendMethod::InsertBlendRegion);
    blend.shape = (CurveNetCycleShape)std::clamp((int)shapeIndex, 0, (int)CurveNetCycleShape::Add);
    blend.bias = std::clamp(bias, -1., 1.);
    const bool step = stepValue != 0.;
    const CurveNetUnits units = CurveNetOperator::unitsFromChoice(unitsIndex);

    // The interval of an unbounded curve, the project range, is the cycle.
    CurveNetSampleSetConstPtr input;
    if (!CurveNetOperator::boundedInput(context, context.input(0), &input, error)) {
        return false;
    }
    std::set<std::string> stepped;
    if (step && input) {
        std::vector<std::string> names;
        names.reserve(input->curveCount());
        for (std::size_t c = 0; c < input->curveCount(); ++c) {
            names.push_back(input->curve(c).name());
        }
        const std::vector<std::string> matched = matchCurveNames(stepScope, names);
        stepped.insert(matched.begin(), matched.end());
    }

    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* outCurve, std::string* curveError) {
        const std::size_t n = in.sampleCount();
        if (n < 2) {
            return true;
        }
        const long long lastIndex = (long long)n - 1;
        long long regionSamples = 0;
        if (blend.on) {
            const double samples = std::round(CurveNetOperator::toSamples(region, units, in));
            if (!(samples <= kLargestIndex)) {
                *curveError = "Region is too long on the curve " + in.name();

                return false;
            }
            regionSamples = (long long)samples;
            if (blend.method == CurveNetCycleBlendMethod::PreserveLength) {
                regionSamples = std::min(regionSamples, lastIndex);
            } else if (blend.method == CurveNetCycleBlendMethod::OverlapSequences) {
                regionSamples = std::min(regionSamples, lastIndex / 2);
            }
        }
        const Cycles cycles(in.samples(), mirror, stepped.count(in.name()) != 0);
        const CycledCurve cycled(cycles, blend, regionSamples);

        const double period = (double)cycled.period();
        const double added = std::round(before * period) + std::round(after * period);
        if (!(added + period < kLargestIndex)) {
            *curveError = "The cycles of the curve " + in.name() + " are too long";

            return false;
        }
        const long long first = -(long long)std::round(before * period);
        const long long last = cycled.period() + (long long)std::round(after * period);
        const std::size_t count = (std::size_t)(last - first) + 1;

        std::vector<double>& y = outCurve->samples;
        y.assign(count, 0.);
        for (std::size_t k = 0; k < count; ++k) {
            if ((k % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                return false;
            }
            y[k] = cycled.value(first + (long long)k);
        }
        outCurve->startFrame = in.frameAtIndex((double)first);

        return true;
    };

    return CurveNetOperator::cookScopedCurves(context, input, scope, fn, out, error);
}

void
registerCurveNetCyclePlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(cycleLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
