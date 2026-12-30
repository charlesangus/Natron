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

#ifndef Engine_ViewerVisualisers_h
#define Engine_ViewerVisualisers_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "Engine/ViewerMarkers.h"

NATRON_NAMESPACE_ENTER

enum GeoVisualiserTypeEnum {
    eGeoVisualiserColour = 0,
    eGeoVisualiserMarker,
};

// Which of the geometry's attribute classes the attribute is read from; Auto takes the first class that has it.
enum GeoVisualiserClassEnum {
    eGeoVisualiserClassAuto = 0,
    eGeoVisualiserClassPoint,
    eGeoVisualiserClassVertex,
    eGeoVisualiserClassPrimitive,
    eGeoVisualiserClassDetail,
};

enum GeoVisualiserColourModeEnum {
    eGeoVisualiserColourRamped = 0,
    eGeoVisualiserColourAsIs,
};

enum GeoVisualiserRangeModeEnum {
    eGeoVisualiserRangeAuto = 0,
    eGeoVisualiserRangeMinMax,
    eGeoVisualiserRangeCenterWidth,
};

// What happens to a value outside the range.
enum GeoVisualiserOutsideEnum {
    eGeoVisualiserOutsideClamp = 0,
    eGeoVisualiserOutsideRollCyclically,
    eGeoVisualiserOutsideBlackOut,
};

// How a vector attribute becomes the one number a ramp maps.
enum GeoVisualiserReductionEnum {
    eGeoVisualiserReductionLength = 0,
    eGeoVisualiserReductionComponentX,
    eGeoVisualiserReductionComponentY,
    eGeoVisualiserReductionComponentZ,
    eGeoVisualiserReductionComponentSum,
};

enum GeoVisualiserRampEnum {
    eGeoVisualiserRampInfraRed = 0,
    eGeoVisualiserRampViridis,
    eGeoVisualiserRampGrey,
    eGeoVisualiserRampBlueWhiteRed,
};

enum GeoVisualiserMarkerStyleEnum {
    eGeoVisualiserMarkerText = 0,
    eGeoVisualiserMarkerVector,
};

enum GeoVisualiserVectorColourEnum {
    eGeoVisualiserVectorColourFixed = 0,
    eGeoVisualiserVectorColourRampedLength,
};

struct GeoVisualiser {
    std::string name;
    bool active = true;
    GeoVisualiserTypeEnum type = eGeoVisualiserColour;
    std::string attribute;
    GeoVisualiserClassEnum attributeClass = eGeoVisualiserClassAuto;

    // Colour visualisers.
    GeoVisualiserColourModeEnum colourMode = eGeoVisualiserColourRamped;
    GeoVisualiserRangeModeEnum rangeMode = eGeoVisualiserRangeAuto;
    double rangeMin = 0.;
    double rangeMax = 1.;
    double rangeCentre = 0.5;
    double rangeWidth = 1.;
    GeoVisualiserOutsideEnum outside = eGeoVisualiserOutsideClamp;
    GeoVisualiserReductionEnum reduction = eGeoVisualiserReductionLength;
    GeoVisualiserRampEnum ramp = eGeoVisualiserRampInfraRed;

    // Marker visualisers.
    GeoVisualiserMarkerStyleEnum markerStyle = eGeoVisualiserMarkerText;
    GeoVisualiserVectorColourEnum vectorColour = eGeoVisualiserVectorColourFixed;
    std::array<float, 3> fixedColour = { 1.f, 1.f, 1.f };
    ViewerMarkerVisibilityEnum visibility = eViewerMarkerVisibilityAlways;

    bool operator==(const GeoVisualiser&) const = default;
};

// The visualisers as the JSON array the viewer's `visualisers` knob holds.
std::string geoVisualisersToJson(const std::vector<GeoVisualiser>& visualisers);

// Unknown fields are ignored and missing or malformed ones take their defaults; text that is not a
// JSON array gives an empty list.
std::vector<GeoVisualiser> geoVisualisersFromJson(const std::string& json);

// The first active Colour visualiser, the only one that paints surfaces.
std::optional<GeoVisualiser> firstActiveColourVisualiser(const std::vector<GeoVisualiser>& visualisers);

NATRON_NAMESPACE_EXIT

#endif // Engine_ViewerVisualisers_h
