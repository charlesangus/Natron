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

#ifndef Engine_Geo_ParticleGpuState_h
#define Engine_Geo_ParticleGpuState_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoParticles.h"
#include "Engine/Geo/ParticleGpuProfile.h"
#include "Engine/GeoDetail.h"

namespace gpu {
class GpuBuffer;
class GpuRecordContext;
class GpuRuntime;
struct TimelineValue;
}

NATRON_NAMESPACE_ENTER

/**
 * @brief One word column of the resident particles: a component of a 32-bit point attribute, or,
 * with an empty attribute name, the origin column, which holds each particle's point index in
 * ParticleGpuState::source().
 **/
struct ParticleGpuColumn {
    std::string attribute;
    int component = 0;
    GeoStorageEnum storage = eGeoStorageInt32;
};

/**
 * @brief The device side of one chunk of particles. Column c of element e is the 32-bit word
 * c * capacity + e of data, floats as their bits: the layout of a GPU geometry kernel's columns
 * with capacity as the stride. Word 0 of meta is the live element count, which only the device
 * knows exactly between syncCounts() calls; bound is at least that count, and elements from the
 * count up to bound hold values nothing reads, so a kernel may run over all bound of them.
 **/
struct ParticleGpuChunk {
    gpu::GpuBuffer* data = nullptr;
    gpu::GpuBuffer* meta = nullptr;
    std::uint32_t capacity = 0;
    std::uint32_t bound = 0;
};

enum ParticleGpuAppendEnum {
    eParticleGpuAppended = 0,
    // The appended detail's resident columns differ from the state's: read back and upload again.
    eParticleGpuAppendColumns,
    eParticleGpuAppendFailed,
};

enum ParticleGpuStatusEnum {
    eParticleGpuDone = 0,
    eParticleGpuFailed,
    eParticleGpuAborted,
};

/**
 * @brief Particles held on the device across solver substeps, in chunks of whole pages that each
 * fit the device's storage buffer limit. Every float or int point attribute that is not an array
 * is resident, one column per component. The other attributes, the groups and the primitives stay
 * on the host, in source(), and follow the surviving particles when they are read back.
 *
 * Particles keep their point order: compaction removes the dead ones without reordering the
 * others, chunk by chunk, chunks in order. One thread uses a state at a time.
 **/
class ParticleGpuState {
public:
    ~ParticleGpuState();

    ParticleGpuState(const ParticleGpuState&) = delete;
    ParticleGpuState& operator=(const ParticleGpuState&) = delete;

    /**
     * @brief Whether detail can run on the GPU; false, with the reason, for 64-bit positions or a
     * particle attribute of the wrong type.
     **/
    static bool accepts(const GeoDetail& detail, std::string* reason);

    /**
     * @brief Uploads detail after GeoParticles::prepare(), with dead added where life is present,
     * each attribute of ensure added, zero, where detail has none of its name, and the points
     * defragmented. Null, with the reason, when accepts() refuses detail or the device has no room.
     **/
    static std::unique_ptr<ParticleGpuState> upload(gpu::GpuRuntime& runtime,
                                                    const GeoDetail& detail,
                                                    std::string* error,
                                                    std::span<const GeoAttributeDesc> ensure = {});

    gpu::GpuRuntime& runtime() const;

    /** @brief The prepared detail the particles were uploaded from, which the origin column indexes. */
    const GeoDetail& source() const;

    const std::vector<ParticleGpuColumn>& columns() const;

    /** @brief The column of component of a resident point attribute, or -1. */
    int column(std::string_view attribute, int component = 0) const;

    int originColumn() const;

    std::size_t chunkCount() const;

    ParticleGpuChunk chunk(std::size_t index) const;

    /** @brief The sum of the chunks' bounds: at least the live particle count. */
    std::size_t liveBound() const;

    /**
     * @brief Records one substep after the body's forces into context: GeoParticles::step's
     * integrate, flatten when planar, advanceAge, markDead, removeDead and clearForce. The force
     * columns may be written by dispatches recorded before it in the same context, after a
     * computeBarrier().
     **/
    ParticleGpuStatusEnum recordStep(gpu::GpuRecordContext& context,
                                     GeoParticleIntegratorEnum integrator,
                                     float dt,
                                     bool planar,
                                     std::string* error);

    /**
     * @brief recordStep() in a context of its own, submitted and waited for. aborted is asked
     * between command buffers. After a failed or aborted step the particles are undefined.
     **/
    ParticleGpuStatusEnum step(GeoParticleIntegratorEnum integrator,
                               float dt,
                               bool planar,
                               const std::function<bool()>& aborted,
                               std::string* error);

    /**
     * @brief Makes @p next the source. Its points up to source()'s count must be source()'s, in
     * the same offsets; the points after them join the particles as live ones, after every
     * particle already there and in their order. Returns eParticleGpuAppendColumns, changing
     * nothing, when the resident attributes of @p next would give other columns than columns().
     * Waits for the device.
     **/
    ParticleGpuAppendEnum append(GeoDetail next,
                                 std::string* error);

    /**
     * @brief A detail without points holding what an emitter reads of the particles: source()'s
     * point attributes, with their defaults, its point groups and its detail attributes.
     **/
    GeoDetail birthSchema() const;

    /**
     * @brief Appends @p births, birthSchema() with the points an emitter added, to the particles:
     * their rows join source() and, in context, their resident columns join the live particles
     * after every particle already there, in their order. Nothing is read from the device. The
     * uploads the recorded work reads are added to @p waits, which the submit of context must
     * wait for. Returns eParticleGpuAppendColumns, changing nothing, when @p births brings point
     * attributes, groups or primitives source() lacks; the births are then to be given again to
     * the particles read back. After a failure the state is to be dropped.
     **/
    ParticleGpuAppendEnum appendBirths(gpu::GpuRecordContext& context,
                                       GeoDetail births,
                                       std::vector<gpu::TimelineValue>* waits,
                                       std::string* error);

    /** @brief Downloads the live count of every chunk into its bound. */
    bool syncCounts(std::string* error);

    /**
     * @brief The live particles as source() with the dead points removed and the resident
     * attributes taken from the device.
     **/
    bool readback(GeoDetail* out,
                  std::string* error);

    /**
     * @brief Makes @p output, what the last readback() gave less any point attribute removed since,
     * the source, leaving the state as upload(runtime(), output, error, ensure) would make it: the
     * origin column numbers the particles again and the columns of attributes @p output lacks are
     * zeroed, on the device. Only a state read back since its last step or append can be rebased.
     * False, with the reason, when it cannot be; the state is then to be dropped. aborted is asked
     * while the device works.
     **/
    bool rebase(const GeoDetail& output,
                std::span<const GeoAttributeDesc> ensure,
                const std::function<bool()>& aborted,
                std::string* error);

    /** @brief The device memory the state holds. */
    std::size_t deviceBytes() const;

    /**
     * @brief Lets the buffer pool evict the state's buffers before any other when it needs room.
     * onEvict runs, at most once and on whichever thread allocates, when it does; it must make the
     * owner drop the state, and may run after the owner already has.
     **/
    void markIdle(std::function<void()> onEvict);

    /**
     * @brief Ends markIdle(). False when the pool asked for the state's buffers meanwhile, the
     * state then being dropped rather than used.
     **/
    bool takeFromIdle();

    /** @brief The transfers this state has made since it was uploaded or last rebased. */
    const ParticleGpuTransferProfile& profile() const;

private:
    struct Impl;

    // Records appending born points of rows, from its point first, after the live particles,
    // their origins numbered from originBase.
    ParticleGpuAppendEnum recordAppend(gpu::GpuRecordContext& context,
                                       const GeoDetail& rows,
                                       std::size_t first,
                                       std::size_t born,
                                       std::size_t originBase,
                                       std::vector<gpu::TimelineValue>* waits,
                                       std::string* error);

    ParticleGpuState();

    std::unique_ptr<Impl> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_ParticleGpuState_h
