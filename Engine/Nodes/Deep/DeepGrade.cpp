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

#include "DeepGrade.h"

#include <memory>

#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

namespace {
class GradeOp
    : public DeepColorOp {
public:
    DeepGradeMath::Coefficients coefficients[3];

    virtual double perChannel(double value,
                              int colorIndex,
                              double /*perSampleData*/) const OVERRIDE FINAL
    {
        return DeepGradeMath::apply(coefficients[colorIndex], value);
    }
};

KnobBoolPtr
createDeepGradeBool(const KnobPagePtr& page,
                    const KnobBoolPtr& knob,
                    const char* name,
                    const QString& hint,
                    bool nextOnSameLine)
{
    knob->setName(name);
    knob->setAddNewLine(!nextOnSameLine);
    knob->setDefaultValue(false);
    knob->setHintToolTip(hint);
    page->addKnob(knob);

    return knob;
}

bool
deepGradeBoolAt(const KnobBoolWPtr& knob,
                double time)
{
    KnobBoolPtr locked = knob.lock();

    return locked && locked->getValueAtTime(time);
}
} // anonymous namespace

DeepGrade::DeepGrade(NodePtr node)
    : DeepColorOpBase(node)
    , _blackPoint()
    , _whitePoint()
    , _lift()
    , _gain()
    , _multiply()
    , _offset()
    , _gamma()
    , _reverse()
    , _blackClamp()
    , _whiteClamp()
{
}

DeepGrade::~DeepGrade()
{
}

void
DeepGrade::initializeColorOpKnobs(const KnobPagePtr& page)
{
    _blackPoint = createDeepColorKnob(page, kDeepGradeParamBlackPoint, tr("Black Point"),
                                      tr("The value turned into Lift, black by default."),
                                      0., -1., 1., eColorKnobRoleOffset);
    _whitePoint = createDeepColorKnob(page, kDeepGradeParamWhitePoint, tr("White Point"),
                                      tr("The value turned into Gain, white by default."),
                                      1., 0., 4., eColorKnobRoleGain);
    _lift = createDeepColorKnob(page, kDeepGradeParamLift, tr("Lift"),
                                tr("The value Black Point is turned into."),
                                0., -1., 1., eColorKnobRoleOffset);
    _gain = createDeepColorKnob(page, kDeepGradeParamGain, tr("Gain"),
                                tr("The value White Point is turned into."),
                                1., 0., 4., eColorKnobRoleGain);
    _multiply = createDeepColorKnob(page, kDeepGradeParamMultiply, tr("Multiply"),
                                    tr("A constant the result is multiplied by."),
                                    1., 0., 4., eColorKnobRoleGain);
    _offset = createDeepColorKnob(page, kDeepGradeParamOffset, tr("Offset"),
                                  tr("A constant added after Multiply. Unlike Lift it raises black and white alike."),
                                  0., -1., 1., eColorKnobRoleOffset);
    _gamma = createDeepColorKnob(page, kDeepGradeParamGamma, tr("Gamma"),
                                 tr("The result is raised to the power of one over this, last. Values that are not "
                                    "positive are left unchanged."),
                                 1., 0.2, 5., eColorKnobRolePower);
    _reverse = createDeepGradeBool(page, createKnob<KnobBool>(tr("Reverse")), kDeepGradeParamReverse,
                                   tr("Apply the inverse grade, so that a second DeepGrade with the same controls "
                                      "undoes the first."),
                                   true);
    _blackClamp = createDeepGradeBool(page, createKnob<KnobBool>(tr("Black Clamp")), kDeepGradeParamBlackClamp,
                                      tr("Set results below 0 to 0."), true);
    _whiteClamp = createDeepGradeBool(page, createKnob<KnobBool>(tr("White Clamp")), kDeepGradeParamWhiteClamp,
                                      tr("Set results above 1 to 1."), false);
} // DeepGrade::initializeColorOpKnobs

DeepColorOpPtr
DeepGrade::makeColorOp(double time,
                       ViewIdx /*view*/) const
{
    double blackPoint[3];
    double whitePoint[3];
    double lift[3];
    double gain[3];
    double multiply[3];
    double offset[3];
    double gamma[3];

    readDeepColorKnob(_blackPoint, time, 0., blackPoint);
    readDeepColorKnob(_whitePoint, time, 1., whitePoint);
    readDeepColorKnob(_lift, time, 0., lift);
    readDeepColorKnob(_gain, time, 1., gain);
    readDeepColorKnob(_multiply, time, 1., multiply);
    readDeepColorKnob(_offset, time, 0., offset);
    readDeepColorKnob(_gamma, time, 1., gamma);

    const bool reverse = deepGradeBoolAt(_reverse, time);
    const bool blackClamp = deepGradeBoolAt(_blackClamp, time);
    const bool whiteClamp = deepGradeBoolAt(_whiteClamp, time);
    std::unique_ptr<GradeOp> op(new GradeOp);

    for (int i = 0; i < 3; ++i) {
        DeepGradeMath::Params params;
        params.blackPoint = blackPoint[i];
        params.whitePoint = whitePoint[i];
        params.lift = lift[i];
        params.gain = gain[i];
        params.multiply = multiply[i];
        params.offset = offset[i];
        params.gamma = gamma[i];
        params.reverse = reverse;
        params.blackClamp = blackClamp;
        params.whiteClamp = whiteClamp;
        op->coefficients[i] = DeepGradeMath::prepare(params);
    }

    return DeepColorOpPtr(op.release());
}

NATRON_NAMESPACE_EXIT
