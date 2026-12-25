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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetResampling_h
#define Engine_Nodes_Network_CurveNet_CurveNetResampling_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "Engine/Nodes/Network/NetworkNode.h"

// Named apart from the Curve page's interpolation knob, which says how consumers read between
// samples, not how new samples are made.
#define kCurveNetResamplingParamMethod "resampleMethod"

NATRON_NAMESPACE_ENTER

/**
 * @brief The choices of resampleMethod, in order: how the new samples of a curve that is
 * stretched or resampled are made from the old ones.
 *  - NoInterpolation: the nearest old sample.
 *  - Linear: the straight line between the two old samples around the new one. When there are
 *    fewer new samples than old (old samples more than one step apart in the new spacing), the
 *    mean of that line over the stretch of old samples the new one stands for.
 *  - Cubic: Catmull-Rom through the four old samples around the new one, with the curve read's own
 *    end rule (the missing neighbour is the point reflection of the inner one).
 *  - PulsePreserve: Linear, except that a pulse (a value other than 0 whose neighbours, where it
 *    has them, are 0) keeps its height and a width of one sample: it is placed on the new sample
 *    nearest it, and the larger in magnitude wins where two land on the same one.
 *  - ConstantArea: each old sample covers one step, from half a step before it to half a step
 *    after; the new samples tile the same extent in equal steps, and each is the sum of the old
 *    ones it covers, weighted by how much it covers, so the samples keep their sum.
 **/
enum class CurveNetResampleMethod {
    NoInterpolation,
    Linear,
    Cubic,
    PulsePreserve,
    ConstantArea,
};

/**
 * @brief What the nodes that make a curve's samples anew over another interval (Stretch,
 * Resample) share.
 **/
namespace CurveNetResampling {
/// The resampleMethod attribute, Linear by default.
NetworkAttribute methodAttribute(const std::string& page);

/// A choice index read from a resampleMethod knob, clamped to the choices.
CurveNetResampleMethod methodFromChoice(double index);

/**
 * @brief Makes *y, count samples over the whole interval of x. Every method but ConstantArea
 * puts the first new sample on the first old one and the last on the last; a single new sample
 * sits on the first old one. count equal to x's size copies x bit for bit, and an empty x gives
 * an empty *y.
 *
 * A cycleLength above 0 treats x as values that wrap every cycleLength, such as angles: x is
 * unwrapped first, each step taking the shortest way round, then each new sample is wrapped back
 * by the whole cycles that unwrapping added to the old sample nearest it (with ConstantArea, times
 * the old steps the new sample covers).
 *
 * Polls cancelled at least every kCurveNetCookCancelInterval samples read or made, and returns
 * false, with *y unspecified, when it says so.
 **/
bool resample(const std::vector<double>& x,
              std::size_t count,
              CurveNetResampleMethod method,
              double cycleLength,
              const std::function<bool()>& cancelled,
              std::vector<double>* y);
} // namespace CurveNetResampling

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetResampling_h
