#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <memory>

#include "GpuBuffer.h"
#include "GpuDevice.h"
#include "GpuTestDevice.h"

using namespace gpu;

namespace {

class GpuBufferInvalidate : public gputest::SkippableTest {
protected:
    void SetUp() override
    {
        GpuStatus s = gputest::createDevice(dev);
        GPUTEST_DEVICE_OR_SKIP_TEST(s.ok(), s.message);
    }

    void TearDown() override
    {
        dev.reset();
        check.expectClean("the test");
    }

    gputest::ValidationCheck check;
    std::unique_ptr<GpuDevice> dev;
};

GPU_TEST_F(GpuBufferInvalidate, CountsCalls)
{
    GpuBuffer staging;
    GpuStatus s = GpuBuffer::createStaging(*dev, 4096, kGpuBufferDefaultUsage, staging);
    ASSERT_TRUE(s.ok()) << s.message;
    std::memset(staging.mapped(), 0x5a, 4096);

    const uint64_t before = GpuBuffer::invalidateCountForTests();
    s = staging.invalidate(0, 4096);
    ASSERT_TRUE(s.ok()) << s.message;
    EXPECT_EQ(GpuBuffer::invalidateCountForTests(), before + 1);

    const void* p = nullptr;
    s = staging.mappedForRead(16, 64, &p);
    ASSERT_TRUE(s.ok()) << s.message;
    EXPECT_EQ(GpuBuffer::invalidateCountForTests(), before + 2);
    EXPECT_EQ(p, static_cast<const uint8_t*>(staging.mapped()) + 16);
    EXPECT_EQ(static_cast<const uint8_t*>(p)[0], 0x5a);
}

GPU_TEST_F(GpuBufferInvalidate, RejectsDeviceLocalAndOutOfRange)
{
    GpuBuffer staging;
    GpuStatus s = GpuBuffer::createStaging(*dev, 4096, kGpuBufferDefaultUsage, staging);
    ASSERT_TRUE(s.ok()) << s.message;
    GpuBuffer local;
    s = GpuBuffer::createDeviceLocal(*dev, 4096, kGpuBufferDefaultUsage, local);
    ASSERT_TRUE(s.ok()) << s.message;

    const uint64_t before = GpuBuffer::invalidateCountForTests();
    const void* p = reinterpret_cast<const void*>(uintptr_t(1));
    EXPECT_FALSE(staging.mappedForRead(4092, 8, &p).ok());
    EXPECT_EQ(p, nullptr);
    p = reinterpret_cast<const void*>(uintptr_t(1));
    EXPECT_FALSE(staging.mappedForRead(4097, 0, &p).ok());
    EXPECT_EQ(p, nullptr);
    p = reinterpret_cast<const void*>(uintptr_t(1));
    EXPECT_FALSE(local.mappedForRead(0, 16, &p).ok());
    EXPECT_EQ(p, nullptr);
    EXPECT_EQ(GpuBuffer::invalidateCountForTests(), before);
}

} // namespace
