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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Filter/BokehFft.h"
#include "Engine/Nodes/Filter/BokehKernel.h"
#include "Engine/Nodes/Filter/LensAberration.h"

NATRON_NAMESPACE_USING

namespace {

struct FftPlane {
    int width = 0;
    int height = 0;
    std::vector<float> values;
};

// Values in 0.1 .. 1 with a few NaNs and infinities, which both gathers read as 0.
FftPlane
noisePlane(int width,
           int height,
           uint32_t seed)
{
    FftPlane plane;
    plane.width = width;
    plane.height = height;
    plane.values.resize((std::size_t)width * (std::size_t)height);
    uint32_t state = seed;
    for (float& v : plane.values) {
        state = state * 1664525u + 1013904223u;
        v = 0.1f + 0.9f * (float)(state >> 8) / (float)(1u << 24);
    }
    if (plane.values.size() > 40) {
        plane.values[17] = std::numeric_limits<float>::quiet_NaN();
        plane.values[plane.values.size() / 2] = std::numeric_limits<float>::infinity();
        plane.values[plane.values.size() - 3] = -std::numeric_limits<float>::infinity();
    }

    return plane;
}

struct FftDense {
    int haloX = 0;
    int haloY = 0;
    std::vector<float> weights;

    float& at(int dx,
              int dy)
    {
        return weights[(std::size_t)(dy + haloY) * (std::size_t)(2 * haloX + 1) + (std::size_t)(dx + haloX)];
    }

    std::vector<BokehRun> runs() const
    {
        std::vector<BokehRun> out;
        const int w = 2 * haloX + 1;
        for (int r = 0; r < 2 * haloY + 1; ++r) {
            int x = 0;
            while (x < w) {
                const float weight = weights[(std::size_t)r * (std::size_t)w + (std::size_t)x];
                if (weight == 0.f) {
                    ++x;
                    continue;
                }
                int end = x + 1;
                while ((end < w) && (weights[(std::size_t)r * (std::size_t)w + (std::size_t)end] == weight)) {
                    ++end;
                }
                BokehRun run;
                run.dy = r - haloY;
                run.dx0 = x - haloX;
                run.length = end - x;
                run.weight = weight;
                out.push_back(run);
                x = end;
            }
        }

        return out;
    }
};

FftDense
denseOf(const BokehKernel& kernel)
{
    FftDense dense;
    dense.haloX = kernel.haloX();
    dense.haloY = kernel.haloY();
    dense.weights = kernel.weights();

    return dense;
}

// Uneven weights with holes, none below a thousandth of the largest, so that every gathered value
// the reference rounds is well above the prefix sums' rounding.
FftDense
asymmetricKernel(int haloX,
                 int haloY,
                 uint32_t seed)
{
    FftDense dense;
    dense.haloX = haloX;
    dense.haloY = haloY;
    dense.weights.assign((std::size_t)(2 * haloX + 1) * (std::size_t)(2 * haloY + 1), 0.f);
    uint32_t state = seed;
    for (float& w : dense.weights) {
        state = state * 1664525u + 1013904223u;
        const uint32_t bits = state >> 8;
        if ((bits % 5u) != 0u) {
            w = 0.001f + (float)(bits % 1000u) / 1000.f;
        }
    }

    return dense;
}

// All of the light right of and above the centre, as a coma or cat-eye kernel puts it.
FftDense
offCentreKernel()
{
    FftDense dense = asymmetricKernel(6, 4, 99u);
    for (int dy = -dense.haloY; dy <= dense.haloY; ++dy) {
        for (int dx = -dense.haloX; dx <= dense.haloX; ++dx) {
            if ((dx < 2) || (dy < 1)) {
                dense.at(dx, dy) = 0.f;
            }
        }
    }

    return dense;
}

// bokehGatherRow() over out, rows bottom to top, each column x gathering as x - moveX would.
std::vector<float>
gatherReference(const FftPlane& plane,
                const std::vector<BokehRun>& runs,
                const RectI& out,
                EdgeMode edgeMode,
                int moveX = 0)
{
    const std::size_t stride = (std::size_t)plane.width + 1;
    std::vector<double> tables(stride * (std::size_t)plane.height);
    for (int y = 0; y < plane.height; ++y) {
        bokehPrefixRow(plane.values.data() + (std::size_t)y * (std::size_t)plane.width, plane.width, tables.data() + (std::size_t)y * stride);
    }
    const int w = out.width();
    std::vector<double> acc((std::size_t)w);
    std::vector<int> moves((std::size_t)w, moveX);
    std::vector<float> dst((std::size_t)w * (std::size_t)out.height());
    for (int y = out.y1; y < out.y2; ++y) {
        bokehGatherRow(tables.data(), plane.width, plane.height, runs, y, out.x1, out.x2, edgeMode, acc.data(), dst.data() + (std::size_t)(y - out.y1) * (std::size_t)w, moveX ? moves.data() : nullptr);
    }

    return dst;
}

std::vector<float>
fftGather(const FftPlane& plane,
          const FftDense& kernel,
          const RectI& out,
          EdgeMode edgeMode,
          BokehFftScratch* scratch)
{
    BokehFftKernel fft;
    fft.prepare(kernel.weights.data(), kernel.haloX, kernel.haloY, out.width(), out.height(), scratch);
    std::vector<float> dst((std::size_t)out.width() * (std::size_t)out.height(), -1.f);
    fft.convolve(plane.values.data(), plane.width, plane.height, (std::size_t)plane.width, out, edgeMode, scratch, dst.data(), (std::size_t)out.width());

    return dst;
}

// The largest difference over 1e-6 of the reference's magnitude; at most 1 where they match.
double
worstRelative(const std::vector<float>& got,
              const std::vector<float>& want)
{
    double worst = 0.;
    for (std::size_t k = 0; k < want.size(); ++k) {
        const double tolerance = 1e-6 * std::abs((double)want[k]) + 1e-12;
        worst = std::max(worst, std::abs((double)got[k] - (double)want[k]) / tolerance);
    }

    return worst;
}

class BokehFftMatch
    : public ::testing::TestWithParam<EdgeMode> {
};

} // anonymous namespace

// A kernel's offset (dx, dy) carries a source pixel's light to the pixel dx right and dy up of it.
TEST(BokehFft, AnOffsetMovesLightRightAndUp)
{
    FftPlane plane;
    plane.width = 32;
    plane.height = 24;
    plane.values.assign((std::size_t)plane.width * (std::size_t)plane.height, 0.f);
    plane.values[(std::size_t)8 * (std::size_t)plane.width + 10] = 1.f;
    FftDense kernel;
    kernel.haloX = 3;
    kernel.haloY = 3;
    kernel.weights.assign(49, 0.f);
    kernel.at(2, 1) = 1.f;

    BokehFftScratch scratch;
    const RectI out(0, 0, plane.width, plane.height);
    const std::vector<float> got = fftGather(plane, kernel, out, EdgeMode::Black, &scratch);
    for (int y = 0; y < plane.height; ++y) {
        for (int x = 0; x < plane.width; ++x) {
            const float want = ((x == 12) && (y == 9)) ? 1.f : 0.f;
            EXPECT_NEAR(want, got[(std::size_t)y * (std::size_t)plane.width + (std::size_t)x], 1e-9) << x << ", " << y;
        }
    }
    EXPECT_LE(worstRelative(got, gatherReference(plane, kernel.runs(), out, EdgeMode::Black)), 1.);
}

// Odd, uneven, off-centre and shaped kernels gather as their exact runs do, inside the plane, across
// its edges and wholly past them.
TEST_P(BokehFftMatch, MatchesTheRunGather)
{
    const EdgeMode edgeMode = GetParam();
    const FftPlane plane = noisePlane(53, 41, 7u);
    BokehShapeParams blades;
    blades.shape = BokehShape::Blades;
    blades.blades = 5;
    blades.rotation = 0.3;
    const std::vector<FftDense> kernels = {
        asymmetricKernel(0, 0, 1u),
        asymmetricKernel(4, 2, 3u),
        asymmetricKernel(1, 7, 5u),
        offCentreKernel(),
        denseOf(BokehKernel::shaped(BokehShapeParams(), 6.4, 4.2)),
        denseOf(BokehKernel::shaped(blades, 7.3, 7.3)),
    };
    const std::vector<RectI> blocks = {
        RectI(10, 9, 31, 26),
        RectI(-6, -4, 13, 9),
        RectI(44, 30, 60, 49),
        RectI(-20, 12, -3, 20),
        RectI(0, 0, 53, 41),
        RectI(25, 20, 26, 21),
    };
    BokehFftScratch scratch;
    for (std::size_t k = 0; k < kernels.size(); ++k) {
        const std::vector<BokehRun> runs = kernels[k].runs();
        for (const RectI& out : blocks) {
            const double worst = worstRelative(fftGather(plane, kernels[k], out, edgeMode, &scratch), gatherReference(plane, runs, out, edgeMode));
            EXPECT_LE(worst, 1.) << "kernel " << k << " block " << out.x1 << ", " << out.y1 << " .. " << out.x2 << ", " << out.y2;
        }
    }
}

INSTANTIATE_TEST_CASE_P(EdgeModes, BokehFftMatch, ::testing::Values(EdgeMode::Stretch, EdgeMode::Black));

// One prepared spectrum serves every plane of a block, and blocks of a size seen before build no
// plan and grow no buffer.
TEST(BokehFft, OneSpectrumServesEveryPlaneAndScratchIsReused)
{
    const FftPlane red = noisePlane(40, 30, 11u);
    const FftPlane alpha = noisePlane(40, 30, 12u);
    const FftDense kernel = asymmetricKernel(5, 3, 13u);
    const RectI out(4, 3, 33, 25);
    BokehFftScratch scratch;
    BokehFftKernel fft;
    fft.prepare(kernel.weights.data(), kernel.haloX, kernel.haloY, out.width(), out.height(), &scratch);
    EXPECT_GE(fft.transformWidth(), out.width() + 2 * kernel.haloX);
    EXPECT_GE(fft.transformHeight(), out.height() + 2 * kernel.haloY);
    const std::size_t plans = scratch.planCount();
    const std::size_t stride = (std::size_t)out.width();
    std::vector<float> dst(stride * (std::size_t)out.height());
    for (const FftPlane* plane : { &red, &alpha }) {
        fft.convolve(plane->values.data(), plane->width, plane->height, (std::size_t)plane->width, out, EdgeMode::Stretch, &scratch, dst.data(), stride);
        EXPECT_LE(worstRelative(dst, gatherReference(*plane, kernel.runs(), out, EdgeMode::Stretch)), 1.);
    }
    const std::size_t bytes = scratch.bufferBytes();

    const RectI moved(9, 1, 38, 23);
    BokehFftKernel other;
    other.prepare(asymmetricKernel(5, 3, 14u).weights.data(), 5, 3, moved.width(), moved.height(), &scratch);
    other.convolve(red.values.data(), red.width, red.height, (std::size_t)red.width, moved, EdgeMode::Black, &scratch, dst.data(), stride);
    EXPECT_EQ(plans, scratch.planCount());
    EXPECT_EQ(bytes, scratch.bufferBytes());
}

// The moved rect holds every pixel a blend reads: column x of blend moved by m pixels reads the
// unmoved gather at x - m, for every m within the centre's bounds.
TEST(BokehFft, TheMovedRectHoldsEveryMovedGather)
{
    const FftPlane plane = noisePlane(48, 36, 21u);
    const FftDense kernel = offCentreKernel();
    const std::vector<BokehRun> runs = kernel.runs();
    LensCellCentre centre;
    centre.loX = -3;
    centre.hiX = 2;
    centre.loY = -1;
    centre.hiY = 4;
    const RectI blend(12, 10, 30, 22);
    const RectI moved = bokehFftMovedRect(blend, centre);
    EXPECT_EQ(blend.x1 - 2, moved.x1);
    EXPECT_EQ(blend.x2 + 3, moved.x2);
    EXPECT_EQ(blend.y1 - 4, moved.y1);
    EXPECT_EQ(blend.y2 + 1, moved.y2);

    BokehFftScratch scratch;
    const std::vector<float> fft = fftGather(plane, kernel, moved, EdgeMode::Stretch, &scratch);
    const std::size_t stride = (std::size_t)moved.width();
    for (int my = centre.loY; my <= centre.hiY; ++my) {
        for (int mx = centre.loX; mx <= centre.hiX; ++mx) {
            // A run gather's row y - my, with each column moved by mx, as lensBlendGatherRow() reads it.
            const RectI rows(blend.x1, blend.y1 - my, blend.x2, blend.y2 - my);
            const std::vector<float> want = gatherReference(plane, runs, rows, EdgeMode::Stretch, mx);
            std::vector<float> got(want.size());
            for (int y = blend.y1; y < blend.y2; ++y) {
                for (int x = blend.x1; x < blend.x2; ++x) {
                    const int ux = x - mx - moved.x1;
                    const int uy = y - my - moved.y1;
                    ASSERT_GE(ux, 0);
                    ASSERT_LT(ux, moved.width());
                    ASSERT_GE(uy, 0);
                    ASSERT_LT(uy, moved.height());
                    got[(std::size_t)(y - blend.y1) * (std::size_t)blend.width() + (std::size_t)(x - blend.x1)] = fft[(std::size_t)uy * stride + (std::size_t)ux];
                }
            }
            EXPECT_LE(worstRelative(got, want), 1.) << "move " << mx << ", " << my;
        }
    }
}
