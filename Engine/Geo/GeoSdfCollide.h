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
#include <memory>
#include <string>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Geo/GeoParticles.h"
#include "Engine/GeoDetail.h"

// Point attributes of the particles. The hit attributes describe the collision of the substep
// that wrote them, and are zero on every particle that did not collide in it.
#define kGeoParticleAttrStuck "stuck"
#define kGeoParticleAttrHitNum "hitnum"
#define kGeoParticleAttrHitTime "hittime"
#define kGeoParticleAttrHitPos "hitpos"
#define kGeoParticleAttrHitN "hitN"
#define kGeoParticleAttrHitV "hitv"

NATRON_NAMESPACE_ENTER

/**
 * Particle collisions against signed distance fields. A collider is a distance grid (GeoSdfField)
 * and, for a moving collider, a grid of its surface velocity (GeoSdfVelocity); both are immutable
 * once built, so one can be shared by any number of steps and threads. An optional ground plane
 * is analytic and still.
 **/
class GeoSdfField;
class GeoSdfVelocity;

/**
 * @brief The distance field of @p collider: the grid of its first float or double VDB primitive,
 * the one named surface when there is one, used as it is; otherwise its live polygons converted
 * with geoPolygonsToSdf() at @p voxelSize, closed meshes with distances filling their inside, open
 * ones as an unsigned narrow band, which particles collide with from either side. A grid that is
 * not a level set is read as unsigned distances. Null with @p info set when the collider has
 * neither polygons nor such a grid; null with @p error set for a voxel size that is not positive
 * and finite or a fog volume.
 **/
std::shared_ptr<const GeoSdfField> geoBuildSdfField(const GeoDetail& collider,
                                                    double voxelSize,
                                                    std::string* info,
                                                    std::string* error);

/** @brief The size of a voxel of @p field along its first axis. */
double geoSdfFieldVoxelSize(const GeoSdfField& field);

/** @brief Whether @p field holds unsigned distances. */
bool geoSdfFieldIsUnsigned(const GeoSdfField& field);

/** @brief The distance @p field gives at @p position, trilinearly interpolated. */
double geoSdfFieldDistance(const GeoSdfField& field,
                           const std::array<double, 3>& position);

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
 * spread over the band. Null for a still collider: no velocities, or all of them zero.
 **/
std::shared_ptr<const GeoSdfVelocity> geoBuildSdfVelocity(const GeoDetail& collider,
                                                          const GeoSdfField& field,
                                                          const std::vector<std::array<double, 3>>& pointVelocities);

/**
 * @brief A typical distance between neighbouring particles of @p particles: twice their mean
 * pscale when they have one, otherwise the side of the share of their bounds each one fills. 0
 * for fewer than two particles.
 **/
double geoParticleSpacing(const GeoDetail& particles);

enum GeoSdfCollideResponseEnum {
    // The velocity relative to the collider is reflected about the surface, its normal part scaled
    // by restitution and its tangential part by 1 - friction.
    eGeoSdfCollideResponseBounce = 0,
    // As Bounce with no restitution: the particle stays on the surface.
    eGeoSdfCollideResponseSlide,
    // The particle sets stuck and moves with the collider's surface until stuck is cleared.
    eGeoSdfCollideResponseStick,
    // The particle sets dead.
    eGeoSdfCollideResponseKill,
};

struct GeoSdfCollideParams {
    GeoSdfCollideResponseEnum response = eGeoSdfCollideResponseBounce;
    double restitution = 0.5;
    // 0 keeps the tangential velocity relative to the collider, 1 removes it.
    double friction = 0.;
    bool groundPlane = false;
    std::array<double, 3> groundOrigin { 0., 0., 0. };
    // The side the particles stay on; need not be normalised.
    std::array<double, 3> groundNormal { 0., 1., 0. };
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
 * moves it, and marched in steps of at most half a voxel against the collider moving over the
 * step; the first crossing of the surface is located by bisection. A particle already inside is
 * pushed out along the gradient. On a hit the response sets the velocity relative to the
 * collider's surface velocity there, the particle completes the step from the hit, and P and v are
 * written so that the integrator lands it there, force untouched; the hit attributes take the hit
 * (hitnum 1, hittime in frames, hitpos, hitN, hitv the collider's velocity there). A particle with
 * stuck set follows the collider's surface velocity and stays on its surface, without a hit. Dead
 * particles are left alone.
 *
 * Adds v, force, age and id as GeoParticles::prepare() does, stuck, the hit attributes, and dead
 * with the Kill response. False with @p error set for a particle attribute of the wrong type.
 **/
bool geoSdfCollide(GeoDetailBuilder& particles,
                   const GeoSdfCollideParams& params,
                   const GeoSdfCollideStep& step,
                   GeoSdfCollideResult* result,
                   std::string* error);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoSdfCollide_h
