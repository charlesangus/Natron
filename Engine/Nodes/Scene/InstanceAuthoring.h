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

#ifndef Engine_Nodes_Scene_InstanceAuthoring_h
#define Engine_Nodes_Scene_InstanceAuthoring_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/InstanceSelector.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;

/**
 * @brief Removing single instances of a point instancer from a node's layer, over whatever the
 * node's input already removes. readRemoval() reads the input and authorRemovals() writes the
 * layer, so that what was read can be remembered and keyed on its digest between the two.
 **/
namespace InstanceAuthoring {
enum RemovalModeEnum {
    // Through the instancer's inactiveIds metadata, which cannot vary over time.
    eRemovalDeactivate = 0,
    // Through its invisibleIds attribute.
    eRemovalHide
};

// What to author on one instancer. It holds nothing of the stage it was read from.
struct Removal {
    PXR_NS::SdfPath instancer;
    RemovalModeEnum mode = eRemovalDeactivate;
    // The ids to remove, at any frame: sorted, each once. With none, nothing is authored.
    std::vector<std::int64_t> ids;
    // Hide only: the project frames to sample, empty to author a default.
    std::vector<double> frames;
    // Hide only: the input's invisibleIds and the ids to remove together, at each of frames or as
    // the default.
    // Consecutive equal values share their storage.
    std::vector<PXR_NS::VtInt64Array> invisibleIds;
    // Of everything above: all authorRemovals() depends on besides the edit's time codes.
    U64 digest = 0;
};

/**
 * @brief Reads from stage what removing ids, in any order, from the point instancer at path takes.
 *
 * frames are the project frames to sample when the instancer's invisibleIds, ids or
 * protoIndices vary over time. With only one frame, or when none varies, the removal is a default read at frames.front(), which
 * overrides every time sample of the input. frameToTime gives stage's time code at a frame.
 *
 * Returns false with *errorMessage set when path is not a point instancer or frames is empty, and
 * with it empty when aborted turned true.
 **/
bool readRemoval(const PXR_NS::UsdStageRefPtr& stage,
                 const PXR_NS::SdfPath& path,
                 RemovalModeEnum mode,
                 const std::vector<std::int64_t>& ids,
                 const std::vector<double>& frames,
                 const std::function<double(double)>& frameToTime,
                 const std::function<bool()>& aborted,
                 Removal* removal,
                 std::string* errorMessage);

/**
 * @brief readRemoval() for ids that differ from frame to frame (InstanceSelector::resolveOverTime(),
 * whose times are those of frames). Hide removes at each frame the ids of that frame. Deactivate
 * removes ids.all, since inactiveIds cannot vary, and needs no ids.perTime.
 **/
bool readRemovalOverTime(const PXR_NS::UsdStageRefPtr& stage,
                         const PXR_NS::SdfPath& path,
                         RemovalModeEnum mode,
                         const InstanceSelector::TimedIds& ids,
                         const std::vector<double>& frames,
                         const std::function<double(double)>& frameToTime,
                         const std::function<bool()>& aborted,
                         Removal* removal,
                         std::string* errorMessage);

/**
 * @brief Authors removals on edit.layer. An instancer is in removals at most once per mode, since
 * its ids of one mode are authored as one value.
 **/
bool authorRemovals(const SceneLayerEdit& edit,
                    const std::vector<Removal>& removals,
                    std::string* errorMessage);
} // namespace InstanceAuthoring

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_InstanceAuthoring_h
