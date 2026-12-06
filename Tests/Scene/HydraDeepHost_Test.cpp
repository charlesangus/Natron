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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/DeepCompaction.h"
#include "Engine/Nodes/Scene/HydraDeepBuffer.h"
#include "Engine/Nodes/Scene/HydraDeepHost.h"

NATRON_NAMESPACE_USING

namespace {
struct Sample {
    float z;
    float zback;
    float a;
    float id;
};

// A one-pixel frame holding samples in the order given, with Z, ZBack, A and primId.id channels.
HydraDeepBuffer
onePixel(const std::vector<Sample>& samples)
{
    HydraDeepBuffer deep;
    deep.width = 1;
    deep.height = 1;
    deep.channelNames = { "Z", "ZBack", "A", "primId.id" };
    std::shared_ptr<HydraDeepSamples> held = std::make_shared<HydraDeepSamples>();
    held->sampleCounts.push_back((std::uint32_t)samples.size());
    held->offsets.push_back(0);
    held->channels.resize(4);
    for (const Sample& s : samples) {
        held->channels[0].push_back(s.z);
        held->channels[1].push_back(s.zback);
        held->channels[2].push_back(s.a);
        held->channels[3].push_back(s.id);
    }
    deep.samples = held;

    return deep;
}

DeepCompaction::Settings
noOp()
{
    DeepCompaction::Settings settings;
    settings.mergeDistance = 0.f;
    EXPECT_TRUE(settings.isNoOp());

    return settings;
}
} // anon namespace

// With every compaction setting off, a volume sample with a surface inside it is still split at the surface, so
// the frame the deep output reads is tidy whatever the merge distance.
TEST(HydraDeepHost, NoOpSettingsStillSplitAVolumeAtTheSurfaceInsideIt)
{
    HydraDeepBuffer deep = onePixel({ { 1.f, 3.f, 0.5f, 7.f }, { 2.f, 2.f, 1.f, 9.f } });
    ASSERT_TRUE(HydraDeepHost::tidyAndCompact(noOp(), nullptr, &deep));
    ASSERT_TRUE(deep.valid()) << deep.invalidReason();
    const std::uint32_t count = deep.sampleCount(0, 0);
    EXPECT_GE(count, 3u);
    const std::vector<float>& z = deep.samples->channels[0];
    const std::vector<float>& zback = deep.samples->channels[1];
    for (std::uint32_t i = 1; i < count; ++i) {
        EXPECT_GE(z[i], zback[i - 1]) << "sample " << i << " overlaps the one in front of it";
    }
}

// With every compaction setting off and no volume sample, there is nothing to tidy: the frame keeps its own arrays.
TEST(HydraDeepHost, NoOpSettingsLeavePointSamplesAsTheyAre)
{
    HydraDeepBuffer deep = onePixel({ { 1.f, 1.f, 0.5f, 7.f }, { 1.05f, 1.05f, 0.5f, 9.f } });
    const HydraDeepSamples* before = deep.samples.get();
    ASSERT_TRUE(HydraDeepHost::tidyAndCompact(noOp(), nullptr, &deep));
    EXPECT_EQ(before, deep.samples.get());
    EXPECT_EQ(2u, deep.sampleCount(0, 0));
}

TEST(HydraDeepHost, MergeDistanceMergesNearPointSamples)
{
    HydraDeepBuffer deep = onePixel({ { 1.f, 1.f, 0.5f, 7.f }, { 1.05f, 1.05f, 0.5f, 9.f } });
    DeepCompaction::Settings settings;
    settings.mergeDistance = 0.1f;
    ASSERT_TRUE(HydraDeepHost::tidyAndCompact(settings, nullptr, &deep));
    EXPECT_EQ(1u, deep.sampleCount(0, 0));
}

TEST(HydraDeepHost, ACancelledCompactionLeavesTheFrameAsItWas)
{
    HydraDeepBuffer deep = onePixel({ { 1.f, 3.f, 0.5f, 7.f }, { 2.f, 2.f, 1.f, 9.f } });
    const HydraDeepSamples* before = deep.samples.get();
    const std::atomic<bool> cancel(true);
    EXPECT_FALSE(HydraDeepHost::tidyAndCompact(noOp(), &cancel, &deep));
    EXPECT_EQ(before, deep.samples.get());
}

TEST(HydraDeepHost, CompactionReadsTheSharedHostKeys)
{
    const std::map<std::string, PXR_NS::VtValue> settings = {
        { kHydraDeepMaxSamplesKey, PXR_NS::VtValue(3) },
        { kHydraDeepAlphaCullKey, PXR_NS::VtValue(0.25f) },
        { kHydraDeepOcclusionCutoffKey, PXR_NS::VtValue(0.5) },
        { "other", PXR_NS::VtValue(1) },
    };
    const DeepCompaction::Settings read = HydraDeepHost::compaction(settings, 0.2f);
    EXPECT_EQ(0.2f, read.mergeDistance);
    EXPECT_EQ(3, read.maxSamples);
    EXPECT_EQ(0.25f, read.alphaCull);
    EXPECT_EQ(0.5f, read.occlusionCutoff);

    const DeepCompaction::Settings defaults = HydraDeepHost::compaction(std::map<std::string, PXR_NS::VtValue>(), 0.f);
    EXPECT_EQ(DeepCompaction::Settings().maxSamples, defaults.maxSamples);
    EXPECT_EQ(DeepCompaction::Settings().alphaCull, defaults.alphaCull);
    EXPECT_EQ(DeepCompaction::Settings().occlusionCutoff, defaults.occlusionCutoff);

    std::map<std::string, PXR_NS::VtValue> erased = settings;
    HydraDeepHost::eraseHostSettings(&erased);
    ASSERT_EQ(1u, erased.size());
    EXPECT_EQ(1u, erased.count("other"));
}

// Every sample's prim index becomes the id the flat primId holds for it, each distinct pair looked up once; a
// negative index, where nothing was hit, becomes 0.
TEST(HydraDeepHost, DecodeIdsTurnsPrimIndicesIntoTheirIds)
{
    HydraDeepBuffer deep = onePixel({ { 1.f, 1.f, 0.5f, 4.f }, { 2.f, 2.f, 0.5f, -1.f }, { 3.f, 3.f, 0.5f, 4.f }, { 4.f, 4.f, 0.5f, 5.f } });
    int lookups = 0;
    ASSERT_TRUE(HydraDeepHost::decodeIds([&lookups](std::int32_t prim, std::int32_t instance) {
        ++lookups;
        EXPECT_EQ(-1, instance);

        return 1000.f + (float)prim;
    },
                                         nullptr, &deep));
    const std::vector<float>& ids = deep.samples->channels[3];
    ASSERT_EQ(4u, ids.size());
    EXPECT_EQ(1004.f, ids[0]);
    EXPECT_EQ(0.f, ids[1]);
    EXPECT_EQ(1004.f, ids[2]);
    EXPECT_EQ(1005.f, ids[3]);
    EXPECT_EQ(2, lookups);
}

TEST(HydraDeepHost, DecodeIdsPassesTheInstanceIndex)
{
    HydraDeepBuffer deep = onePixel({ { 1.f, 1.f, 0.5f, 4.f } });
    std::shared_ptr<HydraDeepSamples> held = std::make_shared<HydraDeepSamples>(*deep.samples);
    held->channels.push_back(std::vector<float>(1, 6.f));
    deep.channelNames.push_back("instanceId.id");
    deep.samples = held;
    std::int32_t seen = -2;
    ASSERT_TRUE(HydraDeepHost::decodeIds([&seen](std::int32_t, std::int32_t instance) {
        seen = instance;

        return 1.f;
    },
                                         nullptr, &deep));
    EXPECT_EQ(6, seen);
    EXPECT_EQ(6.f, deep.samples->channels[4][0]);
}

TEST(HydraDeepHost, ACancelledDecodeLeavesTheFrameAsItWas)
{
    HydraDeepBuffer deep = onePixel({ { 1.f, 1.f, 0.5f, 4.f } });
    const HydraDeepSamples* before = deep.samples.get();
    const std::atomic<bool> cancel(true);
    EXPECT_FALSE(HydraDeepHost::decodeIds([](std::int32_t, std::int32_t) { return 1.f; }, &cancel, &deep));
    EXPECT_EQ(before, deep.samples.get());
    EXPECT_EQ(4.f, deep.samples->channels[3][0]);
}
