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

#ifndef Engine_Nodes_Deep_DeepNormalMatte_h
#define Engine_Nodes_Deep_DeepNormalMatte_h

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

#define PLUGINID_NATRON_DEEPNORMALMATTE "DeepNormalMatte"

#define kDeepNormalMatteParamNormalData "normalData"
#define kDeepNormalMatteParamUnpremultNormalData "unpremultNormalData"
#define kDeepNormalMatteParamDirection "direction"
#define kDeepNormalMatteParamAngle "angle"
#define kDeepNormalMatteParamFalloff "falloff"
#define kDeepNormalMatteParamFalloffGamma "falloffGamma"

NATRON_NAMESPACE_ENTER

namespace DeepNormalMatteMath {
/**
 * @brief v scaled to unit length into unit; false, leaving unit alone, when v has no finite
 * nonzero length.
 **/
inline bool
normalize(const double v[3],
          double unit[3])
{
    const double length = std::sqrt(sumOrInfinity(sumOrInfinity(productOrInfinity(v[0], v[0]), productOrInfinity(v[1], v[1])), productOrInfinity(v[2], v[2])));

    if (!std::isgreater(length, 0.) || std::isinf(length)) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        unit[i] = v[i] / length;
    }

    return true;
}

/**
 * @brief The matte of normal against the unit vector direction: 1 where the angle between them,
 * in degrees, is at most angle, falling linearly to 0 over the next falloff degrees with the ramp
 * raised to one over falloffGamma, 0 beyond. A normal with no length gives 0.
 **/
inline double
matte(const double normal[3],
      const double direction[3],
      double angle,
      double falloff,
      double falloffGamma)
{
    double n[3];

    if (!normalize(normal, n)) {
        return 0.;
    }
    double cosine = (n[0] * direction[0]) + (n[1] * direction[1]) + (n[2] * direction[2]);
    cosine = std::isless(cosine, -1.) ? -1. : (std::isgreater(cosine, 1.) ? 1. : cosine);
    const double degrees = std::acos(cosine) * (180. / M_PI);
    if (!std::isgreater(degrees, angle)) {
        return 1.;
    }
    if (!std::isgreater(falloff, 0.) || !std::isless(degrees, sumOrInfinity(angle, falloff))) {
        return 0.;
    }
    const double ramp = 1. - quotientOrInfinity(differenceOrInfinity(degrees, angle), falloff);
    if ((falloffGamma == 1.) || !(ramp > 0.)) {
        return ramp;
    }

    // A gamma that is not positive takes every partial value to 1 or past it; the matte stays 1.
    return std::isgreater(falloffGamma, 0.) ? std::pow(ramp, reciprocalOrInfinity(falloffGamma)) : 1.;
}
} // namespace DeepNormalMatteMath

/**
 * @brief A matte from each sample's normal: 1 where it points within Angle of Direction,
 * falling off to 0 over the next Falloff degrees.
 **/
class DeepNormalMatte
    : public DeepMatteOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepNormalMatte(node);
    }

    explicit DeepNormalMatte(NodePtr node);

    virtual ~DeepNormalMatte();

protected:
    virtual DeepMatteDataSpec matteDataSpec() const OVERRIDE FINAL;

    virtual void initializeMatteKnobs(const KnobPagePtr& page) OVERRIDE FINAL;

    virtual DeepMatteSourcePtr makeMatteSource(double time, ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPNORMALMATTE,
        .label = "DeepNormalMatte",
        .description = "Make a matte from the normal of every deep sample: 1 where it points within Angle of Direction, falling off to 0 over the next Falloff degrees, written to the Output channels or combined with them by Operation.",
        .grouping = PLUGIN_GROUP_DEEP_MATTE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-normal-matte.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepColorOpInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    KnobColorWPtr _direction;
    KnobDoubleWPtr _angle;
    KnobDoubleWPtr _falloff;
    KnobDoubleWPtr _falloffGamma;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepNormalMatte_h
