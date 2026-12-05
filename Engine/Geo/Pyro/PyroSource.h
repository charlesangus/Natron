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

#ifndef Engine_Geo_Pyro_PyroSource_h
#define Engine_Geo_Pyro_PyroSource_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>
#include <vector>

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/*
 * Sourcing: each entry of a source list merges a volume of the sourcing input into a field of the
 * simulation, in list order, at every substep. The volumes are taken onto the field's lattice once
 * per frame (pyroPrepareSource) and merged at each substep (pyroApplySource).
 */

enum class PyroSourceOperation {
    eCopy = 0,
    eAdd,
    eSubtract,
    eMultiply,
    eDivide,
    eMaximum,
    eMinimum,
    eAverage,
    ePull,
    eBlend,
    eNone,
};

enum class PyroSourceRank {
    eScalar = 0,
    eVector,
};

enum class PyroSourceRangeType {
    eStaticFrame = 0,
    eFrameRange,
};

struct PyroSourceRange {
    bool limit = false;
    PyroSourceRangeType type = PyroSourceRangeType::eFrameRange;
    // The input frame every simulated frame takes, for eStaticFrame.
    int frame = 1;
    int first = 1;
    int last = 24;
    int cycleLength = 24;
};

/**
 * @brief The input frame simulated frame @p frame takes its sources from. False when it takes
 * none: a limited Frame Range sources the frames first..last of each cycle of cycleLength frames
 * starting at first, and nothing in the rest of the cycle.
 **/
bool pyroSourceFrame(const PyroSourceRange& range,
                     int frame,
                     int* sourceFrame);

/** @brief The names in a space-separated list of field or volume names. */
std::vector<std::string> pyroSplitNames(const std::string& text);

/** @brief Canonical frames per second the strengths and Use Timestep are measured against. */
inline constexpr double kPyroSourceCanonicalRate = 24.;

struct PyroSourceEntry {
    bool activation = true;
    PyroSourceOperation operation = PyroSourceOperation::eMaximum;
    PyroSourceRank rank = PyroSourceRank::eScalar;
    // One volume name; for the vector rank, one vector volume or three scalar volumes for x, y, z.
    std::string sourceVolume = "density";
    // A field of the simulation; "vel" is the velocity.
    std::string targetField = "density";
    // Blend only: a scalar volume of the input weighting the source, and the simulation's scalar
    // field weighting the target, which accumulates the source weights.
    std::string sourceWeight;
    std::string targetWeight;
    double sourceScale = 1.;
    bool useTimestep = false;
    double accelerationStrength = 1.;
    double decelerationStrength = 0.;
    // 0 pulls each component on its own; above it, the length and the direction are pulled apart.
    double directionStrength = 0.;
    bool useVectorLength = false;
    bool avoidNegatives = false;
};

struct PyroSourceVolume {
    std::string name;
    GeoVDBGridBaseConstPtr grid;
};

/**
 * @brief @p grid placed at an instance point: rotated by the unit quaternion @p orient (x, y, z,
 * w) about @p pivot, then moved so that the pivot lands on @p position.
 **/
GeoVDBGridBaseConstPtr pyroInstanceGrid(const GeoVDBGridBaseConstPtr& grid,
                                        const std::array<double, 3>& position,
                                        const std::array<double, 4>& orient,
                                        const std::array<double, 3>& pivot);

/** @brief An entry's volumes on a simulation's lattice: the source's components, and its Blend weight. */
struct PyroPreparedSource {
    PyroSourceEntry entry;
    bool ready = false;
    // Scalar fields "x" (and "y", "z" for the vector rank), and "weight" for Blend, all 0 outside.
    SparseTileField values { 1., { 0., 0., 0. } };
};

/**
 * @brief Takes @p entry's volumes out of @p volumes onto @p like's lattice. Volumes of the same
 * name add up. A name missing from @p volumes is appended to @p missing and leaves the source
 * not ready, which pyroApplySource() then skips. Returns false with @p error set for a volume of
 * the wrong kind or one that cannot be resampled.
 **/
bool pyroPrepareSource(const SparseTileField& like,
                       const PyroSourceEntry& entry,
                       const std::vector<PyroSourceVolume>& volumes,
                       PyroPreparedSource* prepared,
                       std::vector<std::string>* missing,
                       std::string* error);

/**
 * @brief Adds the fields @p entry writes that @p field lacks: the target, of the entry's rank,
 * and Blend's target weight. Returns false with @p error set when a target exists with the other
 * rank, or the velocity is targeted with the scalar rank.
 **/
bool pyroEnsureSourceTarget(SparseTileField& field,
                            const PyroSourceEntry& entry,
                            std::string* error);

/**
 * @brief Merges @p source into @p field over a substep of @p dt seconds, in the tiles the source
 * covers. With @p activate, Copy, Add, Maximum, Average, Pull and Blend first activate those
 * tiles; the other operations only change tiles already active. Creates missing targets as
 * pyroEnsureSourceTarget() does. Returns false with @p error set when the source is not on the
 * field's lattice or the target cannot be made.
 **/
bool pyroApplySource(SparseTileField& field,
                     const PyroPreparedSource& source,
                     double dt,
                     bool activate,
                     std::string* error);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroSource_h
