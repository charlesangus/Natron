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

#include "DeepClamp.h"

#include <cmath>
#include <memory>

#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

namespace {
class ClampOp
    : public DeepColorOp {
public:
    double minimum[3];
    double maximum[3];
    double minClampTo[3];
    double maxClampTo[3];
    bool minimumEnable;
    bool maximumEnable;
    bool minClampToEnable;
    bool maxClampToEnable;

    ClampOp()
        : minimum()
        , maximum()
        , minClampTo()
        , maxClampTo()
        , minimumEnable(true)
        , maximumEnable(true)
        , minClampToEnable(false)
        , maxClampToEnable(false)
    {
    }

    // Both bounds compare against the value coming in, so with Maximum below Minimum a value
    // under both ends at the maximum's side.
    virtual double perChannel(double value,
                              int colorIndex,
                              double /*perSampleData*/) const OVERRIDE FINAL
    {
        double result = value;

        if (minimumEnable && std::isless(value, minimum[colorIndex])) {
            result = minClampToEnable ? minClampTo[colorIndex] : minimum[colorIndex];
        }
        if (maximumEnable && std::isgreater(value, maximum[colorIndex])) {
            result = maxClampToEnable ? maxClampTo[colorIndex] : maximum[colorIndex];
        }

        return result;
    }
};

bool
deepClampBoolAt(const KnobBoolWPtr& knob,
                double time,
                bool fallback)
{
    KnobBoolPtr locked = knob.lock();

    return locked ? (bool)locked->getValueAtTime(time) : fallback;
}
} // anonymous namespace

DeepClamp::DeepClamp(NodePtr node)
    : DeepColorOpBase(node)
    , _minimum()
    , _minimumEnable()
    , _maximum()
    , _maximumEnable()
    , _minClampTo()
    , _minClampToEnable()
    , _maxClampTo()
    , _maxClampToEnable()
{
}

DeepClamp::~DeepClamp()
{
}

void
DeepClamp::initializeColorOpKnobs(const KnobPagePtr& page)
{
    _minimum = createDeepColorKnob(page, kDeepClampParamMinimum, tr("Minimum"),
                                   tr("Values below this are clamped, when Minimum Enable is on."),
                                   0., 0., 1., eColorKnobRoleOffset);

    _minimum.lock()->setAddNewLine(false);

    KnobBoolPtr minimumEnable = createKnob<KnobBool>(tr("Minimum Enable"));
    minimumEnable->setName(kDeepClampParamMinimumEnable);
    minimumEnable->setDefaultValue(true);
    minimumEnable->setHintToolTip(tr("Clamp values below Minimum."));
    page->addKnob(minimumEnable);
    _minimumEnable = minimumEnable;

    _maximum = createDeepColorKnob(page, kDeepClampParamMaximum, tr("Maximum"),
                                   tr("Values above this are clamped, when Maximum Enable is on."),
                                   1., 0., 1., eColorKnobRoleGain);

    _maximum.lock()->setAddNewLine(false);

    KnobBoolPtr maximumEnable = createKnob<KnobBool>(tr("Maximum Enable"));
    maximumEnable->setName(kDeepClampParamMaximumEnable);
    maximumEnable->setDefaultValue(true);
    maximumEnable->setHintToolTip(tr("Clamp values above Maximum."));
    page->addKnob(maximumEnable);
    _maximumEnable = maximumEnable;

    _minClampTo = createDeepColorKnob(page, kDeepClampParamMinClampTo, tr("Min Clamp To"),
                                      tr("The value given to values below Minimum, when Min Clamp To Enable is on."),
                                      0., 0., 1., eColorKnobRoleOffset);

    _minClampTo.lock()->setAddNewLine(false);

    KnobBoolPtr minClampToEnable = createKnob<KnobBool>(tr("Min Clamp To Enable"));
    minClampToEnable->setName(kDeepClampParamMinClampToEnable);
    minClampToEnable->setDefaultValue(false);
    minClampToEnable->setHintToolTip(tr("Set values below Minimum to Min Clamp To rather than to Minimum."));
    page->addKnob(minClampToEnable);
    _minClampToEnable = minClampToEnable;

    _maxClampTo = createDeepColorKnob(page, kDeepClampParamMaxClampTo, tr("Max Clamp To"),
                                      tr("The value given to values above Maximum, when Max Clamp To Enable is on."),
                                      1., 0., 1., eColorKnobRoleGain);

    _maxClampTo.lock()->setAddNewLine(false);

    KnobBoolPtr maxClampToEnable = createKnob<KnobBool>(tr("Max Clamp To Enable"));
    maxClampToEnable->setName(kDeepClampParamMaxClampToEnable);
    maxClampToEnable->setDefaultValue(false);
    maxClampToEnable->setHintToolTip(tr("Set values above Maximum to Max Clamp To rather than to Maximum."));
    page->addKnob(maxClampToEnable);
    _maxClampToEnable = maxClampToEnable;
} // DeepClamp::initializeColorOpKnobs

DeepColorOpPtr
DeepClamp::makeColorOp(double time,
                       ViewIdx /*view*/) const
{
    std::unique_ptr<ClampOp> op(new ClampOp);

    readDeepColorKnob(_minimum, time, 0., op->minimum);
    readDeepColorKnob(_maximum, time, 1., op->maximum);
    readDeepColorKnob(_minClampTo, time, 0., op->minClampTo);
    readDeepColorKnob(_maxClampTo, time, 1., op->maxClampTo);
    op->minimumEnable = deepClampBoolAt(_minimumEnable, time, true);
    op->maximumEnable = deepClampBoolAt(_maximumEnable, time, true);
    op->minClampToEnable = deepClampBoolAt(_minClampToEnable, time, false);
    op->maxClampToEnable = deepClampBoolAt(_maxClampToEnable, time, false);

    return DeepColorOpPtr(op.release());
}

NATRON_NAMESPACE_EXIT
