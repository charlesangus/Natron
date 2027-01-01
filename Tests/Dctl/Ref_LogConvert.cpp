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

#include "OdtUtilitiesReference.h"

namespace RefLogConvert {
using namespace dctl;
DCTL_COMBO_ENUMERATORS(curve, acescc, acescct, arri_logc3, arri_logc4, blackmagic_filmgen5, canon_clog2, canon_clog3,
                       dji_dlog, fujifilm_flog, fujifilm_flog2, gopro_protune, leica_llog, nikon_nlog, panasonic_vlog,
                       red_log3g10, sony_slog2, sony_slog3, davinci_intermediate, filmlight_tlog, kodak_cineon)
#include "upstream/open-display-transform/utilities/LogConvert.dctl"
} // namespace RefLogConvert

namespace dctl {

const DctlProgram&
logConvertProgram()
{
    using namespace RefLogConvert;
    static const DctlProgram program("LogConvert",
                                     dctlTranslationUnitParams(),
                                     &RefLogConvert::transform,
                                     { { "curve", splitEnumeratorSpelling(curveDctlComboSpelling_) } });
    return program;
}

} // namespace dctl
