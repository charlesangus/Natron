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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetAlign_h
#define Engine_Nodes_Network_CurveNet_CurveNetAlign_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <string>
#include <vector>

#include "Engine/Nodes/Network/CurveNet/CurveNetOperator.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Nodes/Network/NetworkNode.h"

NATRON_NAMESPACE_ENTER

#define kCurveNetAlignParamAlign "align"

/**
 * @brief The choices of align, in order: the common frame range several input curves are read
 * over. Each curve's interval runs from its first sample's frame to its last's.
 *  - ExtendToMinMax: the earliest start to the latest end; each curve is read where it is, through
 *    its extend modes outside its interval.
 *  - StretchToMinMax: the same range; each curve's interval is stretched onto it.
 *  - ShiftToMinimum: from the earliest start, as long as the longest curve; each curve is moved
 *    to start there.
 *  - ShiftToMaximum: to the latest end, as long as the longest curve; each curve is moved to end
 *    there.
 *  - ShiftToFirstInterval: the first curve's interval; each curve is moved to start there.
 *  - TrimToFirstInterval: the first curve's interval; each curve is read where it is.
 *  - StretchToFirstInterval: the first curve's interval; each curve's is stretched onto it.
 *  - TrimToSmallestInterval: the latest start to the earliest end, which may come from different
 *    curves; each curve is read where it is.
 *  - StretchToSmallestInterval: the same range; each curve's interval is stretched onto it.
 * A curve read where it is outside its interval returns its extend modes' values.
 **/
enum class CurveNetAlign {
    ExtendToMinMax,
    StretchToMinMax,
    ShiftToMinimum,
    ShiftToMaximum,
    ShiftToFirstInterval,
    TrimToFirstInterval,
    StretchToFirstInterval,
    TrimToSmallestInterval,
    StretchToSmallestInterval,
};

struct CurveNetAlignment;

/**
 * @brief One input curve read on the common frame of a CurveNetAlignment: sample i of the
 * aligned curve is the input curve read at sourceFrame(i), with its own interpolation and extend
 * modes. It points into the input set, which must outlive it. Any number of threads may read it.
 **/
class CurveNetAlignedCurve {
public:
    const CurveNetSampleSet::SampledCurve& curve() const { return *_curve; }

    /// The frame of the input curve that sample index of the common frame reads.
    double sourceFrame(std::size_t index) const;

    double sample(std::size_t index) const;

private:
    friend bool alignInputs(const std::vector<const CurveNetSampleSet::SampledCurve*>&,
                            CurveNetAlign,
                            CurveNetRateMatch,
                            CurveNetAlignment*,
                            std::string*,
                            const CurveNetCookSettings*);

    const CurveNetSampleSet::SampledCurve* _curve = nullptr;

    // Sample i is read at _sourceAnchor + (frame(i) - _targetAnchor) * _scale, or at frame(i)
    // itself when _sameFrames.
    double _targetStart = 0.;
    double _sampleRate = 24.;
    double _fps = 24.;
    double _sourceAnchor = 0.;
    double _targetAnchor = 0.;
    double _scale = 1.;
    bool _sameFrames = true;
};

/**
 * @brief The common frame several input curves are read on, and a reader per curve in input
 * order. Sample i of the frame sits at startFrame + i * fps / sampleRate, as in
 * CurveNetCookContext::sampleFrame(), and there are sampleCount samples, the last at or less than
 * one sample past endFrame.
 **/
struct CurveNetAlignment {
    double startFrame = 1.;
    double endFrame = 1.;
    double sampleRate = 24.;
    /// As CurveNetDescription::sampleStride, from the input whose rate the frame takes.
    double sampleStride = 1.;
    double fps = 24.;
    std::size_t sampleCount = 1;
    /// The curves made are unbounded, as CurveNetDescription::unbounded.
    bool unbounded = false;
    std::vector<CurveNetAlignedCurve> curves;

    double frame(std::size_t index) const;

    /// A curve over the common frame with the settings of curves[curve]'s input: only samples is
    /// left to fill, with sampleCount values.
    CurveNetDescription describeCurve(std::size_t curve) const;
};

/// The align choice of an operator with several inputs, Extend To Min Max by default.
NetworkAttribute alignAttribute(const std::string& page);

/// A choice index read from an align knob, clamped to the choices.
CurveNetAlign alignFromChoice(double index);

/**
 * @brief Finds the common frame of inputs per align, at the sample rate rateMatch
 * picks: the first curve's, the highest, the lowest, or, for Error, the one they all share. The
 * fps is the first curve's. False, with *error set, when there is no input, when an input is
 * null, when Error finds two rates that differ (naming both curves and rates), when a Smallest
 * Interval choice finds curves that do not overlap, or when the range holds too many samples.
 * Pure; any thread.
 *
 * An unbounded input counts with its interval, from settings, except where every frame of the
 * common frame reads the inputs at that same frame and the common frame follows that input's
 * ends: Extend To Min Max with any unbounded input, Trim To First Interval with an unbounded first
 * input, and Trim To Smallest Interval with only unbounded inputs. Those keep the inputs' frames
 * and make unbounded curves. Without settings, every input counts as bounded.
 **/
bool alignInputs(const std::vector<const CurveNetSampleSet::SampledCurve*>& inputs,
                 CurveNetAlign align,
                 CurveNetRateMatch rateMatch,
                 CurveNetAlignment* aligned,
                 std::string* error,
                 const CurveNetCookSettings* settings = nullptr);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetAlign_h
