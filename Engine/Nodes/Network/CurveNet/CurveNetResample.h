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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetResample_h
#define Engine_Nodes_Network_CurveNet_CurveNetResample_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_RESAMPLE "curve_Resample"

#define kCurveNetResampleParamMethod "method"
#define kCurveNetResampleParamSampleRate "sampleRate"
#define kCurveNetResampleParamUnitValues "unitValues"
#define kCurveNetResampleParamStart "start"
#define kCurveNetResampleParamEnd "end"
#define kCurveNetResampleParamCorrectForCycles "correctForCycles"
#define kCurveNetResampleParamCycleLength "cycleLength"

NATRON_NAMESPACE_ENTER

// The choices of method, in order: what changes about each curve.
enum class CurveNetResampleKind {
    SameRateNewInterval,
    NewRateSameTimeRange,
    NewRateSameIndexRange,
    NewRateNewInterval,
};

/**
 * @brief Makes the samples of each scoped curve of its input anew at a new sample rate, over a
 * new interval, or both (CurveNetResampling::resample()); the whole input curve always fills the
 * whole output curve.
 *
 * Method:
 *  - Same Rate New Interval: as Stretch. Start and End (as in Trim and Stretch, per Unit Values
 *    and Units) are rounded to the nearest sample of the curve, which starts at the first.
 *  - New Rate Same Time Range: Sample Rate samples per second over the curve's time from its
 *    first sample to its last, rounded to whole steps; the start stays.
 *  - New Rate Same Index Range: Sample Rate, the same samples and start.
 *  - New Rate New Interval: Start and End rounded to the nearest step of Sample Rate counted from
 *    the curve's first sample, which the curve starts at.
 * Sample Rate must be above 0 and is read only by the New Rate methods. With Resample Method
 * Constant Area the samples are also scaled by the new rate over the old, so the area under the
 * curve over time is kept. Correct For Cycles resamples values that wrap every Cycle Length,
 * which must then be above 0, the shortest way round. An End before Start is an error. Every
 * knob is one value for the cook.
 **/
class CurveNetResample
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetResample(NodePtr node);

    virtual ~CurveNetResample();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual CurveNetDemand inputDemand(const CurveNetDemand& output,
                                       int input,
                                       const CurveNetDemandContext& context) const OVERRIDE FINAL;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetResamplePlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetResample_h
