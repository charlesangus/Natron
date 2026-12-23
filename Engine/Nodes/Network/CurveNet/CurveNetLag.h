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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetLag_h
#define Engine_Nodes_Network_CurveNet_CurveNetLag_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_LAG "curve_Lag"

#define kCurveNetLagParamMethod "method"
#define kCurveNetLagParamLag "lag"
#define kCurveNetLagParamOvershoot "overshoot"
#define kCurveNetLagParamClampSlope "clampSlope"
#define kCurveNetLagParamMaxSlope "maxSlope"
#define kCurveNetLagParamClampAcceleration "clampAcceleration"
#define kCurveNetLagParamMaxAcceleration "maxAcceleration"

NATRON_NAMESPACE_ENTER

// The choices of method, in order: what decides whether a curve is moving up or down.
enum class CurveNetLagMethod {
    LagValue,
    LagAmplitude,
    LagMagnitude,
};

/**
 * @brief Makes the scoped curves of its input follow their input late, like a first-order system
 * with time constant lag / ln 10, so that a step is 90% covered after Lag.
 *
 * With h one sample and L the Lag in the same units, a = exp(-h ln 10 / L), or 0 for an L of 0.
 * The output starts on the input, y[0] = x[0], then y[i] = x[i] + (y[i - 1] - x[i]) * a, which is
 * exact for an input held at x[i] over each sample step. Each of the 2D knobs holds an up and a
 * down value. Up is used when the curve moves away: with Lag Value when x[i] > y[i - 1], with Lag
 * Amplitude when |x[i]| > |y[i - 1]|. Lag Magnitude moves all the scoped curves together as one
 * vector with only the up values; its curves must share their range and rate.
 *
 * Overshoot o runs y through the same lag again into y2 and outputs y + o * (y - y2), which
 * overshoots and settles back. Clamp Slope and Clamp Acceleration then limit the change between
 * samples to Max Slope (value per unit) and Max Acceleration (value per unit squared), up for a
 * rise and down for a fall, acceleration first; the speed before the first sample is 0.
 *
 * Lag, Overshoot, Max Slope and Max Acceleration may be animated, read at each curve's own sample
 * frames; Method, the clamp switches and Units are one value for the cook. A negative lag or
 * maximum is an error.
 **/
class CurveNetLag
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetLag(NodePtr node);

    virtual ~CurveNetLag();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual CurveNetDemand inputDemand(const CurveNetDemand& output,
                                       int input,
                                       const CurveNetDemandContext& context) const OVERRIDE FINAL;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    void refreshLagEnabled();
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetLagPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetLag_h
