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

#ifndef Engine_Nodes_Scene_Utility_UtilitySubdiv_h
#define Engine_Nodes_Scene_Utility_UtilitySubdiv_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/vt/array.h>
#include <pxr/imaging/pxOsd/meshTopology.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityDicing.h"

// Render setting keys and their value types: subdivisionSurfaces bool, dicingRate float,
// maxSubdivisionLevel int, adaptiveSpace TfToken (pixel or object), dicingCamera std::string,
// offscreenDicingScale float, maxSubdivTriangles int. natron:dicingRate is a constant float primvar.
#define kUtilitySettingSubdivisionSurfaces "subdivisionSurfaces"
#define kUtilitySettingDicingRate "dicingRate"
#define kUtilitySettingMaxSubdivisionLevel "maxSubdivisionLevel"
#define kUtilitySettingAdaptiveSpace "adaptiveSpace"
#define kUtilitySettingDicingCamera "dicingCamera"
#define kUtilitySettingOffscreenDicingScale "offscreenDicingScale"
#define kUtilitySettingMaxSubdivTriangles "maxSubdivTriangles"
#define kUtilityAdaptiveSpacePixel "pixel"
#define kUtilityAdaptiveSpaceObject "object"
#define kUtilityPrimvarDicingRate "natron:dicingRate"
#define kUtilityDefaultDicingRate 1.f
#define kUtilityDefaultMaxSubdivisionLevel 12
#define kUtilityDefaultOffscreenDicingScale 4.f

NATRON_NAMESPACE_ENTER

class UtilitySubdivTessellation;

/**
 * @brief A cage's limit surfaces, one per face for its vertex data, its varying data and each of its
 * face-varying channels, built by OpenSubdiv's Bfr. They depend on the topology alone, so they are
 * shared through a process-wide cache keyed by topology and face-varying channels: instances of one
 * cage, its later point edits, its motion samples and every dicing of it never build them again.
 * Immutable once made. MT-safe.
 **/
class UtilitySubdivSurfaces {
public:
    static const std::size_t kDefaultMaxTriangles = 50000000;

    struct Stats {
        // Surface builds begun, whether finished, failed or stopped; a caller joining one does not count.
        std::size_t buildsStarted = 0;
        std::size_t surfaceBuilds = 0;
        // Dicings begun, whether finished, failed or stopped; tessellations counts those finished.
        std::size_t tessellationsStarted = 0;
        std::size_t tessellations = 0;
        std::size_t evaluations = 0;
        std::size_t cachedEntries = 0;
        std::size_t cachedBytes = 0;
        // Shared builds still held for callers that may join them.
        std::size_t buildingJobs = 0;
    };

    // Polled while building, dicing or evaluating, from any thread: true asks the work to end. Must be MT-safe.
    typedef std::function<bool()> StopCheck;

    enum class Outcome {
        Done,
        Failed,
        Stopped,
    };

    struct Impl;

    explicit UtilitySubdivSurfaces(std::unique_ptr<Impl> impl);
    ~UtilitySubdivSurfaces();

    /**
     * @brief The surfaces of topology, from the cache or built now. Each entry of faceVaryingIndices is
     * one face-varying channel's value index per face-vertex. Null, with error set, when the scheme is
     * none or Bfr cannot build a face's surface; the error then names the face.
     **/
    static std::shared_ptr<const UtilitySubdivSurfaces> get(const PXR_NS::PxOsdMeshTopology& topology,
                                                            const std::vector<PXR_NS::VtIntArray>& faceVaryingIndices,
                                                            std::string* error);
    /**
     * @brief As above, ending soon after stopped returns true: the caller gets Stopped back within a
     * poll interval however long the build would take, and nothing is cached for it. A long build is
     * shared by every caller asking for it while it runs and halts once none waits, so a caller
     * asking again before then resumes it.
     **/
    static std::shared_ptr<const UtilitySubdivSurfaces> get(const PXR_NS::PxOsdMeshTopology& topology,
                                                            const std::vector<PXR_NS::VtIntArray>& faceVaryingIndices,
                                                            const StopCheck& stopped,
                                                            Outcome* outcome,
                                                            std::string* error);

    // Whether indices gives a face-varying channel a value for every face-vertex of topology.
    static bool faceVaryingChannelFits(const PXR_NS::PxOsdMeshTopology& topology,
                                       const PXR_NS::VtIntArray& indices);

    static Stats stats();
    static void setCacheBudget(std::size_t bytes);
    static void clearCache();

    std::size_t coarsePointCount() const;
    std::size_t faceCount() const;
    std::size_t edgeCount() const;
    // The faces and edges the rates of a dicing are given for.
    const UtilityDicingTopology& dicingTopology() const;
    int faceVaryingChannelCount() const;
    std::size_t coarseFaceVaryingCount(int channel) const;
    // Whether the surface is curved, so that its dicing carries limit normals; bilinear is faceted.
    bool smooth() const;
    std::size_t memoryBytes() const;

private:
    friend class UtilitySubdivTessellation;

    std::unique_ptr<Impl> _imp;
};

typedef std::shared_ptr<const UtilitySubdivSurfaces> UtilitySubdivSurfacesPtr;

/**
 * @brief Surfaces diced to triangles at a rate per cage edge. A cage vertex and the points along a
 * cage edge are one point however many faces share them, so faces meet without cracks whatever their
 * rates. Holds its surfaces, so it can be evaluated again for new cage points or motion samples
 * without dicing again. Immutable once made. MT-safe.
 **/
class UtilitySubdivTessellation {
public:
    typedef UtilitySubdivSurfaces::StopCheck StopCheck;
    typedef UtilitySubdivSurfaces::Outcome Outcome;

    struct Impl;

    explicit UtilitySubdivTessellation(std::unique_ptr<Impl> impl);
    ~UtilitySubdivTessellation();

    /**
     * @brief Dices surfaces with edgeRates segments along each cage edge, indexed as the dicing
     * topology's edges, and faceRates across each face's interior, or rates Bfr infers from the edges
     * when faceRates is empty. Rates below 1 count as 1. Null, with error set, when a rate list does
     * not fit the cage; null with Stopped soon after stopped returns true.
     **/
    static std::shared_ptr<const UtilitySubdivTessellation> make(const UtilitySubdivSurfacesPtr& surfaces,
                                                                 const std::vector<int>& edgeRates,
                                                                 const std::vector<int>& faceRates,
                                                                 const StopCheck& stopped,
                                                                 Outcome* outcome,
                                                                 std::string* error);

    const UtilitySubdivSurfacesPtr& surfaces() const;
    std::size_t coarsePointCount() const;
    std::size_t refinedPointCount() const;
    // Into the refined points, wound as the cage's faces are.
    const PXR_NS::VtVec3iArray& triangles() const;
    // The cage face each triangle comes from.
    const PXR_NS::VtIntArray& coarseFaces() const;
    int faceVaryingChannelCount() const;
    // Each face's points have face-varying values of their own, so a seam stays split.
    std::size_t refinedFaceVaryingCount(int channel) const;
    // Per triangle, the refined face-varying value of each corner in channel.
    const PXR_NS::VtVec3iArray& faceVaryingTriangles(int channel) const;
    std::size_t memoryBytes() const;

    /**
     * @brief The refined points on the limit surface of coarse, with unit limit normals there.
     * Normals stay empty for the bilinear scheme, whose surface is faceted, and both stay empty when
     * coarse holds fewer points than the cage.
     **/
    void evaluate(const PXR_NS::VtVec3fArray& coarse,
                  PXR_NS::VtVec3fArray* points,
                  PXR_NS::VtVec3fArray* normals) const;
    // As above, unless stopped returns true first: then false, with points and normals left alone.
    bool evaluate(const PXR_NS::VtVec3fArray& coarse,
                  PXR_NS::VtVec3fArray* points,
                  PXR_NS::VtVec3fArray* normals,
                  const StopCheck& stopped) const;

    /**
     * @brief Carries count coarse values of width floats each to the refined ones in dst, which must hold
     * as many as the tessellation gives. Vertex values follow the surface's rules, varying ones
     * interpolate linearly. Returns false when count is below the coarse count, leaving dst alone, or
     * when stopped returns true first, leaving dst partly written.
     **/
    bool interpolateVertex(const float* src,
                           std::size_t count,
                           int width,
                           float* dst,
                           const StopCheck& stopped = StopCheck()) const;
    bool interpolateVarying(const float* src,
                            std::size_t count,
                            int width,
                            float* dst,
                            const StopCheck& stopped = StopCheck()) const;
    bool interpolateFaceVarying(int channel,
                                const float* src,
                                std::size_t count,
                                int width,
                                float* dst,
                                const StopCheck& stopped = StopCheck()) const;

    // Empty when coarse holds fewer values than the cage has points, or when stopped.
    template <class T>
    PXR_NS::VtArray<T> interpolate(const PXR_NS::VtArray<T>& coarse,
                                   bool varying,
                                   const StopCheck& stopped = StopCheck()) const
    {
        PXR_NS::VtArray<T> refined(refinedPointCount());
        const float* src = reinterpret_cast<const float*>(coarse.cdata());
        float* dst = reinterpret_cast<float*>(refined.data());
        const int width = static_cast<int>(sizeof(T) / sizeof(float));
        const bool done = varying ? interpolateVarying(src, coarse.size(), width, dst, stopped) : interpolateVertex(src, coarse.size(), width, dst, stopped);

        return done ? refined : PXR_NS::VtArray<T>();
    }

    // Empty when coarse holds fewer values than the channel indexes, or when stopped.
    template <class T>
    PXR_NS::VtArray<T> interpolateFaceVarying(int channel,
                                              const PXR_NS::VtArray<T>& coarse,
                                              const StopCheck& stopped = StopCheck()) const
    {
        PXR_NS::VtArray<T> refined(refinedFaceVaryingCount(channel));
        const bool done = interpolateFaceVarying(channel, reinterpret_cast<const float*>(coarse.cdata()), coarse.size(), static_cast<int>(sizeof(T) / sizeof(float)), reinterpret_cast<float*>(refined.data()), stopped);

        return done ? refined : PXR_NS::VtArray<T>();
    }

private:
    std::unique_ptr<Impl> _imp;
};

typedef std::shared_ptr<const UtilitySubdivTessellation> UtilitySubdivTessellationPtr;

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilitySubdiv_h
