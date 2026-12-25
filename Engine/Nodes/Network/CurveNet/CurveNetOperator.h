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

#include <cstddef>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "Engine/Nodes/Network/CurveNet/CurveNetCookContext.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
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

// The choices of the unitValues knob of time operators, in order: how their Start and End are
// measured.
enum class CurveNetUnitValues {
    Absolute,
    RelativeToStartEnd,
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

/// An on/off attribute.
NetworkAttribute switchAttribute(const std::string& name,
                                 const std::string& page,
                                 bool defaultValue,
                                 const std::string& hint);

/// A whole number at least minimum.
NetworkAttribute integerAttribute(const std::string& name,
                                  const std::string& page,
                                  int defaultValue,
                                  int minimum,
                                  int displayMaximum,
                                  const std::string& hint);

/// A pair of numbers, the first for a curve going up and the second for one going down.
NetworkAttribute upDownAttribute(const std::string& name,
                                 const std::string& page,
                                 double defaultValue,
                                 double displayMinimum,
                                 double displayMaximum,
                                 const std::string& hint);

/**
 * @brief Adds count curve inputs, named in, in1 ... in<count - 1>, to layout, and makes the
 * first shown of them its default ports; the others are revealed through the node graph's Show
 * Port menu. The first input is always shown.
 **/
void addInputAttributes(NetworkNodeLayout* layout,
                        const std::string& page,
                        int count,
                        int shown);

/// The name of curve input index of addInputAttributes(): in for 0, in<index> for the others.
std::string inputName(int index);

/**
 * @brief The sets of the count inputs addInputAttributes() added, by port name: element k is the
 * set connected to inputName(k), null when that port is hidden or nothing is connected to it.
 * ports are the node's shown ports in input order (NetworkNode::getPorts()), which is how context
 * numbers its inputs: an input revealed through Show Port takes the next input number, whatever
 * its name.
 **/
std::vector<CurveNetSampleSetConstPtr> inputsByPort(const CurveNetCookContext& context,
                                                    const std::vector<std::string>& ports,
                                                    int count);

/// A number attribute of several dimensions, one default and one name per dimension.
NetworkAttribute tupleAttribute(const std::string& name,
                                const std::string& page,
                                const std::vector<double>& defaults,
                                const std::vector<std::string>& dimensionNames,
                                double displayMinimum,
                                double displayMaximum,
                                const std::string& hint);

/// A time of value units in sample steps of a curve at sampleRate samples per second, with fps
/// project frames per second.
double toSamples(double value,
                 CurveNetUnits units,
                 double sampleRate,
                 double fps);
double toSamples(double value,
                 CurveNetUnits units,
                 const CurveNetSampleSet::SampledCurve& curve);

/// The same time in frames. Of a curve, a count of samples is of its native rate
/// (SampledCurve::nativeSampleRate()), so that a time keeps its length on a strided curve;
/// toSamples() of a curve counts the samples it holds.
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
CurveNetUnitValues unitValuesFromChoice(double index);

/// The length of one sample step of curve in units: 1 / toSamples(1, units, curve).
double unitsPerSample(CurveNetUnits units,
                      const CurveNetSampleSet::SampledCurve& curve);

/**
 * @brief The context of a cook over the samples of one curve: its sample frames are the curve's,
 * at least one sample long, with context's inputs and cancel flag.
 **/
CurveNetCookContext curveContext(const CurveNetCookContext& context,
                                 const CurveNetSampleSet::SampledCurve& curve);

/**
 * @brief The values of one knob dimension over the samples of each curve of a set, read at
 * each curve's own sample frames. Curves of the same start, rates and sample count share a read.
 **/
struct CurveKnobValues {
    std::vector<CurveNetKnobValues> reads;
    std::unordered_map<std::string, std::size_t> readOfCurve;

    /// The values over the samples of the curve of that name; a single 0 for a curve not read.
    const CurveNetKnobValues& of(const std::string& curve) const;
};

/// Reads one knob dimension over the samples of a context, as CurveNetNode::sampleKnob() does.
typedef std::function<bool(const CurveNetCookContext& curveContext,
                           CurveNetKnobValues* values,
                           std::string* error)>
    KnobRead;

/**
 * @brief Calls read once per distinct timing among the curves of input whose name scope matches,
 * with curveContext() of the first such curve, and keeps what it reads in *values for each of
 * those curves. False when cancelled, or with *error set.
 **/
bool sampleOverCurves(const CurveNetCookContext& context,
                      const CurveNetSampleSetConstPtr& input,
                      const std::string& scope,
                      const KnobRead& read,
                      CurveKnobValues* values,
                      std::string* error);

/// A copy of everything a curve was built from, its samples included.
CurveNetDescription describe(const CurveNetSampleSet::SampledCurve& curve);

/**
 * @brief describe() for a cook: the samples are copied a block at a time, and false is returned,
 * leaving *description partly filled, when context is cancelled.
 **/
bool describe(const CurveNetCookContext& context,
              const CurveNetSampleSet::SampledCurve& curve,
              CurveNetDescription* description);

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

/**
 * @brief Where a rule that needs the interval of curve takes it to start and end: its own first
 * and last sample frames, or, for an unbounded curve (CurveNetDescription::unbounded), the
 * project range of settings, ending on the first sample at or after the project's last frame
 * of samples at the curve's rate from the project's first frame.
 **/
double intervalStart(const CurveNetSampleSet::SampledCurve& curve,
                     const CurveNetCookSettings& settings);
double intervalEnd(const CurveNetSampleSet::SampledCurve& curve,
                   const CurveNetCookSettings& settings);

/**
 * @brief A bounded copy of curve from its first sample at or after frame start to its first at or
 * after frame end, on its own samples, read past its ends per its extend modes. False when
 * context is cancelled, or with *error set.
 **/
bool window(const CurveNetCookContext& context,
            const CurveNetSampleSet::SampledCurve& curve,
            double start,
            double end,
            CurveNetDescription* out,
            std::string* error);

/**
 * @brief input with each unbounded curve cut down to a bounded one over its interval
 * (intervalStart() to intervalEnd()), for a node that reads a curve as a whole: input itself when
 * none is unbounded. False when context is cancelled, or with *error set.
 **/
bool boundedInput(const CurveNetCookContext& context,
                  const CurveNetSampleSetConstPtr& input,
                  CurveNetSampleSetConstPtr* out,
                  std::string* error);

/**
 * @brief input with each unbounded curve starting at intervalStart(), for a node whose every
 * sample depends on the ones before it: the curve stays unbounded on the right, and the frames
 * before the project's first are its extend modes'. input itself when none is unbounded. False
 * when context is cancelled, or with *error set.
 **/
bool startAtInterval(const CurveNetCookContext& context,
                     const CurveNetSampleSetConstPtr& input,
                     CurveNetSampleSetConstPtr* out,
                     std::string* error);

/**
 * @brief The k of the addInputAttributes() input that node input number input is, -1 for none.
 * ports are as for inputsByPort().
 **/
int portOfInput(const std::vector<std::string>& ports,
                int input);

/// What a history operator reads of its input for output: from the project's first frame on.
CurveNetDemand fromIntervalStart(const CurveNetDemand& output,
                                 const CurveNetDemandContext& context);

/// What an operator that cuts unbounded inputs to their interval reads for output.
CurveNetDemand withInterval(const CurveNetDemand& output,
                            const CurveNetDemandContext& context);
} // namespace CurveNetOperator

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetOperator_h
