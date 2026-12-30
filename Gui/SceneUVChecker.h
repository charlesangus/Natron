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

#ifndef Gui_SceneUVChecker_h
#define Gui_SceneUVChecker_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <vector>

#include <QtGui/QImage>

#include "Engine/Geo/GeoUVView.h"

NATRON_NAMESPACE_ENTER

// The pixels a side of each checker tile's image.
const int kSceneUVCheckerSize = 1024;

// The checker's opacity until the user sets another. High enough that the cell labels and the
// tile number read at a glance, low enough that what lies under the checker still shows.
const double kSceneUVCheckerOpacity = 0.7;

/**
 * @brief The UDIM tiles @p spans touch that a <UDIM> texture can name, 1001 to 1100 (u and v
 * tiles 0 to 9), ascending. Storm finds no tile outside that range.
 **/
std::vector<int> sceneUVCheckerTiles(const std::vector<GeoUDIMSpan>& spans);

/**
 * @brief The checker of UDIM tile @p tile, @p size pixels a side, top row at v = 1: ten by ten
 * cells of soft contrast, pale over mid grey, each labelled with its column letter and row number
 * counted from the bottom, muted amber centre lines, muted red corner markers, a thick arrow
 * toward +V and a thin one toward +U from near the bottom left, and the tile number large in the
 * middle. The light cells take a pale hue of the tile's own, so that tiles are told apart zoomed out.
 **/
QImage sceneUVCheckerImage(int tile,
                           int size);

/**
 * @brief What sceneUVWriteChecker() made: the texture path Storm reads, with <UDIM> standing for
 * the tile number and only the tiles asked for found under it, empty when it could not be
 * written. The UV view draws its own images of the tiles, at the size they show at.
 **/
struct SceneUVCheckerImages {
    std::vector<int> tiles;
    std::string texture;
};

/**
 * @brief Draws into the cache directory each tile of @p tiles not drawn there before, and names
 * them together under a path of their own: a texture whose tiles grew must have a new path, as
 * Storm looks for the tiles once per path. For a pool thread.
 **/
SceneUVCheckerImages sceneUVWriteChecker(const std::vector<int>& tiles);

NATRON_NAMESPACE_EXIT

#endif // Gui_SceneUVChecker_h
