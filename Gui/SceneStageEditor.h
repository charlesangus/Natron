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
#include <string>
#include <vector>

#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

class GeoSceneIndex;
class SceneStage;
struct SceneDisplayOverrides;

namespace SceneGuides {
struct ServedVolume;
}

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
 * payload, and in-place edits of layers no other stage composes. SceneViewportRenderer calls them
 * from its sync, on the thread syncing: stagedPayload() and prepareEdits() before it takes its
 * stage lock, prepareSharedEdits() and hasPendingEdits() with the lock held shared,
 * editStage() with it held exclusively, and finishEdits() once that lock is released.
 *
 * The native geometry a payload carries is the editor's to show: through the scene index the
 * renderer hands it, which the renderer's Storm engine draws, or as a layer it stacks over the
 * payload when it has none.
 **/
class SceneStageEditor {
public:
    virtual ~SceneStageEditor()
    {
    }

    /**
     * @brief The stack the stage composes for @p payload: the payload itself when the editor adds
     * nothing. Sets *error when what the editor stacks could not be made, the stack it returns
     * then lacking it.
     **/
    virtual ScenePayload stagedPayload(const ScenePayload& payload,
                                       std::string* error)
        = 0;

    /**
     * @brief Edits the layers the editor owns in the stage synced to stagedPayload(). True if any
     * changed; *renderChanged tells whether any of that is what a final render shows, rather than
     * guide-purpose prims alone.
     **/
    virtual bool editStage(SceneStage& stage,
                           bool* renderChanged)
        = 0;

    /**
     * @brief Edits the scene index the editor serves geometry from, the stage lock held
     * exclusively, before the sync edits @p stage, which it must leave as it is. True if anything
     * changed; *renderChanged as for editStage(). The editStage() that follows leaves the scene
     * index as this left it. A sync skips both while Hydra has yet to be sent an edit of the
     * stage: a notice of the scene index has Hydra's filters read the stage's prims at the paths
     * it names, and those edits may have expired them.
     **/
    virtual bool editSceneIndex(SceneStage& stage,
                                bool* renderChanged)
    {
        (void)stage;
        if (renderChanged) {
            *renderChanged = false;
        }

        return false;
    }

    /**
     * @brief Works out ahead what editStage() would do, so that it holds the exclusive lock for
     * less time. Runs after stagedPayload(), on the thread syncing, with no stage lock held, so
     * paints, picks and renders go on meanwhile. Whatever it keeps, editStage() may use only while
     * it still applies, and the sync may skip editStage() altogether.
     **/
    virtual void prepareEdits()
    {
    }

    /**
     * @brief Reads ahead from @p stage what editStage() needs of it, so that the exclusive lock
     * is not held for it. Runs on the thread syncing, with the stage lock held shared, just
     * before hasPendingEdits(). What the sync itself then changes of the stage reaches only a
     * later call.
     **/
    virtual void prepareSharedEdits(const SceneStage& stage)
    {
        (void)stage;
    }

    /**
     * @brief Releases what editStage() last replaced, so that freeing it does not hold the
     * exclusive lock. Runs on the thread syncing, after the exclusive lock editStage() ran under
     * is released, with no stage lock held but still inside the sync's SceneWriteBarrier read
     * scope, so what it frees still delays a pending scene writer.
     **/
    virtual void finishEdits()
    {
    }

    // Whether editStage() would change anything now: the sync skips the exclusive lock otherwise.
    virtual bool hasPendingEdits() const = 0;

    /**
     * @brief The time code the view shows, for what the editor authors from time-varying data.
     * True when editStage() would author something else at it. Any thread.
     **/
    virtual bool setTimeCode(double timeCode)
    {
        (void)timeCode;

        return false;
    }

    // Whether what the editor adds is guide-purpose geometry the view must draw. Any thread.
    virtual bool showsGuidePurpose() const = 0;

    /**
     * @brief The scene index to serve native geometry from, null to stack it as a layer instead.
     * The caller keeps it alive until it sets another, and sets it with the stage lock held
     * exclusively, or before any sync; the next sync applies it.
     **/
    virtual void setGeometrySceneIndex(GeoSceneIndex* sceneIndex) = 0;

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

    /**
     * @brief The volumes the scene index serves, which no stage holds for the view to find their
     * guides on; null or empty for none. A new pointer each time they change. Any thread.
     **/
    virtual std::shared_ptr<const std::vector<SceneGuides::ServedVolume>> servedVolumes() const
    {
        return std::shared_ptr<const std::vector<SceneGuides::ServedVolume>>();
    }

    /**
     * @brief How the view's own draw shows the editor's gprims in colours of their own, by the
     * paths Hydra knows them by after the last editStage(); null for none. The same pointer while
     * they are unchanged. Any thread.
     **/
    virtual std::shared_ptr<const SceneDisplayOverrides> displayOverrides() const
    {
        return std::shared_ptr<const SceneDisplayOverrides>();
    }
};

NATRON_NAMESPACE_EXIT

#endif // Gui_SceneStageEditor_h
