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

#ifndef Engine_Nodes_Scene_TexturePaintBasePrivate_h
#define Engine_Nodes_Scene_TexturePaintBasePrivate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/TexturePaintBase.h"
#include "Engine/Nodes/Scene/USDTexturePaintBaker.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ScenePayload.h"

// Shared by the texture paint nodes' sources only: it brings in USD, which TexturePaintBase.h must not.

NATRON_NAMESPACE_ENTER

// The input scene as a composed stage, held for as long as this is.
struct TexturePaintInputScene {
    ScenePayload scene;
    SceneQueryPool::Lease lease;
    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default();
};

struct TexturePaintMeshes {
    std::vector<PXR_NS::SdfPath> paths;
};

namespace TexturePaintShared {
/**
 * The purposes, UDIM tiles and first and last frames a bake record names, and whether it was
 * baked in Paint Only: "count;purposes;tiles;first,last", followed by ";paint" for Paint Only.
 **/
void parseBakeRecord(const std::string& record,
                     std::vector<std::string>* purposes,
                     std::vector<int>* tiles,
                     std::pair<int, int>* frames = 0,
                     bool* paintOnly = 0);

// The record of one more bake than previous, of purposes and tiles.
std::string nextBakeRecord(const std::string& previous,
                           const QStringList& purposes,
                           const QStringList& tiles,
                           int firstFrame,
                           int lastFrame,
                           bool paintOnly = false);

// Changes whenever the file at path is written, replaced or deleted.
std::int64_t fileStamp(const std::string& path);

// pattern with its frame tokens set to frame; pattern itself when it cannot be parsed.
std::string expandFrame(const std::string& pattern,
                        const std::vector<std::string>& views,
                        int frame);

// The effect alone does not keep its node, and the node's teardown expects the main thread: both
// stay alive until the baker releases them there.
bool holdForBake(const std::shared_ptr<TexturePaintBase>& self, USDTexturePaintBaker::Context& context);

// Tells the baker's progress and cancellation to the worker bodies, which know neither the baker nor Qt signals.
template <typename Control>
Control
makeControl(USDTexturePaintBaker::Context& context)
{
    Control control;

    control.cancelled = [&context]() -> bool {
        return context.cancelled();
    };
    control.progress = [&context](double fraction, const QString& label) {
        context.progress(fraction, label);
    };

    return control;
}
} // namespace TexturePaintShared

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_TexturePaintBasePrivate_h
