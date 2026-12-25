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

#ifndef Engine_Geo_GeoVolumeKernelBinding_h
#define Engine_Geo_GeoVolumeKernelBinding_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Geo/GeoKernelBinding.h"
#include "Engine/GeoDetail.h"
#include "Engine/Kernel/KernelBinding.h"
#include "Engine/Kernel/KernelRunner.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A VDB primitive of input 0 that a volume run binds as @name.
 **/
struct GeoVolumeKernelGrid {
    std::string name;
    GeoOffset primitive = GeoIndexMap::kInvalidOffset;
    // eFloat, eInt or eVector; eVoid for a value type the kernel cannot read or write.
    KernelBaseType type = KernelBaseType::eVoid;
    bool writable = true;
};

/**
 * @brief What one volume run binds on input 0. The grids come in primitive order with distinct
 * names. A written @name with no grid is a compile error, unless createMissing is on and the name
 * matches writable, in which case the run creates the grid.
 **/
struct GeoVolumeKernelLayout {
    std::vector<GeoVolumeKernelGrid> grids;
    bool createMissing = false;
    std::string writable = "*";
    // One grid of a bindEachToDensity selection: the run visits that grid's active voxels.
    bool single = false;

    const GeoVolumeKernelGrid* find(std::string_view name) const;

    /** @brief Equal for layouts a program compiles the same against. */
    std::string key() const;
};

/** @brief Which grids of input 0 a volume wrangle binds, and how. */
struct GeoVolumeKernelSelection {
    // Name patterns (geoNameMatchesPattern()) of the VDB primitives bound; blank binds them all.
    std::string group = "*";
    // Name patterns of the grids the snippet may write; blank allows none.
    std::string writable = "*";
    // One run per bound grid, each binding only that grid, as @density.
    bool bindEachToDensity = false;
    bool createMissing = false;
};

/**
 * @brief The runs a selection makes over detail: one, or one per bound grid with
 * bindEachToDensity. A VDB primitive without a name binds as density. When several bound
 * primitives share a name only the first binds, and a note says so.
 **/
std::vector<GeoVolumeKernelLayout> geoVolumeKernelLayouts(const GeoDetail& detail,
                                                          const GeoVolumeKernelSelection& selection,
                                                          std::vector<std::string>* notes = nullptr);

/**
 * @brief Exposes the grids of a layout to the kernel language, for a run over voxels.
 *
 * @name is the value of the grid of input 0 bound as name at the current voxel: a float, int or
 * vector, by the grid's value type. An int grid reads and writes through f@ as well. A vector grid
 * needs v@ unless its name is a well-known vector name. Reading a grid that is not bound gives
 * zero. @opinputN_name reads the grid named name of input N at the voxel's position.
 *
 * Builtins (read-only): @P (the voxel centre in world space), @ix @iy @iz, @resx @resy @resz (the
 * size of the active voxel bounds of the grid the run iterates), @dPdx @dPdy @dPdz (one voxel step
 * along each index axis, in world space), @center (the world-space centre of those bounds),
 * @primnum (that grid's primitive number), @Frame @Time @TimeInc.
 *
 * Functions, whose input and grid arguments must be literals, a grid named or given by its
 * primitive number:
 *   volumesample(input, grid, P)     trilinear sample at world position P (float or vector)
 *   volumesamplev(input, grid, P)    the vector form
 *   volumegradient(input, grid, P)   world-space gradient of a scalar grid at P
 *   volumeindex(input, grid, ijk)    the value of the voxel ijk, rounded (float or vector)
 *   volumeindexv(input, grid, ijk)   the vector form
 *   volumepostoindex(input, grid, P) P in the grid's continuous index space
 *   volumeindextopos(input, grid, ijk) the world position of index-space ijk
 * Int and bool grids are sampled at the nearest voxel. A missing grid reads as zero.
 *
 * Parameter readers: ch chf chi chv chs chramp, as GeoKernelBinding has them.
 **/
class GeoVolumeKernelBinding : public KernelBinding {
public:
    /** @brief layout and parameters, when given, must outlive the binding. */
    explicit GeoVolumeKernelBinding(const GeoVolumeKernelLayout& layout,
                                    const GeoKernelParameters* parameters = nullptr);

    std::optional<KernelVariable> builtinVariable(std::string_view name) const override;
    KernelBindResult bindAttribute(const KernelAttributeRequest& request) const override;
    void functions(std::string_view name, std::vector<KernelFunctionSignature>& overloads) const override;

    /// Every function signature the binding provides, in table order.
    static std::vector<KernelFunctionSignature> functionSignatures();
    /// Every builtin variable the binding provides, with its type, in name order.
    static std::vector<std::pair<std::string, KernelType>> builtinVariables();
    std::string checkLiteralArgument(const KernelFunctionSignature& function,
                                     std::size_t argument,
                                     const KernelLiteral& value) const override;

private:
    const GeoVolumeKernelLayout& _layout;
    const GeoKernelParameters* _parameters;
};

enum GeoVolumeActivationEnum {
    // Inactive voxels of a written grid keep their value and stay inactive.
    eGeoVolumeActivationNone = 0,
    // Every voxel the run visits is written; it ends active unless its value equals the
    // grid's background.
    eGeoVolumeActivationByValue,
};

struct GeoVolumeKernelRunOptions {
    double frame = 0.;
    double time = 0.;
    double timeInc = 0.;
    // 0 uses the current thread budget.
    int threads = 0;
    std::function<bool()> aborted;
    const GeoKernelParameters* parameters = nullptr;
    // Name patterns of the bound grids whose active voxels, together, the run visits. Blank
    // visits those of the grids the snippet writes, or of every bound grid when it writes none
    // that exists. Ignored by a layout binding a single grid of a bindEachToDensity selection.
    std::string iterateOver;
    GeoVolumeActivationEnum activation = eGeoVolumeActivationNone;
    // Fixes the sign of the inactive voxels of written level sets once the run is done.
    bool signedFloodFill = false;
};

/**
 * @brief Runs a program compiled against GeoVolumeKernelBinding(layout) once per visited voxel,
 * in parallel over the leaf nodes of the visited topology, reading the grids of inputs and writing
 * copies of the written grids into output, which must hold inputs[0]'s primitives at the same
 * offsets. Created grids are appended to output, with the visited voxels active. Every grid of a
 * run is read as inputs hold it, so results do not depend on the thread count. Grids the run visits
 * or writes must share one transform; a grid read with another one is sampled at the voxel's
 * position. Output is left unchanged unless the result is eDone.
 **/
KernelRunResult geoVolumeKernelRunLayout(const KernelProgram& program,
                                         const GeoVolumeKernelLayout& layout,
                                         std::span<const GeoDetail* const> inputs,
                                         GeoDetailBuilder& output,
                                         const GeoVolumeKernelRunOptions& options = GeoVolumeKernelRunOptions());

struct GeoVolumeKernelRunResult {
    KernelRunStatus status = KernelRunStatus::eDone;
    std::string error;
    // The input 0 geometry unchanged unless status is eDone.
    GeoDetail detail;
    std::vector<std::string> notes;
    std::uint64_t batches = 0;
};

/**
 * @brief Compiles source against every layout selection makes over inputs[0] and runs them in
 * turn; a compile error fails the run. inputs[0] must not be null; other inputs may be.
 **/
GeoVolumeKernelRunResult geoVolumeKernelRun(std::string_view source,
                                            std::span<const GeoDetail* const> inputs,
                                            const GeoVolumeKernelSelection& selection = GeoVolumeKernelSelection(),
                                            const GeoVolumeKernelRunOptions& options = GeoVolumeKernelRunOptions());

/** @brief Whether a program compiled against GeoVolumeKernelBinding reads @Frame or @Time. */
bool geoVolumeKernelReadsTime(const KernelProgram& program);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoVolumeKernelBinding_h
