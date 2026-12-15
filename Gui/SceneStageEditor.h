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

#ifndef Gui_SceneStageEditor_h
#define Gui_SceneStageEditor_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

class SceneStage;

/**
 * @brief Lines the view draws over what the stage renders, in world space, two points a line,
 * width device pixels wide. The stage's own curves are drawn one pixel wide whatever their
 * widths, so lines that must stand out over them are drawn here.
 **/
struct SceneOverlayLines {
    std::vector<std::array<float, 3>> points;
    std::array<float, 3> colour { 1.f, 1.f, 1.f };
    float width = 1.f;
};

/**
 * @brief What a viewer adds to the stage it composes a payload on: layers of its own on top of the
 * payload, and in-place edits of layers no other stage composes. SceneViewportRenderer calls all
 * three from its sync, on the thread syncing: stagedPayload() before it takes its stage lock,
 * hasPendingEdits() with the lock held shared, and editStage() with it held exclusively.
 **/
class SceneStageEditor {
public:
    virtual ~SceneStageEditor()
    {
    }

    // The stack the stage composes for @p payload: the payload itself when the editor adds nothing.
    virtual ScenePayload stagedPayload(const ScenePayload& payload) = 0;

    /**
     * @brief Edits the layers the editor owns in the stage synced to stagedPayload(). True if any
     * changed; *renderChanged tells whether any of that is what a final render shows, rather than
     * guide-purpose prims alone.
     **/
    virtual bool editStage(SceneStage& stage,
                           bool* renderChanged)
        = 0;

    // Whether editStage() would change anything now: the sync skips the exclusive lock otherwise.
    virtual bool hasPendingEdits() const = 0;

    // Whether what the editor adds is guide-purpose geometry the view must draw. Any thread.
    virtual bool showsGuidePurpose() const = 0;

    // The lines drawn over the stage as editStage() last left them; null for none. Any thread.
    virtual std::shared_ptr<const SceneOverlayLines> overlayLines() const
    {
        return std::shared_ptr<const SceneOverlayLines>();
    }

    /**
     * @brief The frame the stage's own geometry was evaluated at as editStage() last left it, and
     * when on the steady clock, in ns, editStage() first put that frame or an edit of it on the
     * stage. False when the editor stages no frame. Read under the lock editStage() runs under to
     * get the frame a render of the stage shows.
     **/
    virtual bool getStagedFrame(int* frame,
                                std::uint64_t* stagedAtNs) const
    {
        (void)frame;
        (void)stagedAtNs;

        return false;
    }
};

NATRON_NAMESPACE_EXIT

#endif // Gui_SceneStageEditor_h
