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

#ifndef NATRON_TESTS_ICCTESTPROFILES_H
#define NATRON_TESTS_ICCTESTPROFILES_H

#include <cstddef>
#include <vector>

// Synthetic ICC profiles built in memory with lcms2, byte-identical on every call. The printer
// profiles share one analytic device model, so tests can compare a profile against it.
namespace IccTestProfiles {

typedef std::vector<unsigned char> Bytes;

struct Lab {
    double L;
    double a;
    double b;
};

// Display-class matrix/TRC RGB profile with wide primaries and a D65 white.
Bytes monitorRgb();

// Output-class RGB profile with A2B0/B2A0 (perceptual) and A2B1/B2A1 (relative colorimetric)
// tables and no matrix/TRC tags. A media white point tag carries the paper white.
Bytes printerRgbLut();

// The printer's tables plus matrix/TRC tags describing a very different, linear-light colour
// space, so a reader that ignores the tables gets a clearly wrong answer.
Bytes hybridRgb();

// Output-class CMYK profile with A2B0/B2A0/A2B1/B2A1 over the same paper as the RGB printer.
Bytes cmykOutput();

// The monitor profile with a description of the given number of characters.
Bytes monitorWithDescription(std::size_t length);

// The monitor's matrix/TRC tags plus one table: a B2A0 alone, or a floating-point D2B0.
Bytes matrixWithPcsToDevice();
Bytes matrixWithFloatTable();

// Version 2 display-class RGB profile with the printer's tables and a D65 media white.
Bytes displayLutVersion2();

// Version 2 output-class matrix/TRC profile with the printer's paper as its media white.
Bytes outputMatrixVersion2();

// The RGB printer with its A2B0/B2A0 tables only.
Bytes printerPerceptualOnly();

// The CMYK printer without its B2A tables.
Bytes cmykWithoutPcsToDevice();

// Display-class grey profile with a gamma 2.2 curve.
Bytes grey();

// The printer model, in absolute colorimetric Lab (D50), for a device RGB value in 0-1.
Lab printerModelRgbToLab(double r, double g, double b);

// Paper white and the darkest ink the model reaches, in absolute colorimetric Lab.
Lab printerPaperWhite();
Lab printerBlack();

} // namespace IccTestProfiles

#endif // NATRON_TESTS_ICCTESTPROFILES_H
