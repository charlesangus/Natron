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

#ifndef Engine_ViewerMarkers_h
#define Engine_ViewerMarkers_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

// The markers a 3D view can draw over the geometry it shows, in the display bar's order.
enum ViewerMarkerEnum {
    eViewerMarkerPointMarkers = 0,
    eViewerMarkerPointNumbers,
    eViewerMarkerPointNormals,
    eViewerMarkerPointUVs,
    eViewerMarkerPointPositions,
    eViewerMarkerVertexMarkers,
    eViewerMarkerVertexNumbers,
    eViewerMarkerPrimitiveNumbers,
    eViewerMarkerPrimitiveNormals,
    eViewerMarkerHulls,
    eViewerMarkerTintBackfaces,
    eViewerMarkerCount
};

// Which of the components a marker is on are drawn: all, the selected ones, or those near the pointer.
enum ViewerMarkerVisibilityEnum {
    eViewerMarkerVisibilityAlways = 0,
    eViewerMarkerVisibilitySelectedOnly,
    eViewerMarkerVisibilityNearPointer,
};

/**
 * @brief The kinds of geometry that carry marker settings of their own: the viewed geometry, its
 * selected components, and template and ghost geometry.
 **/
enum ViewerMarkerCategoryEnum {
    eViewerMarkerCategoryDisplayed = 0,
    eViewerMarkerCategorySelected,
    eViewerMarkerCategoryTemplate,
    eViewerMarkerCategoryGhost,
    eViewerMarkerCategoryCount
};

// The marker sizes, each a knob of its own per category.
enum ViewerMarkerSizeEnum {
    eViewerMarkerSizePoint = 0,
    eViewerMarkerSizeLine,
    eViewerMarkerSizeNormalScale,
    eViewerMarkerSizeVectorScale,
    eViewerMarkerSizeLabel,
    eViewerMarkerSizeCount
};

// How far from the pointer, in logical pixels, a marker shown near the pointer reaches.
const double kViewerMarkerNearPointerRadius = 60.;

struct ViewerMarkerSettings {
    std::array<bool, eViewerMarkerCount> shown {};
    std::array<ViewerMarkerVisibilityEnum, eViewerMarkerCount> visibility {};
    // Multiplies the point markers' automatic world size.
    double pointSize = 1.;
    // Multiplies the guide lines' automatic world width.
    double lineSize = 1.;
    // The length, in scene units, a normal of length 1 is drawn at.
    double normalScale = 0.1;
    double vectorScale = 1.;
    // The height of number and coordinate labels, in pixels.
    int labelSize = 12;

    bool operator==(const ViewerMarkerSettings&) const = default;

    bool isShown(ViewerMarkerEnum marker) const
    {
        return shown[marker];
    }
};

struct ViewerMarkerOptions {
    std::array<ViewerMarkerSettings, eViewerMarkerCategoryCount> categories {};
    // Per category, whether it takes the Displayed category's settings; the Displayed entry is unused.
    std::array<bool, eViewerMarkerCategoryCount> useDisplayed { false, true, true, true };

    bool operator==(const ViewerMarkerOptions&) const = default;

    const ViewerMarkerSettings& resolved(ViewerMarkerCategoryEnum category) const
    {
        if ((category != eViewerMarkerCategoryDisplayed) && useDisplayed[category]) {
            return categories[eViewerMarkerCategoryDisplayed];
        }

        return categories[category];
    }
};

// The automatic diameters of point markers and lines, in logical pixels of the view.
const double kViewerMarkerPointPixels = 4.;
const double kViewerMarkerLinePixels = 1.5;

// The world-space widths a category's guides are drawn at, from the automatic ones: the automatic
// pixel sizes at the view's world size of a pixel.
inline float
viewerMarkerPointWidth(const ViewerMarkerSettings& settings,
                       float automatic,
                       bool highlighted)
{
    return float(automatic * settings.pointSize * (highlighted ? 2. : 1.));
}

inline float
viewerMarkerLineWidth(const ViewerMarkerSettings& settings,
                      float automatic,
                      bool highlighted)
{
    return float(automatic * settings.lineSize * (highlighted ? 2. : 1.));
}

// The script name of a marker's toggle in the Displayed category; the other categories append their suffix.
inline const char*
viewerMarkerName(ViewerMarkerEnum marker)
{
    static const char* const names[eViewerMarkerCount] = {
        "pointMarkers",
        "pointNumbers",
        "normals",
        "pointUVs",
        "pointPositions",
        "vertexMarkers",
        "vertexNumbers",
        "primitiveNumbers",
        "primitiveNormals",
        "hulls",
        "tintBackfaces",
    };

    return names[marker];
}

inline const char*
viewerMarkerSizeName(ViewerMarkerSizeEnum size)
{
    static const char* const names[eViewerMarkerSizeCount] = { "pointSize", "lineSize", "normalScale", "vectorScale", "labelSize" };

    return names[size];
}

inline const char*
viewerMarkerCategorySuffix(ViewerMarkerCategoryEnum category)
{
    static const char* const suffixes[eViewerMarkerCategoryCount] = { "", "Selected", "Template", "Ghost" };

    return suffixes[category];
}

inline std::string
viewerMarkerKnobName(ViewerMarkerEnum marker,
                     ViewerMarkerCategoryEnum category)
{
    return std::string(viewerMarkerName(marker)) + viewerMarkerCategorySuffix(category);
}

inline std::string
viewerMarkerVisibilityKnobName(ViewerMarkerEnum marker,
                               ViewerMarkerCategoryEnum category)
{
    return std::string(viewerMarkerName(marker)) + "Visibility" + viewerMarkerCategorySuffix(category);
}

inline std::string
viewerMarkerSizeKnobName(ViewerMarkerSizeEnum size,
                         ViewerMarkerCategoryEnum category)
{
    return std::string(viewerMarkerSizeName(size)) + viewerMarkerCategorySuffix(category);
}

// None for the Displayed category, which always uses its own.
inline std::string
viewerMarkerUseDisplayedKnobName(ViewerMarkerCategoryEnum category)
{
    return (category == eViewerMarkerCategoryDisplayed) ? std::string() : std::string("useDisplayedSettings") + viewerMarkerCategorySuffix(category);
}

#define kViewerParamMarkerCategory "markerCategory"

// Every knob the marker options are stored in, the category choice included.
inline std::vector<std::string>
viewerMarkerKnobNames()
{
    std::vector<std::string> names;
    for (int c = 0; c < eViewerMarkerCategoryCount; ++c) {
        const ViewerMarkerCategoryEnum category = ViewerMarkerCategoryEnum(c);
        for (int m = 0; m < eViewerMarkerCount; ++m) {
            names.push_back(viewerMarkerKnobName(ViewerMarkerEnum(m), category));
            names.push_back(viewerMarkerVisibilityKnobName(ViewerMarkerEnum(m), category));
        }
        for (int s = 0; s < eViewerMarkerSizeCount; ++s) {
            names.push_back(viewerMarkerSizeKnobName(ViewerMarkerSizeEnum(s), category));
        }
        if (category != eViewerMarkerCategoryDisplayed) {
            names.push_back(viewerMarkerUseDisplayedKnobName(category));
        }
    }
    names.push_back(kViewerParamMarkerCategory);

    return names;
}

NATRON_NAMESPACE_EXIT

#endif // Engine_ViewerMarkers_h
