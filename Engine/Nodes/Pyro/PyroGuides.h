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

#ifndef Engine_Nodes_Pyro_PyroGuides_h
#define Engine_Nodes_Pyro_PyroGuides_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Geo/Pyro/PyroProject.h"
#include "Engine/Geo/Pyro/PyroShape.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/GeoDetail.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/*
 * Field guides: geometry drawn from a solved pyro field so the 3D view can show what the solver
 * holds. A guide is a detail of its own, which the view draws over the solver's output and which
 * never joins it. It is coloured through the point attribute Cd and carries the raw field value
 * each element stands for in the point attribute kPyroGuideValueAttrib.
 *
 *   - Plane: a grid of quads across the field's bounds, one per cell of the two in-plane
 *     divisions, each with its own four points and the colour of the field sampled at its centre.
 *     Velocity draws a line per cell instead.
 *   - 3D: a point per cell of the divisions lattice inside the active tiles; velocity draws a line
 *     from each, as far as the velocity carries it in one frame.
 *   - Voxel Size, Bounding Box and Active Region: boxes of open polylines, six per box over eight
 *     points: two closed loops and the four edges joining them.
 *
 * Values below the low end of the range are left out (in 3D the low end itself too, so empty air
 * does not fill the volume); the range maps onto a fixed colour ramp, blue at the low end and red
 * at the high end.
 *
 * Shape guides draw a shaping force the same way, as a plane or in 3D: the strength
 * PyroShapeProbe gives for disturbance, turbulence and shredding, or for hourglass filtering the
 * amount times the filter's strength s (PyroHourglassSettings), its divergence taken from the
 * velocity sampled half a velocity voxel either side of each point.
 */

inline constexpr const char* kPyroGuideValueAttrib = "guideValue";
inline constexpr const char* kPyroPressureField = "pressure";
inline constexpr const char* kPyroCollisionField = "collision";

enum class PyroFieldGuide {
    eNone = 0,
    eDensity,
    eTemperature,
    eFlame,
    eVelocity,
    eSpeed,
    eDivergence,
    ePressure,
    eCollision,
    eVoxelSize,
    eBoundingBox,
    eActiveRegion,
};

enum class PyroGuideVisualization {
    e3D = 0,
    ePlane,
};

// Named by the two axes the plane spans; its normal is the third.
enum class PyroGuidePlane {
    eXY = 0,
    eYZ,
    eZX,
};

enum class PyroShapeGuide {
    eNone = 0,
    eDisturbance,
    eTurbulence,
    eShredding,
    eHourglass,
};

struct PyroGuideSettings {
    PyroFieldGuide guide = PyroFieldGuide::eNone;
    PyroGuideVisualization visualizeAs = PyroGuideVisualization::ePlane;
    PyroGuidePlane plane = PyroGuidePlane::eXY;
    // Only the component along the plane's normal places the plane.
    std::array<double, 3> planePosition = { 0., 0., 0. };
    std::array<double, 2> range = { 0., 1. };
    std::array<int, 3> divisions = { 40, 40, 40 };
    // How long a velocity line's velocity travels for: one frame, in seconds.
    double lineSeconds = 1. / 24.;
};

struct PyroShapeGuideSettings {
    PyroShapeGuide guide = PyroShapeGuide::eNone;
    PyroGuideVisualization visualizeAs = PyroGuideVisualization::ePlane;
    PyroGuidePlane plane = PyroGuidePlane::eXY;
    // Only the component along the plane's normal places the plane.
    std::array<double, 3> planePosition = { 0., 0., 0. };
    std::array<double, 2> range = { 0., 1. };
    std::array<int, 3> divisions = { 40, 40, 40 };
};

/** @brief The guide's colour ramp at @p t, clamped to [0, 1]. */
std::array<float, 3> pyroGuideColor(float t);

/** @brief Where @p value falls in @p range, clamped to [0, 1]; with both ends equal, 1 from the low end up. */
float pyroGuideRampPosition(double value,
                            const std::array<double, 2>& range);

/** @brief Whether @p guide draws a field's values, as opposed to boxes or nothing. */
bool pyroGuideIsField(PyroFieldGuide guide);

/**
 * @brief Appends the guide @p settings asks for to @p builder and returns true when it drew
 * anything. When it cannot draw, @p note says why: the field is not simulated, or the field has no
 * active tiles. An empty note with a false return means No Guide, nothing above the range, or
 * that @p cancelled turned true, which it watches between rows.
 **/
bool pyroAppendGuide(GeoDetailBuilder& builder,
                     const SparseTileField& field,
                     const PyroGuideSettings& settings,
                     std::string* note,
                     const std::atomic<bool>* cancelled = nullptr);

/**
 * @brief Sets @p range to the smallest and largest value @p guide draws over the active tiles,
 * speed for velocity, and returns true; false, leaving @p range alone, for a guide drawing no
 * field values, a field not simulated, or no active tiles.
 **/
bool pyroGuideComputeRange(const SparseTileField& field,
                           PyroFieldGuide guide,
                           std::array<double, 2>& range,
                           const std::atomic<bool>* cancelled = nullptr);

/**
 * @brief Appends the shape guide @p settings asks for, drawn from @p field with the forces of
 * @p shape at @p time seconds and the filter @p hourglass, to @p builder, and returns true when it
 * drew anything. When it cannot draw, @p note says why, as for pyroAppendGuide(); when it draws a
 * force ungated because @p field lacks its threshold or control field, or draws shredding as zero
 * because @p field lacks its threshold field, @p note says that.
 **/
bool pyroAppendShapeGuide(GeoDetailBuilder& builder,
                          const SparseTileField& field,
                          const PyroShapeGuideSettings& settings,
                          const PyroShapeSettings& shape,
                          const PyroHourglassSettings& hourglass,
                          double time,
                          std::string* note,
                          const std::atomic<bool>* cancelled = nullptr);

/**
 * @brief Sets @p range to the smallest and largest value the shape guide @p guide draws at the
 * voxel centres of the active tiles and returns true; false, leaving @p range alone, for No Guide
 * or no active tiles.
 **/
bool pyroShapeGuideComputeRange(const SparseTileField& field,
                                PyroShapeGuide guide,
                                const PyroShapeSettings& shape,
                                const PyroHourglassSettings& hourglass,
                                double time,
                                std::array<double, 2>& range,
                                const std::atomic<bool>* cancelled = nullptr);

/**
 * @brief Says which threshold and control fields of the force @p guide draws @p field lacks, so
 * that the guide draws it ungated, or for shredding without its threshold field draws it as zero;
 * empty when it lacks none, or @p guide draws no shaping force.
 **/
std::string pyroShapeGuideMissingNote(const SparseTileField& field,
                                      PyroShapeGuide guide,
                                      const PyroShapeSettings& shape);

enum class PyroSolvedVelocity {
    eSkip,
    eRead,
    // Only when the frame has no grid of the scalar field asked for, as speed falls back on it.
    eReadWithoutScalar,
};

/**
 * @brief The part of a solved frame a reader samples: the active tiles of every Float and Vec3f
 * grid in @p solved, as the solver holds them, but the values of the scalar field @p scalar
 * only (none when empty), and of the velocity as @p velocity says. A density or temperature
 * @p scalar is there, 0 outside, even when the frame has no grid of it, as in the solver. Null,
 * with @p error set, when a grid cannot be read, and null once @p cancelled turns true.
 **/
std::unique_ptr<SparseTileField> pyroFieldFromSolved(const GeoDetail& solved,
                                                     double voxelSize,
                                                     double velocityVoxelScale,
                                                     const std::string& scalar,
                                                     PyroSolvedVelocity velocity,
                                                     const std::atomic<bool>* cancelled,
                                                     std::string* error);

/**
 * @brief pyroFieldFromSolved() with the values of every scalar field in @p scalars; with
 * PyroSolvedVelocity::eReadWithoutScalar, the velocity is read when the frame has none of them.
 **/
std::unique_ptr<SparseTileField> pyroFieldFromSolved(const GeoDetail& solved,
                                                     double voxelSize,
                                                     double velocityVoxelScale,
                                                     const std::vector<std::string>& scalars,
                                                     PyroSolvedVelocity velocity,
                                                     const std::atomic<bool>* cancelled,
                                                     std::string* error);

/** @brief pyroFieldFromSolved() with what @p guide samples, for pyroAppendGuide() and pyroGuideComputeRange(). */
std::unique_ptr<SparseTileField> pyroGuideFieldFromSolved(const GeoDetail& solved,
                                                          double voxelSize,
                                                          double velocityVoxelScale,
                                                          PyroFieldGuide guide,
                                                          const std::atomic<bool>* cancelled,
                                                          std::string* error);

/**
 * @brief pyroFieldFromSolved() with what the shape guide @p guide samples, for
 * pyroAppendShapeGuide() and pyroShapeGuideComputeRange(): the force's threshold field and its
 * control field when it uses one, or the velocity for hourglass filtering.
 **/
std::unique_ptr<SparseTileField> pyroShapeGuideFieldFromSolved(const GeoDetail& solved,
                                                               double voxelSize,
                                                               double velocityVoxelScale,
                                                               PyroShapeGuide guide,
                                                               const PyroShapeSettings& shape,
                                                               const std::atomic<bool>* cancelled,
                                                               std::string* error);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroGuides_h
