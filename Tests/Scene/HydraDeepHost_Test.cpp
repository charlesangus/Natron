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
#include <cstring>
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

// A float holding index's int32 bits, as Utility writes its ids.
float
bitsOf(std::int32_t index)
{
    float stored = 0.f;
    std::memcpy(&stored, &index, sizeof(stored));

    return stored;
}

struct ColourSample {
    float z;
    float zback;
    float r;
    float g;
    float b;
    float a;
};

const char* const kColourChannels[4] = { "R", "G", "B", "A" };

HydraDeepBuffer
colourPixel(const std::vector<ColourSample>& samples)
{
    HydraDeepBuffer deep;
    deep.width = 1;
    deep.height = 1;
    deep.channelNames = { "Z", "ZBack", "R", "G", "B", "A" };
    std::shared_ptr<HydraDeepSamples> held = std::make_shared<HydraDeepSamples>();
    held->sampleCounts.push_back((std::uint32_t)samples.size());
    held->offsets.push_back(0);
    held->channels.resize(6);
    for (const ColourSample& s : samples) {
        const float values[6] = { s.z, s.zback, s.r, s.g, s.b, s.a };
        for (std::size_t c = 0; c < 6; ++c) {
            held->channels[c].push_back(values[c]);
        }
    }
    deep.samples = held;

    return deep;
}

std::vector<double>
overInStoredOrder(const HydraDeepBuffer& deep)
{
    std::vector<double> flat(4, 0.);
    const std::vector<float>& alpha = deep.samples->channels[5];
    double transmittance = 1.;
    for (std::uint32_t s = 0; s < deep.sampleCount(0, 0); ++s) {
        for (std::size_t c = 0; c < 4; ++c) {
            flat[c] += transmittance * deep.samples->channels[2 + c][s];
        }
        transmittance *= 1. - alpha[s];
    }

    return flat;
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

// A renderer gives a sample the alpha it has behind the ones stored before it, at its own depth too, so the pixel must
// flatten to each sample over the next in the order given. Blending the first two alike would give an R of 0.35, not 0.5.
TEST(HydraDeepHost, PointsAtOneDepthFlattenAsTheirStoredOrder)
{
    const std::vector<std::vector<ColourSample>> pixels = {
        { { 12.f, 12.f, 0.4f, 0.1f, 0.05f, 0.5f }, { 12.f, 12.f, 0.2f, 0.6f, 0.3f, 1.f } },
        { { 12.f, 12.f, 0.2f, 0.6f, 0.3f, 0.75f }, { 12.f, 12.f, 0.4f, 0.1f, 0.05f, 0.5f } },
        { { 6.5f, 6.5f, 0.1f, 0.2f, 0.3f, 0.375f },
          { 12.f, 12.f, 0.4f, 0.1f, 0.05f, 0.5f },
          { 12.f, 12.f, 0.05f, 0.2f, 0.1f, 0.25f },
          { 12.f, 12.f, 0.2f, 0.6f, 0.3f, 0.6f },
          { 13.f, 13.f, 0.7f, 0.8f, 0.9f, 1.f } },
    };
    DeepCompaction::Settings merging;
    merging.mergeDistance = 0.05f;
    for (std::size_t p = 0; p < pixels.size(); ++p) {
        for (const DeepCompaction::Settings& settings : { noOp(), merging }) {
            HydraDeepBuffer deep = colourPixel(pixels[p]);
            const std::vector<double> expected = overInStoredOrder(deep);
            ASSERT_TRUE(HydraDeepHost::tidyAndCompact(settings, nullptr, &deep));
            ASSERT_TRUE(deep.valid()) << deep.invalidReason();
            EXPECT_EQ((p < 2) ? 1u : 3u, deep.sampleCount(0, 0)) << "pixel " << p << ", merge distance " << settings.mergeDistance;
            const std::vector<double> flat = overInStoredOrder(deep);
            for (std::size_t c = 0; c < 4; ++c) {
                EXPECT_NEAR(expected[c], flat[c], 1e-6) << kColourChannels[c] << " of pixel " << p << ", merge distance " << settings.mergeDistance;
            }
        }
    }
}

// Only points become one: a volume that starts at their depth keeps its range and values, wherever it is stored.
TEST(HydraDeepHost, PointsAtOneDepthLeaveAVolumeStartingThereAlone)
{
    HydraDeepBuffer deep = colourPixel({ { 12.f, 12.f, 0.4f, 0.1f, 0.05f, 0.5f },
                                         { 12.f, 14.f, 0.3f, 0.2f, 0.1f, 0.4f },
                                         { 12.f, 12.f, 0.05f, 0.2f, 0.1f, 0.25f } });
    ASSERT_TRUE(HydraDeepHost::tidyAndCompact(noOp(), nullptr, &deep));
    ASSERT_TRUE(deep.valid()) << deep.invalidReason();
    ASSERT_EQ(2u, deep.sampleCount(0, 0));
    const float expected[6][2] = { { 12.f, 12.f }, { 12.f, 14.f }, { 0.425f, 0.3f }, { 0.2f, 0.2f }, { 0.1f, 0.1f }, { 0.625f, 0.4f } };
    for (std::size_t c = 0; c < 6; ++c) {
        for (std::size_t s = 0; s < 2; ++s) {
            EXPECT_NEAR(expected[c][s], deep.samples->channels[c][s], 1e-6) << deep.channelNames[c] << " of sample " << s;
        }
    }
}

// An id is not a colour: points at one depth keep the id of the one that covers more, not a blend of both.
TEST(HydraDeepHost, PointsAtOneDepthKeepTheIdThatCoversMore)
{
    HydraDeepBuffer behind = onePixel({ { 12.f, 12.f, 0.25f, 7.f }, { 12.f, 12.f, 1.f, 9.f } });
    ASSERT_TRUE(HydraDeepHost::tidyAndCompact(noOp(), nullptr, &behind));
    ASSERT_EQ(1u, behind.sampleCount(0, 0));
    EXPECT_EQ(9.f, behind.samples->channels[3][0]);
    HydraDeepBuffer front = onePixel({ { 12.f, 12.f, 0.75f, 7.f }, { 12.f, 12.f, 1.f, 9.f } });
    ASSERT_TRUE(HydraDeepHost::tidyAndCompact(noOp(), nullptr, &front));
    ASSERT_EQ(1u, front.sampleCount(0, 0));
    EXPECT_EQ(7.f, front.samples->channels[3][0]);
}

// Each point shows its alpha through the ones stored before it: 0.1, 0.18 and 0.216. The third shows most, though less
// than the 0.28 of the first two together.
TEST(HydraDeepHost, ThreePointsAtOneDepthKeepTheIdThatShowsMost)
{
    HydraDeepBuffer deep = onePixel({ { 12.f, 12.f, 0.1f, 7.f }, { 12.f, 12.f, 0.2f, 8.f }, { 12.f, 12.f, 0.3f, 9.f } });
    ASSERT_TRUE(HydraDeepHost::tidyAndCompact(noOp(), nullptr, &deep));
    ASSERT_TRUE(deep.valid()) << deep.invalidReason();
    ASSERT_EQ(1u, deep.sampleCount(0, 0));
    EXPECT_NEAR(0.496f, deep.samples->channels[2][0], 1e-6f);
    EXPECT_EQ(9.f, deep.samples->channels[3][0]);
}

// Points of one id are one contributor: together the first two show 0.28, more than the third's 0.216.
TEST(HydraDeepHost, PointsAtOneDepthOfOneIdShowAsOneContributor)
{
    HydraDeepBuffer deep = onePixel({ { 12.f, 12.f, 0.1f, 7.f }, { 12.f, 12.f, 0.2f, 7.f }, { 12.f, 12.f, 0.3f, 9.f } });
    ASSERT_TRUE(HydraDeepHost::tidyAndCompact(noOp(), nullptr, &deep));
    ASSERT_EQ(1u, deep.sampleCount(0, 0));
    EXPECT_EQ(7.f, deep.samples->channels[3][0]);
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
                                         HydraDeepHost::IdEncoding::eValue, nullptr, &deep));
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
                                         HydraDeepHost::IdEncoding::eValue, nullptr, &deep));
    EXPECT_EQ(6, seen);
    EXPECT_EQ(6.f, deep.samples->channels[4][0]);
}

// Indices past 2^24, which a float value would round to a neighbour's, come back exact from their int32 bits, and
// instanceId.id is left holding the instance index's value.
TEST(HydraDeepHost, DecodeIdsReadsInt32BitsExactlyPastTwoToThe24)
{
    const std::int32_t farPrim = (1 << 24) + 1;
    const std::int32_t farInstance = (1 << 24) + 3;
    HydraDeepBuffer deep = onePixel({ { 1.f, 1.f, 0.5f, bitsOf(farPrim) }, { 2.f, 2.f, 0.5f, bitsOf(-1) } });
    std::shared_ptr<HydraDeepSamples> held = std::make_shared<HydraDeepSamples>(*deep.samples);
    held->channels.push_back({ bitsOf(farInstance), bitsOf(-1) });
    deep.channelNames.push_back("instanceId.id");
    deep.samples = held;
    held.reset();
    std::int32_t seenPrim = 0;
    std::int32_t seenInstance = 0;
    ASSERT_TRUE(HydraDeepHost::decodeIds([&seenPrim, &seenInstance](std::int32_t prim, std::int32_t instance) {
        seenPrim = prim;
        seenInstance = instance;

        return 7.f;
    },
                                         HydraDeepHost::IdEncoding::eInt32Bits, nullptr, &deep));
    EXPECT_EQ(farPrim, seenPrim);
    EXPECT_EQ(farInstance, seenInstance);
    EXPECT_EQ(7.f, deep.samples->channels[3][0]);
    EXPECT_EQ(0.f, deep.samples->channels[3][1]);
    EXPECT_EQ((float)farInstance, deep.samples->channels[4][0]);
    EXPECT_EQ(-1.f, deep.samples->channels[4][1]);
}

// Samples only the frame holds take the ids in place; samples held elsewhere too are left as they were.
TEST(HydraDeepHost, DecodeIdsCopiesOnlySharedSamples)
{
    HydraDeepBuffer owned = onePixel({ { 1.f, 1.f, 0.5f, 4.f } });
    const HydraDeepSamples* ownedBefore = owned.samples.get();
    ASSERT_TRUE(HydraDeepHost::decodeIds([](std::int32_t, std::int32_t) { return 9.f; }, HydraDeepHost::IdEncoding::eValue, nullptr, &owned));
    EXPECT_EQ(ownedBefore, owned.samples.get());
    EXPECT_EQ(9.f, owned.samples->channels[3][0]);

    HydraDeepBuffer shared = onePixel({ { 1.f, 1.f, 0.5f, 4.f } });
    const std::shared_ptr<const HydraDeepSamples> other = shared.samples;
    ASSERT_TRUE(HydraDeepHost::decodeIds([](std::int32_t, std::int32_t) { return 9.f; }, HydraDeepHost::IdEncoding::eValue, nullptr, &shared));
    EXPECT_NE(other.get(), shared.samples.get());
    EXPECT_EQ(4.f, other->channels[3][0]);
    EXPECT_EQ(9.f, shared.samples->channels[3][0]);
    EXPECT_EQ(other->channels[0], shared.samples->channels[0]);
    EXPECT_EQ(other->channels[2], shared.samples->channels[2]);
    EXPECT_EQ(other->sampleCounts, shared.samples->sampleCounts);
    EXPECT_EQ(other->offsets, shared.samples->offsets);
}

TEST(HydraDeepHost, ACancelledDecodeLeavesTheFrameAsItWas)
{
    HydraDeepBuffer deep = onePixel({ { 1.f, 1.f, 0.5f, 4.f } });
    const HydraDeepSamples* before = deep.samples.get();
    const std::atomic<bool> cancel(true);
    EXPECT_FALSE(HydraDeepHost::decodeIds([](std::int32_t, std::int32_t) { return 1.f; }, HydraDeepHost::IdEncoding::eValue, &cancel, &deep));
    EXPECT_EQ(before, deep.samples.get());
    EXPECT_EQ(4.f, deep.samples->channels[3][0]);
}
