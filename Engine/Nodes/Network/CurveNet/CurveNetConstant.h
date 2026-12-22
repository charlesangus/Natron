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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetConstant_h
#define Engine_Nodes_Network_CurveNet_CurveNetConstant_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_CONSTANT "curve_Constant"

#define kCurveNetConstantParamRowCount "rowCount"
#define kCurveNetConstantParamIn "in"

// A row is a group named row<n> holding the knobs row<n>Name and row<n>Value, n counting from 1.
#define kCurveNetConstantRowGroup "row"
#define kCurveNetConstantRowName "name"
#define kCurveNetConstantRowValue "value"

NATRON_NAMESPACE_ENTER

/**
 * @brief Makes curves that hold one value each, the value being a knob that may be animated.
 *
 * Each row has a name, which is a curve-name pattern, and a value. A row makes one curve per
 * name its pattern gives, and they all hold the row's value, so t[xyz] with 2 makes tx, ty and tz
 * holding 2. The value of a curve at sample i is its row's value at the frame of sample i, so a
 * row with keyframes makes the curve those keyframes give, read at each sample. A curve named by
 * more than one row, or twice by one pattern, is an error that names the curve.
 *
 * The rows are knobs added in blocks by Row Count; they are saved, loaded, copied and undone with
 * the node. An input, when connected, is added to the curves of the same name, and its other
 * curves pass through.
 **/
class CurveNetConstant
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetConstant(NodePtr node);

    virtual ~CurveNetConstant();

    virtual bool cook(const CurveNetCookContext& context,
                      CurveNetSampleSet* out,
                      std::string* error) OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

    // The rows' blocks must exist before the loader applies the values saved in them. NetworkNode
    // calls this first, from its own, final, onKnobsAboutToBeLoaded().
    virtual void restoreExtraAttributes(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;

    virtual void onKnobsLoaded() OVERRIDE FINAL;

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    static RepeatedBlockSpec rowSpec();

    NativeKnobRepeat _rows;
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetConstantPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetConstant_h
