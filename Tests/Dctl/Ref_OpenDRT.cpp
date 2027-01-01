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

#include <stdexcept>
#include <string>

#include "OpenDRTReference.h"

namespace RefOpenDRT {
using namespace dctl;
DCTL_COMBO_ENUMERATORS(in_gamut, i_xyz, i_ap0, i_ap1, i_p3d65, i_rec2020, i_rec709, i_awg3, i_awg4, i_rwg, i_sgamut3,
                       i_sgamut3cine, i_vgamut, i_egamut, i_egamut2, i_davinciwg)
DCTL_COMBO_ENUMERATORS(in_oetf, ioetf_linear, ioetf_davinci_intermediate, ioetf_filmlight_tlog, ioetf_acescct,
                       ioetf_arri_logc3, ioetf_arri_logc4, ioetf_redlog3g10, ioetf_panasonic_vlog, ioetf_sony_slog3,
                       ioetf_fuji_flog)
DCTL_COMBO_ENUMERATORS(look_preset, look0, look1, look2, look3, look4, look5, look6)
DCTL_COMBO_ENUMERATORS(tonescale_preset, tsprst0, tsprst1, tsprst2, tsprst3, tsprst4, tsprst5, tsprst6, tsprst7,
                       tsprst8, tsprst9, tsprst10, tsprst11, tsprst12, tsprst13)
DCTL_COMBO_ENUMERATORS(_cwp, _cwp0, _cwp1, _cwp2, _cwp3, _cwp4, _cwp5, _cwp6)
DCTL_COMBO_ENUMERATORS(display_encoding_preset, rec1886, srgb, displayp3, p3d60, p3dci, xyz, rec2100pq, rec2100hlg,
                       dolbypq)
#include "upstream/open-display-transform/display-transforms/opendrt/OpenDRT.dctl"

#include "OpenDRTReferenceExports.inc"
} // namespace RefOpenDRT

namespace dctl {

namespace {

    int
    comboCount(const char* spelling)
    {
        return static_cast<int>(splitEnumeratorSpelling(spelling).size());
    }

    bool
    inRange(int value, int count)
    {
        return value >= 0 && value < count;
    }

} // namespace

const DctlProgram&
openDrtProgram()
{
    using namespace RefOpenDRT;
    const int gamuts = comboCount(in_gamutDctlComboSpelling_);
    const int oetfs = comboCount(in_oetfDctlComboSpelling_);
    const int looksWithBase = comboCount(look_presetDctlComboSpelling_) + 1;
    const int tonescales = comboCount(tonescale_presetDctlComboSpelling_);
    const int whites = comboCount(_cwpDctlComboSpelling_);
    const int encodings = comboCount(display_encoding_presetDctlComboSpelling_);
    static const DctlProgram program(
        "OpenDRT",
        dctlTranslationUnitParams(),
        &RefOpenDRT::transform,
        { { "in_gamut", splitEnumeratorSpelling(in_gamutDctlComboSpelling_) },
          { "in_oetf", splitEnumeratorSpelling(in_oetfDctlComboSpelling_) },
          { "look_preset", splitEnumeratorSpelling(look_presetDctlComboSpelling_) },
          { "tonescale_preset", splitEnumeratorSpelling(tonescale_presetDctlComboSpelling_) },
          { "_cwp", splitEnumeratorSpelling(_cwpDctlComboSpelling_) },
          { "display_encoding_preset", splitEnumeratorSpelling(display_encoding_presetDctlComboSpelling_) } },
        [=] {
            return inRange(in_gamut, gamuts) && inRange(in_oetf, oetfs) && inRange(look_preset, looksWithBase) && inRange(tonescale_preset, tonescales) && inRange(_cwp, whites) && inRange(display_encoding_preset, encodings);
        });
    return program;
}

const OpenDrtHelpers&
openDrtHelpers()
{
    return RefOpenDRT::openDrtExportedHelpers();
}

} // namespace dctl
