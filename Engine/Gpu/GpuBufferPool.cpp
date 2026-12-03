#include "GpuBufferPool.h"

#include "GpuSizeClass.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <limits>

namespace gpu {

namespace {

    GpuStatus
    outOfMemory(VkDeviceSize size, uint64_t budget)
    {
        return { VK_ERROR_OUT_OF_DEVICE_MEMORY,
                 "GPU buffer pool cannot provide " + std::to_string(size) + " bytes within a budget of "
                     + std::to_string(budget) + " bytes" };
    }

    // The cached map orders leases by score, which a NaN would break; one goes first, as the least worth keeping.
    double
    sanitizedScore(double score)
    {
        if (std::isnan(score)) {
            return 0.0;
        }

        return std::clamp(score, std::numeric_limits<double>::lowest(), std::numeric_limits<double>::max());
    }

    constexpr uint64_t kPoisonTimeoutNs = 30'000'000'000ull;

    std::atomic<uint64_t> gQuarantinedInProcess { 0 };

} // namespace

uint64_t
GpuBufferPool::quarantinedBuffersInProcess()
{
    return gQuarantinedInProcess.load(std::memory_order_relaxed);
}

void
GpuBufferHandle::touch() const
{
    lease_->pool->touch(lease_.get());
}

void
GpuBufferHandle::markEvictable(std::function<void()> onEvict) const
{
    lease_->pool->setEvictable(lease_.get(), std::move(onEvict));
}

void
GpuBufferHandle::markCached(std::function<void()> onEvict, double score) const
{
    lease_->pool->setCached(lease_.get(), std::move(onEvict), score);
}

void
GpuBufferHandle::setCachedScore(double score) const
{
    lease_->pool->setScore(lease_.get(), score);
}

void
GpuBufferHandle::clearEvictable() const
{
    lease_->pool->clearEvictable(lease_.get());
}

GpuBufferPool::GpuBufferPool(GpuDevice& dev, const GpuBufferPoolOptions& options)
    : dev_(dev)
    , options_(options)
    , poison_(options.poisonOnAcquire)
{
}

GpuBufferPool::~GpuBufferPool()
{
    // Retiring work holds handles whose release comes back here.
    dev_.finishRetiring();
    returnQuarantined();
    trim();
    std::lock_guard<std::mutex> lock(mutex_);
    gQuarantinedInProcess.fetch_sub(quarantine_.size(), std::memory_order_relaxed);
}

VkDeviceSize
GpuBufferPool::sizeClass(VkDeviceSize size)
{
    return sizeClassOf(size);
}

void
GpuBufferPool::setUserBudget(uint64_t bytes)
{
    std::lock_guard<std::mutex> lock(mutex_);
    options_.userBudgetBytes = bytes;
}

uint64_t
GpuBufferPool::computeBudget()
{
    uint64_t userCap, override_;
    double fraction;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        userCap = options_.userBudgetBytes;
        override_ = options_.overrideBudgetBytes;
        fraction = options_.heapBudgetFraction;
    }

    uint64_t heap = 0;
    std::vector<VmaBudget> budgets;
    if (dev_.queryBudget(budgets)) {
        const VkPhysicalDeviceMemoryProperties* props = nullptr;
        vmaGetMemoryProperties(dev_.allocator(), &props);
        for (uint32_t i = 0; props && i < props->memoryHeapCount && i < budgets.size(); ++i) {
            if (props->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
                heap = std::max<uint64_t>(heap, budgets[i].budget);
            }
        }
    }
    if (heap == 0) {
        heap = dev_.info().deviceLocalHeapSize;
    }

    uint64_t result = static_cast<uint64_t>(static_cast<double>(heap) * fraction);
    if (userCap) {
        result = std::min(result, userCap);
    }
    if (override_) {
        result = std::min(result, override_);
    }

    std::lock_guard<std::mutex> lock(mutex_);
    stats_.budgetBytes = result;
    return result;
}

uint64_t
GpuBufferPool::budget()
{
    return computeBudget();
}

GpuBufferPoolStats
GpuBufferPool::stats() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return stats_;
}

void
GpuBufferPool::reserveLocked(uint64_t bytes)
{
    stats_.liveBytes += bytes;
    stats_.peakBytes = std::max(stats_.peakBytes, usageLocked());
}

void
GpuBufferPool::returnQuarantined()
{
    dev_.reapRetired();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (quarantine_.empty()) {
            return;
        }
    }
    const uint64_t limit = computeBudget();
    std::vector<GpuBuffer> doomed;
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = quarantine_.begin(); it != quarantine_.end();) {
        if (!dev_.retiredThrough(it->mark)) {
            ++it;
            continue;
        }
        const VkDeviceSize size = it->buffer.size();
        stats_.quarantinedBytes -= size;
        if (usageLocked() + size <= limit) {
            free_[size].push_back(std::move(it->buffer));
            stats_.pooledBytes += size;
        } else {
            doomed.push_back(std::move(it->buffer));
        }
        it = quarantine_.erase(it);
        gQuarantinedInProcess.fetch_sub(1, std::memory_order_relaxed);
    }
}

void
GpuBufferPool::trim()
{
    std::map<VkDeviceSize, std::vector<GpuBuffer>> doomed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        doomed.swap(free_);
        stats_.pooledBytes = 0;
    }
}

uint64_t
GpuBufferPool::evict(uint64_t bytes)
{
    uint64_t freed = 0;
    {
        std::map<VkDeviceSize, std::vector<GpuBuffer>> doomed;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            doomed.swap(free_);
            freed = stats_.pooledBytes;
            stats_.pooledBytes = 0;
        }
    }
    while (freed < bytes) {
        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            // As in acquire(): removed before the unlocked call so that the callback runs exactly once.
            detail::BufferLease* victim = takeVictimLocked(cb);
            if (!victim) {
                break;
            }
            freed += victim->buffer.size();
        }
        if (cb) {
            cb();
        }
    }
    // An evicted buffer comes back to the free lists when its owner lets it go.
    trim();
    return freed;
}

GpuStatus
GpuBufferPool::acquire(VkDeviceSize size, GpuBufferHandle& out)
{
    out = GpuBufferHandle();
    returnQuarantined();
    const uint64_t limit = computeBudget();
    if (size > limit) {
        return outOfMemory(size, limit);
    }
    // A class rounded past the budget is clamped so a request that fits is never refused over rounding.
    const VkDeviceSize cls = std::min<VkDeviceSize>(sizeClass(size), limit);

    auto wrap = [&](GpuBuffer&& buf) {
        auto* lease = new detail::BufferLease;
        lease->buffer = std::move(buf);
        lease->pool = this;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            lease->stamp = ++clock_;
        }
        out = GpuBufferHandle(std::shared_ptr<detail::BufferLease>(lease, [this](detail::BufferLease* l) { release(l); }));
    };

    auto handOut = [&](GpuBuffer&& buf) -> GpuStatus {
        wrap(std::move(buf));
        if (!poison_.load(std::memory_order_relaxed)) {
            return {};
        }
        GpuStatus s = fillWithPoison(out.buffer());
        if (!s) {
            out = GpuBufferHandle();
        }
        return s;
    };

    bool vmaRefused = false;
    for (;;) {
        std::unique_lock<std::mutex> lock(mutex_);

        auto it = free_.lower_bound(cls);
        while (it != free_.end() && it->second.empty()) {
            ++it;
        }
        if (it != free_.end() && it->first <= nextSizeClassOf(cls)) {
            const VkDeviceSize pooled = it->first;
            GpuBuffer buf = std::move(it->second.back());
            it->second.pop_back();
            stats_.pooledBytes -= pooled;
            reserveLocked(pooled);
            lock.unlock();
            return handOut(std::move(buf));
        }

        if (!vmaRefused && usageLocked() + cls <= limit) {
            reserveLocked(cls);
            lock.unlock();
            GpuBuffer buf;
            allocations_.fetch_add(1, std::memory_order_relaxed);
            const VkBufferUsageFlags usage
                = kGpuBufferDefaultUsage | (dev_.supportsRayQuery() ? kGpuBufferRayQueryUsage : 0)
                | (dev_.supportsConditionalRendering() ? VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT : 0);
            GpuStatus s = GpuBuffer::createDeviceLocal(dev_, cls, usage, buf);
            if (s.ok()) {
                return handOut(std::move(buf));
            }
            lock.lock();
            stats_.liveBytes -= cls;
            if (s.result != VK_ERROR_OUT_OF_DEVICE_MEMORY && s.result != VK_ERROR_OUT_OF_HOST_MEMORY) {
                return s;
            }
            vmaRefused = true;
            continue;
        }

        // Over budget, or the driver refused despite headroom: free pooled bytes first.
        if (stats_.pooledBytes > 0) {
            const uint64_t overshoot = usageLocked() + cls > limit ? usageLocked() + cls - limit : 0;
            const uint64_t need = vmaRefused ? stats_.pooledBytes : overshoot;
            std::vector<GpuBuffer> doomed;
            uint64_t freed = 0;
            for (auto lit = free_.begin(); lit != free_.end() && freed < need;) {
                while (!lit->second.empty() && freed < need) {
                    doomed.push_back(std::move(lit->second.back()));
                    lit->second.pop_back();
                    freed += lit->first;
                }
                lit = lit->second.empty() ? free_.erase(lit) : std::next(lit);
            }
            stats_.pooledBytes -= freed;
            vmaRefused = false;
            lock.unlock();
            doomed.clear();
            continue;
        }

        // Removing the entry before the call is what makes each callback run exactly once, and running
        // it unlocked lets it release handles, which re-enter release() and take the lock.
        std::function<void()> cb;
        if (!takeVictimLocked(cb)) {
            GpuStatus s = outOfMemory(size, limit);
            // Quarantined buffers come back once the retiring work that uses them is reaped.
            s.budgetContention = !vmaRefused || (stats_.quarantinedBytes > 0);
            return s;
        }
        vmaRefused = false;
        lock.unlock();
        if (cb) {
            cb();
        }
    }
}

// Waits for the fill, so that the poison is in place before the caller records anything on the buffer, and fences
// it on both sides with full barriers, so that it neither overlaps the work queued before it nor is overlapped by
// the work queued after it on the compute queue.
GpuStatus
GpuBufferPool::fillWithPoison(const GpuBuffer& buffer)
{
    const VkDevice dev = dev_.device();
    VkCommandPoolCreateInfo pci { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pci.queueFamilyIndex = dev_.queueFamily(QueueKind::Compute);
    VkCommandPool pool = VK_NULL_HANDLE;
    if (GpuStatus s = dev_.check(vkCreateCommandPool(dev, &pci, nullptr, &pool), "vkCreateCommandPool"); !s) {
        return s;
    }
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo cai { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBufferBeginInfo cbi { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    GpuStatus s = dev_.check(vkAllocateCommandBuffers(dev, &cai, &cmd), "vkAllocateCommandBuffers");
    if (s) {
        s = dev_.check(vkBeginCommandBuffer(cmd, &cbi), "vkBeginCommandBuffer");
    }
    if (!s) {
        vkDestroyCommandPool(dev, pool, nullptr);
        return s;
    }

    VkMemoryBarrier2 before { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    before.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    before.srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    before.dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    before.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    VkDependencyInfo dep { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &before;
    vkCmdPipelineBarrier2(cmd, &dep);

    vkCmdFillBuffer(cmd, buffer.buffer(), 0, VK_WHOLE_SIZE, kGpuPoolPoisonBits);

    VkMemoryBarrier2 after { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2 };
    after.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
    after.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    after.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    after.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    dep.pMemoryBarriers = &after;
    vkCmdPipelineBarrier2(cmd, &dep);

    if (s = dev_.check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer"); !s) {
        vkDestroyCommandPool(dev, pool, nullptr);
        return s;
    }

    VkFence fence = VK_NULL_HANDLE;
    VkFenceCreateInfo fi { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    if (s = dev_.check(vkCreateFence(dev, &fi, nullptr, &fence), "vkCreateFence"); !s) {
        vkDestroyCommandPool(dev, pool, nullptr);
        return s;
    }
    VkCommandBufferSubmitInfo csi { VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO };
    csi.commandBuffer = cmd;
    VkSubmitInfo2 submit { VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &csi;
    // Uncounted, so that poisoning does not move the operation a fault plan fires on.
    s = dev_.submitUncounted(QueueKind::Compute, std::span<const VkSubmitInfo2>(&submit, 1), fence);
    bool mayBePending = (s.result == VK_ERROR_DEVICE_LOST);
    if (s) {
        VkResult waited = vkWaitForFences(dev, 1, &fence, VK_TRUE, kPoisonTimeoutNs);
        if (waited == VK_TIMEOUT) {
            std::fprintf(stderr, "GpuBufferPool::acquire: the poison fill did not finish within %llu ms; the GPU device is treated as lost\n",
                         static_cast<unsigned long long>(kPoisonTimeoutNs / 1000000));
            dev_.abandonInFlightWork("vkWaitForFences");
            return { VK_ERROR_DEVICE_LOST, "GpuBufferPool::acquire: the poison fill timed out" };
        }
        if (waited != VK_SUCCESS) {
            s = dev_.check(waited, "vkWaitForFences");
            mayBePending = true;
        }
    }
    vkDestroyFence(dev, fence, nullptr);
    if (!mayBePending) {
        vkDestroyCommandPool(dev, pool, nullptr);
    }
    return s;
}

detail::BufferLease*
GpuBufferPool::takeVictimLocked(std::function<void()>& cb)
{
    detail::BufferLease* victim = nullptr;
    if (!cached_.empty()) {
        victim = cached_.begin()->second;
    } else if (!lru_.empty()) {
        victim = lru_.begin()->second;
    } else {
        return nullptr;
    }
    unlinkLocked(victim);
    cb = std::move(victim->onEvict);
    victim->onEvict = nullptr;
    victim->evictable = false;
    ++stats_.evictions;
    return victim;
}

void
GpuBufferPool::unlinkLocked(detail::BufferLease* lease)
{
    if (lease->cached) {
        cached_.erase({ lease->score, lease->stamp });
    } else {
        lru_.erase(lease->stamp);
    }
}

void
GpuBufferPool::linkLocked(detail::BufferLease* lease)
{
    if (lease->cached) {
        cached_[{ lease->score, lease->stamp }] = lease;
    } else {
        lru_[lease->stamp] = lease;
    }
}

void
GpuBufferPool::release(detail::BufferLease* lease)
{
    GpuBuffer buf = std::move(lease->buffer);
    const VkDeviceSize size = buf.size();
    const uint64_t limit = computeBudget();
    const uint64_t mark = dev_.retiringMark(buf.buffer());
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (lease->evictable) {
            unlinkLocked(lease);
        }
        stats_.liveBytes -= size;
        if (mark != 0) {
            quarantine_.push_back({ std::move(buf), mark });
            stats_.quarantinedBytes += size;
            gQuarantinedInProcess.fetch_add(1, std::memory_order_relaxed);
        } else if (usageLocked() + size <= limit) {
            free_[size].push_back(std::move(buf));
            stats_.pooledBytes += size;
        }
    }
    delete lease;
}

void
GpuBufferPool::touch(detail::BufferLease* lease)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (lease->evictable) {
        unlinkLocked(lease);
        lease->stamp = ++clock_;
        linkLocked(lease);
    } else {
        lease->stamp = ++clock_;
    }
}

void
GpuBufferPool::setEvictable(detail::BufferLease* lease, std::function<void()> cb)
{
    setClassified(lease, std::move(cb), false, 0.0);
}

void
GpuBufferPool::setCached(detail::BufferLease* lease, std::function<void()> cb, double score)
{
    setClassified(lease, std::move(cb), true, score);
}

void
GpuBufferPool::setClassified(detail::BufferLease* lease, std::function<void()> cb, bool cached, double score)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (lease->evictable) {
        unlinkLocked(lease);
    }
    lease->onEvict = std::move(cb);
    lease->evictable = true;
    lease->cached = cached;
    lease->score = sanitizedScore(score);
    lease->stamp = ++clock_;
    linkLocked(lease);
}

void
GpuBufferPool::setScore(detail::BufferLease* lease, double score)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (lease->evictable && lease->cached) {
        unlinkLocked(lease);
        lease->score = sanitizedScore(score);
        linkLocked(lease);
    }
}

void
GpuBufferPool::clearEvictable(detail::BufferLease* lease)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (lease->evictable) {
        unlinkLocked(lease);
        lease->evictable = false;
        lease->onEvict = nullptr;
    }
}

} // namespace gpu
