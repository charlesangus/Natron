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

#ifndef Engine_Nodes_Filter_FrontFilterKnobs_h
#define Engine_Nodes_Filter_FrontFilterKnobs_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"

#define kFrontFilterGroup "frontFilter"
#define kFrontFilterShape "frontFilterShape"
#define kFrontFilterSize "frontFilterSize"
#define kFrontFilterAtStop "frontFilterAtStop"
#define kFrontFilterParallax "frontFilterParallax"
#define kFrontFilterShading "frontFilterShading"
#define kFrontFilterMode "frontFilterMode"
#define kFrontFilterPhaseStrength "phaseStrength"

NATRON_NAMESPACE_ENTER

class KnobReader;
struct BokehFrontFilter;
struct BokehShapeParams;
struct LensAberrationParams;
struct TracedLensSettings;

/// The values of every front filter knob; shape and mode are the menu entries' indices.
struct FrontFilterValues {
    enum Shape {
        eShapeOff,
        eShapeImage,
        eShapeRound,
        eShapeSquare,
    };
    enum Mode {
        eModeTransmission,
        eModePupilPhase,
    };

    int shape = eShapeOff;
    double size = 1.;
    bool atStop = false;
    double parallax = 0.5;
    double shading = 1.;
    int mode = eModeTransmission;
    double phaseStrength = 0.2;
};

/**
 * @brief The front filter knobs ZDefocus and Defocus share, under the same script names on both, in a
 * "Front Filter" group on the Bokeh tab, with the FrontFilter input they read.
 **/
class FrontFilterKnobs {
public:
    /// Adds the group to page.
    void addKnobs(KnobHolder* holder, const KnobPagePtr& page);

    /// The knobs' values, finite and in range.
    FrontFilterValues read(const KnobReader& reader) const WARN_UNUSED_RETURN;

    /**
     * @brief Writes the filter the values describe into the settings of a kernel: for a traced lens (*traced
     * enabled) into traced->frontFilter and its stages, and the table's front footprints unless the filter is
     * at the stop; for a procedural one into shape, whose cells then each read the filter at their own position,
     * so that lens is made per cell. Pupil Phase with a connected Image on a traced lens sets traced->pupilPhase and the
     * phase term of the table (strength and size, its image from setImage()) and no filter, as it darkens nothing; any
     * other Pupil Phase, a procedural lens's included, writes nothing. Writes nothing for an Image kernel, for the Off
     * shape and for the Image shape without a connected input. Returns whether the filter's image is
     * to be read from the input at render time, where traced's and shape's filters take it.
     * cornerSlope, thinLensCornerSlope()'s, sets a procedural lens's parallax; a traced lens takes it
     * from its table.
     **/
    static bool apply(const FrontFilterValues& values,
                      bool connected,
                      double cornerSlope,
                      BokehShapeParams* shape,
                      LensAberrationParams* lens,
                      TracedLensSettings* traced) WARN_UNUSED_RETURN;

    /// A thin lens's chief-ray slope at the frame's corner: the film back's half-diagonal over the
    /// focal length, the film back filmBackWidth mm wide and its diagonal diagonal times its width.
    static double thinLensCornerSlope(double focalLengthMm,
                                      double filmBackWidthMm,
                                      double diagonal) WARN_UNUSED_RETURN;

    /// Gives the filter apply() wrote the image of filter, as readFrontFilterImage() set it. Nothing when apply() wrote none.
    static void setImage(const BokehFrontFilter& filter,
                         BokehShapeParams* shape,
                         TracedLensSettings* traced);

    /// Enables the knobs with a kernel that is not an Image, Mode with a traced lens, and Phase Strength in the Pupil Phase mode.
    void refresh(KnobHolder* holder, bool imageKernel, bool tracedLens) const;

    /// True when k is the Mode knob, the only one of the group whose value refresh() depends on.
    bool knobChanged(KnobI* k) const WARN_UNUSED_RETURN;

private:
    KnobChoiceWPtr _shape;
    KnobDoubleWPtr _size;
    KnobBoolWPtr _atStop;
    KnobDoubleWPtr _parallax;
    KnobDoubleWPtr _shading;
    KnobChoiceWPtr _mode;
    KnobDoubleWPtr _phaseStrength;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Filter_FrontFilterKnobs_h
