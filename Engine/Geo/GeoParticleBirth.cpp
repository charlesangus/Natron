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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "GeoParticleBirth.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <variant>

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/RenderContext.h"

NATRON_NAMESPACE_ENTER

namespace {
GeoAttributeDesc
scalarDesc(const char* name,
           GeoStorageEnum storage)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = storage;

    return desc;
}

GeoAttribute&
detailAttribute(GeoDetailBuilder& particles,
                const std::string& name,
                GeoStorageEnum storage)
{
    return geoConformAttribute(particles, eGeoAttribClassDetail, scalarDesc(name.c_str(), storage));
}

bool
readDetailNumber(const GeoDetail& particles,
                 const std::string& name,
                 double* value)
{
    const GeoAttribute* a = particles.findAttribute(eGeoAttribClassDetail, name);

    if (!a || !geoIsNumeric(*a)) {
        return false;
    }
    double values[GeoAttribute::kMaxTupleSize];
    geoReadNumeric(*a, 0, std::span<double>(values, (std::size_t)a->tupleSize()));
    *value = values[0];

    return true;
}
} // anonymous namespace

namespace GeoParticleBirth {

void
prepare(GeoDetailBuilder& particles)
{
    GeoParticles::prepare(particles);
    if (!particles.detail().findAttribute(eGeoAttribClassPoint, kGeoParticleAttrLife)) {
        particles.addAttribute(eGeoAttribClassPoint, scalarDesc(kGeoParticleAttrLife, eGeoStorageFloat32));
        if (GeoAttribute* life = particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrLife)) {
            const float forever = std::numeric_limits<float>::infinity();
            life->fill<float>(0, life->size(), std::span<const float>(&forever, 1));
        }
    }
}

GeoIndex
count(const GeoDetail& particles,
      const GeoParticleBirthStep& step,
      double birthRate,
      int impulseCount,
      double* carry)
{
    // The fraction of a particle left over is carried to the next substep, so that the count
    // over the simulation is the rate times its length whatever the substeps.
    double carried = 0.;
    if (readDetailNumber(particles, step.carryAttribute, &carried) && !std::isfinite(carried)) {
        carried = 0.;
    }
    const double expected = carried + std::max(0., birthRate) * std::max(0., step.seconds);
    // The tolerance keeps a sum of rounded per-substep fractions that should be whole from
    // falling just short of it.
    const double whole = std::floor(expected + 1e-9 * std::max(1., expected));
    GeoIndex born = (GeoIndex)whole;
    if (carry) {
        *carry = expected - whole;
    }
    if (step.substep == 0) {
        born += (GeoIndex)std::max(0, impulseCount);
    }

    return born;
}

std::int64_t
nextId(const GeoDetail& particles)
{
    double value = 0.;
    if (readDetailNumber(particles, kGeoParticleDetailNextId, &value)) {
        return (std::int64_t)value;
    }
    std::int64_t next = 0;
    if (const GeoAttribute* id = particles.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrId)) {
        particles.pointMap().forEachLive([&](GeoIndex,
                                             GeoOffset point) {
            next = std::max(next, (std::int64_t)id->get<std::int32_t>((std::size_t)point) + 1);
        });
    }

    return next;
}

float
lifeOf(double life,
       double variance,
       double random)
{
    return (float)std::max(0., life + variance * (2. * random - 1.));
}

void
finish(GeoDetailBuilder& particles,
       const GeoParticleBirthStep& step,
       double carry,
       std::int64_t nextId)
{
    detailAttribute(particles, step.carryAttribute, eGeoStorageFloat64).set<double>(0, carry);
    detailAttribute(particles, kGeoParticleDetailNextId, eGeoStorageInt32).set<std::int32_t>(0, (std::int32_t)nextId);
}

GeoParticleBirthStep
stepFromContext(const std::string& fullName,
                double time,
                double fps,
                const RenderContext* context)
{
    GeoParticleBirthStep step;
    double frames = 1.;

    step.frame = (std::int64_t)std::floor(time);
    if (context) {
        if (const RenderContextValue* value = context->find(RenderContextName::loop("frame"))) {
            if (const std::int64_t* frame = std::get_if<std::int64_t>(value)) {
                step.frame = *frame;
            }
        }
        if (const RenderContextValue* value = context->find(RenderContextName::loop("substep"))) {
            if (const std::int64_t* substep = std::get_if<std::int64_t>(value)) {
                step.substep = (int)*substep;
            }
        }
        if (const RenderContextValue* value = context->find(RenderContextName::loop("dt"))) {
            if (const double* dt = std::get_if<double>(value)) {
                frames = *dt;
            }
        }
    }
    step.seconds = (fps > 0.) ? frames / fps : 0.;
    // FNV-1a: stable across runs and standard libraries, unlike std::hash.
    std::uint64_t emitter = 0xcbf29ce484222325ull;
    for (unsigned char c : fullName) {
        emitter = (emitter ^ c) * 0x100000001b3ull;
    }
    step.emitter = emitter;
    step.carryAttribute = kGeoParticleDetailCarryPrefix + geoEncodeAttribName(fullName);

    return step;
}

void
addContextReads(RenderContextReadSet* reads)
{
    reads->add(RenderContextName::loop("frame"));
    reads->add(RenderContextName::loop("substep"));
    reads->add(RenderContextName::loop("dt"));
}

Writer::Writer(GeoDetailBuilder& particles,
               bool writeMass)
    : _id(particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrId))
    , _age(particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrAge))
    , _life(particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrLife))
    , _force(particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrForce))
    , _dead(particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrDead))
    , _mass(writeMass ? particles.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrMass) : nullptr)
{
}

void
Writer::write(std::size_t offset,
              std::int64_t id,
              float life) const
{
    if (_id) {
        _id->set<std::int32_t>(offset, (std::int32_t)id);
    }
    if (_age) {
        _age->set<float>(offset, 0.f);
    }
    if (_life) {
        _life->set<float>(offset, life);
    }
    if (_force) {
        const float zero[3] = { 0.f, 0.f, 0.f };
        _force->setTuple<float>(offset, std::span<const float>(zero, 3));
    }
    if (_dead && geoIsNumeric(*_dead)) {
        const double zero[GeoAttribute::kMaxTupleSize] = {};
        geoWriteNumeric(*_dead, offset, std::span<const double>(zero, (std::size_t)_dead->tupleSize()));
    }
    if (_mass && geoIsNumeric(*_mass)) {
        double one[GeoAttribute::kMaxTupleSize];
        std::fill(one, one + _mass->tupleSize(), 1.);
        geoWriteNumeric(*_mass, offset, std::span<const double>(one, (std::size_t)_mass->tupleSize()));
    }
}

} // namespace GeoParticleBirth

NATRON_NAMESPACE_EXIT
