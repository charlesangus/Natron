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

#include "DeepIDMatte.h"

#include <array>
#include <cfloat>
#include <memory>

#include "Engine/AppInstance.h"
#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

namespace {
class IDMatte
    : public DeepMatteSource {
public:
    double id;
    double tolerance;

    IDMatte()
        : id(0.)
        , tolerance(0.5)
    {
    }

    virtual double matte(const double data[3]) const OVERRIDE FINAL
    {
        return DeepIDMatteMath::matte(data[0], id, tolerance);
    }
};
} // anonymous namespace

DeepIDMatte::DeepIDMatte(NodePtr node)
    : DeepMatteOpBase(node)
    , _idPick()
    , _id()
    , _tolerance()
{
}

DeepIDMatte::~DeepIDMatte()
{
}

DeepMatteDataSpec
DeepIDMatte::matteDataSpec() const
{
    DeepMatteDataSpec spec;

    spec.name = kDeepIDMatteParamIdChannel;
    spec.label = tr("ID Channel");
    spec.hint = tr("The channel holding each sample's ID.");
    spec.unpremultName = kDeepIDMatteParamUnpremultId;
    spec.unpremultLabel = tr("Unpremult ID");
    spec.unpremultHint = tr("Divide the ID by each sample's alpha before comparing it. Deep data stores every channel "
                            "premultiplied, so leave this on unless the renderer wrote its IDs unpremultiplied.");
    spec.singleChannel = true;

    return spec;
}

void
DeepIDMatte::initializeMatteKnobs(const KnobPagePtr& page)
{
    KnobColorPtr idPick = createKnob<KnobColor>(tr("ID Pick"), 3);
    idPick->setName(kDeepIDMatteParamIdPick);
    for (int d = 0; d < 3; ++d) {
        idPick->setDefaultValue(0., d);
        idPick->setMinimum(-DBL_MAX, d);
        idPick->setMaximum(DBL_MAX, d);
        idPick->setDisplayMinimum(0., d);
        idPick->setDisplayMaximum(1., d);
    }
    idPick->setEvaluateOnChange(false);
    idPick->setHintToolTip(tr("Pick a sample in a viewer showing the ID Channel to set ID: only the picked colour's "
                              "R is used, so view the ID channel in red or as a grey single channel. Pick where the "
                              "nearest sample is opaque, as the viewer shows the flattened image, or use Deep Pick, "
                              "which reads one deep sample."));
    page->addKnob(idPick);
    _idPick = idPick;

    createDeepPickKnobs(page, tr("Pick a pixel in a viewer to set ID from one of the Source's deep samples there, the "
                                 "one Sample Area names: its ID Channel value, divided by the sample's alpha when "
                                 "Unpremult ID is on."));

    KnobDoublePtr id = createKnob<KnobDouble>(tr("ID"));
    id->setName(kDeepIDMatteParamId);
    id->setDefaultValue(0.);
    id->setDisplayMinimum(0.);
    id->setDisplayMaximum(1.);
    id->setHintToolTip(tr("The ID the matte selects."));
    page->addKnob(id);
    _id = id;

    KnobDoublePtr tolerance = createKnob<KnobDouble>(tr("Tolerance"));
    tolerance->setName(kDeepIDMatteParamTolerance);
    tolerance->setDefaultValue(0.5);
    tolerance->setDisplayMinimum(0.);
    tolerance->setDisplayMaximum(1.);
    tolerance->setHintToolTip(tr("How far a sample's ID may be from ID and still be selected, exclusive: the default 0.5 "
                                 "selects exactly one whole-number ID."));
    page->addKnob(tolerance);
    _tolerance = tolerance;
} // DeepIDMatte::initializeMatteKnobs

DeepMatteSourcePtr
DeepIDMatte::makeMatteSource(double time,
                             ViewIdx /*view*/) const
{
    std::unique_ptr<IDMatte> matte(new IDMatte);
    KnobDoublePtr id = _id.lock();
    KnobDoublePtr tolerance = _tolerance.lock();

    matte->id = id ? id->getValueAtTime(time) : 0.;
    matte->tolerance = tolerance ? tolerance->getValueAtTime(time) : 0.5;

    return DeepMatteSourcePtr(matte.release());
}

bool
DeepIDMatte::knobChanged(KnobI* k,
                         ValueChangedReasonEnum reason,
                         ViewSpec view,
                         double time,
                         bool originatedFromMainThread)
{
    KnobColorPtr idPick = _idPick.lock();

    if (!idPick || (k != idPick.get())) {
        return DeepMatteOpBase::knobChanged(k, reason, view, time, originatedFromMainThread);
    }
    KnobDoublePtr id = _id.lock();
    if (id && isColourPickChange(reason)) {
        id->setValue(idPick->getValueAtTime(time, 0));
    }

    return true;
}

void
DeepIDMatte::applyDeepPick(const std::array<double, 3>& data,
                           double /*time*/)
{
    KnobDoublePtr id = _id.lock();

    if (!id) {
        return;
    }
    AppInstancePtr app = getApp();
    const bool oneUndoStep = app && !app->isCreatingPythonGroup();
    if (oneUndoStep) {
        setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
    }
    id->setValue(data[0]);
    if (oneUndoStep) {
        setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);
    }
}

NATRON_NAMESPACE_EXIT
