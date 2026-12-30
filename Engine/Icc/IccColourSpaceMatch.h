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

#ifndef Engine_Icc_IccColourSpaceMatch_h
#define Engine_Icc_IccColourSpaceMatch_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <optional>
#include <string>

#include <OpenColorIO/OpenColorIO.h>

#include "Engine/Icc/IccProfile.h"

NATRON_NAMESPACE_ENTER

namespace IccColourSpaceMatch {
/**
 * @brief The built-in profile whose colours the encoded values of the OpenColorIO colourspace
 * @p space stand for, or none.
 *
 * The match is by result, never by name, so a renamed or custom colourspace matches too: a fixed
 * set of encoded values goes through the config to CIE XYZ D65 and through each built-in profile,
 * and a profile matches when no value differs by more than a fraction of a just noticeable
 * difference. A data colourspace, one the config lacks, and one with no path to CIE XYZ (no
 * cie_xyz_d65_interchange role of the same reference for a display colourspace, no scene
 * interchange OpenColorIO can find for a scene one) match none.
 *
 * Cached per config (by its cache ID) and colourspace. Any thread.
 **/
std::optional<IccProfile::Builtin> builtinFor(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const std::string& space);

/**
 * @brief The profile of builtinFor(), null when none matches.
 **/
IccProfile::Ptr profileFor(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const std::string& space);

/**
 * @brief The largest dE76 (in CIELAB with a D65 white) between what @p space and @p profile make
 * of the sample values, or a negative number when @p space has no path to CIE XYZ. Uncached.
 **/
double largestDifference(const OCIO_NAMESPACE::ConstConfigRcPtr& config, const std::string& space, const IccProfile& profile);

// The dE76 under which every sample must fall for builtinFor() to match.
constexpr double kMatchTolerance = 0.5;
} // namespace IccColourSpaceMatch

NATRON_NAMESPACE_EXIT

#endif // Engine_Icc_IccColourSpaceMatch_h
