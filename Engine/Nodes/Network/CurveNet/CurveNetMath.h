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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetMath_h
#define Engine_Nodes_Network_CurveNet_CurveNetMath_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_MATH "curve_Math"

#define kCurveNetMathParamPreOp "preOp"
#define kCurveNetMathParamCombineCurves "combineCurves"
#define kCurveNetMathParamCombineInputs "combineInputs"
#define kCurveNetMathParamPostOp "postOp"
#define kCurveNetMathParamMatchBy "matchBy"
#define kCurveNetMathParamMatchFailure "matchFailure"
#define kCurveNetMathParamPreAdd "preAdd"
#define kCurveNetMathParamMultiply "multiply"
#define kCurveNetMathParamPostAdd "postAdd"
#define kCurveNetMathParamFromRange "fromRange"
#define kCurveNetMathParamToRange "toRange"

#define kCurveNetMathInputCount 8

NATRON_NAMESPACE_ENTER

// The choices of preOp and postOp, in order.
enum class CurveNetMathOp {
    Off,
    Negate,
    Positive,
    Root,
    Square,
    Inverse,
};

// The choices of combineCurves and combineInputs, in order.
enum class CurveNetMathCombine {
    Off,
    Add,
    Subtract,
    Multiply,
    Divide,
    Average,
    Minimum,
    Maximum,
    Length,
};

// The choices of matchBy, in order: how the curves of different inputs are paired.
enum class CurveNetMathMatchBy {
    CurveName,
    CurveNumber,
};

// The choices of matchFailure, in order.
enum class CurveNetMathMatchFailure {
    Error,
    Warning,
    Ignore,
};

/**
 * @brief Combines and rescales curves. Each value goes through, in order: Pre Op on every input
 * value; Combine Curves, over the curves in Scope of each input; Combine Inputs, over the matched
 * curves of the inputs; Post Op; then Pre Add, Multiply and Post Add; then From Range is mapped
 * onto To Range.
 *
 * The curves combined into one output curve are read on the frame Align and Rate Match find for
 * them together. A value that is not finite, from a division by zero or the root of a negative
 * number, becomes the curve's default value, with a warning. The in input's curves outside Scope
 * pass through unchanged.
 **/
class CurveNetMath
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetMath(NodePtr node);

    virtual ~CurveNetMath();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual CurveNetDemand inputDemand(const CurveNetDemand& output,
                                       int input,
                                       const CurveNetDemandContext& context) const OVERRIDE FINAL;

    static double applyOp(CurveNetMathOp op,
                          double value);

    /// values combined by combine; Off gives the first. values must not be empty.
    static double combine(CurveNetMathCombine combine,
                          const std::vector<double>& values);

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    void refreshMathEnabled();
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetMathPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetMath_h
