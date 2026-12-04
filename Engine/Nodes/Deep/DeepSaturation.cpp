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

#include "DeepSaturation.h"

#include <cfloat>
#include <cmath>
#include <memory>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/NonTrappingMath.h"

NATRON_NAMESPACE_ENTER

double
DeepSaturation::luma(LuminanceMathEnum math,
                     const double color[3])
{
    switch (math) {
    case eLuminanceMathRec709:
        return (0.2125 * color[0]) + (0.7154 * color[1]) + (0.0721 * color[2]);
    case eLuminanceMathCcir601:
        return (0.299 * color[0]) + (0.587 * color[1]) + (0.114 * color[2]);
    case eLuminanceMathAverage:
        return (color[0] + color[1] + color[2]) / 3.;
    case eLuminanceMathMaximum:
        return std::fmax(std::fmax(color[0], color[1]), color[2]);
    }

    return 0.;
}

namespace {
class SaturationOp
    : public DeepColorOp {
public:
    SaturationOp(double saturation,
                 DeepSaturation::LuminanceMathEnum math)
        : _saturation(saturation)
        , _math(math)
    {
    }

    virtual bool readsSampleColor() const OVERRIDE FINAL
    {
        return true;
    }

    virtual double perSample(const double color[3]) const OVERRIDE FINAL
    {
        return DeepSaturation::luma(_math, color);
    }

    virtual double perChannel(double value,
                              int /*colorIndex*/,
                              double luma) const OVERRIDE FINAL
    {
        return sumOrInfinity(productOrInfinity(value, _saturation), productOrInfinity(luma, differenceOrInfinity(1., _saturation)));
    }

private:
    double _saturation;
    DeepSaturation::LuminanceMathEnum _math;
};
} // anonymous namespace

DeepSaturation::DeepSaturation(NodePtr node)
    : DeepColorOpBase(node)
    , _saturation()
    , _luminanceMath()
{
}

DeepSaturation::~DeepSaturation()
{
}

void
DeepSaturation::initializeColorOpKnobs(const KnobPagePtr& page)
{
    KnobDoublePtr saturation = createKnob<KnobDouble>(tr("Saturation"));

    saturation->setName(kDeepSaturationParamSaturation);
    saturation->setDefaultValue(1.);
    saturation->setMinimum(-DBL_MAX);
    saturation->setMaximum(DBL_MAX);
    saturation->setDisplayMinimum(0.);
    saturation->setDisplayMaximum(4.);
    saturation->setHintToolTip(tr("0 turns each sample grey, 1 leaves it unchanged and above 1 saturates it further."));
    page->addKnob(saturation);
    _saturation = saturation;

    KnobChoicePtr luminanceMath = createKnob<KnobChoice>(tr("Luminance Math"));
    luminanceMath->setName(kDeepSaturationParamLuminanceMath);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("rec709", tr("Rec 709").toStdString(), tr("0.2125 R + 0.7154 G + 0.0721 B.").toStdString()));
        options.push_back(ChoiceOption("ccir601", tr("Ccir 601").toStdString(), tr("0.299 R + 0.587 G + 0.114 B.").toStdString()));
        options.push_back(ChoiceOption("average", tr("Average").toStdString(), tr("The mean of R, G and B.").toStdString()));
        options.push_back(ChoiceOption("maximum", tr("Maximum").toStdString(), tr("The largest of R, G and B.").toStdString()));
        luminanceMath->populateChoices(options);
    }
    luminanceMath->setDefaultValue((int)eLuminanceMathRec709);
    luminanceMath->setHintToolTip(tr("How the grey each sample moves toward is computed from the first three channels of "
                                     "its layer."));
    page->addKnob(luminanceMath);
    _luminanceMath = luminanceMath;
}

DeepColorOpPtr
DeepSaturation::makeColorOp(double time,
                            ViewIdx /*view*/) const
{
    KnobDoublePtr saturationKnob = _saturation.lock();
    KnobChoicePtr luminanceMathKnob = _luminanceMath.lock();
    const double saturation = saturationKnob ? saturationKnob->getValueAtTime(time) : 1.;
    int math = luminanceMathKnob ? luminanceMathKnob->getValueAtTime(time) : (int)eLuminanceMathRec709;

    if ((math < (int)eLuminanceMathRec709) || (math > (int)eLuminanceMathMaximum)) {
        math = (int)eLuminanceMathRec709;
    }

    return DeepColorOpPtr(new SaturationOp(saturation, (LuminanceMathEnum)math));
}

NATRON_NAMESPACE_EXIT
