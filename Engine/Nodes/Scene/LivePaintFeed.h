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

#ifndef Engine_Nodes_Scene_LivePaintFeed_h
#define Engine_Nodes_Scene_LivePaintFeed_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#ifdef NATRON_HAVE_GPU

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Gpu/GlInterop.h"
#include "Engine/Gpu/GpuTexelPaint.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Hands what a painting node's GpuTexelPaint composes to every viewport showing its
 * textures, each in its own GL context.
 *
 * A viewport subscribes once and gets, per painting node, its own pair of exported semaphores: the
 * compose signals `ready` and the viewport's GL waits on it before reading the composed buffer; the
 * viewport's GL signals `done` once it has read it and the next compose waits on that before writing
 * it again. Binary semaphores are signalled and waited for exactly once, so a compose only signals a
 * subscriber whose last `ready` was taken, and only waits on a `done` that was signalled.
 *
 * The composed buffer holds only the last compose. A device delivery a subscriber has not taken yet
 * is replaced by the next one, which composes the pages of both; a host delivery (the Readback rung)
 * holds its own texels and queues. A subscriber that joins mid-stroke, or whose GL side fails, is owed
 * every page the stroke composed so far.
 **/
class LivePaintFeed {
public:
    using PageKey = gpu::GpuTexelPaint::PageKey;
    using ComposedRect = gpu::GpuTexelPaint::ComposedRect;

    // A texture the composed texels of a tile and plane land in, as LiveTextureStore::patchFrozen()
    // finds its targets: uri and layer as LiveTexturePatch has them, window in the tile's texels.
    struct Target {
        std::string uri;
        int layer = -1;
        int width = 0;
        int height = 0;
        RectI window;
    };
    using Targets = std::map<std::pair<int, int>, std::vector<Target>>;

    // One rectangle to write: rect in the texels of the texture from the bottom-left, as
    // LiveTexturePatch::rect; its first texel `offset` bytes into the delivery's texels, rowLength
    // texels between the starts of two rows.
    struct Upload {
        std::string uri;
        int layer = -1;
        int width = 0;
        int height = 0;
        RectI rect;
        uint64_t offset = 0;
        int rowLength = 0;
    };

    struct Delivery {
        const Node* node = nullptr;
        gpu::GpuDevice* device = nullptr;
        // The rung the texels were handed over for; empty when they are in host.
        std::optional<gpu::GlHandoffPath> path;
        // The composed buffer and its generation, for a device rung.
        const gpu::GpuBuffer* buffer = nullptr;
        uint64_t generation = 0;
        std::shared_ptr<const std::vector<float>> host;
        std::vector<Upload> uploads;
        // ZeroCopy only: GL waits on ready, when waitReady, before reading, and signals done after.
        VkSemaphore ready = VK_NULL_HANDLE;
        VkSemaphore done = VK_NULL_HANDLE;
        bool waitReady = false;
        std::vector<PageKey> pages;
    };

    // What a subscriber did with a delivery.
    struct Consumed {
        // `done` was signalled on the GL side.
        bool signalled = false;
        // Nothing reached the textures; the pages are composed again for the subscriber.
        bool failed = false;
        // The rung later deliveries take; empty keeps the current one.
        std::optional<gpu::GlHandoffPath> path;
    };

    using Wants = std::function<bool(const std::string& uri)>;

    static LivePaintFeed& instance();

    LivePaintFeed();
    ~LivePaintFeed();
    LivePaintFeed(const LivePaintFeed&) = delete;
    LivePaintFeed& operator=(const LivePaintFeed&) = delete;

    /**
     * @brief Subscribes to the deliveries of every painting node with a target wants accepts. notify
     * is called, from the publishing thread and without any lock held, after each delivery. A new
     * subscriber's deliveries are in host memory until it names its rung.
     **/
    int subscribe(Wants wants, std::function<void()> notify);
    // The subscriber's GL side must have deleted what it imported for it first.
    void unsubscribe(int subscriber);
    // The rung the subscriber's later deliveries take; empty for host memory.
    void setPath(int subscriber, std::optional<gpu::GlHandoffPath> path);

    /**
     * @brief Composes the changed pages of paint, as request asks, for every subscriber that wants a
     * target of them, and delivers them. request's external, waits, signalSemaphores and pages are
     * chosen here. Without a subscriber it composes as asked. *rects receives what compose() wrote.
     * The paint must outlive its deliveries: dropNode() before it goes.
     **/
    gpu::GpuStatus publish(const Node* node,
                           gpu::GpuTexelPaint& paint,
                           const gpu::GpuTexelPaint::Compose& request,
                           const Targets& targets,
                           std::vector<ComposedRect>* rects);

    // Delivers texels composed on the host, laid out as rects say, to every subscriber, as the
    // Readback rung does.
    void publishHost(const Node* node,
                     const std::vector<ComposedRect>& rects,
                     std::shared_ptr<const std::vector<float>> texels,
                     const Targets& targets);

    // The stroke is over: a later subscriber is not owed its pages.
    void endStroke(const Node* node);
    // Drops the node's device deliveries, before its paint's buffer goes.
    void dropNode(const Node* node);

    // Whether subscriber has a delivery to take.
    bool pending(int subscriber) const;

    /**
     * @brief Runs job on each delivery for subscriber, oldest first, with no compose of its node
     * running until job returns. Called on the thread that has the subscriber's GL context current.
     **/
    void consume(int subscriber, const std::function<Consumed(const Delivery&)>& job);

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_HAVE_GPU

#endif // Engine_Nodes_Scene_LivePaintFeed_h
