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

#ifndef Engine_Nodes_Scene_SceneLensSource_h
#define Engine_Nodes_Scene_SceneLensSource_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Transform/LensModelParams.h"
#include "Engine/Nodes/Transform/LensModels.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ViewIdx.h"
#include "Global/GlobalDefines.h"

// Free of USD, so that an image node can take its lens model from a scene input.

NATRON_NAMESPACE_ENTER

class ScenePayload;

namespace SceneLensSource {
/// One value per LensModelParams::Param and dimension.
using ParamValues = std::array<std::array<double, 2>, LensModelParams::eParamCount>;

/// The menu ids of a lens menu's Default and None entries, which every lens menu starts with.
std::string defaultLensId();
std::string noneLensId();

/**
 * @brief Fills @p lens with a menu refresh's lens ids and labels, Default and None when it found
 * none, keeping a chosen lens the camera lacks with @p missingHint as its tooltip. Leaves a menu
 * that would not change alone, as repopulating it moves the node's hash. Main thread.
 **/
void applyLensMenu(const KnobChoicePtr& lens,
                   const std::vector<std::string>& ids,
                   const std::vector<std::string>& labels,
                   const std::string& missingHint);

/// The lens a camera of a scene input gives at one time, over one frame.
struct Resolved {
    enum Status {
        // model holds the lens; message may hold a warning that does not stop it.
        eStatusModel = 0,
        // Nothing distorts; message holds why, without what the caller then does.
        eStatusPassThrough,
        // The lens cannot be used; message holds the error.
        eStatusError,
        // The lens has maps and no model: maps holds them, and frame the region of the format the
        // lens spans.
        eStatusMaps
    };

    Status status = eStatusPassThrough;
    // With eStatusError and no message: the caller's render was aborted, which is no error of the
    // lens. Never cached, as the render replacing it resolves again.
    bool aborted = false;
    // Set with eStatusMaps. resolveInput() fills liveTextures and frame of maps; after
    // resolveScene() they are the caller's to fill.
    SceneLensMaps::Request maps;
    LensModels::Frame frame = LensModels::Frame();
    LensModels::ModelType type = LensModels::eModelNuke;
    // What model is built from, after the scene's intrinsics and reference size applied.
    ParamValues params {};
    LensModels::Model model = LensModels::Model();
    std::string message;
};

/// Models resolved for a node, keyed by what decides them.
class Cache {
public:
    bool find(U64 key, Resolved* resolved) const;
    void insert(U64 key, const Resolved& resolved);

private:
    mutable std::mutex _lock;
    std::map<U64, Resolved> _entries;
};

/**
 * @brief The lens lensId (a SceneLens menu id) names on the camera at cameraPath, or the first
 * camera when cameraPath is empty, in the scene sceneInput gives at time and view, over frame.
 * A missing input, scene or camera, the None choice, a camera with no lens, a lens that is gone
 * and a lens whose model is "none" all pass through. Any thread; evaluates the scene. aborted is
 * SceneQueryPool::borrow()'s: a render passes its own so that a stage build it waits for does not
 * hold its abort off.
 **/
Resolved resolveInput(const EffectInstancePtr& sceneInput,
                      double time,
                      ViewIdx view,
                      double framesPerSecond,
                      const std::string& cameraPath,
                      const std::string& lensId,
                      const LensModels::Frame& frame,
                      Cache* cache,
                      const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief resolveInput() on an evaluated @p scene. With @p fitMode a HydraRender::FitModeEnum, the
 * model's frame is the camera's aperture conformed to @p frame (the format) as a camera fits its
 * aperture to a format of another aspect; with -1 the frame is @p frame itself.
 **/
Resolved resolveScene(const ScenePayload& scene,
                      double time,
                      double framesPerSecond,
                      const std::string& cameraPath,
                      const std::string& lensId,
                      const LensModels::Frame& frame,
                      int fitMode,
                      Cache* cache,
                      const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief The context a menu refresh searches a scene input on, from the viewer's: what it loads
 * and the payloads on the way to cameraPath. Main thread.
 **/
SceneEvaluationContext menuContext(const SceneEvaluationContext& viewerContext,
                                   const std::string& cameraPath);

/// The camera menu, lens menu and lens values a menu refresh found.
struct MenuFound {
    std::vector<std::string> cameras;
    std::vector<std::string> lensIds;
    std::vector<std::string> lensLabels;
    // Whether the lens resolved to a model at the refresh's time; type and params are its values.
    bool resolved = false;
    LensModels::ModelType type = LensModels::eModelNuke;
    ParamValues params {};
};

/**
 * @brief The work of a menu refresh of a node reading a lens from input: lists the cameras, the
 * lenses of the camera at cameraPath (the first camera when empty) and the values of the lens
 * lensId names at time over frame. For SceneMenuRefresh::start().
 **/
SceneMenuRefresh::WorkFunc menuWork(const EffectInstanceWPtr& input,
                                    double time,
                                    double framesPerSecond,
                                    const SceneEvaluationContext& context,
                                    const std::string& cameraPath,
                                    const std::string& lensId,
                                    const LensModels::Frame& frame);

/// What a job menuWork() ran found.
MenuFound readMenuResult(const SceneMenuJob::Result& result);
} // namespace SceneLensSource

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneLensSource_h
