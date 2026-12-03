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

#include "Engine/Optics/FilmFormats.h"

namespace Natron {
namespace Optics {
    const std::vector<FilmFormat>&
    filmFormats()
    {
        static const std::vector<FilmFormat> formats = {
            { "custom", "Custom", 0., 0., std::string() },
            { "fullFrame32", "Full Frame 3:2", 36., 24., "https://www.wikipedia.org/wiki/Full_frame_(cinematography)" },
            { "fullFrame169", "Full Frame 16:9", 36., 20.25, "https://www.wikipedia.org/wiki/Full_frame_(cinematography)" },
            { "super353Perf", "Super 35 3-perf", 24.92, 13.87, "https://pub.smpte.org/doc/st59/19981001-pub/st0059-1998_stable2015.pdf" },
            { "super354Perf", "Super 35 4-perf", 24.92, 18.67, "https://pub.smpte.org/doc/st59/19981001-pub/st0059-1998_stable2015.pdf" },
            { "super35169", "Super 35 16:9", 24.92, 14.02, "https://pub.smpte.org/doc/st59/19981001-pub/st0059-1998_stable2015.pdf" },
            { "super16", "Super 16", 12.52, 7.41, "https://www.wikipedia.org/wiki/16mm" },
            { "apsc32", "APS-C 3:2", 23.6, 15.7, "https://en.wikipedia.org/wiki/Nikon_DX_format" },
            { "microFourThirds", "Micro Four Thirds", 17.3, 13., "https://www.dpreview.com/articles/microfourthirds/" },
            { "mediumFormat43", "Medium Format 4:3", 43.8, 32.9, "https://fujifilm-x.com/en-us/products/cameras/gfx100/specifications/" },
            { "alexa35OpenGate", "ARRI Alexa 35 Open Gate", 27.99, 19.22, "https://www.arri.com/alexa35" },
            { "alexaMiniLfOpenGate", "ARRI Alexa Mini LF Open Gate", 36.7, 25.54, "https://www.arri.com/alexaminilf" },
            { "alexa65OpenGate", "ARRI Alexa 65 Open Gate", 54.12, 25.58, "https://www.arrirental.com/alexa65" },
            { "redVRaptor8kVV", "RED V-Raptor 8K VV", 40.96, 21.6, "https://docs.red.com/955-0225/955-0225_V1.7+Rev-A+RED+PS,+V-RAPTOR+%5BX%5D+8K+VV+Operation+Guide+HTML/Content/C_TechSpecs/Specs_V-RAPTOR%20[X].htm" },
            { "venice28k6", "Sony Venice 2 8.6K", 35.9, 24., "https://pro.sony/en_AU/products/digital-cinema-cameras/venice2" },
            { "imax1570", "IMAX 15/70", 70.41, 51.61, "https://pub.smpte.org/latest/st417/st0417-2005_stable2015.pdf" }
        };

        return formats;
    }

    int
    defaultFilmFormatIndex()
    {
        return 1;
    }
} // namespace Optics
} // namespace Natron
