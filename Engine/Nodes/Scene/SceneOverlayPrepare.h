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

#ifndef Engine_Nodes_Scene_SceneOverlayPrepare_h
#define Engine_Nodes_Scene_SceneOverlayPrepare_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/OverlayPath.h"
#include "Engine/OverlayPointMap.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

// Kept free of OpenUSD so that GUI sources built with Py_LIMITED_API can ask for a prepared path.
namespace SceneOverlayMaps {
/**
 * @brief route prepared for view: its 2D parts, the binding of its consumer's input on its scene
 * and the hierarchies the legs map through, which are built on worker threads. Pending legs stand
 * for those still building; the consumer and the render emit overlayMapChanged once they are
 * built. A path that is settled is kept for preparedIfReady(). Evaluates the scene, so never on
 * the GUI thread. Null with *error set when the route cannot map (a node gone, no binding).
 **/
OverlayPointMap::PreparedSurfacePathConstPtr prepare(const OverlaySurfaceRoute& route,
                                                     ViewIdx view,
                                                     std::string* error);

// The path last prepared for route and view while no node on it changed, or null. Never waits.
OverlayPointMap::PreparedSurfacePathConstPtr preparedIfReady(const OverlaySurfaceRoute& route,
                                                             ViewIdx view);

/**
 * @brief prepare() on the pool unless a thread prepares route already; the consumer and the
 * render emit overlayMapChanged when it is done.
 **/
void prepareInBackground(const OverlaySurfaceRoute& route,
                         ViewIdx view);

// Drops every kept path.
void clear();
} // namespace SceneOverlayMaps

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneOverlayPrepare_h
