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

#include "DeepNormalMatte.h"

#include <cfloat>
#include <memory>

#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

namespace {
class NormalMatte
    : public DeepMatteSource {
public:
    bool hasDirection;
    double direction[3];
    double angle;
    double falloff;
    double falloffGamma;

    NormalMatte()
        : hasDirection(false)
        , direction { 0., 1., 0. }
        , angle(30.)
        , falloff(15.)
        , falloffGamma(1.)
    {
    }

    virtual double matte(const double data[3]) const OVERRIDE FINAL
    {
        // A direction with no length points nowhere, so nothing is selected.
        if (!hasDirection) {
            return 0.;
        }

        return DeepNormalMatteMath::matte(data, direction, angle, falloff, falloffGamma);
    }
};
} // anonymous namespace

DeepNormalMatte::DeepNormalMatte(NodePtr node)
    : DeepMatteOpBase(node)
    , _direction()
    , _angle()
    , _falloff()
    , _falloffGamma()
{
}

DeepNormalMatte::~DeepNormalMatte()
{
}

DeepMatteDataSpec
DeepNormalMatte::matteDataSpec() const
{
    DeepMatteDataSpec spec;

    spec.name = kDeepNormalMatteParamNormalData;
    spec.label = tr("Normal Data");
    spec.hint = tr("The layer holding each sample's normal: its first three channels are read as X, Y and Z. The "
                   "normal need not be unit length.");
    spec.unpremultName = kDeepNormalMatteParamUnpremultNormalData;
    spec.unpremultLabel = tr("Unpremult Normal Data");
    spec.unpremultHint = tr("Divide the normal by each sample's alpha before using it. Deep data stores every channel "
                            "premultiplied, so leave this on unless the renderer wrote its normals unpremultiplied.");
    spec.singleChannel = false;

    return spec;
}

void
DeepNormalMatte::initializeMatteKnobs(const KnobPagePtr& page)
{
    KnobColorPtr direction = createKnob<KnobColor>(tr("Direction"), 3);
    direction->setName(kDeepNormalMatteParamDirection);
    const double defaults[3] = { 0., 1., 0. };
    for (int d = 0; d < 3; ++d) {
        direction->setDefaultValue(defaults[d], d);
        direction->setMinimum(-DBL_MAX, d);
        direction->setMaximum(DBL_MAX, d);
        direction->setDisplayMinimum(-1., d);
        direction->setDisplayMaximum(1., d);
    }
    direction->setHintToolTip(tr("The direction the selected normals face, as X, Y and Z; only its direction "
                                 "matters, not its length. Pick it in a viewer showing the Normal Data layer: the "
                                 "picked colour's R, G and B are taken as X, Y and Z and its alpha is ignored."));
    page->addKnob(direction);
    _direction = direction;

    KnobDoublePtr angle = createKnob<KnobDouble>(tr("Angle"));
    angle->setName(kDeepNormalMatteParamAngle);
    angle->setDefaultValue(30.);
    angle->setDisplayMinimum(0.);
    angle->setDisplayMaximum(180.);
    angle->setHintToolTip(tr("The angle in degrees between a normal and Direction up to which the matte is 1."));
    page->addKnob(angle);
    _angle = angle;

    KnobDoublePtr falloff = createKnob<KnobDouble>(tr("Falloff"));
    falloff->setName(kDeepNormalMatteParamFalloff);
    falloff->setDefaultValue(15.);
    falloff->setDisplayMinimum(0.);
    falloff->setDisplayMaximum(180.);
    falloff->setHintToolTip(tr("The degrees past Angle over which the matte falls from 1 to 0. 0 gives a hard edge."));
    page->addKnob(falloff);
    _falloff = falloff;

    KnobDoublePtr falloffGamma = createKnob<KnobDouble>(tr("Falloff Gamma"));
    falloffGamma->setName(kDeepNormalMatteParamFalloffGamma);
    falloffGamma->setDefaultValue(1.);
    falloffGamma->setDisplayMinimum(0.2);
    falloffGamma->setDisplayMaximum(5.);
    falloffGamma->setHintToolTip(tr("The falloff ramp is raised to the power of one over this: above 1 holds the "
                                    "matte up longer, below 1 drops it sooner."));
    page->addKnob(falloffGamma);
    _falloffGamma = falloffGamma;
} // DeepNormalMatte::initializeMatteKnobs

DeepMatteSourcePtr
DeepNormalMatte::makeMatteSource(double time,
                                 ViewIdx /*view*/) const
{
    std::unique_ptr<NormalMatte> matte(new NormalMatte);
    KnobColorPtr direction = _direction.lock();
    KnobDoublePtr angle = _angle.lock();
    KnobDoublePtr falloff = _falloff.lock();
    KnobDoublePtr falloffGamma = _falloffGamma.lock();
    double raw[3] = { 0., 1., 0. };

    for (int d = 0; direction && (d < 3); ++d) {
        raw[d] = direction->getValueAtTime(time, d);
    }
    matte->hasDirection = DeepNormalMatteMath::normalize(raw, matte->direction);
    matte->angle = angle ? angle->getValueAtTime(time) : 30.;
    matte->falloff = falloff ? falloff->getValueAtTime(time) : 15.;
    matte->falloffGamma = falloffGamma ? falloffGamma->getValueAtTime(time) : 1.;

    return DeepMatteSourcePtr(matte.release());
}

NATRON_NAMESPACE_EXIT
