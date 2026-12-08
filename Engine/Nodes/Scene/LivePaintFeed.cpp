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
#include <deque>
#include <mutex>
#include <set>
#include <shared_mutex>

NATRON_NAMESPACE_ENTER

namespace {
using PageKey = LivePaintFeed::PageKey;

constexpr uint64_t kTexelBytes = 4 * sizeof(float);

#ifdef NATRON_HAVE_GPU
class Semaphores {
public:
    explicit Semaphores(gpu::GpuDevice& device)
        : device(&device)
    {
    }

    ~Semaphores()
    {
        for (VkSemaphore semaphore : { ready, done }) {
            if (semaphore != VK_NULL_HANDLE) {
                vkDestroySemaphore(device->device(), semaphore, nullptr);
            }
        }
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
    VkSemaphore ready = VK_NULL_HANDLE;
    VkSemaphore done = VK_NULL_HANDLE;
};
#endif // NATRON_HAVE_GPU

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

    void forgetSemaphores()
    {
        semaphores.reset();
        readyPending = false;
        donePending = false;
    }
#endif

    bool holdsDelivery() const
    {
#ifdef NATRON_HAVE_GPU
        if (onDevice) {
            return true;
        }
#endif

        return !onHost.empty();
    }
};

struct Subscriber {
    LivePaintFeed::Wants wants;
    std::function<void()> notify;
#ifdef NATRON_HAVE_GPU
    std::optional<gpu::GlHandoffPath> path;
#endif
    std::map<const Node*, Channel> channels;
};

struct NodeState {
    // Held exclusively while a compose writes the node's buffer, shared while a GL side reads it.
    std::shared_mutex use;
    std::set<PageKey> stroke;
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
#endif
} // anonymous namespace

struct LivePaintFeed::Implementation {
    mutable std::mutex mutex;
    int next = 1;
    std::map<int, Subscriber> subscribers;
    std::map<const Node*, std::shared_ptr<NodeState>> nodes;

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

        return out;
    }

    std::vector<std::function<void()>> notifiers(const std::vector<std::pair<int, Channel*>>& channels) const
    {
        std::vector<std::function<void()>> out;
        for (const std::pair<int, Channel*>& channel : channels) {
            const std::map<int, Subscriber>::const_iterator subscriber = subscribers.find(channel.first);
            if ((subscriber != subscribers.end()) && subscriber->second.notify) {
                out.push_back(subscriber->second.notify);
            }
        }

        return out;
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
    subscriber.notify = std::move(notify);

    return id;
}

void
LivePaintFeed::unsubscribe(int subscriber)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);

    _imp->subscribers.erase(subscriber);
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
                       std::vector<ComposedRect>* rects)
{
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
    std::set<PageKey> extra;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        for (const std::pair<int, Channel*>& entry : _imp->channelsFor(node, *state, targets)) {
            Channel& channel = *entry.second;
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
    std::vector<ComposedRect> local;
    std::vector<ComposedRect>& composed = rects ? *rects : local;
    const gpu::GpuStatus s = paint.compose(compose, composed);
    std::shared_ptr<std::vector<float>> texels;
    if (s && host && !composed.empty()) {
        texels = std::make_shared<std::vector<float>>();
        if (!paint.readComposed(*texels)) {
            texels.reset();
        }
    }

    std::vector<std::function<void()>> notify;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        if (!s) {
            // The buffer may be gone and the semaphores' states are unknown.
            for (const Plan& plan : plans) {
                const std::map<int, Subscriber>::iterator subscriber = _imp->subscribers.find(plan.subscriber);
                if (subscriber == _imp->subscribers.end()) {
                    continue;
                }
                const std::map<const Node*, Channel>::iterator channel = subscriber->second.channels.find(node);
                if (channel == subscriber->second.channels.end()) {
                    continue;
                }
                if (channel->second.onDevice) {
                    channel->second.owed.insert(channel->second.onDevice->pages.begin(), channel->second.onDevice->pages.end());
                    channel->second.onDevice.reset();
                }
                if (plan.semaphores && (channel->second.semaphores == plan.semaphores)) {
                    channel->second.forgetSemaphores();
                }
            }

            return s;
        }
        state->stroke.insert(pages.begin(), pages.end());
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
            channel.onDevice.reset();
            Delivery delivery;
            delivery.node = node;
            delivery.device = &device;
            delivery.path = plan.path;
            delivery.uploads = uploadsFor(subscriber->second, composed, targets);
            delivery.pages = pages;
            if (delivery.uploads.empty()) {
                continue;
            }
            if (plan.path) {
                delivery.buffer = &paint.composed();
                delivery.generation = paint.composedGeneration();
                channel.onDevice = std::move(delivery);
            } else {
                delivery.host = texels;
                channel.onHost.push_back(std::move(delivery));
            }
            if (subscriber->second.notify) {
                notify.push_back(subscriber->second.notify);
            }
        }
    }
    for (const std::function<void()>& call : notify) {
        call();
    }

    return s;
} // LivePaintFeed::publish
#endif // NATRON_HAVE_GPU

void
LivePaintFeed::publishHost(const Node* node,
                           const std::vector<ComposedRect>& rects,
                           std::shared_ptr<const std::vector<float>> texels,
                           const Targets& targets)
{
    if (!texels || rects.empty()) {
        return;
    }
    std::vector<std::function<void()>> notify;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        const std::shared_ptr<NodeState> state = _imp->nodeState(node);
        for (const std::pair<int, Channel*>& entry : _imp->channelsFor(node, *state, targets)) {
            const Subscriber& subscriber = _imp->subscribers[entry.first];
            Delivery delivery;
            delivery.node = node;
            delivery.host = texels;
            delivery.uploads = uploadsFor(subscriber, rects, targets);
            if (delivery.uploads.empty()) {
                continue;
            }
            entry.second->onHost.push_back(std::move(delivery));
            if (subscriber.notify) {
                notify.push_back(subscriber.notify);
            }
        }
    }
    for (const std::function<void()>& call : notify) {
        call();
    }
}

void
LivePaintFeed::endStroke(const Node* node)
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    const std::map<const Node*, std::shared_ptr<NodeState>>::iterator state = _imp->nodes.find(node);

    if (state != _imp->nodes.end()) {
        state->second->stroke.clear();
    }
    for (auto& subscriber : _imp->subscribers) {
        const std::map<const Node*, Channel>::iterator channel = subscriber.second.channels.find(node);
        if (channel != subscriber.second.channels.end()) {
            channel->second.owed.clear();
        }
    }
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
    const std::unique_lock<std::shared_mutex> use(state->use);
    std::lock_guard<std::mutex> lock(_imp->mutex);

    for (auto& subscriber : _imp->subscribers) {
        subscriber.second.channels.erase(node);
    }
    _imp->nodes.erase(node);
}

bool
LivePaintFeed::pending(int subscriber) const
{
    std::lock_guard<std::mutex> lock(_imp->mutex);
    const std::map<int, Subscriber>::const_iterator found = _imp->subscribers.find(subscriber);

    if (found == _imp->subscribers.end()) {
        return false;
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
                       const std::function<Consumed(const Delivery&)>& job)
{
    std::vector<std::pair<const Node*, std::shared_ptr<NodeState>>> nodes;
    {
        std::lock_guard<std::mutex> lock(_imp->mutex);
        const std::map<int, Subscriber>::iterator found = _imp->subscribers.find(subscriber);
        if (found == _imp->subscribers.end()) {
            return;
        }
        for (const auto& channel : found->second.channels) {
            if (channel.second.holdsDelivery()) {
                nodes.emplace_back(channel.first, _imp->nodeState(channel.first));
            }
        }
    }
    for (const std::pair<const Node*, std::shared_ptr<NodeState>>& node : nodes) {
        const std::shared_lock<std::shared_mutex> use(node.second->use);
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
            const std::map<const Node*, Channel>::iterator channel = found->second.channels.find(node.first);
            if (channel == found->second.channels.end()) {
                continue;
            }
            deliveries.assign(std::make_move_iterator(channel->second.onHost.begin()), std::make_move_iterator(channel->second.onHost.end()));
            channel->second.onHost.clear();
#ifdef NATRON_HAVE_GPU
            if (channel->second.onDevice) {
                Delivery delivery = std::move(*channel->second.onDevice);
                channel->second.onDevice.reset();
                if (delivery.path == gpu::GlHandoffPath::ZeroCopy) {
                    semaphores = channel->second.semaphores;
                    if (semaphores) {
                        delivery.ready = semaphores->ready;
                        delivery.done = semaphores->done;
                        delivery.waitReady = channel->second.readyPending;
                    } else {
                        delivery.path = gpu::GlHandoffPath::ZeroCopyHostSync;
                    }
                }
                deliveries.push_back(std::move(delivery));
            }
#endif
        }
        for (const Delivery& delivery : deliveries) {
            const Consumed consumed = job(delivery);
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
            const std::map<const Node*, Channel>::iterator channel = found->second.channels.find(node.first);
            if (channel == found->second.channels.end()) {
                continue;
            }
            if (consumed.failed) {
                channel->second.owed.insert(delivery.pages.begin(), delivery.pages.end());
            }
#ifdef NATRON_HAVE_GPU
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
    }
} // LivePaintFeed::consume

NATRON_NAMESPACE_EXIT
