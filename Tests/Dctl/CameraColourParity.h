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

#ifndef NATRON_TESTS_DCTL_CAMERACOLOURPARITY_H
#define NATRON_TESTS_DCTL_CAMERACOLOURPARITY_H

#include <cmath>

#include "Tests/NativeParity.h"

NATRON_NAMESPACE_ENTER

// The DCTL builds its matrices in float, so its entries are off the double library's by up to
// 1.7e-6 and the output error grows with the input. Both sides are divided by max(1, largest input
// magnitude) before comparing; the worst scaled difference measured is 2.1e-6 (ap0 to rec709).
inline const ParityTolerance kGamutTolerance = ParityTolerance::make(1e-6, 2e-6);
inline const ParityTolerance kCurveTolerance = ParityTolerance::arithmetic();

// Where the library's ACEScc follows S-2014-003 and the DCTL does not: encoding at or below zero,
// and decoding at or above the code of the half-float maximum.
inline bool
inAcesccFixDomain(bool decoding,
                  float x)
{
    static const float cap = (std::log2(65504.0f) + 9.72f) / 17.52f;
    return decoding ? x >= cap : x <= 0.0f;
}

NATRON_NAMESPACE_EXIT

#endif // NATRON_TESTS_DCTL_CAMERACOLOURPARITY_H
