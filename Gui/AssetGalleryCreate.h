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
#ifndef Gui_AssetGalleryCreate_h
#define Gui_AssetGalleryCreate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <optional>
#include <vector>

#include <QtCore/QPointF>
#include <QtCore/QStringList>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

namespace AssetGalleryCreate {

/**
 * @brief Creates one USDReference per asset path in graph's group, as one undo step, and returns
 * the nodes created.
 *
 * Each node keeps its class-based name and shows the asset's name in its label. Its prim path is
 * /<AssetGalleryScan::nodeNameForAsset()>, numbered when already taken in the group, and its File
 * is the path as AssetGalleryScan::fileKnobValue() spells it. With scenePos the nodes are placed
 * there unconnected, side by side. Without it the first node
 * auto-connects to the graph's selection like a node created from the toolbar, and each other node
 * is placed beside it and connected to the same selected node on the same side, so the nodes are
 * not chained; the created nodes end up selected.
 */
std::vector<NodePtr> createReferences(Gui* gui,
                                      const QStringList& paths,
                                      NodeGraph* graph,
                                      const std::optional<QPointF>& scenePos);

} // namespace AssetGalleryCreate

NATRON_NAMESPACE_EXIT

#endif // Gui_AssetGalleryCreate_h
