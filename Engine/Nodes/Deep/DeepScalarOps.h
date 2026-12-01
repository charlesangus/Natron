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

#ifndef Engine_Nodes_Deep_DeepScalarOps_h
#define Engine_Nodes_Deep_DeepScalarOps_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cmath>
#include <memory>

#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Deep/DeepColorOpBase.h"
#include "Engine/Nodes/NonTrappingMath.h"

#define kDeepScalarOpParamValue "value"

NATRON_NAMESPACE_ENTER

enum class DeepScalarOpKind {
    Add,
    Multiply,
    Gamma
};

namespace DeepScalarOps {
/**
 * @brief The gamma exponents a Gamma value is held to, so that its reciprocal stays finite.
 **/
constexpr double kGammaMin = 0.00001;
constexpr double kGammaMax = 65500.;

/**
 * @brief value with operand applied by kind: value + operand, value * operand, or value raised
 * to 1 / operand. Gamma holds operand to kGammaMin..kGammaMax and leaves a value that is not
 * positive unchanged, a fractional power of a negative number having no real value.
 **/
inline double
apply(DeepScalarOpKind kind,
      double value,
      double operand)
{
    switch (kind) {
    case DeepScalarOpKind::Add:
        return sumOrInfinity(value, operand);
    case DeepScalarOpKind::Multiply:
        return productOrInfinity(value, operand);
    case DeepScalarOpKind::Gamma: {
        const double gamma = std::isless(operand, kGammaMin) ? kGammaMin : (std::isgreater(operand, kGammaMax) ? kGammaMax : operand);
        if ((gamma == 1.) || !std::isgreater(value, 0.)) {
            return value;
        }

        return powOrInfinity(value, 1. / gamma);
    }
    }

    return value;
}

constexpr double
defaultValue(DeepScalarOpKind kind)
{
    return (kind == DeepScalarOpKind::Add) ? 0. : 1.;
}

constexpr double
displayMinimum(DeepScalarOpKind kind)
{
    return (kind == DeepScalarOpKind::Gamma) ? 0.2 : 0.;
}

constexpr double
displayMaximum(DeepScalarOpKind /*kind*/)
{
    return 5.;
}

constexpr ColorKnobRoleEnum
colorRole(DeepScalarOpKind kind)
{
    return (kind == DeepScalarOpKind::Add) ? eColorKnobRoleOffset : ((kind == DeepScalarOpKind::Multiply) ? eColorKnobRoleGain : eColorKnobRolePower);
}
} // namespace DeepScalarOps

/**
 * @brief A deep colour node applying one per-channel operand, the Value colour, to each
 * processed channel: DeepAdd, DeepMultiply and DeepGamma.
 **/
template <DeepScalarOpKind Kind>
class DeepScalarOpNode
    : public DeepColorOpBase {
public:
    explicit DeepScalarOpNode(NodePtr node)
        : DeepColorOpBase(node)
        , _value()
    {
    }

protected:
    virtual void initializeColorOpKnobs(const KnobPagePtr& page) OVERRIDE FINAL
    {
        QString hint;
        switch (Kind) {
        case DeepScalarOpKind::Add:
            hint = tr("Added to the processed channels, one value per colour channel.");
            break;
        case DeepScalarOpKind::Multiply:
            hint = tr("The processed channels are multiplied by this, one value per colour channel.");
            break;
        case DeepScalarOpKind::Gamma:
            hint = tr("The processed channels are raised to the power of one over this, one value per "
                      "colour channel. Values that are not positive are left unchanged.");
            break;
        }
        _value = createDeepColorKnob(page, kDeepScalarOpParamValue, tr("Value"), hint, DeepScalarOps::defaultValue(Kind),
                                     DeepScalarOps::displayMinimum(Kind), DeepScalarOps::displayMaximum(Kind), DeepScalarOps::colorRole(Kind));
    }

    virtual DeepColorOpPtr makeColorOp(double time,
                                       ViewIdx view) const OVERRIDE FINAL
    {
        Q_UNUSED(view);
        std::unique_ptr<ScalarOp> op(new ScalarOp);

        readDeepColorKnob(_value, time, DeepScalarOps::defaultValue(Kind), op->operand);

        return DeepColorOpPtr(op.release());
    }

private:
    struct ScalarOp
        : public DeepColorOp {
        double operand[3];

        virtual double perChannel(double value,
                                  int colorIndex,
                                  double /*perSampleData*/) const OVERRIDE FINAL
        {
            return DeepScalarOps::apply(Kind, value, operand[colorIndex]);
        }
    };

    KnobColorWPtr _value;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepScalarOps_h
