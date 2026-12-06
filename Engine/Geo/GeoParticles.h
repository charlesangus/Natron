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

#ifndef Engine_Geo_GeoParticles_h
#define Engine_Geo_GeoParticles_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Global/GlobalDefines.h"

#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

#define kGeoParticleAttrId "id"
#define kGeoParticleAttrAge "age"
#define kGeoParticleAttrLife "life"
#define kGeoParticleAttrDead "dead"
#define kGeoParticleAttrVelocity "v"
#define kGeoParticleAttrForce "force"
#define kGeoParticleAttrMass "mass"
#define kGeoParticleAttrPscale "pscale"
#define kGeoParticleAttrColour "Cd"
#define kGeoParticleAttrAlpha "Alpha"

enum GeoParticleIntegratorEnum {
    // P += v * dt, then v += force / mass * dt.
    eGeoParticleIntegratorEuler = 0,
    // v += force / mass * dt, then P += v * dt.
    eGeoParticleIntegratorSymplecticEuler,
    // P += v * dt + force / mass * dt^2 / 2, then v += force / mass * dt: exact under a constant force.
    eGeoParticleIntegratorConstantAcceleration,
};

enum GeoParticleSpaceEnum {
    eGeoParticleSpace3D = 0,
    // Particles move in the z = 0 plane, in an image's canonical coordinates.
    eGeoParticleSpace2D,
};

/**
 * @brief The per-particle steps of a particle solver substep, over the points of a detail. Each
 * runs page by page over the live points, in parallel within the current thread budget, and
 * every point's result depends on that point alone, so the result does not depend on the
 * number of threads.
 *
 * Point attributes read: P, v and force (float vector3), mass, age and life (float), dead and
 * id (int). An absent mass is 1, and a mass of 0 or less takes no force. Each function throws
 * std::invalid_argument naming an attribute whose type is not that.
 **/
namespace GeoParticles {
/**
 * @brief Adds v, force and age at zero, and id numbering the points in order, where absent, and
 * checks the type of every particle attribute present.
 **/
void prepare(GeoDetailBuilder& builder);

/** @brief Moves every point by its velocity and its velocity by force / mass over dt seconds. */
void integrate(GeoDetailBuilder& builder,
               GeoParticleIntegratorEnum integrator,
               float dt);

/** @brief Adds dt to every point's age. */
void advanceAge(GeoDetailBuilder& builder,
                float dt);

/**
 * @brief Sets dead to 1 on every point whose age is past its life, adding dead when life exists.
 * Without life nothing is marked, and a life of +infinity never ends. Returns how many points
 * were newly marked.
 **/
GeoIndex markDead(GeoDetailBuilder& builder);

/** @brief Deletes the points whose dead is not 0 and defragments. Returns how many were deleted. */
GeoIndex removeDead(GeoDetailBuilder& builder);

/** @brief Sets every point's force to zero. */
void clearForce(GeoDetailBuilder& builder);

/** @brief Sets the z of every point's position and of its velocity to zero. */
void flatten(GeoDetailBuilder& builder);

/**
 * @brief One substep after the body has added its forces: integrate(), advanceAge(),
 * markDead(), removeDead() and clearForce(), after prepare(). planar keeps the particles in the
 * z = 0 plane: the z of force is ignored and flatten() runs after integrate().
 **/
void step(GeoDetailBuilder& builder,
          GeoParticleIntegratorEnum integrator,
          float dt,
          bool planar = false);
} // namespace GeoParticles

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoParticles_h
