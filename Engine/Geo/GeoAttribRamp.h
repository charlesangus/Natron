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

#ifndef Engine_Geo_GeoAttribRamp_h
#define Engine_Geo_GeoAttribRamp_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>
#include <vector>

#include "Engine/GeoDetail.h"
#include "Engine/ViewerVisualisers.h"

NATRON_NAMESPACE_ENTER

using GeoColour3 = std::array<float, 3>;

struct GeoAttribRampResult {
    // One colour per live element of `elementClass`, in dense element order. Empty when `error` is set.
    std::vector<GeoColour3> colours;
    std::string error;
    GeoAttribClassEnum elementClass = eGeoAttribClassPoint;
    // The range the colours were mapped with; only meaningful when `hasRange`.
    bool hasRange = false;
    double rangeMin = 0.;
    double rangeMax = 1.;

    bool ok() const
    {
        return error.empty();
    }
};

/** @brief The ramp's colour at @p t, linearly interpolated between its keys; @p t is clamped to [0, 1]. */
GeoColour3 geoVisualiserRampColour(GeoVisualiserRampEnum ramp, double t);

/**
 * @brief One colour per element of the visualiser's attribute. Auto resolves to the first class that has
 * the attribute (point, vertex, primitive, detail). Ramped mode maps the attribute to the ramp: vectors
 * are reduced to one number, integers are read as floats, and a zero-width range maps everything to the
 * ramp's middle. As Is copies 3-component attributes as colours and shows 1-component ones as grey.
 * A missing, string, dict or array attribute sets `error` and returns no colours.
 **/
GeoAttribRampResult geoAttribRamp(const GeoDetail& detail, const GeoVisualiser& visualiser);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoAttribRamp_h
