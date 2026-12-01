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

#include "DeepInvert.h"

#include <cmath>
#include <memory>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/NonTrappingMath.h"

NATRON_NAMESPACE_ENTER

namespace {
class InvertOp
    : public DeepColorOp {
public:
    explicit InvertOp(bool clamp)
        : _clamp(clamp)
    {
    }

    virtual double perChannel(double value,
                              int /*colorIndex*/,
                              double /*perSampleData*/) const OVERRIDE FINAL
    {
        const double inverted = differenceOrInfinity(1., value);

        if (!_clamp) {
            return inverted;
        }

        return std::isless(inverted, 0.) ? 0. : (std::isgreater(inverted, 1.) ? 1. : inverted);
    }

private:
    bool _clamp;
};
} // anonymous namespace

DeepInvert::DeepInvert(NodePtr node)
    : DeepColorOpBase(node)
    , _clamp()
{
}

DeepInvert::~DeepInvert()
{
}

void
DeepInvert::initializeColorOpKnobs(const KnobPagePtr& page)
{
    KnobBoolPtr clamp = createKnob<KnobBool>(tr("Clamp"));

    clamp->setName(kDeepInvertParamClamp);
    clamp->setDefaultValue(false);
    clamp->setHintToolTip(tr("Hold the inverted values to 0 to 1."));
    page->addKnob(clamp);
    _clamp = clamp;
}

DeepColorOpPtr
DeepInvert::makeColorOp(double time,
                        ViewIdx /*view*/) const
{
    KnobBoolPtr clamp = _clamp.lock();

    return DeepColorOpPtr(new InvertOp(clamp && clamp->getValueAtTime(time)));
}

NATRON_NAMESPACE_EXIT
