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

#include "Global/Macros.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/DeepCompaction.h"
#include "Engine/DeepFlatten.h"
#include "Engine/DeepImage.h"
#include "Engine/DeepPixelOps.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderScale.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

struct CompactionSample {
    float z;
    float zback;
    float r;
    float g;
    float b;
    float a;
    float id;
};

CompactionSample
sample(float z,
       float r,
       float g,
       float b,
       float a,
       float id = 0.f)
{
    CompactionSample s;

    s.z = z;
    s.zback = z;
    s.r = r;
    s.g = g;
    s.b = b;
    s.a = a;
    s.id = id;

    return s;
}

CompactionSample
volume(float z,
       float zback,
       float r,
       float g,
       float b,
       float a)
{
    CompactionSample s = sample(z, r, g, b, a);

    s.zback = zback;

    return s;
}

typedef std::vector<CompactionSample> CompactionPixel;

// samples, front to back, as R, G, B and A in pixel.
void
fillPixel(const CompactionPixel& samples,
          DeepPixelScratch* pixel)
{
    pixel->reset(4, 3);
    pixel->setSampleCount((int)samples.size());
    for (std::size_t s = 0; s < samples.size(); ++s) {
        pixel->z()[s] = samples[s].z;
        pixel->zback()[s] = samples[s].zback;
        pixel->channel(0)[s] = samples[s].r;
        pixel->channel(1)[s] = samples[s].g;
        pixel->channel(2)[s] = samples[s].b;
        pixel->channel(3)[s] = samples[s].a;
    }
}

std::vector<std::string>
rgbaNames()
{
    std::vector<std::string> names;

    names.push_back("R");
    names.push_back("G");
    names.push_back("B");
    names.push_back("A");

    return names;
}

// One row of pixels.size() pixels; every sample carries R, G, B, A and a primId channel.
DeepImagePtr
makeRow(const std::vector<CompactionPixel>& pixels)
{
    const RectI bounds(0, 0, (int)pixels.size(), 1);
    DeepImagePtr image = std::make_shared<DeepImage>(bounds, RenderScale::identity, ViewIdx(0));

    SampleTable& table = image->getSampleTableForWriting();
    for (std::size_t p = 0; p < pixels.size(); ++p) {
        table.setCount(p, (U32)pixels[p].size());
    }
    table.recomputeOffsets();

    float* z = image->getChannelForWriting("Z").dataForWriting();
    float* zback = image->getChannelForWriting("ZBack").dataForWriting();
    float* r = image->getChannelForWriting("R").dataForWriting();
    float* g = image->getChannelForWriting("G").dataForWriting();
    float* b = image->getChannelForWriting("B").dataForWriting();
    float* a = image->getChannelForWriting("A").dataForWriting();
    float* id = image->getChannelForWriting("primId").dataForWriting();
    for (std::size_t p = 0; p < pixels.size(); ++p) {
        const U64 offset = table.getOffset(p);
        for (std::size_t s = 0; s < pixels[p].size(); ++s) {
            const CompactionSample& in = pixels[p][s];
            z[offset + s] = in.z;
            zback[offset + s] = in.zback;
            r[offset + s] = in.r;
            g[offset + s] = in.g;
            b[offset + s] = in.b;
            a[offset + s] = in.a;
            id[offset + s] = in.id;
        }
    }
    image->setTidy(true);

    return image;
}

DeepImagePtr
compact(const DeepCompaction::Settings& settings,
        const DeepImagePtr& src)
{
    DeepImagePtr dst = std::make_shared<DeepImage>(src->getBounds(), RenderScale::identity, ViewIdx(0));

    DeepCompaction::compactImage(settings, *src, dst.get());

    return dst;
}

DeepCompaction::Settings
allOff()
{
    DeepCompaction::Settings settings;

    settings.mergeDistance = 0.f;
    settings.maxSamples = 0;
    settings.alphaCull = 0.f;
    settings.occlusionCutoff = 1.f;

    return settings;
}

ImagePtr
makeDestination(const RectI& bounds)
{
    const RectD rod(bounds.x1, bounds.y1, bounds.x2, bounds.y2);

    return std::make_shared<Image>(ImageLayerDesc::getRGBAComponents(), rod, bounds, 0 /*mipmapLevel*/, 1. /*par*/,
                                   eImageBitDepthFloat, eImageFieldingOrderNone, false /*useBitmap*/);
}

// The flattened RGBA of every pixel of image, four floats each.
std::vector<float>
flatten(const DeepImage& image)
{
    const RectI bounds = image.getBounds();
    const ImagePtr dst = makeDestination(bounds);
    DeepPixelScratch scratch;
    DeepTidyWorkspace work;

    EXPECT_EQ(eStatusOK, DeepFlatten::flattenToImage(image, bounds, rgbaNames(), 3, &scratch, &work, dst));

    std::vector<float> values;
    Image::ReadAccess access = dst->getReadRights();
    for (int x = bounds.x1; x < bounds.x2; ++x) {
        const float* pixel = (const float*)access.pixelAt(x, bounds.y1);
        for (int c = 0; c < 4; ++c) {
            values.push_back(pixel[c]);
        }
    }

    return values;
}

const float*
channelOf(const DeepImage& image,
          const char* name)
{
    return image.getChannel(name)->data();
}

} // namespace

TEST(DeepCompactionTest, AllControlsOffFlattensBitIdentical)
{
    std::vector<CompactionPixel> pixels(3);
    for (int s = 0; s < 6; ++s) {
        pixels[0].push_back(sample(1.f + 0.37f * (float)s, 0.1f * (float)s, 0.2f, 0.05f * (float)s, 0.3f));
    }
    pixels[1].push_back(sample(2.f, 0.4f, 0.4f, 0.4f, 0.9f));
    const DeepImagePtr src = makeRow(pixels);
    const DeepImagePtr dst = compact(allOff(), src);

    for (std::size_t p = 0; p < pixels.size(); ++p) {
        EXPECT_EQ(src->getSampleTable().getCount(p), dst->getSampleTable().getCount(p));
    }
    const std::vector<float> before = flatten(*src);
    const std::vector<float> after = flatten(*dst);
    ASSERT_EQ(before.size(), after.size());
    EXPECT_EQ(0, std::memcmp(before.data(), after.data(), before.size() * sizeof(float)));
}

TEST(DeepCompactionTest, TwentySamplesCompactedToFiveFlattenWithinTolerance)
{
    std::vector<CompactionPixel> pixels(1);
    for (int s = 0; s < 20; ++s) {
        const float a = 0.05f + 0.01f * (float)s;
        pixels[0].push_back(sample(1.f + (float)s, 0.5f * a, 0.25f * a, 0.1f * a, a));
    }
    const DeepImagePtr src = makeRow(pixels);
    DeepCompaction::Settings settings = allOff();
    settings.maxSamples = 5;
    const DeepImagePtr dst = compact(settings, src);

    EXPECT_EQ(5u, dst->getSampleTable().getCount(0));
    const std::vector<float> before = flatten(*src);
    const std::vector<float> after = flatten(*dst);
    for (std::size_t c = 0; c < 4; ++c) {
        EXPECT_NEAR(before[c], after[c], 1e-4f) << "channel " << c;
    }
}

TEST(DeepCompactionTest, MaxSamplesOneCollapsesToTheFlattenedResultAtTheFrontDepth)
{
    std::vector<CompactionPixel> pixels(1);
    pixels[0].push_back(sample(3.f, 0.1f, 0.2f, 0.3f, 0.4f));
    pixels[0].push_back(sample(4.f, 0.2f, 0.2f, 0.2f, 0.5f));
    pixels[0].push_back(sample(9.f, 0.5f, 0.1f, 0.1f, 1.f));
    const DeepImagePtr src = makeRow(pixels);
    DeepCompaction::Settings settings = allOff();
    settings.maxSamples = 1;
    const DeepImagePtr dst = compact(settings, src);

    ASSERT_EQ(1u, dst->getSampleTable().getCount(0));
    EXPECT_EQ(3.f, channelOf(*dst, "Z")[0]);
    const std::vector<float> before = flatten(*src);
    EXPECT_NEAR(before[0], channelOf(*dst, "R")[0], 1e-6f);
    EXPECT_NEAR(before[1], channelOf(*dst, "G")[0], 1e-6f);
    EXPECT_NEAR(before[2], channelOf(*dst, "B")[0], 1e-6f);
    EXPECT_NEAR(before[3], channelOf(*dst, "A")[0], 1e-6f);
}

TEST(DeepCompactionTest, MaxSamplesMergesTheClosestAdjacentPairFirst)
{
    std::vector<CompactionPixel> pixels(1);
    pixels[0].push_back(sample(1.f, 0.1f, 0.f, 0.f, 0.1f));
    pixels[0].push_back(sample(2.f, 0.1f, 0.f, 0.f, 0.1f));
    pixels[0].push_back(sample(2.1f, 0.1f, 0.f, 0.f, 0.1f));
    pixels[0].push_back(sample(5.f, 0.1f, 0.f, 0.f, 0.1f));
    const DeepImagePtr src = makeRow(pixels);
    DeepCompaction::Settings settings = allOff();
    settings.maxSamples = 3;
    const DeepImagePtr dst = compact(settings, src);

    ASSERT_EQ(3u, dst->getSampleTable().getCount(0));
    EXPECT_EQ(1.f, channelOf(*dst, "Z")[0]);
    EXPECT_EQ(2.f, channelOf(*dst, "Z")[1]);
    EXPECT_EQ(5.f, channelOf(*dst, "Z")[2]);
    EXPECT_NEAR(0.1f + 0.1f * 0.9f, channelOf(*dst, "A")[1], 1e-6f);
}

TEST(DeepCompactionTest, OcclusionCutoffDropsSamplesBehindTheAccumulatedAlpha)
{
    std::vector<CompactionPixel> pixels(1);
    pixels[0].push_back(sample(1.f, 0.5f, 0.f, 0.f, 0.99f));
    pixels[0].push_back(sample(2.f, 0.5f, 0.f, 0.f, 0.99f));
    pixels[0].push_back(sample(3.f, 0.5f, 0.f, 0.f, 0.5f));
    pixels[0].push_back(sample(4.f, 0.5f, 0.f, 0.f, 0.5f));
    const DeepImagePtr src = makeRow(pixels);
    DeepCompaction::Settings settings = allOff();
    settings.occlusionCutoff = 0.999f;
    const DeepImagePtr dst = compact(settings, src);

    ASSERT_EQ(2u, dst->getSampleTable().getCount(0));
    EXPECT_EQ(1.f, channelOf(*dst, "Z")[0]);
    EXPECT_EQ(2.f, channelOf(*dst, "Z")[1]);
}

TEST(DeepCompactionTest, AlphaCullDropsSamplesBelowTheThreshold)
{
    std::vector<CompactionPixel> pixels(1);
    pixels[0].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.001f));
    pixels[0].push_back(sample(2.f, 0.5f, 0.f, 0.f, 0.5f));
    pixels[0].push_back(sample(3.f, 0.f, 0.f, 0.f, 0.f));
    const DeepImagePtr src = makeRow(pixels);
    DeepCompaction::Settings settings = allOff();
    settings.alphaCull = 0.01f;
    const DeepImagePtr dst = compact(settings, src);

    ASSERT_EQ(1u, dst->getSampleTable().getCount(0));
    EXPECT_EQ(2.f, channelOf(*dst, "Z")[0]);
}

TEST(DeepCompactionTest, MergeDistanceJoinsNearbySamplesOnly)
{
    std::vector<CompactionPixel> pixels(1);
    pixels[0].push_back(sample(1.00f, 0.1f, 0.f, 0.f, 0.2f));
    pixels[0].push_back(sample(1.05f, 0.2f, 0.f, 0.f, 0.4f));
    pixels[0].push_back(sample(1.2f, 0.3f, 0.f, 0.f, 0.6f));
    const DeepImagePtr src = makeRow(pixels);
    DeepCompaction::Settings settings = allOff();
    settings.mergeDistance = 0.1f;
    const DeepImagePtr dst = compact(settings, src);

    ASSERT_EQ(2u, dst->getSampleTable().getCount(0));
    EXPECT_EQ(1.00f, channelOf(*dst, "Z")[0]);
    EXPECT_EQ(1.2f, channelOf(*dst, "Z")[1]);
    EXPECT_NEAR(0.1f + 0.2f * 0.8f, channelOf(*dst, "R")[0], 1e-6f);
    EXPECT_NEAR(0.2f + 0.4f * 0.8f, channelOf(*dst, "A")[0], 1e-6f);
    EXPECT_EQ(0.3f, channelOf(*dst, "R")[1]);
}

TEST(DeepCompactionTest, AVolumeSampleHoldingAPointSampleIsSplitAtItAndKeepsItsTotals)
{
    const float volumeColour[4] = { 0.3f, 0.15f, 0.06f, 0.6f };
    const float pointColour[4] = { 0.4f, 0.2f, 0.1f, 0.5f };
    DeepPixelScratch source;
    fillPixel({ volume(1.f, 3.f, volumeColour[0], volumeColour[1], volumeColour[2], volumeColour[3]),
                sample(2.f, pointColour[0], pointColour[1], pointColour[2], pointColour[3]) },
              &source);
    DeepCompaction::Settings settings = allOff();
    settings.mergeDistance = 0.5f;
    DeepTidyWorkspace work;
    DeepPixelScratch out;
    const int count = DeepCompaction::tidyAndCompactPixel(settings, source.view(), nullptr, &work, &out);

    ASSERT_EQ(3, count);
    ASSERT_EQ(3, out.getSampleCount());
    EXPECT_EQ(1.f, out.z()[0]);
    EXPECT_EQ(2.f, out.zback()[0]);
    EXPECT_EQ(2.f, out.z()[1]);
    EXPECT_EQ(2.f, out.zback()[1]);
    EXPECT_EQ(2.f, out.z()[2]);
    EXPECT_EQ(3.f, out.zback()[2]);
    // Each half of the volume holds 1 - (1 - 0.6)^0.5 of alpha.
    const float pieceAlpha = 1.f - std::sqrt(1.f - volumeColour[3]);
    EXPECT_NEAR(pieceAlpha, out.channel(3)[0], 1e-6f);
    EXPECT_NEAR(pieceAlpha, out.channel(3)[2], 1e-6f);
    float flattened[4];
    DeepPixelOps::flattenFrontToBack(out.view(), flattened);
    for (int c = 0; c < 4; ++c) {
        EXPECT_EQ(pointColour[c], out.channel(c)[1]) << "channel " << c;
        const float piece = volumeColour[c] * pieceAlpha / volumeColour[3];
        EXPECT_NEAR(volumeColour[c], out.channel(c)[0] + out.channel(c)[2] * (1.f - out.channel(3)[0]), 1e-6f) << "channel " << c;
        EXPECT_NEAR(piece + (1.f - pieceAlpha) * (pointColour[c] + (1.f - pointColour[3]) * piece), flattened[c], 1e-6f) << "channel " << c;
    }
}

TEST(DeepCompactionTest, ContiguousVolumeSegmentsSurviveAPositiveMergeDistance)
{
    DeepPixelScratch pixel;
    fillPixel({ volume(1.f, 1.5f, 0.1f, 0.f, 0.f, 0.2f),
                volume(1.5f, 2.f, 0.f, 0.3f, 0.f, 0.4f),
                volume(2.f, 2.5f, 0.f, 0.f, 0.05f, 0.1f),
                volume(2.5f, 3.f, 0.2f, 0.2f, 0.2f, 0.5f) },
              &pixel);
    float before[4];
    DeepPixelOps::flattenFrontToBack(pixel.view(), before);
    DeepCompaction::Settings settings = allOff();
    settings.mergeDistance = 1.f;
    DeepTidyWorkspace work;

    ASSERT_EQ(4, DeepCompaction::compactSamples(settings, pixel.view(), nullptr, &work));
    for (int s = 0; s < 4; ++s) {
        EXPECT_EQ(1.f + 0.5f * (float)s, pixel.z()[s]) << "sample " << s;
        EXPECT_EQ(1.5f + 0.5f * (float)s, pixel.zback()[s]) << "sample " << s;
    }

    // Deep Max Samples still merges them when the pixel is over it.
    settings.maxSamples = 2;
    ASSERT_EQ(2, DeepCompaction::compactSamples(settings, pixel.view(), nullptr, &work));
    pixel.setSampleCount(2);
    EXPECT_EQ(3.f, pixel.zback()[1]);
    float after[4];
    DeepPixelOps::flattenFrontToBack(pixel.view(), after);
    for (int c = 0; c < 4; ++c) {
        EXPECT_NEAR(before[c], after[c], 1e-6f) << "channel " << c;
    }
}

TEST(DeepCompactionTest, MergedSampleKeepsTheIdOfTheHigherCoverageContributor)
{
    std::vector<CompactionPixel> pixels(2);
    pixels[0].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.2f, 7.f));
    pixels[0].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.8f, 9.f));
    pixels[1].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.8f, 7.f));
    pixels[1].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.8f, 9.f));
    const DeepImagePtr src = makeRow(pixels);
    DeepCompaction::Settings settings = allOff();
    settings.mergeDistance = 0.1f;
    const DeepImagePtr dst = compact(settings, src);

    const U64 first = dst->getSampleTable().getOffset(0);
    const U64 second = dst->getSampleTable().getOffset(1);
    ASSERT_EQ(1u, dst->getSampleTable().getCount(0));
    ASSERT_EQ(1u, dst->getSampleTable().getCount(1));
    // 0.8 * (1 - 0.2) = 0.64 beats 0.2 behind; against an equal front alpha the front wins.
    EXPECT_EQ(9.f, channelOf(*dst, "primId")[first]);
    EXPECT_EQ(7.f, channelOf(*dst, "primId")[second]);
}

// Alphas 0.1, 0.2 and 0.3 show 0.1, 0.18 and 0.216 of the pixel: the third shows most, though less than the
// 0.28 the first two cover together.
TEST(DeepCompactionTest, AMergeOfThreeKeepsTheIdOfTheContributorThatShowsMost)
{
    std::vector<CompactionPixel> pixels(2);
    pixels[0].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.1f, 7.f));
    pixels[0].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.2f, 8.f));
    pixels[0].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.3f, 9.f));
    pixels[1].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.3f, 7.f));
    pixels[1].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.2f, 8.f));
    pixels[1].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.1f, 9.f));
    const DeepImagePtr src = makeRow(pixels);
    DeepCompaction::Settings settings = allOff();
    settings.mergeDistance = 0.1f;
    const DeepImagePtr dst = compact(settings, src);

    for (std::size_t p = 0; p < pixels.size(); ++p) {
        ASSERT_EQ(1u, dst->getSampleTable().getCount(p)) << "pixel " << p;
        EXPECT_NEAR(0.496f, channelOf(*dst, "A")[dst->getSampleTable().getOffset(p)], 1e-6f) << "pixel " << p;
    }
    EXPECT_EQ(9.f, channelOf(*dst, "primId")[dst->getSampleTable().getOffset(0)]);
    // 0.3 in front beats 0.14 and 0.056 behind it.
    EXPECT_EQ(7.f, channelOf(*dst, "primId")[dst->getSampleTable().getOffset(1)]);
}

TEST(DeepCompactionTest, TheBudgetKeepsTheIdOfTheContributorThatShowsMost)
{
    std::vector<CompactionPixel> pixels(1);
    pixels[0].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.1f, 7.f));
    pixels[0].push_back(sample(2.f, 0.f, 0.f, 0.f, 0.2f, 8.f));
    pixels[0].push_back(sample(3.f, 0.f, 0.f, 0.f, 0.3f, 9.f));
    const DeepImagePtr src = makeRow(pixels);
    DeepCompaction::Settings settings = allOff();
    settings.maxSamples = 1;
    const DeepImagePtr dst = compact(settings, src);

    ASSERT_EQ(1u, dst->getSampleTable().getCount(0));
    EXPECT_EQ(9.f, channelOf(*dst, "primId")[0]);
}

// Two samples of one object are one contributor: together they show 0.28, more than the 0.216 of the third.
TEST(DeepCompactionTest, SamplesOfOneIdShowAsOneContributor)
{
    std::vector<CompactionPixel> pixels(1);
    pixels[0].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.1f, 7.f));
    pixels[0].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.2f, 7.f));
    pixels[0].push_back(sample(1.f, 0.f, 0.f, 0.f, 0.3f, 9.f));
    const DeepImagePtr src = makeRow(pixels);
    DeepCompaction::Settings settings = allOff();
    settings.mergeDistance = 0.1f;
    const DeepImagePtr dst = compact(settings, src);

    ASSERT_EQ(1u, dst->getSampleTable().getCount(0));
    EXPECT_EQ(7.f, channelOf(*dst, "primId")[0]);
}

// The front sample is already a merge whose kept contributor shows 0.15 of its 0.5: the back one, showing
// 0.4 * 0.5 = 0.2, takes over, where a sample of 0.5 of one contributor would keep its id.
TEST(DeepCompactionTest, CallerSeededSharesDecideTheKeptId)
{
    const bool isId[2] = { false, true };
    const float alphas[2] = { 0.5f, 0.4f };
    const float ids[2] = { 7.f, 8.f };
    DeepCompaction::Settings settings = allOff();
    settings.mergeDistance = 0.1f;
    DeepTidyWorkspace work;

    for (int seeded = 0; seeded < 2; ++seeded) {
        DeepPixelScratch pixel;
        pixel.reset(2, 0);
        pixel.setSampleCount(2);
        for (int s = 0; s < 2; ++s) {
            pixel.z()[s] = 1.f;
            pixel.zback()[s] = 1.f;
            pixel.channel(0)[s] = alphas[s];
            pixel.channel(1)[s] = ids[s];
        }
        const float shares[2] = { 0.15f, 0.4f };

        ASSERT_EQ(1, DeepCompaction::compactSamples(settings, pixel.view(), isId, &work, seeded ? shares : nullptr));
        EXPECT_EQ(seeded ? 8.f : 7.f, pixel.channel(1)[0]) << "seeded " << seeded;
        EXPECT_NEAR(0.7f, pixel.channel(0)[0], 1e-6f);
    }
}

TEST(DeepCompactionTest, SameIdsComparesOnlyIdChannelsByBits)
{
    const bool isId[2] = { false, true };
    float front[2] = { 0.5f, 3.f };
    float back[2] = { 0.25f, 3.f };
    const float* frontChannels[2] = { &front[0], &front[1] };
    const float* backChannels[2] = { &back[0], &back[1] };

    EXPECT_TRUE(DeepCompaction::sameIds(frontChannels, 0, backChannels, 0, isId, 2));
    back[1] = 4.f;
    EXPECT_FALSE(DeepCompaction::sameIds(frontChannels, 0, backChannels, 0, isId, 2));

    const std::uint32_t nanBits = 0x7fc00001u;
    std::memcpy(&front[1], &nanBits, sizeof(float));
    std::memcpy(&back[1], &nanBits, sizeof(float));
    EXPECT_TRUE(DeepCompaction::sameIds(frontChannels, 0, backChannels, 0, isId, 2));
}

TEST(DeepCompactionTest, PixelWithNoSamplesStaysEmpty)
{
    std::vector<CompactionPixel> pixels(2);
    pixels[1].push_back(sample(1.f, 0.1f, 0.f, 0.f, 0.2f));
    const DeepImagePtr src = makeRow(pixels);
    const DeepImagePtr dst = compact(DeepCompaction::Settings(), src);

    EXPECT_EQ(0u, dst->getSampleTable().getCount(0));
    EXPECT_EQ(1u, dst->getSampleTable().getCount(1));
}

TEST(DeepCompactionTest, IdChannelNamesAreRecognisedByTheirLastComponent)
{
    EXPECT_TRUE(DeepCompaction::isIdChannelName("primId"));
    EXPECT_TRUE(DeepCompaction::isIdChannelName("cryptoObject.id"));
    EXPECT_FALSE(DeepCompaction::isIdChannelName("R"));
    EXPECT_FALSE(DeepCompaction::isIdChannelName("diffuse.G"));
}
