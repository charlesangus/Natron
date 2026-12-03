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

#ifndef Engine_Nodes_Deep_DeepGrade_h
#define Engine_Nodes_Deep_DeepGrade_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cmath>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Deep/DeepColorOpBase.h"
#include "Engine/Nodes/NonTrappingMath.h"

#define PLUGINID_NATRON_DEEPGRADE "DeepGrade"

#define kDeepGradeParamBlackPoint "blackPoint"
#define kDeepGradeParamWhitePoint "whitePoint"
#define kDeepGradeParamLift "lift"
#define kDeepGradeParamGain "gain"
#define kDeepGradeParamMultiply "multiply"
#define kDeepGradeParamOffset "offset"
#define kDeepGradeParamGamma "gamma"
#define kDeepGradeParamReverse "reverse"
#define kDeepGradeParamBlackClamp "blackClamp"
#define kDeepGradeParamWhiteClamp "whiteClamp"

NATRON_NAMESPACE_ENTER

namespace DeepGradeMath {
/**
 * @brief The gamma values a grade is held to, so that its reciprocal stays finite.
 **/
constexpr double kGammaMin = 0.00001;
constexpr double kGammaMax = 65500.;

/**
 * @brief The controls of one channel of a grade.
 **/
struct Params {
    double blackPoint = 0.;
    double whitePoint = 1.;
    double lift = 0.;
    double gain = 1.;
    double multiply = 1.;
    double offset = 0.;
    double gamma = 1.;
    bool reverse = false;
    bool blackClamp = false;
    bool whiteClamp = false;
};

/**
 * @brief A grade reduced to value * a + b and a power, ready to apply to many values.
 **/
struct Coefficients {
    double a = 1.;
    double b = 0.;
    double exponent = 1.;
    bool reverse = false;
    bool blackClamp = false;
    bool whiteClamp = false;
};

/**
 * @brief The coefficients of params. Equal black and white points make the linear part a
 * constant, lift plus offset. Reverse inverts the forward grade; a forward slope of zero has no
 * inverse, so it reverses as a slope of 1.
 **/
inline Coefficients
prepare(const Params& params)
{
    Coefficients c;
    const double range = differenceOrInfinity(params.whitePoint, params.blackPoint);
    const double a = (range != 0.) ? quotientOrInfinity(productOrInfinity(params.multiply, differenceOrInfinity(params.gain, params.lift)), range) : 0.;
    const double b = differenceOrInfinity(sumOrInfinity(params.offset, params.lift), productOrInfinity(a, params.blackPoint));
    const double gamma = std::isless(params.gamma, kGammaMin) ? kGammaMin : (std::isgreater(params.gamma, kGammaMax) ? kGammaMax : params.gamma);

    c.reverse = params.reverse;
    c.blackClamp = params.blackClamp;
    c.whiteClamp = params.whiteClamp;
    if (params.reverse) {
        c.a = (a != 0.) ? quotientOrInfinity(1., a) : 1.;
        c.b = -productOrInfinity(b, c.a);
        c.exponent = gamma;
    } else {
        c.a = a;
        c.b = b;
        c.exponent = 1. / gamma;
    }

    return c;
}

/**
 * @brief value raised to exponent, a value that is not positive being left unchanged, a
 * fractional power of a negative number having no real value.
 **/
inline double
applyExponent(double value,
              double exponent)
{
    if ((exponent == 1.) || !std::isgreater(value, 0.)) {
        return value;
    }

    return powOrInfinity(value, exponent);
}

/**
 * @brief value graded by c: the linear part then the power forward, the power then the linear
 * part in reverse, the clamps last.
 **/
inline double
apply(const Coefficients& c,
      double value)
{
    double result;

    if (c.reverse) {
        result = sumOrInfinity(productOrInfinity(applyExponent(value, c.exponent), c.a), c.b);
    } else {
        result = applyExponent(sumOrInfinity(productOrInfinity(value, c.a), c.b), c.exponent);
    }
    if (c.blackClamp && std::isless(result, 0.)) {
        result = 0.;
    }
    if (c.whiteClamp && std::isgreater(result, 1.)) {
        result = 1.;
    }

    return result;
}
} // namespace DeepGradeMath

/**
 * @brief Grades the colour channels of every deep sample: the range Black Point..White Point is
 * mapped to Lift..Gain, then multiplied by Multiply, Offset added and Gamma applied. Reverse
 * applies the inverse grade.
 **/
class DeepGrade
    : public DeepColorOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepGrade(node);
    }

    explicit DeepGrade(NodePtr node);

    virtual ~DeepGrade();

protected:
    virtual void initializeColorOpKnobs(const KnobPagePtr& page) OVERRIDE FINAL;

    virtual DeepColorOpPtr makeColorOp(double time, ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPGRADE,
        .label = "DeepGrade",
        .description = "Grade the colour channels of every deep sample, unpremultiplied by its alpha when Unpremult is on: Black Point and White Point map to Lift and Gain, then Multiply, Offset and Gamma apply. Reverse applies the inverse grade.",
        .grouping = PLUGIN_GROUP_DEEP_COLOR,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-grade.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepColorOpInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    KnobColorWPtr _blackPoint;
    KnobColorWPtr _whitePoint;
    KnobColorWPtr _lift;
    KnobColorWPtr _gain;
    KnobColorWPtr _multiply;
    KnobColorWPtr _offset;
    KnobColorWPtr _gamma;
    KnobBoolWPtr _reverse;
    KnobBoolWPtr _blackClamp;
    KnobBoolWPtr _whiteClamp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepGrade_h
