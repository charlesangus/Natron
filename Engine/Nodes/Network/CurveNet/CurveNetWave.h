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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetWave_h
#define Engine_Nodes_Network_CurveNet_CurveNetWave_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_WAVE "curve_Wave"

#define kCurveNetWaveParamCurveName "curveName"
#define kCurveNetWaveParamWaveType "waveType"
#define kCurveNetWaveParamPeriod "period"
#define kCurveNetWaveParamPhase "phase"
#define kCurveNetWaveParamBias "bias"
#define kCurveNetWaveParamOffset "offset"
#define kCurveNetWaveParamAmplitude "amplitude"
#define kCurveNetWaveParamDecayRate "decayRate"
#define kCurveNetWaveParamRampSlope "rampSlope"
#define kCurveNetWaveParamIn "in"

NATRON_NAMESPACE_ENTER

// The choices of waveType, in order.
enum class CurveNetWaveType {
    Constant,
    Sine,
    Gaussian,
    Triangle,
    Square,
    Pulse,
};

/**
 * @brief Makes one curve per name of curveName, each holding the same wave.
 *
 * The value at time t, in seconds (t is the frame over the project frame rate, so frame 0 is time
 * 0 whatever the range), is
 *
 *     value = (shape(p) + offset) * amplitude * exp(-decayRate * t) + rampSlope * t
 *
 * in that order: offset, amplitude, decay, ramp. The ramp is neither scaled nor decayed.
 *
 * The phase of the cycle is x = t / period + phase and q = x - floor(x), in [0, 1). The bias
 * moves the middle of the cycle: with d = (1 + bias) / 2, the first d of the cycle is stretched
 * over the first half of the shape and the rest over the second half,
 *
 *     p = 0.5 * q / d                      for q <  d
 *     p = 0.5 + 0.5 * (q - d) / (1 - d)    for q >= d
 *
 * so a bias of 0 leaves p = q. The shapes, on p in [0, 1), with their value at p = 0:
 *  - Constant: 1. Ignores p.
 *  - Sine:     sin(2 pi p). 0 at p = 0, rising; +1 at p = 1/4, -1 at p = 3/4.
 *  - Gaussian: exp(-32 (p - 1/2)^2), one bell per cycle peaking at 1 on p = 1/2. exp(-8) at p = 0.
 *  - Triangle: 4p for p < 1/4, 2 - 4p for p < 3/4, 4p - 4 beyond. 0 at p = 0, same phase as Sine.
 *  - Square:   +1 for p < 1/2, -1 from p = 1/2 on. 1 at p = 0.
 *  - Pulse:    1 for p < 1/2, 0 from p = 1/2 on. 1 at p = 0.
 * Square and Pulse jump at p = 1/2 and at the cycle's end; each point of a jump takes the value
 * of the later side, so a sample exactly on the jump reads the new value. With bias, the jump
 * sits at q = d, and the high part of the cycle lasts the fraction d of it.
 *
 * period is in seconds and must be above 0; bias must lie between -1 and 1, both excluded. Any
 * knob but curveName and waveType may be animated; its value at a sample's frame is used there.
 *
 * An input, when connected, is added to the curves of the same name, and its other curves
 * pass through.
 **/
class CurveNetWave
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetWave(NodePtr node);

    virtual ~CurveNetWave();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetWavePlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetWave_h
