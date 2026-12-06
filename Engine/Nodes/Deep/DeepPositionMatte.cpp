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

#include "DeepPositionMatte.h"

#include <array>
#include <cfloat>
#include <memory>
#include <optional>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/KnobTypes.h"
#include "Engine/PythonUndoCommands.h"

NATRON_NAMESPACE_ENTER

namespace {
class PositionMatte
    : public DeepMatteSource {
public:
    std::optional<GeoMatrix4> inverse;
    DeepPositionMatteShapeEnum shape;
    DeepPositionMatteFalloffTypeEnum falloffType;
    double falloff;
    double falloffGamma;

    PositionMatte()
        : inverse()
        , shape(eDeepPositionMatteShapeSphere)
        , falloffType(eDeepPositionMatteFalloffTypeSmooth)
        , falloff(1.)
        , falloffGamma(1.)
    {
    }

    virtual double matte(const double data[3]) const OVERRIDE FINAL
    {
        // A singular selection has no inside.
        if (!inverse) {
            return 0.;
        }
        const std::array<double, 3> local = geoTransformPoint(*inverse, { data[0], data[1], data[2] });
        const double p[3] = { local[0], local[1], local[2] };

        return DeepPositionMatteMath::matte(shape, falloffType, falloff, falloffGamma, p);
    }
};
} // anonymous namespace

DeepPositionMatte::DeepPositionMatte(NodePtr node)
    : DeepMatteOpBase(node)
    , _center()
    , _selection()
    , _shape()
    , _falloffType()
    , _falloff()
    , _falloffGamma()
{
}

DeepPositionMatte::~DeepPositionMatte()
{
}

DeepMatteDataSpec
DeepPositionMatte::matteDataSpec() const
{
    DeepMatteDataSpec spec;

    spec.name = kDeepPositionMatteParamPositionData;
    spec.label = tr("Position Data");
    spec.hint = tr("The layer holding each sample's position: its first three channels are read as X, Y and Z. "
                   "P by default, the layer DeepWorldPosition writes.");
    spec.unpremultName = kDeepPositionMatteParamUnpremultPositionData;
    spec.unpremultLabel = tr("Unpremult Position Data");
    spec.unpremultHint = tr("Divide the position by each sample's alpha before using it. Deep data stores every channel "
                            "premultiplied, so leave this on unless the renderer wrote its position unpremultiplied.");
    spec.singleChannel = false;
    spec.defaultLayer = "P";
    spec.missingLayerHint = tr("Add a DeepWorldPosition upstream to write each sample's world position into it.");

    return spec;
}

void
DeepPositionMatte::initializeMatteKnobs(const KnobPagePtr& page)
{
    KnobColorPtr center = createKnob<KnobColor>(tr("Center"), 3);
    center->setName(kDeepPositionMatteParamCenter);
    for (int d = 0; d < 3; ++d) {
        center->setDefaultValue(0., d);
        center->setMinimum(-DBL_MAX, d);
        center->setMaximum(DBL_MAX, d);
        center->setDisplayMinimum(-10., d);
        center->setDisplayMaximum(10., d);
    }
    center->setEvaluateOnChange(false);
    center->setHintToolTip(tr("Pick a point in a viewer showing the Position Data layer to move the selection there: "
                              "the picked colour's R, G and B are taken as the X, Y and Z of the point and set the "
                              "Selection's Translate. Its alpha is ignored. Deep Pick reads the point from one deep "
                              "sample instead of the flattened image."));
    page->addKnob(center);
    _center = center;

    createDeepPickKnobs(page, tr("Pick a pixel in a viewer to move the selection to the position of one of the Source's "
                                 "deep samples there, the one Sample Area names: its Position Data sets Center and the "
                                 "Selection's Translate. The position is divided by the sample's alpha when Unpremult "
                                 "Position Data is on."));

    createSelectionKnobs(page, &_selection);

    KnobChoicePtr shape = createKnob<KnobChoice>(tr("Shape"));
    shape->setName(kDeepPositionMatteParamShape);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("sphere", tr("Sphere").toStdString(), tr("The sphere of radius 1 about the selection's origin.").toStdString()));
        options.push_back(ChoiceOption("cube", tr("Cube").toStdString(), tr("The cube from -1 to 1 along each of the selection's axes.").toStdString()));
        shape->populateChoices(options);
    }
    shape->setDefaultValue((int)eDeepPositionMatteShapeSphere);
    shape->setHintToolTip(tr("The shape of the selection, in its own space before the Selection transform."));
    page->addKnob(shape);
    _shape = shape;

    KnobChoicePtr falloffType = createKnob<KnobChoice>(tr("Falloff Type"));
    falloffType->setName(kDeepPositionMatteParamFalloffType);
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("smooth", tr("Smooth").toStdString(), tr("A smoothstep from the surface inwards.").toStdString()));
        options.push_back(ChoiceOption("linear", tr("Linear").toStdString(), tr("A straight ramp from the surface inwards.").toStdString()));
        falloffType->populateChoices(options);
    }
    falloffType->setDefaultValue((int)eDeepPositionMatteFalloffTypeSmooth);
    falloffType->setHintToolTip(tr("The profile of the falloff from 0 at the surface to 1 inside."));
    page->addKnob(falloffType);
    _falloffType = falloffType;

    KnobDoublePtr falloff = createKnob<KnobDouble>(tr("Falloff"));
    falloff->setName(kDeepPositionMatteParamFalloff);
    falloff->setDefaultValue(1.);
    falloff->setDisplayMinimum(0.);
    falloff->setDisplayMaximum(1.);
    falloff->setHintToolTip(tr("How far in from the surface the matte reaches 1, as a fraction of the shape's size: 1 "
                               "ramps all the way to the centre, 0 gives a hard edge."));
    page->addKnob(falloff);
    _falloff = falloff;

    KnobDoublePtr falloffGamma = createKnob<KnobDouble>(tr("Falloff Gamma"));
    falloffGamma->setName(kDeepPositionMatteParamFalloffGamma);
    falloffGamma->setDefaultValue(1.);
    falloffGamma->setDisplayMinimum(0.);
    falloffGamma->setDisplayMaximum(1.);
    falloffGamma->setHintToolTip(tr("The falloff ramp is raised to the power of one over this before its profile is "
                                    "applied: above 1 widens the inside, below 1 narrows it."));
    page->addKnob(falloffGamma);
    _falloffGamma = falloffGamma;
} // DeepPositionMatte::initializeMatteKnobs

DeepMatteSourcePtr
DeepPositionMatte::makeMatteSource(double time,
                                   ViewIdx /*view*/) const
{
    std::unique_ptr<PositionMatte> matte(new PositionMatte);

    matte->inverse = selectionInverseAt(_selection, time);
    KnobChoicePtr shape = _shape.lock();
    KnobChoicePtr falloffType = _falloffType.lock();
    KnobDoublePtr falloff = _falloff.lock();
    KnobDoublePtr falloffGamma = _falloffGamma.lock();
    matte->shape = (shape && (shape->getValueAtTime(time) == (int)eDeepPositionMatteShapeCube)) ? eDeepPositionMatteShapeCube : eDeepPositionMatteShapeSphere;
    matte->falloffType = (falloffType && (falloffType->getValueAtTime(time) == (int)eDeepPositionMatteFalloffTypeLinear)) ? eDeepPositionMatteFalloffTypeLinear : eDeepPositionMatteFalloffTypeSmooth;
    matte->falloff = falloff ? falloff->getValueAtTime(time) : 1.;
    matte->falloffGamma = falloffGamma ? falloffGamma->getValueAtTime(time) : 1.;

    return DeepMatteSourcePtr(matte.release());
}

bool
DeepPositionMatte::knobChanged(KnobI* k,
                               ValueChangedReasonEnum reason,
                               ViewSpec view,
                               double time,
                               bool originatedFromMainThread)
{
    KnobColorPtr center = _center.lock();

    if (!center || (k != center.get())) {
        return DeepMatteOpBase::knobChanged(k, reason, view, time, originatedFromMainThread);
    }
    KnobDoublePtr translate = _selection.translate.lock();
    if (!translate || !isColourPickChange(reason)) {
        return true;
    }
    // A typed Center is already in an undo entry, which the step joins; a colour pick is not.
    UndoStepGuard step(getApp(), tr("Center").toStdString());
    recordKnobEdit(translate);
    for (int d = 0; d < 3; ++d) {
        translate->setValue(center->getValueAtTime(time, d), ViewSpec::all(), d);
    }

    return true;
} // DeepPositionMatte::knobChanged

void
DeepPositionMatte::applyDeepPick(const std::array<double, 3>& data,
                                 double /*time*/)
{
    KnobColorPtr center = _center.lock();
    KnobDoublePtr translate = _selection.translate.lock();

    recordKnobEdit(center);
    recordKnobEdit(translate);
    if (center) {
        center->setValues(data[0], data[1], data[2], ViewSpec::all(), eValueChangedReasonPluginEdited);
    }
    if (translate) {
        for (int d = 0; d < 3; ++d) {
            translate->setValue(data[d], ViewSpec::all(), d);
        }
    }
}

NATRON_NAMESPACE_EXIT
