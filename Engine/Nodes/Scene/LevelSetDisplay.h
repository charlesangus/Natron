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

#ifndef Engine_Nodes_Scene_LevelSetDisplay_h
#define Engine_Nodes_Scene_LevelSetDisplay_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>

#include "Engine/Geo/GeoVDBDisplayMesh.h"
#include "Engine/Nodes/Scene/LevelSetFields.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Draws the USD volumes of a 3D view's stage whose fields are level sets as their
 * isosurfaces: an over in a layer of the view's own retypes each such volume to a mesh of the
 * zero isosurface of its fields, at the view's time. The prim's transform is left as it is, and
 * each field's mesh is mapped from its grid's world space through the field prim's transform
 * into the volume's, so it sits where the field does, wherever in the scene the field prim is.
 *
 * Grids are read and meshed on threads of their own, so edit() never waits on a file or a
 * mesher; it authors what is ready and asks for the rest, and the listener tells when another
 * edit() would author more. A volume waiting for new meshes keeps showing the ones it has, or
 * nothing when it has none yet. Each edit() asks for only what the stage shows at that time, so
 * the work a previous time or stage asked for is dropped. Volumes inside instances are not
 * drawn this way: an over cannot reach an instance proxy.
 *
 * prepare() finds the volumes, walking what changed of the stage, with the stage held for
 * reading only; edit() authors with it held exclusively, and walks nothing. prepare(), edit() and
 * hasPendingEdits() run on the thread syncing the view; setTimeCode() and setAdaptivity() on any.
 **/
class LevelSetDisplay {
public:
    LevelSetDisplay();
    ~LevelSetDisplay();

    LevelSetDisplay(const LevelSetDisplay&) = delete;
    LevelSetDisplay& operator=(const LevelSetDisplay&) = delete;

    /** @brief As geoVDBDisplayAdaptivity() takes it. */
    void setAdaptivity(double adaptivity);

    /**
     * @brief The time edit() reads the volumes at. True when a volume edit() found may change
     * with time and @p timeCode is not the one it was drawn at.
     **/
    bool setTimeCode(double timeCode);

    /**
     * @brief Called on a reading or meshing thread when edit() would author more: a grid read, a
     * mesh made, or the stage changed. It may not wait on the stage.
     **/
    void setListener(const std::function<void()>& listener);

    /** @brief Whether edit() would change anything now. */
    bool hasPendingEdits() const;

    /**
     * @brief Finds the volumes of @p stage that edit() may draw into @p layer: all of them the
     * first time, or for another stage or layer, then those under the prims resynced since.
     * Does nothing when @p layer is null or not in the local layer stack of @p stage. Reads the
     * stage only, so a shared lock on it is enough.
     **/
    void prepare(const PXR_NS::UsdStageRefPtr& stage,
                 const PXR_NS::SdfLayerHandle& layer);

    /**
     * @brief Authors in @p layer, a layer @p stage composes and that nothing else edits, the
     * meshes of the level-set volumes the last prepare() found, and removes those of volumes
     * gone, or those authored in another layer or for another stage. Until prepare() has found
     * the volumes of this stage and layer, authors none and asks the listener for another edit.
     * True if a layer changed; false, and nothing authored or forgotten, when @p layer is null
     * or not in the local layer stack of @p stage. Holds the stage as the caller's exclusive
     * lock on it lets it.
     **/
    bool edit(const PXR_NS::UsdStageRefPtr& stage,
              const PXR_NS::SdfLayerHandle& layer);

    /**
     * @brief Forgets the stage, the layer and what was authored in it, and drops the work asked
     * for. The grids and meshes stay cached for the next edit().
     **/
    void reset();

    /** @brief The volumes shown as their isosurface after the last edit(). */
    int getSurfaceCount() const;

    /** @brief The volumes waiting on a read or a mesh after the last edit(). */
    int getPendingCount() const;

    /** @brief No read and no mesh queued or in progress. */
    bool isIdle() const;

    LevelSetGridLoader& loader();

    GeoVDBDisplayMesher& mesher();

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_LevelSetDisplay_h
