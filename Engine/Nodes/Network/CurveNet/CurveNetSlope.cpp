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

#include "CurveNetSlope.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

const char* const kSlopePage = "Controls";

NetworkNodeLayout
slopeLayout()
{
    NetworkNodeLayout layout;

    layout.pluginId = PLUGINID_CURVE_SLOPE;
    layout.label = "Slope";
    layout.description = "Turns curves into their rate of change: a position into a speed, an acceleration, or the "
                         "acceleration of the speed.";
    layout.grouping = "Curves";
    layout.icon = NATRON_IMAGES_PATH "NativeNodes/CurveNetSlope.png";
    layout.category = "Filters";
    layout.targets = { kCurveNetTarget };
    layout.pages = { kSlopePage };
    layout.searchAliases = { "derivative", "differentiate", "velocity", "speed", "acceleration", "rate" };
    layout.buildEffect = &CurveNetSlope::BuildEffect;

    const std::string page = kSlopePage;
    layout.attributes = {
        CurveNetOperator::scopeAttribute(page),
        CurveNetGenerator::choiceAttribute(kCurveNetSlopeParamType, page, { "slope", "acceleration", "accelerationOfSlope" },
                                           (int)CurveNetSlopeType::Slope,
                                           "What is computed: the slope (speed) of the curves, their acceleration, or the "
                                           "acceleration of their slope, which is the rate of change three times over."),
        CurveNetGenerator::choiceAttribute(kCurveNetSlopeParamMethod, page, { "previousAndCurrent", "currentAndNext", "previousAndNext" },
                                           (int)CurveNetSlopeMethod::PreviousAndNext,
                                           "The samples each difference is taken between. Previous And Current looks only "
                                           "back in time; Previous And Next is centred and gives the smoothest result."),
        CurveNetOperator::unitsAttribute(page),
    };
    CurveNetOperator::addInputAttributes(&layout, page, 1, 1);
    layout.outputs = { CurveNetGenerator::outputPort("out") };
    CurveNetNode::addCurvePage(&layout, CurveNetNode::CurvePageKind::Operator);

    return layout;
}

// One pass of differences of x into d, which may not be x.
bool
differentiate(const CurveNetCookContext& context,
              CurveNetSlopeMethod method,
              double samplesPerUnit,
              const std::vector<double>& x,
              std::vector<double>* d)
{
    const std::size_t n = x.size();

    d->assign(n, 0.);
    if (n < 2) {
        return true;
    }
    const double s = samplesPerUnit;
    for (std::size_t i = 0; i < n; ++i) {
        if ((i % kCurveNetCookCancelInterval == 0) && context.isCancelled()) {
            return false;
        }
        switch (method) {
        case CurveNetSlopeMethod::PreviousAndCurrent:
            (*d)[i] = (i == 0) ? (x[1] - x[0]) * s : (x[i] - x[i - 1]) * s;
            break;
        case CurveNetSlopeMethod::CurrentAndNext:
            (*d)[i] = (i == n - 1) ? (x[n - 1] - x[n - 2]) * s : (x[i + 1] - x[i]) * s;
            break;
        case CurveNetSlopeMethod::PreviousAndNext:
            if (n == 2) {
                (*d)[i] = (x[1] - x[0]) * s;
            } else if (i == 0) {
                (*d)[i] = (-3. * x[0] + 4. * x[1] - x[2]) * 0.5 * s;
            } else if (i == n - 1) {
                (*d)[i] = (3. * x[n - 1] - 4. * x[n - 2] + x[n - 3]) * 0.5 * s;
            } else {
                (*d)[i] = (x[i + 1] - x[i - 1]) * 0.5 * s;
            }
            break;
        }
    }

    return true;
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

EffectInstance*
CurveNetSlope::BuildEffect(NodePtr node)
{
    return new CurveNetSlope(node);
}

CurveNetSlope::CurveNetSlope(NodePtr node)
    : CurveNetNode(node)
{
}

CurveNetSlope::~CurveNetSlope()
{
}

void
CurveNetSlope::initializeKnobs()
{
    CurveNetNode::initializeKnobs();
    disableAnimation(kCurveNetSlopeParamType);
    disableAnimation(kCurveNetSlopeParamMethod);
    disableAnimation(kCurveNetOperatorParamUnits);
}

CurveNetDemand
CurveNetSlope::inputDemand(const CurveNetDemand& output,
                           int input,
                           const CurveNetDemandContext& context) const
{
    (void)input;
    double typeIndex = 0.;
    if (!readValue(kCurveNetSlopeParamType, &typeIndex, nullptr)) {
        typeIndex = (double)CurveNetSlopeType::AccelerationOfSlope;
    }
    // Each pass reads a sample on either side; one more covers where the ends of what is asked lie
    // between samples.
    const double frames = context.framesOfSamples(2. + (double)std::clamp((int)typeIndex, 0, (int)CurveNetSlopeType::AccelerationOfSlope));

    return output.widened(frames, frames);
}

bool
CurveNetSlope::cook(const CurveNetCookContext& context,
                    CurveNetSampleSet* out,
                    std::string* error)
{
    std::string scope;
    double typeIndex = 0., methodIndex = 0., unitsIndex = 0.;
    if (!readText(kCurveNetOperatorParamScope, &scope, error) || !readValue(kCurveNetSlopeParamType, &typeIndex, error)
        || !readValue(kCurveNetSlopeParamMethod, &methodIndex, error) || !readValue(kCurveNetOperatorParamUnits, &unitsIndex, error)) {
        return false;
    }
    const int passes = 1 + std::clamp((int)typeIndex, 0, (int)CurveNetSlopeType::AccelerationOfSlope);
    const CurveNetSlopeMethod method = (CurveNetSlopeMethod)std::clamp((int)methodIndex, 0, (int)CurveNetSlopeMethod::PreviousAndNext);
    const CurveNetUnits units = CurveNetOperator::unitsFromChoice(unitsIndex);

    const CurveNetOperator::CurveFunction fn = [&](const CurveNetSampleSet::SampledCurve& in, CurveNetDescription* outCurve, std::string* curveError) {
        const double samplesPerUnit = CurveNetOperator::toSamples(1., units, in);
        std::vector<double> next;
        for (int pass = 0; pass < passes; ++pass) {
            if (!differentiate(context, method, samplesPerUnit, outCurve->samples, &next)) {
                return false;
            }
            outCurve->samples.swap(next);
        }
        for (const double value : outCurve->samples) {
            if (!std::isfinite(value)) {
                *curveError = "The slope of the curve " + in.name() + " is too large for a number";

                return false;
            }
        }

        return true;
    };

    return CurveNetOperator::cookScopedCurves(context, context.input(0), scope, fn, out, error);
}

void
registerCurveNetSlopePlugin()
{
    static std::once_flag once;

    std::call_once(once, []() {
        if (const NetworkNodeLayout* layout = NetworkNode::addLayout(slopeLayout())) {
            (void)NetworkNode::registerPlugin(*layout);
        }
    });
}

NATRON_NAMESPACE_EXIT
