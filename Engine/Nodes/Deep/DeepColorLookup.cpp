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

#include "DeepColorLookup.h"

#include <cfloat>
#include <cmath>
#include <memory>
#include <vector>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Image/CurveSnapshot.h"

NATRON_NAMESPACE_ENTER

namespace {
class LookupOp
    : public DeepColorOp {
public:
    explicit LookupOp(const KnobParametricPtr& lut)
        : _hasLut(lut != nullptr)
    {
        if (!lut) {
            return;
        }
        for (int curve = 0; curve < DeepColorLookup::eCurveCount; ++curve) {
            _curves[curve] = CurveSnapshot(lut->getParametricCurve(curve));
        }
    }

    virtual bool passesThrough() const OVERRIDE FINAL
    {
        return !_hasLut;
    }

    virtual double perChannel(double value,
                              int colorIndex,
                              double /*perSampleData*/) const OVERRIDE FINAL
    {
        // Evaluating a cubic segment at an infinity raises the invalid exception debug builds trap.
        if (!std::isfinite(value)) {
            return value;
        }

        return _curves[DeepColorLookup::eCurveRed + colorIndex].valueAt(_curves[DeepColorLookup::eCurveMaster].valueAt(value));
    }

private:
    bool _hasLut;
    CurveSnapshot _curves[DeepColorLookup::eCurveCount];
};
} // anonymous namespace

DeepColorLookup::DeepColorLookup(NodePtr node)
    : DeepColorOpBase(node)
    , _lut()
    , _source()
    , _target()
    , _setRGB()
{
}

DeepColorLookup::~DeepColorLookup()
{
}

KnobColorPtr
DeepColorLookup::createPickedColorKnob(const KnobPagePtr& page,
                                       const char* name,
                                       const QString& label,
                                       const QString& hint)
{
    KnobColorPtr knob = createKnob<KnobColor>(label, 4);

    knob->setName(name);
    knob->setHintToolTip(hint);
    for (int i = 0; i < 4; ++i) {
        knob->setDefaultValue(0., i);
        knob->setMinimum(-DBL_MAX, i);
        knob->setMaximum(DBL_MAX, i);
        knob->setDisplayMinimum(0., i);
        knob->setDisplayMaximum(4., i);
    }
    knob->setAnimationEnabled(false);
    knob->setEvaluateOnChange(false);
    knob->setIsPersistent(false);
    page->addKnob(knob);

    return knob;
}

void
DeepColorLookup::initializeColorOpKnobs(const KnobPagePtr& page)
{
    KnobParametricPtr lut = createKnob<KnobParametric>(tr("LUT"), (int)eCurveCount);

    lut->setName(kDeepColorLookupParamLut);
    lut->setHintToolTip(tr("The lookup curves. Each channel goes through the master curve and then through its own "
                           "red, green or blue curve."));
    lut->setDimensionName(eCurveMaster, "master");
    lut->setDimensionName(eCurveRed, "red");
    lut->setDimensionName(eCurveGreen, "green");
    lut->setDimensionName(eCurveBlue, "blue");
    lut->setCurveColor(eCurveMaster, 0.9, 0.9, 0.9);
    lut->setCurveColor(eCurveRed, 0.711519527404004, 0.164533420851110, 0.164533420851110);
    lut->setCurveColor(eCurveGreen, 0., 0.546986106552894, 0.);
    lut->setCurveColor(eCurveBlue, 0.288480472595996, 0.288480472595996, 0.835466579148890);
    lut->setParametricRange(0., 1.);
    lut->setDisplayMinimumsAndMaximums(std::vector<double>(eCurveCount, 0.), std::vector<double>(eCurveCount, 1.));
    for (int curve = 0; curve < eCurveCount; ++curve) {
        StatusEnum first = lut->addControlPoint(eValueChangedReasonPluginEdited, curve, 0., 0., eKeyframeTypeCubic);
        StatusEnum second = lut->addControlPoint(eValueChangedReasonPluginEdited, curve, 1., 1., eKeyframeTypeCubic);
        Q_UNUSED(first);
        Q_UNUSED(second);
    }
    lut->setDefaultCurvesFromCurves();
    page->addKnob(lut);
    _lut = lut;

    KnobColorPtr source = createPickedColorKnob(page, kDeepColorLookupParamSource, tr("Source"),
                                                tr("The colour Set RGB maps from. Pick it in the viewer with the "
                                                   "eyedropper: only its red, green and blue matter, each the "
                                                   "position of the point Set RGB adds to that channel's curve."));
    _source = source;

    KnobColorPtr target = createPickedColorKnob(page, kDeepColorLookupParamTarget, tr("Target"),
                                                tr("The colour Set RGB maps Source to. Pick it in the viewer with "
                                                   "the eyedropper: only its red, green and blue matter, each the "
                                                   "value of the point Set RGB adds to that channel's curve."));
    _target = target;

    KnobButtonPtr setRGB = createKnob<KnobButton>(tr("Set RGB"));
    setRGB->setName(kDeepColorLookupParamSetRGB);
    setRGB->setHintToolTip(tr("Add points on the red, green and blue curves mapping Source to Target."));
    setRGB->setEvaluateOnChange(false);
    page->addKnob(setRGB);
    _setRGB = setRGB;
}

void
DeepColorLookup::addSourceToTargetPoints(double time)
{
    KnobParametricPtr lut = _lut.lock();
    KnobColorPtr source = _source.lock();
    KnobColorPtr target = _target.lock();

    if (!lut || !source || !target) {
        return;
    }
    for (int c = 0; c < 3; ++c) {
        StatusEnum stat = lut->addControlPoint(eValueChangedReasonPluginEdited, eCurveRed + c, source->getValueAtTime(time, c), target->getValueAtTime(time, c), eKeyframeTypeCubic);
        Q_UNUSED(stat);
    }
}

bool
DeepColorLookup::knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec /*view*/,
                             double time,
                             bool /*originatedFromMainThread*/)
{
    KnobButtonPtr setRGB = _setRGB.lock();

    if (!setRGB || (k != setRGB.get())) {
        return false;
    }
    if (reason == eValueChangedReasonUserEdited) {
        addSourceToTargetPoints(time);
    }

    return true;
}

DeepColorOpPtr
DeepColorLookup::makeColorOp(double /*time*/,
                             ViewIdx /*view*/) const
{
    return DeepColorOpPtr(new LookupOp(_lut.lock()));
}

NATRON_NAMESPACE_EXIT
