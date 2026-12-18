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

#ifndef Engine_Nodes_Scene_StormPtexBudget_h
#define Engine_Nodes_Scene_StormPtexBudget_h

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
#include <optional>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef NATRON_HAVE_GPU
namespace gpu {
class GpuDevice;
enum class GlHandoffPath;
}
#endif

PXR_NAMESPACE_OPEN_SCOPE
class Hgi;
PXR_NAMESPACE_CLOSE_SCOPE

NATRON_NAMESPACE_ENTER

// HdStPtexMipmapTextureLoader::generateBuffers (v26.08 hdSt/ptexMipmapTextureLoader.cpp) computes
// the size of its page buffer in an int, which overflows at 2 GiB. The limit counts the texels of
// the blocks, not of the pages they land on, and the packing can put a single block on a page of
// nearly four times its area: one face sets the page size and every other face is one level
// smaller. 512 MiB is the largest power of two whose worst case stays under the overflow; 1 GiB
// still overflows on a plain texture of 512 x 512 faces with one larger face.
const std::size_t kStormPtexMemoryRequest = 512 * 1024 * 1024;

/**
 * @brief Limits how much memory each Ptex texture may pack into in the Storm resource registry of
 * hgi, which is what keeps USD's 32-bit page buffer size from overflowing.
 *
 * Call it after constructing an engine that runs Storm on hgi, every time: the registry lives only
 * as long as the engines using it, and the limit goes with it. Only for an engine known to run
 * Storm, as otherwise there is no registry to reach. A null hgi does nothing.
 *
 * Storm's GL context must be current: the total texture budget is chosen from the memory of the
 * GPU behind it.
 *
 * A texture node with its own authored textureMemory input keeps that request instead: Storm only
 * applies this limit to textures no handle has an opinion on.
 **/
void applyStormPtexBudget(PXR_NS::Hgi* hgi);

// A GL texture image live paint writes into: level 0 and every mip level below it.
struct LiveGlTexture {
    unsigned int id = 0;
    // A layer of a GL_TEXTURE_2D_ARRAY, else a GL_TEXTURE_2D.
    bool layered = false;
    int layer = 0;
    int width = 0;
    int height = 0;
    int levels = 1;
    // GL_RGBA16F, else GL_RGBA32F.
    bool half = false;
    // Rows top-down, as Storm reads a flipped texture.
    bool flip = false;
    // Straight texels are premultiplied on the way in.
    bool premultiply = false;
};

// The images the texels of uri land in: layer, width and height as LiveTextureTarget has them.
using LiveGlTextures = std::function<std::vector<LiveGlTexture>(const std::string& uri, int layer, int width, int height)>;

/**
 * @brief The textures the materials of renderInstanceId's Storm engine on hgi hold for a live
 * texture. A texture held by no material yet, of other dimensions or of another format is left for
 * its next read. Call with the engine's GL context current, between its renders.
 **/
LiveGlTextures stormLiveTextures(PXR_NS::Hgi* hgi, const std::string& renderInstanceId);

// What the lookups of stormLiveTextures() found since the process began. Any thread.
struct StormLiveTextureLookups {
    // Lookups that found a texture to write.
    uint64_t found = 0;
    // Lookups that found none: no material recorded the URI for the engine, no material held a
    // texture under its identifiers, or the held texture's format, shape or size was not the upload's.
    uint64_t unrecorded = 0;
    uint64_t unheld = 0;
    uint64_t mismatched = 0;
    // Lookups, of stormLiveTextures() and stormHeldLiveTextures(), that left Storm a texture object
    // no material held and none had loaded.
    uint64_t allocated = 0;
};
StormLiveTextureLookups getStormLiveTextureLookups();

/**
 * @brief Every image of the live textures the materials of renderInstanceId's Storm engine on hgi
 * hold, a UDIM set's layers each one. Called as stormLiveTextures() is.
 **/
std::vector<LiveGlTexture> stormHeldLiveTextures(PXR_NS::Hgi* hgi, const std::string& renderInstanceId);

/**
 * @brief Writes live paint into the textures of one GL context, so a stroke shows before its
 * texture is read again, and rebuilds the mip levels below what it wrote on the GPU.
 *
 * With GPU support it subscribes to LivePaintFeed and takes the composed texels by the hand-off
 * ladder: ZeroCopy imports the composed buffer once per generation and orders its reads with the
 * feed's semaphores, ZeroCopyHostSync imports it too and ends with a glFinish(), Readback uploads the
 * texels the feed read back. The rung is chosen for the device of the first delivery, from
 * NATRON_VIEWER_HANDOFF=zerocopy|hostsync|readback (cpu is readback here) or setForcedRungForTests()
 * down, and steps down when a rung fails; until it is chosen the feed delivers in host memory.
 * Without GPU support every delivery is in host memory, written as on the Readback rung, and no rung
 * is chosen.
 *
 * Every call but the constructor, the destructor and the counters needs the context current. The
 * destructor only unsubscribes: releaseGL() first, or the context's own end, frees the GL objects.
 **/
class LivePaintGl {
public:
    using ProcLoader = std::function<void*(const char*)>;

    // wants picks the live textures the context shows; notify is called from the publishing thread
    // after each delivery.
    LivePaintGl(std::function<bool(const std::string& uri)> wants,
                std::function<void()> notify);
    ~LivePaintGl();
    LivePaintGl(const LivePaintGl&) = delete;
    LivePaintGl& operator=(const LivePaintGl&) = delete;

    // Whether the feed has a delivery for this context. Any thread.
    bool pending() const;
    // Writes every delivery waiting, choosing the rung first if it is not yet.
    void consume(const LiveGlTextures& textures, const ProcLoader& loader);

    /**
     * @brief Does now what the first delivery would do first: builds the GL programs the writes and the
     * mip levels use and, with GPU support, chooses the rung for the application's GPU when none is
     * chosen.
     **/
    void warm(const ProcLoader& loader);

    /**
     * @brief Writes a few texels each of textures holds back over themselves, on the chosen rung's
     * path, so that what the first write into a texture costs is paid before a stroke's delivery. No texel and no counter changes.
     * @returns The textures written.
     **/
    std::size_t rewriteHeld(const std::vector<LiveGlTexture>& textures);

    // Nanoseconds consume() spent, since construction: choosing the rung, importing buffers and
    // semaphores, waiting for the device, writing the textures and building their mip levels.
    struct ConsumeTimes {
        uint64_t chooseNs = 0;
        uint64_t importNs = 0;
        uint64_t waitNs = 0;
        uint64_t writeNs = 0;
        uint64_t mipsNs = 0;
    };
    // Any thread.
    ConsumeTimes consumeTimes() const;

#ifdef NATRON_HAVE_GPU
    // Chooses the rung for device now, rather than at the first delivery.
    void prepare(gpu::GpuDevice& device, const ProcLoader& loader);
    // As above, for a rung chosen for device, in host memory when it is null or another.
    std::size_t rewriteHeld(const std::vector<LiveGlTexture>& textures, gpu::GpuDevice* device);
    // Makes every rung choice start at path, or follow NATRON_VIEWER_HANDOFF again when empty.
    static void setForcedRungForTests(std::optional<gpu::GlHandoffPath> path);
#endif

    // Deletes every GL object made in the context; later calls make them again.
    void releaseGL();

    // The rung, as NATRON_VIEWER_HANDOFF names it, empty until chosen. Any thread.
    std::string rung() const;
    // Why the rung is below ZeroCopy. Any thread.
    std::string rungReason() const;
    // The levels read back to the host to rebuild mip levels below them, which happens only where the
    // context cannot run the GPU pass. Any thread.
    uint64_t readbacks() const;
    // The deliveries written without failing: those composed on the device, and those in host memory.
    // Any thread.
    uint64_t deviceDeliveries() const;
    uint64_t hostDeliveries() const;
    // Of those, the ones that carried a stroke's paint as it was drawn: neither a stroke's last
    // delivery taken after it ended nor host texels published after it. Any thread.
    uint64_t strokeDeliveries() const;
    // steady_clock nanoseconds since its epoch when a stroke's last publish was last written, or 0.
    // Any thread.
    uint64_t lastDeliveryWrittenAtNs() const;
    // The LivePaintFeed::Delivery::finalSequence last written, and steady_clock nanoseconds since
    // its epoch when it was, or 0. Any thread.
    uint64_t lastFinalSequence() const;
    uint64_t lastFinalWrittenAtNs() const;
    // The deliveries written that brought texels laid since the publish before them. Any thread.
    uint64_t laidDeliveries() const;
    // The greatest LivePaintFeed::Delivery::laidFromNs of those, or 0. Any thread.
    uint64_t laidFromNs() const;

    /**
     * @brief Whether every context compares the host texels it writes with what the texture held,
     * reading the texture back first, which stalls the context: for tests and benches only.
     **/
    static void setCountHostTexelsChanged(bool count);
    static bool countsHostTexelsChanged();
    // The texels host deliveries changed while counting, and steady_clock nanoseconds since its epoch
    // when one last did, or 0. Any thread.
    uint64_t hostTexelsChanged() const;
    uint64_t hostTexelsChangedAtNs() const;

    struct Implementation;

private:
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_StormPtexBudget_h
