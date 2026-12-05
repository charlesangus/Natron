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

#include "GeoParticles.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <vector>

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoIndexMap.h"
#include "Engine/Geo/GeoPage.h"

NATRON_NAMESPACE_ENTER

namespace {

static_assert(GeoIndexMap::kPageShift == (int)kGeoPageBits, "point pages and attribute pages must line up");

// A page holds a few hundred to a thousand points: two pages are already worth sharing out.
constexpr std::size_t kMinParallelPages = 2;

const GeoAttribute*
findPointAttribute(const GeoDetailBuilder& builder,
                   const char* name)
{
    return builder.detail().findAttribute(eGeoAttribClassPoint, name);
}

GeoAttribute*
writablePointAttribute(GeoDetailBuilder& builder,
                       const char* name)
{
    GeoAttribute* attribute = builder.attributeForWriting(eGeoAttribClassPoint, name);

    if (attribute) {
        attribute->makePageTableUnique();
    }

    return attribute;
}

void
checkType(const GeoAttribute* attribute,
          GeoStorageEnum storage,
          int tupleSize,
          const char* what)
{
    if (attribute && ((attribute->storage() != storage) || (attribute->tupleSize() != tupleSize) || attribute->isArray())) {
        throw std::invalid_argument(std::string("the point attribute '") + attribute->name() + "' must be " + what);
    }
}

void
checkTypes(const GeoDetailBuilder& builder)
{
    checkType(findPointAttribute(builder, kGeoParticleAttrVelocity), eGeoStorageFloat32, 3, "a float vector");
    checkType(findPointAttribute(builder, kGeoParticleAttrForce), eGeoStorageFloat32, 3, "a float vector");
    checkType(findPointAttribute(builder, kGeoParticleAttrMass), eGeoStorageFloat32, 1, "a float");
    checkType(findPointAttribute(builder, kGeoParticleAttrAge), eGeoStorageFloat32, 1, "a float");
    checkType(findPointAttribute(builder, kGeoParticleAttrLife), eGeoStorageFloat32, 1, "a float");
    checkType(findPointAttribute(builder, kGeoParticleAttrDead), eGeoStorageInt32, 1, "an int");
    checkType(findPointAttribute(builder, kGeoParticleAttrId), eGeoStorageInt32, 1, "an int");
}

template <typename T>
GeoPageView<T>
readPage(const GeoAttribute& attribute,
         std::size_t page)
{
    const GeoPage& p = *attribute.values().page(page);

    return GeoPageView<T> { page, page << kGeoPageBits, attribute.pageElementCount(page), attribute.tupleSize(), p.isConstant(),
                            reinterpret_cast<const T*>(p.data()) };
}

// f(page) for every page of points, in parallel. Pages never share an element, so the writes of
// one page's call never touch another's.
template <typename F>
void
forEachPointPage(const GeoDetailBuilder& builder,
                 F&& f)
{
    const std::size_t pages = (std::size_t)builder.detail().pointMap().pageCount();

    geoParallelFor(pages, [&](std::size_t page) { f(page); }, kMinParallelPages);
}

// g(indexInPage, index) for every live point of page, in index order.
template <typename G>
void
forEachLiveInPage(const GeoIndexMap& map,
                  std::size_t page,
                  G&& g)
{
    map.forEachLiveRunInPage((GeoOffset)page, [&](GeoIndex index, GeoOffset offset, GeoOffset count) {
        const std::size_t first = (std::size_t)(offset & GeoIndexMap::kPageMask);
        for (std::size_t i = 0; i < (std::size_t)count; ++i) {
            g(first + i, index + (GeoIndex)i);
        }
    });
}

GeoAttributeDesc
floatDesc(const char* name,
          int tupleSize,
          GeoTypeInfoEnum typeInfo)
{
    GeoAttributeDesc desc;

    desc.name = name;
    desc.storage = eGeoStorageFloat32;
    desc.tupleSize = tupleSize;
    desc.typeInfo = typeInfo;

    return desc;
}

GeoAttributeDesc
intDesc(const char* name)
{
    GeoAttributeDesc desc;

    desc.name = name;
    desc.storage = eGeoStorageInt32;
    desc.tupleSize = 1;

    return desc;
}

template <typename T>
void
integrateAs(GeoDetailBuilder& builder,
            GeoParticleIntegratorEnum integrator,
            float dt)
{
    GeoAttribute& position = builder.positionForWriting();
    position.makePageTableUnique();
    GeoAttribute* velocity = writablePointAttribute(builder, kGeoParticleAttrVelocity);
    const GeoAttribute* force = findPointAttribute(builder, kGeoParticleAttrForce);
    const GeoAttribute* mass = findPointAttribute(builder, kGeoParticleAttrMass);
    const GeoIndexMap& map = builder.detail().pointMap();

    if (!velocity || !force) {
        return;
    }
    const float halfDtSquared = 0.5f * dt * dt;
    forEachPointPage(builder, [&](std::size_t page) {
        T* p = position.pageForWriting<T>(page);
        float* v = velocity->pageForWriting<float>(page);
        const GeoPageView<float> f = readPage<float>(*force, page);
        const GeoPageView<float> m = mass ? readPage<float>(*mass, page) : GeoPageView<float> {};
        forEachLiveInPage(map, page, [&](std::size_t i, GeoIndex) {
            const float pointMass = mass ? *m.tuple(i) : 1.f;
            const float* pointForce = f.tuple(i);
            T* pointP = p + 3 * i;
            float* pointV = v + 3 * i;
            for (int c = 0; c < 3; ++c) {
                // A massless point would accelerate without bound; it coasts instead.
                const float a = (pointMass > 0.f) ? pointForce[c] / pointMass : 0.f;
                switch (integrator) {
                case eGeoParticleIntegratorEuler:
                    pointP[c] += (T)(pointV[c] * dt);
                    pointV[c] += a * dt;
                    break;
                case eGeoParticleIntegratorConstantAcceleration:
                    pointP[c] += (T)(pointV[c] * dt + a * halfDtSquared);
                    pointV[c] += a * dt;
                    break;
                case eGeoParticleIntegratorSymplecticEuler:
                default:
                    pointV[c] += a * dt;
                    pointP[c] += (T)(pointV[c] * dt);
                    break;
                }
            }
        });
    });
}

template <typename T>
void
flattenAs(GeoDetailBuilder& builder)
{
    GeoAttribute& position = builder.positionForWriting();
    position.makePageTableUnique();
    GeoAttribute* velocity = writablePointAttribute(builder, kGeoParticleAttrVelocity);
    const GeoIndexMap& map = builder.detail().pointMap();

    forEachPointPage(builder, [&](std::size_t page) {
        T* p = position.pageForWriting<T>(page);
        float* v = velocity ? velocity->pageForWriting<float>(page) : nullptr;
        forEachLiveInPage(map, page, [&](std::size_t i, GeoIndex) {
            p[3 * i + 2] = (T)0;
            if (v) {
                v[3 * i + 2] = 0.f;
            }
        });
    });
}

void
clearForceZ(GeoDetailBuilder& builder)
{
    GeoAttribute* force = writablePointAttribute(builder, kGeoParticleAttrForce);
    const GeoIndexMap& map = builder.detail().pointMap();

    if (!force) {
        return;
    }
    forEachPointPage(builder, [&](std::size_t page) {
        float* f = force->pageForWriting<float>(page);
        forEachLiveInPage(map, page, [&](std::size_t i, GeoIndex) { f[3 * i + 2] = 0.f; });
    });
}

} // anonymous namespace

namespace GeoParticles {

void
prepare(GeoDetailBuilder& builder)
{
    checkTypes(builder);

    if (!findPointAttribute(builder, kGeoParticleAttrVelocity)) {
        builder.addAttribute(eGeoAttribClassPoint, floatDesc(kGeoParticleAttrVelocity, 3, eGeoTypeInfoVector));
    }
    if (!findPointAttribute(builder, kGeoParticleAttrForce)) {
        builder.addAttribute(eGeoAttribClassPoint, floatDesc(kGeoParticleAttrForce, 3, eGeoTypeInfoVector));
    }
    if (!findPointAttribute(builder, kGeoParticleAttrAge)) {
        builder.addAttribute(eGeoAttribClassPoint, floatDesc(kGeoParticleAttrAge, 1, eGeoTypeInfoNone));
    }
    if (!findPointAttribute(builder, kGeoParticleAttrId)) {
        builder.addAttribute(eGeoAttribClassPoint, intDesc(kGeoParticleAttrId));
        GeoAttribute* id = writablePointAttribute(builder, kGeoParticleAttrId);
        const GeoIndexMap& map = builder.detail().pointMap();
        forEachPointPage(builder, [&](std::size_t page) {
            std::int32_t* ids = id->pageForWriting<std::int32_t>(page);
            forEachLiveInPage(map, page, [&](std::size_t i, GeoIndex index) { ids[i] = (std::int32_t)index; });
        });
    }
}

void
integrate(GeoDetailBuilder& builder,
          GeoParticleIntegratorEnum integrator,
          float dt)
{
    if (builder.detail().pointPrecision64()) {
        integrateAs<double>(builder, integrator, dt);
    } else {
        integrateAs<float>(builder, integrator, dt);
    }
}

void
advanceAge(GeoDetailBuilder& builder,
           float dt)
{
    GeoAttribute* age = writablePointAttribute(builder, kGeoParticleAttrAge);
    const GeoIndexMap& map = builder.detail().pointMap();

    if (!age) {
        return;
    }
    forEachPointPage(builder, [&](std::size_t page) {
        float* ages = age->pageForWriting<float>(page);
        forEachLiveInPage(map, page, [&](std::size_t i, GeoIndex) { ages[i] += dt; });
    });
}

GeoIndex
markDead(GeoDetailBuilder& builder)
{
    if (!findPointAttribute(builder, kGeoParticleAttrLife) || !findPointAttribute(builder, kGeoParticleAttrAge)) {
        return 0;
    }
    if (!findPointAttribute(builder, kGeoParticleAttrDead)) {
        builder.addAttribute(eGeoAttribClassPoint, intDesc(kGeoParticleAttrDead));
    }
    GeoAttribute* dead = writablePointAttribute(builder, kGeoParticleAttrDead);
    const GeoAttribute* age = findPointAttribute(builder, kGeoParticleAttrAge);
    const GeoAttribute* life = findPointAttribute(builder, kGeoParticleAttrLife);
    const GeoIndexMap& map = builder.detail().pointMap();
    std::vector<GeoIndex> marked((std::size_t)map.pageCount(), 0);

    forEachPointPage(builder, [&](std::size_t page) {
        std::int32_t* deads = dead->pageForWriting<std::int32_t>(page);
        const GeoPageView<float> ages = readPage<float>(*age, page);
        const GeoPageView<float> lives = readPage<float>(*life, page);
        GeoIndex count = 0;
        forEachLiveInPage(map, page, [&](std::size_t i, GeoIndex) {
            const float pointLife = *lives.tuple(i);
            if ((deads[i] == 0) && (pointLife != std::numeric_limits<float>::infinity()) && (*ages.tuple(i) > pointLife)) {
                deads[i] = 1;
                ++count;
            }
        });
        marked[page] = count;
    });

    GeoIndex total = 0;
    for (GeoIndex count : marked) {
        total += count;
    }

    return total;
}

GeoIndex
removeDead(GeoDetailBuilder& builder)
{
    const GeoAttribute* dead = findPointAttribute(builder, kGeoParticleAttrDead);

    if (!dead) {
        return 0;
    }
    const GeoIndexMap& map = builder.detail().pointMap();
    std::vector<std::vector<GeoOffset>> perPage((std::size_t)map.pageCount());

    forEachPointPage(builder, [&](std::size_t page) {
        const GeoPageView<std::int32_t> deads = readPage<std::int32_t>(*dead, page);
        if (deads.constant && (*deads.values == 0)) {
            return;
        }
        forEachLiveInPage(map, page, [&](std::size_t i, GeoIndex) {
            if (*deads.tuple(i) != 0) {
                perPage[page].push_back((GeoOffset)((page << kGeoPageBits) + i));
            }
        });
    });

    std::vector<GeoOffset> offsets;
    for (const std::vector<GeoOffset>& page : perPage) {
        offsets.insert(offsets.end(), page.begin(), page.end());
    }
    if (offsets.empty()) {
        return 0;
    }
    const GeoIndex removed = builder.deletePoints(std::span<const GeoOffset>(offsets), eGeoPointDeleteDegenerate);
    builder.defragment();

    return removed;
}

void
clearForce(GeoDetailBuilder& builder)
{
    GeoAttribute* force = builder.attributeForWriting(eGeoAttribClassPoint, kGeoParticleAttrForce);

    if (force && (force->size() > 0)) {
        const std::array<float, 3> zero = { 0.f, 0.f, 0.f };
        force->fill<float>(0, force->size(), std::span<const float>(zero));
    }
}

void
flatten(GeoDetailBuilder& builder)
{
    checkTypes(builder);
    if (builder.detail().pointPrecision64()) {
        flattenAs<double>(builder);
    } else {
        flattenAs<float>(builder);
    }
}

void
step(GeoDetailBuilder& builder,
     GeoParticleIntegratorEnum integrator,
     float dt,
     bool planar)
{
    prepare(builder);
    if (planar) {
        clearForceZ(builder);
    }
    integrate(builder, integrator, dt);
    if (planar) {
        flatten(builder);
    }
    advanceAge(builder, dt);
    markDead(builder);
    removeDead(builder);
    clearForce(builder);
}

} // namespace GeoParticles

NATRON_NAMESPACE_EXIT
