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

#include <array>
#include <atomic>
#include <chrono>
#include <compare>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/RectI.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GlInterop.h"
#include "Engine/Gpu/GpuTexelPaint.h"
#endif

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
 *
 * Without GPU support only host deliveries exist: publishHost() hands every viewport what the CPU wrote.
 **/
class LivePaintFeed {
public:
#ifdef NATRON_HAVE_GPU
    using PageKey = gpu::GpuTexelPaint::PageKey;
    using ComposedRect = gpu::GpuTexelPaint::ComposedRect;
#else
    // As gpu::GpuTexelPaint has them.
    struct PageKey {
        int tile = 1001;
        int plane = 0;
        int px = 0;
        int py = 0;

        auto operator<=>(const PageKey&) const = default;
    };

    struct ComposedRect {
        int tile = 1001;
        int plane = 0;
        int x = 0;
        int y = 0;
        int width = 0;
        int height = 0;
        uint64_t offset = 0;
        std::array<int, 4> painted {};
    };
#endif

    // A texture the composed texels of a tile and plane land in, as
    // LiveTextureStore::getFrozenTargets() finds it: window in the tile's texels.
    struct Target {
        std::string uri;
        int layer = -1;
        int width = 0;
        int height = 0;
        RectI window;
    };
    using Targets = std::map<std::pair<int, int>, std::vector<Target>>;

    // One rectangle to write: rect in the texels of the texture from the bottom-left; its first texel
    // `offset` bytes into the delivery's texels, rowLength texels between the starts of two rows.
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
        // Rises with every delivery made; a subscriber takes a node's deliveries in its order.
        uint64_t sequence = 0;
        std::shared_ptr<const std::vector<float>> host;
        std::vector<Upload> uploads;
        std::vector<PageKey> pages;
        // Made by a stroke's last publish().
        bool last = false;
        // Shared by the deliveries of a stroke's last publish(), and unique to it; zero for any other.
        uint64_t finalSequence = 0;
        // Brings texels laid since the publish before, not only pages owed again.
        bool laid = false;
        // steady_clock nanoseconds since its epoch when the newest paint whose texels it carries began
        // reading its stroke: input before then is drawn in it. Zero when unknown.
        uint64_t laidFromNs = 0;
        // Host texels published once their stroke ended: none of a later stroke's paint.
        bool afterStroke = false;
#ifdef NATRON_HAVE_GPU
        gpu::GpuDevice* device = nullptr;
        // The rung the texels were handed over for; empty when they are in host.
        std::optional<gpu::GlHandoffPath> path;
        // The composed buffer and its generation, unique in the process, for a device rung.
        const gpu::GpuBuffer* buffer = nullptr;
        uint64_t generation = 0;
        // ZeroCopy only: GL waits on ready, when waitReady, before reading, and signals done after.
        // The pair's generation is unique in the process: a handle may come back for a new pair.
        VkSemaphore ready = VK_NULL_HANDLE;
        VkSemaphore done = VK_NULL_HANDLE;
        uint64_t semaphoreGeneration = 0;
        bool waitReady = false;
        // Set once the compose that wrote buffer failed after it was submitted: ready is never
        // signalled, and GL must not wait on it.
        std::shared_ptr<const std::atomic<bool>> composeFailed;
        /**
         * Keeps buffer and the semaphores alive, and dropNode() waiting, until reset. The job resets
         * it once it has imported what it needs, before waiting on GL work, and must not touch
         * buffer after; consume() resets it when the job returns.
         **/
        std::shared_ptr<void> lease;
        // The last delivery of a stroke endStroke() ended before it was taken.
        bool lastOfStroke = false;
#endif
    };

    // What a subscriber did with a delivery.
    struct Consumed {
        // Nothing reached the textures; the pages are composed again for the subscriber.
        bool failed = false;
#ifdef NATRON_HAVE_GPU
        // `done` was signalled on the GL side.
        bool signalled = false;
        // The rung later deliveries take; empty keeps the current one.
        std::optional<gpu::GlHandoffPath> path;
#endif
    };

    using Wants = std::function<bool(const std::string& uri)>;

    // What a publish did with the pages it was given.
    enum class HandOff {
        // No subscriber wants them.
        none,
        composed,
        // Every subscriber composed for has yet to take its last delivery.
        deferred,
        // Every subscriber that wants them is lagging.
        skipped,
    };

    static LivePaintFeed& instance();

    LivePaintFeed();
    ~LivePaintFeed();
    LivePaintFeed(const LivePaintFeed&) = delete;
    LivePaintFeed& operator=(const LivePaintFeed&) = delete;

    /**
     * @brief Subscribes to the deliveries of every painting node with a target wants accepts. notify
     * is called, from the publishing thread and without any of the feed's locks held, after each
     * delivery, and never after unsubscribe() returns. A new subscriber's deliveries are in host
     * memory until it names its rung.
     **/
    int subscribe(Wants wants, std::function<void()> notify);
    /**
     * @brief Waits for any notify of the subscriber running on another thread to return, so notify
     * must not wait on a lock the caller holds. The subscriber's GL side must have deleted what it
     * imported for it first.
     **/
    void unsubscribe(int subscriber);

#ifdef NATRON_HAVE_GPU
    // The rung the subscriber's later deliveries take; empty for host memory.
    void setPath(int subscriber, std::optional<gpu::GlHandoffPath> path);

    /**
     * @brief Composes the changed pages of paint, as request asks, for every subscriber that wants a
     * target of them, and delivers them. request's external, waits, signalSemaphores, pages and wait
     * are chosen here. Without a subscriber it composes only when rects is given, as asked, and
     * otherwise leaves the pages changed for a later subscriber. Without rects, while every
     * subscriber has yet to take its last device delivery, it composes nothing, owes the pages to
     * them and calls the node's drain once one takes it, so that a paint composes at most once per
     * frame shown. A subscriber that leaves a device delivery untaken for longer than a few frames,
     * hidden or no longer drawing, is skipped and owed the pages until it takes something again.
     * A stroke's last publish, last, never defers: it composes over a delivery not taken yet, which
     * it replaces, so that the stroke's final texels reach every subscriber not skipped without
     * waiting for a frame; *finalSequence receives its deliveries' finalSequence, or zero when it
     * made none. *rects receives what compose() wrote. laidFromNs becomes the deliveries'
     * Delivery::laidFromNs. The paint must outlive its deliveries: dropNode() before it goes.
     **/
    gpu::GpuStatus publish(const Node* node,
                           gpu::GpuTexelPaint& paint,
                           const gpu::GpuTexelPaint::Compose& request,
                           const Targets& targets,
                           std::vector<ComposedRect>* rects,
                           bool last = false,
                           HandOff* handOff = nullptr,
                           uint64_t* finalSequence = nullptr,
                           uint64_t laidFromNs = 0);

    /**
     * @brief The node's compose that publish() did not wait for failed once submitted: its device
     * deliveries not taken yet are dropped and owed, and its semaphores forgotten. Called by the
     * painter's wait that finds it; never takes a node's use.
     **/
    void composeFailed(const Node* node);

    // How long a device delivery stays untaken before its subscriber is skipped; zero restores the
    // default of a few frames.
    static void setLaggingForTests(std::chrono::milliseconds lag);
#endif

    /**
     * @brief Sets what consume() calls, with none of the feed's locks held and on the consuming
     * thread, once a subscriber takes a delivery while a publish of node was deferred, or comes back
     * after it was skipped: drain publishes the pages owed. Empty clears it; endStroke() and
     * dropNode() clear it too.
     **/
    void setDrain(const Node* node, std::function<void()> drain);
    // Whether a subscriber that is not skipped is owed pages of node.
    bool owes(const Node* node) const;

    /**
     * @brief Delivers texels composed on the host, laid out as rects say, to every subscriber, as the
     * Readback rung does. With unlessShown, a rect is not delivered to a subscriber that took, without
     * failing, the device delivery of an ended stroke that last held each of its pages for each of
     * the rect's targets, or, of a page outside rect.painted, those within kComposeFillBand of the
     * texels its fill band reaches: those texels are on its screen already. afterStroke marks the
     * deliveries as Delivery::afterStroke.
     **/
    void publishHost(const Node* node,
                     const std::vector<ComposedRect>& rects,
                     std::shared_ptr<const std::vector<float>> texels,
                     const Targets& targets,
                     bool unlessShown = false,
                     bool afterStroke = false);

    /**
     * @brief The stroke is over: a later subscriber is not owed its pages, and every subscriber is
     * asked to forget what it imported for the node. A subscriber with a device delivery not taken
     * yet, the stroke's last, keeps it and forgets once it takes it.
     **/
    void endStroke(const Node* node);
    /**
     * @brief Drops the node's deliveries and asks every subscriber to forget what it imported for it,
     * before its paint's buffer goes. Waits for a GL side importing the buffer, never for GL work.
     **/
    void dropNode(const Node* node);

    // Whether subscriber has a delivery to take.
    bool pending(int subscriber) const;

    // A subscriber drew a frame showing the delivery with this Delivery::finalSequence. Any thread.
    void noteFinalShown(uint64_t finalSequence);
    /**
     * @brief Waits until a frame showing finalSequence is drawn, for at most limit or until stop
     * returns true. Whether it was drawn; true at once for zero.
     **/
    bool awaitFinalShown(uint64_t finalSequence,
                         std::chrono::milliseconds limit,
                         const std::function<bool()>& stop) const;

    /**
     * @brief Calls forget for each node endStroke() or dropNode() asked the subscriber to forget,
     * then runs job on each delivery for subscriber, a node's oldest first, with no compose of its
     * node running until job returns. Called on the thread that has the subscriber's GL context
     * current.
     **/
    void consume(int subscriber,
                 const std::function<Consumed(Delivery&)>& job,
                 const std::function<void(const Node*)>& forget = {});

    struct Stats {
        // Publishes, device and host, that some subscriber wanted a target of, and those none did.
        uint64_t wanted = 0;
        uint64_t unwanted = 0;
        // Host deliveries queued for subscribers.
        uint64_t hostQueued = 0;
    };
    // Since the process began. Any thread.
    Stats getStats() const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_LivePaintFeed_h
