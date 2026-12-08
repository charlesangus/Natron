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

#include "DeepHueShift.h"

#include <cfloat>
#include <cmath>
#include <memory>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/NonTrappingMath.h"

NATRON_NAMESPACE_ENTER

namespace {
const DeepColorMatrixOp::Matrix kRgbToYiq = { 0.299, 0.587, 0.114,
                                              0.596, -0.274, -0.321,
                                              0.211, -0.523, 0.311 };

KnobDoublePtr
addUnboundedDouble(const KnobPagePtr& page,
                   const KnobDoublePtr& knob,
                   const char* name,
                   double defaultValue,
                   double displayMin,
                   double displayMax)
{
    knob->setName(name);
    knob->setDefaultValue(defaultValue);
    knob->setMinimum(-DBL_MAX);
    knob->setMaximum(DBL_MAX);
    knob->setDisplayMinimum(displayMin);
    knob->setDisplayMaximum(displayMax);
    page->addKnob(knob);

    return knob;
}

double
readDouble(const KnobDoubleWPtr& weak,
           double time,
           double fallback)
{
    KnobDoublePtr knob = weak.lock();

    return knob ? knob->getValueAtTime(time) : fallback;
}
} // anonymous namespace

DeepColorMatrixOp::Matrix
DeepHueShift::hueShiftMatrix(double hue,
                             double saturation,
                             double value)
{
    DeepColorMatrixOp::Matrix yiqToRgb = DeepColorMatrixOp::identity();

    if (!DeepColorMatrixOp::invert(kRgbToYiq, &yiqToRgb)) {
        return DeepColorMatrixOp::identity();
    }
    const double phi = hue * (3.14159265358979323846 / 180.);
    const double chroma = productOrInfinity(value, saturation);
    const double u = std::cos(phi);
    const double w = std::sin(phi);
    const DeepColorMatrixOp::Matrix inYiq = { value, 0., 0.,
                                              0., productOrInfinity(chroma, u), -productOrInfinity(chroma, w),
                                              0., productOrInfinity(chroma, w), productOrInfinity(chroma, u) };

    return DeepColorMatrixOp::multiply(yiqToRgb, DeepColorMatrixOp::multiply(inYiq, kRgbToYiq));
}

DeepHueShift::DeepHueShift(NodePtr node)
    : DeepColorOpBase(node)
    , _hue()
    , _saturation()
    , _value()
{
}

DeepHueShift::~DeepHueShift()
{
}

void
DeepHueShift::initializeColorOpKnobs(const KnobPagePtr& page)
{
    KnobDoublePtr hue = addUnboundedDouble(page, createKnob<KnobDouble>(tr("Hue")), kDeepHueShiftParamHue, 0., -180., 180.);

    hue->setHintToolTip(tr("Rotate the hue of each sample, in degrees."));
    _hue = hue;

    KnobDoublePtr saturation = addUnboundedDouble(page, createKnob<KnobDouble>(tr("Saturation")), kDeepHueShiftParamSaturation, 1., 0., 1.);
    saturation->setHintToolTip(tr("Scale the saturation only: 0 turns each sample grey and 1 leaves it unchanged."));
    _saturation = saturation;

    KnobDoublePtr value = addUnboundedDouble(page, createKnob<KnobDouble>(tr("Value")), kDeepHueShiftParamValue, 1., 0., 1.);
    value->setHintToolTip(tr("Scale the brightness only."));
    _value = value;
}

DeepColorOpPtr
DeepHueShift::makeColorOp(double time,
                          ViewIdx /*view*/) const
{
    const double hue = readDouble(_hue, time, 0.);
    const double saturation = readDouble(_saturation, time, 1.);
    const double value = readDouble(_value, time, 1.);

    // The YIQ round trip is not exact in floating point, so the neutral settings are matched
    // here to keep them a bit-exact pass-through.
    if ((hue == 0.) && (saturation == 1.) && (value == 1.)) {
        return DeepColorOpPtr(new DeepColorMatrixOp(DeepColorMatrixOp::identity()));
    }

    return DeepColorOpPtr(new DeepColorMatrixOp(hueShiftMatrix(hue, saturation, value)));
}

NATRON_NAMESPACE_EXIT
