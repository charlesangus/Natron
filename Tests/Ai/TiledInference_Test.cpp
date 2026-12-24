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

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Ai/InferenceSession.h"
#include "Engine/Ai/Tensor.h"
#include "Engine/Ai/TiledInference.h"
#include "Engine/RectI.h"
#include "Tests/Ai/AiTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

typedef std::vector<std::vector<int64_t>> Shapes;

// The source image: a distinct value per pixel and channel, defined over the whole plane.
float
sourceValue(int c,
            int x,
            int y)
{
    return (float)(((x * 31 + y * 17 + c * 7) % 1009 + 1009) % 1009) * 0.01f - 3.f + (float)c;
}

AiTilePack
packSource(int channels)
{
    return [channels](const RectI& rect, Tensor& tile) {
        ASSERT_EQ((std::vector<int64_t> { 1, channels, rect.height(), rect.width() }), tile.shape());
        for (int c = 0; c < channels; ++c) {
            for (int row = 0; row < rect.height(); ++row) {
                for (int col = 0; col < rect.width(); ++col) {
                    tile.at(0, c, row, col) = sourceValue(c, rect.x1 + col, rect.y2 - 1 - row);
                }
            }
        }
    };
}

struct Unpacked {
    int calls = 0;
    RectI outRoI;
    Tensor result;
};

AiTileUnpack
keep(Unpacked* into)
{
    return [into](const RectI& outRoI, const Tensor& result) {
        ++into->calls;
        into->outRoI = outRoI;
        into->result = result;
    };
}

// Every output pixel equals the source pixel it covers, at `scale` output pixels per input pixel.
void
expectSourceAt(const RectI& roi,
               int scale,
               const Unpacked& unpacked)
{
    ASSERT_EQ(1, unpacked.calls);
    EXPECT_EQ(RectI(roi.x1 * scale, roi.y1 * scale, roi.x2 * scale, roi.y2 * scale), unpacked.outRoI);
    const std::vector<int64_t> shape { 1, 3, (int64_t)roi.height() * scale, (int64_t)roi.width() * scale };
    ASSERT_EQ(shape, unpacked.result.shape());
    for (int c = 0; c < 3; ++c) {
        for (int64_t row = 0; row < shape[2]; ++row) {
            for (int64_t col = 0; col < shape[3]; ++col) {
                const float expected = sourceValue(c, roi.x1 + (int)(col / scale), roi.y2 - 1 - (int)(row / scale));
                ASSERT_EQ(expected, unpacked.result.at(0, c, row, col)) << "channel " << c << " row " << row << " column " << col;
            }
        }
    }
}

// Records the input shape of every run, and fails the run with `failure` when it says so.
class ShapeRecorder {
public:
    std::function<std::string(const Shapes&)> failure;

    InferenceSession::FailureInjector injector()
    {
        return [this](const InferenceSession&, const Shapes& shapes) {
            std::lock_guard<std::mutex> lock(_mutex);
            _shapes.push_back(shapes.at(0));

            return failure ? failure(shapes) : std::string();
        };
    }

    Shapes shapes()
    {
        std::lock_guard<std::mutex> lock(_mutex);

        return _shapes;
    }

private:
    std::mutex _mutex;
    Shapes _shapes;
};

const char* const kOutOfMemory = "CUDA failure 2: out of memory";

std::shared_ptr<InferenceSession>
openCpu(const char* model)
{
    return InferenceSession::open(AiTest::modelPath(model), AiTest::cpuOptions(), AiTest::openVinoBackend());
}

class AiTiledInference
    : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(AiTest::openVinoBackend()->available()) << AiTest::openVinoBackend()->unavailableReason();
    }
};

} // namespace

TEST(AiTileStarts, TilesCoverTheLengthWithTheOverlap)
{
    EXPECT_EQ(std::vector<int> { 0 }, tileStarts(100, 256, 32));
    EXPECT_EQ(std::vector<int> { 0 }, tileStarts(256, 256, 32));

    for (int length : { 257, 700, 1000, 1023 }) {
        const std::vector<int> starts = tileStarts(length, 256, 32);
        ASSERT_GE(starts.size(), 2u) << "length " << length;
        EXPECT_EQ(0, starts.front());
        EXPECT_EQ(length - 256, starts.back());
        for (std::size_t i = 1; i < starts.size(); ++i) {
            EXPECT_GT(starts[i], starts[i - 1]) << "length " << length;
            EXPECT_LE(starts[i] - starts[i - 1], 256 - 32) << "length " << length;
        }
    }
}

TEST_F(AiTiledInference, IdentityOverAnOddSized1000x700ImageReproducesTheInput)
{
    const RectI roi(-13, 21, 987, 721);
    AiTileSpec spec;
    spec.tile = 256;
    spec.overlap = 32;
    Unpacked unpacked;

    const AiTiledRunInfo info = runTiled(openCpu("identity.onnx"), roi, spec, packSource(3), keep(&unpacked));

    EXPECT_EQ(256, info.tile);
    EXPECT_EQ((int)(tileStarts(1000, 256, 32).size() * tileStarts(700, 256, 32).size()), info.tiles);
    EXPECT_GT(info.tiles, 1);
    EXPECT_FALSE(info.halved);
    EXPECT_FALSE(info.cpuFallback);
    expectSourceAt(roi, 1, unpacked);
}

TEST_F(AiTiledInference, ReflectionPaddingToAMultipleIsCroppedOff)
{
    const RectI roi(5, 3, 306, 206);
    AiTileSpec spec;
    spec.tile = 250;
    spec.overlap = 32;
    spec.multipleOf = 16;
    ShapeRecorder recorder;
    AiTest::InjectorGuard guard(recorder.injector());
    Unpacked unpacked;

    runTiled(openCpu("identity.onnx"), roi, spec, packSource(3), keep(&unpacked));

    const Shapes shapes = recorder.shapes();
    ASSERT_FALSE(shapes.empty());
    for (const std::vector<int64_t>& shape : shapes) {
        EXPECT_EQ(0, shape[2] % 16) << Tensor::shapeString(shape);
        EXPECT_EQ(0, shape[3] % 16) << Tensor::shapeString(shape);
    }
    expectSourceAt(roi, 1, unpacked);
}

TEST_F(AiTiledInference, NearestUpscaleGivesTheExactDoubledImage)
{
    const RectI roi(-7, 11, 294, 214);
    AiTileSpec spec;
    spec.tile = 128;
    spec.overlap = 16;
    spec.scale = 2;
    Unpacked unpacked;

    const AiTiledRunInfo info = runTiled(openCpu("upscale2-nearest.onnx"), roi, spec, packSource(3), keep(&unpacked));

    EXPECT_GT(info.tiles, 1);
    expectSourceAt(roi, 2, unpacked);
}

TEST_F(AiTiledInference, AFixedSizeModelGetsTilesOfItsSize)
{
    const RectI roi(0, 0, 150, 50);
    AiTileSpec spec;
    spec.tile = 512;
    spec.overlap = 8;
    ShapeRecorder recorder;
    AiTest::InjectorGuard guard(recorder.injector());
    Unpacked unpacked;

    const AiTiledRunInfo info = runTiled(openCpu("identity-64.onnx"), roi, spec, packSource(3), keep(&unpacked));

    EXPECT_EQ((int)tileStarts(150, 64, 8).size(), info.tiles);
    const Shapes shapes = recorder.shapes();
    ASSERT_EQ((std::size_t)info.tiles, shapes.size());
    for (const std::vector<int64_t>& shape : shapes) {
        EXPECT_EQ((std::vector<int64_t> { 1, 3, 64, 64 }), shape);
    }
    expectSourceAt(roi, 1, unpacked);
}

TEST_F(AiTiledInference, OutOfMemoryHalvesTheTileOnce)
{
    const RectI roi(0, 0, 1000, 700);
    AiTileSpec spec;
    spec.tile = 512;
    spec.overlap = 32;
    ShapeRecorder recorder;
    recorder.failure = [](const Shapes& shapes) {
        return ((shapes[0][2] > 256) || (shapes[0][3] > 256)) ? std::string(kOutOfMemory) : std::string();
    };
    AiTest::InjectorGuard guard(recorder.injector());
    Unpacked unpacked;

    const AiTiledRunInfo info = runTiled(openCpu("identity.onnx"), roi, spec, packSource(3), keep(&unpacked));

    EXPECT_TRUE(info.halved);
    EXPECT_FALSE(info.cpuFallback);
    EXPECT_EQ(256, info.tile);
    EXPECT_EQ((int)(tileStarts(1000, 256, 32).size() * tileStarts(700, 256, 32).size()), info.tiles);
    const Shapes shapes = recorder.shapes();
    ASSERT_FALSE(shapes.empty());
    EXPECT_EQ((std::vector<int64_t> { 1, 3, 512, 512 }), shapes.front());
    expectSourceAt(roi, 1, unpacked);
}

TEST_F(AiTiledInference, OutOfMemoryAfterHalvingOnTheCpuPropagates)
{
    const RectI roi(0, 0, 1000, 700);
    AiTileSpec spec;
    spec.tile = 512;
    spec.overlap = 32;
    ShapeRecorder recorder;
    recorder.failure = [](const Shapes&) {
        return std::string(kOutOfMemory);
    };
    AiTest::InjectorGuard guard(recorder.injector());
    Unpacked unpacked;

    EXPECT_THROW(runTiled(openCpu("identity.onnx"), roi, spec, packSource(3), keep(&unpacked)), AiOutOfMemory);

    // One run at the full tile, one at half, and no third attempt: the session is already on the CPU.
    const Shapes shapes = recorder.shapes();
    ASSERT_EQ(2u, shapes.size());
    EXPECT_EQ((std::vector<int64_t> { 1, 3, 512, 512 }), shapes[0]);
    EXPECT_EQ((std::vector<int64_t> { 1, 3, 256, 256 }), shapes[1]);
    EXPECT_EQ(0, unpacked.calls);
}

TEST_F(AiTiledInference, AFixedSizeModelOutOfMemoryIsNotHalved)
{
    AiTileSpec spec;
    spec.tile = 512;
    spec.overlap = 8;
    ShapeRecorder recorder;
    recorder.failure = [](const Shapes&) {
        return std::string(kOutOfMemory);
    };
    AiTest::InjectorGuard guard(recorder.injector());
    Unpacked unpacked;

    EXPECT_THROW(runTiled(openCpu("identity-64.onnx"), RectI(0, 0, 200, 200), spec, packSource(3), keep(&unpacked)), AiOutOfMemory);
    EXPECT_EQ(1u, recorder.shapes().size());
    EXPECT_EQ(0, unpacked.calls);
}

TEST_F(AiTiledInference, AnAbortMidwayNeverUnpacks)
{
    const RectI roi(0, 0, 1000, 700);
    AiTileSpec spec;
    spec.tile = 256;
    spec.overlap = 32;
    std::atomic<int> packed(0);
    const AiTilePack pack = [&packed, inner = packSource(3)](const RectI& rect, Tensor& tile) {
        inner(rect, tile);
        ++packed;
    };
    Unpacked unpacked;

    EXPECT_THROW(runTiled(openCpu("identity.onnx"), roi, spec, pack, keep(&unpacked), [&packed]() { return packed >= 3; }), AiAborted);
    EXPECT_EQ(3, packed.load());
    EXPECT_EQ(0, unpacked.calls);
}

TEST_F(AiTiledInference, AnAbortDuringTheFinalFastRunNeverUnpacks)
{
    const RectI roi(0, 0, 1000, 700);
    AiTileSpec spec;
    spec.tile = 256;
    spec.overlap = 32;
    const int tiles = (int)(tileStarts(roi.width(), spec.tile, spec.overlap).size() * tileStarts(roi.height(), spec.tile, spec.overlap).size());
    std::atomic<int> runs(0);
    std::atomic<bool> abort(false);
    // The abort fires as the last tile's run starts, after every earlier abort check has passed.
    AiTest::InjectorGuard guard([&](const InferenceSession&, const Shapes&) {
        if (++runs == tiles) {
            abort = true;
        }

        return std::string();
    });
    Unpacked unpacked;

    EXPECT_THROW(runTiled(openCpu("identity.onnx"), roi, spec, packSource(3), keep(&unpacked), [&abort]() { return abort.load(); }), AiAborted);
    EXPECT_EQ(tiles, runs.load());
    EXPECT_EQ(0, unpacked.calls);
}

TEST_F(AiTiledInference, AnEmptyRoIRunsNothing)
{
    Unpacked unpacked;
    const AiTiledRunInfo info = runTiled(openCpu("identity.onnx"), RectI(10, 10, 10, 40), AiTileSpec(), packSource(3), keep(&unpacked));

    EXPECT_EQ(0, info.tiles);
    EXPECT_EQ(0, unpacked.calls);
}

TEST_F(AiTiledInference, AnInvalidSpecOrModelIsAnError)
{
    Unpacked unpacked;
    AiTileSpec overlapTooLarge;
    overlapTooLarge.tile = 64;
    overlapTooLarge.overlap = 64;

    EXPECT_THROW(runTiled(openCpu("identity.onnx"), RectI(0, 0, 100, 100), overlapTooLarge, packSource(3), keep(&unpacked)), AiError);
    EXPECT_THROW(runTiled(std::shared_ptr<InferenceSession>(), RectI(0, 0, 100, 100), AiTileSpec(), packSource(3), keep(&unpacked)), AiError);

    // The model takes three channels.
    AiTileSpec fourChannels;
    fourChannels.inChannels = 4;
    EXPECT_THROW(runTiled(openCpu("identity.onnx"), RectI(0, 0, 100, 100), fourChannels, packSource(4), keep(&unpacked)), AiError);

    // The identity returns three channels at scale 1, not the doubled image the spec expects.
    AiTileSpec wrongScale;
    wrongScale.scale = 2;
    EXPECT_THROW(runTiled(openCpu("identity.onnx"), RectI(0, 0, 100, 100), wrongScale, packSource(3), keep(&unpacked)), AiError);
    EXPECT_EQ(0, unpacked.calls);
}

TEST(AiReflectInto, MirrorsWithoutRepeatingTheEdgePixel)
{
    EXPECT_EQ(10, aiReflectInto(10, 10, 15));
    EXPECT_EQ(14, aiReflectInto(14, 10, 15));
    EXPECT_EQ(11, aiReflectInto(9, 10, 15));
    EXPECT_EQ(12, aiReflectInto(8, 10, 15));
    EXPECT_EQ(13, aiReflectInto(15, 10, 15));
    EXPECT_EQ(12, aiReflectInto(16, 10, 15));
    // Past a whole period of the range, the mirroring repeats.
    EXPECT_EQ(11, aiReflectInto(1, 10, 15));
    EXPECT_EQ(13, aiReflectInto(23, 10, 15));
    EXPECT_EQ(-3, aiReflectInto(-50, -3, -2));
}

TEST(AiReadReflectedRow, ReadsOnlyInsideTheFrameAndMirrorsTheRest)
{
    const RectI frame(0, 0, 5, 4);
    std::vector<RectI> reads;
    const AiRowReader reader = [&](int x, int y, int n, float* dst) {
        reads.push_back(RectI(x, y, x + n, y + 1));
        for (int i = 0; i < n; ++i) {
            dst[2 * i] = (float)(x + i);
            dst[2 * i + 1] = (float)y;
        }
    };

    std::vector<float> row(9 * 2, -1.f);
    aiReadReflectedRow(frame, -2, -1, 9, 2, reader, row.data());
    const int expectedX[9] = { 2, 1, 0, 1, 2, 3, 4, 3, 2 };
    for (int i = 0; i < 9; ++i) {
        EXPECT_EQ((float)expectedX[i], row[2 * i]) << "pixel " << i;
        EXPECT_EQ(1.f, row[2 * i + 1]) << "pixel " << i;
    }

    aiReadReflectedRow(frame, 1, 4, 3, 2, reader, row.data());
    EXPECT_EQ(1.f, row[0]);
    EXPECT_EQ(3.f, row[4]);
    EXPECT_EQ(2.f, row[1]);

    for (const RectI& read : reads) {
        EXPECT_TRUE((read.x1 >= frame.x1) && (read.x2 <= frame.x2) && (read.y1 >= frame.y1) && (read.y2 <= frame.y2))
            << read.x1 << "," << read.y1 << " to " << read.x2 << "," << read.y2;
    }
}

TEST_F(AiTiledInference, TilesPastTheFrameEdgeCarryTheMirroredFrame)
{
    // A 3x3 mean with zero padding over a constant frame: only the model's own padding can move a
    // pixel off the constant, and that happens at a tile's edge. Inside the frame, where tiles
    // meet, the darkened edge of one tile still has a blend weight under 0.003, hence the tolerance.
    const float seam = 2e-3f;
    const RectI frame(-20, 10, 280, 210);
    AiTileSpec spec;
    spec.tile = 128;
    spec.overlap = 16;
    const AiTilePack packFrame = [&](const RectI& rect, Tensor& tile) {
        const AiRowReader constant = [](int, int, int n, float* dst) {
            std::fill(dst, dst + (std::size_t)n * 3, 0.75f);
        };
        std::vector<float> rgb((std::size_t)rect.width() * 3);
        for (int row = 0; row < rect.height(); ++row) {
            aiReadReflectedRow(frame, rect.x1, rect.y2 - 1 - row, rect.width(), 3, constant, rgb.data());
            for (int c = 0; c < 3; ++c) {
                for (int col = 0; col < rect.width(); ++col) {
                    tile.at(0, c, row, col) = rgb[(std::size_t)col * 3 + c];
                }
            }
        }
    };

    Unpacked clipped;
    runTiled(openCpu("box-blur3.onnx"), frame, spec, packFrame, keep(&clipped));
    ASSERT_EQ(1, clipped.calls);
    EXPECT_NEAR(0.75f * 4.f / 9.f, clipped.result.at(0, 0, 0, 0), 1e-5f) << "the fixture does not darken a clipped corner";

    const RectI grown(frame.x1 - spec.overlap, frame.y1 - spec.overlap, frame.x2 + spec.overlap, frame.y2 + spec.overlap);
    Unpacked mirrored;
    const AiTiledRunInfo info = runTiled(openCpu("box-blur3.onnx"), grown, spec, packFrame, keep(&mirrored));
    EXPECT_GT(info.tiles, 1);
    ASSERT_EQ(1, mirrored.calls);
    ASSERT_EQ(grown, mirrored.outRoI);
    for (int c = 0; c < 3; ++c) {
        for (int y = frame.y1; y < frame.y2; ++y) {
            for (int x = frame.x1; x < frame.x2; ++x) {
                ASSERT_NEAR(0.75f, mirrored.result.at(0, c, grown.y2 - 1 - y, x - grown.x1), seam) << "channel " << c << " at " << x << "," << y;
            }
        }
    }
}

namespace {

// Hard edges and a slope across every axis, in [0, 1], defined over the whole plane.
float
edgyValue(int c,
          int x,
          int y)
{
    const float checker = (((x / 5) + (y / 3) + c) % 2 == 0) ? 0.25f : -0.25f;

    return 0.5f + 0.25f * (float)std::sin(0.7 * x + 0.3 * y + c) + checker;
}

AiTilePack
packMirroredFrame(const RectI& frame)
{
    return [frame](const RectI& rect, Tensor& tile) {
        const AiRowReader edgy = [](int x, int y, int n, float* dst) {
            for (int i = 0; i < n; ++i) {
                for (int c = 0; c < 3; ++c) {
                    dst[(std::size_t)i * 3 + c] = edgyValue(c, x + i, y);
                }
            }
        };
        std::vector<float> rgb((std::size_t)rect.width() * 3);
        for (int row = 0; row < rect.height(); ++row) {
            aiReadReflectedRow(frame, rect.x1, rect.y2 - 1 - row, rect.width(), 3, edgy, rgb.data());
            for (int c = 0; c < 3; ++c) {
                for (int col = 0; col < rect.width(); ++col) {
                    tile.at(0, c, row, col) = rgb[(std::size_t)col * 3 + c];
                }
            }
        }
    };
}

// The blurred upscalers' output at output pixel (x, y) over the mirrored frame, as one tile with
// context all round would give it.
float
blurredUpscaleOf(const RectI& frame,
                 int scale,
                 int c,
                 int x,
                 int y)
{
    const int sx = x >= 0 ? x / scale : -((-x + scale - 1) / scale);
    const int sy = y >= 0 ? y / scale : -((-y + scale - 1) / scale);
    float sum = 0.f;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            sum += edgyValue(c, aiReflectInto(sx + dx, frame.x1, frame.x2), aiReflectInto(sy + dy, frame.y1, frame.y2));
        }
    }

    return sum / 9.f;
}

// Where tiles meet, the model's zero padding at a tile's edge falls under a raised-cosine weight
// below about 0.01, hence the tolerance. Pixels at roi's own edge, which no tile carries context
// past, are left out.
void
expectBlurredUpscale(const char* model,
                     int scale,
                     const RectI& frame,
                     const RectI& roi,
                     const AiTileSpec& spec,
                     int expectedTiles)
{
    SCOPED_TRACE(std::string(model) + " frame " + std::to_string(frame.x1) + "," + std::to_string(frame.y1) + " to " + std::to_string(frame.x2) + "," + std::to_string(frame.y2) + ", tile " + std::to_string(spec.tile));
    const float tolerance = 5e-3f;
    Unpacked unpacked;

    const AiTiledRunInfo info = runTiled(openCpu(model), roi, spec, packMirroredFrame(frame), keep(&unpacked));

    EXPECT_EQ(expectedTiles, info.tiles);
    ASSERT_EQ(1, unpacked.calls);
    const RectI outRoI(roi.x1 * scale, roi.y1 * scale, roi.x2 * scale, roi.y2 * scale);
    ASSERT_EQ(outRoI, unpacked.outRoI);
    ASSERT_EQ((std::vector<int64_t> { 1, 3, (int64_t)outRoI.height(), (int64_t)outRoI.width() }), unpacked.result.shape());
    const RectI checked(std::max(frame.x1, roi.x1 + 1) * scale, std::max(frame.y1, roi.y1 + 1) * scale,
                        std::min(frame.x2, roi.x2 - 1) * scale, std::min(frame.y2, roi.y2 - 1) * scale);
    ASSERT_FALSE(checked.isNull());
    for (int c = 0; c < 3; ++c) {
        for (int y = checked.y1; y < checked.y2; ++y) {
            for (int x = checked.x1; x < checked.x2; ++x) {
                const float got = unpacked.result.at(0, c, outRoI.y2 - 1 - y, x - outRoI.x1);
                ASSERT_NEAR(blurredUpscaleOf(frame, scale, c, x, y), got, tolerance) << "channel " << c << " at " << x << "," << y;
            }
        }
    }
}

const char*
blurredUpscaler(int scale)
{
    return scale == 2 ? "upscale2-blur3.onnx" : "upscale4-blur3.onnx";
}

AiTileSpec
upscaleSpec(int scale,
            int tile)
{
    AiTileSpec spec;
    spec.tile = tile;
    spec.overlap = 16;
    spec.scale = scale;

    return spec;
}

RectI
grownBy(const RectI& rect,
        int by)
{
    return RectI(rect.x1 - by, rect.y1 - by, rect.x2 + by, rect.y2 + by);
}

} // namespace

TEST_F(AiTiledInference, UpscaledTilesPastTheFrameEdgeMatchOneTileOverTheMirroredFrame)
{
    const RectI frame(-5, 3, 75, 53);
    for (int scale : { 2, 4 }) {
        const AiTileSpec spec = upscaleSpec(scale, 48);
        const RectI roi = grownBy(frame, spec.overlap);
        const int tiles = (int)(tileStarts(roi.width(), 48, 16).size() * tileStarts(roi.height(), 48, 16).size());
        ASSERT_GT(tiles, 4);
        expectBlurredUpscale(blurredUpscaler(scale), scale, frame, roi, spec, tiles);
    }
}

TEST_F(AiTiledInference, UpscaledTilesInsideTheFrameMatchOneTileOverTheFrame)
{
    const RectI frame(-60, -50, 140, 120);
    const RectI roi(-40, -30, 100, 80);
    for (int scale : { 2, 4 }) {
        const AiTileSpec spec = upscaleSpec(scale, 48);
        const int tiles = (int)(tileStarts(roi.width(), 48, 16).size() * tileStarts(roi.height(), 48, 16).size());
        ASSERT_GT(tiles, 4);
        expectBlurredUpscale(blurredUpscaler(scale), scale, frame, roi, spec, tiles);
    }
}

TEST_F(AiTiledInference, AFrameSmallerThanATileUpscalesInOneMirroredTile)
{
    const RectI frame(0, 0, 20, 14);
    for (int scale : { 2, 4 }) {
        const AiTileSpec spec = upscaleSpec(scale, 64);
        expectBlurredUpscale(blurredUpscaler(scale), scale, frame, grownBy(frame, spec.overlap), spec, 1);
    }
}

TEST_F(AiTiledInference, AFixedSizeUpscalerCropsItsPaddedTilesAtTheScale)
{
    const AiTileSpec spec = upscaleSpec(2, 512);
    const RectI wide(0, 0, 100, 40);
    const RectI wideRoI = grownBy(wide, spec.overlap);
    const int tiles = (int)(tileStarts(wideRoI.width(), 64, 16).size() * tileStarts(wideRoI.height(), 64, 16).size());
    ASSERT_GT(tiles, 2);
    expectBlurredUpscale("upscale2-blur3-64.onnx", 2, wide, wideRoI, spec, tiles);

    const RectI small(0, 0, 20, 14);
    expectBlurredUpscale("upscale2-blur3-64.onnx", 2, small, grownBy(small, spec.overlap), spec, 1);
}
