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

#ifndef Engine_Geo_Pyro_PyroCollision_h
#define Engine_Geo_Pyro_PyroCollision_h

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
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

#include "Engine/Geo/Pyro/PyroPressure.h"
#include "Engine/Geo/Sparse/SparseTileField.h"
#include "Engine/GeoDetail.h"
#include "Global/GlobalDefines.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Geo/Sparse/SparseTileFieldGpu.h"
#endif

NATRON_NAMESPACE_ENTER

/*
 * Colliders of the pyro solver. A collider frame is the collision object at one frame: a distance
 * field, negative inside, and a surface velocity in units per second. pyroRasterizeCollision()
 * samples the frames at the centre of every voxel of the active tiles into two fields:
 *
 *   collision     the distance to the nearest collider, less the Collision Offset, clamped to
 *                 the Bandwidth on either side; the pressure solve reads clamp(0.5 - d / h) as
 *                 the solid fraction of a voxel of size h.
 *   collisionvel  that collider's velocity times the Velocity Scale where the distance is within
 *                 the Bandwidth, 0 elsewhere. It is cell-centred, on the lattice of the scalar
 *                 fields: the pressure solve interpolates it to each velocity face.
 */

inline constexpr const char* kPyroCollisionField = "collision";
inline constexpr const char* kPyroCollisionVelocityField = "collisionvel";

enum class PyroCollisionType {
    // Polygons converted to a distance field at the collision voxel size, or the collider's first
    // distance VDB.
    eGeometry = 0,
    // The collider's first distance VDB, the one named surface first.
    eSource,
    // The VDBs named sdfName and velocityName.
    eSdfVolumeVelocity,
};

struct PyroCollisionSettings {
    PyroCollisionType type = PyroCollisionType::eGeometry;
    // World units; the resolution polygons are converted at.
    double voxelSize = 0.1;
    // World units; positive grows the colliders, negative shrinks them.
    double offset = 0.;
    double velocityScale = 1.;
    // Name patterns of the eSdfVolumeVelocity grids.
    std::string sdfName = "collision";
    std::string velocityName = "v";
    // Read by the caller: off builds the collider once, from the first collision frame.
    bool useDeformingGeometry = true;
    // Voxels of the simulation. Without a limit, every active voxel takes its distance.
    bool limitBandwidth = true;
    double bandwidth = 3.;
    // The velocity of the points, from v or from their motion to the other frame.
    bool usePointVelocity = true;
    // -(dd / dt) grad d from the distance at the other frame: the motion of the surface along its
    // normal, so a surface sliding along itself reads as still.
    bool useVolumeVelocity = false;
    // A fog volume is read as a surface where it crosses 0.5; otherwise it is left out.
    bool collideWithNonSdf = false;
};

/** @brief Throws std::invalid_argument for a voxel size or bandwidth that is not positive and finite, or a non-finite offset or scale. */
void pyroValidateCollisionSettings(const PyroCollisionSettings& settings);

/** @brief The background of the collision field: the Bandwidth in world units, or a distance far outside without a limit. */
float pyroCollisionBackground(const SparseTileField& field,
                              const PyroCollisionSettings& settings);

/**
 * @brief Adds the collision and collisionvel fields when missing and sets the collision field's
 * background (pyroCollisionBackground()). Returns whether it added either.
 **/
bool pyroAddCollisionFields(SparseTileField& field,
                            const PyroCollisionSettings& settings);

/** @brief One collider at one frame; immutable once built, so it can be shared between steps and threads. */
class PyroColliderFrame {
public:
    struct Impl;

    explicit PyroColliderFrame(std::shared_ptr<const Impl> impl);

    /** @brief The distance the solid starts at: the raw distance less the shell of an open surface. */
    double distance(const SparseTileVec3d& world) const;

    /** @brief The surface velocity in units per second, unscaled; 0 for a still collider. */
    SparseTileVec3d velocity(const SparseTileVec3d& world) const;

    /** @brief Whether the distances are unsigned: an open mesh or a grid that is not a level set, collided with as a shell. */
    bool isShell() const;

    /** @brief World units distance() takes off the raw distance of a shell; 0 for a signed collider. */
    double shell() const;

    bool isMoving() const;

    /**
     * @brief The world box outside which distance() is one constant, in @p lo and @p hi. False
     * when the collider gives no such box.
     **/
    bool bounds(SparseTileVec3d* lo,
                SparseTileVec3d* hi) const;

    const std::shared_ptr<const Impl>& impl() const { return _impl; }

private:
    std::shared_ptr<const Impl> _impl;
};

typedef std::shared_ptr<const PyroColliderFrame> PyroColliderFramePtr;

/**
 * @brief The collider @p collider describes under @p settings. @p other is the collider at
 * another frame, @p secondsToOther away (negative for an earlier one), or null; the point
 * velocity takes P differences from it when the points have no v. @p otherFrame is the collider
 * built from @p other, whose distance the volume velocity differentiates; when null and the volume
 * velocity is needed, it is built here.
 *
 * The velocity is the first that applies of: the velocity VDB (velocityName for
 * eSdfVolumeVelocity, v otherwise), the point velocity spread over the polygons, for eSource the
 * velocity of the nearest point no primitive uses, and the volume velocity. Other than that, a
 * collider read from a VDB takes a velocity VDB or the volume velocity.
 *
 * Null when there is nothing to collide with, with the reason in @p notes, or on failure, with
 * @p error set. @p notes also receive the voxel estimate of a polygon conversion, the shell an open
 * mesh becomes, a named grid that is missing and a fog volume left out. @p aborted is polled while
 * building the velocity; an aborted build returns null with @p error "aborted".
 **/
PyroColliderFramePtr pyroBuildColliderFrame(const GeoDetail& collider,
                                            const GeoDetail* other,
                                            double secondsToOther,
                                            const PyroCollisionSettings& settings,
                                            const PyroColliderFramePtr& otherFrame,
                                            std::vector<std::string>* notes,
                                            std::string* error,
                                            const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief Writes the collision and collisionvel fields (see above) over the active tiles of
 * @p field, adding them first with pyroAddCollisionFields(). Where several colliders overlap, the
 * nearest one wins, its velocity with it; null colliders are skipped. With none, the fields are
 * filled with their backgrounds. Every voxel is computed from its world position alone, so a
 * voxel reads the same for any set of active tiles.
 **/
void pyroRasterizeCollision(SparseTileField& field,
                            const std::vector<PyroColliderFramePtr>& colliders,
                            const PyroCollisionSettings& settings);

enum class PyroGroundPlaneMode {
    eOpen = 0,
    // Solid below the coordinate along the plane's axis.
    eClosedBelow,
    eClosedAbove,
};

struct PyroGroundPlane {
    PyroGroundPlaneMode mode = PyroGroundPlaneMode::eOpen;
    // World units along the plane's axis.
    double coordinate = 0.;

    bool operator==(const PyroGroundPlane& o) const { return mode == o.mode && coordinate == o.coordinate; }

    bool operator!=(const PyroGroundPlane& o) const { return !(*this == o); }
};

/** @brief The X, Y and Z ground planes, each across the other two axes. */
typedef std::array<PyroGroundPlane, 3> PyroGroundPlanes;

bool pyroAnyGroundPlane(const PyroGroundPlanes& planes);

/** @brief Throws std::invalid_argument for a closed plane at a coordinate that is not finite. */
void pyroValidateGroundPlanes(const PyroGroundPlanes& planes);

/**
 * @brief Folds the closed ground planes into the collision fields over the active tiles of
 * @p field, which must hold them: each voxel keeps the smaller of its distance and its signed
 * distance to each plane's solid side, clamped to the Bandwidth like a collider's, and a voxel a
 * plane is nearest to takes the plane's velocity, 0.
 **/
void pyroApplyGroundPlanes(SparseTileField& field,
                           const PyroGroundPlanes& planes,
                           const PyroCollisionSettings& settings);

/**
 * @brief Closes @p walls at the closed ground planes, in the velocity voxel indices of @p field, so
 * the pressure solve keeps flow out of a plane's solid side even where no scalar tile holds its
 * collision distance. Each plane closes the faces of the velocity voxels wholly past it, leaving
 * the voxel it cuts to the collision distance, and marks that side cut so the pressure solve
 * closes the face from that voxel to the next one inward wherever it holds only the inner one. The
 * walls depend on the planes and the field's transform alone, never on its active tiles. Axes
 * without a plane stay open and unbounded. A side of @p walls nearer the domain than a plane is kept.
 **/
void pyroGroundPlaneWalls(const SparseTileField& field,
                          const PyroGroundPlanes& planes,
                          PyroMultigridWalls& walls);

/**
 * @brief Sets each scalar or vector field named in @p names to its background in every voxel
 * whose collision distance is negative. The velocity, on its own lattice, is left to the pressure
 * solve; names of no scalar or vector field are skipped, and without a collision field nothing
 * changes.
 **/
void pyroCorrectCollisions(SparseTileField& field,
                           const std::vector<std::string>& names);

#ifdef NATRON_HAVE_GPU
/** @brief pyroCorrectCollisions() on the device copy, recorded into @p ctx, one dispatch per field. */
gpu::GpuStatus pyroCorrectCollisionsGpu(gpu::GpuRecordContext& ctx,
                                        const SparseTileField& field,
                                        SparseTileFieldGpu& device,
                                        const std::vector<std::string>& names);
#endif

/**
 * @brief Collider frames by collider, other frame and build settings, each built once and the
 * least recently used dropped past capacity. Failed builds are not kept.
 **/
class PyroColliderCache {
public:
    explicit PyroColliderCache(std::size_t capacity = 8);

    PyroColliderCache(const PyroColliderCache&) = delete;

    PyroColliderCache& operator=(const PyroColliderCache&) = delete;

    /** @brief pyroBuildColliderFrame(), with the other frame for the volume velocity also taken from the cache. */
    PyroColliderFramePtr get(const GeoDetail& collider,
                             const GeoDetail* other,
                             double secondsToOther,
                             const PyroCollisionSettings& settings,
                             std::vector<std::string>* notes,
                             std::string* error,
                             const std::function<bool()>& aborted = std::function<bool()>());

    void clear();

private:
    typedef std::tuple<U64, U64, double, int, double, std::string, std::string, bool, bool, bool> Key;

    struct Entry {
        PyroColliderFramePtr frame;
        std::vector<std::string> notes;
        std::uint64_t lastUse = 0;
    };

    std::size_t _capacity;
    std::mutex _mutex;
    std::map<Key, Entry> _entries;
    std::uint64_t _clock = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroCollision_h
