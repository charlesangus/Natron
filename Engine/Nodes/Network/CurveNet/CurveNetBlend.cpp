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

#include "CurveNetBlend.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QThread>

#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNamePattern.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Nodes/Network/NetworkNode.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kBlendPage = "Controls";

NetworkNodeLayout
blendLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_BLEND;
    layout.label = "Blend";
    layout.description = "Blends the curves of several inputs by weight curves, proportionally or as differences from a "
                         "base, with rotations blended along the shortest path.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetBlend.png";
    layout.category = "Combine";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kBlendPage };
    layout.searchAliases = { "blend", "mix", "weight", "pose", "interpolate", "crossfade" };
    layout.buildEffect = &CurveNetBlend::BuildEffect;

    const std::string page = kBlendPage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetGenerator::choiceAttribute(kCurveNetBlendParamMethod, page, { "proportional", "difference" },
                                           (int)CurveNetBlendMethod::Proportional,
                                           "Proportional weighs each source by its weight over the sum of the weights, "
                                           "taking in1 where the weights sum to 0. Difference adds to in1, the base, each "
                                           "later source's difference from it, times its weight, so that all weights at 0 "
                                           "give the base."),
        CurveNetOperator::switchAttribute(kCurveNetBlendParamOmitFirstWeight, page, false,
                                          "With Method Difference, the base's weight has no effect: when this is on, the "
                                          "first weight curve weighs in2 instead of in1."),
        CurveNetGenerator::choiceAttribute(kCurveNetBlendParamRotationBlending, page,
                                           { "euler", "shortestPathLinear", "shortestPathFastLinear" },
                                           (int)CurveNetBlendRotation::Euler,
                                           "How curves named <prefix>rx, <prefix>ry and <prefix>rz, a rotation in degrees, "
                                           "are blended. Euler blends each angle like any other curve. Shortest Path Linear "
                                           "blends the rotations along the shortest arc between them, and Shortest Path Fast "
                                           "Linear approximates that more quickly."),
        CurveNetOperator::switchAttribute(kCurveNetBlendParamUseRotationHint, page, false,
                                          "Turns the first blended rotation back into the angles nearest Rotation Hint, "
                                          "instead of angles between -180 and 180."),
        CurveNetOperator::tupleAttribute(kCurveNetBlendParamRotationHint, page, { 0., 0., 0. }, { "x", "y", "z" }, -180., 180.,
                                         "The angles in degrees the first blended rotation is kept near when Use Rotation "
                                         "Hint is on; the later samples stay near the one before."),
    };
    const std::size_t firstInput = layout.attributes.size();
    CurveNetOperator::addInputAttributes(&layout, page, kCurveNetBlendInputCount, 3);
    for (std::size_t a = firstInput; a < layout.attributes.size(); ++a) {
        if (a == firstInput) {
            layout.attributes[a].hint = "The weight curves: the first weighs in1, the next in2, and so on.";
        } else if (a == firstInput + 1) {
            layout.attributes[a].hint = "The base source, whose curves in Scope are the output curves.";
        } else {
            layout.attributes[a].hint = "A source blended with the base.";
        }
    }
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

typedef const CurveNetSampleSet::SampledCurve* SampledCurvePtr;

const double kDegrees = 57.295779513082320876798154814105;

CurveNetQuaternion
multiply(const CurveNetQuaternion& a,
         const CurveNetQuaternion& b)
{
    CurveNetQuaternion q;
    q.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
    q.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
    q.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
    q.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;

    return q;
}

CurveNetQuaternion
conjugate(const CurveNetQuaternion& q)
{
    CurveNetQuaternion c;
    c.w = q.w;
    c.x = -q.x;
    c.y = -q.y;
    c.z = -q.z;

    return c;
}

double
dot(const CurveNetQuaternion& a,
    const CurveNetQuaternion& b)
{
    return a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z;
}

CurveNetQuaternion
scaled(const CurveNetQuaternion& q,
       double s)
{
    CurveNetQuaternion r;
    r.w = q.w * s;
    r.x = q.x * s;
    r.y = q.y * s;
    r.z = q.z * s;

    return r;
}

// q, or -q, the same rotation, whichever lies in the hemisphere of reference.
CurveNetQuaternion
alignedTo(const CurveNetQuaternion& q,
          const CurveNetQuaternion& reference)
{
    return (dot(q, reference) < 0.) ? scaled(q, -1.) : q;
}

// q normalised; fallback when q is too short to have a direction.
CurveNetQuaternion
normalized(const CurveNetQuaternion& q,
           const CurveNetQuaternion& fallback)
{
    const double length = std::sqrt(dot(q, q));

    return (length > 1e-12) ? scaled(q, 1. / length) : fallback;
}

// The rotation q taken t times along the shortest arc: q^t.
CurveNetQuaternion
power(CurveNetQuaternion q,
      double t)
{
    if (q.w < 0.) {
        q = scaled(q, -1.);
    }
    const double half = std::acos(std::min(1., q.w));
    const double s = std::sin(half);
    if (s < 1e-15) {
        return CurveNetQuaternion();
    }
    const double k = std::sin(t * half) / s;
    CurveNetQuaternion r;
    r.w = std::cos(t * half);
    r.x = q.x * k;
    r.y = q.y * k;
    r.z = q.z * k;

    return r;
}

// a moved by t along the shortest arc towards b.
CurveNetQuaternion
slerp(const CurveNetQuaternion& a,
      const CurveNetQuaternion& b,
      double t)
{
    return multiply(a, power(multiply(conjugate(a), b), t));
}

// The identity moved by t towards d, normalised linearly rather than along the arc.
CurveNetQuaternion
nlerpFromIdentity(const CurveNetQuaternion& d,
                  double t)
{
    const CurveNetQuaternion aligned = alignedTo(d, CurveNetQuaternion());
    CurveNetQuaternion sum = scaled(aligned, t);
    sum.w += 1. - t;

    return normalized(sum, CurveNetQuaternion());
}

// value moved by whole turns to lie nearest near.
double
nearestTurn(double value,
            double near)
{
    return value + 360. * std::round((near - value) / 360.);
}

struct BlendSettings {
    CurveNetBlendMethod method = CurveNetBlendMethod::Proportional;
    bool omitFirstWeight = false;
    CurveNetBlendRotation rotation = CurveNetBlendRotation::Euler;
    bool useHint = false;
    double hint[3] = { 0., 0., 0. };
};

// A source curve, or rotation triple, with the weight curve of its input; null weighs 0.
struct BlendSource {
    int port = 0;
    SampledCurvePtr curves[3] = { nullptr, nullptr, nullptr };
    SampledCurvePtr weight = nullptr;
};

// One unit of work: a base curve, or a rotation triple of base curves, and its sources, the base first.
struct BlendUnit {
    std::size_t outputs[3] = { 0, 0, 0 };
    int size = 1;
    std::vector<BlendSource> sources;
};

// Reads curve at sample i of the output frame, which is frameCurve's grid.
double
valueAt(SampledCurvePtr curve,
        SampledCurvePtr frameCurve,
        std::size_t i,
        double frame)
{
    return (curve == frameCurve) ? curve->samples()[i] : curve->sample(frame);
}

CurveNetDescription
describeOnFrame(const CurveNetSampleSet::SampledCurve& base,
                const CurveNetSampleSet::SampledCurve& frameCurve)
{
    CurveNetDescription description;
    description.name = base.name();
    description.startFrame = frameCurve.startFrame();
    description.sampleRate = frameCurve.sampleRate();
    description.sampleStride = frameCurve.sampleStride();
    description.fps = frameCurve.fps();
    description.interpolation = base.interpolation();
    description.extendLeft = base.extendLeft();
    description.extendRight = base.extendRight();
    description.defaultValue = base.defaultValue();
    description.unbounded = frameCurve.isUnbounded();

    return description;
}

double
blendScalar(const BlendSettings& settings,
            const std::vector<BlendSource>& sources,
            const std::vector<double>& values,
            const std::vector<double>& weights)
{
    const double base = values[0];

    if (settings.method == CurveNetBlendMethod::Difference) {
        double ret = base;
        for (std::size_t s = 1; s < sources.size(); ++s) {
            ret += weights[s] * (values[s] - base);
        }

        return ret;
    }
    double sum = 0., acc = 0.;
    for (std::size_t s = 0; s < sources.size(); ++s) {
        sum += weights[s];
        acc += weights[s] * values[s];
    }

    return (sum == 0.) ? base : acc / sum;
}

CurveNetQuaternion
blendRotation(const BlendSettings& settings,
              const std::vector<CurveNetQuaternion>& rotations,
              const std::vector<double>& weights)
{
    const CurveNetQuaternion& base = rotations[0];
    const bool fast = settings.rotation == CurveNetBlendRotation::ShortestPathFastLinear;

    if (settings.method == CurveNetBlendMethod::Difference) {
        CurveNetQuaternion ret = base;
        for (std::size_t s = 1; s < rotations.size(); ++s) {
            const CurveNetQuaternion difference = multiply(conjugate(base), rotations[s]);
            ret = multiply(ret, fast ? nlerpFromIdentity(difference, weights[s]) : power(difference, weights[s]));
        }

        return ret;
    }
    double sum = 0.;
    for (double weight : weights) {
        sum += weight;
    }
    if (sum == 0.) {
        return base;
    }
    if (fast) {
        CurveNetQuaternion acc;
        acc.w = 0.;
        for (std::size_t s = 0; s < rotations.size(); ++s) {
            const CurveNetQuaternion aligned = alignedTo(rotations[s], base);
            const double w = weights[s] / sum;
            acc.w += w * aligned.w;
            acc.x += w * aligned.x;
            acc.y += w * aligned.y;
            acc.z += w * aligned.z;
        }

        return normalized(acc, base);
    }
    CurveNetQuaternion ret = rotations[0];
    double accumulated = weights[0] / sum;
    for (std::size_t s = 1; s < rotations.size(); ++s) {
        const double w = weights[s] / sum;
        accumulated += w;
        if (accumulated != 0.) {
            ret = slerp(ret, rotations[s], w / accumulated);
        }
    }

    return ret;
} // blendRotation

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetBlend::BuildEffect(NodePtr node)
{
    return new CurveNetBlend(node);
}

CurveNetBlend::CurveNetBlend(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetBlend::~CurveNetBlend()
{
}

CurveNetQuaternion
CurveNetBlend::fromEuler(const double degrees[3])
{
    const double cx = std::cos(degrees[0] / kDegrees / 2.), sx = std::sin(degrees[0] / kDegrees / 2.);
    const double cy = std::cos(degrees[1] / kDegrees / 2.), sy = std::sin(degrees[1] / kDegrees / 2.);
    const double cz = std::cos(degrees[2] / kDegrees / 2.), sz = std::sin(degrees[2] / kDegrees / 2.);
    CurveNetQuaternion q;
    q.w = cz * cy * cx + sz * sy * sx;
    q.x = cz * cy * sx - sz * sy * cx;
    q.y = cz * sy * cx + sz * cy * sx;
    q.z = sz * cy * cx - cz * sy * sx;

    return q;
}

void
CurveNetBlend::toEuler(const CurveNetQuaternion& q,
                       const double* near,
                       double degrees[3])
{
    const double principal[3] = {
        std::atan2(2. * (q.w * q.x + q.y * q.z), 1. - 2. * (q.x * q.x + q.y * q.y)) * kDegrees,
        std::asin(std::clamp(2. * (q.w * q.y - q.z * q.x), -1., 1.)) * kDegrees,
        std::atan2(2. * (q.w * q.z + q.x * q.y), 1. - 2. * (q.y * q.y + q.z * q.z)) * kDegrees,
    };
    if (!near) {
        std::copy(principal, principal + 3, degrees);

        return;
    }
    const double flipped[3] = { principal[0] + 180., 180. - principal[1], principal[2] + 180. };
    double best = -1.;
    for (const double* candidate : { principal, flipped }) {
        double moved[3], distance = 0.;
        for (int d = 0; d < 3; ++d) {
            moved[d] = nearestTurn(candidate[d], near[d]);
            distance += (moved[d] - near[d]) * (moved[d] - near[d]);
        }
        if ((best < 0.) || (distance < best)) {
            best = distance;
            std::copy(moved, moved + 3, degrees);
        }
    }
}

void
CurveNetBlend::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    const char* const wholeCook[] = {
        kCurveNetOperatorParamScope,
        kCurveNetBlendParamMethod,
        kCurveNetBlendParamOmitFirstWeight,
        kCurveNetBlendParamRotationBlending,
        kCurveNetBlendParamUseRotationHint,
        kCurveNetBlendParamRotationHint,
    };
    for (const char* attribute : wholeCook) {
        disableAnimation(attribute);
    }
    refreshBlendEnabled();
}

void
CurveNetBlend::onKnobsLoaded()
{
    CurveNetNode::onKnobsLoaded();
    refreshBlendEnabled();
}

bool
CurveNetBlend::knobChanged(KnobI* k,
                           ValueChangedReasonEnum reason,
                           ViewSpec view,
                           double time,
                           bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if ((k == getAttributeKnob(kCurveNetBlendParamMethod).get()) || (k == getAttributeKnob(kCurveNetBlendParamRotationBlending).get()) || (k == getAttributeKnob(kCurveNetBlendParamUseRotationHint).get())) {
        refreshBlendEnabled();

        return true;
    }

    return handled;
}

void
CurveNetBlend::refreshBlendEnabled()
{
    double method = 0., rotation = 0., useHint = 0.;

    if (readValue(kCurveNetBlendParamMethod, &method, nullptr)) {
        setAttributeEnabled(kCurveNetBlendParamOmitFirstWeight, (int)method == (int)CurveNetBlendMethod::Difference);
    }
    if (readValue(kCurveNetBlendParamRotationBlending, &rotation, nullptr) && readValue(kCurveNetBlendParamUseRotationHint, &useHint, nullptr)) {
        const bool shortestPath = (int)rotation != (int)CurveNetBlendRotation::Euler;
        setAttributeEnabled(kCurveNetBlendParamUseRotationHint, shortestPath);
        setAttributeEnabled(kCurveNetBlendParamRotationHint, shortestPath && (useHint != 0.));
    }
}

CurveNetDemand
CurveNetBlend::inputDemand(const CurveNetDemand& output,
                           int input,
                           const CurveNetDemandContext& context) const
{
    (void)input;

    return CurveNetOperator::withInterval(output, context);
}

bool
CurveNetBlend::cook(const CurveNetCookContext& context,
                    CurveNetSampleSet* out,
                    std::string* error)
{
    double method = 0., omit = 0., rotation = 0., useHint = 0.;
    BlendSettings settings;
    const std::pair<const char*, double*> wholeCook[] = {
        { kCurveNetBlendParamMethod, &method },
        { kCurveNetBlendParamOmitFirstWeight, &omit },
        { kCurveNetBlendParamRotationBlending, &rotation },
        { kCurveNetBlendParamUseRotationHint, &useHint },
    };
    for (const std::pair<const char*, double*>& read : wholeCook) {
        if (!readValue(read.first, read.second, error)) {
            return false;
        }
    }
    for (int d = 0; d < 3; ++d) {
        if (!readValue(kCurveNetBlendParamRotationHint, &settings.hint[d], error, d)) {
            return false;
        }
    }
    std::string scope;
    if (!readText(kCurveNetOperatorParamScope, &scope, error)) {
        return false;
    }
    settings.method = (CurveNetBlendMethod)std::clamp((int)method, 0, (int)CurveNetBlendMethod::Difference);
    settings.omitFirstWeight = (settings.method == CurveNetBlendMethod::Difference) && (omit != 0.);
    settings.rotation = (CurveNetBlendRotation)std::clamp((int)rotation, 0, (int)CurveNetBlendRotation::ShortestPathFastLinear);
    settings.useHint = useHint != 0.;

    const std::vector<CurveNetSampleSetConstPtr> inputs = CurveNetOperator::inputsByPort(context, getPorts(), kCurveNetBlendInputCount);
    const CurveNetSampleSetConstPtr& weights = inputs[0];
    const CurveNetSampleSetConstPtr& base = inputs[1];
    if (!base) {
        return !context.isCancelled();
    }
    std::vector<std::map<std::string, SampledCurvePtr>> byName(inputs.size());
    for (std::size_t j = 1; j < inputs.size(); ++j) {
        for (std::size_t c = 0; inputs[j] && c < inputs[j]->curveCount(); ++c) {
            byName[j][inputs[j]->curve(c).name()] = &inputs[j]->curve(c);
        }
    }
    const auto weightOf = [&](int port) -> SampledCurvePtr {
        const int index = port - (settings.omitFirstWeight ? 2 : 1);
        return (weights && (index >= 0) && (index < (int)weights->curveCount())) ? &weights->curve(index) : nullptr;
    };
    const SampledCurvePtr firstWeight = (weights && (weights->curveCount() > 0)) ? &weights->curve(0) : nullptr;

    std::vector<std::string> names;
    for (std::size_t c = 0; c < base->curveCount(); ++c) {
        names.push_back(base->curve(c).name());
    }
    const std::vector<std::string> matched = matchCurveNames(scope, names);
    const std::set<std::string> inScope(matched.begin(), matched.end());

    std::vector<BlendUnit> units;
    std::vector<bool> inUnit(base->curveCount(), false);
    std::map<std::string, std::size_t> indexOf;
    for (std::size_t c = 0; c < names.size(); ++c) {
        indexOf[names[c]] = c;
    }
    if (settings.rotation != CurveNetBlendRotation::Euler) {
        for (std::size_t c = 0; c < names.size(); ++c) {
            const std::string& name = names[c];
            if ((name.size() < 2) || (name.compare(name.size() - 2, 2, "rx") != 0) || !inScope.count(name)) {
                continue;
            }
            const std::string prefix = name.substr(0, name.size() - 2);
            const std::string axes[3] = { name, prefix + "ry", prefix + "rz" };
            if (!inScope.count(axes[1]) || !inScope.count(axes[2])) {
                continue;
            }
            BlendUnit unit;
            unit.size = 3;
            for (int a = 0; a < 3; ++a) {
                unit.outputs[a] = indexOf[axes[a]];
                inUnit[unit.outputs[a]] = true;
            }
            for (int port = 1; port < (int)inputs.size(); ++port) {
                BlendSource source;
                source.port = port;
                source.weight = weightOf(port);
                bool complete = true;
                for (int a = 0; a < 3; ++a) {
                    const std::map<std::string, SampledCurvePtr>::const_iterator found = byName[port].find(axes[a]);
                    complete = complete && (found != byName[port].end());
                    source.curves[a] = complete ? found->second : nullptr;
                }
                if (complete) {
                    unit.sources.push_back(source);
                }
            }
            units.push_back(unit);
        }
    }
    for (std::size_t c = 0; c < names.size(); ++c) {
        if (inUnit[c] || !inScope.count(names[c])) {
            continue;
        }
        BlendUnit unit;
        unit.outputs[0] = c;
        for (int port = 1; port < (int)inputs.size(); ++port) {
            const std::map<std::string, SampledCurvePtr>::const_iterator found = byName[port].find(names[c]);
            if (found != byName[port].end()) {
                BlendSource source;
                source.port = port;
                source.curves[0] = found->second;
                source.weight = weightOf(port);
                unit.sources.push_back(source);
            }
        }
        units.push_back(unit);
    }

    std::vector<CurveNetDescription> descriptions(base->curveCount());
    std::atomic<bool> stopped(false);
    for (std::size_t c = 0; c < names.size(); ++c) {
        if (!inScope.count(names[c]) && !CurveNetOperator::describe(context, base->curve(c), &descriptions[c])) {
            return false;
        }
    }
    CurveNetGenerator::forEachCurve(units.size(), [&](std::size_t u) {
        const BlendUnit& unit = units[u];
        const SampledCurvePtr baseCurve = unit.sources[0].curves[0];
        const SampledCurvePtr frameCurve = firstWeight ? firstWeight : baseCurve;
        const std::size_t count = frameCurve->sampleCount();
        const std::size_t sourceCount = unit.sources.size();
        for (int a = 0; a < unit.size; ++a) {
            CurveNetDescription& description = descriptions[unit.outputs[a]];
            description = describeOnFrame(*unit.sources[0].curves[a], *frameCurve);
            CurveNetOperator::applyCurvePage(context.settings(), &description);
            description.samples.resize(count);
        }

        std::vector<double> values(sourceCount), weightValues(sourceCount);
        std::vector<CurveNetQuaternion> rotations(sourceCount);
        double previous[3] = { 0., 0., 0. };
        for (std::size_t i = 0; i < count; ++i) {
            if ((i % kCurveNetCookCancelInterval == 0) && (stopped.load() || context.isCancelled())) {
                stopped = true;

                return;
            }
            const double frame = frameCurve->frameAtIndex((double)i);
            for (std::size_t s = 0; s < sourceCount; ++s) {
                const SampledCurvePtr weight = unit.sources[s].weight;
                weightValues[s] = weight ? valueAt(weight, frameCurve, i, frame) : 0.;
            }
            if (unit.size == 1) {
                for (std::size_t s = 0; s < sourceCount; ++s) {
                    values[s] = valueAt(unit.sources[s].curves[0], frameCurve, i, frame);
                }
                descriptions[unit.outputs[0]].samples[i] = blendScalar(settings, unit.sources, values, weightValues);
                continue;
            }
            for (std::size_t s = 0; s < sourceCount; ++s) {
                double angles[3];
                for (int a = 0; a < 3; ++a) {
                    angles[a] = valueAt(unit.sources[s].curves[a], frameCurve, i, frame);
                }
                rotations[s] = fromEuler(angles);
            }
            const CurveNetQuaternion blended = blendRotation(settings, rotations, weightValues);
            const double* near = (i > 0) ? previous : (settings.useHint ? settings.hint : nullptr);
            double angles[3];
            toEuler(blended, near, angles);
            for (int a = 0; a < 3; ++a) {
                descriptions[unit.outputs[a]].samples[i] = angles[a];
                previous[a] = angles[a];
            }
        }
    });
    if (stopped.load() || context.isCancelled()) {
        return false;
    }
    for (CurveNetDescription& description : descriptions) {
        if (!out->addCurve(std::move(description), error)) {
            return false;
        }
    }

    return true;
} // CurveNetBlend::cook

void
registerCurveNetBlendPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(blendLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
