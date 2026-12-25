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

#ifndef Engine_Geo_Sparse_SparseTileFilter_h
#define Engine_Geo_Sparse_SparseTileFilter_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <functional>
#include <thread>
#include <vector>

#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/*
 * Separable blur and unsharp sharpening of the fields of a SparseTileField.
 *
 * A blur is one 1D pass per axis, x then y then z, each reading the previous pass's result. A
 * pass reads up to ceil(radius) voxels either side along its axis, hopping from tile to tile
 * through the neighbour table, or by coordinate past the nearest tiles; taps outside the active
 * tiles read the field's background. Only the active tiles are written, so a blur never activates
 * a tile: a caller that wants values to spread adds the tiles first (sparseTileFilterReach()).
 *
 * The 1D weights, normalised to sum to 1, for a radius r and an offset d from the voxel:
 * - box: 1 for |d| <= r and 1 - (|d| - r) for the fractional last tap, so an integer r averages
 *   2r + 1 voxels and the result changes continuously with r;
 * - gaussian: exp(-d^2 / (2 sigma^2)) with sigma = r / 3, cut off at ceil(r).
 *
 * Sharpening is v + amount * (v - blur(v)) where the deviation v - blur(v), its length for a
 * vector, exceeds the threshold, and v elsewhere. Each iteration blurs the result of the last.
 *
 * The GPU entries record the same passes on a SparseTileFieldGpu with sparse_filter.slang, which
 * evaluates the same float expressions in the same order.
 */

enum class SparseTileFilterKernel {
    eBox,
    eGaussian,
};

/** @brief A radius past this many voxels on any axis is refused. */
inline constexpr double kSparseTileFilterMaxRadius = 1048576.;

struct SparseTileBlurSettings {
    SparseTileFilterKernel kernel = SparseTileFilterKernel::eGaussian;
    // Voxels of the lattice filtered, per axis; 0 leaves an axis alone.
    std::array<double, 3> radius = { 1., 1., 1. };
    int iterations = 1;
};

struct SparseTileSharpenSettings {
    SparseTileBlurSettings blur;
    double amount = 1.;
    // Voxels whose deviation from the blur is no larger than this keep their value.
    double threshold = 0.;
};

/** @brief Throws std::invalid_argument for a negative, non-finite or too large radius, or negative iterations. */
void sparseTileValidateBlur(const SparseTileBlurSettings& settings);

/** @brief As sparseTileValidateBlur(), and for a non-finite amount or a negative or non-finite threshold. */
void sparseTileValidateSharpen(const SparseTileSharpenSettings& settings);

/** @brief The normalised 1D weights for offsets -ceil(radius) to ceil(radius); a single 1 for radius 0. */
std::vector<float> sparseTileFilterWeights(SparseTileFilterKernel kernel,
                                           double radius);

/** @brief How many voxels along each axis a blur with @p settings moves values, over every iteration. */
std::array<int, 3> sparseTileFilterReach(const SparseTileBlurSettings& settings);

/**
 * @brief True when a filter should stop. Called only on the thread that started the filter, between
 * passes and once per tile that thread filters, so it may read that thread's render state.
 **/
typedef std::function<bool()> SparseTileAbortCheck;

/**
 * @brief Runs a SparseTileAbortCheck from parallel work. Pool threads may not see the render state
 * the check reads, so only the thread that built the poll runs it, and the others stop on the flag
 * it raises. The check must outlive the poll.
 **/
class SparseTileAbortPoll {
public:
    explicit SparseTileAbortPoll(const SparseTileAbortCheck& check)
        : _check(check)
        , _caller(std::this_thread::get_id())
    {
    }

    bool stopped()
    {
        if (_stopped.load(std::memory_order_relaxed)) {
            return true;
        }
        if (_check && (std::this_thread::get_id() == _caller) && _check()) {
            _stopped.store(true, std::memory_order_relaxed);

            return true;
        }

        return false;
    }

private:
    const SparseTileAbortCheck& _check;
    const std::thread::id _caller;
    std::atomic<bool> _stopped { false };
};

/**
 * @brief Blurs @p data, @p stride (1 or 3) interleaved floats per voxel of the scalar lattice
 * (@p velocity false) or the velocity lattice (true) of @p field, reading @p background (stride
 * floats) outside the active tiles. Throws std::invalid_argument for bad settings or stride.
 * Returns false, leaving @p data undefined, when @p aborted (may be empty) stops it.
 **/
bool sparseTileBlur(const SparseTileField& field,
                    bool velocity,
                    float* data,
                    int stride,
                    const float* background,
                    const SparseTileBlurSettings& settings,
                    const SparseTileAbortCheck& aborted = SparseTileAbortCheck());

/** @brief As sparseTileBlur(), sharpening. */
bool sparseTileSharpen(const SparseTileField& field,
                       bool velocity,
                       float* data,
                       int stride,
                       const float* background,
                       const SparseTileSharpenSettings& settings,
                       const SparseTileAbortCheck& aborted = SparseTileAbortCheck());

// By field: a scalar field, a vector field per component, one velocity component.

void sparseTileBlurScalar(SparseTileField& field,
                          int fieldIndex,
                          const SparseTileBlurSettings& settings);

void sparseTileBlurVector(SparseTileField& field,
                          int fieldIndex,
                          const SparseTileBlurSettings& settings);

void sparseTileBlurVelocity(SparseTileField& field,
                            int axis,
                            const SparseTileBlurSettings& settings);

void sparseTileSharpenScalar(SparseTileField& field,
                             int fieldIndex,
                             const SparseTileSharpenSettings& settings);

void sparseTileSharpenVector(SparseTileField& field,
                             int fieldIndex,
                             const SparseTileSharpenSettings& settings);

void sparseTileSharpenVelocity(SparseTileField& field,
                               int axis,
                               const SparseTileSharpenSettings& settings);

#ifdef NATRON_HAVE_GPU
/**
 * @brief Records sparseTileBlur() of @p data, a buffer of @p device laid out as the CPU array,
 * in place. Fails with VK_ERROR_INITIALIZATION_FAILED for bad settings or stride.
 **/
gpu::GpuStatus sparseTileBlurGpu(gpu::GpuRecordContext& ctx,
                                 const SparseTileFieldGpu& device,
                                 bool velocity,
                                 const gpu::GpuBuffer& data,
                                 int stride,
                                 const float* background,
                                 const SparseTileBlurSettings& settings);

/**
 * @brief As sparseTileBlurGpu() above, ping-ponging through @p a and @p b, each at least as large
 * as @p data, instead of scratch buffers of its own.
 **/
gpu::GpuStatus sparseTileBlurGpu(gpu::GpuRecordContext& ctx,
                                 const SparseTileFieldGpu& device,
                                 bool velocity,
                                 const gpu::GpuBuffer& data,
                                 int stride,
                                 const float* background,
                                 const SparseTileBlurSettings& settings,
                                 const gpu::GpuBuffer& a,
                                 const gpu::GpuBuffer& b);

/** @brief Records sparseTileSharpen() of @p data in place, as sparseTileBlurGpu(). */
gpu::GpuStatus sparseTileSharpenGpu(gpu::GpuRecordContext& ctx,
                                    const SparseTileFieldGpu& device,
                                    bool velocity,
                                    const gpu::GpuBuffer& data,
                                    int stride,
                                    const float* background,
                                    const SparseTileSharpenSettings& settings);
#endif

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Sparse_SparseTileFilter_h
