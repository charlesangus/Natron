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

#include "LivePaintFeed.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <shared_mutex>

NATRON_NAMESPACE_ENTER

namespace {
using PageKey = LivePaintFeed::PageKey;

constexpr uint64_t kTexelBytes = 4 * sizeof(float);
#ifdef NATRON_HAVE_GPU
// A subscriber that leaves a device delivery untaken this long, a few frames, is skipped by later
// composes until it takes something again.
constexpr std::chrono::milliseconds kLagging(50);
std::atomic<int64_t> gLaggingMs { kLagging.count() };
#endif

#ifdef NATRON_HAVE_GPU
std::atomic<uint64_t> gSemaphoreGeneration { 0 };

class Semaphores {
public:
    explicit Semaphores(gpu::GpuDevice& device)
        : device(&device)
        , generation(gSemaphoreGeneration.fetch_add(1, std::memory_order_relaxed) + 1)
    {
    }

    ~Semaphores()
    {
        // A submit that waits on or signals them may still be pending.
        if (device->hasAbandonedWork()) {
            return;
        }
        device->destroyWhenRetired([on = device->device(), ready = ready, done = done]() {
            for (VkSemaphore semaphore : { ready, done }) {
                if (semaphore != VK_NULL_HANDLE) {
                    vkDestroySemaphore(on, semaphore, nullptr);
                }
            }
        });
    }

    Semaphores(const Semaphores&) = delete;
    Semaphores& operator=(const Semaphores&) = delete;

    gpu::GpuStatus create()
    {
        gpu::GpuStatus s = gpu::createExportableSemaphore(*device, &ready);
        if (s) {
            s = gpu::createExportableSemaphore(*device, &done);
        }

        return s;
    }

    gpu::GpuDevice* device;
    const uint64_t generation;
    VkSemaphore ready = VK_NULL_HANDLE;
    VkSemaphore done = VK_NULL_HANDLE;
};
#endif // NATRON_HAVE_GPU

// A subscriber's notify, with the calls of it running now, so that unsubscribe() can wait for them.
struct Gate {
    std::mutex mutex;
    std::condition_variable idle;
    int running = 0;
    bool open = true;
    std::function<void()> notify;
};

// The gate whose notify this thread is in, so that a notify that unsubscribes does not wait for itself.
thread_local const Gate* tNotifying = nullptr;

void
callGates(const std::vector<std::shared_ptr<Gate>>& gates)
{
    for (const std::shared_ptr<Gate>& gate : gates) {
        {
            std::lock_guard<std::mutex> lock(gate->mutex);
            if (!gate->open) {
                continue;
            }
            ++gate->running;
        }
        struct Leave {
            Gate& gate;
            const Gate* outer;

            ~Leave()
            {
                tNotifying = outer;
                {
                    std::lock_guard<std::mutex> lock(gate.mutex);
                    --gate.running;
                }
                gate.idle.notify_all();
            }
        } const leave { *gate, tNotifying };
        tNotifying = gate.get();
        gate->notify();
    }
}

struct Channel {
    std::deque<LivePaintFeed::Delivery> onHost;
    std::set<PageKey> owed;
#ifdef NATRON_HAVE_GPU
    std::shared_ptr<Semaphores> semaphores;
    // Signalled by a compose and not yet waited for by GL.
    bool readyPending = false;
    // Signalled by GL and not yet waited for by a compose.
    bool donePending = false;
    std::optional<LivePaintFeed::Delivery> onDevice;
    // Since when the subscriber has had a device delivery to take, replaced or not; empty without one.
    std::optional<std::chrono::steady_clock::time_point> waitingSince;
    // Composes skip the subscriber, owing it the pages instead, until it takes something again.
    bool lagging = false;
    // The pages of the current stroke, per texture, that a device delivery taken without failing
    // carried.
    std::map<std::string, std::set<PageKey>> shown;
    // The pages, per texture, whose ended stroke's last texels a device delivery taken without
    // failing carried: a host rewrite of them would show nothing new.
    std::map<std::string, std::set<PageKey>> settled;
    // endStroke() kept onDevice, the stroke's last delivery: the subscriber forgets the node once it
    // takes it.
    bool forgetAfter = false;

    void forgetSemaphores()
    {
        semaphores.reset();
        readyPending = false;
        donePending = false;
    }

    // The composed buffer no longer holds what onDevice points at.
    void owePending()
    {
        if (onDevice) {
            owed.insert(onDevice->pages.begin(), onDevice->pages.end());
            onDevice.reset();
        }
    }
#endif

    bool holdsDelivery() const
    {
#ifdef NATRON_HAVE_GPU
        if (onDevice || forgetAfter || (lagging && !owed.empty())) {
            return true;
        }
#endif

        return !onHost.empty();
    }
};

struct Subscriber {
    LivePaintFeed::Wants wants;
    // Null without a notify.
    std::shared_ptr<Gate> gate;
#ifdef NATRON_HAVE_GPU
    std::optional<gpu::GlHandoffPath> path;
#endif
    std::map<const Node*, Channel> channels;
    std::set<const Node*> forgets;
};

struct NodeState {
    // Held exclusively while a compose writes the node's buffer, shared while a GL side reads it.
    std::shared_mutex use;
    // Held shared while a GL side imports the buffer and the semaphores, and exclusively by
    // dropNode(), after which they may go; it never waits for GL work.
    std::shared_mutex lease;
    // Under lease.
    bool dropped = false;
    std::set<PageKey> stroke;
    // Under the feed's mutex: a publish was deferred until a subscriber takes its device delivery.
    bool deferred = false;
#ifdef NATRON_HAVE_GPU
    // Under the feed's mutex: set when the last compose that did not wait for its work failed after.
    std::shared_ptr<std::atomic<bool>> composeFailed;
#endif
};

bool
wantsAny(const Subscriber& subscriber,
         const LivePaintFeed::Targets& targets)
{
    for (const auto& tile : targets) {
        for (const LivePaintFeed::Target& target : tile.second) {
            if (subscriber.wants(target.uri)) {
                return true;
            }
        }
    }

    return false;
}

std::vector<LivePaintFeed::Upload>
uploadsFor(const Subscriber& subscriber,
           const std::vector<LivePaintFeed::ComposedRect>& rects,
           const LivePaintFeed::Targets& targets)
{
    std::vector<LivePaintFeed::Upload> uploads;
    for (const LivePaintFeed::ComposedRect& rect : rects) {
        const LivePaintFeed::Targets::const_iterator found = targets.find(std::make_pair(rect.tile, rect.plane));
        if (found == targets.end()) {
            continue;
        }
        const RectI composed(rect.x, rect.y, rect.x + rect.width, rect.y + rect.height);
        for (const LivePaintFeed::Target& target : found->second) {
            const RectI& window = target.window;
            const RectI inside = composed.intersect(window);
            // As LiveTextureStore::rewriteFrozen() leaves a texture whose buffer does not cover its window.
            if (inside.isNull() || (window.width() != target.width) || (window.height() != target.height) || !subscriber.wants(target.uri)) {
                continue;
            }
            LivePaintFeed::Upload upload;
            upload.uri = target.uri;
            upload.layer = target.layer;
            upload.width = target.width;
            upload.height = target.height;
            upload.rect = RectI(inside.x1 - window.x1, inside.y1 - window.y1, inside.x2 - window.x1, inside.y2 - window.y1);
            upload.offset = rect.offset + (uint64_t(inside.y1 - rect.y) * uint64_t(rect.width) + uint64_t(inside.x1 - rect.x)) * kTexelBytes;
            upload.rowLength = rect.width;
            uploads.push_back(std::move(upload));
        }
    }

    return uploads;
}

#ifdef NATRON_HAVE_GPU
bool
onDeviceRung(const std::optional<gpu::GlHandoffPath>& path)
{
    return path && (*path != gpu::GlHandoffPath::Readback);
}

struct Lease {
    std::shared_lock<std::shared_mutex> lock;
    std::shared_ptr<Semaphores> semaphores;
};

// Whether the part of page key that the rectangle [x1, x2) x [y1, y2) covers lies within
// kComposeFillBand of a settled page around it, so that the composes that settled those pages
// carried it too: a straight target's compose fills the transparent texels around the pages it
// writes, as a host rewrite of them does.
bool
bandSettled(const std::set<PageKey>& settled,
            const PageKey& key,
            int x1,
            int y1,
            int x2,
            int y2)
{
    constexpr int page = gpu::GpuTexelPaint::kPageSize;
    constexpr int band = gpu::GpuTexelPaint::kComposeFillBand;
    const int edges[4] = { 0, band, page - band, page };
    const int left = std::max(x1, key.px * page) - key.px * page;
    const int right = std::min(x2, (key.px + 1) * page) - key.px * page;
    const int bottom = std::max(y1, key.py * page) - key.py * page;
    const int top = std::min(y2, (key.py + 1) * page) - key.py * page;
    for (int j = 0; j < 3; ++j) {
        if ((top <= edges[j]) || (bottom >= edges[j + 1])) {
            continue;
        }
        for (int i = 0; i < 3; ++i) {
            if ((right <= edges[i]) || (left >= edges[i + 1])) {
                continue;
            }
            // A cell in column i reaches the page to its left only from i == 0, that to its right
            // only from i == 2, and those above and below likewise from row j.
            bool covered = false;
            for (int dy = -1; (dy <= 1) && !covered; ++dy) {
                if (((dy == -1) && (j != 0)) || ((dy == 1) && (j != 2))) {
                    continue;
                }
                for (int dx = -1; (dx <= 1) && !covered; ++dx) {
                    if (((dx == -1) && (i != 0)) || ((dx == 1) && (i != 2)) || ((dx == 0) && (dy == 0))) {
                        continue;
                    }
                    PageKey around = key;
                    around.px += dx;
                    around.py += dy;
                    covered = settled.count(around) != 0;
                }
            }
            if (!covered) {
                return false;
            }
        }
    }

    return true;
}

// Whether the subscriber has every page rect covers settled, for each target of rect's tile it wants:
// each page rect.painted covers, and of each page only its fill band covers, the texels within
// kComposeFillBand of a settled one.
bool
settledFor(const Subscriber& subscriber,
           const Channel& channel,
           const LivePaintFeed::ComposedRect& rect,
           const LivePaintFeed::Targets& targets)
{
    const LivePaintFeed::Targets::const_iterator found = targets.find(std::make_pair(rect.tile, rect.plane));
    if ((found == targets.end()) || (rect.x < 0) || (rect.y < 0) || (rect.width <= 0) || (rect.height <= 0)) {
        return false;
    }
    constexpr int page = gpu::GpuTexelPaint::kPageSize;
    bool any = false;
    for (const LivePaintFeed::Target& target : found->second) {
        if (!subscriber.wants(target.uri)) {
            continue;
        }
        any = true;
        const std::map<std::string, std::set<PageKey>>::const_iterator pages = channel.settled.find(target.uri);
        if (pages == channel.settled.end()) {
            return false;
        }
        for (int py = rect.y / page; py * page < rect.y + rect.height; ++py) {
            for (int px = rect.x / page; px * page < rect.x + rect.width; ++px) {
                PageKey key;
                key.tile = rect.tile;
                key.plane = rect.plane;
                key.px = px;
                key.py = py;
                const bool paintedPage = (px * page < rect.painted[2]) && ((px + 1) * page > rect.painted[0]) && (py * page < rect.painted[3])
                    && ((py + 1) * page > rect.painted[1]);
                if (!pages->second.count(key) && (paintedPage || !bandSettled(pages->second, key, rect.x, rect.y, rect.x + rect.width, rect.y + rect.height))) {
                    return false;
                }
            }
        }
    }

    return any;
}
#endif
} // anonymous namespace

struct LivePaintFeed::Implementation {
    mutable std::mutex mutex;
    std::atomic<uint64_t> wanted { 0 };
    std::atomic<uint64_t> unwanted { 0 };
    std::atomic<uint64_t> hostQueued { 0 };
    int next = 1;
    uint64_t sequence = 0;
    uint64_t finals = 0;
    // The greatest Delivery::finalSequence a frame showed; finals only rise.
    mutable std::mutex shownMutex;
    mutable std::condition_variable shownChanged;
    uint64_t finalShown = 0;
    std::map<int, Subscriber> subscribers;
    std::map<const Node*, std::shared_ptr<NodeState>> nodes;
    std::map<const Node*, std::function<void()>> drains;

    std::shared_ptr<NodeState> nodeState(const Node* node)
    {
        std::shared_ptr<NodeState>& state = nodes[node];
        if (!state) {
            state = std::make_shared<NodeState>();
        }

        return state;
    }

    // Needs mutex. The subscribers that want a target, each with its channel for node, made owing the
    // stroke so far when new.
    std::vector<std::pair<int, Channel*>> channelsFor(const Node* node,
                                                      const NodeState& state,
                                                      const Targets& targets)
    {
        std::vector<std::pair<int, Channel*>> out;
        for (auto& entry : subscribers) {
            if (!wantsAny(entry.second, targets)) {
                continue;
            }
            const std::map<const Node*, Channel>::iterator found = entry.second.channels.find(node);
            Channel* channel = nullptr;
            if (found == entry.second.channels.end()) {
                channel = &entry.second.channels[node];
                channel->owed = state.stroke;
            } else {
                channel = &found->second;
            }
            out.emplace_back(entry.first, channel);
        }
        ++(out.empty() ? unwanted : wanted);

        return out;
    }

    // Needs mutex. The gates of the subscribers holding a channel for node, each asked to forget it.
    std::vector<std::shared_ptr<Gate>> askToForget(const Node* node,
                                                   bool dropChannels)
    {
        std::vector<std::shared_ptr<Gate>> gates;
        for (auto& entry : subscribers) {
            const std::map<const Node*, Channel>::iterator channel = entry.second.channels.find(node);
            if (channel == entry.second.channels.end()) {
                continue;
            }
            if (dropChannels) {
                entry.second.channels.erase(channel);
            } else {
#ifdef NATRON_HAVE_GPU
                if (channel->second.forgetAfter) {
                    continue;
                }
#endif
                channel->second.owed.clear();
#ifdef NATRON_HAVE_GPU
                channel->second.onDevice.reset();
                channel->second.waitingSince.reset();
                channel->second.lagging = false;
#endif
            }
            entry.second.forgets.insert(node);
            if (entry.second.gate) {
                gates.push_back(entry.second.gate);
            }
        }

        return gates;
    }
};

LivePaintFeed&
LivePaintFeed::instance()
{
    static LivePaintFeed feed;

    return feed;
}

LivePaintFeed::LivePaintFeed()
    : _imp(new Implementation)
{
}

LivePaintFeed::~LivePaintFeed() = default;

int
LivePaintFeed::subscribe(Wants wants,
                         std::function<void()> notify)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    const int id = _imp->next++;
    Subscriber& subscriber = _imp->subscribers[id];
    subscriber.wants = wants ? std::move(wants) : Wants([](const std::string&) { return true; });
    if (notify) {
        subscriber.gate = std::make_shared<Gate>();
        subscriber.gate->notify = std::move(notify);
    }

    return id;
}

void
LivePaintFeed::unsubscribe(int subscriber)
{
    std::shared_ptr<Gate> gate;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        const std::map<int, Subscriber>::iterator found = _imp->subscribers.find(subscriber);
        if (found == _imp->subscribers.end()) {
            return;
        }
        gate = found->second.gate;
        _imp->subscribers.erase(found);
    }
    if (!gate) {
        return;
    }
    std::unique_lock<std::mutex> lock(gate->mutex);
    gate->open = false;
    const int own = (tNotifying == gate.get()) ? 1 : 0;
    gate->idle.wait(lock, [&gate, own]() { return gate->running <= own; });
}

#ifdef NATRON_HAVE_GPU
void
LivePaintFeed::setPath(int subscriber,
                       std::optional<gpu::GlHandoffPath> path)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    const std::map<int, Subscriber>::iterator found = _imp->subscribers.find(subscriber);

    if (found != _imp->subscribers.end()) {
        found->second.path = path;
    }
}

gpu::GpuStatus
LivePaintFeed::publish(const Node* node,
                       gpu::GpuTexelPaint& paint,
                       const gpu::GpuTexelPaint::Compose& request,
                       const Targets& targets,
                       std::vector<ComposedRect>* rects,
                       bool last,
                       HandOff* handOff,
                       uint64_t* finalSequence,
                       uint64_t laidFromNs)
{
    HandOff ignored = HandOff::none;
    HandOff& outcome = handOff ? *handOff : ignored;
    outcome = HandOff::none;
    if (finalSequence) {
        *finalSequence = 0;
    }
    std::shared_ptr<NodeState> state;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        state = _imp->nodeState(node);
    }
    const std::unique_lock<std::shared_mutex> use(state->use);

    gpu::GpuDevice& device = paint.device();
    const bool exportable = device.info().externalMemoryFd;
    const bool semaphoresExportable = device.info().externalSemaphoreFd;
    struct Plan {
        int subscriber = 0;
        // Empty for a host delivery.
        std::optional<gpu::GlHandoffPath> path;
        std::shared_ptr<Semaphores> semaphores;
        bool waits = false;
        bool signalReady = false;
    };
    std::vector<Plan> plans;
    // The subscribers skipped as lagging, owed what this publish composes.
    std::vector<int> skipped;
    std::set<PageKey> extra;
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        const std::vector<std::pair<int, Channel*>> channels = _imp->channelsFor(node, *state, targets);
        bool behind = false;
        bool ready = false;
        for (const std::pair<int, Channel*>& entry : channels) {
            Channel& channel = *entry.second;
            if (!rects) {
                if (!channel.lagging && channel.onDevice && channel.waitingSince && (now - *channel.waitingSince > std::chrono::milliseconds(gLaggingMs.load(std::memory_order_relaxed)))) {
                    channel.lagging = true;
                    channel.owePending();
                    channel.waitingSince.reset();
                }
                if (channel.lagging) {
                    skipped.push_back(entry.first);
                    continue;
                }
            }
            if (channel.onDevice) {
                behind = true;
            } else {
                ready = true;
            }
            Plan plan;
            plan.subscriber = entry.first;
            const std::optional<gpu::GlHandoffPath> path = _imp->subscribers[entry.first].path;
            if (onDeviceRung(path) && exportable) {
                plan.path = path;
            }
            if (plan.path == gpu::GlHandoffPath::ZeroCopy) {
                if (semaphoresExportable && (!channel.semaphores || (channel.semaphores->device != &device))) {
                    channel.forgetSemaphores();
                    std::shared_ptr<Semaphores> made = std::make_shared<Semaphores>(device);
                    if (made->create()) {
                        channel.semaphores = made;
                    }
                }
                if (channel.semaphores) {
                    plan.semaphores = channel.semaphores;
                    plan.waits = channel.donePending;
                    plan.signalReady = !channel.readyPending;
                } else {
                    plan.path = gpu::GlHandoffPath::ZeroCopyHostSync;
                }
            }
            extra.insert(channel.owed.begin(), channel.owed.end());
            if (channel.onDevice) {
                extra.insert(channel.onDevice->pages.begin(), channel.onDevice->pages.end());
            }
            plans.push_back(plan);
        }
        if (!rects && (plans.empty() || (behind && !ready && !last))) {
            const std::vector<PageKey> pages = request.pages.empty() ? paint.dirtyPages() : std::vector<PageKey>(request.pages.begin(), request.pages.end());
            state->stroke.insert(pages.begin(), pages.end());
            for (const std::pair<int, Channel*>& entry : channels) {
                // Without a subscriber composed for, the pages stay changed in paint and are owed to
                // those skipped. Otherwise none has taken its last delivery yet: composing again would
                // only replace it before it is shown, so the pages wait for the first to take it.
                if (entry.second->lagging || !plans.empty()) {
                    entry.second->owed.insert(pages.begin(), pages.end());
                }
            }
            state->deferred = state->deferred || !plans.empty();
            outcome = !plans.empty() ? HandOff::deferred : (skipped.empty() ? HandOff::none : HandOff::skipped);

            return {};
        }
    }

    std::vector<VkSemaphore> waits;
    std::vector<VkSemaphore> signalSemaphores;
    bool external = plans.empty() && request.external;
    bool host = false;
    for (const Plan& plan : plans) {
        external = external || plan.path.has_value();
        host = host || !plan.path;
        if (plan.waits) {
            waits.push_back(plan.semaphores->done);
        }
        if (plan.signalReady) {
            signalSemaphores.push_back(plan.semaphores->ready);
        }
    }
    std::vector<PageKey> pages = request.pages.empty() ? paint.dirtyPages() : std::vector<PageKey>(request.pages.begin(), request.pages.end());
    const bool laid = !pages.empty();
    gpu::GpuTexelPaint::Compose compose = request;
    if (!extra.empty()) {
        pages.insert(pages.end(), extra.begin(), extra.end());
        std::sort(pages.begin(), pages.end());
        pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
        compose.pages = pages;
    }
    compose.external = external;
    compose.waits = waits;
    compose.signalSemaphores = signalSemaphores;
    // Only GL waiting on the ready semaphore orders every reader after the compose; the painter waits
    // for it itself before its next use of the device.
    const auto ordered = [](const Plan& plan) { return (plan.path == gpu::GlHandoffPath::ZeroCopy) && plan.signalReady; };
    compose.wait = plans.empty() || !std::all_of(plans.begin(), plans.end(), ordered);
    std::shared_ptr<std::atomic<bool>> failedLater;
    if (!compose.wait) {
        failedLater = std::make_shared<std::atomic<bool>>(false);
        compose.failedLater = [this, node]() { composeFailed(node); };
    }
    std::vector<ComposedRect> local;
    std::vector<ComposedRect>& composed = rects ? *rects : local;
    const gpu::GpuStatus s = paint.compose(compose, composed);
    if (s && !plans.empty()) {
        outcome = HandOff::composed;
    }
    std::shared_ptr<std::vector<float>> texels;
    if (s && host && !composed.empty()) {
        texels = std::make_shared<std::vector<float>>();
        if (!paint.readComposed(*texels)) {
            texels.reset();
        }
    }

    std::vector<std::shared_ptr<Gate>> notify;
    uint64_t finals = 0;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        // A compose that wrote, or may have, leaves nothing of the buffer's last texels: every device
        // delivery not taken yet, a subscriber's that no longer wants the node's targets too, is owed.
        if (!s || !composed.empty()) {
            for (auto& subscriber : _imp->subscribers) {
                const std::map<const Node*, Channel>::iterator channel = subscriber.second.channels.find(node);
                if (channel != subscriber.second.channels.end()) {
                    channel->second.owePending();
                }
            }
        }
        for (int id : skipped) {
            const std::map<int, Subscriber>::iterator subscriber = _imp->subscribers.find(id);
            if (subscriber == _imp->subscribers.end()) {
                continue;
            }
            const std::map<const Node*, Channel>::iterator channel = subscriber->second.channels.find(node);
            if (channel != subscriber->second.channels.end()) {
                channel->second.owed.insert(pages.begin(), pages.end());
            }
        }
        const struct Settle {
            Implementation& imp;
            const Node* node;

            // A subscriber left without a device delivery is no longer waiting to take one.
            ~Settle()
            {
                for (auto& subscriber : imp.subscribers) {
                    const std::map<const Node*, Channel>::iterator channel = subscriber.second.channels.find(node);
                    if ((channel != subscriber.second.channels.end()) && !channel->second.onDevice) {
                        channel->second.waitingSince.reset();
                    }
                }
            }
        } settle { *_imp, node };
        if (!s) {
            // The semaphores' states are unknown.
            for (const Plan& plan : plans) {
                const std::map<int, Subscriber>::iterator subscriber = _imp->subscribers.find(plan.subscriber);
                if (subscriber == _imp->subscribers.end()) {
                    continue;
                }
                const std::map<const Node*, Channel>::iterator channel = subscriber->second.channels.find(node);
                if ((channel != subscriber->second.channels.end()) && plan.semaphores && (channel->second.semaphores == plan.semaphores)) {
                    channel->second.forgetSemaphores();
                }
            }

            return s;
        }
        state->stroke.insert(pages.begin(), pages.end());
        state->deferred = false;
        state->composeFailed = failedLater;
        // An empty compose neither waits nor signals.
        if (composed.empty()) {
            return s;
        }
        for (const Plan& plan : plans) {
            const std::map<int, Subscriber>::iterator subscriber = _imp->subscribers.find(plan.subscriber);
            if (subscriber == _imp->subscribers.end()) {
                continue;
            }
            const std::map<const Node*, Channel>::iterator found = subscriber->second.channels.find(node);
            if (found == subscriber->second.channels.end()) {
                continue;
            }
            Channel& channel = found->second;
            if (plan.semaphores && (channel.semaphores == plan.semaphores)) {
                if (plan.waits) {
                    channel.donePending = false;
                }
                if (plan.signalReady) {
                    channel.readyPending = true;
                }
            }
            if (!plan.path && !texels) {
                channel.owed.insert(pages.begin(), pages.end());
                continue;
            }
            channel.owed.clear();
            Delivery delivery;
            delivery.node = node;
            delivery.device = &device;
            delivery.path = plan.path;
            delivery.uploads = uploadsFor(subscriber->second, composed, targets);
            delivery.pages = pages;
            delivery.last = last;
            delivery.laid = laid;
            delivery.laidFromNs = laidFromNs;
            if (delivery.uploads.empty()) {
                continue;
            }
            delivery.sequence = ++_imp->sequence;
            if (last) {
                if (!finals) {
                    finals = ++_imp->finals;
                }
                delivery.finalSequence = finals;
            }
            if (plan.path) {
                delivery.buffer = &paint.composed();
                delivery.generation = paint.composedGeneration();
                delivery.composeFailed = failedLater;
                channel.onDevice = std::move(delivery);
                channel.lagging = false;
                if (!channel.waitingSince) {
                    channel.waitingSince = now;
                }
            } else {
                delivery.host = texels;
                channel.onHost.push_back(std::move(delivery));
            }
            if (subscriber->second.gate) {
                notify.push_back(subscriber->second.gate);
            }
        }
    }
    if (finalSequence) {
        *finalSequence = finals;
    }
    callGates(notify);

    return s;
} // LivePaintFeed::publish

void
LivePaintFeed::setLaggingForTests(std::chrono::milliseconds lag)
{
    gLaggingMs.store((lag.count() > 0) ? int64_t(lag.count()) : int64_t(kLagging.count()), std::memory_order_relaxed);
}

void
LivePaintFeed::composeFailed(const Node* node)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    const std::map<const Node*, std::shared_ptr<NodeState>>::iterator state = _imp->nodes.find(node);
    if ((state != _imp->nodes.end()) && state->second->composeFailed) {
        state->second->composeFailed->store(true, std::memory_order_release);
    }
    for (auto& subscriber : _imp->subscribers) {
        const std::map<const Node*, Channel>::iterator channel = subscriber.second.channels.find(node);
        if (channel == subscriber.second.channels.end()) {
            continue;
        }
        channel->second.owePending();
        channel->second.waitingSince.reset();
        channel->second.forgetSemaphores();
    }
}
#endif // NATRON_HAVE_GPU

void
LivePaintFeed::setDrain(const Node* node,
                        std::function<void()> drain)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    if (drain) {
        _imp->drains[node] = std::move(drain);
    } else {
        _imp->drains.erase(node);
    }
}

void
LivePaintFeed::noteFinalShown(uint64_t finalSequence)
{
    {
        std::lock_guard<std::mutex> lock(_imp->shownMutex);
        if (finalSequence <= _imp->finalShown) {
            return;
        }
        _imp->finalShown = finalSequence;
    }
    _imp->shownChanged.notify_all();
}

bool
LivePaintFeed::awaitFinalShown(uint64_t finalSequence,
                               std::chrono::milliseconds limit,
                               const std::function<bool()>& stop) const
{
    const std::chrono::steady_clock::time_point until = std::chrono::steady_clock::now() + limit;
    std::unique_lock<std::mutex> lock(_imp->shownMutex);
    // Woken every few ms for stop, which nothing notifies.
    while (_imp->finalShown < finalSequence) {
        if ((stop && stop()) || (std::chrono::steady_clock::now() >= until)) {
            return false;
        }
        _imp->shownChanged.wait_until(lock, std::min(until, std::chrono::steady_clock::now() + std::chrono::milliseconds(5)));
    }

    return true;
}

bool
LivePaintFeed::owes(const Node* node) const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    for (const auto& subscriber : _imp->subscribers) {
        const std::map<const Node*, Channel>::const_iterator channel = subscriber.second.channels.find(node);
        if (channel == subscriber.second.channels.end() || channel->second.owed.empty()) {
            continue;
        }
#ifdef NATRON_HAVE_GPU
        if (channel->second.lagging) {
            continue;
        }
#endif

        return true;
    }

    return false;
}

void
LivePaintFeed::publishHost(const Node* node,
                           const std::vector<ComposedRect>& rects,
                           std::shared_ptr<const std::vector<float>> texels,
                           const Targets& targets,
                           bool unlessShown,
                           bool afterStroke)
{
    if (!texels || rects.empty()) {
        return;
    }
    std::vector<std::shared_ptr<Gate>> notify;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        const std::shared_ptr<NodeState> state = _imp->nodeState(node);
        for (const std::pair<int, Channel*>& entry : _imp->channelsFor(node, *state, targets)) {
            const Subscriber& subscriber = _imp->subscribers[entry.first];
            std::vector<ComposedRect> unshown;
#ifdef NATRON_HAVE_GPU
            if (unlessShown) {
                for (const ComposedRect& rect : rects) {
                    if (!settledFor(subscriber, *entry.second, rect, targets)) {
                        unshown.push_back(rect);
                    }
                }
                if (unshown.empty()) {
                    continue;
                }
            }
#else
            (void)unlessShown;
#endif
            Delivery delivery;
            delivery.node = node;
            delivery.host = texels;
            delivery.afterStroke = afterStroke;
            delivery.uploads = uploadsFor(subscriber, unshown.empty() ? rects : unshown, targets);
            if (delivery.uploads.empty()) {
                continue;
            }
            delivery.sequence = ++_imp->sequence;
            entry.second->onHost.push_back(std::move(delivery));
            ++_imp->hostQueued;
            if (subscriber.gate) {
                notify.push_back(subscriber.gate);
            }
        }
    }
    callGates(notify);
}

void
LivePaintFeed::endStroke(const Node* node)
{
    std::vector<std::shared_ptr<Gate>> notify;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        const std::map<const Node*, std::shared_ptr<NodeState>>::iterator state = _imp->nodes.find(node);
        if (state != _imp->nodes.end()) {
            state->second->stroke.clear();
            state->second->deferred = false;
        }
        _imp->drains.erase(node);
#ifdef NATRON_HAVE_GPU
        for (auto& subscriber : _imp->subscribers) {
            const std::map<const Node*, Channel>::iterator found = subscriber.second.channels.find(node);
            if (found == subscriber.second.channels.end()) {
                continue;
            }
            Channel& channel = found->second;
            // What it has yet to show of the stroke settles nothing, an earlier stroke's texels there
            // included.
            std::set<PageKey> unshown = channel.owed;
            if (channel.onDevice) {
                unshown.insert(channel.onDevice->pages.begin(), channel.onDevice->pages.end());
            }
            for (auto& pages : channel.shown) {
                channel.settled[pages.first].insert(pages.second.begin(), pages.second.end());
            }
            channel.shown.clear();
            for (auto& pages : channel.settled) {
                for (const PageKey& key : unshown) {
                    pages.second.erase(key);
                }
            }
            if (channel.onDevice && !channel.lagging) {
                channel.onDevice->lastOfStroke = true;
                channel.forgetAfter = true;
                channel.owed.clear();
                if (subscriber.second.gate) {
                    notify.push_back(subscriber.second.gate);
                }
            }
        }
#endif
        const std::vector<std::shared_ptr<Gate>> forgetting = _imp->askToForget(node, false);
        notify.insert(notify.end(), forgetting.begin(), forgetting.end());
    }
    // So that a viewport lets its imports go without waiting for its next frame.
    callGates(notify);
}

void
LivePaintFeed::dropNode(const Node* node)
{
    std::shared_ptr<NodeState> state;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        const std::map<const Node*, std::shared_ptr<NodeState>>::iterator found = _imp->nodes.find(node);
        if (found == _imp->nodes.end()) {
            return;
        }
        state = found->second;
    }
    std::vector<std::shared_ptr<Gate>> notify;
    {
        const std::unique_lock<std::shared_mutex> lease(state->lease);
        state->dropped = true;
        std::lock_guard<std::mutex> lock(_imp->mutex);
        notify = _imp->askToForget(node, true);
        _imp->drains.erase(node);
        const std::map<const Node*, std::shared_ptr<NodeState>>::iterator found = _imp->nodes.find(node);
        if ((found != _imp->nodes.end()) && (found->second == state)) {
            _imp->nodes.erase(found);
        }
    }
    callGates(notify);
}

LivePaintFeed::Stats
LivePaintFeed::getStats() const
{
    Stats stats;
    stats.wanted = _imp->wanted.load(std::memory_order_relaxed);
    stats.unwanted = _imp->unwanted.load(std::memory_order_relaxed);
    stats.hostQueued = _imp->hostQueued.load(std::memory_order_relaxed);

    return stats;
}

bool
LivePaintFeed::pending(int subscriber) const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    const std::map<int, Subscriber>::const_iterator found = _imp->subscribers.find(subscriber);

    if (found == _imp->subscribers.end()) {
        return false;
    }
    if (!found->second.forgets.empty()) {
        return true;
    }
    for (const auto& channel : found->second.channels) {
        if (channel.second.holdsDelivery()) {
            return true;
        }
    }

    return false;
}

void
LivePaintFeed::consume(int subscriber,
                       const std::function<Consumed(Delivery&)>& job,
                       const std::function<void(const Node*)>& forget)
{
    // Called last, once every lock below is let go.
    struct Drains {
        std::vector<std::function<void()>> calls;

        ~Drains()
        {
            for (const std::function<void()>& call : calls) {
                call();
            }
        }
    } drains;
    [[maybe_unused]] const auto drainOf = [this, &drains](const Node* node) {
        const std::map<const Node*, std::function<void()>>::const_iterator drain = _imp->drains.find(node);
        if (drain != _imp->drains.end()) {
            drains.calls.push_back(drain->second);
        }
    };
    std::vector<const Node*> nodes;
    std::set<const Node*> forgets;
    // The nodes whose ended stroke's last delivery the subscriber took, forgotten after it.
    std::vector<const Node*> forgetsAfter;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        const std::map<int, Subscriber>::iterator found = _imp->subscribers.find(subscriber);
        if (found == _imp->subscribers.end()) {
            return;
        }
        forgets.swap(found->second.forgets);
        for (auto& channel : found->second.channels) {
            if (channel.second.holdsDelivery()) {
                nodes.push_back(channel.first);
            }
#ifdef NATRON_HAVE_GPU
            // Back: the next publish composes what it is owed.
            if (channel.second.lagging) {
                channel.second.lagging = false;
                if (!channel.second.owed.empty()) {
                    drainOf(channel.first);
                }
            }
#endif
        }
    }
    // Before any delivery, which may then import a node's new buffer afresh.
    if (forget) {
        for (const Node* node : forgets) {
            forget(node);
        }
    }
    for (const Node* node : nodes) {
        // The node's state when its use is taken, as dropNode() and a later publish() may replace it.
        std::shared_ptr<NodeState> state;
        std::shared_lock<std::shared_mutex> use;
        for (;;) {
            {
                std::lock_guard<std::mutex> lock(_imp->mutex);
                const std::map<const Node*, std::shared_ptr<NodeState>>::iterator found = _imp->nodes.find(node);
                state = (found == _imp->nodes.end()) ? std::shared_ptr<NodeState>() : found->second;
            }
            if (!state) {
                break;
            }
            use = std::shared_lock<std::shared_mutex>(state->use);
            std::lock_guard<std::mutex> lock(_imp->mutex);
            const std::map<const Node*, std::shared_ptr<NodeState>>::iterator found = _imp->nodes.find(node);
            if ((found != _imp->nodes.end()) && (found->second == state)) {
                break;
            }
            use.unlock();
        }
        if (!state) {
            continue;
        }
        std::vector<Delivery> deliveries;
#ifdef NATRON_HAVE_GPU
        std::shared_ptr<Semaphores> semaphores;
#endif
        {
            std::lock_guard<std::mutex> lock(_imp->mutex);
            const std::map<int, Subscriber>::iterator found = _imp->subscribers.find(subscriber);
            if (found == _imp->subscribers.end()) {
                return;
            }
            const std::map<const Node*, Channel>::iterator channel = found->second.channels.find(node);
            if (channel == found->second.channels.end()) {
                continue;
            }
            deliveries.assign(std::make_move_iterator(channel->second.onHost.begin()), std::make_move_iterator(channel->second.onHost.end()));
            channel->second.onHost.clear();
#ifdef NATRON_HAVE_GPU
            if (channel->second.onDevice) {
                Delivery delivery = std::move(*channel->second.onDevice);
                channel->second.onDevice.reset();
                channel->second.waitingSince.reset();
                if (state->deferred) {
                    state->deferred = false;
                    drainOf(node);
                }
                if (delivery.path == gpu::GlHandoffPath::ZeroCopy) {
                    semaphores = channel->second.semaphores;
                    if (semaphores) {
                        delivery.ready = semaphores->ready;
                        delivery.done = semaphores->done;
                        delivery.semaphoreGeneration = semaphores->generation;
                        delivery.waitReady = channel->second.readyPending;
                    } else {
                        delivery.path = gpu::GlHandoffPath::ZeroCopyHostSync;
                    }
                }
                deliveries.push_back(std::move(delivery));
            }
#endif
        }
        std::stable_sort(deliveries.begin(), deliveries.end(), [](const Delivery& a, const Delivery& b) { return a.sequence < b.sequence; });
        for (Delivery& delivery : deliveries) {
#ifdef NATRON_HAVE_GPU
            if (delivery.path) {
                std::shared_ptr<Lease> lease = std::make_shared<Lease>();
                lease->lock = std::shared_lock<std::shared_mutex>(state->lease);
                if (state->dropped) {
                    continue;
                }
                lease->semaphores = semaphores;
                delivery.lease = std::move(lease);
            }
#endif
            const Consumed consumed = job(delivery);
#ifdef NATRON_HAVE_GPU
            delivery.lease.reset();
#endif
            std::lock_guard<std::mutex> lock(_imp->mutex);
            const std::map<int, Subscriber>::iterator found = _imp->subscribers.find(subscriber);
            if (found == _imp->subscribers.end()) {
                return;
            }
#ifdef NATRON_HAVE_GPU
            if (consumed.path) {
                found->second.path = consumed.path;
            }
#endif
            const std::map<const Node*, Channel>::iterator channel = found->second.channels.find(node);
            if (channel == found->second.channels.end()) {
                continue;
            }
            if (consumed.failed) {
                channel->second.owed.insert(delivery.pages.begin(), delivery.pages.end());
            }
#ifdef NATRON_HAVE_GPU
            if (delivery.path && !consumed.failed) {
                std::map<std::string, std::set<PageKey>>& into = delivery.lastOfStroke ? channel->second.settled : channel->second.shown;
                for (const Upload& upload : delivery.uploads) {
                    into[upload.uri].insert(delivery.pages.begin(), delivery.pages.end());
                }
            }
            const bool sameSemaphores = semaphores && (channel->second.semaphores == semaphores);
            if (consumed.failed) {
                if (sameSemaphores) {
                    channel->second.forgetSemaphores();
                }
            } else if (sameSemaphores && (delivery.path == gpu::GlHandoffPath::ZeroCopy)) {
                if (delivery.waitReady) {
                    channel->second.readyPending = false;
                }
                if (consumed.signalled) {
                    channel->second.donePending = true;
                }
            }
#endif
        }
#ifdef NATRON_HAVE_GPU
        std::lock_guard<std::mutex> lock(_imp->mutex);
        const std::map<int, Subscriber>::iterator found = _imp->subscribers.find(subscriber);
        if (found == _imp->subscribers.end()) {
            return;
        }
        const std::map<const Node*, Channel>::iterator channel = found->second.channels.find(node);
        if ((channel != found->second.channels.end()) && channel->second.forgetAfter && !channel->second.onDevice) {
            channel->second.forgetAfter = false;
            forgetsAfter.push_back(node);
        }
#endif
    }
    if (forget) {
        for (const Node* node : forgetsAfter) {
            forget(node);
        }
    }
} // LivePaintFeed::consume

NATRON_NAMESPACE_EXIT
