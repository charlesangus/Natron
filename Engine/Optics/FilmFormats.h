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

#ifndef NATRON_ENGINE_OPTICS_FILMFORMATS_H
#define NATRON_ENGINE_OPTICS_FILMFORMATS_H

#include <string>
#include <vector>

namespace Natron {
namespace Optics {
    /*
     * A film or sensor format. The first entry is Custom, which has no size of its own: the
     * Film Back Width the user types is used. Widths and heights are the published active
     * image area in millimetres; `source` is the page the values come from.
     */
    struct FilmFormat {
        std::string id;
        std::string label;
        double widthMm;
        double heightMm;
        std::string source;
    };

    // The formats in menu order; index 0 is Custom and the default (index 1) is Full Frame 3:2.
    const std::vector<FilmFormat>& filmFormats();

    // The index of the Full Frame 3:2 entry.
    int defaultFilmFormatIndex();
} // namespace Optics
} // namespace Natron

#endif // NATRON_ENGINE_OPTICS_FILMFORMATS_H
