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

#include "UtilitySubdiv.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <iterator>
#include <limits>
#include <list>
#include <mutex>
#include <numeric>
#include <shared_mutex>
#include <system_error>
#include <thread>
#include <unordered_map>

#include <opensubdiv/bfr/refinerSurfaceFactory.h>
#include <opensubdiv/bfr/surface.h>
#include <opensubdiv/bfr/surfaceFactoryCache.h>
#include <opensubdiv/bfr/tessellation.h>
#include <opensubdiv/far/topologyLevel.h>
#include <opensubdiv/far/topologyRefiner.h>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include <pxr/base/gf/vec2i.h>
#include <pxr/base/tf/hash.h>
#include <pxr/imaging/pxOsd/refinerFactory.h>
#include <pxr/imaging/pxOsd/tokens.h>

PXR_NAMESPACE_USING_DIRECTIVE

namespace Bfr = OpenSubdiv::Bfr;
namespace Far = OpenSubdiv::Far;

NATRON_NAMESPACE_ENTER

typedef Bfr::Surface<float> Surface;

struct UtilitySubdivSurfaces::Impl {
    PxOsdMeshTopology topology;
    std::vector<VtIntArray> faceVaryingIndices;
    std::vector<std::size_t> coarseFaceVaryingCounts;
    std::size_t coarsePointCount = 0;
    bool smooth = true;
    UtilityDicingTopology dicing;
    // Per face, where its vertices start in faceVertices; one more entry ends the last face.
    std::vector<std::size_t> faceOffsets;
    std::vector<int> faceVertices;
    std::vector<Surface> vertex;
    std::vector<Surface> varying;
    // Face-major: face f's channel c is at f * channels + c, as Bfr initialises them together.
    std::vector<Surface> faceVarying;
    std::size_t bytes = 0;
};

struct UtilitySubdivTessellation::Impl {
    UtilitySubdivSurfacesPtr surfaces;
    // What surfaces holds, which only its friends may reach.
    const UtilitySubdivSurfaces::Impl* surfaceData = nullptr;
    // Per face, where its tessellation's coordinates start; one more entry ends the last face.
    std::vector<std::size_t> coordOffsets;
    std::vector<float> uv;
    // Per coordinate, the refined point it is.
    std::vector<int> pointOf;
    // Per coordinate, whether its face is the one that evaluates its point: a point on a shared edge
    // or vertex is evaluated once, so every face around it sees the same position.
    std::vector<unsigned char> owned;
    std::size_t refinedPointCount = 0;
    VtVec3iArray triangles;
    VtIntArray coarseFaces;
    // One face-varying value per coordinate, which every channel shares.
    VtVec3iArray faceVaryingTriangles;
    std::size_t bytes = 0;
};

namespace {
typedef UtilitySubdivSurfaces::StopCheck StopCheck;
typedef UtilitySubdivSurfaces::Outcome Outcome;
typedef Bfr::SurfaceFactoryCacheThreaded<std::shared_mutex, std::shared_lock<std::shared_mutex>, std::unique_lock<std::shared_mutex>> ThreadedCache;
typedef Bfr::RefinerSurfaceFactory<ThreadedCache> Factory;

const std::chrono::milliseconds kStopPoll(5);
// The faces in a chunk of a long loop, between two stop checks.
const int kChunk = 1 << 10;
// Faces dicing or evaluating together; a face can hold thousands of points, so this stays small.
const int kFaceGrain = 16;
// Below this many face-vertices the build takes less than a thread does to start, and runs on the caller's.
const std::size_t kThreadedFaceVertices = std::size_t(1) << 16;
// Inline Bfr storage for a surface's control point indices; more spill to the heap.
const int kInlineControlPoints = 20;

bool
never()
{
    return false;
}

template <class T>
std::size_t
arrayBytes(const VtArray<T>& array)
{
    return array.capacity() * sizeof(T);
}

template <class T>
std::size_t
vectorBytes(const std::vector<T>& vector)
{
    return vector.capacity() * sizeof(T);
}

std::size_t
topologyBytes(const PxOsdMeshTopology& topology)
{
    const PxOsdSubdivTags& tags = topology.GetSubdivTags();

    return arrayBytes(topology.GetFaceVertexCounts()) + arrayBytes(topology.GetFaceVertexIndices()) + arrayBytes(topology.GetHoleIndices())
        + arrayBytes(tags.GetCreaseIndices()) + arrayBytes(tags.GetCreaseLengths()) + arrayBytes(tags.GetCreaseWeights())
        + arrayBytes(tags.GetCornerIndices()) + arrayBytes(tags.GetCornerWeights());
}

// Bfr does not report its storage. An irregular surface's patch is shared by every surface of the
// same neighbourhood, so counting a patch-point by control-point matrix per surface over-counts it.
std::size_t
surfaceBytes(const Surface& surface)
{
    if (!surface.IsValid()) {
        return 0;
    }

    const std::size_t controlPoints = static_cast<std::size_t>(surface.GetNumControlPoints());
    std::size_t bytes = controlPoints > static_cast<std::size_t>(kInlineControlPoints) ? controlPoints * sizeof(int) : 0;

    if (!surface.IsRegular() && !surface.IsLinear()) {
        bytes += static_cast<std::size_t>(surface.GetNumPatchPoints()) * controlPoints * sizeof(float);
    }

    return bytes;
}

std::size_t
keyOf(const PxOsdMeshTopology& topology,
      const std::vector<VtIntArray>& faceVaryingIndices)
{
    std::size_t key = TfHash::Combine(topology.ComputeHash(), faceVaryingIndices.size());

    for (const VtIntArray& indices : faceVaryingIndices) {
        key = TfHash::Combine(key, TfHash()(indices));
    }

    return key;
}

void
lowerTo(std::atomic<int>* value,
        int candidate)
{
    int current = value->load();

    while (candidate < current && !value->compare_exchange_weak(current, candidate)) {
    }
}

struct CacheEntry {
    std::size_t key;
    UtilitySubdivSurfacesPtr surfaces;
};

/**
 * A build too long to make on the caller's thread, made on one of its own that every caller
 * asking for it joins while it runs. A stop only lets the caller go: the work halts once no caller
 * waits on it, so a frame stopped by an edit and synced again at once resumes the build rather
 * than starting it over, and an abandoned one ends at its next halt check.
 **/
struct Job {
    std::size_t key = 0;
    std::unique_ptr<UtilitySubdivSurfaces::Impl> imp;
    std::atomic<int> waiters { 0 };
    std::mutex mutex;
    std::condition_variable done;
    // Under mutex.
    bool finished = false;
    // Written before finished, read after it.
    Outcome outcome = Outcome::Failed;
    std::string error;
    // Under the cache's mutex, which also guards imp once the job has finished.
    UtilitySubdivSurfacesPtr made;
};

// Meshes hold their surfaces through their tessellations, so an evicted entry lives on while one still uses it.
struct Cache {
    std::mutex mutex;
    std::list<CacheEntry> entries;
    std::unordered_multimap<std::size_t, std::list<CacheEntry>::iterator> byKey;
    std::size_t bytes = 0;
    std::size_t budget = std::size_t(1) << 30;
    std::list<std::shared_ptr<Job>> building;
    std::atomic<std::size_t> buildsStarted { 0 };
    std::atomic<std::size_t> surfaceBuilds { 0 };
    std::atomic<std::size_t> tessellations { 0 };
    std::atomic<std::size_t> evaluations { 0 };

    void evict()
    {
        while (bytes > budget && !entries.empty()) {
            const CacheEntry& last = entries.back();
            auto range = byKey.equal_range(last.key);

            for (auto it = range.first; it != range.second; ++it) {
                if (it->second == std::prev(entries.end())) {
                    byKey.erase(it);
                    break;
                }
            }
            bytes -= last.surfaces->memoryBytes();
            entries.pop_back();
        }
    }
};

Cache&
cache()
{
    static Cache instance;

    return instance;
}

bool
sameSurfaces(const UtilitySubdivSurfaces::Impl& imp,
             const PxOsdMeshTopology& topology,
             const std::vector<VtIntArray>& faceVaryingIndices)
{
    return imp.topology == topology && imp.faceVaryingIndices == faceVaryingIndices;
}

// Null, with error set, when Bfr is not to be asked for the surfaces of topology.
std::unique_ptr<UtilitySubdivSurfaces::Impl>
prepare(const PxOsdMeshTopology& topology,
        const std::vector<VtIntArray>& faceVaryingIndices,
        std::string* error)
{
    const TfToken scheme = topology.GetScheme();

    if (scheme == PxOsdOpenSubdivTokens->none) {
        *error = "the scheme is none";

        return nullptr;
    }
    if (scheme != PxOsdOpenSubdivTokens->catmullClark && scheme != PxOsdOpenSubdivTokens->loop && scheme != PxOsdOpenSubdivTokens->bilinear) {
        *error = "unknown subdivision scheme " + scheme.GetString();

        return nullptr;
    }
    const VtIntArray& counts = topology.GetFaceVertexCounts();

    if (scheme == PxOsdOpenSubdivTokens->loop && std::any_of(counts.begin(), counts.end(), [](int n) { return n != 3; })) {
        *error = "Loop subdivision needs a mesh of triangles";

        return nullptr;
    }
    const PxOsdMeshTopologyValidation validation = topology.Validate();

    if (!validation) {
        *error = "OpenSubdiv rejects the topology";
        for (const PxOsdMeshTopologyValidation::Invalidation& invalidation : validation) {
            *error += ": " + invalidation.message;
            break;
        }

        return nullptr;
    }
    for (const VtIntArray& indices : faceVaryingIndices) {
        if (!UtilitySubdivSurfaces::faceVaryingChannelFits(topology, indices)) {
            *error = "a face-varying channel does not index every face-vertex";

            return nullptr;
        }
    }

    std::unique_ptr<UtilitySubdivSurfaces::Impl> imp(new UtilitySubdivSurfaces::Impl);

    imp->topology = topology;
    imp->faceVaryingIndices = faceVaryingIndices;
    imp->smooth = scheme != PxOsdOpenSubdivTokens->bilinear;
    imp->dicing.loop = scheme == PxOsdOpenSubdivTokens->loop;
    for (const VtIntArray& indices : faceVaryingIndices) {
        imp->coarseFaceVaryingCounts.push_back(indices.empty() ? 0 : static_cast<std::size_t>(*std::max_element(indices.begin(), indices.end())) + 1);
    }

    return imp;
}

std::size_t
ownedBytes(const UtilitySubdivSurfaces::Impl& imp,
           std::size_t surfaceHeapBytes)
{
    std::size_t bytes = sizeof(UtilitySubdivSurfaces) + sizeof(UtilitySubdivSurfaces::Impl) + topologyBytes(imp.topology)
        + imp.faceVaryingIndices.capacity() * sizeof(VtIntArray) + vectorBytes(imp.coarseFaceVaryingCounts) + arrayBytes(imp.dicing.faceSizes)
        + arrayBytes(imp.dicing.faceEdges) + vectorBytes(imp.dicing.diced) + arrayBytes(imp.dicing.edgeVertices) + vectorBytes(imp.faceOffsets)
        + vectorBytes(imp.faceVertices) + vectorBytes(imp.vertex) + vectorBytes(imp.varying) + vectorBytes(imp.faceVarying) + surfaceHeapBytes;

    for (const VtIntArray& indices : imp.faceVaryingIndices) {
        bytes += arrayBytes(indices);
    }

    return bytes;
}

// Fills what prepare() left of imp, checking halt between OpenSubdiv's calls and through the loops.
Outcome
buildInto(UtilitySubdivSurfaces::Impl* imp,
          const StopCheck& halt,
          std::string* error)
{
    const std::vector<VtIntArray>& faceVaryingIndices = imp->faceVaryingIndices;
    const PxOsdTopologyRefinerSharedPtr refiner
        = faceVaryingIndices.empty() ? PxOsdRefinerFactory::Create(imp->topology) : PxOsdRefinerFactory::Create(imp->topology, faceVaryingIndices);

    if (!refiner) {
        *error = "OpenSubdiv rejects the topology";

        return Outcome::Failed;
    }
    if (halt()) {
        return Outcome::Stopped;
    }

    // The refiner's own faces, rather than the topology's, so that windings and face-varying values
    // follow whatever the refiner made of the orientation.
    const Far::TopologyLevel& base = refiner->GetLevel(0);
    const int faceCount = base.GetNumFaces();
    const int edgeCount = base.GetNumEdges();
    UtilityDicingTopology& dicing = imp->dicing;

    imp->coarsePointCount = static_cast<std::size_t>(base.GetNumVertices());
    imp->faceOffsets.resize(static_cast<std::size_t>(faceCount) + 1);
    imp->faceVertices.resize(static_cast<std::size_t>(base.GetNumFaceVertices()));
    dicing.faceSizes.resize(static_cast<std::size_t>(faceCount));
    dicing.faceEdges.resize(imp->faceVertices.size());
    dicing.diced.assign(static_cast<std::size_t>(faceCount), 0);
    dicing.edgeVertices.resize(static_cast<std::size_t>(edgeCount));

    int* sizes = dicing.faceSizes.data();
    int* faceEdges = dicing.faceEdges.data();
    GfVec2i* edgeVertices = dicing.edgeVertices.data();
    std::size_t offset = 0;

    for (int face = 0; face < faceCount; ++face) {
        if (face % kChunk == 0 && halt()) {
            return Outcome::Stopped;
        }

        const Far::ConstIndexArray vertices = base.GetFaceVertices(face);
        const Far::ConstIndexArray edges = base.GetFaceEdges(face);

        imp->faceOffsets[face] = offset;
        sizes[face] = vertices.size();
        for (int i = 0; i < vertices.size(); ++i) {
            imp->faceVertices[offset + i] = vertices[i];
            faceEdges[offset + i] = edges[i];
        }
        offset += static_cast<std::size_t>(vertices.size());
    }
    imp->faceOffsets[faceCount] = offset;
    for (int edge = 0; edge < edgeCount; ++edge) {
        const Far::ConstIndexArray ends = base.GetEdgeVertices(edge);

        edgeVertices[edge] = GfVec2i(ends[0], ends[1]);
    }

    const int channels = static_cast<int>(faceVaryingIndices.size());
    std::vector<Bfr::SurfaceFactory::FVarID> channelIds(static_cast<std::size_t>(channels));

    std::iota(channelIds.begin(), channelIds.end(), 0);
    imp->vertex.resize(static_cast<std::size_t>(faceCount));
    imp->varying.resize(static_cast<std::size_t>(faceCount));
    imp->faceVarying.resize(static_cast<std::size_t>(faceCount) * channels);

    const Factory factory(*refiner, Factory::Options());
    std::atomic<bool> stop { false };
    std::atomic<int> failedFace { INT_MAX };
    std::atomic<std::size_t> heapBytes { 0 };
    unsigned char* diced = dicing.diced.data();

    tbb::parallel_for(tbb::blocked_range<int>(0, faceCount, kChunk / 8), [&](const tbb::blocked_range<int>& range) {
        if (stop.load() || halt()) {
            stop.store(true);

            return;
        }

        std::size_t bytes = 0;

        for (int face = range.begin(); face < range.end(); ++face) {
            if (!factory.FaceHasLimitSurface(face)) {
                continue;
            }

            Surface* faceVarying = channels > 0 ? &imp->faceVarying[static_cast<std::size_t>(face) * channels] : nullptr;

            if (!factory.InitSurfaces(face, &imp->vertex[face], faceVarying, channels > 0 ? channelIds.data() : nullptr, channels, &imp->varying[face])) {
                lowerTo(&failedFace, face);
                continue;
            }
            diced[face] = 1;
            bytes += surfaceBytes(imp->vertex[face]) + surfaceBytes(imp->varying[face]);
            for (int channel = 0; channel < channels; ++channel) {
                bytes += surfaceBytes(faceVarying[channel]);
            }
        }
        heapBytes += bytes;
    });
    if (stop.load()) {
        return Outcome::Stopped;
    }
    if (failedFace.load() != INT_MAX) {
        *error = "OpenSubdiv cannot make the surface of face " + std::to_string(failedFace.load());

        return Outcome::Failed;
    }

    imp->bytes = ownedBytes(*imp, heapBytes.load());

    return halt() ? Outcome::Stopped : Outcome::Done;
}

// Hydra's sync must not see OpenSubdiv's exceptions, so they fail the build instead.
void
runJob(const std::shared_ptr<Job>& job,
       const StopCheck& halt)
{
    Outcome outcome = Outcome::Failed;
    std::string error;

    try {
        outcome = buildInto(job->imp.get(), halt, &error);
    } catch (const std::exception& e) {
        error = std::string("OpenSubdiv failed: ") + e.what();
    } catch (...) {
        error = "OpenSubdiv failed";
    }
    {
        const std::lock_guard<std::mutex> l(job->mutex);

        job->outcome = outcome;
        job->error = error;
        job->finished = true;
    }
    job->done.notify_all();
}

// Which surface of a face carries which data.
enum class Data {
    Vertex,
    Varying,
    FaceVarying,
};

/**
 * Evaluates the coarse values src, of width floats each, at a tessellation's coordinates into dst:
 * per refined point for vertex and varying data, each from the face that owns it, and per
 * coordinate for face-varying data. With normals, also the unit normal at each refined point.
 * False when halt turned true first.
 **/
bool
evaluateAt(const UtilitySubdivTessellation::Impl& tess,
           Data data,
           int channel,
           const float* src,
           int width,
           float* dst,
           GfVec3f* normals,
           const StopCheck& halt)
{
    const UtilitySubdivSurfaces::Impl& surfaces = *tess.surfaceData;
    const int faceCount = static_cast<int>(surfaces.vertex.size());
    const int channels = static_cast<int>(surfaces.faceVaryingIndices.size());
    const Surface::PointDescriptor desc(width);
    std::atomic<bool> stop { false };

    tbb::parallel_for(tbb::blocked_range<int>(0, faceCount, kFaceGrain), [&](const tbb::blocked_range<int>& range) {
        if (stop.load() || halt()) {
            stop.store(true);

            return;
        }

        std::vector<float> patch;
        std::vector<float> derivatives(2 * static_cast<std::size_t>(width));

        for (int face = range.begin(); face < range.end(); ++face) {
            const std::size_t first = tess.coordOffsets[face];
            const std::size_t last = tess.coordOffsets[face + 1];

            if (first == last) {
                continue;
            }

            const Surface& surface = data == Data::Vertex ? surfaces.vertex[face]
                : data == Data::Varying                   ? surfaces.varying[face]
                                                          : surfaces.faceVarying[static_cast<std::size_t>(face) * channels + channel];

            if (!surface.IsValid()) {
                continue;
            }
            patch.resize(static_cast<std::size_t>(surface.GetNumPatchPoints()) * width);
            surface.PreparePatchPoints(src, desc, patch.data(), desc);
            for (std::size_t k = first; k < last; ++k) {
                if (data != Data::FaceVarying && !tess.owned[k]) {
                    continue;
                }

                const std::size_t index = data == Data::FaceVarying ? k : static_cast<std::size_t>(tess.pointOf[k]);
                float* out = dst + index * width;

                if (!normals) {
                    surface.Evaluate(&tess.uv[2 * k], patch.data(), desc, out);
                    continue;
                }

                float* du = derivatives.data();
                float* dv = du + width;

                surface.Evaluate(&tess.uv[2 * k], patch.data(), desc, out, du, dv);

                GfVec3f normal = GfCross(GfVec3f(du[0], du[1], du[2]), GfVec3f(dv[0], dv[1], dv[2]));
                const float length = normal.GetLength();

                normals[index] = length > 0.f ? normal / length : GfVec3f(0.f);
            }
        }
    });

    return !stop.load();
}
} // anon namespace

UtilitySubdivSurfaces::UtilitySubdivSurfaces(std::unique_ptr<Impl> impl)
    : _imp(std::move(impl))
{
}

UtilitySubdivSurfaces::~UtilitySubdivSurfaces()
{
}

UtilitySubdivSurfacesPtr
UtilitySubdivSurfaces::get(const PxOsdMeshTopology& topology,
                           const std::vector<VtIntArray>& faceVaryingIndices,
                           std::string* error)
{
    return get(topology, faceVaryingIndices, StopCheck(), nullptr, error);
}

UtilitySubdivSurfacesPtr
UtilitySubdivSurfaces::get(const PxOsdMeshTopology& topology,
                           const std::vector<VtIntArray>& faceVaryingIndices,
                           const StopCheck& stopped,
                           Outcome* outcome,
                           std::string* error)
{
    std::string ignored;
    Outcome ignoredOutcome;

    if (!error) {
        error = &ignored;
    }
    if (!outcome) {
        outcome = &ignoredOutcome;
    }
    *outcome = Outcome::Failed;
    Cache& c = cache();
    const std::size_t key = keyOf(topology, faceVaryingIndices);
    const auto find = [&]() -> UtilitySubdivSurfacesPtr {
        auto range = c.byKey.equal_range(key);

        for (auto it = range.first; it != range.second; ++it) {
            if (sameSurfaces(*it->second->surfaces->_imp, topology, faceVaryingIndices)) {
                c.entries.splice(c.entries.begin(), c.entries, it->second);

                return it->second->surfaces;
            }
        }

        return nullptr;
    };

    {
        std::lock_guard<std::mutex> l(c.mutex);

        if (UtilitySubdivSurfacesPtr found = find()) {
            *outcome = Outcome::Done;

            return found;
        }
    }

    const auto publish = [&](const UtilitySubdivSurfacesPtr& made) -> UtilitySubdivSurfacesPtr {
        if (UtilitySubdivSurfacesPtr found = find()) {
            return found;
        }
        if (made->memoryBytes() > c.budget) {
            return made;
        }
        c.entries.push_front(CacheEntry { key, made });
        c.byKey.emplace(key, c.entries.begin());
        c.bytes += made->memoryBytes();
        c.evict();

        return made;
    };
    const auto stoppedNow = [&]() -> UtilitySubdivSurfacesPtr {
        *outcome = Outcome::Stopped;
        *error = "building the surfaces was stopped";

        return nullptr;
    };

    if (topology.GetFaceVertexIndices().size() < kThreadedFaceVertices) {
        std::unique_ptr<Impl> imp = prepare(topology, faceVaryingIndices, error);

        if (!imp) {
            return nullptr;
        }

        ++c.buildsStarted;

        Outcome built = Outcome::Failed;

        try {
            built = buildInto(imp.get(), stopped ? stopped : StopCheck(never), error);
        } catch (const std::exception& e) {
            *error = std::string("OpenSubdiv failed: ") + e.what();
        } catch (...) {
            *error = "OpenSubdiv failed";
        }

        if (built == Outcome::Stopped) {
            return stoppedNow();
        }
        if (built == Outcome::Failed) {
            return nullptr;
        }
        ++c.surfaceBuilds;
        *outcome = Outcome::Done;

        const UtilitySubdivSurfacesPtr made = std::make_shared<const UtilitySubdivSurfaces>(std::move(imp));
        const std::lock_guard<std::mutex> l(c.mutex);

        return publish(made);
    }

    for (;;) {
        // Made outside the lock, as the surfaces are, so other prims' lookups do not wait on it.
        std::unique_ptr<Impl> prepared = prepare(topology, faceVaryingIndices, error);

        if (!prepared) {
            return nullptr;
        }

        std::shared_ptr<Job> job;
        bool started = false;

        {
            const std::lock_guard<std::mutex> l(c.mutex);

            if (UtilitySubdivSurfacesPtr found = find()) {
                *outcome = Outcome::Done;

                return found;
            }
            for (auto it = c.building.begin(); it != c.building.end();) {
                const std::shared_ptr<Job>& other = *it;

                if (!job && other->key == key && sameSurfaces(*other->imp, topology, faceVaryingIndices)) {
                    job = other;
                    ++job->waiters;
                    ++it;
                    continue;
                }

                bool idle = false;

                {
                    const std::lock_guard<std::mutex> jl(other->mutex);

                    idle = other->finished && other->waiters.load() == 0;
                }
                it = idle ? c.building.erase(it) : std::next(it);
            }
            if (!job) {
                job = std::make_shared<Job>();
                job->key = key;
                job->imp = std::move(prepared);
                job->waiters.store(1);
                c.building.push_back(job);
                ++c.buildsStarted;
                started = true;
            }
        }
        if (started) {
            try {
                std::thread([job]() {
                    runJob(job, [job]() { return job->waiters.load() == 0; });

                    // Callers join under the cache's mutex, so none can arrive once it is held and none waits.
                    Cache& building = cache();
                    const std::lock_guard<std::mutex> l(building.mutex);

                    if (job->waiters.load() == 0) {
                        building.building.remove(job);
                    }
                }).detach();
            } catch (const std::system_error&) {
                runJob(job, stopped ? stopped : StopCheck(never));
            }
        }
        {
            std::unique_lock<std::mutex> l(job->mutex);

            while (!job->finished) {
                if (stopped && stopped()) {
                    --job->waiters;

                    return stoppedNow();
                }
                if (stopped) {
                    job->done.wait_for(l, kStopPoll);
                } else {
                    job->done.wait(l);
                }
            }
        }
        --job->waiters;

        const std::lock_guard<std::mutex> l(c.mutex);

        c.building.remove(job);
        if (job->outcome == Outcome::Stopped) {
            // It halted for want of a caller before this one joined it, so the work starts again.
            if (stopped && stopped()) {
                return stoppedNow();
            }
            continue;
        }
        if (job->outcome == Outcome::Failed) {
            *error = job->error;

            return nullptr;
        }
        if (!job->made) {
            ++c.surfaceBuilds;
            job->made = publish(std::make_shared<const UtilitySubdivSurfaces>(std::move(job->imp)));
        }
        *outcome = Outcome::Done;

        return job->made;
    }
}

bool
UtilitySubdivSurfaces::faceVaryingChannelFits(const PxOsdMeshTopology& topology,
                                              const VtIntArray& indices)
{
    return indices.size() == topology.GetFaceVertexIndices().size() && std::none_of(indices.begin(), indices.end(), [](int i) { return i < 0; });
}

UtilitySubdivSurfaces::Stats
UtilitySubdivSurfaces::stats()
{
    Cache& c = cache();
    Stats stats;

    stats.buildsStarted = c.buildsStarted.load();
    stats.surfaceBuilds = c.surfaceBuilds.load();
    stats.tessellations = c.tessellations.load();
    stats.evaluations = c.evaluations.load();

    std::lock_guard<std::mutex> l(c.mutex);

    stats.cachedEntries = c.entries.size();
    stats.cachedBytes = c.bytes;
    stats.buildingJobs = c.building.size();

    return stats;
}

void
UtilitySubdivSurfaces::setCacheBudget(std::size_t bytes)
{
    Cache& c = cache();
    std::lock_guard<std::mutex> l(c.mutex);

    c.budget = bytes;
    c.evict();
}

void
UtilitySubdivSurfaces::clearCache()
{
    Cache& c = cache();
    std::lock_guard<std::mutex> l(c.mutex);

    c.entries.clear();
    c.byKey.clear();
    c.bytes = 0;
}

std::size_t
UtilitySubdivSurfaces::coarsePointCount() const
{
    return _imp->coarsePointCount;
}

std::size_t
UtilitySubdivSurfaces::faceCount() const
{
    return _imp->vertex.size();
}

std::size_t
UtilitySubdivSurfaces::edgeCount() const
{
    return _imp->dicing.edgeVertices.size();
}

const UtilityDicingTopology&
UtilitySubdivSurfaces::dicingTopology() const
{
    return _imp->dicing;
}

int
UtilitySubdivSurfaces::faceVaryingChannelCount() const
{
    return static_cast<int>(_imp->faceVaryingIndices.size());
}

std::size_t
UtilitySubdivSurfaces::coarseFaceVaryingCount(int channel) const
{
    return channel >= 0 && channel < faceVaryingChannelCount() ? _imp->coarseFaceVaryingCounts[channel] : 0;
}

bool
UtilitySubdivSurfaces::smooth() const
{
    return _imp->smooth;
}

std::size_t
UtilitySubdivSurfaces::memoryBytes() const
{
    return _imp->bytes;
}

UtilitySubdivTessellation::UtilitySubdivTessellation(std::unique_ptr<Impl> impl)
    : _imp(std::move(impl))
{
}

UtilitySubdivTessellation::~UtilitySubdivTessellation()
{
}

UtilitySubdivTessellationPtr
UtilitySubdivTessellation::make(const UtilitySubdivSurfacesPtr& surfaces,
                                const std::vector<int>& edgeRates,
                                const std::vector<int>& faceRates,
                                const StopCheck& stopped,
                                Outcome* outcome,
                                std::string* error)
{
    std::string ignored;
    Outcome ignoredOutcome;

    if (!error) {
        error = &ignored;
    }
    if (!outcome) {
        outcome = &ignoredOutcome;
    }
    *outcome = Outcome::Failed;
    if (!surfaces) {
        *error = "there are no surfaces to dice";

        return nullptr;
    }

    const UtilitySubdivSurfaces::Impl& data = *surfaces->_imp;
    const UtilityDicingTopology& dicing = data.dicing;
    const int faceCount = static_cast<int>(dicing.faceSizes.size());
    const std::size_t edgeCount = dicing.edgeVertices.size();

    if (edgeRates.size() != edgeCount) {
        *error = "the edge rates do not fit the cage's edges";

        return nullptr;
    }
    if (!faceRates.empty() && faceRates.size() != static_cast<std::size_t>(faceCount)) {
        *error = "the face rates do not fit the cage's faces";

        return nullptr;
    }

    const StopCheck halt = stopped ? stopped : StopCheck(never);
    const auto stoppedNow = [&]() -> UtilitySubdivTessellationPtr {
        *outcome = Outcome::Stopped;
        *error = "dicing was stopped";

        return nullptr;
    };
    const int* sizes = dicing.faceSizes.cdata();
    const int* faceEdges = dicing.faceEdges.cdata();
    const GfVec2i* edgeVertices = dicing.edgeVertices.cdata();
    Bfr::Tessellation::Options options;

    options.SetFacetSize(3);

    // The rates of a face's edges in its own order, then its interior's when one is given.
    const auto ratesOf = [&](int face, std::vector<int>* rates) {
        const std::size_t first = data.faceOffsets[face];
        const int n = sizes[face];

        rates->resize(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) {
            (*rates)[i] = std::max(1, edgeRates[faceEdges[first + i]]);
        }
        if (!faceRates.empty()) {
            rates->push_back(std::max(1, faceRates[face]));
        }
    };

    std::vector<int> coordCounts(static_cast<std::size_t>(faceCount), 0);
    std::vector<int> boundaryCounts(static_cast<std::size_t>(faceCount), 0);
    std::vector<int> facetCounts(static_cast<std::size_t>(faceCount), 0);
    std::atomic<bool> stop { false };
    std::atomic<int> failedFace { INT_MAX };

    tbb::parallel_for(tbb::blocked_range<int>(0, faceCount, kChunk / 8), [&](const tbb::blocked_range<int>& range) {
        if (stop.load() || halt()) {
            stop.store(true);

            return;
        }

        std::vector<int> rates;

        for (int face = range.begin(); face < range.end(); ++face) {
            if (!dicing.diced[face]) {
                continue;
            }
            ratesOf(face, &rates);

            const Bfr::Tessellation tessellation(data.vertex[face].GetParameterization(), static_cast<int>(rates.size()), rates.data(), options);
            int boundary = 0;

            for (int i = 0; i < sizes[face]; ++i) {
                boundary += rates[i];
            }
            if (!tessellation.IsValid() || tessellation.GetNumBoundaryCoords() != boundary) {
                lowerTo(&failedFace, face);
                continue;
            }
            coordCounts[face] = tessellation.GetNumCoords();
            boundaryCounts[face] = boundary;
            facetCounts[face] = tessellation.GetNumFacets();
        }
    });
    if (stop.load()) {
        return stoppedNow();
    }
    if (failedFace.load() != INT_MAX) {
        *error = "OpenSubdiv cannot dice face " + std::to_string(failedFace.load());

        return nullptr;
    }

    // Neighbouring faces must share the points along a common edge or the surface cracks, so edge
    // points run from the edge's first vertex whichever way a face walks it, and only the first face
    // to use a vertex or an edge evaluates its points.
    std::unique_ptr<Impl> imp(new Impl);
    std::vector<int> vertexPoint(data.coarsePointCount, -1);
    std::vector<int> vertexOwner(data.coarsePointCount, -1);
    std::vector<int> edgePoint(edgeCount, -1);
    std::vector<int> edgeOwner(edgeCount, -1);
    std::vector<int> interiorPoint(static_cast<std::size_t>(faceCount), -1);
    std::vector<std::size_t> facetOffsets(static_cast<std::size_t>(faceCount) + 1, 0);
    const long long limit = INT_MAX;
    long long points = 0;
    long long coords = 0;
    long long facets = 0;

    imp->coordOffsets.assign(static_cast<std::size_t>(faceCount) + 1, 0);
    for (int face = 0; face < faceCount; ++face) {
        if (face % kChunk == 0 && halt()) {
            return stoppedNow();
        }
        imp->coordOffsets[face] = static_cast<std::size_t>(coords);
        facetOffsets[face] = static_cast<std::size_t>(facets);
        if (!dicing.diced[face]) {
            continue;
        }

        const std::size_t first = data.faceOffsets[face];

        for (int i = 0; i < sizes[face]; ++i) {
            const int vertex = data.faceVertices[first + i];

            if (vertexPoint[vertex] < 0) {
                vertexPoint[vertex] = static_cast<int>(points++);
                vertexOwner[vertex] = face;
            }
        }
        coords += coordCounts[face];
        facets += facetCounts[face];
        if (points > limit || coords > limit || facets > limit) {
            *error = "dicing makes more points or triangles than a mesh can index";

            return nullptr;
        }
    }
    imp->coordOffsets[faceCount] = static_cast<std::size_t>(coords);
    facetOffsets[faceCount] = static_cast<std::size_t>(facets);
    for (int face = 0; face < faceCount; ++face) {
        if (!dicing.diced[face]) {
            continue;
        }

        const std::size_t first = data.faceOffsets[face];

        for (int i = 0; i < sizes[face]; ++i) {
            const int edge = faceEdges[first + i];

            if (edgeOwner[edge] < 0) {
                edgeOwner[edge] = face;
                edgePoint[edge] = static_cast<int>(points);
                points += std::max(1, edgeRates[edge]) - 1;
            }
        }
        if (points > limit) {
            *error = "dicing makes more points than a mesh can index";

            return nullptr;
        }
    }
    for (int face = 0; face < faceCount; ++face) {
        if (!dicing.diced[face]) {
            continue;
        }
        interiorPoint[face] = static_cast<int>(points);
        points += coordCounts[face] - boundaryCounts[face];
        if (points > limit) {
            *error = "dicing makes more points than a mesh can index";

            return nullptr;
        }
    }
    if (halt()) {
        return stoppedNow();
    }

    imp->surfaces = surfaces;
    imp->surfaceData = &data;
    imp->refinedPointCount = static_cast<std::size_t>(points);
    imp->uv.resize(2 * static_cast<std::size_t>(coords));
    imp->pointOf.resize(static_cast<std::size_t>(coords));
    imp->owned.assign(static_cast<std::size_t>(coords), 0);
    imp->triangles.resize(static_cast<std::size_t>(facets));
    imp->coarseFaces.resize(static_cast<std::size_t>(facets));
    imp->faceVaryingTriangles.resize(static_cast<std::size_t>(facets));

    float* uv = imp->uv.data();
    int* pointOf = imp->pointOf.data();
    unsigned char* owned = imp->owned.data();
    GfVec3i* triangles = imp->triangles.data();
    int* coarseFaces = imp->coarseFaces.data();
    GfVec3i* faceVaryingTriangles = imp->faceVaryingTriangles.data();

    tbb::parallel_for(tbb::blocked_range<int>(0, faceCount, kFaceGrain), [&](const tbb::blocked_range<int>& range) {
        if (stop.load() || halt()) {
            stop.store(true);

            return;
        }

        std::vector<int> rates;
        std::vector<int> corners;

        for (int face = range.begin(); face < range.end(); ++face) {
            if (!dicing.diced[face]) {
                continue;
            }
            ratesOf(face, &rates);

            const Bfr::Tessellation tessellation(data.vertex[face].GetParameterization(), static_cast<int>(rates.size()), rates.data(), options);
            const std::size_t base = imp->coordOffsets[face];
            const std::size_t first = data.faceOffsets[face];
            const int boundary = boundaryCounts[face];
            std::size_t k = base;

            tessellation.GetCoords(uv + 2 * base);
            for (int i = 0; i < sizes[face]; ++i) {
                const int vertex = data.faceVertices[first + i];
                const int edge = faceEdges[first + i];
                const int inner = rates[i] - 1;
                const bool forward = edgeVertices[edge][0] == vertex;

                pointOf[k] = vertexPoint[vertex];
                owned[k] = vertexOwner[vertex] == face;
                ++k;
                for (int j = 0; j < inner; ++j, ++k) {
                    pointOf[k] = edgePoint[edge] + (forward ? j : inner - 1 - j);
                    owned[k] = edgeOwner[edge] == face;
                }
            }
            for (int j = boundary; j < coordCounts[face]; ++j, ++k) {
                pointOf[k] = interiorPoint[face] + (j - boundary);
                owned[k] = 1;
            }

            corners.resize(3 * static_cast<std::size_t>(facetCounts[face]));
            tessellation.GetFacets(corners.data());

            const std::size_t firstFacet = facetOffsets[face];

            for (int t = 0; t < facetCounts[face]; ++t) {
                const int* c = &corners[3 * static_cast<std::size_t>(t)];
                const int a = static_cast<int>(base) + c[0];
                const int b = static_cast<int>(base) + c[1];
                const int d = static_cast<int>(base) + c[2];

                triangles[firstFacet + t] = GfVec3i(pointOf[a], pointOf[b], pointOf[d]);
                faceVaryingTriangles[firstFacet + t] = GfVec3i(a, b, d);
                coarseFaces[firstFacet + t] = face;
            }
        }
    });
    if (stop.load()) {
        return stoppedNow();
    }

    imp->bytes = sizeof(UtilitySubdivTessellation) + sizeof(Impl) + vectorBytes(imp->coordOffsets) + vectorBytes(imp->uv) + vectorBytes(imp->pointOf)
        + vectorBytes(imp->owned) + arrayBytes(imp->triangles) + arrayBytes(imp->coarseFaces) + arrayBytes(imp->faceVaryingTriangles);
    ++cache().tessellations;
    *outcome = Outcome::Done;

    return std::make_shared<const UtilitySubdivTessellation>(std::move(imp));
}

const UtilitySubdivSurfacesPtr&
UtilitySubdivTessellation::surfaces() const
{
    return _imp->surfaces;
}

std::size_t
UtilitySubdivTessellation::coarsePointCount() const
{
    return _imp->surfaceData->coarsePointCount;
}

std::size_t
UtilitySubdivTessellation::refinedPointCount() const
{
    return _imp->refinedPointCount;
}

const VtVec3iArray&
UtilitySubdivTessellation::triangles() const
{
    return _imp->triangles;
}

const VtIntArray&
UtilitySubdivTessellation::coarseFaces() const
{
    return _imp->coarseFaces;
}

int
UtilitySubdivTessellation::faceVaryingChannelCount() const
{
    return static_cast<int>(_imp->surfaceData->faceVaryingIndices.size());
}

std::size_t
UtilitySubdivTessellation::refinedFaceVaryingCount(int channel) const
{
    return channel >= 0 && channel < faceVaryingChannelCount() ? _imp->pointOf.size() : 0;
}

const VtVec3iArray&
UtilitySubdivTessellation::faceVaryingTriangles(int channel) const
{
    static const VtVec3iArray none;

    return channel >= 0 && channel < faceVaryingChannelCount() ? _imp->faceVaryingTriangles : none;
}

std::size_t
UtilitySubdivTessellation::memoryBytes() const
{
    return _imp->bytes;
}

void
UtilitySubdivTessellation::evaluate(const VtVec3fArray& coarse,
                                    VtVec3fArray* points,
                                    VtVec3fArray* normals) const
{
    evaluate(coarse, points, normals, StopCheck());
}

bool
UtilitySubdivTessellation::evaluate(const VtVec3fArray& coarse,
                                    VtVec3fArray* points,
                                    VtVec3fArray* normals,
                                    const StopCheck& stopped) const
{
    ++cache().evaluations;
    if (coarse.size() < coarsePointCount()) {
        points->clear();
        normals->clear();

        return true;
    }

    const bool smooth = _imp->surfaceData->smooth;
    VtVec3fArray limitPoints(refinedPointCount());
    VtVec3fArray limitNormals(smooth ? refinedPointCount() : 0);

    if (!evaluateAt(*_imp,
                    Data::Vertex,
                    0,
                    reinterpret_cast<const float*>(coarse.cdata()),
                    3,
                    reinterpret_cast<float*>(limitPoints.data()),
                    smooth ? limitNormals.data() : nullptr,
                    stopped ? stopped : StopCheck(never))) {
        return false;
    }
    points->swap(limitPoints);
    normals->swap(limitNormals);

    return true;
}

bool
UtilitySubdivTessellation::interpolateVertex(const float* src,
                                             std::size_t count,
                                             int width,
                                             float* dst) const
{
    if (count < coarsePointCount() || width <= 0) {
        return false;
    }

    return evaluateAt(*_imp, Data::Vertex, 0, src, width, dst, nullptr, StopCheck(never));
}

bool
UtilitySubdivTessellation::interpolateVarying(const float* src,
                                              std::size_t count,
                                              int width,
                                              float* dst) const
{
    if (count < coarsePointCount() || width <= 0) {
        return false;
    }

    return evaluateAt(*_imp, Data::Varying, 0, src, width, dst, nullptr, StopCheck(never));
}

bool
UtilitySubdivTessellation::interpolateFaceVarying(int channel,
                                                  const float* src,
                                                  std::size_t count,
                                                  int width,
                                                  float* dst) const
{
    if (channel < 0 || channel >= faceVaryingChannelCount() || count < _imp->surfaceData->coarseFaceVaryingCounts[channel] || width <= 0) {
        return false;
    }

    return evaluateAt(*_imp, Data::FaceVarying, channel, src, width, dst, nullptr, StopCheck(never));
}

std::size_t
UtilitySubdivUniform::estimateTriangles(const PxOsdMeshTopology& topology,
                                        int level)
{
    const VtIntArray& counts = topology.GetFaceVertexCounts();
    std::vector<bool> holes(counts.size(), false);
    const bool loop = topology.GetScheme() == PxOsdOpenSubdivTokens->loop;
    const double rate = std::ldexp(1., std::max(0, level));
    double total = 0.;

    for (const int hole : topology.GetHoleIndices()) {
        if (hole >= 0 && static_cast<std::size_t>(hole) < holes.size()) {
            holes[hole] = true;
        }
    }
    for (std::size_t face = 0; face < counts.size(); ++face) {
        const int n = counts[face];

        if (holes[face] || n < 3) {
            continue;
        }
        if (level <= 0) {
            total += n - 2;
        } else if (n == 4 && !loop) {
            total += 2. * rate * rate;
        } else if (loop) {
            total += rate * rate;
        } else {
            total += 0.5 * n * rate * rate;
        }
    }

    return total >= static_cast<double>(std::numeric_limits<std::size_t>::max()) ? std::numeric_limits<std::size_t>::max() : static_cast<std::size_t>(total);
}

int
UtilitySubdivUniform::fitLevel(const PxOsdMeshTopology& topology,
                               int level,
                               std::size_t maxTriangles)
{
    level = std::max(0, std::min(level, kMaxLevel));
    while (level > 0 && estimateTriangles(topology, level) > maxTriangles) {
        --level;
    }

    return level;
}

UtilitySubdivTessellationPtr
UtilitySubdivUniform::tessellate(const PxOsdMeshTopology& topology,
                                 int level,
                                 const std::vector<VtIntArray>& faceVaryingIndices,
                                 const UtilitySubdivSurfaces::StopCheck& stopped,
                                 UtilitySubdivSurfaces::Outcome* outcome,
                                 std::string* error)
{
    std::string ignored;
    Outcome ignoredOutcome;

    if (!error) {
        error = &ignored;
    }
    if (!outcome) {
        outcome = &ignoredOutcome;
    }
    *outcome = Outcome::Failed;
    if (level < 1) {
        *error = "the level is below 1";

        return nullptr;
    }

    const UtilitySubdivSurfacesPtr surfaces = UtilitySubdivSurfaces::get(topology, faceVaryingIndices, stopped, outcome, error);

    if (!surfaces) {
        return nullptr;
    }

    const std::vector<int> rates(surfaces->edgeCount(), 1 << std::min(level, kMaxLevel));

    return UtilitySubdivTessellation::make(surfaces, rates, std::vector<int>(), stopped, outcome, error);
}

NATRON_NAMESPACE_EXIT
