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

#ifndef Gui_GeoDragPreview_h
#define Gui_GeoDragPreview_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

/** @brief Whether a geometry handle drag previews the served geometry, or the first reason it can't. */
enum GeoDragPreviewEnum {
    eGeoDragPreviewYes = 0,
    // The view draws with another delegate than Storm, or Storm reads the geometry from a layer
    // rather than from the native scene index.
    eGeoDragPreviewNotStorm,
    // The view shows another node's output than the one whose handle is dragged.
    eGeoDragPreviewNotViewed,
    // The drag creates its node on release, so nothing served yet belongs to it.
    eGeoDragPreviewCreates,
    // Component handles move part of the geometry, which one transform can't show.
    eGeoDragPreviewComponents,
    // The served geometry is not yet the cook of the values the drag starts from.
    eGeoDragPreviewNotSynced,
    // The node has no single transform taking its output to the dragged one.
    eGeoDragPreviewNodeRefuses,
};

/**
 * @brief What decides whether a drag previews. The nodes are compared by address only, and a null
 * viewed node is never the handle's.
 **/
struct GeoDragPreviewInputs {
    bool stormFromIndex = false;
    const void* viewedNode = nullptr;
    const void* handleNode = nullptr;
    bool createsOnRelease = false;
    bool componentHandles = false;
    bool synced = false;
    bool nodeAnswers = false;
};

/** @brief eGeoDragPreviewYes when every input allows it, else the first reason, in enum order. */
GeoDragPreviewEnum geoDragPreviewEligibility(const GeoDragPreviewInputs& inputs);

/** @brief A short stable name for @p reason, for logs and scripts: "yes", "not-storm", and so on. */
const char* geoDragPreviewReasonName(GeoDragPreviewEnum reason);

NATRON_NAMESPACE_EXIT

#endif // Gui_GeoDragPreview_h
