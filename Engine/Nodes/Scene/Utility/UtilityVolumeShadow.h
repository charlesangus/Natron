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

#ifndef Engine_Nodes_Scene_Utility_UtilityVolumeShadow_h
#define Engine_Nodes_Scene_Utility_UtilityVolumeShadow_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityVolumeMarch.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A volume's transmittance toward one light, at the nodes of a regular lattice spanning the source's bounds in
 * its local space, x varying fastest, then y, then z: one flat float array, as a GPU buffer holds it too. Immutable.
 **/
struct UtilityVolumeShadowGrid {
    float boundsMin[3] = { 0.f, 0.f, 0.f };
    float boundsMax[3] = { 0.f, 0.f, 0.f };
    std::uint32_t resolution[3] = { 0, 0, 0 };
    std::vector<float> values;

    std::uint64_t byteSize() const;
};

typedef std::shared_ptr<const UtilityVolumeShadowGrid> UtilityVolumeShadowGridConstPtr;

// The grid's transmittance at a local point, trilinear between its nodes and held at its edges beyond them.
float utilityVolumeShadowAt(const UtilityVolumeShadowGrid& grid,
                            const double local[3]);

// Calls body(i) for every i in [0, count), on any threads, and returns once every call has.
typedef std::function<void(int count, const std::function<void(int)>& body)> UtilityVolumeParallelFor;

// The nodes per axis of the lattice over a source's bounds: a quarter of the density voxels along it, at most this.
const std::uint32_t kUtilityVolumeShadowMaxResolution = 128;

/**
 * @brief Where a source's shadow grid toward a light puts its nodes and how it marches from them: the nodes from
 * boundsMin to boundsMax, spacing apart in local units, marched step local units at a time toward light, the unit
 * direction toward a distant light or the position of another, in world space.
 **/
struct UtilityVolumeShadowLayout {
    float boundsMin[3] = { 0.f, 0.f, 0.f };
    float boundsMax[3] = { 0.f, 0.f, 0.f };
    std::uint32_t resolution[3] = { 0, 0, 0 };
    double spacing[3] = { 0., 0., 0. };
    double step = 0.;
    double localToWorld[3][4] = { { 1., 0., 0., 0. }, { 0., 1., 0., 0. }, { 0., 0., 1., 0. } };
    bool distant = false;
    double light[3] = { 0., 0., 0. };

    std::size_t nodes() const;
};

// Past this optical depth a node is as dark as the march can tell, so its march stops.
const double kUtilityVolumeShadowDepthLimit = 16.;

/**
 * @brief The layout of the shadow grid of source toward light; false where utilityVolumeBuildShadowGrid() would give
 * no grid whatever stop says.
 **/
bool utilityVolumeShadowLayout(const UtilityVolumeSource& source,
                               const KernelLightRecord& light,
                               UtilityVolumeShadowLayout* layout);

/**
 * @brief The transmittance of the source's density grid, or its box's noisy density, toward light, marched from every
 * node along the light's direction for a distant light and toward its position for the others, a lattice cell at a
 * time. A box's lattice counts its march step as a voxel. Null for a source with neither, a singular placement, or
 * when stop ended the build, which is asked once per row of nodes.
 * An empty parallel runs the rows on the calling thread.
 **/
UtilityVolumeShadowGridConstPtr utilityVolumeBuildShadowGrid(const UtilityVolumeSource& source,
                                                             const KernelLightRecord& light,
                                                             const UtilityVolumeParallelFor& parallel,
                                                             const std::atomic<bool>* stop);

/**
 * @brief The shadow grids of a scene's volumes, one per placed volume and light, each built the first time a frame
 * needs it and then held until what it depends on changes: the density grid, the placement, the bounds and the
 * material's density of the volume, a box's density, noise and step, and the direction of a distant light or the position of another. A light's
 * colour or strength changes nothing. Grids are built outside the lock, and a thread asking for one another thread
 * is building waits for that build rather than build it again. MT-safe.
 **/
class UtilityVolumeShadowCache {
public:
    struct Key {
        std::uint64_t volume = 0;
        int instance = 0;
        // What names the light from one frame to the next, its prim path where known.
        std::string light;

        bool operator<(const Key& other) const;
    };

    UtilityVolumeShadowCache();
    ~UtilityVolumeShadowCache();

    UtilityVolumeShadowCache(const UtilityVolumeShadowCache&) = delete;
    UtilityVolumeShadowCache& operator=(const UtilityVolumeShadowCache&) = delete;

    /**
     * @brief In *grid the shadow grid of source toward light under key, built unless one built from the same
     * source and light is held. False, *grid then null, when stop ended the build or the wait for another's; a
     * build that gives no grid is true with *grid null.
     **/
    bool acquire(const Key& key,
                 const UtilityVolumeSource& source,
                 const KernelLightRecord& light,
                 const UtilityVolumeParallelFor& parallel,
                 const std::atomic<bool>* stop,
                 UtilityVolumeShadowGridConstPtr* grid);

    // Drops the grids under every key but keys, other than those being built.
    void retainOnly(const std::set<Key>& keys);

    // The grids built so far, whether held since or not.
    std::size_t buildCount() const;
    // The grids a GPU executor has built so far on its device, which it holds itself under the same keys.
    std::size_t gpuBuildCount() const;
    void countGpuBuild();
    std::size_t size() const;
    std::uint64_t byteSize() const;

    // What a grid was built from, as compared for reuse.
    struct Signature {
        std::weak_ptr<const NanoVdbGrid> grid;
        double worldToLocal[3][4] = { { 0., 0., 0., 0. }, { 0., 0., 0., 0. }, { 0., 0., 0., 0. } };
        float boundsMin[3] = { 0.f, 0.f, 0.f };
        float boundsMax[3] = { 0.f, 0.f, 0.f };
        float density = 0.f;
        float uniformDensity = 0.f;
        UtilityVolumeNoise noise;
        float stepUnit = 0.f;
        bool stepInWorld = false;
        bool distant = false;
        // The direction toward a distant light, the position of another.
        float light[3] = { 0.f, 0.f, 0.f };

        bool matches(const Signature& other) const;
    };

    static Signature signatureOf(const UtilityVolumeSource& source,
                                 const KernelLightRecord& light);

private:
    struct Slot {
        Signature signature;
        UtilityVolumeShadowGridConstPtr grid;
        bool built = false;
        bool building = false;
    };

    mutable std::mutex _mutex;
    std::condition_variable _buildEnded;
    std::map<Key, Slot> _slots;
    std::atomic<std::size_t> _builds { 0 };
    std::atomic<std::size_t> _gpuBuilds { 0 };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityVolumeShadow_h
