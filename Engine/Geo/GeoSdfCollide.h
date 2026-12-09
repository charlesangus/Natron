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

#ifndef Engine_Geo_GeoSdfCollide_h
#define Engine_Geo_GeoSdfCollide_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"

// Point attributes of the particles. The hit attributes describe the collision of the substep
// that wrote them, and are zero on every particle that did not collide in it. stuckid names the
// collider a stuck particle keeps to (GeoSdfCollideParams::colliderId).
#define kGeoParticleAttrStuck "stuck"
#define kGeoParticleAttrStuckId "stuckid"
#define kGeoParticleAttrHitNum "hitnum"
#define kGeoParticleAttrHitTime "hittime"
#define kGeoParticleAttrHitPos "hitpos"
#define kGeoParticleAttrHitN "hitN"
#define kGeoParticleAttrHitV "hitv"
// Where the substep really starts less P, for the collisions after the first in one substep;
// geoSdfCollideEndStep() deletes it at the end of the substep.
#define kGeoParticleAttrCollideShift "__collideshift"

NATRON_NAMESPACE_ENTER

/**
 * Particle collisions against signed distance fields. A collider is a distance grid (GeoSdfField)
 * and, for a moving collider, a grid of its surface velocity (GeoSdfVelocity); both are immutable
 * once built, so one can be shared by any number of steps and threads. An optional ground plane
 * is analytic and still.
 **/
class GeoSdfField;
class GeoSdfVelocity;
class NanoVdbGrid;

/**
 * @brief The distance field of @p collider: the grid of its first float or double VDB primitive,
 * the one named surface when there is one, used as it is; otherwise its live polygons converted
 * with geoPolygonsToSdf() at @p voxelSize. A closed mesh gets a signed band reaching three voxels
 * to either side of its surface; a mesh with any boundary edge, even in one part, becomes an
 * unsigned band for the whole collider, which particles collide with from either side as a shell
 * a voxel thick around the surface. A grid that is not a level set is read as unsigned distances.
 * @p estimated receives geoPolygonsToSdf()'s voxel estimate before a polygon build, which
 * geoSdfFieldNote() keeps. Null with @p info set when the collider has neither polygons nor such
 * a grid; null with @p error set for a voxel size that is not positive and finite or a fog
 * volume.
 **/
std::shared_ptr<const GeoSdfField> geoBuildSdfField(const GeoDetail& collider,
                                                    double voxelSize,
                                                    std::string* info,
                                                    std::string* error,
                                                    const std::function<void(const std::string&)>& estimated = std::function<void(const std::string&)>());

/** @brief The size of a voxel of @p field along its first axis. */
double geoSdfFieldVoxelSize(const GeoSdfField& field);

/** @brief Whether @p field is a VDB of the collider rather than built from its polygons. */
bool geoSdfFieldFromGrid(const GeoSdfField& field);

/** @brief The voxel estimate of a field built from polygons; empty for a VDB used as it is. */
const std::string& geoSdfFieldNote(const GeoSdfField& field);

/** @brief Whether @p field holds unsigned distances. */
bool geoSdfFieldIsUnsigned(const GeoSdfField& field);

/**
 * @brief What geoSdfCollide() takes off @p field's distances: the thickness of the shell around an
 * unsigned field's surface, 0 for a signed one.
 **/
double geoSdfFieldShell(const GeoSdfField& field);

/**
 * @brief The world box outside which @p field gives no collision distance below zero, in @p lo and
 * @p hi (lo above hi on some axis when no point is inside). False when @p field is unbounded: its
 * background is not outside the collider.
 **/
bool geoSdfFieldBounds(const GeoSdfField& field,
                       std::array<double, 3>* lo,
                       std::array<double, 3>* hi);

/** @brief The distance @p field gives at @p position, trilinearly interpolated. */
double geoSdfFieldDistance(const GeoSdfField& field,
                           const std::array<double, 3>& position);

/** @brief The surface velocity @p velocity gives at @p position, trilinearly interpolated. */
std::array<double, 3> geoSdfVelocityAt(const GeoSdfVelocity& velocity,
                                       const std::array<double, 3>& position);

/**
 * @brief The NanoVDB copy of @p field's distance grid (see nanoVdbConvert()), made on the first
 * call and kept with the field, so it lives as long as the field's cache entry. Null with @p error
 * set when NanoVDB cannot hold the grid as it is.
 **/
std::shared_ptr<const NanoVdbGrid> geoSdfFieldNanoVdb(const GeoSdfField& field,
                                                      std::string* error);

/** @brief geoSdfFieldNanoVdb() for the velocity grid of a moving collider. */
std::shared_ptr<const NanoVdbGrid> geoSdfVelocityNanoVdb(const GeoSdfVelocity& velocity,
                                                         std::string* error);

/**
 * @brief The velocity of every point of @p collider in units per second, by point offset: its
 * float vector attribute v when it has one, otherwise (P of @p other - P of @p collider) divided
 * by @p secondsToOther when @p other has the same live points and secondsToOther is not 0.
 * Empty when neither applies.
 **/
std::vector<std::array<double, 3>> geoColliderPointVelocities(const GeoDetail& collider,
                                                              const GeoDetail* other,
                                                              double secondsToOther);

/**
 * @brief The surface velocity of @p collider on the voxels of @p field near its surface: a float
 * vector VDB primitive named v of @p collider used as it is, or else @p pointVelocities (by point
 * offset, see geoColliderPointVelocities()) interpolated across its polygons and rasterised, then
 * spread over the band. Null for a still collider: no velocities, or all of them zero. Also null
 * once @p aborted, polled between triangles, returns true.
 **/
std::shared_ptr<const GeoSdfVelocity> geoBuildSdfVelocity(const GeoDetail& collider,
                                                          const GeoSdfField& field,
                                                          const std::vector<std::array<double, 3>>& pointVelocities,
                                                          const std::function<bool()>& aborted = std::function<bool()>());

/**
 * @brief A typical distance between neighbouring particles of @p particles: twice their mean
 * pscale when they have one, otherwise the side of the share of their bounds each one fills. 0
 * for fewer than two particles.
 **/
double geoParticleSpacing(const GeoDetail& particles);

enum GeoSdfCollideResponseEnum {
    // The velocity relative to the collider is reflected about the surface, its normal part scaled
    // by restitution; its tangential part loses friction times the change of the normal part.
    eGeoSdfCollideResponseBounce = 0,
    // As Bounce with no restitution: the particle stays on the surface.
    eGeoSdfCollideResponseSlide,
    // The particle sets stuck and stuckid and moves with the collider's surface until stuck is
    // cleared.
    eGeoSdfCollideResponseStick,
    // The particle sets dead.
    eGeoSdfCollideResponseKill,
};

struct GeoSdfCollideParams {
    GeoSdfCollideResponseEnum response = eGeoSdfCollideResponseBounce;
    double restitution = 0.5;
    // The tangential speed relative to the collider a hit takes away, per unit of normal speed
    // the hit takes away: 0 keeps it. Any value from 0 up.
    double friction = 0.;
    bool groundPlane = false;
    std::array<double, 3> groundOrigin { 0., 0., 0. };
    // The side the particles stay on; need not be normalised.
    std::array<double, 3> groundNormal { 0., 1., 0. };
    // Written to stuckid by Stick. A particle stuck to another collider is left alone; one stuck
    // with stuckid 0 is taken over.
    std::int32_t colliderId = 0;
};

/** @brief A collider at one frame. A null field collides with nothing but the ground plane. */
struct GeoSdfColliderFrame {
    std::shared_ptr<const GeoSdfField> field;
    std::shared_ptr<const GeoSdfVelocity> velocity;
};

/**
 * @brief One substep of a particle solver. The collider at a time of the step is the blend of
 * before and after by the weight of after, which runs linearly from weightStart at the start of
 * the step to weightEnd at its end; with no after field, before is used alone.
 **/
struct GeoSdfCollideStep {
    GeoParticleIntegratorEnum integrator = eGeoParticleIntegratorSymplecticEuler;
    // The solver keeps the particles in the z = 0 plane (GeoParticles::step()'s planar): their
    // path is predicted with z, v.z and force.z at 0, every collider normal is projected into the
    // plane and renormalised, and the collider velocity's z is dropped. A move along a projected
    // normal is lengthened so that it changes the distance by as much as it would along the full
    // normal. A normal facing along z has no part in the plane and takes the zero vector, so the
    // hit leaves the velocity as it is.
    bool planar = false;
    // The step's length in seconds.
    double seconds = 0.;
    // The frame the step starts at and its length in frames, which hittime is given in.
    double startFrame = 0.;
    double frames = 1.;
    GeoSdfColliderFrame before;
    GeoSdfColliderFrame after;
    double weightStart = 0.;
    double weightEnd = 0.;
};

struct GeoSdfCollideResult {
    GeoIndex hits = 0;
    GeoIndex killed = 0;
    GeoIndex stuck = 0;
};

/**
 * @brief Collides the particles of @p particles over one step, before the solver integrates it.
 * Each particle's path over the step is predicted from P, v and force / mass as the integrator
 * moves it, and marched in steps of at most half a voxel, over the part of it that can reach the
 * field, against the collider moving over the step; the first crossing of the surface is located
 * by bisection, of the ground plane analytically then by bisection. Past 16384 steps a path is
 * sampled more coarsely. A particle already inside is pushed out along the gradient, or deeper
 * than the field's interior band back along its path. On a hit the response sets the velocity
 * relative to the collider's surface velocity there, the particle completes the step from the
 * hit, and P and v are written so that the integrator lands it there, force untouched; the hit
 * attributes take the hit (hitnum 1, hittime in frames, hitpos, hitN, hitv the collider's velocity
 * there). A particle with stuck set follows the collider's surface velocity and stays on its
 * surface, without a hit, unless it is stuck to another collider. Dead particles are left alone.
 *
 * Several calls may collide one substep with several colliders. The first clears the hit
 * attributes and adds kGeoParticleAttrCollideShift, which tells the calls after it where the step
 * really starts; they only add their hits. geoSdfCollideEndStep() removes it once the substep's
 * collisions are done, and nothing may change P, v or force between the calls.
 *
 * Adds v, force, age and id as GeoParticles::prepare() does, stuck, stuckid, the hit attributes,
 * and dead with the Kill response. @p aborted is polled once per page of points. False with
 * @p error set for a particle attribute of the wrong type, or to "aborted".
 **/
bool geoSdfCollide(GeoDetailBuilder& particles,
                   const GeoSdfCollideParams& params,
                   const GeoSdfCollideStep& step,
                   GeoSdfCollideResult* result,
                   std::string* error,
                   const std::function<bool()>& aborted = std::function<bool()>());

/** @brief Ends a substep's collisions: removes kGeoParticleAttrCollideShift. */
void geoSdfCollideEndStep(GeoDetailBuilder& particles);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoSdfCollide_h
