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

#ifndef Engine_Nodes_Scene_USDWriteFiles_h
#define Engine_Nodes_Scene_USDWriteFiles_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <vector>

#include <QString>
#include <QStringList>

#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"

NATRON_NAMESPACE_ENTER

// Writing a scene to USD files, as USDWrite does, for any node that writes one.
namespace UsdExport {
// What a write did: why it failed, or the files it wrote and what it warns about.
struct ExportReport {
    // Empty when the write succeeded or was aborted.
    QString error;
    bool aborted = false;
    // One message per line of the writer's warning.
    QStringList warnings;
    // The files written, the output first, then the sidecars, in the order the write lays them out.
    std::vector<QString> files;
};

/**
 * @brief Writes scene, evaluated at settings.firstFrame, to the files planExport() lays it out
 * into with settings, with the time samples of [settings.firstFrame, settings.lastFrame]: bakes
 * the projections, exports the live textures when settings.exportLiveTextures is set, writes the
 * files weakest first, removes the stale sidecars of an earlier layered write and reloads the
 * layers already open on the files written. With settings.textureBake.enabled, bakes the
 * projections onto meshes with UVs of their own into the files it names first. False, with
 * report->error, when it cannot; a failure before the files are written leaves the earlier ones
 * whole. When aborted returns true before then it stops, false with report->aborted; once the
 * first file is written it finishes, as the files only make a scene together. aborted is called on
 * the calling thread, and during the texture bake from the bake's threads too. The caller checks
 * the USD runtime.
 **/
bool writeScene(const ScenePayload& scene,
                const ExportSettings& settings,
                ExportReport* report,
                const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief Writes layer, authored in memory, to settings.outputPath as writeScene() writes its
 * file: its asset paths relative to the file or absolute as settings.pathMode says, the live
 * textures of liveTextures it names exported beside it when settings.exportLiveTextures is set,
 * and the layers already open on the file reloaded. Edits layer. False, with report->error, when
 * it cannot; a failure before the file is written leaves the earlier one whole. The caller holds
 * no SceneWriteBarrier read scope and checks the USD runtime. Only settings.outputPath,
 * pathMode, exportLiveTextures and texturesDirectory are read.
 **/
bool writeLayer(const PXR_NS::SdfLayerRefPtr& layer,
                const LiveTextureSourceList& liveTextures,
                const ExportSettings& settings,
                ExportReport* report);

/**
 * @brief Fills settings->sessionLayerSamples for scene: each session layer the scene reaches,
 * through its layers' sublayers, references and payloads, that holds geometry varying with time,
 * served one frame at a time or copied over another range (GeoLayers::sampledLayer()), is sampled
 * at every frame of [settings->firstFrame, settings->lastFrame], at the scene's time codes.
 * False, with report->error, when a layer cannot be sampled, a geometry layer of one frame whose
 * node is gone included, or with report->aborted once aborted returns true. Renders the
 * geometry, so the calling thread must hold no ReadScope.
 **/
bool sampleSessionLayers(const ScenePayload& scene,
                         ExportSettings* settings,
                         ExportReport* report,
                         const std::function<bool()>& aborted = std::function<bool()>());
} // namespace UsdExport

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDWriteFiles_h
