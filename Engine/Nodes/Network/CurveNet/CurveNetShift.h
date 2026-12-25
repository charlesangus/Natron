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

#ifndef Engine_Nodes_Network_CurveNet_CurveNetShift_h
#define Engine_Nodes_Network_CurveNet_CurveNetShift_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"

#define PLUGINID_CURVE_SHIFT "curve_Shift"

#define kCurveNetShiftParamReference "reference"
#define kCurveNetShiftParamUnitValues "unitValues"
#define kCurveNetShiftParamStart "start"
#define kCurveNetShiftParamEnd "end"
#define kCurveNetShiftParamScrollOffset "scrollOffset"

// The optional second input, whose curves' interval Relative To Start End measures from.
#define kCurveNetShiftParamReferenceInput "in1"

NATRON_NAMESPACE_ENTER

// The choices of reference, in order: which end of each curve Start or End places.
enum class CurveNetShiftReference {
    StartPosition,
    EndPosition,
};

/**
 * @brief Moves the scoped curves of its input in time. The samples, the rate and everything else
 * are kept; only the start frame changes.
 *
 * With Reference Start Position, the new first sample sits at Start: with Unit Values Absolute,
 * Start is a time in Units from frame 0; with Relative To Start End it is a time from the old
 * first sample. With End Position, End places the last sample the same way, measured from the
 * old last sample. Scroll Offset, in Units, then moves the curve further.
 *
 * When the in1 input holds curves, Relative To Start End measures from their interval instead:
 * Start from the earliest first sample among them and End from the latest last sample. Times in
 * Units are turned into frames with each scoped curve's own rate. Every knob is one value for the
 * cook.
 *
 * An unbounded curve stays unbounded, moved by as much as a curve over its interval, the project
 * range, would be: by Start or End from frame 0 for Absolute, so that its values are those of the
 * curve at the frames it is moved from. Relative to the in1 curves, it is first cut to that
 * interval, as their own interval is known only once they are cooked.
 **/
class CurveNetShift
    : public CurveNetNode {
public:
    static EffectInstance* BuildEffect(NodePtr node);

    explicit CurveNetShift(NodePtr node);

    virtual ~CurveNetShift();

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
    struct Placement;

    bool readPlacement(Placement* placement,
                       std::string* error) const;

    void refreshShiftEnabled();
};

// Registers the plug-in, once however often it is called; registerCurveNetPortTypes() comes first.
void registerCurveNetShiftPlugin();

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Network_CurveNet_CurveNetShift_h
