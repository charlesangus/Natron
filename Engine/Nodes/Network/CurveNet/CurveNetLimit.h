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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetLimit_h
#define Engine_Nodes_Network_CurveNet_CurveNetLimit_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_LIMIT "curve_Limit"

#define kCurveNetLimitParamType "type"
#define kCurveNetLimitParamMaximum "maximum"
#define kCurveNetLimitParamMinimum "minimum"
#define kCurveNetLimitParamPositiveOnly "positiveOnly"
#define kCurveNetLimitParamNormalize "normalize"
#define kCurveNetLimitParamQuantizeValue "quantizeValue"
#define kCurveNetLimitParamValueStep "valueStep"
#define kCurveNetLimitParamValueOffset "valueOffset"
#define kCurveNetLimitParamQuantizeIndex "quantizeIndex"
#define kCurveNetLimitParamIndexStep "indexStep"
#define kCurveNetLimitParamIndexOffset "indexOffset"

NATRON_NAMESPACE_ENTER

// The choices of type, in order.
enum class CurveNetLimitType {
    Off,
    Clamp,
    Loop,
    Zigzag,
};

// The choices of quantizeValue and quantizeIndex, in order.
enum class CurveNetQuantize {
    Off,
    Ceiling,
    Floor,
    Round,
};

/**
 * @brief Quantizes and limits the values of the scoped curves of its input, in this order:
 *  1. Quantize Index: sample i reads the input at index q = o + s * f((i - o) / s), f being the
 *     ceiling, floor or round, s the Index Step and o the Index Offset, both in units and turned
 *     into samples of the curve. Indices count from the curve's first sample; a q outside the
 *     curve reads through its extend modes.
 *  2. Quantize Value: v becomes o + s * f((v - o) / s), with the Value Step s and Value Offset o.
 *  3. Normalize: the curve is scaled and shifted so that its lowest sample is -1 and its highest
 *     +1; a flat curve becomes 0.
 *  4. Positive Only: v becomes |v|.
 *  5. Type, between Minimum and Maximum (swapped when Minimum is the higher): Clamp cuts v to
 *     the interval, Loop wraps it around (the maximum reads as the minimum), and Zigzag reflects
 *     it back and forth. An empty interval gives the minimum.
 * Index Step and Value Step must be above 0 while their quantizing is on. The type, quantize
 * choices, switches, units, Index Step and Index Offset are one value for the cook; the
 * others may be animated, read at each curve's own sample frames.
 **/
class CurveNetLimit
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetLimit(NodePtr node);

    virtual ~CurveNetLimit();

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
    void refreshLimitEnabled();
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetLimitPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetLimit_h
