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

#ifndef Engine_Icc_IccTransform_h
#define Engine_Icc_IccTransform_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <memory>
#include <vector>

#include <QString>

#include "Engine/Icc/IccProfile.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A colour conversion on float pixels, computed by lcms2 without an intermediate cube.
 *
 * A transform never changes after it is made and keeps no per-call state, so one object serves any
 * number of threads at once. Inputs are display-encoded values: they are limited to 0-1, as a cube
 * baked from the transform would, and NaN reads as 0.
 *
 * Making a transform reads the profiles' tables, which takes milliseconds. Share the result.
 **/
class IccTransform {
public:
    typedef std::shared_ptr<const IccTransform> Ptr;

    // The ICC numbers, as IccProfile::hasTable() takes them.
    enum Intent {
        eIntentPerceptual = 0,
        eIntentRelativeColorimetric = 1,
        eIntentSaturation = 2,
        eIntentAbsoluteColorimetric = 3,
    };

    /**
     * @brief What a proof shows of the paper. Paper white without the ink's black has no value
     * here, because it would show a contrast no print can have.
     **/
    enum Simulation {
        eSimulateNothing, ///< paper white shows as white and the darkest ink as black
        eSimulateInk, ///< paper white shows as white, the darkest ink at its own lightness
        eSimulatePaperAndInk, ///< the measured colours of paper and ink
    };

    // A profile to convert to, and how to get there.
    struct Step {
        IccProfile::Ptr profile;
        Intent intent = eIntentRelativeColorimetric;
        bool blackPointCompensation = true;
    };

    /**
     * @brief Whether Step::blackPointCompensation changes a conversion to @p target. It never does
     * in perceptual, whose tables place black themselves, nor in absolute colorimetric.
     **/
    static bool usesBlackPointCompensation(Intent intent, const IccProfile& target);

    /**
     * @brief Rec.2020 primaries with a 2.4 gamma and a D65 white: what proof() returns its colours
     * in, and an encoding for pictures that match no built-in profile. Cached; its bytes, and so
     * its hash, are the same in every process.
     **/
    static IccProfile::Ptr wideContainer();

    /**
     * @brief Converts from the picture's encoding to the device values of an RGB file profile.
     * All makers return a null pointer on failure and set *error to a message naming the profile.
     **/
    static Ptr toFile(const IccProfile::Ptr& picture, const Step& file, QString* error);

    /**
     * @brief Shows how a file prints: continues @p file, a transform from toFile(), through the
     * paper's profile (RGB or CMYK) and back to colours in wideContainer(). It runs the very
     * transform the file is written with, so the proof cannot differ from the file.
     **/
    static Ptr proof(const Ptr& file, const Step& paper, Simulation simulation, QString* error);

    /**
     * @brief Converts to a monitor's device values. @p source is the encoding of the colours
     * shown: the picture's own, or wideContainer() after a proof.
     **/
    static Ptr toMonitor(const IccProfile::Ptr& source, const Step& monitor, QString* error);

    /**
     * @brief One value per pixel: the dE76 between the picture's colour and what is left of it
     * after a relative colorimetric round trip through @p target (RGB or CMYK). Near 0 for a
     * colour the target can hold. Without @p blackPointCompensation every black deeper than the
     * target's own is far; with it, such a black is near.
     **/
    static Ptr distance(const IccProfile::Ptr& picture, const IccProfile::Ptr& target, QString* error, bool blackPointCompensation = false);

    // 3, or 1 for distance().
    int outputChannels() const { return _isDistance ? 1 : 3; }

    // The encoding of the output; null for distance().
    const IccProfile::Ptr& outputProfile() const { return _outputProfile; }

    /**
     * @brief Converts @p pixels packed RGB pixels into packed pixels of outputChannels() floats.
     * Callable from several threads at once. @p out may be @p in, but must not overlap it otherwise.
     **/
    void apply(const float* in, float* out, std::size_t pixels) const;

private:
    class Link;
    typedef std::shared_ptr<const Link> LinkPtr;

    IccTransform();

    static Ptr convert(const IccProfile::Ptr& source, const Step& target, const char* role, bool isFile, QString* error);

    // Run in order, with the values limited to the device range between them.
    std::vector<LinkPtr> _links;
    // For distance(): the picture's own colour in Lab, which the links' result is compared to.
    LinkPtr _reference;
    IccProfile::Ptr _outputProfile;
    bool _isFile;
    bool _isDistance;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Icc_IccTransform_h
