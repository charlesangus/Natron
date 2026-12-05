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

#ifndef Engine_Optics_ApertureKnobs_h
#define Engine_Optics_ApertureKnobs_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Optics/Aperture.h"

NATRON_NAMESPACE_ENTER

namespace Optics {

/**
 * @brief Knobs ApertureKnobs::create() leaves out, for a caller that already has them; params() then
 * returns ApertureParams' default for them, for the caller to replace.
 **/
struct ApertureKnobOptions {
    bool blades = true;
    bool rotation = true;
    // The Shape group's size, roundness and softness; without them, and without blades and
    // rotation, there is no Shape group.
    bool shape = true;
    // The scratches' and dust's parallax, for a caller with no light position.
    bool parallax = true;
    // The Image group, for a caller with no aperture image.
    bool image = true;
    // An Iris group with the iris size and softness, which are named irisSize and irisSoftness whatever
    // the prefix. Off for a caller that does not draw an iris.
    bool iris = false;
    // A Map group with the map's fit, and its rotation when the Shape group's is omitted (the two
    // would share a script name): a caller that fits an aperture map by its longer side.
    bool map = false;
    // The Map group's rotation, when the Shape group's is omitted. Off for a caller that has a rotation
    // knob of its own to turn the map with.
    bool mapRotation = true;
};

/**
 * @brief The aperture controls as knobs, in a Shape group (open) and Grating, Scratches, Dust and
 * Image groups (closed), then optionally Iris and Map groups (closed). Script names are the prefix followed by the control's name (prefix "aperture"
 * gives apertureSize, apertureGratingStrength, ...), labels labelPrefix followed by the readable name.
 **/
class ApertureKnobs {
public:
    static ApertureKnobs create(KnobHolder* holder,
                                const KnobPagePtr& page,
                                const std::string& prefix,
                                const std::string& labelPrefix,
                                const ApertureKnobOptions& options = ApertureKnobOptions());

    ApertureParams params(const KnobReader& reader) const WARN_UNUSED_RETURN;

private:
    KnobDoubleWPtr _size;
    KnobIntWPtr _blades;
    KnobDoubleWPtr _roundness;
    KnobDoubleWPtr _rotation;
    KnobDoubleWPtr _softness;

    KnobDoubleWPtr _gratingStrength;
    KnobDoubleWPtr _gratingDensity;
    KnobDoubleWPtr _gratingLength;
    KnobDoubleWPtr _gratingWidth;
    KnobDoubleWPtr _gratingSoftness;

    KnobDoubleWPtr _scratchesStrength;
    KnobDoubleWPtr _scratchesDensity;
    KnobDoubleWPtr _scratchesLength;
    KnobDoubleWPtr _scratchesWidth;
    KnobDoubleWPtr _scratchesRotation;
    KnobDoubleWPtr _scratchesRotationVariation;
    KnobDoubleWPtr _scratchesSoftness;
    KnobDoubleWPtr _scratchesParallax;

    KnobDoubleWPtr _dustStrength;
    KnobDoubleWPtr _dustDensity;
    KnobDoubleWPtr _dustRadius;
    KnobDoubleWPtr _dustSoftness;
    KnobDoubleWPtr _dustParallax;

    KnobDoubleWPtr _imageStrength;
    KnobDoubleWPtr _imageSize;
    KnobDoubleWPtr _imageBlack;
    KnobDoubleWPtr _imageWhite;

    KnobDoubleWPtr _irisSize;
    KnobDoubleWPtr _irisSoftness;
    KnobDoubleWPtr _mapFit;
    KnobDoubleWPtr _mapRotation;
};

} // namespace Optics

NATRON_NAMESPACE_EXIT

#endif // Engine_Optics_ApertureKnobs_h
