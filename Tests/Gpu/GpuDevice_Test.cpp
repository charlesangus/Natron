#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "GpuBuffer.h"
#include "GpuDevice.h"
#include "GpuHarness.h"
#include "GpuTestDevice.h"
#include "int64_probe_spirv.h"

using namespace gpu;

namespace {

class GpuDeviceTest : public gputest::SkippableTest {
protected:
    void SetUp() override
    {
        GpuStatus s = gputest::createDevice(dev);
        GPUTEST_DEVICE_OR_SKIP_TEST(s.ok(), s.message);
        std::cout << "device: " << dev->info().name
                  << " transferSharesCompute=" << dev->info().transferSharesComputeQueue
                  << " validation=" << dev->info().validationEnabled
                  << " fp16=" << dev->info().shaderFloat16
                  << " memBudgetExt=" << dev->info().memoryBudget
                  << " extMemFd=" << dev->info().externalMemoryFd
                  << " extSemFd=" << dev->info().externalSemaphoreFd
                  << " extMemHost=" << dev->info().externalMemoryHost
                  << " pushDesc=" << dev->info().pushDescriptor << "\n";
    }

    void TearDown() override
    {
        dev.reset();
        check.expectClean("the test");
    }

    gputest::ValidationCheck check;
    std::unique_ptr<GpuDevice> dev;
};

} // namespace

GPU_TEST_F(GpuDeviceTest, QueueLayoutIsConsistent)
{
    const GpuDeviceInfo& i = dev->info();
    std::printf("queues: compute %u/%u upload %u/%u download %u/%u\n", i.computeFamily, i.computeQueueIndex,
                i.transferFamily, i.uploadQueueIndex, i.transferFamily, i.downloadQueueIndex);
    EXPECT_EQ(i.computeQueueIndex, 0u);
    EXPECT_LE(i.uploadQueueIndex, i.downloadQueueIndex);
    if (i.transferSharesComputeQueue) {
        EXPECT_EQ(i.transferFamily, i.computeFamily);
        EXPECT_EQ(i.uploadQueueIndex, 0u);
        EXPECT_EQ(i.downloadQueueIndex, 0u);
    } else if (i.transferFamily == i.computeFamily) {
        EXPECT_EQ(i.uploadQueueIndex, 1u);
    }
}

GPU_TEST_F(GpuDeviceTest, BudgetIsNonZero)
{
    std::vector<VmaBudget> budgets;
    ASSERT_TRUE(dev->queryBudget(budgets).ok());
    ASSERT_FALSE(budgets.empty());
    VkDeviceSize total = 0;
    for (const VmaBudget& b : budgets) {
        total += b.budget;
    }
    EXPECT_GT(total, 0u);
}

namespace {

VkFence
createFence(GpuDevice& dev, VkFenceCreateFlags flags)
{
    VkFenceCreateInfo fi { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    fi.flags = flags;
    VkFence fence = VK_NULL_HANDLE;
    EXPECT_EQ(vkCreateFence(dev.device(), &fi, nullptr, &fence), VK_SUCCESS);
    return fence;
}

} // namespace

GPU_TEST_F(GpuDeviceTest, RetiringWorkKeepsItsHoldingsUntilTheFenceSignals)
{
    const VkFence fence = createFence(*dev, 0);
    ASSERT_NE(fence, VK_NULL_HANDLE);
    auto holding = std::make_shared<int>(7);
    const std::weak_ptr<int> watch = holding;
    dev->retireWhenSignalled(fence, std::move(holding));
    EXPECT_TRUE(dev->hasRetiringWork());

    dev->reapRetired();
    EXPECT_FALSE(watch.expired());
    EXPECT_TRUE(dev->hasRetiringWork());

    ASSERT_TRUE(dev->submit(QueueKind::Compute, {}, fence).ok());
    dev->finishRetiring();
    EXPECT_TRUE(watch.expired());
    EXPECT_FALSE(dev->hasRetiringWork());
    EXPECT_FALSE(dev->hasAbandonedWork());
}

GPU_TEST_F(GpuDeviceTest, RetiringSignalledFenceReleasesAtNextReap)
{
    const VkFence fence = createFence(*dev, VK_FENCE_CREATE_SIGNALED_BIT);
    ASSERT_NE(fence, VK_NULL_HANDLE);
    auto holding = std::make_shared<int>(7);
    const std::weak_ptr<int> watch = holding;
    dev->retireWhenSignalled(fence, std::move(holding));

    dev->reapRetired();
    EXPECT_TRUE(watch.expired());
    EXPECT_FALSE(dev->hasRetiringWork());
}

GPU_TEST_F(GpuDeviceTest, DestroyWhenRetiredWaitsForEveryPendingFence)
{
    const VkFence first = createFence(*dev, 0);
    const VkFence second = createFence(*dev, 0);
    ASSERT_NE(first, VK_NULL_HANDLE);
    ASSERT_NE(second, VK_NULL_HANDLE);
    GpuBuffer used;
    GpuBuffer unused;
    ASSERT_TRUE(GpuBuffer::createDeviceLocal(*dev, 4096, kGpuBufferDefaultUsage, used).ok());
    ASSERT_TRUE(GpuBuffer::createDeviceLocal(*dev, 4096, kGpuBufferDefaultUsage, unused).ok());
    dev->retireWhenSignalled(first, nullptr, { used.buffer() });
    dev->retireWhenSignalled(second, nullptr, { used.buffer() });
    const uint64_t mark = dev->retiringMark(used.buffer());
    EXPECT_NE(mark, 0u);
    EXPECT_EQ(dev->retiringMark(unused.buffer()), 0u);

    bool destroyed = false;
    dev->destroyWhenRetired([&destroyed]() { destroyed = true; });
    EXPECT_FALSE(destroyed);

    ASSERT_TRUE(dev->submit(QueueKind::Compute, {}, first).ok());
    ASSERT_TRUE(dev->waitIdle().ok());
    dev->reapRetired();
    EXPECT_FALSE(destroyed);
    EXPECT_FALSE(dev->retiredThrough(mark));

    ASSERT_TRUE(dev->submit(QueueKind::Compute, {}, second).ok());
    dev->finishRetiring();
    EXPECT_TRUE(destroyed);
    EXPECT_TRUE(dev->retiredThrough(mark));
    EXPECT_EQ(dev->retiringMark(used.buffer()), 0u);

    bool immediate = false;
    dev->destroyWhenRetired([&immediate]() { immediate = true; });
    EXPECT_TRUE(immediate);
}

namespace {

GpuDeviceCandidate
candidate(uint32_t index, VkPhysicalDeviceType type, uint64_t gib, const char* name, bool ok = true)
{
    GpuDeviceCandidate c;
    c.index = index;
    c.type = type;
    c.deviceLocalHeapSize = gib << 30;
    c.name = name;
    c.meetsRequirements = ok;
    return c;
}

class ScopedGpuDeviceEnv {
public:
    explicit ScopedGpuDeviceEnv(const char* value)
    {
        if (const char* old = std::getenv("NATRON_GPU_DEVICE")) {
            had_ = true;
            old_ = old;
        }
        if (value) {
            setenv("NATRON_GPU_DEVICE", value, 1);
        } else {
            unsetenv("NATRON_GPU_DEVICE");
        }
    }

    ~ScopedGpuDeviceEnv()
    {
        if (had_) {
            setenv("NATRON_GPU_DEVICE", old_.c_str(), 1);
        } else {
            unsetenv("NATRON_GPU_DEVICE");
        }
    }

private:
    bool had_ = false;
    std::string old_;
};

} // namespace

TEST(GpuDeviceAutoPick, EnumerationOrderDoesNotMatter)
{
    std::vector<GpuDeviceCandidate> list = {
        candidate(0, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 8, "RTX 3070 Ti"),
        candidate(1, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 2, "Quadro P400"),
        candidate(2, VK_PHYSICAL_DEVICE_TYPE_CPU, 0, "llvmpipe"),
    };
    std::sort(list.begin(), list.end(),
              [](const GpuDeviceCandidate& a, const GpuDeviceCandidate& b) { return a.index < b.index; });
    do {
        const std::optional<GpuAutoPick> pick = pickAutoDevice(list);
        ASSERT_TRUE(pick.has_value());
        EXPECT_EQ(list[pick->candidate].name, "RTX 3070 Ti");
        EXPECT_EQ(pick->reason.rfind("auto: discrete, 8 GiB, over ", 0), 0u);
        EXPECT_NE(pick->reason.find("Quadro P400 (2 GiB)"), std::string::npos);
        EXPECT_NE(pick->reason.find("llvmpipe (cpu)"), std::string::npos);
    } while (std::next_permutation(list.begin(), list.end(),
                                   [](const GpuDeviceCandidate& a, const GpuDeviceCandidate& b) {
                                       return a.index < b.index;
                                   }));
}

TEST(GpuDeviceAutoPick, OnlyCpuDeviceIsStillPicked)
{
    const std::vector<GpuDeviceCandidate> list = { candidate(0, VK_PHYSICAL_DEVICE_TYPE_CPU, 0, "llvmpipe") };
    const std::optional<GpuAutoPick> pick = pickAutoDevice(list);
    ASSERT_TRUE(pick.has_value());
    EXPECT_EQ(pick->candidate, 0u);
}

TEST(GpuDeviceAutoPick, NoCandidatesPicksNothing)
{
    EXPECT_FALSE(pickAutoDevice({}).has_value());
    EXPECT_FALSE(
        pickAutoDevice({ candidate(0, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 8, "RTX 3070 Ti", false) }).has_value());
}

TEST(GpuDeviceAutoPick, LargerDeviceFailingRequirementsIsSkipped)
{
    const std::vector<GpuDeviceCandidate> list = {
        candidate(0, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 8, "RTX 3070 Ti", false),
        candidate(1, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 2, "Quadro P400"),
    };
    const std::optional<GpuAutoPick> pick = pickAutoDevice(list);
    ASSERT_TRUE(pick.has_value());
    EXPECT_EQ(list[pick->candidate].name, "Quadro P400");
    EXPECT_EQ(pick->reason.find("RTX 3070 Ti"), std::string::npos);
}

TEST(GpuDeviceAutoPick, IdenticalDevicesPreferLowerIndex)
{
    std::vector<GpuDeviceCandidate> list = {
        candidate(1, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 8, "RTX A"),
        candidate(0, VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU, 8, "RTX A"),
    };
    const std::optional<GpuAutoPick> pick = pickAutoDevice(list);
    ASSERT_TRUE(pick.has_value());
    EXPECT_EQ(list[pick->candidate].index, 0u);
}

TEST(GpuDeviceOptions, ValidationIsOffByDefault)
{
    EXPECT_FALSE(GpuDeviceOptions {}.enableValidation);
}

GPU_TEST_F(GpuDeviceTest, PushDescriptorCanBeDisabled)
{
    gpu::GpuDeviceOptions o = gputest::deviceOptions();
    o.disablePushDescriptor = true;
    std::unique_ptr<GpuDevice> other;
    GpuStatus s = gputest::createDevice(other, o);
    ASSERT_TRUE(s.ok()) << s.message;
    EXPECT_FALSE(other->info().pushDescriptor);
}

GPU_TEST_F(GpuDeviceTest, DebugMessengerReachesCallback)
{
    if (!dev->info().debugMessenger) {
        GPUTEST_SKIP() << "VK_EXT_debug_utils unavailable";
    }
    auto submit = reinterpret_cast<PFN_vkSubmitDebugUtilsMessageEXT>(
        vkGetInstanceProcAddr(dev->instance(), "vkSubmitDebugUtilsMessageEXT"));
    ASSERT_NE(submit, nullptr);
    VkDebugUtilsMessengerCallbackDataEXT data { VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT };
    data.pMessage = "synthetic error from DebugMessengerReachesCallback";
    const uint64_t before = gputest::validationErrors().load();
    submit(dev->instance(), VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
           VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, &data);
    EXPECT_EQ(gputest::validationErrors().load(), before + 1);
    check = gputest::ValidationCheck();
}

GPU_TEST_F(GpuDeviceTest, EmptySubmitSignalsTimelineSemaphore)
{
    VkSemaphore sem = VK_NULL_HANDLE;
    ASSERT_TRUE(dev->createTimelineSemaphore(0, sem).ok());

    VkSemaphoreSubmitInfo signal { VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO };
    signal.semaphore = sem;
    signal.value = 1;
    signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 submit { VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
    submit.signalSemaphoreInfoCount = 1;
    submit.pSignalSemaphoreInfos = &signal;

    ASSERT_TRUE(dev->submit(QueueKind::Compute, std::span<const VkSubmitInfo2>(&submit, 1), VK_NULL_HANDLE).ok());
    GpuStatus w = dev->waitSemaphore(sem, 1, 5'000'000'000ull);
    EXPECT_TRUE(w.ok()) << w.message;

    uint64_t value = 0;
    ASSERT_EQ(vkGetSemaphoreCounterValue(dev->device(), sem, &value), VK_SUCCESS);
    EXPECT_GE(value, 1u);

    signal.semaphore = sem;
    submit.signalSemaphoreInfoCount = 1;
    signal.value = 2;
    ASSERT_TRUE(dev->submit(QueueKind::Upload, std::span<const VkSubmitInfo2>(&submit, 1), VK_NULL_HANDLE).ok());
    EXPECT_TRUE(dev->waitSemaphore(sem, 2, 5'000'000'000ull).ok());

    signal.value = 3;
    ASSERT_TRUE(dev->submit(QueueKind::Download, std::span<const VkSubmitInfo2>(&submit, 1), VK_NULL_HANDLE).ok());
    EXPECT_TRUE(dev->waitSemaphore(sem, 3, 5'000'000'000ull).ok());

    vkDestroySemaphore(dev->device(), sem, nullptr);
    EXPECT_FALSE(dev->isLost());
}

GPU_TEST_F(GpuDeviceTest, LostStateIsSticky)
{
    EXPECT_FALSE(dev->isLost());
    GpuStatus s = dev->check(VK_ERROR_DEVICE_LOST, "synthetic");
    EXPECT_EQ(s.result, VK_ERROR_DEVICE_LOST);
    EXPECT_TRUE(dev->isLost());
    VkSemaphore sem = VK_NULL_HANDLE;
    EXPECT_EQ(dev->createTimelineSemaphore(0, sem).result, VK_ERROR_DEVICE_LOST);
    EXPECT_EQ(dev->waitIdle().result, VK_ERROR_DEVICE_LOST);
}

GPU_TEST_F(GpuDeviceTest, ReportsInt64)
{
    VkPhysicalDeviceFeatures features {};
    vkGetPhysicalDeviceFeatures(dev->physicalDevice(), &features);
    std::printf("shaderInt64: %d\n", int(dev->supportsInt64()));
    EXPECT_EQ(dev->supportsInt64(), features.shaderInt64 == VK_TRUE);
    EXPECT_EQ(dev->info().shaderInt64, dev->supportsInt64());
    if (dev->info().name.find("llvmpipe") != std::string::npos) {
        EXPECT_TRUE(dev->supportsInt64());
    }
}

namespace {

class GpuDeviceInt64Test : public gputest::GpuSuite {
protected:
    static std::uint64_t splitmix64(std::uint64_t z)
    {
        z += 0x9E3779B97F4A7C15ull;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
};

} // namespace

GPU_TEST_F(GpuDeviceInt64Test, Uint64KernelRunsWhenSupported)
{
    if (!dev_->supportsInt64()) {
        GPUTEST_SKIP() << "the device lacks shaderInt64";
    }
    constexpr size_t kValues = 256;
    ASSERT_EQ(kValues % int64_probe_group_size[0], 0u);
    std::vector<std::uint32_t> in(kValues * 2);
    std::vector<std::uint64_t> values(kValues);
    for (size_t i = 0; i < kValues; ++i) {
        values[i] = splitmix64(0x1234567890ABCDEFull + i) ^ (std::uint64_t(i) << 40);
        in[2 * i] = std::uint32_t(values[i]);
        in[2 * i + 1] = std::uint32_t(values[i] >> 32);
    }
    values[0] = 0;
    in[0] = in[1] = 0;
    values[1] = ~std::uint64_t(0);
    in[2] = in[3] = 0xFFFFFFFFu;

    auto kernel = makeKernel(int64_probe_spirv, int64_probe_spirv_words, "main", int64_probe_storage_buffers,
                             int64_probe_push_bytes, int64_probe_group_size);
    auto transfer = makeTransfer();
    ASSERT_TRUE(kernel != nullptr);
    ASSERT_TRUE(transfer != nullptr);
    std::vector<std::uint32_t> out(in.size(), 0u);
    const std::vector<std::byte> push(int64_probe_push_bytes);
    const TransferFrame frame { in.data(), out.data(), in.size() * sizeof(std::uint32_t) };
    process(*transfer, *kernel, std::span(&frame, 1), 1,
            [&](VkCommandBuffer cmd, const ComputeBinding& b, size_t) -> GpuStatus {
                const VkBuffer bufs[] = { b.input, b.output };
                return kernel->record(cmd, bufs, push, { uint32_t(kValues), 1, 1 });
            });
    size_t bad = 0;
    for (size_t i = 0; i < kValues; ++i) {
        const std::uint64_t got = (std::uint64_t(out[2 * i + 1]) << 32) | out[2 * i];
        bad += got != splitmix64(values[i]);
    }
    EXPECT_EQ(bad, 0u);
}

TEST(GpuDeviceCpuSelection, RankedPickNeverReturnsCpuDeviceButExplicitSelectorDoes)
{
    std::unique_ptr<GpuDevice> lavapipe;
    {
        ScopedGpuDeviceEnv env(nullptr);
        gpu::GpuDeviceOptions o = gputest::deviceOptions();
        o.deviceSelector = "llvmpipe";
        const GpuStatus s = GpuDevice::create(o, lavapipe);
        if (!s.ok()) {
            std::printf("[  SKIPPED ] no lavapipe device: %s\n", s.message.c_str());
            return;
        }
    }
    ASSERT_EQ(lavapipe->info().type, VK_PHYSICAL_DEVICE_TYPE_CPU);
    lavapipe.reset();

    {
        ScopedGpuDeviceEnv env(nullptr);
        std::unique_ptr<GpuDevice> ranked;
        gpu::GpuDeviceOptions o = gputest::deviceOptions();
        o.deviceSelector.clear();
        const GpuStatus s = GpuDevice::create(o, ranked);
        if (s.ok()) {
            EXPECT_NE(ranked->info().type, VK_PHYSICAL_DEVICE_TYPE_CPU) << ranked->info().name;
        } else {
            EXPECT_EQ(s.result, VK_ERROR_FEATURE_NOT_PRESENT);
            EXPECT_NE(s.message.find("only CPU Vulkan devices ("), std::string::npos) << s.message;
            EXPECT_NE(s.message.find("set NATRON_GPU_DEVICE"), std::string::npos) << s.message;
        }
    }

    {
        ScopedGpuDeviceEnv env("llvmpipe");
        std::unique_ptr<GpuDevice> named;
        const GpuStatus s = GpuDevice::create(gputest::deviceOptions(), named);
        ASSERT_TRUE(s.ok()) << s.message;
        EXPECT_EQ(named->info().type, VK_PHYSICAL_DEVICE_TYPE_CPU);
    }
}
