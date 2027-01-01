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

#include "LensCreativeKnobs.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Filter/TracedLens.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/PythonUndoCommands.h"

NATRON_NAMESPACE_ENTER

namespace {
const double kPi = 3.14159265358979323846;

struct Look {
    const char* id;
    const char* label;
    const char* hint;
    LensCreativeValues values;
};

LensCreativeValues
swirlEdges()
{
    LensCreativeValues v;
    v.terms.coma = 0.6;
    v.terms.astigmatism = 0.8;

    return v;
}

LensCreativeValues
soapBubble()
{
    LensCreativeValues v;
    v.terms.impression = -0.6;
    v.terms.impressionPower = 3.;

    return v;
}

LensCreativeValues
creamy()
{
    LensCreativeValues v;
    v.terms.impression = 0.8;

    return v;
}

LensCreativeValues
trefoil()
{
    LensCreativeValues v;
    v.terms.lobes = 0.8;
    v.terms.lobeCount = 3.;
    v.terms.lobePower = 3.;

    return v;
}

LensCreativeValues
onionRings()
{
    LensCreativeValues v;
    v.terms.zonalRipple = 0.1;
    v.terms.rippleRings = 4.;

    return v;
}

LensCreativeValues
vintageFringe()
{
    LensCreativeValues v;
    v.terms.caGreenMagenta = 0.5;
    v.terms.caRedBlue = 0.25;

    return v;
}

LensCreativeValues
smearedEdges()
{
    LensCreativeValues v;
    v.terms.astigmatism = 0.5;
    v.terms.fieldCurvature = 0.4;

    return v;
}

const std::vector<Look>&
looks()
{
    static const std::vector<Look> table = {
        { "custom", "Custom", "The knobs below as they are set.", LensCreativeValues() },
        { "swirlEdges", "Swirl Edges", "A clean centre with stretched, turned highlights at the edges: coma and astigmatism.", swirlEdges() },
        { "soapBubble", "Soap Bubble", "Bright, harsh rims.", soapBubble() },
        { "creamy", "Creamy", "Soft rims.", creamy() },
        { "trefoil", "Trefoil", "Rounded three-cornered discs.", trefoil() },
        { "onionRings", "Onion Rings", "Rings inside the bokeh that flip across the focus.", onionRings() },
        { "vintageFringe", "Vintage Fringe", "Colour fringes that change sides across the focus.", vintageFringe() },
        { "smearedEdges", "Smeared Edges", "Clean discs in the centre with soft, smeared highlights toward the edges: astigmatism and field curvature.", smearedEdges() },
    };

    return table;
}

double
finiteOr(double value,
         double fallback)
{
    return std::isfinite(value) ? value : fallback;
}

KnobDoublePtr
addTerm(KnobHolder* holder,
        const KnobGroupPtr& group,
        const char* name,
        const QString& label,
        const QString& hint,
        double displayMinimum,
        double displayMaximum,
        double minimum,
        double maximum,
        double defaultValue)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint.toStdString());
    knob->setMinimum(minimum);
    knob->setMaximum(maximum);
    knob->setDisplayMinimum(displayMinimum);
    knob->setDisplayMaximum(displayMaximum);
    knob->setDefaultValue(defaultValue);
    group->addKnob(knob);

    return knob;
}

KnobDoublePtr
addMillimetres(KnobHolder* holder,
               const KnobGroupPtr& group,
               const char* name,
               const QString& label,
               const QString& hint)
{
    return addTerm(holder, group, name, label, hint, -1., 1., -DBL_MAX, DBL_MAX, 0.);
}

KnobIntPtr
addCount(KnobHolder* holder,
         const KnobGroupPtr& group,
         const char* name,
         const QString& label,
         const QString& hint,
         int minimum,
         int maximum,
         int defaultValue)
{
    KnobIntPtr knob = AppManager::createKnob<KnobInt>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint.toStdString());
    knob->setMinimum(minimum);
    knob->setMaximum(maximum);
    knob->setDisplayMinimum(minimum);
    knob->setDisplayMaximum(maximum);
    knob->setDefaultValue(defaultValue);
    group->addKnob(knob);

    return knob;
}

KnobBoolPtr
addToggle(KnobHolder* holder,
          const KnobGroupPtr& group,
          const char* name,
          const QString& label,
          const QString& hint)
{
    KnobBoolPtr knob = AppManager::createKnob<KnobBool>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint.toStdString());
    knob->setDefaultValue(false);
    knob->setAnimationEnabled(false);
    group->addKnob(knob);

    return knob;
}
} // anonymous namespace

int
LensCreativeKnobs::lookCount()
{
    return (int)looks().size();
}

const char*
LensCreativeKnobs::lookId(int index)
{
    return ((index >= 0) && (index < lookCount())) ? looks()[(std::size_t)index].id : "";
}

LensCreativeValues
LensCreativeKnobs::lookValues(int index)
{
    return ((index >= 0) && (index < lookCount())) ? looks()[(std::size_t)index].values : LensCreativeValues();
}

void
LensCreativeKnobs::addKnobs(KnobHolder* holder,
                            const KnobPagePtr& page)
{
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(holder, EffectInstance::tr("Creative"));
    group->setName(kLensCreativeGroup);
    group->setHintToolTip(EffectInstance::tr("Traced lenses: creative aberrations as terms of the lens's pupil. Each one shifts the sensor "
                                             "plane the rays land on, in millimetres of sensor travel, so it is tied to the focus, changes "
                                             "sign across it and scales with the bokeh. A few tenths of a millimetre match the aberrations of a "
                                             "fast lens and show on strongly blurred backgrounds; at the focal plane a term leaves a small blur "
                                             "of its own, about the term divided by twice the f-stop in mm on the sensor.")
                              .toStdString());
    group->setDefaultValue(false);
    page->addKnob(group);

    KnobChoicePtr look = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Creative Look"));
    look->setName(kLensCreativeLook);
    look->setHintToolTip(EffectInstance::tr("Sets the knobs below to a named look in one step. Changing any of them afterwards sets this back "
                                            "to Custom and keeps their values.")
                             .toStdString());
    {
        std::vector<ChoiceOption> options;
        for (const Look& l : looks()) {
            options.push_back(ChoiceOption(l.id, EffectInstance::tr(l.label).toStdString(), EffectInstance::tr(l.hint).toStdString()));
        }
        look->populateChoices(options);
    }
    look->setDefaultValue(kLookCustom);
    look->setAnimationEnabled(false);
    group->addKnob(look);
    _look = look;

    _impression = addMillimetres(holder, group, kLensCreativeImpression, EffectInstance::tr("Impression"),
                                 EffectInstance::tr("Spherical-style term, a times the pupil radius to the power 2 times Impression Power, in mm. "
                                                    "One sign gives creamy rims behind the focus and bright, harsh rims in front of it, the other the reverse."));
    _impressionPower = addTerm(holder, group, kLensCreativeImpressionPower, EffectInstance::tr("Impression Power"),
                               EffectInstance::tr("How Impression grows towards the rim. Low reshapes the whole disc, high only the rim."),
                               1., 8., 1., 8., 1.);
    _coma = addMillimetres(holder, group, kLensCreativeComa, EffectInstance::tr("Coma"),
                           EffectInstance::tr("Highlights grow a tail away from the centre, in mm at the corner; the sign sets the tail's direction."));
    _astigmatism = addMillimetres(holder, group, kLensCreativeAstigmatism, EffectInstance::tr("Astigmatism"),
                                  EffectInstance::tr("Splits the focus along and across the radius, in mm at the corner: the focus along the radius moves by this much and the focus across it stays."));
    _fieldCurvature = addMillimetres(holder, group, kLensCreativeFieldCurvature, EffectInstance::tr("Field Curvature"),
                                     EffectInstance::tr("Moves the focus with the distance from the centre, in mm at the corner: one sign gives soft corners, the other a soft centre."));
    _zonalRipple = addMillimetres(holder, group, kLensCreativeZonalRipple, EffectInstance::tr("Zonal Ripple"),
                                  EffectInstance::tr("Onion rings inside the bokeh that flip across the focus, in mm."));
    _rippleRings = addCount(holder, group, kLensCreativeRippleRings, EffectInstance::tr("Ripple Rings"),
                            EffectInstance::tr("How many rings Zonal Ripple makes."), 1, 12, 3);
    _lobes = addMillimetres(holder, group, kLensCreativeLobes, EffectInstance::tr("Lobes"),
                            EffectInstance::tr("Rounded many-cornered discs that flip through the focus, in mm at the iris edge."));
    _lobeCount = addCount(holder, group, kLensCreativeLobeCount, EffectInstance::tr("Lobe Count"),
                          EffectInstance::tr("How many corners Lobes makes."), 3, 8, 3);
    _lobePower = addTerm(holder, group, kLensCreativeLobePower, EffectInstance::tr("Lobe Power"),
                         EffectInstance::tr("How Lobes grows towards the rim: high keeps the corners at the rim."), 1., 8., 1., 8., 3.);
    _lobeAngle = addTerm(holder, group, kLensCreativeLobeAngle, EffectInstance::tr("Lobe Angle"),
                         EffectInstance::tr("Turns the lobes in the image, in degrees counterclockwise as the image is shown, 0 to the right. Every highlight in the frame is turned alike. At 0, behind the focus plane, a highlight with three lobes has a corner pointing right and a flat side facing left. With an even count the corners swap with the flat sides in front of the focus plane."), -180., 180., -DBL_MAX, DBL_MAX, 0.);
    _lobesFaceCenter = addToggle(holder, group, kLensCreativeLobesFaceCenter, EffectInstance::tr("Lobes Face Center"),
                                 EffectInstance::tr("Blends the lobes at Lobe Angle into lobes facing the frame's centre as the distance from it grows: Lobe Angle at "
                                                    "the centre and, at the corner, a highlight with three lobes has a corner pointing at the centre and a flat side "
                                                    "facing away from it. Where the two angles are far apart the lobes soften partway out rather than turn."));
    _caGreenMagenta = addMillimetres(holder, group, kLensCreativeCaGreenMagenta, EffectInstance::tr("CA Green Magenta"),
                                     EffectInstance::tr("Axial colour: green's focus offset from the red and blue pair, in mm. Rims turn green on one side of the focus and magenta on the other."));
    _caRedBlue = addMillimetres(holder, group, kLensCreativeCaRedBlue, EffectInstance::tr("CA Red Blue"),
                                EffectInstance::tr("Axial colour: red's focus offset from blue's, in mm."));
    _flipInternals = addToggle(holder, group, kLensCreativeFlipInternals, EffectInstance::tr("Flip Internals"),
                               EffectInstance::tr("Turns each kernel half a turn about its centre, flipping swirl and cat-eye asymmetry. Lobes keep their angle."));
}

LensCreativeValues
LensCreativeKnobs::read(const KnobReader& reader) const
{
    LensCreativeValues v;
    Optics::PupilTerms& t = v.terms;

    t.impression = finiteOr(reader.value(_impression), 0.);
    t.impressionPower = std::clamp(finiteOr(reader.value(_impressionPower), 1.), 1., 8.);
    t.coma = finiteOr(reader.value(_coma), 0.);
    t.astigmatism = finiteOr(reader.value(_astigmatism), 0.);
    t.fieldCurvature = finiteOr(reader.value(_fieldCurvature), 0.);
    t.zonalRipple = finiteOr(reader.value(_zonalRipple), 0.);
    t.rippleRings = std::clamp((double)reader.value(_rippleRings), 1., 12.);
    t.lobes = finiteOr(reader.value(_lobes), 0.);
    t.lobeCount = std::clamp((double)reader.value(_lobeCount), 3., 8.);
    t.lobePower = std::clamp(finiteOr(reader.value(_lobePower), 3.), 1., 8.);
    t.lobeAngle = finiteOr(reader.value(_lobeAngle), 0.);
    t.lobesFaceCenter = reader.value(_lobesFaceCenter);
    t.caGreenMagenta = finiteOr(reader.value(_caGreenMagenta), 0.);
    t.caRedBlue = finiteOr(reader.value(_caRedBlue), 0.);
    v.flipInternals = reader.value(_flipInternals);

    return v;
}

void
LensCreativeKnobs::apply(const KnobReader& reader,
                         TracedLensSettings* settings) const
{
    const LensCreativeValues v = read(reader);

    settings->table.terms = v.terms;
    settings->table.terms.lobeAngle = v.terms.lobeAngle * kPi / 180.;
    settings->flipInternals = v.flipInternals;
    if (settings->table.terms.chromatic()) {
        settings->table.colour = true;
    }
}

void
LensCreativeKnobs::refresh(KnobHolder* holder,
                           bool traced) const
{
    for (const char* name : { kLensCreativeLook, kLensCreativeImpression, kLensCreativeImpressionPower, kLensCreativeComa, kLensCreativeAstigmatism,
                              kLensCreativeFieldCurvature, kLensCreativeZonalRipple, kLensCreativeRippleRings, kLensCreativeLobes, kLensCreativeLobeCount,
                              kLensCreativeLobePower, kLensCreativeLobeAngle, kLensCreativeLobesFaceCenter, kLensCreativeCaGreenMagenta, kLensCreativeCaRedBlue,
                              kLensCreativeFlipInternals }) {
        KnobIPtr knob = holder->getKnobByName(name);
        if (knob) {
            knob->setAllDimensionsEnabled(traced);
        }
    }
}

bool
LensCreativeKnobs::applyLook(int index)
{
    const LensCreativeValues v = lookValues(index);
    const Optics::PupilTerms& t = v.terms;
    KnobChoicePtr look = _look.lock();
    KnobHolder* holder = look ? look->getHolder() : nullptr;
    if (!holder) {
        return false;
    }

    const KnobIPtr knobs[] = { _impression.lock(), _impressionPower.lock(), _coma.lock(), _astigmatism.lock(), _fieldCurvature.lock(), _zonalRipple.lock(),
                               _rippleRings.lock(), _lobes.lock(), _lobeCount.lock(), _lobePower.lock(), _lobeAngle.lock(), _lobesFaceCenter.lock(),
                               _caGreenMagenta.lock(), _caRedBlue.lock(), _flipInternals.lock() };
    // Recorded into the menu's own undo step, so undoing the menu restores every value.
    for (const KnobIPtr& knob : knobs) {
        recordKnobEdit(knob);
    }
    _writingLook = true;
    holder->beginChanges();
    const auto set = [](const KnobDoubleWPtr& knob, double value) {
        KnobDoublePtr k = knob.lock();
        if (k) {
            k->setValue(value);
        }
    };
    const auto setInt = [](const KnobIntWPtr& knob, double value) {
        KnobIntPtr k = knob.lock();
        if (k) {
            k->setValue((int)value);
        }
    };
    const auto setBool = [](const KnobBoolWPtr& knob, bool value) {
        KnobBoolPtr k = knob.lock();
        if (k) {
            k->setValue(value);
        }
    };
    set(_impression, t.impression);
    set(_impressionPower, t.impressionPower);
    set(_coma, t.coma);
    set(_astigmatism, t.astigmatism);
    set(_fieldCurvature, t.fieldCurvature);
    set(_zonalRipple, t.zonalRipple);
    setInt(_rippleRings, t.rippleRings);
    set(_lobes, t.lobes);
    setInt(_lobeCount, t.lobeCount);
    set(_lobePower, t.lobePower);
    set(_lobeAngle, t.lobeAngle);
    setBool(_lobesFaceCenter, t.lobesFaceCenter);
    set(_caGreenMagenta, t.caGreenMagenta);
    set(_caRedBlue, t.caRedBlue);
    setBool(_flipInternals, v.flipInternals);
    holder->endChanges();
    _writingLook = false;

    return true;
}

bool
LensCreativeKnobs::knobChanged(KnobI* k,
                               ValueChangedReasonEnum reason)
{
    KnobChoicePtr look = _look.lock();
    if (!look || !k) {
        return false;
    }
    if (k == look.get()) {
        const int index = look->getValue();
        if (!_writingLook && (index != kLookCustom)) {
            applyLook(index);
        }

        return true;
    }
    const KnobIPtr group[] = { _impression.lock(), _impressionPower.lock(), _coma.lock(), _astigmatism.lock(), _fieldCurvature.lock(), _zonalRipple.lock(),
                               _rippleRings.lock(), _lobes.lock(), _lobeCount.lock(), _lobePower.lock(), _lobeAngle.lock(), _lobesFaceCenter.lock(),
                               _caGreenMagenta.lock(), _caRedBlue.lock(), _flipInternals.lock() };
    for (const KnobIPtr& knob : group) {
        if (knob.get() != k) {
            continue;
        }
        // Only edits a person makes count: Python and engine writes arrive as NatronInternalEdited,
        // PluginEdited is reserved for OpenFX plug-ins, and undo, load, time and slave refreshes
        // restate values the look already accounts for.
        const bool edited = (reason == eValueChangedReasonUserEdited) || (reason == eValueChangedReasonNatronGuiEdited) || (reason == eValueChangedReasonRestoreDefault);
        if (!_writingLook && edited && (look->getValue() != kLookCustom)) {
            recordKnobEdit(look);
            _writingLook = true;
            look->setValue(kLookCustom);
            _writingLook = false;
        }

        return true;
    }

    return false;
}

NATRON_NAMESPACE_EXIT
