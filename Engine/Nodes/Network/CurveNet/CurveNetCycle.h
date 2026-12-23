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
#ifndef Engine_Nodes_Network_CurveNet_CurveNetCycle_h
#define Engine_Nodes_Network_CurveNet_CurveNetCycle_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_CYCLE "curve_Cycle"

#define kCurveNetCycleParamCyclesBefore "cyclesBefore"
#define kCurveNetCycleParamCyclesAfter "cyclesAfter"
#define kCurveNetCycleParamMirrorCycles "mirrorCycles"
#define kCurveNetCycleParamBlendStartToEnd "blendStartToEnd"
#define kCurveNetCycleParamBlendMethod "blendMethod"
#define kCurveNetCycleParamShape "shape"
#define kCurveNetCycleParamRegion "region"
#define kCurveNetCycleParamBias "bias"
#define kCurveNetCycleParamStep "step"
#define kCurveNetCycleParamStepScope "stepScope"

NATRON_NAMESPACE_ENTER

// The choices of blendMethod, in order: how two cycles meet when Blend Start To End is on.
enum class CurveNetCycleBlendMethod {
    PreserveLength,
    OverlapSequences,
    InsertBlendRegion,
};

// The choices of shape, in order: how a blend moves from one cycle to the next.
enum class CurveNetCycleShape {
    Linear,
    EaseIn,
    EaseOut,
    EaseInEaseOut,
    Cubic,
    Add,
};

/**
 * @brief Repeats each scoped curve of its input before and after itself. One cycle is the curve
 * from its first sample to its last, and two cycles in a row share that sample, so a cycle lasts
 * one sample fewer than the curve, as with the Cycle and Mirror extend modes.
 *
 * Cycles Before and Cycles After, which may be fractional, grow the curve by that many cycles;
 * a fractional count is rounded to whole samples. Mirror Cycles plays every other cycle
 * backwards, the input curve itself always forwards. Step offsets each cycle so that it starts
 * where the one before it ends, on the curves Step Scope matches.
 *
 * Blend Start To End joins the end of every cycle smoothly to the start of the next over Region,
 * in Units, as if the cycles carried on forever on both sides, so the output's own ends are
 * blended too and it loops without a jump. Blend Method decides whether the blend takes the end
 * of each cycle (Preserve Length), overlaps the cycles (Overlap Sequences) or adds new samples
 * between them (Insert Blend Region). Shape and Bias shape the blend. Every knob is one value for
 * the cook.
 **/
class CurveNetCycle
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetCycle(NodePtr node);

    virtual ~CurveNetCycle();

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
    void refreshCycleEnabled();
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetCyclePlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetCycle_h
