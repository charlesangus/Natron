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

#ifndef Engine_Geo_Pyro_PyroControlField_h
#define Engine_Geo_Pyro_PyroControlField_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/*
 * A control field drives an effect through a weight in [0, 1]: its value is remapped linearly from
 * a range to [0, 1], clamped, and then, when the remap is on, passed through a ramp. A range whose
 * maximum is at or below its minimum is a step: 1 at or above the minimum, 0 below it.
 */

/** @brief Samples a ramp is tabulated at, evenly over [0, 1]. */
inline constexpr int kPyroControlRampSamples = 256;

struct PyroRemapSettings {
    std::array<double, 2> range = { 0., 1. };
    // When off, or with an empty ramp, the weight is the linear remap.
    bool remap = false;
    // kPyroControlRampSamples samples over [0, 1].
    std::vector<float> ramp;
};

struct PyroControlSettings {
    bool use = false;
    // A scalar field; a missing one leaves the effect at full strength.
    std::string field = "density";
    PyroRemapSettings remap;
};

/** @brief The constants of a remap, as the CPU and the kernels both evaluate it in float. */
struct PyroRemapTerms {
    float low = 0.f;
    float invRange = 1.f;
    bool step = false;
};

PyroRemapTerms pyroRemapTerms(const std::array<double, 2>& range);

/** @brief The linear remap of @p value: clamp((value - low) / (high - low), 0, 1), or the step. */
float pyroRemapLinear(const PyroRemapTerms& terms,
                      float value);

/** @brief @p ramp at @p t in [0, 1], interpolated linearly between samples; @p t when @p ramp is empty. */
float pyroRampAt(const std::vector<float>& ramp,
                 float t);

/** @brief Evaluates one PyroRemapSettings; holds a reference to the settings' ramp. */
class PyroRemap {
public:
    explicit PyroRemap(const PyroRemapSettings& settings);

    float operator()(float value) const;

    const PyroRemapTerms& terms() const { return _terms; }

    /** @brief The ramp the weight goes through, empty when the remap is off. */
    const std::vector<float>& activeRamp() const;

private:
    PyroRemapTerms _terms;
    bool _useRamp;
    const std::vector<float>& _ramp;
};

/** @brief Throws std::invalid_argument naming @p what for a non-finite range or ramp sample. */
void pyroValidateRemap(const PyroRemapSettings& settings,
                       const char* what);

/*
 * A bound control weighs each voxel by the world coordinate of its centre along one axis, remapped
 * from a range as a control field is and then always passed through the ramp, so an effect can fade
 * in across a height or any other axis-aligned band of the domain.
 */
struct PyroBoundSettings {
    bool use = false;
    // 0, 1 or 2 for X, Y or Z.
    int axis = 1;
    // In world units; remap is ignored, the ramp always applies, and an empty ramp is the linear remap.
    PyroRemapSettings remap;
};

/** @brief Throws std::invalid_argument naming @p what for an axis outside 0..2 or a non-finite range or ramp. */
void pyroValidateBound(const PyroBoundSettings& settings,
                       const char* what);

/** @brief The constants of a bound weight, as the CPU and the kernels both evaluate it in float. */
struct PyroBoundTerms {
    int axis = 1;
    // The world coordinate along the axis of the centre of index voxel 0.
    float origin = 0.f;
    float voxelSize = 1.f;
    PyroRemapTerms remap;
};

PyroBoundTerms pyroBoundTerms(const SparseTileField& field,
                              const PyroBoundSettings& settings);

/**
 * @brief The weight of the voxels at index @p voxelIndexAlongAxis along the terms' axis: the centre
 * coordinate origin + index * voxelSize in float, remapped linearly, then passed through @p ramp.
 **/
float pyroBoundWeight(const PyroBoundTerms& terms,
                      const std::vector<float>& ramp,
                      int voxelIndexAlongAxis);

/**
 * @brief The weight at the fractional index @p indexAlongAxis along the terms' axis, such as that of
 * a velocity face: as pyroBoundWeight() at a voxel centre, the coordinate origin + index * voxelSize.
 **/
float pyroBoundWeightAtIndex(const PyroBoundTerms& terms,
                             const std::vector<float>& ramp,
                             float indexAlongAxis);

/** @brief The index along @p axis of voxel @p offset (as sparseTileVoxelOffset() orders them) of tile @p tile. */
int pyroVoxelIndexAlongAxis(const SparseTileCoord& tile,
                            std::size_t offset,
                            int axis);

/*
 * A stencil field limits an operation to part of the domain: a voxel or face whose stencil value is
 * above kPyroStencilThreshold gets the operation, every other one is left unchanged. Without a
 * stencil field, or when the field named is not a scalar field of the simulation, the operation
 * runs everywhere.
 */
inline constexpr float kPyroStencilThreshold = 0.5f;

struct PyroStencilSettings {
    // A scalar field of the simulation; empty runs the operation everywhere.
    std::string field;
};

/** @brief The scalar field of @p field the stencil reads, or -1 when it is unnamed, missing or a vector field. */
int pyroStencilIndex(const SparseTileField& field,
                     const PyroStencilSettings& settings);

/** @brief Whether a stencil value @p value lets the operation run: strictly above the threshold, NaN closed. */
inline bool
pyroStencilOpen(float value)
{
    return value > kPyroStencilThreshold;
}

/** @brief Empty, or a sentence saying why a named stencil field is not used, so the step runs everywhere. */
std::string pyroStencilNote(const SparseTileField& field,
                            const PyroStencilSettings& settings);

/** @brief Appends @p sentence to @p note, a space between them when both are non-empty. */
void pyroAppendNote(std::string& note,
                    const std::string& sentence);

struct PyroScalarRange {
    // False when the field has no active voxel with a finite value.
    bool found = false;
    double min = 0.;
    double max = 0.;
};

/**
 * @brief The minimum and maximum of scalar field @p index of @p field over the active tiles, reduced
 * per tile in parallel. Not found once @p cancelled is set, which is checked per tile.
 **/
PyroScalarRange pyroScalarRange(const SparseTileField& field,
                                int index,
                                const std::atomic<bool>* cancelled = nullptr);

/**
 * @brief Sets @p range to the minimum and maximum of the scalar field named @p name and returns
 * true; returns false and leaves @p range alone when there is no such field or it is empty.
 **/
bool pyroComputeRange(const SparseTileField& field,
                      const std::string& name,
                      std::array<double, 2>& range,
                      const std::atomic<bool>* cancelled = nullptr);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroControlField_h
