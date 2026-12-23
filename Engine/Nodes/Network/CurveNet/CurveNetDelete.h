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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetDelete_h
#define Engine_Nodes_Network_CurveNet_CurveNetDelete_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_DELETE "curve_Delete"

#define kCurveNetDeleteParamDelete "delete"
#define kCurveNetDeleteParamSelectCurves "selectCurves"
#define kCurveNetDeleteParamCurveNames "curveNames"
#define kCurveNetDeleteParamCurveNumbers "curveNumbers"
#define kCurveNetDeleteParamCurveValue "curveValue"
#define kCurveNetDeleteParamValueRange "valueRange"
#define kCurveNetDeleteParamSelectConstant "selectConstantValuedCurves"

NATRON_NAMESPACE_ENTER

// The choices of delete, in order: whether the selected curves go or stay.
enum class CurveNetDeleteMode {
    ScopedCurves,
    NonScopedCurves,
};

// The choices of selectCurves, in order.
enum class CurveNetDeleteSelect {
    ByNames,
    ByNumbers,
};

// The choices of curveValue, in order: how a curve's samples must sit against Value Range.
enum class CurveNetDeleteValue {
    Off,
    CompletelyWithinRange,
    PartiallyWithinRange,
    CompletelyOutsideRange,
};

/**
 * @brief Removes curves of its input, or keeps only them.
 *
 * A curve is selected when all of these hold: its name matches Curve Names (Select Curves By
 * Names) or its number, counting from 0 in input order, is in Curve Numbers (By Numbers); its
 * samples sit against Value Range as Curve Value says, unless it is Off; and, with Select Constant
 * Valued Curves on, all its samples are equal. Delete Scoped Curves removes the selected curves
 * and Non Scoped Curves removes the others. The kept curves are copied as they are, in input
 * order. Every knob is one value for the cook.
 **/
class CurveNetDelete
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetDelete(NodePtr node);

    virtual ~CurveNetDelete();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual CurveNetDemand inputDemand(const CurveNetDemand& output,
                                       int input,
                                       const CurveNetDemandContext& context) const OVERRIDE FINAL;

    /// The numbers from first to last, both included, in steps of step; first may be above last.
    struct NumberRange {
        std::size_t first = 0;
        std::size_t last = 0;
        std::size_t step = 1;

        bool contains(std::size_t number) const;
    };

    /**
     * @brief The numbers a Curve Numbers text gives: tokens separated by spaces or commas, each a
     * number N, a range A-B or a range in steps A-B:S, counting down when A > B. False, with
     * *error set, for a malformed token or a step of 0.
     **/
    static bool parseNumbers(const std::string& text,
                             std::vector<NumberRange>* numbers,
                             std::string* error);

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    void refreshDeleteEnabled();
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetDeletePlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetDelete_h
