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

#ifndef Engine_Nodes_Geometry_GeoTimeShift_h
#define Engine_Nodes_Geometry_GeoTimeShift_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOTIMESHIFT "GeoTimeShift"

#define kGeoTimeShiftParamMethod "method"
#define kGeoTimeShiftParamFrame "frame"
#define kGeoTimeShiftParamOffset "offset"
#define kGeoTimeShiftParamIntegerFrame "integerFrame"
#define kGeoTimeShiftParamTime "time"
#define kGeoTimeShiftParamClamp "clamp"
#define kGeoTimeShiftParamStartFrame "startFrame"
#define kGeoTimeShiftParamEndFrame "endFrame"
#define kGeoTimeShiftParamStartTime "startTime"
#define kGeoTimeShiftParamEndTime "endTime"

NATRON_NAMESPACE_ENTER

enum GeoTimeShiftMethodEnum {
    eGeoTimeShiftMethodByFrame = 0,
    eGeoTimeShiftMethodByOffset,
    eGeoTimeShiftMethodByTime,
};

enum GeoTimeShiftClampEnum {
    eGeoTimeShiftClampNone = 0,
    eGeoTimeShiftClampFirst,
    eGeoTimeShiftClampLast,
    eGeoTimeShiftClampBoth,
};

struct GeoTimeShiftParams {
    GeoTimeShiftMethodEnum method = eGeoTimeShiftMethodByOffset;
    double frame = 1.;
    double offset = 0.;
    // Rounds the frame of By Frame and By Offset to the nearest integer; By Time never rounds.
    bool integerFrame = true;
    // In seconds.
    double time = 0.;
    GeoTimeShiftClampEnum clamp = eGeoTimeShiftClampNone;
    double startFrame = 1.;
    double endFrame = 100.;
    double startTime = 0.;
    double endTime = 4.;
};

/**
 * @brief The frame the input is evaluated at when the node is evaluated at @p time: the Frame,
 * the time plus the Offset, or the Time in seconds times @p framesPerSecond. Clamping to the
 * start, the end or both holds the boundary frame outside the range; it applies to the frame
 * range for By Frame and By Offset and to the time range, in seconds, for By Time. A
 * non-positive @p framesPerSecond counts as 24.
 **/
double geoTimeShiftFrame(const GeoTimeShiftParams& params,
                         double time,
                         double framesPerSecond);

/**
 * @brief Evaluates its input at another frame.
 **/
class GeoTimeShift
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOTIMESHIFT,
        .label = "GeoTimeShift",
        .description = "Output the input geometry at another frame: a fixed frame, an offset from the current "
                       "frame or a time in seconds, optionally clamped to a range.",
        .grouping = PLUGIN_GROUP_GEOMETRY,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoTimeShift(node);
    }

    explicit GeoTimeShift(NodePtr node);

    virtual ~GeoTimeShift();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual FramesNeededMap getFramesNeeded(double time,
                                            ViewIdx view) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    GeoTimeShiftParams readParams(double time,
                                  ViewSpec view) const;
    double sourceFrame(double time,
                       ViewSpec view) const;
    void refreshKnobVisibility();

    KnobChoiceWPtr _method;
    KnobDoubleWPtr _frame;
    KnobDoubleWPtr _offset;
    KnobBoolWPtr _integerFrame;
    KnobDoubleWPtr _time;
    KnobChoiceWPtr _clamp;
    KnobDoubleWPtr _startFrame;
    KnobDoubleWPtr _endFrame;
    KnobDoubleWPtr _startTime;
    KnobDoubleWPtr _endTime;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoTimeShift_h
