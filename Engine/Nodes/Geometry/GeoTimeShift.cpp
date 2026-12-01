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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "GeoTimeShift.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <QObject>
#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr double kDefaultFramesPerSecond = 24.;

bool
clampsFirst(GeoTimeShiftClampEnum clamp)
{
    return clamp == eGeoTimeShiftClampFirst || clamp == eGeoTimeShiftClampBoth;
}

bool
clampsLast(GeoTimeShiftClampEnum clamp)
{
    return clamp == eGeoTimeShiftClampLast || clamp == eGeoTimeShiftClampBoth;
}

double
clampValue(double value,
           GeoTimeShiftClampEnum clamp,
           double start,
           double end)
{
    if (clampsFirst(clamp) && value < start) {
        value = start;
    }
    if (clampsLast(clamp) && value > end) {
        value = end;
    }

    return value;
}

std::vector<ChoiceOption>
methodOptions()
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("byFrame", QObject::tr("By Frame").toStdString(),
                                   QObject::tr("Evaluate the input at the Frame.").toStdString()));
    options.push_back(ChoiceOption("byOffset", QObject::tr("By Offset").toStdString(),
                                   QObject::tr("Evaluate the input at the current frame plus the Offset.").toStdString()));
    options.push_back(ChoiceOption("byTime", QObject::tr("By Time").toStdString(),
                                   QObject::tr("Evaluate the input at the Time, in seconds.").toStdString()));

    return options;
}

std::vector<ChoiceOption>
clampOptions()
{
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("none", QObject::tr("None").toStdString(), QObject::tr("No clamping.").toStdString()));
    options.push_back(ChoiceOption("clampToFirst", QObject::tr("Clamp to First").toStdString(),
                                   QObject::tr("Before the start, hold the start.").toStdString()));
    options.push_back(ChoiceOption("clampToLast", QObject::tr("Clamp to Last").toStdString(),
                                   QObject::tr("After the end, hold the end.").toStdString()));
    options.push_back(ChoiceOption("clampToBoth", QObject::tr("Clamp to Both").toStdString(),
                                   QObject::tr("Hold the start before it and the end after it.").toStdString()));

    return options;
}
} // anonymous namespace

double
geoTimeShiftFrame(const GeoTimeShiftParams& params,
                  double time,
                  double framesPerSecond)
{
    const double fps = (framesPerSecond > 0. && std::isfinite(framesPerSecond)) ? framesPerSecond : kDefaultFramesPerSecond;

    if (params.method == eGeoTimeShiftMethodByTime) {
        return clampValue(params.time, params.clamp, params.startTime, params.endTime) * fps;
    }
    double frame = params.method == eGeoTimeShiftMethodByFrame ? params.frame : time + params.offset;
    if (params.integerFrame) {
        frame = std::floor(frame + 0.5);
    }

    return clampValue(frame, params.clamp, params.startFrame, params.endFrame);
}

GeoTimeShift::GeoTimeShift(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoTimeShift::~GeoTimeShift()
{
}

const NodeSpec*
GeoTimeShift::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoTimeShift::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _method = geoOpsAddChoiceKnob(this, page, tr("Method"), kGeoTimeShiftParamMethod,
                                  tr("Whether the input is evaluated at a frame, at an offset from the current frame, or at a time in seconds."),
                                  methodOptions(), (int)eGeoTimeShiftMethodByOffset);
    _frame = geoOpsAddDoubleKnob(this, page, tr("Frame"), kGeoTimeShiftParamFrame,
                                 tr("The frame the input is evaluated at. Animate it to retime the input."), 1, 1., 1., 100.);
    _offset = geoOpsAddDoubleKnob(this, page, tr("Offset"), kGeoTimeShiftParamOffset,
                                  tr("Frames added to the current frame: -1 outputs the input of the previous frame."), 1, 0., -100., 100.);
    _integerFrame = geoOpsAddBoolKnob(this, page, tr("Integer Frame"), kGeoTimeShiftParamIntegerFrame,
                                      tr("Round the frame to the nearest integer so the input is never evaluated between frames. Shifting by time "
                                         "always allows fractional frames."),
                                      true);
    _time = geoOpsAddDoubleKnob(this, page, tr("Time"), kGeoTimeShiftParamTime,
                                tr("The time in seconds the input is evaluated at, converted to a frame with the project frame rate."),
                                1, 0., 0., 10.);
    _clamp = geoOpsAddChoiceKnob(this, page, tr("Clamp"), kGeoTimeShiftParamClamp,
                                 tr("Hold the start, the end or both outside the range, so the input is never evaluated outside it."),
                                 clampOptions(), (int)eGeoTimeShiftClampNone);
    _startFrame = geoOpsAddDoubleKnob(this, page, tr("Start Frame"), kGeoTimeShiftParamStartFrame,
                                      tr("The first frame the input is evaluated at when clamping to the first."), 1, 1., 1., 100.);
    _endFrame = geoOpsAddDoubleKnob(this, page, tr("End Frame"), kGeoTimeShiftParamEndFrame,
                                    tr("The last frame the input is evaluated at when clamping to the last."), 1, 100., 1., 100.);
    _startTime = geoOpsAddDoubleKnob(this, page, tr("Start Time"), kGeoTimeShiftParamStartTime,
                                     tr("The first time, in seconds, the input is evaluated at when clamping to the first."), 1, 0., 0., 10.);
    _endTime = geoOpsAddDoubleKnob(this, page, tr("End Time"), kGeoTimeShiftParamEndTime,
                                   tr("The last time, in seconds, the input is evaluated at when clamping to the last."), 1, 4., 0., 10.);

    refreshKnobVisibility();
}

void
GeoTimeShift::refreshKnobVisibility()
{
    const KnobChoicePtr method = _method.lock();
    const KnobChoicePtr clamp = _clamp.lock();
    if (!method || !clamp) {
        return;
    }
    const GeoTimeShiftMethodEnum m = (GeoTimeShiftMethodEnum)method->getValue();
    const GeoTimeShiftClampEnum c = (GeoTimeShiftClampEnum)clamp->getValue();
    const bool byTime = m == eGeoTimeShiftMethodByTime;

    const auto show = [](const KnobIPtr& knob, bool visible) {
        if (knob) {
            knob->setSecret(!visible);
        }
    };
    show(_frame.lock(), m == eGeoTimeShiftMethodByFrame);
    show(_offset.lock(), m == eGeoTimeShiftMethodByOffset);
    show(_integerFrame.lock(), !byTime);
    show(_time.lock(), byTime);
    show(_startFrame.lock(), !byTime);
    show(_endFrame.lock(), !byTime);
    show(_startTime.lock(), byTime);
    show(_endTime.lock(), byTime);

    const auto enable = [](const KnobIPtr& knob, bool enabled) {
        if (knob) {
            knob->setAllDimensionsEnabled(enabled);
        }
    };
    enable(_startFrame.lock(), clampsFirst(c));
    enable(_startTime.lock(), clampsFirst(c));
    enable(_endFrame.lock(), clampsLast(c));
    enable(_endTime.lock(), clampsLast(c));
}

void
GeoTimeShift::onKnobsLoaded()
{
    refreshKnobVisibility();
}

bool
GeoTimeShift::knobChanged(KnobI* k,
                          ValueChangedReasonEnum /*reason*/,
                          ViewSpec /*view*/,
                          double /*time*/,
                          bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr method = _method.lock();
    const KnobChoicePtr clamp = _clamp.lock();
    if ((method && k == method.get()) || (clamp && k == clamp.get())) {
        refreshKnobVisibility();

        return true;
    }

    return false;
}

GeoTimeShiftParams
GeoTimeShift::readParams(double time,
                         ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoTimeShiftParams p;
    p.method = (GeoTimeShiftMethodEnum)std::clamp(valueAt<KnobChoice, int>(_method, (int)p.method, time, view), (int)eGeoTimeShiftMethodByFrame,
                                                  (int)eGeoTimeShiftMethodByTime);
    p.frame = valueAt<KnobDouble, double>(_frame, p.frame, time, view);
    p.offset = valueAt<KnobDouble, double>(_offset, p.offset, time, view);
    p.integerFrame = valueAt<KnobBool, bool>(_integerFrame, p.integerFrame, time, view);
    p.time = valueAt<KnobDouble, double>(_time, p.time, time, view);
    p.clamp = (GeoTimeShiftClampEnum)std::clamp(valueAt<KnobChoice, int>(_clamp, (int)p.clamp, time, view), (int)eGeoTimeShiftClampNone,
                                                (int)eGeoTimeShiftClampBoth);
    p.startFrame = valueAt<KnobDouble, double>(_startFrame, p.startFrame, time, view);
    p.endFrame = valueAt<KnobDouble, double>(_endFrame, p.endFrame, time, view);
    p.startTime = valueAt<KnobDouble, double>(_startTime, p.startTime, time, view);
    p.endTime = valueAt<KnobDouble, double>(_endTime, p.endTime, time, view);

    return p;
}

double
GeoTimeShift::sourceFrame(double time,
                          ViewSpec view) const
{
    const double fps = getApp() ? getApp()->getProjectFrameRate() : kDefaultFramesPerSecond;

    return geoTimeShiftFrame(readParams(time, view), time, fps);
}

FramesNeededMap
GeoTimeShift::getFramesNeeded(double time,
                              ViewIdx view)
{
    RangeD range;
    range.min = range.max = sourceFrame(time, view);
    FramesNeededMap frames;
    frames[0][view].push_back(range);

    return frames;
}

StatusEnum
GeoTimeShift::renderGeometry(const GeoRenderActionArgs& args,
                             GeoDetailConstPtr* outputDetail,
                             std::string* /*errorMessage*/)
{
    const GeoDetailConstPtr input = args.getInputDetail(0, sourceFrame(args.time, args.view));
    *outputDetail = input ? input : std::make_shared<const GeoDetail>();

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
