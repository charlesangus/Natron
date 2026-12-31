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

namespace RefGamutConvertFull {
using namespace dctl;
DCTL_COMBO_ENUMERATORS(ig, i_xyz, i_xyz_d65, i_ap0, i_ap1, i_p3d65, i_rec2020, i_rec709, i_awg3, i_awg4, i_rwg,
                       i_sgamut3, i_sgamut3cine, i_vgamut, i_bmdwg, i_egamut, i_egamut2, i_davinciwg)
DCTL_COMBO_ENUMERATORS(og, o_xyz, o_xyz_d65, o_ap0, o_ap1, o_p3d65, o_rec2020, o_rec709, o_awg3, o_awg4, o_rwg,
                       o_sgamut3, o_sgamut3cine, o_vgamut, o_bmdwg, o_egamut, o_egamut2, o_davinciwg)
#include "upstream/open-display-transform/utilities/GamutConvertFull.dctl"
} // namespace RefGamutConvertFull

namespace dctl {

const DctlProgram&
gamutConvertFullProgram()
{
    using namespace RefGamutConvertFull;
    const std::vector<std::string> igEntries = splitEnumeratorSpelling(igDctlComboSpelling_);
    const std::vector<std::string> ogEntries = splitEnumeratorSpelling(ogDctlComboSpelling_);
    const int igCount = static_cast<int>(igEntries.size());
    const int ogCount = static_cast<int>(ogEntries.size());
    static const DctlProgram program("GamutConvertFull",
                                     dctlTranslationUnitParams(),
                                     &RefGamutConvertFull::transform,
                                     { { "ig", igEntries }, { "og", ogEntries } },
                                     [igCount, ogCount] {
                                         if (ig < 0 || ig >= igCount || og < 0 || og >= ogCount) {
                                             return false;
                                         }
                                         return !((ig == i_xyz && og == o_xyz_d65) || (ig == i_xyz_d65 && og == o_xyz));
                                     });
    return program;
}

} // namespace dctl
