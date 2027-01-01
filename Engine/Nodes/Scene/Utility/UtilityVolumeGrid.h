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

#ifndef Engine_Nodes_Scene_Utility_UtilityVolumeGrid_h
#define Engine_Nodes_Scene_Utility_UtilityVolumeGrid_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <pxr/base/gf/range3d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/tf/token.h>
#include <pxr/usd/sdf/path.h>

#include "Global/Macros.h"

#include "Engine/FileStampRegistry.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"

NATRON_NAMESPACE_ENTER

class NanoVdbGrid;

/**
 * @brief One field's grid, read from its OpenVDB file and converted to a float NanoVDB grid that the CPU reads in
 * place and the GPU reads once uploaded. Its space is the file's: the volume's placements go on top. Immutable.
 **/
struct UtilityVolumeGrid {
    std::string filePath;
    std::string gridName;
    std::shared_ptr<const NanoVdbGrid> nano;
    // Around the active voxels' extents; empty for a grid with none.
    PXR_NS::GfRange3d bounds;
    PXR_NS::GfVec3d voxelSize = PXR_NS::GfVec3d(0.);

    std::uint64_t byteSize() const;
    // The value of the voxel holding point, the background outside the active voxels.
    float valueAt(const PXR_NS::GfVec3d& point) const;
};

typedef std::shared_ptr<const UtilityVolumeGrid> UtilityVolumeGridConstPtr;

// The grids of one volume's bindings that could be read.
struct UtilityVolumeGridSet {
    // By binding name, field:density under density.
    std::map<PXR_NS::TfToken, UtilityVolumeGridConstPtr> grids;
    std::uint64_t byteSize = 0;
    // True when the grids were read but left out to keep the frame within its budget; grids is then empty.
    bool overBudget = false;

    UtilityVolumeGridConstPtr find(const PXR_NS::TfToken& binding) const;
};

typedef std::map<UtilityScene::VolumeId, std::shared_ptr<const UtilityVolumeGridSet>> UtilityVolumeGridMap;

/**
 * @brief The grids the scene's volumes read, each read the first time a frame needs it and then held until its
 * field prim names another file, grid or index, or the file on disk changes size, modification time or inode. A
 * field that could not be read is kept as a problem rather than read again every frame. Grids read by several
 * scenes are shared between them while any holds them. MT-safe.
 **/
class UtilityVolumeGridPool {
public:
    // Whether a frame reads a volume's binding; an empty filter reads every binding.
    typedef std::function<bool(const UtilityScene::Volume& volume, const PXR_NS::TfToken& binding)> BindingFilter;

    UtilityVolumeGridPool();
    ~UtilityVolumeGridPool();

    UtilityVolumeGridPool(const UtilityVolumeGridPool&) = delete;
    UtilityVolumeGridPool& operator=(const UtilityVolumeGridPool&) = delete;

    /**
     * @brief The grids of every volume snapshot places, in *grids by volume, reading those not yet held, and
     * dropping those of fields that are gone. Only OpenVDB fields are read, and of those only float, double and
     * half grids that are not level sets; each other is a problem. With budget above 0, the volumes' grids, taken
     * in volume order, must fit within budget bytes together, and a volume whose grids do not is left out whole,
     * marked overBudget and named by problems(); 0 sets no limit. Stop is asked before and after each grid read
     * and conversion: false when it ended the pass, *grids then holding the volumes done.
     **/
    bool prepare(const UtilityScene::Snapshot& snapshot,
                 std::uint64_t budget,
                 const std::atomic<bool>* stop,
                 UtilityVolumeGridMap* grids,
                 const BindingFilter& filter = BindingFilter());

    /**
     * @brief DelegateSupport::volumeWarningText()'s lines for what the last prepare() could not read and the
     * volumes it left out for the budget. A missing file, a file that cannot be listed and a grid missing from
     * its file are left to volumeWarningText() itself, which finds them on the stage.
     **/
    std::vector<std::string> problems() const;

    // The grids read from files so far, whether held since or not.
    std::size_t readCount() const;

private:
    enum class Problem {
        None,
        // Found on the stage too, so volumeWarningText() names it.
        Listed,
        Unreadable,
        WrongType,
    };

    struct Entry {
        std::string filePath;
        PXR_NS::TfToken fieldName;
        int fieldIndex = 0;
        FileIdentity identity;
        UtilityVolumeGridConstPtr grid;
        Problem problem = Problem::None;
        // What follows the field's label in its line.
        std::string problemDetail;
    };

    bool load(const UtilityScene::Field& field,
              const FileIdentity& identity,
              const std::atomic<bool>* stop,
              Entry* entry);

    mutable std::mutex _mutex;
    std::map<PXR_NS::SdfPath, Entry> _fields;
    std::vector<std::string> _unreadable;
    std::vector<std::string> _wrongType;
    std::vector<std::string> _overBudget;
    std::atomic<std::size_t> _reads { 0 };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityVolumeGrid_h
