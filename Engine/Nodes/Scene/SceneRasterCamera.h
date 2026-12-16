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

#ifndef Engine_Nodes_Scene_SceneRasterCamera_h
#define Engine_Nodes_Scene_SceneRasterCamera_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

// Free of USD headers, so that headers compiled under Python's limited API (node registration
// headers among them) can hold a camera.
namespace SceneRaster {
// A camera given by its pose and lens rather than by a prim, as the Viewer's own camera is.
struct ExplicitCamera {
    // Camera to world, row-major as a GfMatrix4d (translation in the last row); the camera looks
    // down its -Z with +Y up, as a UsdGeomCamera does. Any scale in it is ignored.
    double cameraToWorld[16] = { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1. };
    // Perspective: the height the view spans at distance 1 in front of the camera (2 * tan(fovY / 2)).
    // Orthographic: the height, in world units, the view spans.
    double viewHeight = 1.;
    // The view's width over its height; the buffers' size is taken as it is, with no fit applied.
    double aspect = 1.;
    bool orthographic = false;
    double nearClip = 0.1;
    double farClip = 10000.;
};
} // namespace SceneRaster

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneRasterCamera_h
