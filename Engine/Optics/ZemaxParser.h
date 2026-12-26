/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#ifndef NATRON_ENGINE_OPTICS_ZEMAXPARSER_H
#define NATRON_ENGINE_OPTICS_ZEMAXPARSER_H

/*
 * Zemax sequential lens files (.zmx), ported from realflare
 * (https://github.com/beatreichenbach/realflare v1.0.3,
 * flare/adapters/database/parsers/zemax.py, GPL-3.0-or-later); this port is GPL-3.0-or-later.
 *
 * Read: UNIT (MM, CM, IN or METER; lengths are converted to mm), NAME, NOTE and FNUM, and per
 * surface TYPE (STANDARD, EVENASPH, XASPHERE, XOSPHERE, BICONICX, TOROIDAL and the custom STOP,
 * CYLINDER_X, CYLINDER_Y),
 * STOP, CURV, DISZ, GLAS ("<name> <a> <b> nd Vd ...", Vd defaulting to 60, or a bare name looked up
 * in GlassCatalogue::shared() under any vendor), DIAM (the clear
 * semi-diameter, required above 0 on the stop), CONI, PARM n (the coefficient of r^2n on EVENASPH;
 * on BICONICX PARM 1 is the x radius, 0 for flat, and PARM 2 the x conic, CURV and CONI being the
 * y-z section's; on TOROIDAL PARM 1 is the radius of rotation, 0 for infinite, and PARM n from 2 the
 * coefficient of y^(2n-2))
 * and XDAT (1: the term count, 2: the normalisation radius, 3 onwards: the coefficients of rho^2,
 * rho^4, ... for XASPHERE and of rho, rho^2, ... for XOSPHERE), with no limit on the term count. An
 * XASPHERE with nonzero PARM coefficients reads them as EVENASPH does and must have no nonzero XDAT
 * coefficients. Numbers must be finite; only DISZ may be
 * INFINITY. Surface 0, the object, and any surface spaced at infinity are dropped; a last surface
 * that is a glass-free plane is the image plane and sets Prescription::imageDistance. So is a curved
 * last surface with air on both sides and no spacing, taken flat at its vertex. Any other last surface
 * belongs to the lens, and its spacing is the image distance. A surface without CURV is a plane. Files
 * may be UTF-8 or UTF-16.
 */

#include <string>

#include "Engine/Optics/Prescription.h"

namespace Natron {
namespace Optics {

    // bytes is the file's raw content. False with *error set when the file cannot be read as a lens.
    bool parseZemax(const std::string& bytes, Prescription* out, LensFileError* error);

    // Reads a .zmx or .dat file, chosen by extension. The prescription's id is the file stem, and its
    // name too when the file names none.
    bool loadLensFile(const std::string& path, Prescription* out, LensFileError* error);

} // namespace Optics
} // namespace Natron

#endif // NATRON_ENGINE_OPTICS_ZEMAXPARSER_H
