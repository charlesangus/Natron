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

#ifndef Engine_Nodes_Scene_Utility_WavefrontAnalytic_h
#define Engine_Nodes_Scene_Utility_WavefrontAnalytic_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#ifdef NATRON_HAVE_GPU

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Nodes/Scene/Utility/GpuTracer.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"

NATRON_NAMESPACE_ENTER

// RasterAnalytic.slang's draw and RasterAnalyticResolve.slang's kernel, added to a registry the first time a frame
// needs them.
struct WavefrontAnalyticKernels {
    gpu::GpuRasterId coverage {};
    gpu::GpuKernelId resolve {};
    bool registered = false;

    void registerWith(gpu::GpuKernelRegistry& registry);
};

// One tile of a frame's lists, its rect in pixels from the window's corner, with RasterAnalytic.slang's counts, keys
// and masks and RasterAnalyticResolve.slang's statics and, when the frame shades fewer samples than it has bins, its
// plan. A tile whose lists cannot be trusted is drawn pass by pass, and holds no buffers.
struct WavefrontAnalyticTile {
    WavefrontRect rect;
    bool overflowed = false;
    bool nearPlane = false;
    bool fallback = false;
    gpu::GpuBufferHandle counts;
    gpu::GpuBufferHandle keys;
    gpu::GpuBufferHandle masks;
    gpu::GpuBufferHandle statics;
    gpu::GpuBufferHandle plan;
};

// A frame's lists, kept from its first pass to its last because the film takes the passes one after the other:
// the KernelAnalyticFrame, the tiles, each pass's bin, and what the resolve reads besides. shading is how the
// frame's pixels are shaded: with Middle, Ends or Buckets, each pixel's planSamples samples are planned on the first
// pass and shaded one a pass; with Coarse the lists hold bins bins, one a pass. shadingPasses is how many passes
// draw anything from the lists; the others leave their pixels out of the film, but a frame with a tile drawn pass
// by pass still draws every pass. jitters is how many rays through each pixel its bins share, and tileSide the
// side of its tiles in pixels.
struct WavefrontAnalyticLists {
    gpu::GpuBufferHandle frame;
    std::vector<WavefrontAnalyticTile> tiles;
    std::vector<std::uint32_t> passBins;
    WavefrontAnalyticShading shading = WavefrontAnalyticShading::EveryBin;
    std::uint32_t bins = 0;
    std::uint32_t buckets = 0;
    std::uint32_t planSamples = 0;
    std::uint32_t shadingPasses = 0;
    std::uint32_t jitters = 0;
    std::uint32_t tileSide = 0;
    bool anyFallback = false;
    std::uint64_t hitTables = 0;
    bool cutouts = false;
    float footprint[2] = { 0.f, 0.f };
    std::shared_ptr<const GpuTracer::RasterScene> scene;
};

// Each pass's bin when the passes are a motion-blurred Raster frame the lists can draw: between 2 and
// kKernelAnalyticMaxBins of them, each at the centre of a bin of its own, all from one camera. False otherwise,
// a frame whose shutter is closed among them, as its passes share one time.
bool wavefrontAnalyticBins(const std::vector<WavefrontFrame>& passes,
                           std::vector<std::uint32_t>& bins);

// The spans the shutter is cut into for every triangle's hulls: one per step of the snapshot's motion, each cut
// further until no instance turns more than a tenth of a radian within one, as a hull holds the corners only while
// they move along lines; never more than bins.
std::uint32_t wavefrontAnalyticSpans(const UtilityScene::Snapshot& snapshot,
                                     std::uint32_t bins);

// What wavefrontBuildAnalyticLists() draws with. tileClip is WavefrontGpu's: the matrix taking the frame's clip
// space onto one tile, given its column, its row in the window, its width and its height. With cutouts, a frame
// whose surfaces may have holes, every placement goes into the lists, as a hole's place may depend on the time;
// otherwise the placements that hold still are drawn once per jitter into the statics, and only the others into
// the lists. shading and buckets are useAnalyticRaster()'s, tileSide setAnalyticTileSide()'s and jitters
// setAnalyticJitters()'s. With timestamps set, the draw writes the device time it starts at into query
// firstTimestamp of that pool and the time it ends at into the next one.
struct WavefrontAnalyticBuild {
    gpu::GpuDevice* device = nullptr;
    gpu::GpuKernelRegistry* registry = nullptr;
    gpu::GpuBufferPool* pool = nullptr;
    gpu::GpuPipelineCache* pipelines = nullptr;
    const GpuTracer* tracer = nullptr;
    WavefrontAnalyticKernels kernels;
    std::uint32_t slotCount = 0;
    std::uint32_t tileLimit = 0;
    std::uint32_t tileSide = 0;
    std::uint32_t jitters = 0;
    std::uint32_t spans = 1;
    bool cutouts = false;
    WavefrontAnalyticShading shading = WavefrontAnalyticShading::EveryBin;
    std::uint32_t buckets = 0;
    std::function<PXR_NS::GfMatrix4d(int, int, int, int)> tileClip;
    VkQueryPool timestamps = VK_NULL_HANDLE;
    std::uint32_t firstTimestamp = 0;
};

enum class WavefrontAnalyticOutcome {
    Built,
    // The lists do not fit, or the scene draws more hull vertices than one draw takes: every pass is drawn alone.
    FallBack,
    Stopped,
    Failed,
};

// Draws the lists of every tile of the frame and waits for them, then marks for drawing pass by pass the tiles
// whose lists ran out of slots or met the near plane, counting them in stats, and on FallBack counts why. passes are the frame's passes and
// bins their wavefrontAnalyticBins(). error says why on Failed.
WavefrontAnalyticOutcome wavefrontBuildAnalyticLists(const WavefrontAnalyticBuild& build,
                                                     const std::vector<WavefrontFrame>& passes,
                                                     const std::vector<std::uint32_t>& bins,
                                                     const std::atomic<bool>& stop,
                                                     std::shared_ptr<WavefrontAnalyticLists>& out,
                                                     WavefrontAnalyticStats& stats,
                                                     gpu::GpuStatus& error);

const std::uint32_t kWavefrontAnalyticNoTimestamp = ~0u;

// Where a pass's hits go, as RasterHits writes them, and RasterCutout.slang's tables when the frame has cutouts.
// With timestamps set, the device times the first pass's planning of the pixels' samples between query
// planTimestamp of that pool and the next one, and the hits between resolveTimestamp and the next, the queries
// left unwritten when there is nothing to time; kWavefrontAnalyticNoTimestamp times nothing.
struct WavefrontAnalyticTarget {
    const gpu::GpuBuffer* rays = nullptr;
    const gpu::GpuBuffer* weights = nullptr;
    const gpu::GpuBuffer* hitValues = nullptr;
    const gpu::GpuBuffer* hitIds = nullptr;
    std::array<const gpu::GpuBuffer*, 5> cutoutTables {};
    bool cutouts = false;
    std::uint32_t pass = 0;
    VkQueryPool timestamps = VK_NULL_HANDLE;
    std::uint32_t planTimestamp = kWavefrontAnalyticNoTimestamp;
    std::uint32_t resolveTimestamp = kWavefrontAnalyticNoTimestamp;
};

// Whether the frame's pass draws anything, a pass past the lists' shadingPasses drawing nothing unless some tile
// is drawn pass by pass.
bool wavefrontAnalyticPassDraws(const WavefrontAnalyticLists& lists,
                                std::uint32_t pass);

// Records into ctx the hits of the batch rect of the frame for its pass target.pass, from the lists of every
// tile that has them, and holds the lists until ctx is done. Appends to fallback the parts of the batch, in pixels
// from its corner, whose tiles are drawn pass by pass instead. stopped is set when stop ended the recording.
gpu::GpuStatus wavefrontRecordAnalyticHits(gpu::GpuRecordContext& ctx,
                                           const WavefrontAnalyticKernels& kernels,
                                           const std::shared_ptr<WavefrontAnalyticLists>& lists,
                                           const WavefrontFrame& frame,
                                           const WavefrontRect& rect,
                                           const WavefrontAnalyticTarget& target,
                                           const std::atomic<bool>& stop,
                                           std::vector<WavefrontRect>& fallback,
                                           bool& stopped);

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU

#endif // Engine_Nodes_Scene_Utility_WavefrontAnalytic_h
