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

#include "CurveNetAlign.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include <QString>

#include "Engine/Nodes/Network/CurveNet/CurveNetGenerator.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

// Above it a double no longer holds every sample index.
const double kMaxAlignedSampleIndex = 9007199254740992.;

double
frameOnGrid(double startFrame,
            double sampleRate,
            double fps,
            std::size_t index)
{
    if (sampleRate == fps) {
        return startFrame + (double)index;
    }

    return startFrame + (double)index * fps / sampleRate;
}

std::string
number(double value)
{
    return QString::number(value).toStdString();
}

bool
isStretch(CurveNetAlign align)
{
    return (align == CurveNetAlign::StretchToMinMax) || (align == CurveNetAlign::StretchToFirstInterval) || (align == CurveNetAlign::StretchToSmallestInterval);
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

double
CurveNetAlignedCurve::sourceFrame(std::size_t index) const
{
    const double frame = frameOnGrid(_targetStart, _sampleRate, _fps, index);

    if (_sameFrames) {
        return frame;
    }

    return _sourceAnchor + (frame - _targetAnchor) * _scale;
}

double
CurveNetAlignedCurve::sample(std::size_t index) const
{
    return _curve->sample(sourceFrame(index));
}

double
CurveNetAlignment::frame(std::size_t index) const
{
    return frameOnGrid(startFrame, sampleRate, fps, index);
}

CurveNetDescription
CurveNetAlignment::describeCurve(std::size_t curve) const
{
    const CurveNetSampleSet::SampledCurve& input = curves[curve].curve();
    CurveNetDescription description;

    description.name = input.name();
    description.interpolation = input.interpolation();
    description.extendLeft = input.extendLeft();
    description.extendRight = input.extendRight();
    description.defaultValue = input.defaultValue();
    description.unbounded = unbounded;
    description.startFrame = startFrame;
    description.sampleRate = sampleRate;
    description.sampleStride = sampleStride;
    description.fps = fps;

    return description;
}

NetworkAttribute
alignAttribute(const std::string& page)
{
    return CurveNetGenerator::choiceAttribute(kCurveNetAlignParamAlign, page,
                                              { "extendToMinMax", "stretchToMinMax", "shiftToMinimum", "shiftToMaximum",
                                                "shiftToFirstInterval", "trimToFirstInterval", "stretchToFirstInterval",
                                                "trimToSmallestInterval", "stretchToSmallestInterval" },
                                              (int)CurveNetAlign::ExtendToMinMax,
                                              "The frames the inputs are combined over. Extend To Min Max runs from the earliest "
                                              "start to the latest end and reads each input where it is. Stretch To Min Max stretches "
                                              "each input over that range. Shift To Minimum and Shift To Maximum move every input to "
                                              "start at the earliest start or end at the latest end, as long as the longest input. "
                                              "The First Interval choices use the first input's range, moving each input to start "
                                              "there (Shift), reading it where it is (Trim) or stretching it (Stretch). The Smallest "
                                              "Interval choices use the latest start to the earliest end. An input read beyond its "
                                              "ends follows its extend modes.");
}

CurveNetAlign
alignFromChoice(double index)
{
    return (CurveNetAlign)std::clamp((int)index, 0, (int)CurveNetAlign::StretchToSmallestInterval);
}

bool
alignInputs(const std::vector<const CurveNetSampleSet::SampledCurve*>& inputs,
            CurveNetAlign align,
            CurveNetRateMatch rateMatch,
            CurveNetAlignment* aligned,
            std::string* error,
            const CurveNetCookSettings* settings)
{
    if (inputs.empty()) {
        *error = "There are no input curves to align";

        return false;
    }
    if (std::find(inputs.begin(), inputs.end(), nullptr) != inputs.end()) {
        *error = "An input curve is missing";

        return false;
    }
    const CurveNetSampleSet::SampledCurve& first = *inputs.front();

    double rate = first.sampleRate();
    for (const CurveNetSampleSet::SampledCurve* input : inputs) {
        switch (rateMatch) {
        case CurveNetRateMatch::FirstInput:
            break;
        case CurveNetRateMatch::Maximum:
            rate = std::max(rate, input->sampleRate());
            break;
        case CurveNetRateMatch::Minimum:
            rate = std::min(rate, input->sampleRate());
            break;
        case CurveNetRateMatch::Error:
            if (input->sampleRate() != first.sampleRate()) {
                *error = "The curve \"" + first.name() + "\" has " + number(first.sampleRate()) + " samples per second and \"" + input->name() + "\" has " + number(input->sampleRate()) + ", and Rate Match is Error";

                return false;
            }
            break;
        }
    }

    bool anyUnbounded = false, allUnbounded = true;
    for (const CurveNetSampleSet::SampledCurve* input : inputs) {
        const bool unbounded = settings && input->isUnbounded();
        anyUnbounded = anyUnbounded || unbounded;
        allUnbounded = allUnbounded && unbounded;
    }
    bool unboundedResult = false;
    switch (align) {
    case CurveNetAlign::ExtendToMinMax:
        unboundedResult = anyUnbounded;
        break;
    case CurveNetAlign::TrimToFirstInterval:
        unboundedResult = settings && first.isUnbounded();
        break;
    case CurveNetAlign::TrimToSmallestInterval:
        unboundedResult = allUnbounded;
        break;
    default:
        break;
    }
    // The frames an unbounded input holds are those asked of this cook, not ends of its own, so
    // only an unbounded result may follow them.
    const auto startOf = [&](const CurveNetSampleSet::SampledCurve& input) {
        return (settings && !unboundedResult) ? CurveNetOperator::intervalStart(input, *settings) : input.startFrame();
    };
    const auto endOf = [&](const CurveNetSampleSet::SampledCurve& input) {
        return (settings && !unboundedResult) ? CurveNetOperator::intervalEnd(input, *settings) : input.endFrame();
    };

    double earliestStart = startOf(first), latestStart = startOf(first);
    double earliestEnd = endOf(first), latestEnd = endOf(first);
    double longest = 0.;
    for (const CurveNetSampleSet::SampledCurve* input : inputs) {
        earliestStart = std::min(earliestStart, startOf(*input));
        latestStart = std::max(latestStart, startOf(*input));
        earliestEnd = std::min(earliestEnd, endOf(*input));
        latestEnd = std::max(latestEnd, endOf(*input));
        longest = std::max(longest, endOf(*input) - startOf(*input));
    }

    double start = startOf(first);
    double end = endOf(first);
    switch (align) {
    case CurveNetAlign::ExtendToMinMax:
    case CurveNetAlign::StretchToMinMax:
        start = earliestStart;
        end = latestEnd;
        break;
    case CurveNetAlign::ShiftToMinimum:
        start = earliestStart;
        end = earliestStart + longest;
        break;
    case CurveNetAlign::ShiftToMaximum:
        start = latestEnd - longest;
        end = latestEnd;
        break;
    case CurveNetAlign::ShiftToFirstInterval:
    case CurveNetAlign::TrimToFirstInterval:
    case CurveNetAlign::StretchToFirstInterval:
        break;
    case CurveNetAlign::TrimToSmallestInterval:
    case CurveNetAlign::StretchToSmallestInterval:
        if (earliestEnd < latestStart) {
            *error = "The input curves do not overlap: the latest starts at frame " + number(latestStart) + ", after the earliest ends at frame " + number(earliestEnd);

            return false;
        }
        start = latestStart;
        end = earliestEnd;
        break;
    }

    CurveNetAlignment ret;
    ret.startFrame = start;
    ret.endFrame = end;
    ret.sampleRate = rate;
    for (const CurveNetSampleSet::SampledCurve* input : inputs) {
        if (input->sampleRate() == rate) {
            ret.sampleStride = input->sampleStride();
            break;
        }
    }
    ret.fps = first.fps();
    ret.unbounded = unboundedResult;

    // An empty curve does the conversion, so that the count agrees to the last bit with where a
    // curve on this frame places endFrame.
    CurveNetDescription probeCurve;
    probeCurve.name = "range";
    probeCurve.startFrame = start;
    probeCurve.sampleRate = rate;
    probeCurve.fps = ret.fps;
    CurveNetSampleSet probe;
    if (!probe.addCurve(std::move(probeCurve), error)) {
        return false;
    }
    const double lastIndex = std::ceil(probe.curve(0).indexAtFrame(end));
    if (!(lastIndex < kMaxAlignedSampleIndex)) {
        *error = "The aligned range holds too many samples";

        return false;
    }
    ret.sampleCount = (std::size_t)std::max(0., lastIndex) + 1;

    const double length = end - start;
    for (const CurveNetSampleSet::SampledCurve* input : inputs) {
        CurveNetAlignedCurve curve;
        curve._curve = input;
        curve._targetStart = start;
        curve._sampleRate = rate;
        curve._fps = ret.fps;
        switch (align) {
        case CurveNetAlign::ExtendToMinMax:
        case CurveNetAlign::TrimToFirstInterval:
        case CurveNetAlign::TrimToSmallestInterval:
            curve._sameFrames = true;
            break;
        case CurveNetAlign::ShiftToMaximum:
            curve._sameFrames = false;
            curve._sourceAnchor = endOf(*input);
            curve._targetAnchor = end;
            break;
        case CurveNetAlign::ShiftToMinimum:
        case CurveNetAlign::ShiftToFirstInterval:
        case CurveNetAlign::StretchToMinMax:
        case CurveNetAlign::StretchToFirstInterval:
        case CurveNetAlign::StretchToSmallestInterval:
            curve._sameFrames = false;
            curve._sourceAnchor = startOf(*input);
            curve._targetAnchor = start;
            break;
        }
        if (isStretch(align)) {
            curve._scale = (length > 0.) ? (endOf(*input) - startOf(*input)) / length : 0.;
        }
        ret.curves.push_back(curve);
    }
    *aligned = std::move(ret);

    return true;
} // alignInputs

NATRON_NAMESPACE_EXIT
