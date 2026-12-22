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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetOperator_h
#define Engine_Nodes_Network_CurveNet_CurveNetOperator_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>

#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Nodes/Network/NetworkNode.h"

NATRON_NAMESPACE_ENTER

#define kCurveNetOperatorParamScope "scope"
#define kCurveNetOperatorParamUnits "units"
#define kCurveNetOperatorParamRateMatch "rateMatch"

// The first input of an operator; the others are kCurveNetOperatorParamInput followed by 1, 2...
#define kCurveNetOperatorParamInput "in"

// The choices of units, in order: what a time-valued knob of an operator is measured in.
enum class CurveNetUnits {
    Seconds,
    Frames,
    Samples,
};

// The choices of rateMatch, in order: the sample rate several inputs are read at.
enum class CurveNetRateMatch {
    FirstInput,
    Maximum,
    Minimum,
    Error,
};

/**
 * @brief What the nodes that change the curves of their inputs (Math, Filter, Lag...) share.
 * An operator keeps each input curve's own range and sample rate.
 **/
namespace CurveNetOperator {
/// The curve-name pattern (matchCurveNames()) of the input curves an operator changes; the
/// others pass through. Defaults to every curve.
NetworkAttribute scopeAttribute(const std::string& page);

/// The units of an operator's time-valued knobs, Seconds by default. Changing it converts nothing.
NetworkAttribute unitsAttribute(const std::string& page);

/// How several inputs of different sample rates are read, First Input by default.
NetworkAttribute rateMatchAttribute(const std::string& page);

/**
 * @brief Adds count curve inputs, named in, in1 ... in<count - 1>, to layout, and makes the
 * first shown of them its default ports; the others are revealed through the node graph's Show
 * Port menu. The first input is always shown.
 **/
void addInputAttributes(NetworkNodeLayout* layout,
                        const std::string& page,
                        int count,
                        int shown);

/// A time of value units in sample steps of a curve at sampleRate samples per second, with fps
/// project frames per second.
double toSamples(double value,
                 CurveNetUnits units,
                 double sampleRate,
                 double fps);
double toSamples(double value,
                 CurveNetUnits units,
                 const CurveNetSampleSet::SampledCurve& curve);

/// The same time in frames.
double toFrames(double value,
                CurveNetUnits units,
                double sampleRate,
                double fps);
double toFrames(double value,
                CurveNetUnits units,
                const CurveNetSampleSet::SampledCurve& curve);

/// A choice index read from a units or rateMatch knob, clamped to the choices.
CurveNetUnits unitsFromChoice(double index);
CurveNetRateMatch rateMatchFromChoice(double index);

/// A copy of everything a curve was built from, its samples included.
CurveNetDescription describe(const CurveNetSampleSet::SampledCurve& curve);

/**
 * @brief Sets on description the settings of the operator's Curve page that are not From
 * Input (CurveNetCookSettings' fromInput flags), and leaves the others as they are.
 **/
void applyCurvePage(const CurveNetCookSettings& settings,
                    CurveNetDescription* description);

/**
 * @brief Changes one curve. out starts as describe(in) with applyCurvePage() applied, and may
 * be changed in every field but the name, samples included, whose count may change too. Returns
 * false when it stopped because the cook was cancelled, or with *error set. It is called from
 * the calling thread and from global pool threads, for different curves, and must poll
 * context.isCancelled() at least every kCurveNetCookCancelInterval samples.
 **/
typedef std::function<bool(const CurveNetSampleSet::SampledCurve& in,
                           CurveNetDescription* out,
                           std::string* error)>
    CurveFunction;

/**
 * @brief Cooks the curves of input into *out (an empty set), in input order: fn makes each
 * curve whose name scope matches (matchCurveNames()), and every other curve is copied as it is,
 * bit for bit, settings included. The curves are cooked in parallel as cookCurves() does
 * (forEachCurve()), and the result does not depend on the thread count. A null or empty input
 * gives an empty set. False when cancelled, or with *error set; memory running out throws
 * std::bad_alloc.
 **/
bool cookScopedCurves(const CurveNetCookContext& context,
                      const CurveNetSampleSetConstPtr& input,
                      const std::string& scope,
                      const CurveFunction& fn,
                      CurveNetSampleSet* out,
                      std::string* error);
} // namespace CurveNetOperator

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetOperator_h
