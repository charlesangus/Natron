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

#ifndef Engine_Nodes_Scene_Utility_Tracer_h
#define Engine_Nodes_Scene_Utility_Tracer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>

#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityScene.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Which casters may block which shadow rays: an instance c blocks ray r only when bit
 * rayLights[r] is set in the stride words from casterMasks + c * stride, so a light's shadows fall only
 * from the instances its shadow-link collection holds.
 **/
struct OcclusionFilter {
    const std::uint32_t* rayLights = nullptr;
    const std::uint32_t* casterMasks = nullptr;
    std::uint32_t stride = 0;
    // The instances casterMasks covers.
    std::size_t casterCount = 0;

    bool blocks(std::size_t ray,
                std::uint32_t caster) const
    {
        const std::uint32_t light = rayLights[ray];

        return ((casterMasks[static_cast<std::size_t>(caster) * stride + light / 32] >> (light % 32)) & 1u) != 0;
    }
};

/**
 * @brief Intersects batches of rays with a UtilityScene. The render pipeline sees only this, so an
 * executor can trace with whichever backend suits its device.
 *
 * update() must not overlap anything else. intersect() and occluded() may run concurrently with each
 * other.
 **/
class Tracer {
public:
    // What a hit's ids hold when its ray hit nothing.
    static constexpr std::uint32_t kNoHit = 0xffffffffu;

    // Arrays of count values. A ray only hits between tMin and tMax, measured along direction.
    struct RayBatch {
        const float* originX = nullptr;
        const float* originY = nullptr;
        const float* originZ = nullptr;
        const float* directionX = nullptr;
        const float* directionY = nullptr;
        const float* directionZ = nullptr;
        const float* tMin = nullptr;
        const float* tMax = nullptr;
        // Each ray's time over the shutter, from 0 at its open to 1 at its close; null is its centre.
        const float* time = nullptr;
        // The instance and primitive of the hit each ray leaves, as packRayFrom() in Kernels/UtilityTypes.slang
        // stores them; null for rays from no hit. A disc ignores the rays that leave it, as it faces every ray.
        const float* fromInstance = nullptr;
        const float* fromPrimitive = nullptr;
        std::size_t count = 0;

        std::uint32_t from(const float* stored,
                           std::size_t ray) const
        {
            std::uint32_t word = 0;

            if (stored) {
                std::memcpy(&word, stored + ray, sizeof(word));
            }

            return word - 1u;
        }
    };

    // One value per ray in each array.
    struct HitBatch {
        // Infinity on a miss.
        float* t = nullptr;
        // On a triangle, the position on it: (1 - u - v) * corner0 + u * corner1 + v * corner2. On a point, its
        // object-space unit normal as encodePointNormal() packs it: from the centre to the hit on a sphere, and
        // towards the ray's origin, which it faces, on a disc.
        float* u = nullptr;
        float* v = nullptr;
        // The geometry's position among the snapshot's geometries, in map order.
        std::uint32_t* geometry = nullptr;
        // The index into the snapshot's instances.
        std::uint32_t* instance = nullptr;
        // The index of the triangle in Geometry::triangles, or of the point in a points geometry's points.
        std::uint32_t* primitive = nullptr;
    };

    struct Stats {
        std::size_t geometryBuilds = 0;
        std::size_t geometryRefits = 0;
        std::size_t instanceSceneBuilds = 0;
        std::size_t instanceSceneUpdates = 0;
    };

    enum class Status {
        Ok,
        // stop ended the last update early.
        Stopped,
        // The device could not hold the structures or a batch; the message gives the sizes involved.
        OutOfMemory,
        // A table a kernel binds is larger than the device's storage buffer range; the message names it and the
        // range. More memory would not help, only a smaller scene.
        OverStorageRange,
        // The device lacks what the tracer needs, or the tracer could not be set up on it.
        Unsupported,
        DeviceLost,
        Failed,
    };

    struct Outcome {
        Status status = Status::Ok;
        std::string message;
    };

    // What a points geometry traces as. Pixel points are drawn by projecting them, so no ray meets them.
    enum class PointShape {
        Disc,
        Sphere,
        Pixel,
    };

    // Called for each point a ray of accumulatePoints() passes through, once per point, with the nearest t it meets
    // the point at.
    typedef std::function<void(std::size_t ray, std::uint32_t geometry, std::uint32_t instance, std::uint32_t point, float t)> PointVisitor;

    virtual ~Tracer() { }

    /**
     * @brief A unit normal packed into two floats, each in [-1, 1], by the octahedral mapping the shading
     * kernels unpack (Surface.slang's pointNormal()). A point's hit carries its normal this way, so that the
     * kernels need not know the shape it was traced as.
     **/
    static PXR_NS::GfVec2f encodePointNormal(const PXR_NS::GfVec3f& normal)
    {
        const float sum = std::fabs(normal[0]) + std::fabs(normal[1]) + std::fabs(normal[2]);
        PXR_NS::GfVec2f packed = sum > 0.f ? PXR_NS::GfVec2f(normal[0] / sum, normal[1] / sum) : PXR_NS::GfVec2f(0.f, 0.f);

        if (normal[2] < 0.f) {
            const PXR_NS::GfVec2f folded((1.f - std::fabs(packed[1])) * (packed[0] >= 0.f ? 1.f : -1.f),
                                         (1.f - std::fabs(packed[0])) * (packed[1] >= 0.f ? 1.f : -1.f));

            packed = folded;
        }

        return packed;
    }

    static PXR_NS::GfVec3f decodePointNormal(float u,
                                             float v)
    {
        PXR_NS::GfVec3f normal(u, v, 1.f - std::fabs(u) - std::fabs(v));
        const float fold = std::max(-normal[2], 0.f);

        normal[0] += normal[0] >= 0.f ? -fold : fold;
        normal[1] += normal[1] >= 0.f ? -fold : fold;

        return normal.GetNormalized();
    }

    /**
     * @brief How the next update() builds points geometries: as shape, and, when additive, apart from
     * the rest, so that intersect() and occluded() never meet them and accumulatePoints() alone does.
     * Pixel points are never traced. A tracer that draws no points ignores it.
     **/
    virtual void setPointMode(PointShape /*shape*/,
                              bool /*additive*/)
    {
    }

    /**
     * @brief Calls visit for every additive point each ray passes through between its tMin and tMax, from
     * the calling thread, in the order of the rays and, along each, of the instances and points, so that a sum
     * over the visits does not depend on the acceleration structure. Nothing when the last setPointMode() was not additive, or
     * the tracer draws no points.
     **/
    virtual void accumulatePoints(const RayBatch& /*rays*/,
                                  const PointVisitor& /*visit*/) const
    {
    }

    /**
     * @brief Brings the acceleration structures up to the snapshot, doing nothing for a version they
     * already hold. Uses at most threads threads, the caller included. Returns false when it did not
     * finish, because stop ended it or because it failed, as status() tells. Only another update may
     * be called after a false return, and it redoes what was left unfinished.
     **/
    virtual bool update(const UtilityScene::Snapshot& snapshot,
                        int threads,
                        const std::atomic<bool>* stop = nullptr)
        = 0;
    // The first failure since the last update() began, Stopped when stop ended it, or the reason the
    // tracer cannot run at all. Traces after a successful update may record a failure here too.
    virtual Outcome status() const = 0;
    virtual void intersect(const RayBatch& rays,
                           const HitBatch& hits) const
        = 0;
    // Writes 1 for each ray with anything in its way, 0 for the others. A filter with casterMasks
    // ignores the instances it says cannot block a ray.
    virtual void occluded(const RayBatch& rays,
                          std::uint8_t* blocked,
                          const OcclusionFilter* filter = nullptr) const
        = 0;
    virtual Stats stats() const = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_Tracer_h
