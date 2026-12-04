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

#ifndef Engine_Nodes_Filter_LensCreativeKnobs_h
#define Engine_Nodes_Filter_LensCreativeKnobs_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Global/Enums.h"

#include "Engine/EngineFwd.h"
#include "Engine/Optics/PupilTerms.h"

#define kLensCreativeGroup "creative"
#define kLensCreativeLook "creativeLook"
#define kLensCreativeImpression "impression"
#define kLensCreativeImpressionPower "impressionPower"
#define kLensCreativeComa "coma"
#define kLensCreativeAstigmatism "astigmatism"
#define kLensCreativeFieldCurvature "fieldCurvature"
#define kLensCreativeZonalRipple "zonalRipple"
#define kLensCreativeRippleRings "rippleRings"
#define kLensCreativeLobes "lobes"
#define kLensCreativeLobeCount "lobeCount"
#define kLensCreativeLobePower "lobePower"
#define kLensCreativeLobeAngle "lobeAngle"
#define kLensCreativeLobesFaceCenter "lobesFaceCenter"
#define kLensCreativeCaGreenMagenta "caGreenMagenta"
#define kLensCreativeCaRedBlue "caRedBlue"
#define kLensCreativeFlipInternals "flipInternals"

NATRON_NAMESPACE_ENTER

class KnobReader;
struct TracedLensSettings;

/**
 * @brief The values of every creative knob. The terms' lobeAngle is in degrees here, as the knob
 * holds it, not in the radians PupilTerms takes.
 **/
struct LensCreativeValues {
    Optics::PupilTerms terms;
    bool flipInternals = false;
};

/**
 * @brief The creative aberration knobs ZDefocus and Defocus share, under the same script names on
 * both, in a "Creative" group on the Bokeh tab. They only apply to a traced lens.
 *
 * The first knob, Creative Look, is a menu of named looks. Choosing one sets every other knob of
 * the group in one undoable edit, to the values of lookValues(); editing any of them afterwards
 * sets the menu back to Custom and keeps the values. The looks, in mm of sensor travel:
 *
 *  - Swirl Edges: Coma 0.04 and Astigmatism 0.05, a clean centre with stretched, turned highlights
 *    at the edges.
 *  - Soap Bubble: Impression -0.04 with Impression Power 3, bright, harsh rims.
 *  - Creamy: Impression 0.04 with Impression Power 1, soft rims.
 *  - Trefoil: Lobes 0.05 with 3 lobes of power 3, rounded three-cornered discs.
 *  - Onion Rings: Zonal Ripple 0.02 with 4 Ripple Rings.
 *  - Vintage Fringe: CA Green Magenta 0.04 and CA Red Blue 0.02, axial colour fringes.
 **/
class LensCreativeKnobs {
public:
    /// The index of Custom, the first entry.
    static constexpr int kLookCustom = 0;

    /// How many entries the Creative Look menu has, Custom included.
    static int lookCount() WARN_UNUSED_RETURN;

    /// The script name of look index, "custom" for index 0; empty past the last look.
    static const char* lookId(int index) WARN_UNUSED_RETURN;

    /// What choosing look index sets every other creative knob to; the defaults for Custom.
    static LensCreativeValues lookValues(int index) WARN_UNUSED_RETURN;

    /// Adds the group to page.
    void addKnobs(KnobHolder* holder, const KnobPagePtr& page);

    /// The knobs' values, with lobeAngle in degrees.
    LensCreativeValues read(const KnobReader& reader) const WARN_UNUSED_RETURN;

    /**
     * @brief Writes the knobs' values into settings: the pupil terms and the flip. A colour offset
     * turns settings->table.colour on, since the table traces each channel on its own for it.
     **/
    void apply(const KnobReader& reader, TracedLensSettings* settings) const;

    /// Enables the knobs with a traced lens and disables them otherwise.
    void refresh(KnobHolder* holder, bool traced) const;

    /**
     * @brief Handles a change of k: a look is written to the other knobs, and an edit of another
     * creative knob sets the look to Custom. True when k is one of the group's knobs.
     **/
    bool knobChanged(KnobI* k, ValueChangedReasonEnum reason);

private:
    bool applyLook(int index);

    KnobChoiceWPtr _look;
    KnobDoubleWPtr _impression;
    KnobDoubleWPtr _impressionPower;
    KnobDoubleWPtr _coma;
    KnobDoubleWPtr _astigmatism;
    KnobDoubleWPtr _fieldCurvature;
    KnobDoubleWPtr _zonalRipple;
    KnobIntWPtr _rippleRings;
    KnobDoubleWPtr _lobes;
    KnobIntWPtr _lobeCount;
    KnobDoubleWPtr _lobePower;
    KnobDoubleWPtr _lobeAngle;
    KnobBoolWPtr _lobesFaceCenter;
    KnobDoubleWPtr _caGreenMagenta;
    KnobDoubleWPtr _caRedBlue;
    KnobBoolWPtr _flipInternals;
    // Set while a look writes the knobs, so that its own writes do not set Custom.
    bool _writingLook = false;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_LensCreativeKnobs_h
