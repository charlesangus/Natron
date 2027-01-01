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

#include "CurveNetSpring.h"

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

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kSpringPage = "Controls";

NetworkNodeLayout
springLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_SPRING;
    layout.label = "Spring";
    layout.description = "Makes curves move like a mass on a damped spring, pulled towards their input or pushed by "
                         "it, so that they bounce and settle.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetSpring.png";
    layout.category = "Filters";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kSpringPage };
    layout.searchAliases = { "bounce", "jiggle", "wobble", "damped", "oscillate", "physics", "secondary motion" };
    layout.buildEffect = &CurveNetSpring::BuildEffect;

    const std::string page = kSpringPage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetGenerator::numberAttribute(kCurveNetSpringParamSpringConstant, page, 100., 0., 1000.,
                                           "The stiffness of the spring: the higher, the faster the curves swing back."),
        CurveNetGenerator::numberAttribute(kCurveNetSpringParamMass, page, 1., 0.01, 10.,
                                           "The mass on the spring: the heavier, the slower and wider it swings. It must "
                                           "be above 0."),
        CurveNetGenerator::numberAttribute(kCurveNetSpringParamDampingConstant, page, 1., 0., 100.,
                                           "How quickly the swinging dies down. 0 swings forever."),
        CurveNetGenerator::choiceAttribute(kCurveNetSpringParamInputEffect, page, { "position", "force" },
                                           (int)CurveNetSpringInputEffect::Position,
                                           "What the input is: the position the spring pulls the mass towards, or a force "
                                           "pushing the mass."),
        CurveNetOperator::switchAttribute(kCurveNetSpringParamInitialFromCurve, page, true,
                                          "Start the mass where the input starts, moving at the input's starting speed, "
                                          "instead of at Initial Position and Initial Speed. With Input Effect Force it "
                                          "starts at rest where that first force holds it."),
        CurveNetGenerator::numberAttribute(kCurveNetSpringParamInitialPosition, page, 0., -10., 10.,
                                           "Where the mass starts, with Initial Conditions From Curve off."),
        CurveNetGenerator::numberAttribute(kCurveNetSpringParamInitialSpeed, page, 0., -10., 10.,
                                           "How fast the mass starts, in value per second, with Initial Conditions From "
                                           "Curve off."),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 1, 1);
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

// (e^z - 1) / z, accurate near 0.
double
phi1(double z)
{
    if (std::abs(z) > 1e-5) {
        return std::expm1(z) / z;
    }

    return 1. + z * (1. / 2. + z * (1. / 6. + z / 24.));
}

// (e^z - 1 - z) / z^2, accurate near 0.
double
phi2(double z)
{
    if (std::abs(z) > 1e-3) {
        return (std::expm1(z) - z) / (z * z);
    }

    return 1. / 2. + z * (1. / 6. + z * (1. / 24. + z * (1. / 120. + z / 720.)));
}

/*
 * One sample step of length h for the state (x, v) of m x'' = -k x - c v + f: E = e^{A h} and, for
 * k = 0, the response (fx, fv) to a unit f held over the step.
 */
struct SpringStep {
    double e00 = 1., e01 = 0., e10 = 0., e11 = 1.;
    double fx = 0., fv = 0.;
};

SpringStep
springStep(double k,
           double m,
           double c,
           double h)
{
    SpringStep step;
    const double mu = -c / (2. * m);
    const double delta = mu * mu - k / m;
    double cosine = 1., sine = h;

    if (delta > 0.) {
        const double r = std::sqrt(delta);
        cosine = std::cosh(r * h);
        sine = std::sinh(r * h) / r;
    } else if (delta < 0.) {
        const double w = std::sqrt(-delta);
        cosine = std::cos(w * h);
        sine = std::sin(w * h) / w;
    }
    const double decay = std::exp(mu * h);
    // e^{A h} = e^{mu h} (C I + S (A - mu I)), with A = [[0, 1], [-k / m, -c / m]].
    step.e00 = decay * (cosine - sine * mu);
    step.e01 = decay * sine;
    step.e10 = decay * sine * (-k / m);
    step.e11 = decay * (cosine + sine * (-c / m - mu));
    if (k == 0.) {
        const double z = -(c / m) * h;
        step.fx = h * h * phi2(z) / m;
        step.fv = h * phi1(z) / m;
    }

    return step;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetSpring::BuildEffect(NodePtr node)
{
    return new CurveNetSpring(node);
}

CurveNetSpring::CurveNetSpring(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetSpring::~CurveNetSpring()
{
}

void
CurveNetSpring::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetSpringParamInputEffect);
    disableAnimation(kCurveNetSpringParamInitialFromCurve);
    disableAnimation(kCurveNetSpringParamInitialPosition);
    disableAnimation(kCurveNetSpringParamInitialSpeed);
    refreshSpringEnabled();
}

void
CurveNetSpring::onKnobsLoaded()
{
    CurveNetNode::onKnobsLoaded();
    refreshSpringEnabled();
}

bool
CurveNetSpring::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec view,
                            double time,
                            bool originatedFromMainThread)
{
    const bool handled = CurveNetNode::knobChanged(k, reason, view, time, originatedFromMainThread);

    if (QThread::currentThread() != qApp->thread()) {
        return handled;
    }
    if (k == getAttributeKnob(kCurveNetSpringParamInitialFromCurve).get()) {
        refreshSpringEnabled();

        return true;
    }

    return handled;
}

void
CurveNetSpring::refreshSpringEnabled()
{
    double value = 0.;

    if (readValue(kCurveNetSpringParamInitialFromCurve, &value, nullptr)) {
        setAttributeEnabled(kCurveNetSpringParamInitialPosition, value == 0.);
        setAttributeEnabled(kCurveNetSpringParamInitialSpeed, value == 0.);
    }
}

CurveNetDemand
CurveNetSpring::inputDemand(const CurveNetDemand& output,
                            int input,
                            const CurveNetDemandContext& context) const
{
    (void)input;

    return CurveNetOperator::fromIntervalStart(output, context);
}

bool
CurveNetSpring::cook(const CurveNetCookContext& context,
                     CurveNetSampleSet* out,
                     std::string* error)
{
    std::string scope;
    double inputEffectIndex = 0., initialFromCurveValue = 1., initialPosition = 0., initialSpeed = 0.;
    if (!readText(kCurveNetOperatorParamScope, &scope, error) || !readValue(kCurveNetSpringParamInputEffect, &inputEffectIndex, error)
        || !readValue(kCurveNetSpringParamInitialFromCurve, &initialFromCurveValue, error)
        || !readValue(kCurveNetSpringParamInitialPosition, &initialPosition, error)
        || !readValue(kCurveNetSpringParamInitialSpeed, &initialSpeed, error)) {
        return false;
    }
    if (!std::isfinite(initialPosition) || !std::isfinite(initialSpeed)) {
        *error = "The initial position and speed must be numbers";

        return false;
    }
    const bool force = std::clamp((int)inputEffectIndex, 0, (int)CurveNetSpringInputEffect::Force) == (int)CurveNetSpringInputEffect::Force;
    const bool initialFromCurve = initialFromCurveValue != 0.;

    // Each value follows from those before it, so an unbounded curve starts where its interval,
    // the project range, does, whatever frames are asked.
    CurveNetSampleSetConstPtr input;
    if (!CurveNetOperator::startAtInterval(context, context.input(0), &input, error)) {
        return false;
    }
    CurveNetOperator::CurveKnobValues springConstant, mass, damping;
    const std::pair<const char*, CurveNetOperator::CurveKnobValues*> reads[] = {
        { kCurveNetSpringParamSpringConstant, &springConstant },
        { kCurveNetSpringParamMass, &mass },
        { kCurveNetSpringParamDampingConstant, &damping },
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
        const std::vector<double>& u = in.samples();
        std::vector<double>& y = outCurve->samples;
        const std::size_t n = u.size();
        if (n == 0) {
            return true;
        }
        const CurveNetKnobValues& ks = springConstant.of(in.name());
        const CurveNetKnobValues& ms = mass.of(in.name());
        const CurveNetKnobValues& cs = damping.of(in.name());
        const double h = CurveNetOperator::unitsPerSample(CurveNetUnits::Seconds, in);

        double x = initialPosition, v = initialSpeed;
        if (initialFromCurve) {
            if (force) {
                x = (ks[0] != 0.) ? u[0] / ks[0] : 0.;
                v = 0.;
            } else {
                x = u[0];
                v = (n > 1) ? (u[1] - u[0]) / h : 0.;
            }
        }
        y[0] = x;

        SpringStep step;
        double lastK = 0., lastM = 0., lastC = 0.;
        bool stepValid = false;
        for (std::size_t i = 1; i < n; ++i) {
            if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
                return false;
            }
            const double k = ks[i], m = ms[i], c = cs[i];
            if (!(m > 0.)) {
                *curveError = "The mass of the curve " + in.name() + " must be above 0";

                return false;
            }
            if (!stepValid || (k != lastK) || (m != lastM) || (c != lastC)) {
                step = springStep(k, m, c, h);
                lastK = k;
                lastM = m;
                lastC = c;
                stepValid = true;
            }
            double restX = 0.;
            if (k != 0.) {
                restX = force ? u[i] / k : u[i];
            }
            const double dx = x - restX;
            double nextX = restX + step.e00 * dx + step.e01 * v;
            double nextV = step.e10 * dx + step.e11 * v;
            if ((k == 0.) && force) {
                nextX += step.fx * u[i];
                nextV += step.fv * u[i];
            }
            x = nextX;
            v = nextV;
            y[i] = x;
        }
        for (const double value : y) {
            if (!std::isfinite(value)) {
                *curveError = "The spring on the curve " + in.name() + " moves too far for a number";

                return false;
            }
        }

        return true;
    };

    return CurveNetOperator::cookScopedCurves(context, input, scope, fn, out, error);
}

void
registerCurveNetSpringPlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(springLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
