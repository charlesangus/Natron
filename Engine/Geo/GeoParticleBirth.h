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

#ifndef Engine_Geo_GeoParticleBirth_h
#define Engine_Geo_GeoParticleBirth_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <string>

#include "Global/GlobalDefines.h"

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"

// Internal detail attributes of the particles, which the "__" prefix keeps out of USD exports.
// The id the next particle born takes, so no id is reused.
#define kGeoParticleDetailNextId "__nextid"
// Prefix of the one holding an emitter's fractional birth count.
#define kGeoParticleDetailCarryPrefix "__birthcarry_"

NATRON_NAMESPACE_ENTER

/** @brief The substep particles are born in. */
struct GeoParticleBirthStep {
    std::int64_t frame = 0;
    int substep = 0;
    // The substep's length in seconds.
    double seconds = 0.;
    // Tells emitters apart in the random streams.
    std::uint64_t emitter = 0;
    // The detail attribute holding the fractional birth count carried to the next substep.
    std::string carryAttribute = kGeoParticleDetailCarryPrefix "0";
    // In a solver set to 2D Space: particles are born with the z of P and v at 0, so the forces
    // of the substep they are born in act in the plane.
    bool planar = false;
};

/**
 * @brief Uniform random numbers for the particles born in one substep of one emitter. Counter
 * based: a particle's numbers depend only on (seed, frame, substep, emitter), its place among
 * those born and the dimension asked for, never on the order or the thread they are drawn in.
 **/
class GeoParticleRandom {
public:
    GeoParticleRandom(int seed,
                      std::int64_t frame,
                      int substep,
                      std::uint64_t emitter)
        : _base(mix64(mix64(mix64(mix64((std::uint64_t)(std::int64_t)seed) ^ (std::uint64_t)frame) ^ (std::uint64_t)(std::int64_t)substep) ^ emitter))
    {
    }

    /** @brief Uniform in [0, 1): the high 53 of bits(). */
    double operator()(std::uint64_t particle,
                      std::uint64_t dimension) const
    {
        return (double)(bits(particle, dimension) >> 11) * (1. / 9007199254740992.);
    }

    /** @brief The uniform 64-bit hash operator() is drawn from. */
    std::uint64_t bits(std::uint64_t particle,
                       std::uint64_t dimension) const
    {
        return mix64(mix64(_base ^ mix64(particle)) + dimension);
    }

    /** @brief What bits() mixes each particle with, for a device to draw the same numbers. */
    std::uint64_t base() const
    {
        return _base;
    }

    static std::uint64_t mix64(std::uint64_t z)
    {
        z += 0x9E3779B97F4A7C15ull;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;

        return z ^ (z >> 31);
    }

private:
    std::uint64_t _base;
};

/**
 * @brief What every particle emitter shares: unique ids from the detail attribute
 * kGeoParticleDetailNextId, an exact birth count over many substeps from the fractional count
 * carried in a detail attribute, and the life, age, force, dead and mass a particle is born with.
 **/
namespace GeoParticleBirth {
/**
 * @brief GeoParticles::prepare(), then life at +infinity on the particles already there when they
 * have none, so they do not die of age. Throws as GeoParticles::prepare().
 **/
void prepare(GeoDetailBuilder& particles);

/**
 * @brief How many particles step gives birth to: the whole part of birthRate per second times the
 * step's seconds plus the fraction the substep before left in step.carryAttribute, plus
 * impulseCount on substep 0. *carry receives the fraction left over, for finish().
 **/
GeoIndex count(const GeoDetail& particles,
               const GeoParticleBirthStep& step,
               double birthRate,
               int impulseCount,
               double* carry);

/** @brief The id the next particle born takes: kGeoParticleDetailNextId, else one past the largest id. */
std::int64_t nextId(const GeoDetail& particles);

/** @brief life plus or minus up to variance, from random in [0, 1), never below zero. */
float lifeOf(double life,
             double variance,
             double random);

/** @brief Stores the fraction carried to the next substep and the id the next particle takes. */
void finish(GeoDetailBuilder& particles,
            const GeoParticleBirthStep& step,
            double carry,
            std::int64_t nextId);

/**
 * @brief The step a node named fullName gives birth in at time: the loop variables frame, substep
 * and dt of context when it has them, otherwise one frame, the frame at time. The emitter and the
 * carry attribute come from fullName.
 **/
GeoParticleBirthStep stepFromContext(const std::string& fullName,
                                     double time,
                                     double fps,
                                     const RenderContext* context);

/** @brief The loop variables stepFromContext() reads. */
void addContextReads(RenderContextReadSet* reads);

/** @brief Sets the attributes of a newborn particle that the particles own, besides P and v. */
class Writer {
public:
    /** @brief With writeMass, mass is set to 1 when the particles have it. */
    Writer(GeoDetailBuilder& particles,
           bool writeMass);

    /** @brief id, age 0, life, force 0, dead 0 and, as the constructor says, mass 1. */
    void write(std::size_t offset,
               std::int64_t id,
               float life) const;

private:
    GeoAttribute* _id = nullptr;
    GeoAttribute* _age = nullptr;
    GeoAttribute* _life = nullptr;
    GeoAttribute* _force = nullptr;
    GeoAttribute* _dead = nullptr;
    GeoAttribute* _mass = nullptr;
};
} // namespace GeoParticleBirth

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoParticleBirth_h
