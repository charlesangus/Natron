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

#ifndef Engine_Nodes_Particles_ParticleGpuBirthTables_h
#define Engine_Nodes_Particles_ParticleGpuBirthTables_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Geo/ParticleGpuState.h"

NATRON_NAMESPACE_ENTER

/** @brief What an emitter knows of the words of a table it built, kept with the uploaded table. */
class ParticleGpuBirthLayout {
public:
    virtual ~ParticleGpuBirthLayout() = default;
};

/** @brief Words an emitter's births read on the device, uploaded once and shared while they last. */
struct ParticleGpuBirthTable {
    std::shared_ptr<gpu::GpuBufferHandle> buffer;
    std::shared_ptr<const ParticleGpuBirthLayout> layout;
    std::size_t words = 0;
    // What the work reading the table waits for, null once the upload needs no wait; and the
    // words the upload reads until then.
    std::shared_ptr<const gpu::TimelineValue> ready;
    std::shared_ptr<const std::vector<std::uint32_t>> host;
};

class ParticleGpuBirthFrame;

namespace ParticleGpuBirthTables {
/**
 * @brief Fills the words of a table and what the emitter needs to know of them. False when the
 * births are to be placed on the CPU instead.
 **/
typedef std::function<bool(std::vector<std::uint32_t>* words, std::shared_ptr<const ParticleGpuBirthLayout>* layout)> Build;

/**
 * @brief The table of key on the device of frame, built by build and uploaded when no table of
 * key is there. pins are held as long as the table is kept, so that a key made of their
 * addresses names them alone. Null when build declines, or when the device has no room or cannot
 * bind the table: the births are then placed on the CPU.
 **/
std::shared_ptr<const ParticleGpuBirthTable> find(ParticleGpuBirthFrame& frame,
                                                  std::uint64_t key,
                                                  std::vector<std::shared_ptr<const void>> pins,
                                                  const Build& build);

/** @brief Tables uploaded since the start of the process. */
std::uint64_t uploadCount();

/** @brief Drops every table kept. */
void clear();

/** @brief Forgets the frames @p solver gave birth in: its views no longer keep a table. */
void forget(const void* solver);

/** @brief Places every birth on the CPU, as without the GPU births. */
void disableForTests(bool disable);

/** @brief Has the births placed as on a device without 64-bit integers. */
void disableInt64ForTests(bool disable);
} // namespace ParticleGpuBirthTables

/**
 * @brief The births of one emitter over one substep, placed and written on the device by the birth
 * kernel of their emission from their item: a header of words ParticleGpuBirthTables.cpp lays
 * out, then the item's own lists, read along with its tables. Every item of a frame goes up in one
 * buffer, by ParticleGpuBirthFrame::upload().
 **/
class ParticleGpuBirthItem
    : public ParticleGpuDeviceBirths {
public:
    enum KernelEnum {
        eKernelPoints = 0,
        eKernelSurface,
        eKernelCurves,
        eKernelVolume,
    };

    KernelEnum kernel = eKernelPoints;
    std::vector<std::uint32_t> words;
    // The table of the nearer frame of the source, of the other frame when it is interpolated
    // between two, and of the grids of a volume; any of them may be null when the item reads none.
    std::shared_ptr<const ParticleGpuBirthTable> nearer;
    std::shared_ptr<const ParticleGpuBirthTable> other;
    std::shared_ptr<const ParticleGpuBirthTable> grids;
    std::uint64_t births = 0;

    // Where words start in the frame's items, once uploaded, and the host words the upload reads.
    std::uint32_t offset = 0;
    std::shared_ptr<gpu::GpuBufferHandle> items;
    std::shared_ptr<std::vector<std::uint32_t>> host;

    virtual bool record(gpu::GpuRecordContext& context,
                        const ParticleGpuChunk& chunk,
                        std::size_t first,
                        std::size_t take,
                        std::string* error) const OVERRIDE FINAL;
};

/**
 * @brief What the emitters of one frame of a GPU solve may place their births with: the particles'
 * resident columns, the device, and the tables they uploaded for the frame. Emitters use it from
 * several threads at once.
 **/
class ParticleGpuBirthFrame {
public:
    /**
     * @brief A frame of @p view of @p solver. Null when births are placed on the CPU only: no
     * device, no 64-bit integers, or a test asks.
     **/
    static std::unique_ptr<ParticleGpuBirthFrame> create(const ParticleGpuState& state,
                                                         const void* solver,
                                                         int view);

    ~ParticleGpuBirthFrame();

    const ParticleGpuState& state() const
    {
        return _state;
    }

    gpu::GpuRuntime& runtime() const;

    /** @brief The solver view the frame is of. */
    std::pair<const void*, int> owner() const
    {
        return std::make_pair(_solver, _view);
    }

    /** @brief The frame's number among those of every solver view, from 1. */
    std::uint64_t serial() const
    {
        return _serial;
    }

    /** @brief The frame's number among those of its solver view, from 1. */
    std::uint64_t ownerFrame() const
    {
        return _ownerFrame;
    }

    /** @brief The largest buffer a birth kernel binds, in 32-bit words. */
    std::uint64_t maxBindWords() const
    {
        return _maxBindWords;
    }

    /** @brief Counts a table uploaded for the frame. */
    void countUpload()
    {
        _uploads.fetch_add(1, std::memory_order_relaxed);
    }

    std::uint64_t uploads() const
    {
        return _uploads.load(std::memory_order_relaxed);
    }

    /** @brief Counts bytes of tables or items uploaded for the frame. */
    void countBytes(std::uint64_t bytes)
    {
        _uploadBytes.fetch_add(bytes, std::memory_order_relaxed);
    }

    std::uint64_t uploadBytes() const
    {
        return _uploadBytes.load(std::memory_order_relaxed);
    }

    /**
     * @brief Uploads the words of items into one buffer, each item learning where its own start.
     * False, with @p error set, when the device has no room for them or cannot bind them.
     **/
    bool upload(std::span<const std::shared_ptr<ParticleGpuBirthItem>> items,
                std::vector<gpu::TimelineValue>* waits,
                std::string* error);

private:
    ParticleGpuBirthFrame(const ParticleGpuState& state,
                          const void* solver,
                          int view);

    const ParticleGpuState& _state;
    const void* _solver = nullptr;
    int _view = 0;
    std::uint64_t _serial = 0;
    std::uint64_t _ownerFrame = 0;
    std::uint64_t _maxBindWords = 0;
    std::atomic<std::uint64_t> _uploads { 0 };
    std::atomic<std::uint64_t> _uploadBytes { 0 };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Particles_ParticleGpuBirthTables_h
