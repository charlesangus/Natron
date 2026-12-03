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

#ifndef Engine_Nodes_Deep_DeepPositionMatte_h
#define Engine_Nodes_Deep_DeepPositionMatte_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cmath>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Deep/DeepMatteOpBase.h"
#include "Engine/Nodes/NonTrappingMath.h"

#define PLUGINID_NATRON_DEEPPOSITIONMATTE "DeepPositionMatte"

#define kDeepPositionMatteParamPositionData "positionData"
#define kDeepPositionMatteParamUnpremultPositionData "unpremultPositionData"
#define kDeepPositionMatteParamCenter "center"
#define kDeepPositionMatteParamShape "shape"
#define kDeepPositionMatteParamFalloffType "falloffType"
#define kDeepPositionMatteParamFalloff "falloff"
#define kDeepPositionMatteParamFalloffGamma "falloffGamma"

NATRON_NAMESPACE_ENTER

enum DeepPositionMatteShapeEnum {
    eDeepPositionMatteShapeSphere = 0,
    eDeepPositionMatteShapeCube,
};

enum DeepPositionMatteFalloffTypeEnum {
    eDeepPositionMatteFalloffTypeSmooth = 0,
    eDeepPositionMatteFalloffTypeLinear,
};

namespace DeepPositionMatteMath {
inline double
clamp01(double v)
{
    return std::isless(v, 0.) ? 0. : (std::isgreater(v, 1.) ? 1. : v);
}

/**
 * @brief The matte at p, a position in the selection's own space: 1 at its centre, falling to 0
 * at the surface of the unit sphere or the cube of half-size 1 over Falloff, shaped by Falloff
 * Gamma and then by the falloff type. A Falloff that is not positive gives a hard edge.
 **/
inline double
matte(DeepPositionMatteShapeEnum shape,
      DeepPositionMatteFalloffTypeEnum falloffType,
      double falloff,
      double falloffGamma,
      const double p[3])
{
    double distance;

    if (shape == eDeepPositionMatteShapeCube) {
        distance = 1. - (clamp01(1. - std::fabs(p[0])) * clamp01(1. - std::fabs(p[1])) * clamp01(1. - std::fabs(p[2])));
    } else {
        distance = std::sqrt(sumOrInfinity(sumOrInfinity(productOrInfinity(p[0], p[0]), productOrInfinity(p[1], p[1])), productOrInfinity(p[2], p[2])));
    }
    if (std::isnan(distance)) {
        return 0.;
    }
    double d;
    if (std::isgreater(falloff, 0.)) {
        d = clamp01(quotientOrInfinity(1. - distance, falloff));
    } else {
        d = (distance < 1.) ? 1. : 0.;
    }
    if ((d > 0.) && (d < 1.) && (falloffGamma != 1.)) {
        // A gamma that is not positive takes every partial value to 1 or past it, which the clamp makes 1.
        d = std::isgreater(falloffGamma, 0.) ? std::pow(d, reciprocalOrInfinity(falloffGamma)) : 1.;
    }
    if (falloffType == eDeepPositionMatteFalloffTypeLinear) {
        return clamp01(d);
    }

    return d * d * (3. - (2. * d));
}
} // namespace DeepPositionMatteMath

/**
 * @brief A matte from each sample's position: 1 inside a sphere or cube placed by the Selection
 * transform, falling off to 0 at its surface.
 **/
class DeepPositionMatte
    : public DeepMatteOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepPositionMatte(node);
    }

    explicit DeepPositionMatte(NodePtr node);

    virtual ~DeepPositionMatte();

    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

protected:
    virtual DeepMatteDataSpec matteDataSpec() const OVERRIDE FINAL;

    virtual void initializeMatteKnobs(const KnobPagePtr& page) OVERRIDE FINAL;

    virtual DeepMatteSourcePtr makeMatteSource(double time, ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void applyDeepPick(const std::array<double, 3>& data,
                               double time) OVERRIDE FINAL;

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPPOSITIONMATTE,
        .label = "DeepPositionMatte",
        .description = "Make a matte from the position of every deep sample: 1 inside a sphere or cube placed by the Selection transform, falling off to 0 at its surface, written to the Output channels or combined with them by Operation.",
        .grouping = PLUGIN_GROUP_DEEP_MATTE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-position-matte.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepColorOpInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    KnobColorWPtr _center;
    SelectionKnobs _selection;
    KnobChoiceWPtr _shape;
    KnobChoiceWPtr _falloffType;
    KnobDoubleWPtr _falloff;
    KnobDoubleWPtr _falloffGamma;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepPositionMatte_h
