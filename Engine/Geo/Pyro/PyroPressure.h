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

#ifndef Engine_Geo_Pyro_PyroPressure_h
#define Engine_Geo_Pyro_PyroPressure_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Geo/Sparse/SparseTileField.h"

NATRON_NAMESPACE_ENTER

/*
 * A sparse geometric multigrid over 8x8x8 tiles, and the pressure projection built on it.
 *
 * The solved system, over the fluid cells of level 0, is
 *     diagonalShift * x_c + coupling * sum_f w_f (x_c - x_n(f)) = b_c
 * where f runs over the six faces of cell c, w_f in [0, 1] is the face weight and x_n is the
 * neighbour's value, 0 unless the neighbour is a fluid cell. A non-fluid neighbour behind a face
 * of positive weight is therefore a Dirichlet boundary (vacuum) and a face of zero weight a Neumann
 * one (a solid or a closed wall). With diagonalShift 0 it is a Poisson problem, as for pressure;
 * with a positive shift it is an implicit diffusion, as for viscosity.
 *
 * Every level is a set of flat tables that upload as device buffers unchanged: the tile topology
 * (sorted coordinates and the 27-entry neighbour table of SparseTileTopology), parent and child
 * slot maps between levels, and per-cell types and lower-face weights in tile voxel order. Level
 * l + 1 halves the tile coordinates of level l, so its cell C covers the 2x2x2 cells 2C + {0, 1}^3
 * of level l, all in one tile; with every tile of a box active (Dense mode) the same rule gives
 * the dense hierarchy.
 *
 * A level's tiles hold every cell that is not vacuum and, for each of them, the cells one step
 * along +x, +y and +z, because a cell's upper face weight is stored as its upper neighbour's lower
 * face weight.
 */

enum class PyroCellType : std::uint8_t {
    eVacuum = 0,
    eFluid = 1,
    eSolid = 2,
};

/**
 * @brief Domain walls in level-0 cell indices: cells [min, max) per axis are inside. A closed side
 * is a Neumann boundary with zero wall velocity, an open one a Dirichlet boundary like vacuum.
 * Sides are ordered -x, +x, -y, +y, -z, +z.
 **/
struct PyroMultigridWalls {
    bool enabled = false;
    std::array<int, 3> min { 0, 0, 0 };
    std::array<int, 3> max { 0, 0, 0 };
    std::array<bool, 6> closed { true, true, true, true, true, true };
    /**
     * @brief Per closed side, whether a plane cuts the layer of cells just inside it, at index min
     * or max - 1. Where a cell of that layer is vacuum beside a domain cell inward of it, the face
     * between them has weight 0, so the domain never reaches vacuum through the cell the plane
     * cuts. Only the level-0 face weights read it; the coarse levels average those.
     **/
    std::array<bool, 6> cut { false, false, false, false, false, false };

    bool inside(std::int64_t i,
                std::int64_t j,
                std::int64_t k) const;

    /**
     * @brief True when every level-0 cell under cell (i, j, k) of @p level lies past a closed side.
     * Faces between two such cells, or between such a cell and vacuum, have weight 0, so the
     * coarse levels keep the wall closed where it cuts through a coarse cell.
     **/
    bool pastClosedSide(int level,
                        std::int64_t i,
                        std::int64_t j,
                        std::int64_t k) const;
};

struct PyroMultigridLevel {
    SparseTileTopology topology;
    /** @brief Per slot, the slot of tile (coord >> 1) on the next coarser level; -1 on the coarsest level or when that tile holds no fluid. */
    std::vector<std::int32_t> parentSlots;
    /** @brief 8 per slot, entry (dx << 2) | (dy << 1) | dz: the slot of tile 2 * coord + d on the next finer level, or -1. Empty on level 0. */
    std::vector<std::int32_t> childSlots;
    /** @brief 512 per slot, a PyroCellType. */
    std::vector<std::uint8_t> cellTypes;
    /** @brief Per axis, 512 per slot: the weight of each cell's lower face on that axis. */
    std::array<std::vector<float>, 3> faceWeights;
    /** @brief Per slot, 1 when the tile has a fluid cell; tiles without one are skipped by every kernel. */
    std::vector<std::uint8_t> tileHasFluid;
    float diagonalShift = 0.f;
    /** @brief The coupling of level 0 divided by 4^level, for cells twice as wide per level. */
    float coupling = 1.f;
    std::size_t fluidCells = 0;

    std::size_t cellCount() const { return topology.tileCount() * kSparseTileVoxels; }
};

enum class PyroSolveMethod {
    /** Conjugate gradients preconditioned by one V-cycle per iteration. */
    eMultigridPCG,
    /** One V-cycle from a zero guess and no CG: cheaper, and only as accurate as one cycle gets. */
    eSingleVCycle,
};

struct PyroMultigridSettings {
    double diagonalShift = 0.;
    double coupling = 1.;
    PyroMultigridWalls walls;
    int maxLevels = 16;
    /** @brief Coarsening stops once a level has at most this many fluid cells. */
    std::size_t coarsestFluidCells = 512;
    /** @brief Red-black sweep pairs before and after each coarse correction. */
    int smoothingSweeps = 2;
    /** @brief Red-black sweep pairs on the coarsest level, forward and then again in reverse. */
    int coarsestSweeps = 32;
};

struct PyroSolveSettings {
    PyroSolveMethod method = PyroSolveMethod::eMultigridPCG;
    /** @brief Convergence when max |b - A x| over the fluid cells is at most this. */
    double tolerance = 1e-6;
    int maxIterations = 100;
    /**
     * @brief Polled on the calling thread before each iteration; once it returns true the solve
     * stops and returns the x it has, unconverged.
     **/
    std::function<bool()> aborted;
};

struct PyroSolveStats {
    int iterations = 0;
    /** @brief max |b - A x| over the fluid cells, recomputed from the returned x. */
    double residual = 0.;
    bool converged = false;
    /**
     * @brief True when a fluid region with no Dirichlet boundary had a right-hand side with a
     * nonzero mean, which was removed so that region is solvable.
     **/
    bool removedNetSource = false;
};

class PyroMultigrid {
public:
    /**
     * @brief Builds the hierarchy from level 0. @p cellTypes and each of @p faceWeights hold 512
     * entries per slot of @p topology. Throws std::invalid_argument when the sizes do not match or
     * a non-vacuum cell's +x, +y or +z neighbour lies outside the tiles. When the topology's
     * tiles, the tables, the shift, the coupling, the walls and the level limits equal those of the
     * current hierarchy, it is kept with its floating regions and only the sweep counts are taken.
     **/
    void build(const SparseTileTopology& topology,
               std::vector<std::uint8_t> cellTypes,
               std::array<std::vector<float>, 3> faceWeights,
               const PyroMultigridSettings& settings);

    int levelCount() const { return static_cast<int>(_levels.size()); }

    /** @brief Unique within the process to each hierarchy build() builds; 0 before the first. */
    std::uint64_t revision() const { return _revision; }

    const PyroMultigridLevel& level(int l) const { return _levels[static_cast<std::size_t>(l)]; }

    const PyroMultigridSettings& settings() const { return _settings; }

    /**
     * @brief Level-0 cell -> index of its fluid region with no Dirichlet boundary, or -1. Only
     * filled when the diagonal shift is 0, where such a region makes the system singular.
     **/
    const std::vector<std::int32_t>& floatingRegions() const { return _floating; }

    std::size_t floatingRegionCount() const { return _floatingCount; }

    /**
     * @brief Solves A x = b on level 0, from x = 0. @p b is changed only by removing the mean over
     * each floating region; x is resized to the level-0 cell count, 0 on every non-fluid cell and
     * of zero mean over each floating region.
     **/
    PyroSolveStats solve(std::vector<float>& b,
                         std::vector<float>& x,
                         const PyroSolveSettings& settings);

    /** @brief out = A x on @p level, 0 on non-fluid cells. */
    void applyOperator(int level,
                       const float* x,
                       float* out) const;

    /** @brief z = M^-1 r for one symmetric V-cycle M; symmetric, so it preconditions CG. */
    void vCycle(const float* r,
                float* z);

private:
    void buildCoarser(const PyroMultigridLevel& fine,
                      int fineIndex);

    bool sameHierarchy(const SparseTileTopology& topology,
                       const std::vector<std::uint8_t>& cellTypes,
                       const std::array<std::vector<float>, 3>& faceWeights,
                       const PyroMultigridSettings& settings) const;

    void findFloatingRegions();

    void removeFloatingMeans(float* v,
                             bool* removed) const;

    std::vector<PyroMultigridLevel> _levels;
    PyroMultigridSettings _settings;
    std::uint64_t _revision = 0;
    // Whether the last build() finished; one that threw leaves nothing to keep.
    bool _complete = false;
    std::vector<std::int32_t> _floating;
    std::size_t _floatingCount = 0;
    // CSR of the floating regions each tile touches, so per-region sums reduce per tile.
    std::vector<std::uint32_t> _tileRegionOffsets;
    std::vector<std::int32_t> _tileRegions;
    // Per level: x, b and a residual scratch; level 0 uses the caller's arrays for x and b.
    std::vector<std::vector<float>> _x;
    std::vector<std::vector<float>> _b;
    std::vector<std::vector<float>> _scratch;
};

// Per-tile kernels over one level's tables. Each writes only cells of its own tile, so a level is
// processed by running a kernel over every slot concurrently (for the smoother, once per colour).

/** @brief One Gauss-Seidel update of the fluid cells of @p slot whose (i + j + k) & 1 is @p colour. */
void pyroMultigridSmoothTile(const PyroMultigridLevel& level,
                             std::int32_t slot,
                             int colour,
                             const float* b,
                             float* x);

/** @brief r = b - A x on the fluid cells of @p slot, 0 elsewhere. */
void pyroMultigridResidualTile(const PyroMultigridLevel& level,
                               std::int32_t slot,
                               const float* b,
                               const float* x,
                               float* r);

/**
 * @brief Full weighting of the finer level's @p fineR onto the fluid cells of coarse @p slot:
 * weights (1, 3, 3, 1) / 8 per axis over fine cells 2C - 1 .. 2C + 2, the transpose of the
 * trilinear prolongation divided by 8.
 **/
void pyroMultigridRestrictTile(const PyroMultigridLevel& coarse,
                               const PyroMultigridLevel& fine,
                               std::int32_t slot,
                               const float* fineR,
                               float* coarseB);

/** @brief Adds the trilinear interpolation of @p coarseX to the fluid cells of fine @p slot. */
void pyroMultigridProlongTile(const PyroMultigridLevel& fine,
                              const PyroMultigridLevel& coarse,
                              std::int32_t slot,
                              const float* coarseX,
                              float* fineX);

// ---------------------------------------------------------------------------------------------
// Pressure projection

/*
 * Pressure lives on the velocity lattice of a SparseTileField: cell (i, j, k) is velocity voxel
 * (i, j, k), whose lower faces carry the staggered components, and level 0 of the multigrid is
 * the field's velocity topology, slot for slot. A cell is in the domain when its box overlaps an
 * active scalar tile and, with walls, lies inside them or past a closed side; every other cell is
 * vacuum at pressure 0. A domain cell past a closed side is solid, all its faces closed, so its
 * velocity is reset to 0 rather than left to drift outside the solve; so is the velocity on a face
 * between two vacuum cells when either lies past a closed side. A face from a domain cell to a
 * vacuum cell in a layer a plane cuts (PyroMultigridWalls::cut) is closed too.
 *
 * Solids come from a solid-fraction scalar field, a solid distance field or both, sampled at cell
 * centres: a distance d, negative inside, reads as the fraction clamp(0.5 - d / h) of a cell of size
 * h, and a cell takes the larger of its two fractions. A face's weight is 1 - max of its two cells'
 * fractions, so a voxel fully inside a solid closes all six of its faces and a voxelized solid is
 * watertight. A domain cell whose faces all have weight 0 is solid.
 * After the projection a face of weight w holds w (u - grad p) + (1 - w) u_solid, so the divergence
 * of the stored velocity is the one that was solved for.
 */

struct PyroPressureSettings {
    PyroSolveMethod method = PyroSolveMethod::eMultigridPCG;
    /** @brief Convergence when max |div u - goal| over the fluid cells is at most this, per unit time. */
    double tolerance = 1e-4;
    int maxIterations = 100;
    /** @brief Only scales the reported pressure (unit density): p = phi / dt for the projected potential phi. */
    double timeStep = 1.;
    /** @brief Scalar field indices into the field, or -1 for none. */
    int solidFractionField = -1;
    int solidDistanceField = -1;
    int goalDivergenceField = -1;
    /** @brief Vector field index of the solid velocity, or -1 for static solids. */
    int solidVelocityField = -1;
    /** @brief Walls in velocity voxel indices. */
    PyroMultigridWalls walls;
    int maxLevels = 16;
    int smoothingSweeps = 2;
    int coarsestSweeps = 32;
    /** @brief Handed to the projection's and the viscosity's solves as PyroSolveSettings::aborted. */
    std::function<bool()> aborted;
};

struct PyroPressureStats {
    int iterations = 0;
    /** @brief The solver's final max |div u - goal| over the fluid cells, per unit time. */
    double residual = 0.;
    /**
     * @brief Measured on the projected velocity: max |div u - goal| over the fluid cells, with the
     * goal less any mean removed from a closed region.
     **/
    double maxDivergence = 0.;
    bool converged = false;
    /** @brief A closed fluid region had net divergence, whose mean was removed. */
    bool removedNetDivergence = false;
    std::size_t fluidCells = 0;
};

/**
 * @brief The level-0 tables of one projection, in the field's velocity topology: what
 * PyroPressureSolver::project() hands the multigrid and what it builds the right-hand side and the
 * velocity update from. Reads the field's topology, solid fraction and distance, goal divergence
 * and solid velocity, never its velocity.
 **/
struct PyroPressureSystem {
    std::vector<std::uint8_t> cellTypes;
    std::array<std::vector<float>, 3> faceWeights;
    /** @brief Per axis and velocity voxel: (1 - w) times the solid velocity on that lower face. */
    std::array<std::vector<float>, 3> fixedFlux;
    /** @brief The goal divergence at each cell centre; 0 without a goal field. */
    std::vector<float> goals;
};

/** @brief Throws std::invalid_argument when a field index of @p settings names no field. */
PyroPressureSystem pyroPressureSystem(const SparseTileField& field,
                                      const PyroPressureSettings& settings);

/** @brief The multigrid settings project() builds with. */
PyroMultigridSettings pyroPressureMultigridSettings(const PyroPressureSettings& settings);

class PyroPressureSolver {
public:
    /**
     * @brief Removes the divergence of @p field's velocity, less the goal divergence. When the
     * solve does not converge the last iterate is still applied and stats.converged is false.
     **/
    PyroPressureStats project(SparseTileField& field,
                              const PyroPressureSettings& settings);

    const PyroMultigrid& multigrid() const { return _multigrid; }

    /** @brief Per velocity slot and voxel, in the field's velocity topology of the last project(). */
    const std::vector<float>& pressure() const { return _pressure; }

    /** @brief 0 outside the fluid cells. */
    float pressureAt(int i,
                     int j,
                     int k) const;

    PyroCellType cellType(int i,
                          int j,
                          int k) const;

private:
    PyroMultigrid _multigrid;
    std::vector<float> _pressure;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroPressure_h
