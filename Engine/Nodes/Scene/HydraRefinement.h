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

#ifndef Engine_Nodes_Scene_HydraRefinement_h
#define Engine_Nodes_Scene_HydraRefinement_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Global/GlobalDefines.h"

// Free of USD, as the node headers that hold it are.

NATRON_NAMESPACE_ENTER

namespace HydraRender {
struct Request;
struct Result;
}
struct LiveTextureSource;
class MtlxColour;
class ScenePayload;

/**
 * @brief What an image node rendering a scene through HydraRender keeps across its renders for
 * progressive refinement: the sample counts of its last render, the engine losses of the frame it
 * refines, and Pause Refinement as last edited. MT-safe.
 **/
class HydraRefinement {
public:
    // The sample counts of the node's last render for a request that accepts refinement, -1 where
    // the renderer reported none.
    struct Progress {
        int samples = -1;
        int targetSamples = -1;
        bool partial = false;
    };

    Progress progress() const WARN_UNUSED_RETURN;

    void note(const HydraRender::Result& result);

    /**
     * @brief Makes *request one that refines: its refine key is that of renderHash, time, view,
     * mipmapLevel and, when not 0, region, and it refines unless the engine was lost twice on that
     * key. hold and sequence are the request's.
     **/
    void requestRefining(U64 renderHash,
                         double time,
                         int view,
                         unsigned int mipmapLevel,
                         U64 region,
                         bool hold,
                         U64 sequence,
                         HydraRender::Request* request);

    /**
     * @brief HydraRender::render() of *request, rendered again to its final samples without refining
     * when the engine refining it was lost a second time, which engineLossWarning() then reports
     * under renderHash.
     **/
    bool render(HydraRender::Request* request,
                U64 renderHash,
                HydraRender::Result* result,
                std::string* error) WARN_UNUSED_RETURN;

    // Notes the counts of a rendered request, and marks node refining in refinement when it
    // returned a partial pass.
    void finish(const HydraRender::Request& request,
                const HydraRender::Result& result,
                const AbortableRenderInfoPtr& refinement,
                const Node* node);

    // The warning a frame rendered to final after two engine losses left, until the render hash moves
    // from hash.
    std::string engineLossWarning(U64 hash) WARN_UNUSED_RETURN;

    // For the knob's change handler, on the main thread: Pause Refinement was set to paused.
    void notePauseEdited(bool paused);

    /**
     * @brief Whether Pause Refinement, whose value is knobValue, is on as last set. An edit made
     * while the node renders reaches the value other threads read only once no render is left, so
     * off the main thread the edit noted last wins.
     **/
    bool paused(bool knobValue) const WARN_UNUSED_RETURN;

private:
    // How many times in a row the engine refining the frame of refineKey was lost, this one counted
    // when lost is set.
    int engineLosses(std::uint64_t refineKey,
                     bool lost);

    mutable std::mutex _mutex;
    // Under _mutex: the counts progress() gives, the refine key whose engine losses are counted, and
    // the engine-loss warning with the render hash it stands for.
    Progress _progress;
    std::uint64_t _lostRefineKey = 0;
    int _engineLosses = 0;
    U64 _engineLossHash = 0;
    std::string _engineLossWarning;
    std::atomic<int> _pauseEdit { -1 };
};

namespace HydraRenderNode {
/**
 * @brief Renders the live textures of scene, and any extra ones, at time into their store, as
 * Hydra reads them from it and never renders them, and returns their URIs.
 **/
std::vector<std::string> prepareLiveTextures(const ScenePayload& scene,
                                             double time,
                                             const std::function<bool()>& aborted,
                                             const std::vector<LiveTextureSource>* extra = nullptr);

// Why one of the textures of uris could not reach the renderer for want of room in shared memory,
// or empty.
std::string liveTextureNoRoom(const std::vector<std::string>& uris);

// Whether the render under way is one a viewer waits for, rather than one for a file.
bool rendersForViewer(const EffectInstance& effect) WARN_UNUSED_RETURN;

// The colour the project's MaterialX constants are converted into: its OCIO config and working
// space.
std::shared_ptr<const MtlxColour> mtlxColour(const EffectInstance& effect) WARN_UNUSED_RETURN;

// Shows warning on effect, or clears its message when it is empty.
void showWarning(EffectInstance& effect,
                 const std::string& warning);

/**
 * @brief Shows on effect what a render that stands left to say: the delegate's errors, else the
 * setup's and the delegate's warnings, else what it rendered only approximately (info), with the
 * device it rendered on when it named one.
 **/
void showRenderMessages(EffectInstance& effect,
                        const std::string& setupWarning,
                        const std::string& resultWarning,
                        const std::string& info,
                        const std::string& errors,
                        const std::string& device);
} // namespace HydraRenderNode

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_HydraRefinement_h
