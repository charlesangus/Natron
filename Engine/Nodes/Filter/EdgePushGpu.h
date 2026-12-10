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

#ifndef Engine_Nodes_Filter_EdgePushGpu_h
#define Engine_Nodes_Filter_EdgePushGpu_h

#include "Global/Macros.h"

#ifdef NATRON_HAVE_GPU

#include <cstdint>

#include "Engine/Gpu/GpuRecord.h"

NATRON_NAMESPACE_ENTER

// The steps of EdgePush's fill on the device (Kernels/edgepush.slang), for the nodes that run that
// fill over their own values.
namespace EdgePushGpu {
// Mirrors EdgePushParams in Kernels/edgepush.slang.
struct Params {
    int32_t extX1 = 0;
    int32_t extY1 = 0;
    uint32_t extWidth = 0;
    uint32_t extHeight = 0;
    uint32_t inWidth = 0;
    uint32_t inHeight = 0;
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    float seamSpread = 0.f;
    uint32_t pad0 = 0;
    uint32_t flags = 0;
    int32_t srcX1 = 0;
    int32_t srcY1 = 0;
    int32_t srcX2 = 0;
    int32_t srcY2 = 0;
    uint32_t srcOffset = 0;
    uint32_t srcStride = 0;
    uint32_t srcChannels = 0;
    int32_t outX1 = 0;
    int32_t outY1 = 0;
    uint32_t dstOffset = 0;
    uint32_t dstStride = 0;
    uint32_t dstChannels = 0;
    uint32_t pad = 0;
};
static_assert(sizeof(Params) == 96);

// Mirrored in Kernels/edgepush.slang.
const uint32_t kFlagSourcePremultiplied = 1;
const uint32_t kFlagPremultiplyOutput = 2;
const uint32_t kFlagFill = 4;

// The device's integer arithmetic is 32 bits: the exact nearest-seed search's squared distances
// and the envelope's cross-multiplied terms must fit in an int, which bounds a side; a larger
// extent renders on the CPU.
const int kMaxSide = 32767;
static_assert(2LL * (kMaxSide - 1) * (kMaxSide - 1) + 2LL * (kMaxSide - 1) <= INT32_MAX, "kMaxSide overflows the device's 32-bit integers");

// The work recordSeeds() and recordSpread() charge for each pixel of the extent, as the CPU's
// nearestSeeds() and the seam blur of one plane charge their rows.
const uint64_t kSeedWorkPerPixel = 23;
const uint64_t kSpreadWorkPerPixel = 16;

// Every kernel of Kernels/edgepush.slang binds these, in this order.
struct Buffers {
    const gpu::GpuBuffer* source = nullptr;
    const gpu::GpuBuffer* weights = nullptr;
    const gpu::GpuBuffer* in = nullptr;
    const gpu::GpuBuffer* flags = nullptr;
    const gpu::GpuBuffer* out = nullptr;
};

/**
 * @brief Records kernel over width x height threads; nothing for an empty grid.
 **/
bool dispatch(gpu::GpuRecordContext& ctx,
              gpu::GpuKernelId kernel,
              const Buffers& b,
              const Params& p,
              uint32_t width,
              uint32_t height) WARN_UNUSED_RETURN;

/**
 * @brief Records the nearest seed of every pixel of the extent into seeds, from b.weights, through
 * scratch, each a buffer of EdgePushFill::kGpuBufferFloats floats a pixel, with a barrier after
 * each step, and charges kSeedWorkPerPixel a pixel of the extent once done.
 **/
bool recordSeeds(gpu::GpuRecordContext& ctx,
                 Buffers b,
                 const Params& p,
                 gpu::GpuBuffer* scratch,
                 gpu::GpuBuffer* seeds) WARN_UNUSED_RETURN;

/**
 * @brief Records the seam blur of values, three values and the distance to the seed a pixel as a
 * resolve writes them, along the rows and then the columns, through scratch; the result ends in
 * values, with a barrier after each step, and charges kSpreadWorkPerPixel a pixel of the extent
 * once done.
 **/
bool recordSpread(gpu::GpuRecordContext& ctx,
                  Buffers b,
                  const Params& p,
                  gpu::GpuBuffer* values,
                  gpu::GpuBuffer* scratch) WARN_UNUSED_RETURN;
} // namespace EdgePushGpu

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU

#endif // Engine_Nodes_Filter_EdgePushGpu_h
