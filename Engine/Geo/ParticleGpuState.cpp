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

#include "ParticleGpuState.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>

#include "Engine/Geo/GeoIndexMap.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPage.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

bool
isResident(const GeoAttribute& attribute)
{
    return !attribute.isArray() && (attribute.storage() == eGeoStorageFloat32 || attribute.storage() == eGeoStorageInt32);
}

void
setError(std::string* error,
         const std::string& what)
{
    if (error) {
        *error = what;
    }
}

#ifdef NATRON_HAVE_GPU

std::vector<ParticleGpuColumn>
residentColumns(const GeoDetail& detail)
{
    std::vector<ParticleGpuColumn> columns;
    for (std::size_t i = 0; i < detail.attributeCount(eGeoAttribClassPoint); ++i) {
        const GeoAttribute& attribute = detail.attribute(eGeoAttribClassPoint, i);
        if (!isResident(attribute)) {
            continue;
        }
        for (int c = 0; c < attribute.tupleSize(); ++c) {
            columns.push_back(ParticleGpuColumn { attribute.name(), c, attribute.storage() });
        }
    }
    columns.push_back(ParticleGpuColumn { std::string(), 0, eGeoStorageInt32 });

    return columns;
}

// particles.slang's ParticleParams.
struct ParticleGpuStepParams {
    std::uint32_t first = 0;
    std::uint32_t bound = 0;
    std::uint32_t stride = 0;
    std::uint32_t columns = 0;
    std::uint32_t integrator = 0;
    std::uint32_t options = 0;
    std::uint32_t colP = 0;
    std::uint32_t colV = 0;
    std::uint32_t colForce = 0;
    std::uint32_t colMass = 0;
    std::uint32_t colAge = 0;
    std::uint32_t colLife = 0;
    std::uint32_t colDead = 0;
    std::uint32_t blocks = 0;
    float dt = 0.f;
    float halfDtSquared = 0.f;
};
static_assert(sizeof(ParticleGpuStepParams) == 64);

constexpr std::uint32_t kPlanar = 1u;
constexpr std::uint32_t kHasMass = 2u;
constexpr std::uint32_t kHasLife = 4u;
constexpr std::uint32_t kHasDead = 8u;

constexpr std::size_t kMetaWords = 4;
constexpr std::size_t kMetaCount = 0;
constexpr std::uint32_t kNone = 0xFFFFFFFFu;

constexpr std::size_t kScanBlock = 256;
// Elements per dispatch: whole scan blocks, whose 64-thread groups fit the 65535 every device allows in x.
constexpr std::size_t kBand = 16383 * kScanBlock;

static_assert(kGeoPageSize % kScanBlock == 0, "a chunk of whole pages is whole scan blocks");

std::size_t
roundUp(std::size_t n,
        std::size_t multiple)
{
    return (n + multiple - 1) / multiple * multiple;
}

std::string
describe(const std::string& what,
         const gpu::GpuStatus& status)
{
    return what + (status.message.empty() ? std::string() : ": " + status.message);
}

// What upload() puts on the device for detail: detail after GeoParticles::prepare(), with dead
// where life is present, each attribute of ensure it lacks, and its points defragmented.
bool
prepareParticles(const GeoDetail& detail,
                 std::span<const GeoAttributeDesc> ensure,
                 GeoDetail* out,
                 std::string* error)
{
    GeoDetailBuilder builder { GeoDetail(detail) };
    try {
        GeoParticles::prepare(builder);
    } catch (const std::exception& e) {
        setError(error, e.what());

        return false;
    }
    const GeoDetail& prepared = builder.detail();
    if (prepared.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrLife)
        && !prepared.findAttribute(eGeoAttribClassPoint, kGeoParticleAttrDead)) {
        GeoAttributeDesc desc;
        desc.name = kGeoParticleAttrDead;
        desc.storage = eGeoStorageInt32;
        desc.tupleSize = 1;
        builder.addAttribute(eGeoAttribClassPoint, desc);
    }
    for (const GeoAttributeDesc& desc : ensure) {
        if (!builder.detail().findAttribute(eGeoAttribClassPoint, desc.name)) {
            builder.addAttribute(eGeoAttribClassPoint, desc);
        }
    }
    builder.defragment();
    *out = builder.finish();

    return true;
}

bool
sameColumn(const ParticleGpuColumn& a,
           const ParticleGpuColumn& b)
{
    return (a.attribute == b.attribute) && (a.component == b.component) && (a.storage == b.storage);
}

// particlefill.slang's fillParams.
struct ParticleGpuFillParams {
    std::uint32_t firstWord = 0;
    std::uint32_t count = 0;
    std::uint32_t base = 0;
    std::uint32_t step = 0;
    std::uint32_t row = 0;
    std::uint32_t pad[3] = { 0u, 0u, 0u };
};
static_assert(sizeof(ParticleGpuFillParams) == 32);

// Threads to a row of a fill dispatch: whole 64-thread groups, well within the 65535 every device
// allows in x.
constexpr std::uint32_t kFillRow = 16384u * 64u;

// particleappend.slang's appendParams.
struct ParticleGpuAppendParams {
    std::uint32_t take = 0;
    std::uint32_t stride = 0;
    std::uint32_t row = 0;
    std::uint32_t words = 0;
    std::uint32_t base = 0;
    std::uint32_t column = 0;
    std::uint32_t pad[2] = { 0u, 0u };
};
static_assert(sizeof(ParticleGpuAppendParams) == 32);

// particlebirth.slang's slice: particles_append_count reads take as appendParams[0].
struct ParticleGpuBirthSliceParams {
    std::uint32_t take = 0;
    std::uint32_t stride = 0;
    std::uint32_t row = 0;
    std::uint32_t words = 0;
    std::uint32_t first = 0;
    std::uint32_t item = 0;
    std::uint32_t originColumn = 0;
    std::uint32_t originBase = 0;
};
static_assert(sizeof(ParticleGpuBirthSliceParams) == 32);

// The words one updateBuffer() takes at most.
constexpr std::size_t kUpdateWords = 65536 / sizeof(std::uint32_t);

#endif // NATRON_HAVE_GPU

} // anonymous namespace

struct ParticleGpuState::Impl {
    gpu::GpuRuntime* runtime = nullptr;
    GeoDetail source;
    std::vector<ParticleGpuColumn> columns;
    int origin = -1;
    ParticleGpuTransferProfile profile;
#ifdef NATRON_HAVE_GPU
    struct Chunk {
        gpu::GpuBufferHandle data;
        gpu::GpuBufferHandle meta;
        std::uint32_t capacity = 0;
        std::uint32_t bound = 0;
    };
    std::vector<Chunk> chunks;
    std::uint32_t maxCapacity = 0;
    std::uint32_t chunkLimit = 0;
    gpu::GpuBufferHandle flags;
    gpu::GpuBufferHandle blockSums;
    gpu::GpuBufferHandle spare;
    std::uint64_t maxBytes = 0;
    // Whether the chunks' bounds are the live counts and source() their particles, as readback()
    // leaves them.
    bool readBack = false;
    // Set when the pool evicted a buffer of the state while it was idle.
    std::shared_ptr<std::atomic<bool>> evicted;

    template <typename F>
    void forEachHandle(F&& f) const
    {
        for (const Chunk& c : chunks) {
            f(c.data);
            f(c.meta);
        }
        f(flags);
        f(blockSums);
        f(spare);
    }

    gpu::GpuStatus waitAll(const std::vector<gpu::TimelineValue>& done,
                           gpu::GpuStatus status)
    {
        for (const gpu::TimelineValue& v : done) {
            const gpu::GpuStatus w = runtime->wait(v);
            if (status && !w) {
                status = w;
            }
        }

        return status;
    }
#endif
};

ParticleGpuState::ParticleGpuState()
    : _imp(new Impl)
{
}

ParticleGpuState::~ParticleGpuState() = default;

bool
ParticleGpuState::accepts(const GeoDetail& detail,
                          std::string* reason)
{
    if (detail.pointPrecision64()) {
        setError(reason, "64-bit point positions run on the CPU");

        return false;
    }
    try {
        GeoDetailBuilder builder { GeoDetail(detail) };
        GeoParticles::prepare(builder);
    } catch (const std::exception& e) {
        setError(reason, e.what());

        return false;
    }

    return true;
}

gpu::GpuRuntime&
ParticleGpuState::runtime() const
{
    return *_imp->runtime;
}

const GeoDetail&
ParticleGpuState::source() const
{
    return _imp->source;
}

const std::vector<ParticleGpuColumn>&
ParticleGpuState::columns() const
{
    return _imp->columns;
}

int
ParticleGpuState::column(std::string_view attribute,
                         int component) const
{
    if (attribute.empty()) {
        return -1;
    }
    for (std::size_t c = 0; c < _imp->columns.size(); ++c) {
        if (_imp->columns[c].attribute == attribute && _imp->columns[c].component == component) {
            return (int)c;
        }
    }

    return -1;
}

int
ParticleGpuState::originColumn() const
{
    return _imp->origin;
}

const ParticleGpuTransferProfile&
ParticleGpuState::profile() const
{
    return _imp->profile;
}

GeoDetail
ParticleGpuState::birthSchema() const
{
    const GeoDetail& source = _imp->source;
    GeoDetailBuilder schema;
    for (std::size_t i = 0; i < source.attributeCount(eGeoAttribClassPoint); ++i) {
        const GeoAttribute& attribute = source.attribute(eGeoAttribClassPoint, i);
        GeoAttribute& added = (attribute.name() == GeoDetail::kPositionName) ? schema.positionForWriting()
                                                                             : schema.addAttribute(eGeoAttribClassPoint, attribute.desc());
        geoAdoptDefault(attribute, added);
    }
    for (const std::string& group : source.groupNames(eGeoAttribClassPoint)) {
        (void)schema.addGroup(eGeoAttribClassPoint, group);
    }
    const std::size_t element = 0;
    for (std::size_t i = 0; i < source.attributeCount(eGeoAttribClassDetail); ++i) {
        const GeoAttribute& attribute = source.attribute(eGeoAttribClassDetail, i);
        GeoAttribute& added = geoConformAttribute(schema, eGeoAttribClassDetail, attribute.desc());
        geoAdoptDefault(attribute, added);
        geoCopyAttributeElements(attribute, std::span<const std::size_t>(&element, 1), added, std::span<const std::size_t>(&element, 1));
    }

    return schema.finish();
}

bool
ParticleGpuState::birthsFit(const GeoDetail& births) const
{
    const std::size_t born = (std::size_t)births.pointCount();
    if ((births.primitiveCount() != 0) || (births.elementOffsetSize(eGeoAttribClassPoint) != born)) {
        return false;
    }
    const GeoDetail& source = _imp->source;
    const std::size_t attributes = source.attributeCount(eGeoAttribClassPoint);
    bool same = births.attributeCount(eGeoAttribClassPoint) == attributes;
    for (std::size_t i = 0; same && i < attributes; ++i) {
        same = births.attribute(eGeoAttribClassPoint, i).desc() == source.attribute(eGeoAttribClassPoint, i).desc();
    }

    return same && (births.groupNames(eGeoAttribClassPoint) == source.groupNames(eGeoAttribClassPoint));
}

ParticleGpuAppendEnum
ParticleGpuState::joinBirths(const GeoDetail& births,
                             GeoDetail* next,
                             std::string* error) const
{
    const GeoDetail& source = _imp->source;
    const std::size_t born = (std::size_t)births.pointCount();
    const std::size_t old = (std::size_t)source.pointCount();
    try {
        GeoDetailBuilder builder { GeoDetail(source) };
        if (born > 0) {
            const GeoOffset first = builder.appendPoints((GeoIndex)born);
            std::vector<std::pair<GeoOffset, GeoOffset>> pairs(born);
            for (std::size_t e = 0; e < born; ++e) {
                pairs[e] = std::make_pair(first + (GeoOffset)e, (GeoOffset)e);
            }
            geoCopyElements(builder, births, eGeoAttribClassPoint, std::span<const std::pair<GeoOffset, GeoOffset>>(pairs));
        }
        const std::size_t element = 0;
        for (std::size_t i = 0; i < births.attributeCount(eGeoAttribClassDetail); ++i) {
            const GeoAttribute& attribute = births.attribute(eGeoAttribClassDetail, i);
            GeoAttribute& target = geoConformAttribute(builder, eGeoAttribClassDetail, attribute.desc());
            geoCopyAttributeElements(attribute, std::span<const std::size_t>(&element, 1), target, std::span<const std::size_t>(&element, 1));
        }
        *next = builder.finish();
    } catch (const std::exception& e) {
        setError(error, std::string("the births could not join the particles: ") + e.what());

        return eParticleGpuAppendFailed;
    }
    if ((std::size_t)next->elementOffsetSize(eGeoAttribClassPoint) != old + born) {
        setError(error, "the births could not join the particles in order");

        return eParticleGpuAppendFailed;
    }

    return eParticleGpuAppended;
}

#ifndef NATRON_HAVE_GPU

std::unique_ptr<ParticleGpuState>
ParticleGpuState::upload(gpu::GpuRuntime&,
                         const GeoDetail&,
                         std::string* error,
                         std::span<const GeoAttributeDesc>)
{
    setError(error, "built without the GPU backend");

    return nullptr;
}

std::size_t
ParticleGpuState::chunkCount() const
{
    return 0;
}

ParticleGpuChunk
ParticleGpuState::chunk(std::size_t) const
{
    return ParticleGpuChunk();
}

std::size_t
ParticleGpuState::liveBound() const
{
    return 0;
}

ParticleGpuStatusEnum
ParticleGpuState::recordStep(gpu::GpuRecordContext&,
                             GeoParticleIntegratorEnum,
                             float,
                             bool,
                             std::string* error)
{
    setError(error, "built without the GPU backend");

    return eParticleGpuFailed;
}

ParticleGpuStatusEnum
ParticleGpuState::step(GeoParticleIntegratorEnum,
                       float,
                       bool,
                       const std::function<bool()>&,
                       std::string* error)
{
    setError(error, "built without the GPU backend");

    return eParticleGpuFailed;
}

ParticleGpuAppendEnum
ParticleGpuState::append(GeoDetail,
                         std::string* error)
{
    setError(error, "built without the GPU backend");

    return eParticleGpuAppendFailed;
}

ParticleGpuAppendEnum
ParticleGpuState::appendBirths(gpu::GpuRecordContext&,
                               GeoDetail,
                               std::vector<gpu::TimelineValue>*,
                               std::string* error)
{
    setError(error, "built without the GPU backend");

    return eParticleGpuAppendFailed;
}

ParticleGpuAppendEnum
ParticleGpuState::stageBirths(std::vector<GeoDetail>,
                              ParticleGpuStagedBirths*,
                              std::vector<gpu::TimelineValue>*,
                              std::string* error,
                              std::vector<std::shared_ptr<const ParticleGpuDeviceBirths>>)
{
    setError(error, "built without the GPU backend");

    return eParticleGpuAppendFailed;
}

ParticleGpuAppendEnum
ParticleGpuState::appendStagedBirths(gpu::GpuRecordContext&,
                                     ParticleGpuStagedBirths&,
                                     std::vector<gpu::TimelineValue>*,
                                     std::string* error)
{
    setError(error, "built without the GPU backend");

    return eParticleGpuAppendFailed;
}

ParticleGpuAppendEnum
ParticleGpuState::recordAppend(gpu::GpuRecordContext&,
                               const GeoDetail&,
                               std::size_t,
                               std::size_t,
                               std::size_t,
                               std::vector<gpu::TimelineValue>*,
                               std::string* error,
                               const ParticleGpuStagedBirths*,
                               std::size_t,
                               const ParticleGpuDeviceBirths*)
{
    setError(error, "built without the GPU backend");

    return eParticleGpuAppendFailed;
}

bool
ParticleGpuState::syncCounts(std::string* error)
{
    setError(error, "built without the GPU backend");

    return false;
}

bool
ParticleGpuState::readback(GeoDetail*,
                           std::string* error)
{
    setError(error, "built without the GPU backend");

    return false;
}

bool
ParticleGpuState::rebase(const GeoDetail&,
                         std::span<const GeoAttributeDesc>,
                         const std::function<bool()>&,
                         std::string* error)
{
    setError(error, "built without the GPU backend");

    return false;
}

std::size_t
ParticleGpuState::deviceBytes() const
{
    return 0;
}

void
ParticleGpuState::markIdle(std::function<void()>)
{
}

bool
ParticleGpuState::takeFromIdle()
{
    return false;
}

#else // NATRON_HAVE_GPU

std::unique_ptr<ParticleGpuState>
ParticleGpuState::upload(gpu::GpuRuntime& runtime,
                         const GeoDetail& detail,
                         std::string* error,
                         std::span<const GeoAttributeDesc> ensure)
{
    if (detail.pointPrecision64()) {
        setError(error, "64-bit point positions run on the CPU");

        return nullptr;
    }
    const auto started = std::chrono::steady_clock::now();
    std::unique_ptr<ParticleGpuState> state(new ParticleGpuState);
    Impl& imp = *state->_imp;
    imp.runtime = &runtime;
    if (!prepareParticles(detail, ensure, &imp.source, error)) {
        return nullptr;
    }
    const GeoDetail& source = imp.source;
    const std::size_t n = (std::size_t)source.pointCount();
    if (source.elementOffsetSize(eGeoAttribClassPoint) != n) {
        setError(error, "the particles' point offsets are not dense");

        return nullptr;
    }

    imp.columns = residentColumns(source);
    imp.origin = (int)imp.columns.size() - 1;
    const std::size_t columnCount = imp.columns.size();

    std::uint64_t maxBytes = 0;
    {
        std::unique_ptr<gpu::GpuRecordContext> probe;
        const gpu::GpuStatus st = runtime.newRecordContext(probe);
        if (!st || !probe) {
            setError(error, describe("the GPU could not record", st));

            return nullptr;
        }
        maxBytes = probe->maxScratchBytes();
    }
    imp.maxBytes = maxBytes;
    std::size_t chunkLimit = (std::size_t)(maxBytes / (std::uint64_t(columnCount) * 4u));
    chunkLimit -= chunkLimit % kGeoPageSize;
    chunkLimit = std::min<std::size_t>(chunkLimit, std::size_t(kNone) / kGeoPageSize * kGeoPageSize);
    if (chunkLimit < kGeoPageSize) {
        setError(error, "the GPU's storage buffers are too small for a page of particles");

        return nullptr;
    }
    imp.chunkLimit = (std::uint32_t)chunkLimit;

    std::vector<std::vector<std::uint32_t>> dense(columnCount);
    for (std::size_t i = 0; i < source.attributeCount(eGeoAttribClassPoint); ++i) {
        const GeoAttribute& attribute = source.attribute(eGeoAttribClassPoint, i);
        if (!isResident(attribute) || n == 0) {
            continue;
        }
        const int tuple = attribute.tupleSize();
        std::vector<std::uint32_t> interleaved(n * (std::size_t)tuple);
        if (attribute.storage() == eGeoStorageFloat32) {
            std::vector<float> values(interleaved.size());
            attribute.copyDense<float>(0, n, std::span<float>(values));
            std::memcpy(interleaved.data(), values.data(), values.size() * sizeof(float));
        } else {
            std::vector<std::int32_t> values(interleaved.size());
            attribute.copyDense<std::int32_t>(0, n, std::span<std::int32_t>(values));
            std::memcpy(interleaved.data(), values.data(), values.size() * sizeof(std::int32_t));
        }
        const int first = state->column(attribute.name(), 0);
        for (int c = 0; c < tuple; ++c) {
            std::vector<std::uint32_t>& col = dense[(std::size_t)(first + c)];
            col.resize(n);
            for (std::size_t e = 0; e < n; ++e) {
                col[e] = interleaved[e * (std::size_t)tuple + (std::size_t)c];
            }
        }
    }
    dense[(std::size_t)imp.origin].resize(n);
    for (std::size_t e = 0; e < n; ++e) {
        dense[(std::size_t)imp.origin][e] = (std::uint32_t)e;
    }

    for (std::size_t begin = 0; begin < n; begin += chunkLimit) {
        const std::size_t count = std::min(chunkLimit, n - begin);
        Impl::Chunk chunk;
        chunk.capacity = (std::uint32_t)std::min(roundUp(count, kScanBlock), chunkLimit);
        chunk.bound = (std::uint32_t)count;
        const std::size_t stride = chunk.capacity;
        std::vector<std::uint32_t> words(stride * columnCount, 0u);
        for (std::size_t c = 0; c < columnCount; ++c) {
            std::copy(dense[c].begin() + (std::ptrdiff_t)begin, dense[c].begin() + (std::ptrdiff_t)(begin + count), words.begin() + (std::ptrdiff_t)(c * stride));
        }
        std::array<std::uint32_t, kMetaWords> meta { (std::uint32_t)count, (std::uint32_t)count, kNone, 0u };
        gpu::GpuStatus st = runtime.acquire(VkDeviceSize(words.size() * sizeof(std::uint32_t)), chunk.data);
        if (st) {
            st = runtime.acquire(VkDeviceSize(sizeof meta), chunk.meta);
        }
        if (!st || !chunk.data || !chunk.meta) {
            setError(error, describe("the GPU has no room for the particles", st));

            return nullptr;
        }
        std::vector<gpu::TimelineValue> done;
        const auto upload = [&](void* src, VkDeviceSize bytes, gpu::GpuBuffer& dst) {
            gpu::TimelineValue v;
            const gpu::GpuStatus s = runtime.upload(gpu::HostRange { src, bytes }, dst, 0, v);
            if (s) {
                done.push_back(v);
            }

            return s;
        };
        st = upload(words.data(), VkDeviceSize(words.size() * sizeof(std::uint32_t)), chunk.data.buffer());
        if (st) {
            st = upload(meta.data(), VkDeviceSize(sizeof meta), chunk.meta.buffer());
        }
        st = imp.waitAll(done, st);
        if (!st) {
            setError(error, describe("the GPU upload failed", st));

            return nullptr;
        }
        imp.profile.uploadBytes += words.size() * sizeof(std::uint32_t) + sizeof meta;
        imp.maxCapacity = std::max(imp.maxCapacity, chunk.capacity);
        imp.chunks.push_back(std::move(chunk));
    }

    if (imp.maxCapacity > 0) {
        const std::size_t capacity = imp.maxCapacity;
        gpu::GpuStatus st = runtime.acquire(VkDeviceSize(capacity * sizeof(std::uint32_t)), imp.flags);
        if (st) {
            st = runtime.acquire(VkDeviceSize(capacity / kScanBlock * sizeof(std::uint32_t)), imp.blockSums);
        }
        if (st) {
            st = runtime.acquire(VkDeviceSize(capacity * columnCount * sizeof(std::uint32_t)), imp.spare);
        }
        if (!st || !imp.flags || !imp.blockSums || !imp.spare) {
            setError(error, describe("the GPU has no room for the particles", st));

            return nullptr;
        }
    }
    imp.profile.uploadMs += particleProfileMsSince(started);
    imp.readBack = true;

    return state;
}

std::size_t
ParticleGpuState::chunkCount() const
{
    return _imp->chunks.size();
}

ParticleGpuChunk
ParticleGpuState::chunk(std::size_t index) const
{
    const Impl::Chunk& c = _imp->chunks.at(index);

    return ParticleGpuChunk { &c.data.buffer(), &c.meta.buffer(), c.capacity, c.bound };
}

std::size_t
ParticleGpuState::liveBound() const
{
    std::size_t total = 0;
    for (const Impl::Chunk& c : _imp->chunks) {
        total += c.bound;
    }

    return total;
}

ParticleGpuStatusEnum
ParticleGpuState::recordStep(gpu::GpuRecordContext& context,
                             GeoParticleIntegratorEnum integrator,
                             float dt,
                             bool planar,
                             std::string* error)
{
    Impl& imp = *_imp;
    imp.readBack = false;
    const int mass = column(kGeoParticleAttrMass);
    const int life = column(kGeoParticleAttrLife);
    const int dead = column(kGeoParticleAttrDead);
    ParticleGpuStepParams params;
    params.columns = (std::uint32_t)imp.columns.size();
    params.integrator = (std::uint32_t)integrator;
    params.options = (planar ? kPlanar : 0u) | (mass >= 0 ? kHasMass : 0u) | (life >= 0 ? kHasLife : 0u) | (dead >= 0 ? kHasDead : 0u);
    params.colP = (std::uint32_t)column(GeoDetail::kPositionName);
    params.colV = (std::uint32_t)column(kGeoParticleAttrVelocity);
    params.colForce = (std::uint32_t)column(kGeoParticleAttrForce);
    params.colAge = (std::uint32_t)column(kGeoParticleAttrAge);
    params.colMass = (std::uint32_t)std::max(mass, 0);
    params.colLife = (std::uint32_t)std::max(life, 0);
    params.colDead = (std::uint32_t)std::max(dead, 0);
    params.dt = dt;
    params.halfDtSquared = 0.5f * dt * dt;

    const auto failed = [&](const char* what, const gpu::GpuStatus& st) {
        setError(error, describe(what, st));

        return st.aborted ? eParticleGpuAborted : eParticleGpuFailed;
    };

    for (Impl::Chunk& chunk : imp.chunks) {
        if (chunk.bound == 0) {
            continue;
        }
        params.bound = chunk.bound;
        params.stride = chunk.capacity;
        params.blocks = (std::uint32_t)((chunk.bound + kScanBlock - 1) / kScanBlock);
        const gpu::GpuBuffer* const buffers[] = { &chunk.data.buffer(), &chunk.meta.buffer(), &imp.flags.buffer(), &imp.blockSums.buffer(),
                                                  &imp.spare.buffer() };
        const std::span<const gpu::GpuBuffer* const> bindings(buffers);
        const auto bands = [&](gpu::GpuKernelId kernel) {
            gpu::GpuStatus st;
            for (std::size_t first = 0; st && first < chunk.bound; first += kBand) {
                params.first = (std::uint32_t)first;
                const std::uint32_t band = (std::uint32_t)std::min<std::size_t>(kBand, chunk.bound - first);
                st = context.dispatch(kernel, bindings, std::as_bytes(std::span(&params, 1)), { band, 1u, 1u });
            }
            context.computeBarrier();

            return st;
        };
        gpu::GpuStatus st = bands(gpu::GpuKernelId::particles_step);
        if (st) {
            st = bands(gpu::GpuKernelId::particles_scan_blocks);
        }
        if (st) {
            params.first = 0;
            st = context.dispatch(gpu::GpuKernelId::particles_scan_sums, bindings, std::as_bytes(std::span(&params, 1)), { (std::uint32_t)kScanBlock, 1u, 1u });
            context.computeBarrier();
        }
        if (st) {
            st = bands(gpu::GpuKernelId::particles_scatter);
        }
        if (st) {
            st = bands(gpu::GpuKernelId::particles_compact);
        }
        if (st) {
            st = context.chargeWork(std::uint64_t(chunk.bound) * (imp.columns.size() + 4u));
        }
        if (!st) {
            return failed("the GPU particle step could not be recorded", st);
        }
    }

    return eParticleGpuDone;
}

ParticleGpuStatusEnum
ParticleGpuState::step(GeoParticleIntegratorEnum integrator,
                       float dt,
                       bool planar,
                       const std::function<bool()>& aborted,
                       std::string* error)
{
    gpu::GpuRuntime& runtime = *_imp->runtime;
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus st = runtime.newRecordContext(context);
    if (!st || !context) {
        setError(error, describe("the GPU could not record", st));

        return eParticleGpuFailed;
    }
    if (aborted) {
        context->setAbortCheck(aborted);
    }
    const ParticleGpuStatusEnum recorded = recordStep(*context, integrator, dt, planar, error);
    if (recorded != eParticleGpuDone) {
        return recorded;
    }
    st = runtime.note(context->submitAndWait(30'000'000'000ull, aborted ? aborted : std::function<bool()>()));
    if (!st) {
        setError(error, describe("the GPU particle step failed", st));

        return (st.aborted || st.result == VK_INCOMPLETE) ? eParticleGpuAborted : eParticleGpuFailed;
    }

    return eParticleGpuDone;
}

ParticleGpuAppendEnum
ParticleGpuState::append(GeoDetail next,
                         std::string* error)
{
    Impl& imp = *_imp;
    const std::size_t old = (std::size_t)imp.source.pointCount();
    const std::size_t total = (std::size_t)next.pointCount();
    if ((total < old) || (next.elementOffsetSize(eGeoAttribClassPoint) != total)) {
        setError(error, "the appended particles do not extend the uploaded ones");

        return eParticleGpuAppendFailed;
    }
    const std::vector<ParticleGpuColumn> columns = residentColumns(next);
    bool same = columns.size() == imp.columns.size();
    for (std::size_t c = 0; same && c < columns.size(); ++c) {
        same = sameColumn(columns[c], imp.columns[c]);
    }
    if (!same) {
        return eParticleGpuAppendColumns;
    }
    if (total == old) {
        imp.source = std::move(next);

        return eParticleGpuAppended;
    }
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus st = imp.runtime->newRecordContext(context);
    if (!st || !context) {
        setError(error, describe("the GPU could not record", st));

        return eParticleGpuAppendFailed;
    }
    std::vector<gpu::TimelineValue> uploads;
    const ParticleGpuAppendEnum recorded = recordAppend(*context, next, old, total - old, old, &uploads, error);
    if (recorded != eParticleGpuAppended) {
        st = imp.waitAll(uploads, st);

        return recorded;
    }
    st = imp.waitAll(uploads, st);
    if (st) {
        st = imp.runtime->note(context->submitAndWait());
    }
    if (!st) {
        setError(error, describe("the GPU append failed", st));

        return eParticleGpuAppendFailed;
    }
    imp.source = std::move(next);

    return eParticleGpuAppended;
} // ParticleGpuState::append

ParticleGpuAppendEnum
ParticleGpuState::appendBirths(gpu::GpuRecordContext& context,
                               GeoDetail births,
                               std::vector<gpu::TimelineValue>* waits,
                               std::string* error)
{
    Impl& imp = *_imp;
    if (!birthsFit(births)) {
        return eParticleGpuAppendColumns;
    }
    GeoDetail next;
    const ParticleGpuAppendEnum joined = joinBirths(births, &next, error);
    if (joined != eParticleGpuAppended) {
        return joined;
    }
    const std::size_t old = (std::size_t)imp.source.pointCount();
    const ParticleGpuAppendEnum recorded = recordAppend(context, births, 0, (std::size_t)births.pointCount(), old, waits, error);
    if (recorded == eParticleGpuAppended) {
        imp.source = std::move(next);
    }

    return recorded;
} // ParticleGpuState::appendBirths

namespace {
// Writes rows first..first + take of every resident column of rows to out, column after column
// with column words apart, and the origins they take, numbered from originBase.
void
stageRows(const ParticleGpuState& state,
          const GeoDetail& rows,
          std::size_t first,
          std::size_t take,
          std::size_t originBase,
          std::size_t column,
          std::uint32_t* out)
{
    for (std::size_t i = 0; i < rows.attributeCount(eGeoAttribClassPoint); ++i) {
        const GeoAttribute& attribute = rows.attribute(eGeoAttribClassPoint, i);
        if (!isResident(attribute)) {
            continue;
        }
        const std::size_t tuple = (std::size_t)attribute.tupleSize();
        std::vector<std::uint32_t> interleaved(take * tuple);
        if (attribute.storage() == eGeoStorageFloat32) {
            std::vector<float> values(interleaved.size());
            attribute.copyDense<float>(first, first + take, std::span<float>(values));
            std::memcpy(interleaved.data(), values.data(), values.size() * sizeof(float));
        } else {
            std::vector<std::int32_t> values(interleaved.size());
            attribute.copyDense<std::int32_t>(first, first + take, std::span<std::int32_t>(values));
            std::memcpy(interleaved.data(), values.data(), values.size() * sizeof(std::int32_t));
        }
        const std::size_t at = (std::size_t)state.column(attribute.name(), 0);
        for (std::size_t c = 0; c < tuple; ++c) {
            std::uint32_t* const target = out + (at + c) * column;
            for (std::size_t e = 0; e < take; ++e) {
                target[e] = interleaved[e * tuple + c];
            }
        }
    }
    std::uint32_t* const origins = out + (std::size_t)state.originColumn() * column;
    for (std::size_t e = 0; e < take; ++e) {
        origins[e] = (std::uint32_t)(originBase + e);
    }
}
} // anonymous namespace

ParticleGpuAppendEnum
ParticleGpuState::stageBirths(std::vector<GeoDetail> births,
                              ParticleGpuStagedBirths* staged,
                              std::vector<gpu::TimelineValue>* waits,
                              std::string* error,
                              std::vector<std::shared_ptr<const ParticleGpuDeviceBirths>> device)
{
    Impl& imp = *_imp;
    *staged = ParticleGpuStagedBirths();
    for (const GeoDetail& b : births) {
        if (!birthsFit(b)) {
            return eParticleGpuAppendColumns;
        }
    }
    device.resize(births.size());
    const std::size_t columnCount = imp.columns.size();
    std::size_t words = 0;
    std::size_t points = (std::size_t)imp.source.pointCount();
    for (std::size_t i = 0; i < births.size(); ++i) {
        staged->blocks.push_back(words);
        staged->originBases.push_back(points);
        if (!device[i]) {
            words += (std::size_t)births[i].pointCount() * columnCount;
        }
        points += (std::size_t)births[i].pointCount();
    }
    staged->births = std::move(births);
    staged->device = std::move(device);
    if ((words == 0) || ((std::uint64_t)words * sizeof(std::uint32_t) > imp.maxBytes)) {
        return eParticleGpuAppended;
    }

    const auto started = std::chrono::steady_clock::now();
    std::shared_ptr<std::vector<std::uint32_t>> host = std::make_shared<std::vector<std::uint32_t>>(words, 0u);
    try {
        geoParallelFor(
            staged->births.size(), [&](std::size_t i) {
                const std::size_t born = (std::size_t)staged->births[i].pointCount();
                if (staged->device[i]) {
                    return;
                }
                stageRows(*this, staged->births[i], 0, born, staged->originBases[i], born, host->data() + staged->blocks[i]);
            },
            2);
    } catch (const std::exception& e) {
        setError(error, std::string("the births could not be staged: ") + e.what());

        return eParticleGpuAppendFailed;
    }
    const VkDeviceSize bytes = VkDeviceSize(words * sizeof(std::uint32_t));
    std::shared_ptr<gpu::GpuBufferHandle> staging = std::make_shared<gpu::GpuBufferHandle>();
    gpu::GpuStatus st = imp.runtime->acquire(bytes, *staging);
    if (st && !*staging) {
        st.result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    if (!st) {
        setError(error, describe("the GPU has no room for the births", st));

        return eParticleGpuAppendFailed;
    }
    gpu::TimelineValue done;
    st = imp.runtime->upload(gpu::HostRange { host->data(), bytes }, staging->buffer(), 0, done);
    if (!st) {
        setError(error, describe("the GPU upload failed", st));

        return eParticleGpuAppendFailed;
    }
    if (done) {
        waits->push_back(done);
    }
    staged->staging = std::move(staging);
    staged->words = std::move(host);
    imp.profile.uploadBytes += bytes;
    ++imp.profile.birthUploads;
    imp.profile.uploadMs += particleProfileMsSince(started);

    return eParticleGpuAppended;
} // ParticleGpuState::stageBirths

ParticleGpuAppendEnum
ParticleGpuState::appendStagedBirths(gpu::GpuRecordContext& context,
                                     ParticleGpuStagedBirths& staged,
                                     std::vector<gpu::TimelineValue>* waits,
                                     std::string* error)
{
    Impl& imp = *_imp;
    const std::size_t index = staged.next;
    if ((index >= staged.births.size()) || (staged.originBases[index] != (std::size_t)imp.source.pointCount())) {
        setError(error, "the staged births do not follow the particles");

        return eParticleGpuAppendFailed;
    }
    ++staged.next;
    const GeoDetail& births = staged.births[index];
    if (!birthsFit(births)) {
        setError(error, "the staged births do not fit the particles");

        return eParticleGpuAppendFailed;
    }
    GeoDetail next;
    const ParticleGpuAppendEnum joined = joinBirths(births, &next, error);
    if (joined != eParticleGpuAppended) {
        return joined;
    }
    const ParticleGpuDeviceBirths* const device = (index < staged.device.size()) ? staged.device[index].get() : nullptr;
    const ParticleGpuAppendEnum recorded = recordAppend(context, births, 0, (std::size_t)births.pointCount(), staged.originBases[index], waits, error,
                                                        (staged.staging && !device) ? &staged : nullptr, staged.blocks[index], device);
    if (recorded == eParticleGpuAppended) {
        imp.source = std::move(next);
    }

    return recorded;
} // ParticleGpuState::appendStagedBirths

ParticleGpuAppendEnum
ParticleGpuState::recordAppend(gpu::GpuRecordContext& context,
                               const GeoDetail& rows,
                               std::size_t first,
                               std::size_t born,
                               std::size_t originBase,
                               std::vector<gpu::TimelineValue>* waits,
                               std::string* error,
                               const ParticleGpuStagedBirths* staged,
                               std::size_t block,
                               const ParticleGpuDeviceBirths* device)
{
    Impl& imp = *_imp;
    if (born == 0) {
        return eParticleGpuAppended;
    }
    imp.readBack = false;
    const std::size_t columnCount = imp.columns.size();
    gpu::GpuRuntime& runtime = *imp.runtime;
    const std::size_t limit = imp.chunkLimit;
    const auto failed = [&](const char* what,
                            const gpu::GpuStatus& st) {
        setError(error, describe(what, st));

        return eParticleGpuAppendFailed;
    };
    const auto acquired = [](gpu::GpuStatus st,
                             const gpu::GpuBufferHandle& handle) {
        if (st && !handle) {
            st.result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }

        return st;
    };
    // The rows from..from + take of every column, column after column, as the append kernel reads them.
    const auto stage = [&](std::size_t from,
                           std::size_t take) {
        std::shared_ptr<std::vector<std::uint32_t>> words = std::make_shared<std::vector<std::uint32_t>>(take * columnCount, 0u);
        stageRows(*this, rows, first + from, take, originBase + from, take, words->data());

        return words;
    };

    // Every row of device births starts as the first, but for its origin.
    std::vector<std::uint32_t> defaults;
    if (device) {
        defaults.assign(columnCount, 0u);
        stageRows(*this, rows, first, 1, 0, 1, defaults.data());
    }

    const auto started = std::chrono::steady_clock::now();
    std::size_t at = 0;
    while (at < born) {
        // bound still counts the particles that died this frame, so a frame with many deaths may
        // spill early; the readback's count sync tightens it for the next frame.
        if (imp.chunks.empty() || (imp.chunks.back().bound >= limit)) {
            imp.chunks.push_back(Impl::Chunk());
        }
        Impl::Chunk& chunk = imp.chunks.back();
        const std::size_t take = std::min(limit - chunk.bound, born - at);
        const std::size_t needed = chunk.bound + take;
        gpu::GpuStatus st;
        if (!chunk.meta) {
            st = acquired(runtime.acquire(VkDeviceSize(kMetaWords * sizeof(std::uint32_t)), chunk.meta), chunk.meta);
            if (!st) {
                return failed("the GPU has no room for the particles", st);
            }
            const std::array<std::uint32_t, kMetaWords> empty { 0u, 0u, kNone, 0u };
            st = context.updateBuffer(chunk.meta.buffer(), 0, std::as_bytes(std::span(empty)));
            if (!st) {
                return failed("the GPU could not record the births", st);
            }
        }
        if (needed > chunk.capacity) {
            // Growing by doubling keeps the copies a stream of small births costs in proportion to
            // the particles born.
            const std::size_t capacity = std::min(limit, std::max(roundUp(needed, kScanBlock), 2 * (std::size_t)chunk.capacity));
            gpu::GpuBufferHandle data;
            st = acquired(runtime.acquire(VkDeviceSize(capacity * columnCount * sizeof(std::uint32_t)), data), data);
            if (!st) {
                return failed("the GPU has no room for the particles", st);
            }
            for (std::size_t c = 0; st && c < columnCount && chunk.bound > 0; ++c) {
                st = context.copyBuffer(chunk.data.buffer(), VkDeviceSize(c) * chunk.capacity * sizeof(std::uint32_t), data.buffer(),
                                        VkDeviceSize(c) * capacity * sizeof(std::uint32_t), VkDeviceSize(chunk.bound) * sizeof(std::uint32_t));
            }
            if (!st) {
                return failed("the GPU could not record the births", st);
            }
            if (chunk.data) {
                // Work recorded earlier, in this context or one it runs after, may still use it.
                context.hold(std::make_shared<gpu::GpuBufferHandle>(std::move(chunk.data)));
            }
            chunk.data = std::move(data);
            chunk.capacity = (std::uint32_t)capacity;
        }

        if (device) {
            gpu::GpuBuffer* defaultBuffer = nullptr;
            gpu::GpuBuffer* sliceBuffer = nullptr;
            st = context.scratch(VkDeviceSize(columnCount * sizeof(std::uint32_t)), defaultBuffer);
            if (st && !defaultBuffer) {
                st.result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
            for (std::size_t from = 0; st && (from < columnCount); from += kUpdateWords) {
                const std::size_t part = std::min(kUpdateWords, columnCount - from);
                st = context.updateBuffer(*defaultBuffer, VkDeviceSize(from * sizeof(std::uint32_t)),
                                          std::as_bytes(std::span<const std::uint32_t>(defaults.data() + from, part)));
            }
            ParticleGpuBirthSliceParams slice;
            slice.take = (std::uint32_t)take;
            slice.stride = chunk.capacity;
            slice.row = kFillRow;
            slice.words = (std::uint32_t)(take * columnCount);
            slice.first = (std::uint32_t)at;
            slice.item = 0;
            slice.originColumn = (std::uint32_t)imp.origin;
            slice.originBase = (std::uint32_t)(originBase + at);
            if (st) {
                st = context.scratch(VkDeviceSize(sizeof slice), sliceBuffer);
                if (st && !sliceBuffer) {
                    st.result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
                }
            }
            if (st) {
                st = context.updateBuffer(*sliceBuffer, 0, std::as_bytes(std::span(&slice, 1)));
            }
            if (st) {
                const std::uint32_t threads = slice.words;
                st = context.dispatch(gpu::GpuKernelId::particles_birth_defaults,
                                      { &chunk.data.buffer(), &chunk.meta.buffer(), sliceBuffer, defaultBuffer, defaultBuffer, defaultBuffer, defaultBuffer },
                                      std::span<const std::byte>(), { std::min(threads, kFillRow), (threads + kFillRow - 1) / kFillRow, 1u });
            }
            if (!st) {
                return failed("the GPU could not record the births", st);
            }
            context.computeBarrier();
            ParticleGpuChunk view;
            view.data = &chunk.data.buffer();
            view.meta = &chunk.meta.buffer();
            view.capacity = chunk.capacity;
            view.bound = chunk.bound;
            if (!device->record(context, view, at, take, error)) {
                return eParticleGpuAppendFailed;
            }
            context.computeBarrier();
            st = context.dispatch(gpu::GpuKernelId::particles_append_count, { &chunk.data.buffer(), &chunk.meta.buffer(), defaultBuffer, sliceBuffer },
                                  std::span<const std::byte>(), { 1u, 1u, 1u });
            context.computeBarrier();
            if (!st) {
                return failed("the GPU could not record the births", st);
            }
            chunk.bound = (std::uint32_t)needed;
            at += take;
            continue;
        }

        std::shared_ptr<gpu::GpuBufferHandle> staging;
        ParticleGpuAppendParams params;
        params.take = (std::uint32_t)take;
        params.stride = chunk.capacity;
        params.row = kFillRow;
        params.words = (std::uint32_t)(take * columnCount);
        if (staged) {
            staging = staged->staging;
            context.hold(staged->words);
            params.base = (std::uint32_t)(block + at);
            params.column = (std::uint32_t)born;
        } else {
            const std::shared_ptr<std::vector<std::uint32_t>> words = stage(at, take);
            const VkDeviceSize bytes = VkDeviceSize(words->size() * sizeof(std::uint32_t));
            staging = std::make_shared<gpu::GpuBufferHandle>();
            st = acquired(runtime.acquire(bytes, *staging), *staging);
            if (!st) {
                return failed("the GPU has no room for the births", st);
            }
            gpu::TimelineValue done;
            st = runtime.upload(gpu::HostRange { words->data(), bytes }, staging->buffer(), 0, done);
            if (!st) {
                return failed("the GPU upload failed", st);
            }
            if (done) {
                waits->push_back(done);
            }
            context.hold(words);
            imp.profile.uploadBytes += bytes;
            ++imp.profile.birthUploads;
            params.base = 0;
            params.column = (std::uint32_t)take;
        }
        context.hold(staging);
        gpu::GpuBuffer* paramBuffer = nullptr;
        st = context.scratch(VkDeviceSize(sizeof params), paramBuffer);
        if (st && !paramBuffer) {
            st.result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        if (st) {
            st = context.updateBuffer(*paramBuffer, 0, std::as_bytes(std::span(&params, 1)));
        }
        if (st) {
            const std::uint32_t threads = params.words;
            st = context.dispatch(gpu::GpuKernelId::particles_append, { &chunk.data.buffer(), &chunk.meta.buffer(), &staging->buffer(), paramBuffer },
                                  std::span<const std::byte>(), { std::min(threads, kFillRow), (threads + kFillRow - 1) / kFillRow, 1u });
        }
        if (st) {
            context.computeBarrier();
            st = context.dispatch(gpu::GpuKernelId::particles_append_count, { &chunk.data.buffer(), &chunk.meta.buffer(), &staging->buffer(), paramBuffer },
                                  std::span<const std::byte>(), { 1u, 1u, 1u });
            context.computeBarrier();
        }
        if (!st) {
            return failed("the GPU could not record the births", st);
        }
        chunk.bound = (std::uint32_t)needed;
        at += take;
    }
    imp.profile.uploadMs += particleProfileMsSince(started);

    std::uint32_t maxCapacity = 0;
    for (const Impl::Chunk& chunk : imp.chunks) {
        maxCapacity = std::max(maxCapacity, chunk.capacity);
    }
    if (maxCapacity > imp.maxCapacity) {
        const std::size_t capacity = maxCapacity;
        gpu::GpuBufferHandle flags;
        gpu::GpuBufferHandle blockSums;
        gpu::GpuBufferHandle spare;
        gpu::GpuStatus st = acquired(runtime.acquire(VkDeviceSize(capacity * sizeof(std::uint32_t)), flags), flags);
        if (st) {
            st = acquired(runtime.acquire(VkDeviceSize(capacity / kScanBlock * sizeof(std::uint32_t)), blockSums), blockSums);
        }
        if (st) {
            st = acquired(runtime.acquire(VkDeviceSize(capacity * columnCount * sizeof(std::uint32_t)), spare), spare);
        }
        if (!st) {
            return failed("the GPU has no room for the particles", st);
        }
        context.hold(std::make_shared<gpu::GpuBufferHandle>(std::move(imp.flags)));
        context.hold(std::make_shared<gpu::GpuBufferHandle>(std::move(imp.blockSums)));
        context.hold(std::make_shared<gpu::GpuBufferHandle>(std::move(imp.spare)));
        imp.flags = std::move(flags);
        imp.blockSums = std::move(blockSums);
        imp.spare = std::move(spare);
        imp.maxCapacity = maxCapacity;
    }

    return eParticleGpuAppended;
} // ParticleGpuState::recordAppend

bool
ParticleGpuState::syncCounts(std::string* error)
{
    Impl& imp = *_imp;
    const auto started = std::chrono::steady_clock::now();
    std::vector<std::array<std::uint32_t, kMetaWords>> metas(imp.chunks.size());
    std::vector<gpu::TimelineValue> done;
    gpu::GpuStatus st;
    for (std::size_t i = 0; st && i < imp.chunks.size(); ++i) {
        gpu::TimelineValue v;
        st = imp.runtime->download(imp.chunks[i].meta.buffer(), 0, gpu::HostRange { metas[i].data(), VkDeviceSize(sizeof metas[i]) }, v);
        if (st) {
            done.push_back(v);
        }
    }
    st = imp.waitAll(done, st);
    if (!st) {
        setError(error, describe("the GPU download failed", st));

        return false;
    }
    for (std::size_t i = 0; i < imp.chunks.size(); ++i) {
        imp.chunks[i].bound = std::min(metas[i][kMetaCount], imp.chunks[i].bound);
    }
    ++imp.profile.syncCountsCalls;
    imp.profile.syncCountsMs += particleProfileMsSince(started);

    return true;
}

namespace {

// Copies page @p page of a resident attribute out of its dense downloaded columns, one column per
// component, leaving the elements past the attribute's size at its default.
template <typename T>
void
writeResidentPage(GeoAttribute& target,
                  std::span<const std::uint32_t* const> columns,
                  std::size_t page)
{
    static_assert(sizeof(T) == sizeof(std::uint32_t));
    T* values = target.pageForWriting<T>(page);
    const std::size_t first = page << kGeoPageBits;
    const std::size_t count = target.pageElementCount(page);
    const std::size_t tuple = columns.size();
    for (std::size_t c = 0; c < tuple; ++c) {
        const std::uint32_t* words = columns[c] + first;
        for (std::size_t e = 0; e < count; ++e) {
            std::memcpy(values + e * tuple + c, words + e, sizeof(T));
        }
    }
}

// Whether readback() can build its output from an empty detail: deletePoints() and defragment()
// would then touch only the point class, which the dense origins describe on their own.
bool
pointsOnly(const GeoDetail& source)
{
    return source.pointMap().isTrivial() && !source.pointPrecision64() && (source.elementOffsetSize(eGeoAttribClassVertex) == 0)
        && (source.elementOffsetSize(eGeoAttribClassPrimitive) == 0);
}

} // anonymous namespace

bool
ParticleGpuState::readback(GeoDetail* out,
                           std::string* error)
{
    Impl& imp = *_imp;
    const auto started = std::chrono::steady_clock::now();
    if (!syncCounts(error)) {
        return false;
    }
    const auto synced = std::chrono::steady_clock::now();
    const std::size_t columnCount = imp.columns.size();
    const std::size_t live = liveBound();
    // Left uninitialised: the downloads write every word that is read.
    std::vector<std::unique_ptr<std::uint32_t[]>> dense(columnCount);
    for (std::unique_ptr<std::uint32_t[]>& words : dense) {
        words.reset(new std::uint32_t[live]);
    }
    std::vector<gpu::TimelineValue> done;
    gpu::GpuStatus st;
    std::size_t at = 0;
    for (const Impl::Chunk& chunk : imp.chunks) {
        for (std::size_t c = 0; st && c < columnCount && chunk.bound > 0; ++c) {
            gpu::TimelineValue v;
            st = imp.runtime->download(chunk.data.buffer(), VkDeviceSize(c) * chunk.capacity * sizeof(std::uint32_t),
                                       gpu::HostRange { dense[c].get() + at, VkDeviceSize(chunk.bound) * sizeof(std::uint32_t) }, v);
            if (st) {
                done.push_back(v);
            }
        }
        at += chunk.bound;
    }
    st = imp.waitAll(done, st);
    if (!st) {
        setError(error, describe("the GPU download failed", st));

        return false;
    }
    imp.profile.readbackBytes += (std::uint64_t)columnCount * live * sizeof(std::uint32_t);
    const auto downloaded = std::chrono::steady_clock::now();

    const GeoDetail& source = imp.source;
    const std::uint32_t* origins = dense[(std::size_t)imp.origin].get();
    const std::size_t sourceCount = (std::size_t)source.pointCount();
    std::vector<std::size_t> kept(live);
    std::vector<GeoIndexRemap::Run> runs;
    std::size_t next = 0;
    for (std::size_t e = 0; e < live; ++e) {
        const std::size_t origin = origins[e];
        if (origin < next || origin >= sourceCount) {
            setError(error, "the GPU particles lost their order");

            return false;
        }
        kept[e] = origin;
        if (!runs.empty() && ((std::size_t)(runs.back().oldOffset + runs.back().count) == origin)) {
            ++runs.back().count;
        } else {
            runs.push_back(GeoIndexRemap::Run { (GeoOffset)e, (GeoOffset)origin, 1 });
        }
        next = origin + 1;
    }
    // Origins strictly increase, so every point survived exactly when as many are live.
    const bool removedAny = (live != sourceCount);

    const bool direct = pointsOnly(source);
    GeoDetailBuilder builder { direct ? GeoDetail() : GeoDetail(source) };
    if (direct) {
        const GeoIndexRemap remap((GeoOffset)sourceCount, (GeoOffset)live, std::move(runs));
        (void)builder.appendPoints((GeoIndex)live);
        for (int c = 0; c < kGeoAttribClassCount; ++c) {
            const GeoAttribClassEnum cls = (GeoAttribClassEnum)c;
            for (std::size_t i = 0; i < source.attributeCount(cls); ++i) {
                const GeoAttribute& attribute = source.attribute(cls, i);
                const bool point = (cls == eGeoAttribClassPoint);
                GeoAttribute& added = (point && (attribute.name() == GeoDetail::kPositionName)) ? builder.positionForWriting()
                                                                                                : builder.addAttribute(cls, attribute.desc());
                if (point && isResident(attribute)) {
                    continue;
                }
                added = (point && removedAny) ? attribute.gathered(std::span<const std::size_t>(kept)) : attribute;
            }
        }
        for (int c = eGeoAttribClassPoint; c <= eGeoAttribClassPrimitive; ++c) {
            const GeoAttribClassEnum cls = (GeoAttribClassEnum)c;
            for (const std::string& name : source.groupNames(cls)) {
                const GeoElementGroup& group = *source.findGroup(cls, name);
                builder.addGroup(cls, name) = ((cls == eGeoAttribClassPoint) && removedAny) ? group.remapped(remap) : group;
            }
        }
        const std::vector<std::string> edgeGroups = source.edgeGroupNames();
        const std::vector<GeoOffset> newFromOld = (removedAny && !edgeGroups.empty()) ? remap.newFromOldTable() : std::vector<GeoOffset>();
        for (const std::string& name : edgeGroups) {
            const GeoEdgeGroup& group = *source.findEdgeGroup(name);
            builder.addEdgeGroup(name) = removedAny ? group.remappedPoints(std::span<const GeoOffset>(newFromOld)) : group;
        }
    } else if (removedAny) {
        std::vector<GeoOffset> removed;
        removed.reserve(sourceCount - live);
        std::size_t from = 0;
        for (const std::size_t origin : kept) {
            for (; from < origin; ++from) {
                removed.push_back((GeoOffset)from);
            }
            from = origin + 1;
        }
        for (; from < sourceCount; ++from) {
            removed.push_back((GeoOffset)from);
        }
        builder.deletePoints(std::span<const GeoOffset>(removed), eGeoPointDeleteDegenerate);
        builder.defragment();
    }

    struct ResidentWrite {
        GeoAttribute* target = nullptr;
        bool isFloat = false;
        std::vector<const std::uint32_t*> columns;
    };
    std::vector<ResidentWrite> writes;
    for (std::size_t i = 0; i < source.attributeCount(eGeoAttribClassPoint); ++i) {
        const GeoAttribute& attribute = source.attribute(eGeoAttribClassPoint, i);
        if (!isResident(attribute)) {
            continue;
        }
        GeoAttribute* target = (attribute.name() == GeoDetail::kPositionName) ? &builder.positionForWriting()
                                                                              : builder.attributeForWriting(eGeoAttribClassPoint, attribute.name());
        const int first = column(attribute.name(), 0);
        if (!target || (first < 0)) {
            setError(error, "the point attribute '" + attribute.name() + "' disappeared");

            return false;
        }
        // Every element is overwritten, so start from the default rather than gathering the source.
        *target = attribute.gathered(std::span<const std::size_t>());
        target->resize(live);
        target->makePageTableUnique();
        ResidentWrite write;
        write.target = target;
        write.isFloat = (attribute.storage() == eGeoStorageFloat32);
        for (int c = 0; c < attribute.tupleSize(); ++c) {
            write.columns.push_back(dense[(std::size_t)first + (std::size_t)c].get());
        }
        writes.push_back(std::move(write));
    }
    const std::size_t pages = (live + kGeoPageMask) >> kGeoPageBits;
    geoParallelFor(writes.size() * pages, [&](std::size_t task) {
        const ResidentWrite& write = writes[task / pages];
        const std::span<const std::uint32_t* const> columns(write.columns);
        if (write.isFloat) {
            writeResidentPage<float>(*write.target, columns, task % pages);
        } else {
            writeResidentPage<std::int32_t>(*write.target, columns, task % pages);
        }
    });
    *out = builder.finish();
    const auto built = std::chrono::steady_clock::now();
    imp.profile.readbackSyncMs += std::chrono::duration<double, std::milli>(synced - started).count();
    imp.profile.readbackDmaMs += std::chrono::duration<double, std::milli>(downloaded - synced).count();
    imp.profile.readbackBuildMs += std::chrono::duration<double, std::milli>(built - downloaded).count();
    imp.profile.readbackMs += std::chrono::duration<double, std::milli>(built - started).count();
    imp.readBack = true;

    return true;
}

bool
ParticleGpuState::rebase(const GeoDetail& output,
                         std::span<const GeoAttributeDesc> ensure,
                         const std::function<bool()>& aborted,
                         std::string* error)
{
    Impl& imp = *_imp;
    if (!imp.readBack) {
        setError(error, "the particles changed since they were read back");

        return false;
    }
    GeoDetail prepared;
    if (!prepareParticles(output, ensure, &prepared, error)) {
        return false;
    }
    const std::size_t n = (std::size_t)prepared.pointCount();
    if ((n != liveBound()) || (prepared.elementOffsetSize(eGeoAttribClassPoint) != n)) {
        setError(error, "the detail is not the particles read back");

        return false;
    }

    // Each new column's column in the state, or -1 for one of zeros.
    const std::vector<ParticleGpuColumn> columns = residentColumns(prepared);
    const std::size_t columnCount = columns.size();
    const std::size_t origin = columnCount - 1;
    std::vector<int> from(columnCount, -1);
    for (std::size_t c = 0; c < origin; ++c) {
        const ParticleGpuColumn& want = columns[c];
        if (!output.findAttribute(eGeoAttribClassPoint, want.attribute)) {
            // prepareParticles() gives such a column zeros, except id, whose numbering the device cannot redo.
            if (want.attribute == kGeoParticleAttrId) {
                setError(error, "the particles lost their ids");

                return false;
            }
            continue;
        }
        for (std::size_t o = 0; o < (std::size_t)imp.origin; ++o) {
            if (sameColumn(imp.columns[o], want)) {
                from[c] = (int)o;
                break;
            }
        }
        if (from[c] < 0) {
            setError(error, "the point attribute '" + want.attribute + "' is not on the GPU");

            return false;
        }
    }
    bool sameLayout = (columnCount == imp.columns.size());
    for (std::size_t c = 0; sameLayout && c < columnCount; ++c) {
        sameLayout = sameColumn(columns[c], imp.columns[c]) && ((c == origin) || (from[c] < 0) || (from[c] == (int)c));
    }
    std::size_t chunkLimit = (std::size_t)(imp.maxBytes / (std::uint64_t(columnCount) * 4u));
    chunkLimit -= chunkLimit % kGeoPageSize;
    for (const Impl::Chunk& chunk : imp.chunks) {
        if (chunk.capacity > chunkLimit) {
            setError(error, "the GPU's storage buffers are too small for the particles' new attributes");

            return false;
        }
    }

    gpu::GpuRuntime& runtime = *imp.runtime;
    std::unique_ptr<gpu::GpuRecordContext> context;
    gpu::GpuStatus st = runtime.newRecordContext(context);
    if (!st || !context) {
        setError(error, describe("the GPU could not record", st));

        return false;
    }
    if (aborted) {
        context->setAbortCheck(aborted);
    }
    const auto fill = [&](const gpu::GpuBuffer& data, std::size_t firstWord, std::uint32_t count, std::uint32_t base, std::uint32_t step) {
        ParticleGpuFillParams params;
        params.firstWord = (std::uint32_t)firstWord;
        params.count = count;
        params.base = base;
        params.step = step;
        params.row = kFillRow;
        gpu::GpuBuffer* paramBuffer = nullptr;
        gpu::GpuStatus s = context->scratch(VkDeviceSize(sizeof params), paramBuffer);
        if (s && !paramBuffer) {
            s.result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
        if (s) {
            s = context->updateBuffer(*paramBuffer, 0, std::as_bytes(std::span(&params, 1)));
        }
        if (s) {
            const std::uint32_t rows = (count + kFillRow - 1) / kFillRow;
            s = context->dispatch(gpu::GpuKernelId::particles_fill, { &data, paramBuffer }, std::span<const std::byte>(),
                                  { std::min(count, kFillRow), rows, 1u });
        }

        return s;
    };

    std::vector<Impl::Chunk> chunks;
    chunks.reserve(imp.chunks.size());
    std::size_t base = 0;
    for (std::size_t i = 0; st && i < imp.chunks.size(); ++i) {
        const Impl::Chunk& old = imp.chunks[i];
        Impl::Chunk chunk;
        chunk.meta = old.meta;
        chunk.capacity = old.capacity;
        chunk.bound = old.bound;
        if (sameLayout || (old.capacity == 0)) {
            chunk.data = old.data;
        } else {
            st = runtime.acquire(VkDeviceSize(std::size_t(old.capacity) * columnCount * sizeof(std::uint32_t)), chunk.data);
            if (st && !chunk.data) {
                st.result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
            }
            if (!st) {
                break;
            }
            context->hold(std::make_shared<gpu::GpuBufferHandle>(old.data));
        }
        const std::size_t stride = chunk.capacity;
        for (std::size_t c = 0; st && c < origin && chunk.bound > 0; ++c) {
            if (from[c] < 0) {
                st = fill(chunk.data.buffer(), c * stride, chunk.bound, 0u, 0u);
            } else if (!sameLayout) {
                st = context->copyBuffer(old.data.buffer(), VkDeviceSize((std::size_t)from[c] * stride * sizeof(std::uint32_t)), chunk.data.buffer(),
                                         VkDeviceSize(c * stride * sizeof(std::uint32_t)), VkDeviceSize(chunk.bound) * sizeof(std::uint32_t));
            }
        }
        if (st && chunk.bound > 0) {
            st = fill(chunk.data.buffer(), origin * stride, chunk.bound, (std::uint32_t)base, 1u);
        }
        base += chunk.bound;
        chunks.push_back(std::move(chunk));
    }
    gpu::GpuBufferHandle spare = imp.spare;
    if (st && (imp.maxCapacity > 0) && (std::size_t(imp.maxCapacity) * columnCount * sizeof(std::uint32_t) > (imp.spare ? (std::size_t)imp.spare.size() : 0u))) {
        st = runtime.acquire(VkDeviceSize(std::size_t(imp.maxCapacity) * columnCount * sizeof(std::uint32_t)), spare);
        if (st && !spare) {
            st.result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        }
    }
    if (st) {
        st = runtime.note(context->submitAndWait(30'000'000'000ull, aborted ? aborted : std::function<bool()>()));
    }
    if (!st) {
        imp.readBack = false;
        setError(error, describe("the GPU could not continue from the particles read back", st));

        return false;
    }
    imp.chunks = std::move(chunks);
    imp.spare = std::move(spare);
    imp.columns = columns;
    imp.origin = (int)origin;
    imp.chunkLimit = (std::uint32_t)std::min<std::size_t>(chunkLimit, std::size_t(kNone) / kGeoPageSize * kGeoPageSize);
    imp.source = std::move(prepared);
    imp.profile = ParticleGpuTransferProfile();

    return true;
} // ParticleGpuState::rebase

std::size_t
ParticleGpuState::deviceBytes() const
{
    std::size_t bytes = 0;
    _imp->forEachHandle([&](const gpu::GpuBufferHandle& h) {
        if (h) {
            bytes += (std::size_t)h.size();
        }
    });

    return bytes;
}

void
ParticleGpuState::markIdle(std::function<void()> onEvict)
{
    Impl& imp = *_imp;
    const std::shared_ptr<std::atomic<bool>> evicted = std::make_shared<std::atomic<bool>>(false);
    const std::shared_ptr<const std::function<void()>> owner = std::make_shared<const std::function<void()>>(std::move(onEvict));
    // Each buffer's eviction runs it; the owner drops the whole state on the first.
    const std::function<void()> evict = [evicted, owner]() {
        if (!evicted->exchange(true) && *owner) {
            (*owner)();
        }
    };

    imp.evicted = evicted;
    imp.forEachHandle([&](const gpu::GpuBufferHandle& h) {
        if (h) {
            h.markCached(evict, 0.);
        }
    });
}

bool
ParticleGpuState::takeFromIdle()
{
    Impl& imp = *_imp;

    imp.forEachHandle([&](const gpu::GpuBufferHandle& h) {
        if (h) {
            h.clearEvictable();
        }
    });
    const bool kept = !imp.evicted || !imp.evicted->load();
    imp.evicted.reset();

    return kept;
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
