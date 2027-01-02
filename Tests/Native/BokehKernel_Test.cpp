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
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Filter/BokehKernel.h"
#include "Engine/Nodes/Filter/LensAberration.h"
#include "Engine/Nodes/Filter/LensTable.h"
#include "Engine/Nodes/Filter/TracedLens.h"
#include "Engine/Optics/Glass.h"
#include "Engine/Optics/Prescription.h"

NATRON_NAMESPACE_USING

namespace {

double
kernelSum(const BokehKernel& kernel)
{
    double sum = 0.;

    for (float w : kernel.weights()) {
        sum += w;
    }

    return sum;
}

BokehShapeParams
blades(int count,
       double rotation,
       double roundness)
{
    BokehShapeParams p;

    p.shape = BokehShape::Blades;
    p.blades = count;
    p.rotation = rotation;
    p.roundness = roundness;

    return p;
}

// The direct gather of a width x height plane, 0 outside it, non-finite samples counting as 0.
std::vector<float>
directGather(const std::vector<float>& src,
             int width,
             int height,
             const BokehKernel& kernel)
{
    std::vector<float> out((std::size_t)width * height, 0.f);

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            double sum = 0.;
            for (int dy = -kernel.haloY(); dy <= kernel.haloY(); ++dy) {
                for (int dx = -kernel.haloX(); dx <= kernel.haloX(); ++dx) {
                    const int sx = x - dx;
                    const int sy = y - dy;
                    if ((sx < 0) || (sy < 0) || (sx >= width) || (sy >= height)) {
                        continue;
                    }
                    const float v = src[(std::size_t)sy * width + sx];
                    if (std::isfinite(v)) {
                        sum += (double)kernel.at(dx, dy) * v;
                    }
                }
            }
            out[(std::size_t)y * width + x] = (float)sum;
        }
    }

    return out;
}

// The gather of bokehPrefixRow() and bokehGatherRow() over the whole plane.
std::vector<float>
runGather(const std::vector<float>& src,
          int width,
          int height,
          const BokehKernel& kernel)
{
    const std::size_t stride = (std::size_t)width + 1;
    std::vector<double> tables(stride * height, 0.);
    for (int y = 0; y < height; ++y) {
        bokehPrefixRow(&src[(std::size_t)y * width], width, &tables[(std::size_t)y * stride]);
    }
    const std::vector<BokehRun> runs = kernel.runs();
    std::vector<double> acc((std::size_t)width);
    std::vector<float> out((std::size_t)width * height, 0.f);
    for (int y = 0; y < height; ++y) {
        bokehGatherRow(tables.data(), width, height, runs, y, 0, width, EdgeMode::Black, acc.data(), &out[(std::size_t)y * width]);
    }

    return out;
}

} // namespace

TEST(BokehKernel, ExtentAndIdentity)
{
    EXPECT_EQ(0, BokehKernel::extent(0.));
    EXPECT_EQ(0, BokehKernel::extent(0.49));
    EXPECT_EQ(0, BokehKernel::extent(0.5));
    EXPECT_EQ(1, BokehKernel::extent(1.));
    EXPECT_EQ(1, BokehKernel::extent(1.5));
    EXPECT_EQ(2, BokehKernel::extent(1.51));
    EXPECT_EQ(250, BokehKernel::extent(250.));
    EXPECT_EQ(0, BokehKernel::extent(std::numeric_limits<double>::quiet_NaN()));
    EXPECT_EQ(0, BokehKernel::extent(-3.));

    EXPECT_TRUE(BokehKernel::isIdentityRadius(0., 0.));
    EXPECT_TRUE(BokehKernel::isIdentityRadius(0.49, 0.2));
    EXPECT_FALSE(BokehKernel::isIdentityRadius(0.5, 0.));
    EXPECT_TRUE(BokehKernel::isIdentityRadius(std::numeric_limits<double>::infinity(), -1.));

    const BokehKernel tap = BokehKernel::shaped(BokehShapeParams(), 0.3, 0.3);
    EXPECT_TRUE(tap.isIdentity());
    EXPECT_EQ(1.f, tap.at(0, 0));
    EXPECT_EQ(0.f, tap.at(1, 0));
    EXPECT_TRUE(BokehKernel().isIdentity());
}

// Every kernel's weights sum to 1.
TEST(BokehKernel, EveryKernelSumsToOne)
{
    std::vector<BokehShapeParams> shapes;
    shapes.push_back(BokehShapeParams());
    for (int n : { 3, 5, 6, 8, 12 }) {
        for (double roundness : { 0., 0.3, 1. }) {
            shapes.push_back(blades(n, 17.5 * n, roundness));
        }
    }
    const double radii[][2] = { { 0.5, 0.5 }, { 0.75, 0.75 }, { 1., 1. }, { 2.5, 2.5 }, { 7.3, 7.3 }, { 40., 40. }, { 6., 2.5 }, { 0.6, 9. } };
    for (const BokehShapeParams& shape : shapes) {
        for (const auto& r : radii) {
            const BokehKernel kernel = BokehKernel::shaped(shape, r[0], r[1]);
            EXPECT_NEAR(1., kernelSum(kernel), 1e-5) << (int)shape.shape << " " << shape.blades << " " << shape.roundness << " radius " << r[0] << "x" << r[1];
            EXPECT_EQ(BokehKernel::extent(r[0]), kernel.haloX());
            EXPECT_EQ(BokehKernel::extent(r[1]), kernel.haloY());
        }
    }

    // A ring, a ramp and a non-square image.
    const int w = 9;
    const int h = 5;
    std::vector<float> image((std::size_t)w * h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            image[(std::size_t)y * w + x] = (float)(0.1 + 0.07 * x + 0.3 * (y % 2));
        }
    }
    for (double r : { 0.8, 3., 11.2, 30. }) {
        bool empty = true;
        const BokehKernel kernel = BokehKernel::fromImage(image.data(), w, h, r, r, &empty);
        EXPECT_FALSE(empty);
        EXPECT_FALSE(kernel.isIdentity()) << r;
        EXPECT_NEAR(1., kernelSum(kernel), 1e-5) << "image, radius " << r;
    }
}

// An n-blade aperture at roundness 1 is the disc, weight for weight.
TEST(BokehKernel, BladesAtRoundnessOneMatchTheDisc)
{
    for (double r : { 0.7, 1.5, 3.2, 9., 24.6 }) {
        const BokehKernel disc = BokehKernel::shaped(BokehShapeParams(), r, r * 0.8);
        for (int n : { 3, 5, 6, 9 }) {
            for (double rotation : { 0., 13., -90. }) {
                const BokehKernel round = BokehKernel::shaped(blades(n, rotation, 1.), r, r * 0.8);
                ASSERT_EQ(disc.haloX(), round.haloX());
                ASSERT_EQ(disc.haloY(), round.haloY());
                EXPECT_EQ(disc.weights(), round.weights()) << "radius " << r << ", " << n << " blades, rotation " << rotation;
            }
        }
    }
}

// The disc is symmetric, flat inside, and anti-aliased at its edge.
TEST(BokehKernel, DiscShape)
{
    const double r = 12.4;
    const BokehKernel disc = BokehKernel::shaped(BokehShapeParams(), r, r);
    const int h = disc.haloX();
    const float centre = disc.at(0, 0);
    for (int dy = -h; dy <= h; ++dy) {
        for (int dx = -h; dx <= h; ++dx) {
            const float w = disc.at(dx, dy);
            EXPECT_EQ(w, disc.at(-dx, dy));
            EXPECT_EQ(w, disc.at(dx, -dy));
            EXPECT_EQ(w, disc.at(dy, dx));
            EXPECT_LE(w, centre);
            const double nearest = std::hypot(std::max(0., std::fabs(dx) - 0.5), std::max(0., std::fabs(dy) - 0.5));
            const double farthest = std::hypot(std::fabs(dx) + 0.5, std::fabs(dy) + 0.5);
            if (farthest <= r) {
                EXPECT_EQ(centre, w) << dx << "," << dy;
            } else if (nearest >= r) {
                EXPECT_EQ(0.f, w) << dx << "," << dy;
            }
        }
    }
    // The edge pixel straddling the circle on the axis is partly covered.
    const int edge = (int)std::floor(r + 0.5);
    EXPECT_GT(disc.at(edge, 0), 0.f);
    EXPECT_LT(disc.at(edge, 0), centre);
}

// A hexagon with a corner up reaches the circle upwards but only its apothem sideways; rotated by
// 90 degrees, the other way round.
TEST(BokehKernel, BladesFollowRotation)
{
    const double r = 20.;
    // Beyond the apothem, r cos(30 deg) ~ 17.3, inside the circle.
    const int far = 19;
    const BokehKernel disc = BokehKernel::shaped(BokehShapeParams(), r, r);
    const BokehKernel hexagon = BokehKernel::shaped(blades(6, 0., 0.), r, r);
    const BokehKernel turned = BokehKernel::shaped(blades(6, 90., 0.), r, r);
    EXPECT_GT(disc.at(far, 0), 0.f);
    EXPECT_GT(disc.at(0, far), 0.f);
    EXPECT_GT(hexagon.at(0, far), 0.f);
    EXPECT_EQ(0.f, hexagon.at(far, 0));
    EXPECT_EQ(0.f, hexagon.at(-far, 0));
    EXPECT_GT(turned.at(far, 0), 0.f);
    EXPECT_EQ(0.f, turned.at(0, far));

    // Rounder blades cover more, so each weight inside the hexagon shrinks.
    const BokehKernel rounder = BokehKernel::shaped(blades(6, 0., 0.5), r, r);
    EXPECT_LT(rounder.at(0, 0), hexagon.at(0, 0));
    EXPECT_GT(rounder.at(far - 1, 0), 0.f);
}

// The runs hold every non-zero weight once, and merge the flat inside.
TEST(BokehKernel, RunsCoverTheWeights)
{
    for (const BokehShapeParams& shape : { BokehShapeParams(), blades(5, 10., 0.2) }) {
        const BokehKernel kernel = BokehKernel::shaped(shape, 15.3, 9.7);
        std::vector<float> rebuilt(kernel.weights().size(), 0.f);
        std::size_t nonZero = 0;
        for (float w : kernel.weights()) {
            nonZero += (w != 0.f) ? 1 : 0;
        }
        const std::vector<BokehRun> runs = kernel.runs();
        for (const BokehRun& run : runs) {
            ASSERT_GT(run.length, 0);
            ASSERT_NE(0.f, run.weight);
            for (int k = 0; k < run.length; ++k) {
                const int dx = run.dx0 + k;
                ASSERT_LE(-kernel.haloX(), dx);
                ASSERT_GE(kernel.haloX(), dx);
                const std::size_t i = (std::size_t)(run.dy + kernel.haloY()) * kernel.width() + (dx + kernel.haloX());
                EXPECT_EQ(0.f, rebuilt[i]);
                rebuilt[i] = run.weight;
            }
        }
        EXPECT_EQ(kernel.weights(), rebuilt);
        EXPECT_LT(runs.size(), nonZero / 2);
    }
}

// The image kernel stretches the longer side over the diameter, keeps the image's orientation, and
// reads negative and non-finite values as 0; an image summing to 0 is the single tap.
TEST(BokehKernel, ImageKernel)
{
    const double r = 10.;
    // Four wide, two high: the image spans [-r, r] x [-r/2, r/2].
    std::vector<float> flat(8, 1.f);
    const BokehKernel wide = BokehKernel::fromImage(flat.data(), 4, 2, r, r);
    EXPECT_NEAR(1., kernelSum(wide), 1e-5);
    for (int dy = -wide.haloY(); dy <= wide.haloY(); ++dy) {
        for (int dx = -wide.haloX(); dx <= wide.haloX(); ++dx) {
            if (std::abs(dy) >= 6) {
                EXPECT_EQ(0.f, wide.at(dx, dy)) << dx << "," << dy;
            }
            EXPECT_EQ(wide.at(dx, dy), wide.at(-dx, -dy));
        }
    }
    EXPECT_GT(wide.at(9, 0), 0.f);
    EXPECT_EQ(wide.at(0, 0), wide.at(9, 4));

    // Only the top-right quarter of a 2 x 2 image is lit: the kernel lies up and to the right.
    const float corner[4] = { 0.f, 0.f, 0.f, 3.f };
    const BokehKernel quarter = BokehKernel::fromImage(corner, 2, 2, r, r);
    double right = 0.;
    double up = 0.;
    for (int dy = -quarter.haloY(); dy <= quarter.haloY(); ++dy) {
        for (int dx = -quarter.haloX(); dx <= quarter.haloX(); ++dx) {
            const float w = quarter.at(dx, dy);
            if ((dx < 0) || (dy < 0)) {
                EXPECT_EQ(0.f, w) << dx << "," << dy;
            }
            right += (dx > 0) ? w : 0.;
            up += (dy > 0) ? w : 0.;
        }
    }
    EXPECT_GT(right, 0.9);
    EXPECT_GT(up, 0.9);

    // NaN, infinities and negatives read as 0.
    const float specials[4] = { std::numeric_limits<float>::quiet_NaN(), -std::numeric_limits<float>::infinity(), -2.f, 3.f };
    const BokehKernel cleaned = BokehKernel::fromImage(specials, 2, 2, r, r);
    EXPECT_EQ(quarter.weights(), cleaned.weights());
    const float inf[4] = { 0.f, 0.f, 0.f, std::numeric_limits<float>::infinity() };
    bool empty = false;
    EXPECT_TRUE(BokehKernel::fromImage(inf, 2, 2, r, r, &empty).isIdentity());
    EXPECT_TRUE(empty);

    // Black, empty and missing images are the single tap, and say so.
    const std::vector<float> black(16, 0.f);
    empty = false;
    EXPECT_TRUE(BokehKernel::fromImage(black.data(), 4, 4, r, r, &empty).isIdentity());
    EXPECT_TRUE(empty);
    empty = false;
    EXPECT_TRUE(BokehKernel::fromImage(nullptr, 0, 0, r, r, &empty).isIdentity());
    EXPECT_TRUE(empty);
    // An identity radius is not the image's fault.
    empty = true;
    EXPECT_TRUE(BokehKernel::fromImage(black.data(), 4, 4, 0.2, 0.2, &empty).isIdentity());
    EXPECT_FALSE(empty);
}

// The unboost undoes the boost to float rounding, and neither touches values at or below the
// threshold.
TEST(BokehKernel, UnboostUndoesBoost)
{
    for (float threshold : { 0.f, 0.5f, 1.f, 4.f }) {
        for (float gain : { 1.f, 1.5f, 2.f, 10.f, 1000.f }) {
            BokehHighlight h;
            h.threshold = threshold;
            h.gain = gain;
            EXPECT_EQ(gain != 1.f, h.isActive());
            for (float v : { -3.f, 0.f, 0.25f, 0.5f, 0.999f, 1.f, 1.001f, 2.f, 7.5f, 100.f, 65504.f }) {
                const float boosted = h.boost(v);
                const float back = h.unboost(boosted);
                if (v <= threshold) {
                    EXPECT_EQ(v, boosted);
                    EXPECT_EQ(v, back);
                } else {
                    EXPECT_GE(boosted, v);
                    EXPECT_NEAR(v, back, 1e-6 * std::fabs(v) + 1e-6 * gain * threshold) << "threshold " << threshold << ", gain " << gain;
                }
            }
        }
    }
}

// The run gather matches the direct convolution, spreads a single pixel into the kernel itself,
// and reads non-finite samples as 0.
TEST(BokehKernel, RunGatherMatchesDirect)
{
    const int width = 41;
    const int height = 33;
    std::vector<float> src((std::size_t)width * height);
    for (std::size_t i = 0; i < src.size(); ++i) {
        src[i] = (float)(std::sin(0.37 * (double)i) * 2. + 0.5);
    }
    src[(std::size_t)7 * width + 11] = std::numeric_limits<float>::quiet_NaN();
    src[(std::size_t)20 * width + 30] = std::numeric_limits<float>::infinity();
    for (const BokehShapeParams& shape : { BokehShapeParams(), blades(6, 15., 0.1) }) {
        const BokehKernel kernel = BokehKernel::shaped(shape, 6.3, 4.1);
        const std::vector<float> expected = directGather(src, width, height, kernel);
        const std::vector<float> actual = runGather(src, width, height, kernel);
        for (std::size_t i = 0; i < expected.size(); ++i) {
            ASSERT_TRUE(std::isfinite(actual[i])) << i;
            EXPECT_NEAR(expected[i], actual[i], 1e-5) << i;
        }
    }

    // A point at (20, 16) gives the kernel around it.
    std::vector<float> point((std::size_t)width * height, 0.f);
    point[(std::size_t)16 * width + 20] = 1.f;
    const BokehKernel kernel = BokehKernel::shaped(blades(5, 0., 0.), 9., 9.);
    const std::vector<float> spread = runGather(point, width, height, kernel);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            EXPECT_NEAR(kernel.at(x - 20, y - 16), spread[(std::size_t)y * width + x], 1e-7) << x << "," << y;
        }
    }

    // Columns x1 .. x2 of a row are those of the whole row.
    std::vector<double> tables((std::size_t)(width + 1) * height);
    for (int y = 0; y < height; ++y) {
        bokehPrefixRow(&src[(std::size_t)y * width], width, &tables[(std::size_t)y * (width + 1)]);
    }
    const std::vector<BokehRun> runs = kernel.runs();
    std::vector<double> acc((std::size_t)width);
    std::vector<float> whole((std::size_t)width);
    std::vector<float> part(10);
    bokehGatherRow(tables.data(), width, height, runs, 12, 0, width, EdgeMode::Black, acc.data(), whole.data());
    bokehGatherRow(tables.data(), width, height, runs, 12, 5, 15, EdgeMode::Black, acc.data(), part.data());
    for (int i = 0; i < 10; ++i) {
        EXPECT_EQ(whole[(std::size_t)(5 + i)], part[(std::size_t)i]);
    }
}

namespace {

BokehClip
clipAt(double offsetX,
       double offsetY,
       double radius)
{
    BokehClip clip;

    clip.offsetX = offsetX;
    clip.offsetY = offsetY;
    clip.radius = radius;

    return clip;
}

BokehShapeParams
clipped(BokehShapeParams shape,
        const BokehClip& clip)
{
    shape.clip = clip;

    return shape;
}

std::size_t
nonZeroTaps(const BokehKernel& kernel)
{
    std::size_t n = 0;

    for (float w : kernel.weights()) {
        n += (w != 0.f) ? 1 : 0;
    }

    return n;
}

float
maxWeight(const BokehKernel& kernel)
{
    float m = 0.f;

    for (float w : kernel.weights()) {
        m = std::max(m, w);
    }

    return m;
}

} // namespace

// A clip holding the whole shape, the default included, leaves every kernel as it was, bit for bit.
TEST(BokehKernel, ClipHoldingTheShapeChangesNothing)
{
    const BokehClip holding[] = { BokehClip(), clipAt(0., 0., 1.), clipAt(0., 0., 1.5), clipAt(0.2, -0.3, 2.) };
    for (const BokehShapeParams& shape : { BokehShapeParams(), blades(6, 10., 0.2), blades(5, 0., 1.) }) {
        for (double r : { 0.7, 3.4, 17.9 }) {
            const BokehKernel plain = BokehKernel::shaped(shape, r, r * 0.6);
            for (const BokehClip& clip : holding) {
                const BokehKernel kernel = BokehKernel::shaped(clipped(shape, clip), r, r * 0.6);
                ASSERT_EQ(plain.haloX(), kernel.haloX());
                ASSERT_EQ(plain.haloY(), kernel.haloY());
                EXPECT_EQ(plain.weights(), kernel.weights()) << "radius " << r << ", clip radius " << clip.radius;
            }
        }
    }

    // The 4 x 2 image spans the unit circle's width and reaches its corners at sqrt(1.25).
    const std::vector<float> image = { 1.f, 2.f, 3.f, 4.f, 4.f, 3.f, 2.f, 1.f };
    const BokehKernel plain = BokehKernel::fromImage(image.data(), 4, 2, 9., 9.);
    for (const BokehClip& clip : { BokehClip(), clipAt(0., 0., 1.2), clipAt(0.1, 0., 2.) }) {
        EXPECT_EQ(plain.weights(), BokehKernel::fromImage(image.data(), 4, 2, 9., 9., nullptr, clip).weights()) << clip.radius;
    }
}

// A clip offset along +x cuts a lens symmetric about the x axis out of the disc: the far left is
// gone, the right is kept, and the weights still sum to 1.
TEST(BokehKernel, ClipCutsALens)
{
    const double r = 15.3;
    const BokehKernel disc = BokehKernel::shaped(BokehShapeParams(), r, r);
    const BokehKernel lens = BokehKernel::shaped(clipped(BokehShapeParams(), clipAt(0.6, 0., 1.)), r, r);
    ASSERT_EQ(disc.haloX(), lens.haloX());
    ASSERT_EQ(disc.haloY(), lens.haloY());
    EXPECT_NEAR(1., kernelSum(lens), 1e-5);
    const int h = lens.haloX();
    for (int dy = -h; dy <= h; ++dy) {
        for (int dx = -h; dx <= h; ++dx) {
            EXPECT_EQ(lens.at(dx, dy), lens.at(dx, -dy)) << dx << "," << dy;
            if (disc.at(dx, dy) == 0.f) {
                EXPECT_EQ(0.f, lens.at(dx, dy)) << dx << "," << dy;
            }
        }
    }
    // At x = -0.5 r the clip, centred at 0.6 r, is 1.1 r away.
    EXPECT_GT(disc.at(-8, 0), 0.f);
    EXPECT_EQ(0.f, lens.at(-8, 0));
    EXPECT_GT(lens.at(14, 0), 0.f);
    // Within both, the weights are flat and larger than the disc's.
    EXPECT_EQ(lens.at(5, 0), lens.at(8, 3));
    EXPECT_GT(lens.at(5, 0), disc.at(5, 0));

    // The clip squeezes with the kernel: offset up, on an ellipse half as tall as it is wide.
    const BokehKernel oval = BokehKernel::shaped(clipped(BokehShapeParams(), clipAt(0., 0.5, 1.)), 20., 10.);
    EXPECT_EQ(0.f, oval.at(0, -9));
    EXPECT_GT(oval.at(0, 9), 0.f);
    EXPECT_GT(oval.at(0, -4), 0.f);
    for (int dy = -oval.haloY(); dy <= oval.haloY(); ++dy) {
        for (int dx = -oval.haloX(); dx <= oval.haloX(); ++dx) {
            EXPECT_EQ(oval.at(dx, dy), oval.at(-dx, dy)) << dx << "," << dy;
        }
    }
}

// The further the clip moves off the shape's centre, the less of the shape it leaves.
TEST(BokehKernel, ClipAreaShrinksWithOffset)
{
    for (const BokehShapeParams& shape : { BokehShapeParams(), blades(7, 20., 0.3) }) {
        std::size_t taps = std::numeric_limits<std::size_t>::max();
        float peak = 0.f;
        for (double offset : { 0., 0.15, 0.3, 0.5, 0.8, 1.2, 1.6 }) {
            // Along a diagonal, so neither axis is special.
            const double o = offset / std::sqrt(2.);
            const BokehKernel kernel = BokehKernel::shaped(clipped(shape, clipAt(o, -o, 1.)), 24., 24.);
            EXPECT_NEAR(1., kernelSum(kernel), 1e-5) << offset;
            EXPECT_LE(nonZeroTaps(kernel), taps) << offset;
            if (offset > 0.) {
                EXPECT_GT(maxWeight(kernel), peak) << offset;
            }
            taps = nonZeroTaps(kernel);
            peak = maxWeight(kernel);
        }
    }
}

// A clip that leaves nothing gives the unclipped kernel.
TEST(BokehKernel, EmptyClipFallsBackToTheShape)
{
    const BokehShapeParams shape = blades(6, 0., 0.25);
    const BokehKernel plain = BokehKernel::shaped(shape, 11., 7.);
    for (const BokehClip& clip : { clipAt(3., 0., 1.), clipAt(0., 0., 0.), clipAt(0.2, 0.2, -1.) }) {
        EXPECT_EQ(plain.weights(), BokehKernel::shaped(clipped(shape, clip), 11., 7.).weights()) << clip.offsetX << " " << clip.radius;
    }
    // A NaN anywhere reads as no clip.
    const double nan = std::numeric_limits<double>::quiet_NaN();
    EXPECT_EQ(plain.weights(), BokehKernel::shaped(clipped(shape, clipAt(nan, 0., 0.5)), 11., 7.).weights());
    EXPECT_EQ(plain.weights(), BokehKernel::shaped(clipped(shape, clipAt(0.5, 0., nan)), 11., 7.).weights());

    const std::vector<float> flat(16, 1.f);
    const BokehKernel image = BokehKernel::fromImage(flat.data(), 4, 4, 10., 10.);
    bool empty = true;
    EXPECT_EQ(image.weights(), BokehKernel::fromImage(flat.data(), 4, 4, 10., 10., &empty, clipAt(4., 0., 1.)).weights());
    EXPECT_FALSE(empty);
}

// An image kernel is clipped, then renormalised.
TEST(BokehKernel, ClipCutsTheImageKernel)
{
    const double r = 10.;
    const std::vector<float> flat(16, 1.f);
    const BokehKernel square = BokehKernel::fromImage(flat.data(), 4, 4, r, r);
    bool empty = true;
    const BokehKernel cut = BokehKernel::fromImage(flat.data(), 4, 4, r, r, &empty, clipAt(0.7, 0., 1.));
    EXPECT_FALSE(empty);
    EXPECT_NEAR(1., kernelSum(cut), 1e-5);
    for (int dy = -cut.haloY(); dy <= cut.haloY(); ++dy) {
        for (int dx = -cut.haloX(); dx <= cut.haloX(); ++dx) {
            EXPECT_FLOAT_EQ(cut.at(dx, dy), cut.at(dx, -dy)) << dx << "," << dy;
            if (square.at(dx, dy) == 0.f) {
                EXPECT_EQ(0.f, cut.at(dx, dy));
            }
        }
    }
    // x = -0.5 r is 1.2 r from the clip's centre; x = 0.9 r is 0.2 r from it.
    EXPECT_GT(square.at(-5, 0), 0.f);
    EXPECT_EQ(0.f, cut.at(-5, 0));
    EXPECT_GT(cut.at(9, 0), square.at(9, 0));
    EXPECT_FLOAT_EQ(cut.at(3, 0) / square.at(3, 0), cut.at(6, 2) / square.at(6, 2));
}

// Texture settings that leave the shape flat leave the kernel as it was, bit for bit.
TEST(BokehKernel, FlatTexturesChangeNothing)
{
    for (const BokehShapeParams& base : { BokehShapeParams(), blades(5, 33., 0.1) }) {
        BokehShapeParams flat = base;
        flat.innerSize = 0.35;
        flat.innerFeather = 0.;
        flat.innerBrightness = 1.;
        flat.catadioptric = false;
        flat.catadioptricSize = 0.6;
        flat.sphericalAberration = 0.;
        flat.filterShape = 1.;
        for (double r : { 0.8, 4.2, 21.5 }) {
            EXPECT_EQ(BokehKernel::shaped(base, r, r).weights(), BokehKernel::shaped(flat, r, r).weights()) << r;
        }
    }
    // A filter shape beyond the disc reads as the disc.
    BokehShapeParams beyond;
    beyond.filterShape = 3.;
    EXPECT_EQ(BokehKernel::shaped(BokehShapeParams(), 9., 9.).weights(), BokehKernel::shaped(beyond, 9., 9.).weights());
}

// Negative spherical aberration brightens the centre, positive the rim; both stay symmetric.
TEST(BokehKernel, SphericalAberrationProfile)
{
    const double r = 30.;
    for (double k : { -1., -0.4, 0.4, 1. }) {
        BokehShapeParams shape;
        shape.sphericalAberration = k;
        const BokehKernel kernel = BokehKernel::shaped(shape, r, r);
        EXPECT_NEAR(1., kernelSum(kernel), 1e-5) << k;
        for (int dx = 0; dx < 26; ++dx) {
            EXPECT_EQ(kernel.at(dx, 0), kernel.at(-dx, 0));
            EXPECT_EQ(kernel.at(dx, 0), kernel.at(0, dx));
            if (k < 0.) {
                EXPECT_GE(kernel.at(dx, 0), kernel.at(dx + 1, 0)) << k << " " << dx;
            } else {
                EXPECT_LE(kernel.at(dx, 0), kernel.at(dx + 1, 0)) << k << " " << dx;
            }
        }
        // 1 + k (2 rho^2 - 1) at the pixel centres inside.
        const double rho = 20. / r;
        const double expected = (1. + k * (2. * rho * rho - 1.)) / (1. - k);
        if (k < 1.) {
            EXPECT_NEAR(expected, kernel.at(20, 0) / kernel.at(0, 0), 1e-5) << k;
        } else {
            EXPECT_EQ(0.f, kernel.at(0, 0));
        }
    }
}

// The catadioptric hole leaves a ring: nothing inside the hole, flat between it and the rim.
TEST(BokehKernel, CatadioptricHole)
{
    const double r = 20.;
    for (const BokehShapeParams& base : { BokehShapeParams(), blades(6, 0., 0.) }) {
        BokehShapeParams shape = base;
        shape.catadioptric = true;
        shape.catadioptricSize = 0.4;
        const BokehKernel ring = BokehKernel::shaped(shape, r, r);
        EXPECT_NEAR(1., kernelSum(ring), 1e-5);
        EXPECT_EQ(0.f, ring.at(0, 0));
        EXPECT_EQ(0.f, ring.at(5, 3));
        EXPECT_EQ(0.f, ring.at(-7, 0));
        // The hole is round, in the hexagon too, and anti-aliased.
        EXPECT_EQ(ring.at(0, 12), ring.at(12, 0));
        EXPECT_EQ(ring.at(12, 0), ring.at(10, 9));
        EXPECT_GT(ring.at(8, 0), 0.f);
        EXPECT_LT(ring.at(8, 0), ring.at(12, 0));
        if (base.shape == BokehShape::Disc) {
            for (int dy = -ring.haloY(); dy <= ring.haloY(); ++dy) {
                for (int dx = -ring.haloX(); dx <= ring.haloX(); ++dx) {
                    EXPECT_EQ(ring.at(dx, dy), ring.at(-dx, dy)) << dx << "," << dy;
                    EXPECT_EQ(ring.at(dx, dy), ring.at(dy, dx)) << dx << "," << dy;
                }
            }
        }
    }

    // A hole as large as the shape leaves nothing, and the flat shape is used.
    BokehShapeParams whole;
    whole.catadioptric = true;
    whole.catadioptricSize = 1.;
    EXPECT_EQ(BokehKernel::shaped(BokehShapeParams(), 9., 6.).weights(), BokehKernel::shaped(whole, 9., 6.).weights());
}

// The inner polygon: innerBrightness inside innerSize, 1 at the rim, the feather blending the two
// outward above 0.5 and inward below it.
TEST(BokehKernel, InnerPolygonProfile)
{
    const double r = 40.;
    BokehShapeParams hard;
    hard.innerSize = 0.5;
    hard.innerFeather = 0.5;
    hard.innerBrightness = 0.25;
    const BokehKernel step = BokehKernel::shaped(hard, r, r);
    EXPECT_NEAR(1., kernelSum(step), 1e-5);
    EXPECT_FLOAT_EQ(0.25f, step.at(0, 0) / step.at(30, 0));
    EXPECT_EQ(step.at(0, 0), step.at(15, 0));
    EXPECT_EQ(step.at(30, 0), step.at(25, 0));
    // The step is anti-aliased.
    EXPECT_GT(step.at(20, 0), step.at(0, 0));
    EXPECT_LT(step.at(20, 0), step.at(30, 0));

    BokehShapeParams outward = hard;
    outward.innerFeather = 1.;
    const BokehKernel out = BokehKernel::shaped(outward, r, r);
    EXPECT_EQ(out.at(0, 0), out.at(18, 0));
    for (int dx = 21; dx < 38; ++dx) {
        EXPECT_LT(out.at(dx, 0), out.at(dx + 1, 0)) << dx;
    }

    BokehShapeParams inward = hard;
    inward.innerFeather = 0.;
    const BokehKernel in = BokehKernel::shaped(inward, r, r);
    EXPECT_EQ(in.at(22, 0), in.at(35, 0));
    for (int dx = 1; dx < 19; ++dx) {
        EXPECT_LT(in.at(dx, 0), in.at(dx + 1, 0)) << dx;
    }

    // A brighter inner polygon is allowed too.
    BokehShapeParams bright = hard;
    bright.innerBrightness = 3.;
    const BokehKernel lit = BokehKernel::shaped(bright, r, r);
    EXPECT_FLOAT_EQ(3.f, lit.at(0, 0) / lit.at(30, 0));

    // The inner polygon follows the blades: a hexagon with a corner up reaches 40 up but only its
    // apothem, about 34.6, sideways, so 18 up is inside the inner hexagon and 18 sideways is not.
    BokehShapeParams hexagon = blades(6, 0., 0.);
    hexagon.innerSize = 0.5;
    hexagon.innerFeather = 0.5;
    hexagon.innerBrightness = 0.5;
    const BokehKernel hex = BokehKernel::shaped(hexagon, r, r);
    EXPECT_FLOAT_EQ(0.5f, hex.at(0, 18) / hex.at(18, 0));
}

// The filter shape dissolves from a Gaussian, 3 sigma at the rim, to the flat shape.
TEST(BokehKernel, FilterShapeDissolvesToAGaussian)
{
    const double r = 20.;
    BokehShapeParams gaussian;
    gaussian.filterShape = 0.;
    const BokehKernel g = BokehKernel::shaped(gaussian, r, r);
    EXPECT_NEAR(1., kernelSum(g), 1e-5);
    for (int dx : { 3, 6, 10, 15 }) {
        const double rho = dx / r;
        EXPECT_NEAR(std::exp(-rho * rho * 4.5), g.at(dx, 0) / g.at(0, 0), 1e-5) << dx;
        EXPECT_EQ(g.at(dx, 0), g.at(0, -dx));
    }

    const BokehKernel disc = BokehKernel::shaped(BokehShapeParams(), r, r);
    BokehShapeParams half;
    half.filterShape = 0.5;
    const BokehKernel mixed = BokehKernel::shaped(half, r, r);
    EXPECT_NEAR(1., kernelSum(mixed), 1e-5);
    for (int dx : { 0, 5, 12, 19, 20 }) {
        EXPECT_NEAR(0.5 * (disc.at(dx, 0) + g.at(dx, 0)), mixed.at(dx, 0), 1e-7) << dx;
    }
}

// Clips and textures together still give kernels that sum to 1, on every shape and aspect.
TEST(BokehKernel, TexturedClippedKernelsSumToOne)
{
    BokehShapeParams all = blades(5, 12., 0.3);
    all.innerSize = 0.6;
    all.innerFeather = 0.7;
    all.innerBrightness = 0.4;
    all.catadioptric = true;
    all.catadioptricSize = 0.25;
    all.sphericalAberration = 0.3;
    all.filterShape = 0.6;
    all.clip = clipAt(-0.4, 0.3, 1.);
    BokehShapeParams disc = all;
    disc.shape = BokehShape::Disc;
    for (const BokehShapeParams& shape : { all, disc }) {
        for (double r : { 0.6, 1.3, 5., 18.2 }) {
            const BokehKernel kernel = BokehKernel::shaped(shape, r, r * 0.7);
            EXPECT_NEAR(1., kernelSum(kernel), 1e-5) << (int)shape.shape << " " << r;
            for (float w : kernel.weights()) {
                EXPECT_TRUE(std::isfinite(w));
                EXPECT_GE(w, 0.f);
            }
        }
    }
}

TEST(BokehKernel, GatherKernelOfAnUntexturedShapeIsTheShape)
{
    const BokehShapeParams shapes[] = { BokehShapeParams(), blades(5, 20., 0.3), clipped(BokehShapeParams(), clipAt(0.5, 0., 1.)) };

    for (const BokehShapeParams& shape : shapes) {
        EXPECT_FALSE(BokehKernel::isTextured(shape));
        const BokehKernel exact = BokehKernel::shaped(shape, 17.3, 9.6);
        const BokehKernel gather = BokehKernel::gatherKernel(shape, 17.3, 9.6);
        EXPECT_EQ(exact.weights(), gather.weights());
    }
}

TEST(BokehKernel, QuantisedTextureStaysNearTheTexture)
{
    std::vector<BokehShapeParams> shapes(4);
    shapes[0].sphericalAberration = 1.;
    shapes[1].filterShape = 0.;
    shapes[2].innerSize = 0.5;
    shapes[2].innerBrightness = 0.2;
    shapes[3].filterShape = 0.3;
    shapes[3].sphericalAberration = -0.7;
    shapes[3].catadioptric = true;

    for (const BokehShapeParams& shape : shapes) {
        ASSERT_TRUE(BokehKernel::isTextured(shape));
        for (double r : { 3., 20., 60. }) {
            const BokehKernel exact = BokehKernel::shaped(shape, r, r);
            const BokehKernel gather = BokehKernel::gatherKernel(shape, r, r);
            ASSERT_EQ(exact.weights().size(), gather.weights().size());
            const float peak = *std::max_element(exact.weights().begin(), exact.weights().end());
            double maxError = 0.;
            for (std::size_t i = 0; i < exact.weights().size(); ++i) {
                maxError = std::max(maxError, (double)std::fabs(exact.weights()[i] - gather.weights()[i]));
            }
            EXPECT_LE(maxError, peak / BokehKernel::kTextureLevels) << "radius " << r;
            EXPECT_NEAR(kernelSum(gather), 1., 1e-5);
        }
    }
}

// Unquantised, a textured row is a run per pixel and the gather O(r^2) per pixel.
TEST(BokehKernel, TexturedRunsStayBounded)
{
    std::vector<BokehShapeParams> shapes(5);
    shapes[0].sphericalAberration = 1.;
    shapes[1].sphericalAberration = -1.;
    shapes[2].filterShape = 0.;
    shapes[3].innerSize = 0.5;
    shapes[3].innerBrightness = 0.2;
    shapes[4] = clipped(blades(5, 0., 0.), clipAt(0.4, 0., 1.));
    shapes[4].innerBrightness = 0.3;
    shapes[4].innerFeather = 0.8;
    shapes[4].sphericalAberration = 0.5;
    shapes[4].filterShape = 0.6;
    shapes[4].catadioptric = true;

    const std::size_t perRow = 3 * BokehKernel::kTextureLevels;
    for (const BokehShapeParams& shape : shapes) {
        for (double r : { 100., 250. }) {
            const BokehKernel kernel = BokehKernel::gatherKernel(shape, r, r);
            const std::vector<BokehRun> runs = kernel.runs();
            std::vector<std::size_t> rows(kernel.height(), 0);
            for (const BokehRun& run : runs) {
                ++rows[run.dy + kernel.haloY()];
            }
            EXPECT_LE(*std::max_element(rows.begin(), rows.end()), perRow) << "radius " << r;
            EXPECT_LE(runs.size(), (std::size_t)kernel.height() * (2 * BokehKernel::kTextureLevels + 8)) << "radius " << r;
        }
    }
}

namespace {

const char* const kGlassJson = NATRON_TESTS_FIXTURES_DIR "/../../Gui/Resources/Optics/glass.json";

// An ideal lens: the stop's image inverted, nothing cut, a flat profile.
LensTrace::KernelLookup
idealLens()
{
    LensTrace::KernelLookup lens = {};

    lens.a[0] = -1.;
    lens.a[3] = -1.;
    lens.energy = 1.;
    lens.ringS[0] = 1.;
    lens.ringW[0] = 1.;
    lens.nRings = 1;
    lens.ringScale = lens.ringS;
    lens.ringWeight = lens.ringW;

    return lens;
}

LensTrace::KernelLookup
copyLookup(const LensTrace::KernelLookup& from)
{
    LensTrace::KernelLookup lens = from;

    lens.ringScale = lens.ringS;
    lens.ringWeight = lens.ringW;

    return lens;
}

// A double Gauss wide open, the classic cat-eye lens, traced once for every test.
std::shared_ptr<const LensTrace::LensTable>
doubleGauss()
{
    static const std::shared_ptr<const LensTrace::LensTable> table = [] {
        static Optics::GlassCatalogue catalogue;
        std::string error;
        EXPECT_TRUE(catalogue.load(kGlassJson, &error)) << error;
        Optics::Prescription lens;
        EXPECT_TRUE(Optics::builtinLens("dgauss50", &lens));
        LensTrace::LensTableParams p;
        p.fNumber = 2.;
        p.frontFootprint = true;
        std::shared_ptr<const LensTrace::LensTable> built = LensTrace::LensTable::build(lens, catalogue, p, &error);
        EXPECT_NE(built, nullptr) << error;

        return built;
    }();

    return table;
}

// How far the kernel is from its own point reflection, as a fraction of its weight.
double
pointAsymmetry(const BokehKernel& kernel)
{
    double diff = 0.;

    for (int dy = -kernel.haloY(); dy <= kernel.haloY(); ++dy) {
        for (int dx = -kernel.haloX(); dx <= kernel.haloX(); ++dx) {
            diff += std::abs(kernel.at(dx, dy) - kernel.at(-dx, -dy));
        }
    }

    return diff / 2.;
}

double
kernelDifference(const BokehKernel& a,
                 const BokehKernel& b)
{
    const int hx = std::max(a.haloX(), b.haloX());
    const int hy = std::max(a.haloY(), b.haloY());
    double diff = 0.;

    for (int dy = -hy; dy <= hy; ++dy) {
        for (int dx = -hx; dx <= hx; ++dx) {
            diff += std::abs(a.at(dx, dy) - b.at(dx, dy));
        }
    }

    return diff;
}

int
partialTaps(const BokehKernel& kernel)
{
    const float peak = maxWeight(kernel);
    int n = 0;

    for (float w : kernel.weights()) {
        if ((w > 0.02f * peak) && (w < 0.98f * peak)) {
            ++n;
        }
    }

    return n;
}

// A rim outline that cuts the stop down to the disc of radius r about (cx, 0).
LensTrace::RimOutline
discRim(double cx,
        double r)
{
    LensTrace::RimOutline rim;

    rim.cx = cx;
    rim.cuts = true;
    std::fill(rim.r, rim.r + LensTrace::RimOutline::kSamples, (float)r);
    std::fill(rim.rLow, rim.rLow + LensTrace::RimOutline::kSamples, (float)r);

    return rim;
}

// The kernel's centre of weight along (dirX, dirY).
double
centroidAlong(const BokehKernel& kernel,
              double dirX,
              double dirY)
{
    double sum = 0.;
    double moment = 0.;

    for (int dy = -kernel.haloY(); dy <= kernel.haloY(); ++dy) {
        for (int dx = -kernel.haloX(); dx <= kernel.haloX(); ++dx) {
            const double w = kernel.at(dx, dy);
            sum += w;
            moment += w * (dx * dirX + dy * dirY);
        }
    }

    return (sum > 0.) ? moment / sum : 0.;
}
} // anonymous namespace

TEST(BokehKernel, TracedAtCharacterZeroIsTheProceduralKernel)
{
    LensTrace::KernelLookup lens = idealLens();
    lens.a[0] = -1.4;
    lens.a[1] = 0.3;
    lens.shiftX = 0.2;
    lens.shiftY = -0.1;
    lens.rim = discRim(0.5, 1.);
    BokehTracedParams traced;
    traced.character = 0.;
    traced.fieldX = 0.6;
    traced.fieldY = -0.4;

    BokehShapeParams textured = blades(6, 15., 0.2);
    textured.innerBrightness = 0.4;
    textured.sphericalAberration = 0.5;
    textured.clip = clipAt(0.4, 0., 1.);
    for (const BokehShapeParams& iris : { BokehShapeParams(), blades(5, 0., 0.), textured }) {
        BokehShapeParams plain = iris;
        plain.sphericalAberration = 0.;
        plain.clip = BokehClip();
        for (double r : { 0.3, 2.5, 11. }) {
            const BokehKernel a = BokehKernel::fromTraced(lens, r, r * 0.7, iris, traced);
            const BokehKernel b = BokehKernel::gatherKernel(plain, r, r * 0.7);
            EXPECT_EQ(a.haloX(), b.haloX()) << "radius " << r;
            EXPECT_EQ(a.haloY(), b.haloY()) << "radius " << r;
            EXPECT_EQ(a.weights(), b.weights()) << "radius " << r;
        }
    }
}

TEST(BokehKernel, TracedIdealLensIsTheProceduralShape)
{
    const LensTrace::KernelLookup lens = idealLens();

    for (const BokehShapeParams& iris : { BokehShapeParams(), blades(6, 20., 0.) }) {
        for (double r : { 4., 15. }) {
            const BokehKernel traced = BokehKernel::fromTraced(lens, r, r, iris, BokehTracedParams());
            const BokehKernel procedural = BokehKernel::shaped(iris, r, r);
            EXPECT_EQ(traced.haloX(), procedural.haloX()) << "radius " << r;
            EXPECT_NEAR(kernelSum(traced), 1., 1e-6);
            EXPECT_LT(kernelDifference(traced, procedural), 0.05) << "radius " << r;
        }
    }
}

TEST(BokehKernel, TracedRimsCutTheSideAwayFromTheFieldBeyondFocus)
{
    LensTrace::KernelLookup lens = idealLens();
    lens.rim = discRim(0.6, 1.);
    BokehTracedParams traced;
    traced.fieldX = 1.;
    traced.fieldY = 1.;

    const double r = 12.;
    const BokehKernel beyond = BokehKernel::fromTraced(lens, r, r, BokehShapeParams(), traced);
    traced.beyondFocus = false;
    const BokehKernel before = BokehKernel::fromTraced(lens, r, r, BokehShapeParams(), traced);
    const double dir = std::sqrt(0.5);
    EXPECT_NEAR(kernelSum(beyond), 1., 1e-6);
    EXPECT_NEAR(kernelSum(before), 1., 1e-6);
    EXPECT_LT(centroidAlong(beyond, dir, dir), -1.);
    EXPECT_GT(centroidAlong(before, dir, dir), 1.);
    EXPECT_NEAR(centroidAlong(beyond, dir, -dir), 0., 0.05);
}

TEST(BokehKernel, TracedSagittalShiftMovesTheKernelOffTheFieldAxis)
{
    LensTrace::KernelLookup lens = idealLens();
    lens.shiftY = 0.3;
    BokehTracedParams traced;
    traced.fieldX = 0.6;
    traced.fieldY = 0.8;

    // The ideal lens draws a disc centred on the offset: r times the shift, across the field
    // direction (-0.8, 0.6), signed by the side of focus. The tolerances hold the rounding
    // tracedQuantised() may move a centroid by.
    const double r = 12.;
    const double across = 0.3 * r;
    const BokehKernel beyond = BokehKernel::fromTraced(lens, r, r, BokehShapeParams(), traced);
    EXPECT_NEAR(kernelSum(beyond), 1., 1e-6);
    EXPECT_NEAR(centroidAlong(beyond, -0.8, 0.6), across, 0.2);
    EXPECT_NEAR(centroidAlong(beyond, 0.6, 0.8), 0., 0.2);
    traced.beyondFocus = false;
    const BokehKernel before = BokehKernel::fromTraced(lens, r, r, BokehShapeParams(), traced);
    EXPECT_NEAR(centroidAlong(before, -0.8, 0.6), -across, 0.2);
    EXPECT_NEAR(centroidAlong(before, 0.6, 0.8), 0., 0.2);

    // A mirrored field position's lookup carries the mirrored sagittal shift: the kernel mirrors.
    traced.beyondFocus = true;
    LensTrace::KernelLookup mirrored = idealLens();
    mirrored.shiftY = -lens.shiftY;
    traced.fieldY = -0.8;
    const BokehKernel image = BokehKernel::fromTraced(mirrored, r, r, BokehShapeParams(), traced);
    EXPECT_NEAR(centroidAlong(image, 1., 0.), centroidAlong(beyond, 1., 0.), 0.2);
    EXPECT_NEAR(centroidAlong(image, 0., 1.), -centroidAlong(beyond, 0., 1.), 0.2);
    EXPECT_GT(std::fabs(centroidAlong(image, 0., 1.)), 2.);
}

TEST(BokehKernel, TracedClipSoftnessFeathersTheRims)
{
    LensTrace::KernelLookup lens = idealLens();
    lens.rim = discRim(0.6, 1.);
    BokehTracedParams traced;
    traced.fieldX = 1.;

    const double r = 15.;
    const BokehKernel hard = BokehKernel::fromTraced(lens, r, r, BokehShapeParams(), traced);
    traced.clipSoftness = 0.2;
    const BokehKernel soft = BokehKernel::fromTraced(lens, r, r, BokehShapeParams(), traced);
    EXPECT_NEAR(kernelSum(soft), 1., 1e-6);
    EXPECT_GT(partialTaps(soft), partialTaps(hard) + 10);

    // A hard cut is the disc of the iris intersected with the rim's, as a procedural clip draws it.
    traced.clipSoftness = 0.;
    traced.beyondFocus = false;
    const BokehKernel cut = BokehKernel::fromTraced(lens, r, r, BokehShapeParams(), traced);
    int outside = 0;
    for (int dy = -cut.haloY(); dy <= cut.haloY(); ++dy) {
        for (int dx = -cut.haloX(); dx <= cut.haloX(); ++dx) {
            const double ex = (dx - 0.6 * r) / r;
            const double ey = dy / r;
            const double far = std::sqrt(ex * ex + ey * ey) - 0.75 / r;
            if ((far > 1.) && (cut.at(dx, dy) > 0.f)) {
                ++outside;
            }
        }
    }
    EXPECT_EQ(outside, 0);
}

TEST(BokehKernel, TracedDoubleGaussIsCutAtTheCorner)
{
    const std::shared_ptr<const LensTrace::LensTable> table = doubleGauss();
    ASSERT_NE(table, nullptr);

    const double rInf = 20.;
    LensTrace::KernelLookup centre = {};
    table->lookup(1., 0., 1, &centre);
    const BokehKernel onAxis = BokehKernel::fromTraced(centre, rInf, rInf, BokehShapeParams(), BokehTracedParams());
    EXPECT_NEAR(kernelSum(onAxis), 1., 1e-6);
    EXPECT_LT(pointAsymmetry(onAxis), 0.05);

    LensTrace::KernelLookup corner = {};
    table->lookup(1., 0.85, 1, &corner);
    ASSERT_TRUE(corner.rim.cuts);
    BokehTracedParams traced;
    traced.fieldX = 1.;
    traced.fieldY = 0.6;
    const BokehKernel cut = BokehKernel::fromTraced(copyLookup(corner), rInf, rInf, BokehShapeParams(), traced);
    EXPECT_NEAR(kernelSum(cut), 1., 1e-6);
    EXPECT_GT(pointAsymmetry(cut), 0.1);
    EXPECT_GT(kernelDifference(cut, onAxis), 0.2);
}

TEST(BokehKernel, TracedChannelsDifferWithColour)
{
    const std::shared_ptr<const LensTrace::LensTable> table = doubleGauss();
    ASSERT_NE(table, nullptr);
    ASSERT_TRUE(table->chromatic());

    BokehTracedParams traced;
    traced.fieldX = 1.;
    LensTrace::KernelLookup red = {};
    LensTrace::KernelLookup blue = {};
    table->lookup(0.5, 0.7, 0, &red);
    table->lookup(0.5, 0.7, 2, &blue);
    const BokehKernel r = BokehKernel::fromTraced(copyLookup(red), 25., 25., blades(7, 0., 0.3), traced);
    const BokehKernel b = BokehKernel::fromTraced(copyLookup(blue), 25., 25., blades(7, 0., 0.3), traced);
    EXPECT_NEAR(kernelSum(r), 1., 1e-6);
    EXPECT_NEAR(kernelSum(b), 1., 1e-6);
    EXPECT_GT(kernelDifference(r, b), 0.02);
}

TEST(BokehKernel, TracedSpotMeshDrawsTheTracedCornerSpot)
{
    const std::shared_ptr<const LensTrace::LensTable> table = doubleGauss();
    ASSERT_NE(table, nullptr);
    const double u = 0.5;
    LensTrace::KernelLookup corner = {};
    table->lookup(u, 1., 1, &corner);
    ASSERT_TRUE(corner.useMesh);
    const LensTrace::KernelLookup lens = copyLookup(corner);

    const double rInf = 60.;
    BokehTracedParams outline;
    outline.fieldX = 1.;
    BokehTracedParams traced = outline;
    traced.radiusAtInfinityX = rInf;
    traced.radiusAtInfinityY = rInf;
    const BokehKernel affine = BokehKernel::fromTraced(lens, u * rInf, u * rInf, BokehShapeParams(), outline);
    const BokehKernel meshed = BokehKernel::fromTraced(lens, u * rInf, u * rInf, BokehShapeParams(), traced);
    EXPECT_NEAR(kernelSum(meshed), 1., 1e-6);
    EXPECT_GT(kernelDifference(meshed, affine), 0.2);

    LensTrace::KernelLookup noMesh = lens;
    noMesh.useMesh = false;
    const BokehKernel plain = BokehKernel::fromTraced(noMesh, u * rInf, u * rInf, BokehShapeParams(), traced);
    EXPECT_EQ(plain.haloX(), affine.haloX());
    EXPECT_EQ(plain.haloY(), affine.haloY());
    EXPECT_EQ(plain.weights(), affine.weights());

    BokehTracedParams ideal = traced;
    ideal.character = 0.;
    const BokehShapeParams iris = blades(6, 10., 0.3);
    const BokehKernel zero = BokehKernel::fromTraced(lens, u * rInf, u * rInf * 0.8, iris, ideal);
    const BokehKernel procedural = BokehKernel::gatherKernel(iris, u * rInf, u * rInf * 0.8);
    EXPECT_EQ(zero.haloX(), procedural.haloX());
    EXPECT_EQ(zero.haloY(), procedural.haloY());
    EXPECT_EQ(zero.weights(), procedural.weights());

    // The traced spot in the kernel's pixels: with the field along x, x tangential is the image's.
    std::vector<double> hx, hy;
    ASSERT_TRUE(table->tracePoint(u, 1., 1, 400, &hx, &hy));
    const double toPx = rInf / table->thinLensRadiusAtInfinityMm();
    // Splatted as the kernel splats the stop. The fan and the drawn kernel are both cut at the same
    // fraction of their peaks, under which a handful of the 400x400 traced rays says little about a
    // tap. The gather's rounding is left out: it moves weights near any such cut across it.
    std::map<std::pair<int, int>, double> hits;
    for (size_t i = 0; i < hx.size(); ++i) {
        const double x = hx[i] * toPx, y = hy[i] * toPx;
        const double fx = std::floor(x), fy = std::floor(y);
        for (int j = 0; j < 2; ++j) {
            for (int k = 0; k < 2; ++k) {
                hits[std::make_pair((int)fx + k, (int)fy + j)] += (k ? x - fx : 1. - (x - fx)) * (j ? y - fy : 1. - (y - fy));
            }
        }
    }
    double peak = 0.;
    for (const auto& h : hits) {
        peak = std::max(peak, h.second);
    }
    const double cut = 1. / 256.;
    std::set<std::pair<int, int>> fan, taps;
    for (const auto& h : hits) {
        if (h.second >= cut * peak) {
            fan.insert(h.first);
        }
    }
    const BokehKernel drawn = BokehKernel::fromTracedExact(lens, u * rInf, u * rInf, BokehShapeParams(), traced);
    float drawnPeak = 0.f;
    for (const float w : drawn.weights()) {
        drawnPeak = std::max(drawnPeak, w);
    }
    for (int dy = -drawn.haloY(); dy <= drawn.haloY(); ++dy) {
        for (int dx = -drawn.haloX(); dx <= drawn.haloX(); ++dx) {
            if (drawn.at(dx, dy) >= cut * drawnPeak) {
                taps.emplace(dx, dy);
            }
        }
    }
    // Rounded for the gather, the kernel reads no tap the drawn spot leaves dark.
    ASSERT_EQ(meshed.haloX(), drawn.haloX());
    ASSERT_EQ(meshed.haloY(), drawn.haloY());
    int strays = 0;
    for (int dy = -meshed.haloY(); dy <= meshed.haloY(); ++dy) {
        for (int dx = -meshed.haloX(); dx <= meshed.haloX(); ++dx) {
            if ((meshed.at(dx, dy) != 0.f) && (drawn.at(dx, dy) == 0.f)) {
                ++strays;
            }
        }
    }
    EXPECT_EQ(strays, 0);
    size_t both = 0;
    for (const auto& t : taps) {
        both += fan.count(t);
    }
    ASSERT_FALSE(fan.empty());
    EXPECT_GE((double)both / (double)(fan.size() + taps.size() - both), 0.9);
}

TEST(BokehKernel, TracedSpotMeshKernelsSumToOne)
{
    const std::shared_ptr<const LensTrace::LensTable> table = doubleGauss();
    ASSERT_NE(table, nullptr);
    BokehShapeParams textured = blades(7, 0., 0.3);
    textured.innerBrightness = 0.5;
    textured.filterShape = 0.6;
    for (const double u : { -1., -0.1, 0.02, 0.5 }) {
        for (const double rho : { 0.3, 0.9 }) {
            LensTrace::KernelLookup k = {};
            table->lookup(u, rho, 1, &k);
            const LensTrace::KernelLookup lens = copyLookup(k);
            BokehTracedParams traced;
            traced.fieldX = -0.6;
            traced.fieldY = 0.8;
            traced.beyondFocus = u > 0.;
            traced.radiusAtInfinityX = 24.;
            traced.radiusAtInfinityY = 18.;
            traced.clipSoftness = 0.1;
            for (const BokehShapeParams& iris : { BokehShapeParams(), textured }) {
                const BokehKernel kernel = BokehKernel::fromTraced(lens, std::abs(u) * 24., std::abs(u) * 18., iris, traced);
                EXPECT_NEAR(kernelSum(kernel), 1., 1e-6) << u << " " << rho;
            }
        }
    }
}

TEST(BokehKernel, TracedRoundingDefaultsToAccurateAndFastIsPlainQuantising)
{
    const std::shared_ptr<const LensTrace::LensTable> table = doubleGauss();
    ASSERT_NE(table, nullptr);
    EXPECT_FALSE(BokehTracedParams().fastRounding);
    for (const double u : { -1., 0.5 }) {
        for (const double rho : { 0.3, 0.9 }) {
            LensTrace::KernelLookup k = {};
            table->lookup(u, rho, 1, &k);
            const LensTrace::KernelLookup lens = copyLookup(k);
            BokehTracedParams traced;
            traced.fieldX = 0.6;
            traced.fieldY = 0.8;
            traced.beyondFocus = u > 0.;
            traced.radiusAtInfinityX = 24.;
            traced.radiusAtInfinityY = 24.;
            const double r = std::abs(u) * 24.;
            const BokehKernel exact = BokehKernel::fromTracedExact(lens, r, r, BokehShapeParams(), traced);
            const BokehKernel accurate = BokehKernel::fromTraced(lens, r, r, BokehShapeParams(), traced);
            EXPECT_EQ(exact.tracedQuantised().weights(), accurate.weights()) << u << " " << rho;

            traced.fastRounding = true;
            const BokehKernel fast = BokehKernel::fromTraced(lens, r, r, BokehShapeParams(), traced);
            const BokehKernel plain = exact.quantised(BokehKernel::kTextureLevels);
            EXPECT_EQ(plain.haloX(), fast.haloX()) << u << " " << rho;
            EXPECT_EQ(plain.haloY(), fast.haloY()) << u << " " << rho;
            EXPECT_EQ(plain.weights(), fast.weights()) << u << " " << rho;
        }
    }
}

// The deepest notch in a kernel's footprint: of the empty taps inside the convex hull of its
// non-zero taps, the largest distance to the hull's edge, in pixels.
double
footprintNotchDepth(const BokehKernel& kernel)
{
    std::vector<std::pair<double, double>> taps;
    for (int dx = -kernel.haloX(); dx <= kernel.haloX(); ++dx) {
        for (int dy = -kernel.haloY(); dy <= kernel.haloY(); ++dy) {
            if (kernel.at(dx, dy) > 0.f) {
                taps.emplace_back(dx, dy);
            }
        }
    }
    if (taps.size() < 3) {
        return 0.;
    }
    const auto cross = [](const std::pair<double, double>& o, const std::pair<double, double>& a, const std::pair<double, double>& b) {
        return (a.first - o.first) * (b.second - o.second) - (a.second - o.second) * (b.first - o.first);
    };
    std::sort(taps.begin(), taps.end());
    std::vector<std::pair<double, double>> hull(2 * taps.size());
    size_t m = 0;
    for (size_t i = 0; i < taps.size(); ++i) {
        while ((m >= 2) && (cross(hull[m - 2], hull[m - 1], taps[i]) <= 0.)) {
            --m;
        }
        hull[m++] = taps[i];
    }
    for (size_t i = taps.size() - 1, lower = m + 1; i > 0; --i) {
        while ((m >= lower) && (cross(hull[m - 2], hull[m - 1], taps[i - 1]) <= 0.)) {
            --m;
        }
        hull[m++] = taps[i - 1];
    }
    hull.resize(m - 1);
    double deepest = 0.;
    for (int dy = -kernel.haloY(); dy <= kernel.haloY(); ++dy) {
        for (int dx = -kernel.haloX(); dx <= kernel.haloX(); ++dx) {
            if (kernel.at(dx, dy) > 0.f) {
                continue;
            }
            const std::pair<double, double> p(dx, dy);
            double depth = std::numeric_limits<double>::infinity();
            for (size_t e = 0; e < hull.size() && depth > 0.; ++e) {
                const std::pair<double, double>& a = hull[e];
                const std::pair<double, double>& b = hull[(e + 1) % hull.size()];
                depth = std::min(depth, cross(a, b, p) / std::hypot(b.first - a.first, b.second - a.second));
            }
            deepest = std::max(deepest, depth);
        }
    }

    return deepest;
}

// The farthest non-zero tap from the kernel's centre of weight, in pixels.
double
footprintReach(const BokehKernel& kernel)
{
    double sx = 0., sy = 0., sum = 0.;
    for (int dy = -kernel.haloY(); dy <= kernel.haloY(); ++dy) {
        for (int dx = -kernel.haloX(); dx <= kernel.haloX(); ++dx) {
            sx += kernel.at(dx, dy) * dx;
            sy += kernel.at(dx, dy) * dy;
            sum += kernel.at(dx, dy);
        }
    }
    double reach = 0.;
    for (int dy = -kernel.haloY(); dy <= kernel.haloY(); ++dy) {
        for (int dx = -kernel.haloX(); dx <= kernel.haloX(); ++dx) {
            if (kernel.at(dx, dy) > 0.f) {
                reach = std::max(reach, std::hypot(dx - sx / sum, dy - sy / sum));
            }
        }
    }

    return reach;
}

// The Petzval's corners are cut to a thin cat's eye between field rows whose cuts differ widely,
// so its spot meshes blend across a cut moving several mesh cells. The footprint must follow the
// cut, a convex outline, rather than the mesh's cells.
TEST(BokehKernel, TracedSpotMeshCutEdgeIsSmooth)
{
    static Optics::GlassCatalogue catalogue;
    std::string error;
    ASSERT_TRUE(catalogue.load(kGlassJson, &error)) << error;
    Optics::Prescription prescription;
    ASSERT_TRUE(Optics::builtinLens("petzval100", &prescription));
    LensTrace::LensTableParams p;
    p.focalLengthMm = 50.;
    p.fNumber = 2.8;
    p.quality = LensTrace::LensTableQuality::Draft;
    const std::shared_ptr<const LensTrace::LensTable> table = LensTrace::LensTable::build(prescription, catalogue, p, &error);
    ASSERT_NE(table, nullptr) << error;

    for (const double rho : { 0.65, 0.7, 0.75 }) {
        LensTrace::KernelLookup k = {};
        table->lookup(1., rho, 1, &k);
        ASSERT_TRUE(k.useMesh);
        ASSERT_TRUE(k.rim.cuts);
        const LensTrace::KernelLookup lens = copyLookup(k);
        BokehTracedParams traced;
        traced.fieldX = rho * std::sqrt(0.5);
        traced.fieldY = rho * std::sqrt(0.5);
        traced.beyondFocus = true;
        const double probe = 32.;
        traced.radiusAtInfinityX = probe;
        traced.radiusAtInfinityY = probe;
        const double probeReach = footprintReach(BokehKernel::fromTraced(lens, probe, probe, BokehShapeParams(), traced));
        ASSERT_GT(probeReach, 0.);
        const double r = probe * 100. / probeReach;
        traced.radiusAtInfinityX = r;
        traced.radiusAtInfinityY = r;
        const BokehKernel kernel = BokehKernel::fromTraced(lens, r, r, BokehShapeParams(), traced);
        EXPECT_GT(footprintReach(kernel), 90.) << rho;
        EXPECT_LT(footprintNotchDepth(kernel), 1.5) << rho;
    }
}

TEST(BokehKernel, ApertureWithoutExtrasChangesNothing)
{
    BokehShapeParams textured = blades(7, 10., 0.4);
    textured.innerBrightness = 0.5;
    for (const BokehShapeParams& shape : { BokehShapeParams(), blades(5, 0., 0.), textured }) {
        BokehShapeParams withAperture = shape;
        withAperture.aperture.blades = 3;
        withAperture.aperture.sizeX = 0.4;
        withAperture.aperture.gratingDensity = 0.9;
        withAperture.aperture.dustRadius = 0.1;
        withAperture.aperture.scratchesLength = 0.2;
        EXPECT_FALSE(BokehKernel::hasApertureExtras(withAperture));
        EXPECT_TRUE(withAperture == shape);
        for (double r : { 0.7, 3., 18.5 }) {
            const BokehKernel a = BokehKernel::gatherKernel(withAperture, r, r * 1.3);
            const BokehKernel b = BokehKernel::gatherKernel(shape, r, r * 1.3);
            EXPECT_EQ(a.haloX(), b.haloX());
            EXPECT_EQ(a.haloY(), b.haloY());
            EXPECT_EQ(a.weights(), b.weights()) << "radius " << r;
            const BokehKernel ta = BokehKernel::fromTraced(idealLens(), r, r, withAperture, BokehTracedParams());
            const BokehKernel tb = BokehKernel::fromTraced(idealLens(), r, r, shape, BokehTracedParams());
            EXPECT_EQ(ta.weights(), tb.weights()) << "radius " << r;
        }
    }
}

TEST(BokehKernel, ApertureDustMarksTheKernel)
{
    for (const BokehShapeParams& shape : { BokehShapeParams(), blades(6, 0., 0.) }) {
        BokehShapeParams dusty = shape;
        dusty.aperture.dustStrength = 1.;
        EXPECT_TRUE(BokehKernel::hasApertureExtras(dusty));
        EXPECT_FALSE(dusty == shape);
        for (double r : { 6., 20. }) {
            const BokehKernel clean = BokehKernel::gatherKernel(shape, r, r);
            const BokehKernel marked = BokehKernel::gatherKernel(dusty, r, r);
            EXPECT_EQ(marked.haloX(), clean.haloX());
            EXPECT_NEAR(kernelSum(marked), 1., 1e-6) << "radius " << r;
            EXPECT_GT(kernelDifference(marked, clean), 0.05) << "radius " << r;
            // Dust only takes light away inside the shape.
            for (int dy = -clean.haloY(); dy <= clean.haloY(); ++dy) {
                for (int dx = -clean.haloX(); dx <= clean.haloX(); ++dx) {
                    if (clean.at(dx, dy) == 0.f) {
                        EXPECT_EQ(marked.at(dx, dy), 0.f);
                    }
                }
            }
            BokehTracedParams traced;
            traced.fieldX = 1.;
            const BokehKernel tracedMarked = BokehKernel::fromTraced(idealLens(), r, r, dusty, traced);
            EXPECT_NEAR(kernelSum(tracedMarked), 1., 1e-6) << "radius " << r;
            EXPECT_GT(kernelDifference(tracedMarked, BokehKernel::fromTraced(idealLens(), r, r, shape, traced)), 0.05) << "radius " << r;
        }
    }
}

namespace {

// An L of white, the left four columns and the bottom four rows of a 16 x 16 RGB image with rows
// from the bottom, in channel only, or in all three when channel is negative.
std::vector<float>
lImage(int channel)
{
    const int n = 16;
    std::vector<float> img((std::size_t)n * n * 3, 0.f);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            if ((x < 4) || (y < 4)) {
                for (int c = 0; c < 3; ++c) {
                    if ((channel < 0) || (c == channel)) {
                        img[((std::size_t)y * n + x) * 3 + c] = 1.f;
                    }
                }
            }
        }
    }

    return img;
}

// The direction, counter-clockwise from +x with y up, of the weight-averaged position of kernel.
double
centroidAngle(const BokehKernel& kernel)
{
    double sx = 0.;
    double sy = 0.;
    for (int dy = -25; dy <= 25; ++dy) {
        for (int dx = -25; dx <= 25; ++dx) {
            const double w = kernel.at(dx, dy);
            sx += w * dx;
            sy += w * dy;
        }
    }

    return std::atan2(sy, sx) * 180. / M_PI;
}

// The angle, in degrees and modulo 360 / n, of the vertices of an n-bladed kernel: the phase of its n-th angular harmonic over n.
double
vertexAngle(const BokehKernel& kernel,
            int n)
{
    double re = 0.;
    double im = 0.;
    for (int dy = -25; dy <= 25; ++dy) {
        for (int dx = -25; dx <= 25; ++dx) {
            const double w = kernel.at(dx, dy);
            const double r = std::hypot((double)dx, (double)dy);
            const double phi = std::atan2((double)dy, (double)dx);
            re += w * r * r * r * std::cos(n * phi);
            im += w * r * r * r * std::sin(n * phi);
        }
    }

    return std::atan2(im, re) * 180. / M_PI / n;
}

// The difference of two angles, in degrees, wrapped to [-period / 2, period / 2).
double
angleDifference(double a,
                double b,
                double period)
{
    double d = std::fmod(a - b, period);
    if (d >= period / 2.) {
        d -= period;
    } else if (d < -period / 2.) {
        d += period;
    }

    return d;
}

} // anonymous namespace

// A positive Rotation turns the blades and the aperture map the same way, counter-clockwise with y up.
TEST(BokehKernel, RotationTurnsBladesAndApertureMapTheSameWay)
{
    const std::vector<float> img = lImage(-1);
    const double angle = 10.;

    BokehShapeParams poly;
    poly.shape = BokehShape::Blades;
    poly.blades = 5;
    const double bladesBefore = vertexAngle(BokehKernel::shaped(poly, 20., 20.), 5);
    poly.rotation = angle;
    const double bladesTurn = angleDifference(vertexAngle(BokehKernel::shaped(poly, 20., 20.), 5), bladesBefore, 72.);

    BokehShapeParams masked;
    Optics::ApertureParams p;
    masked.mask = BokehApertureMap::make(p, img.data(), 16, 16, 3);
    ASSERT_TRUE(masked.mask != nullptr);
    const double mapBefore = centroidAngle(BokehKernel::shaped(masked, 20., 20.));
    p.imageRotation = angle;
    masked.mask = BokehApertureMap::make(p, img.data(), 16, 16, 3);
    ASSERT_TRUE(masked.mask != nullptr);
    const double mapTurn = angleDifference(centroidAngle(BokehKernel::shaped(masked, 20., 20.)), mapBefore, 360.);

    EXPECT_NEAR(angle, bladesTurn, 0.5);
    EXPECT_NEAR(angle, mapTurn, 0.5);
}

// The channels that are not colour read the mean of the colour channels' transmission: a map that
// passes red alone gives them the red kernel, and a blocked map blocks the mean only with every channel.
TEST(BokehKernel, ApertureMapMeanIsTheNonColourKernel)
{
    const std::vector<float> img = lImage(0);
    const Optics::ApertureParams p;
    const std::shared_ptr<const BokehApertureMap> map = BokehApertureMap::make(p, img.data(), 16, 16, 3);
    ASSERT_TRUE(map != nullptr);
    EXPECT_FALSE(map->blocked[0]);
    EXPECT_TRUE(map->blocked[1]);
    EXPECT_TRUE(map->blocked[2]);
    EXPECT_FALSE(map->blocked[3]);
    EXPECT_FALSE(map->blocksAll());

    BokehShapeParams red;
    red.mask = map;
    red.maskChannel = 0;
    BokehShapeParams mean = red;
    mean.maskChannel = 3;
    const BokehKernel redKernel = BokehKernel::shaped(red, 12., 12.);
    const BokehKernel meanKernel = BokehKernel::shaped(mean, 12., 12.);
    EXPECT_NEAR(1., kernelSum(meanKernel), 1e-5);
    double worst = 0.;
    double most = 0.;
    for (int dy = -14; dy <= 14; ++dy) {
        for (int dx = -14; dx <= 14; ++dx) {
            worst = std::max(worst, std::fabs((double)meanKernel.at(dx, dy) - redKernel.at(dx, dy)));
            most = std::max(most, (double)meanKernel.at(dx, dy));
        }
    }
    EXPECT_LE(worst, 1e-6);
    EXPECT_GT(most, 0.);
}

// A map is open only where the kernel reads it: a white map fitted to the circle or past it is open,
// though the rasteriser fades its rim, and the same map fitted inside it, or a wide one whose short
// side leaves the circle, is not.
TEST(BokehKernel, ApertureMapIsOpenOnlyWhenItsFitCoversTheCircle)
{
    const std::vector<float> white(16 * 16 * 3, 1.f);
    const std::vector<float> wide(32 * 16 * 3, 1.f);
    Optics::ApertureParams p;
    const std::shared_ptr<const BokehApertureMap> fitted = BokehApertureMap::make(p, white.data(), 16, 16, 3);
    p.imageFit = 1.5;
    const std::shared_ptr<const BokehApertureMap> covering = BokehApertureMap::make(p, white.data(), 16, 16, 3);
    const std::shared_ptr<const BokehApertureMap> wideCovering = BokehApertureMap::make(p, wide.data(), 32, 16, 3);
    p.imageFit = 0.8;
    const std::shared_ptr<const BokehApertureMap> inside = BokehApertureMap::make(p, white.data(), 16, 16, 3);
    p.imageFit = 3.;
    const std::shared_ptr<const BokehApertureMap> wideFar = BokehApertureMap::make(p, wide.data(), 32, 16, 3);
    ASSERT_TRUE(fitted != nullptr);
    ASSERT_TRUE(covering != nullptr);
    ASSERT_TRUE(wideCovering != nullptr);
    ASSERT_TRUE(inside != nullptr);
    ASSERT_TRUE(wideFar != nullptr);
    for (int c = 0; c < 4; ++c) {
        EXPECT_TRUE(fitted->open[c]) << c;
        EXPECT_TRUE(covering->open[c]) << c;
        EXPECT_FALSE(wideCovering->open[c]) << c;
        EXPECT_FALSE(inside->open[c]) << c;
        EXPECT_TRUE(wideFar->open[c]) << c;
    }
}

namespace {

BokehTracedParams
withFilter(BokehTracedParams traced,
           BokehFrontFilter::Shape shape,
           double size)
{
    traced.frontFilter.shape = shape;
    traced.frontFilter.size = size;
    traced.frontFilter.softness = 0.05;

    return traced;
}

} // namespace

TEST(BokehKernel, ConstantFrontFilterChangesNothing)
{
    const std::shared_ptr<const LensTrace::LensTable> table = doubleGauss();
    ASSERT_NE(table, nullptr);

    LensTrace::KernelLookup corner = {};
    table->lookup(1., 0.85, 1, &corner);
    BokehTracedParams traced;
    traced.fieldX = 1.;
    traced.fieldY = 0.6;
    const BokehKernel off = BokehKernel::fromTraced(copyLookup(corner), 20., 20., BokehShapeParams(), traced);

    BokehTracedParams filtered = traced;
    filtered.frontFilter.shape = BokehFrontFilter::Shape::Image;
    filtered.frontFilter.imageWidth = 2;
    filtered.frontFilter.imageHeight = 2;
    filtered.frontFilter.image = std::make_shared<const std::vector<float>>(4, 0.5f);
    const BokehKernel constant = BokehKernel::fromTraced(copyLookup(corner), 20., 20., BokehShapeParams(), filtered);
    EXPECT_NEAR(kernelSum(constant), 1., 1e-6);
    EXPECT_LT(kernelDifference(constant, off), 1e-5);
}

TEST(BokehKernel, RoundFrontFilterClipsTheCornerAndSparesTheCentre)
{
    const std::shared_ptr<const LensTrace::LensTable> table = doubleGauss();
    ASSERT_NE(table, nullptr);

    LensTrace::KernelLookup centre = {};
    LensTrace::KernelLookup corner = {};
    table->lookup(1., 0., 1, &centre);
    table->lookup(1., 0.85, 1, &corner);
    // Both traced with their footprints, so the filter is read where each ray crosses the element.
    BokehTracedParams centreCell;
    centreCell.radiusAtInfinityX = 20.;
    centreCell.radiusAtInfinityY = 20.;
    BokehTracedParams cornerCell = centreCell;
    cornerCell.fieldX = 1.;
    cornerCell.fieldY = 0.6;
    cornerCell.chiefSlopeX = 0.5;
    cornerCell.chiefSlopeY = 0.3;
    for (BokehFrontFilter::Shape shape : { BokehFrontFilter::Shape::Round, BokehFrontFilter::Shape::Square }) {
        // The filter just covers the element, whose footprint of the lit rays is nearly the whole of the
        // element on axis: the centre cell sees all of it, and moves nothing. A corner cell sees the
        // filter through a patch the parallax moves off the element's centre, in the direction of its
        // field or against it, and one of those clips the patch into a cat-eye.
        const double size = 1.1;
        const BokehKernel centreOff = BokehKernel::fromTraced(copyLookup(centre), 20., 20., BokehShapeParams(), centreCell);
        const BokehKernel centreOn = BokehKernel::fromTraced(copyLookup(centre), 20., 20., BokehShapeParams(), withFilter(centreCell, shape, size));
        EXPECT_LT(kernelDifference(centreOn, centreOff), 1e-3);

        const BokehKernel cornerOff = BokehKernel::fromTraced(copyLookup(corner), 20., 20., BokehShapeParams(), cornerCell);
        double clipped = 0.;
        for (double parallax : { -0.3, 0.3 }) {
            BokehTracedParams moved = withFilter(cornerCell, shape, size);
            moved.frontFilter.parallax = parallax;
            const BokehKernel cornerOn = BokehKernel::fromTraced(copyLookup(corner), 20., 20., BokehShapeParams(), moved);
            EXPECT_NEAR(kernelSum(cornerOn), 1., 1e-6);
            clipped = std::max(clipped, kernelDifference(cornerOn, cornerOff));
        }
        EXPECT_GT(clipped, 0.2);
    }
}

// The filter is read at each ray's hit on the front element, and the patch of it a cell sees moves
// with the cell's field position only through the parallax, by the chief ray's slope there.
TEST(BokehKernel, FrontFilterParallaxOfZeroGivesEveryCellTheSamePatch)
{
    const std::shared_ptr<const LensTrace::LensTable> table = doubleGauss();
    ASSERT_NE(table, nullptr);

    LensTrace::KernelLookup corner = {};
    table->lookup(1., 0.85, 1, &corner);
    ASSERT_TRUE(corner.useFootprint);
    BokehTracedParams traced;
    traced.frontFilter.shape = BokehFrontFilter::Shape::Image;
    traced.frontFilter.imageWidth = 2;
    traced.frontFilter.imageHeight = 2;
    traced.frontFilter.image = std::make_shared<const std::vector<float>>(std::vector<float> { 0.1f, 1.f, 0.1f, 1.f });
    traced.frontFilter.size = 1.2;

    // Two cells in the same direction at different field radii, given the same lookup.
    BokehTracedParams nearCell = traced;
    nearCell.fieldX = 0.4;
    nearCell.fieldY = 0.3;
    nearCell.chiefSlopeX = 0.16;
    nearCell.chiefSlopeY = 0.12;
    BokehTracedParams farCell = traced;
    farCell.fieldX = 0.8;
    farCell.fieldY = 0.6;
    farCell.chiefSlopeX = 0.32;
    farCell.chiefSlopeY = 0.24;
    const BokehKernel a = BokehKernel::fromTraced(copyLookup(corner), 20., 20., BokehShapeParams(), nearCell);
    const BokehKernel b = BokehKernel::fromTraced(copyLookup(corner), 20., 20., BokehShapeParams(), farCell);
    EXPECT_LT(kernelDifference(a, b), 1e-6);

    nearCell.frontFilter.parallax = 0.5;
    farCell.frontFilter.parallax = 0.5;
    const BokehKernel c = BokehKernel::fromTraced(copyLookup(corner), 20., 20., BokehShapeParams(), nearCell);
    const BokehKernel d = BokehKernel::fromTraced(copyLookup(corner), 20., 20., BokehShapeParams(), farCell);
    EXPECT_GT(kernelDifference(c, d), 1e-4);
}

// A filter that does not exist costs the kernel nothing, with or without the footprint in the lookup.
TEST(BokehKernel, FrontFilterOffIsBitIdenticalWithOrWithoutTheFootprint)
{
    const std::shared_ptr<const LensTrace::LensTable> table = doubleGauss();
    ASSERT_NE(table, nullptr);

    LensTrace::KernelLookup corner = {};
    table->lookup(1., 0.85, 1, &corner);
    BokehTracedParams traced;
    traced.fieldX = 1.;
    traced.fieldY = 0.6;
    const BokehKernel with = BokehKernel::fromTraced(copyLookup(corner), 20., 20., BokehShapeParams(), traced);
    LensTrace::KernelLookup stripped = copyLookup(corner);
    stripped.useFootprint = false;
    const BokehKernel without = BokehKernel::fromTraced(stripped, 20., 20., BokehShapeParams(), traced);
    EXPECT_EQ(kernelDifference(with, without), 0.);
}

namespace {

// The Double Gauss at f/2 focused at 5 m on a 20 mm field, green only, at Draft quality, with terms.
std::shared_ptr<const LensTrace::LensTable>
draftDoubleGauss(const Optics::PupilTerms& terms)
{
    static Optics::GlassCatalogue catalogue;
    static const bool loaded = [] {
        std::string error;
        const bool ok = catalogue.load(kGlassJson, &error);
        EXPECT_TRUE(ok) << error;

        return ok;
    }();
    if (!loaded) {
        return nullptr;
    }
    Optics::Prescription lens;
    EXPECT_TRUE(Optics::builtinLens("dgauss50", &lens));
    LensTrace::LensTableParams p;
    p.focalLengthMm = 50.;
    p.fNumber = 2.;
    p.focusDistanceMm = 5000.;
    p.fieldRadiusMm = 20.;
    p.colour = false;
    p.quality = LensTrace::LensTableQuality::Draft;
    p.terms = terms;
    std::string error;
    std::shared_ptr<const LensTrace::LensTable> built = LensTrace::LensTable::build(lens, catalogue, p, &error);
    EXPECT_TRUE(built != nullptr) << error;

    return built;
}

// A pupil phase image of 256 x 256 pixels rising from 0 at the left to 1 at the right.
Optics::PupilTerms
rampPhase(double strength)
{
    const int n = 256;
    std::shared_ptr<std::vector<float>> image = std::make_shared<std::vector<float>>((std::size_t)n * n);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            (*image)[(std::size_t)y * n + x] = (float)x / (float)(n - 1);
        }
    }
    Optics::PupilTerms terms;
    terms.phase.strength = strength;
    terms.phase.setImage(image, n, n, 11);

    return terms;
}

// The kernel of the green channel at relative defocus u and field radius rho along +x, drawn by its
// spot mesh at rInf pixels of blur radius at infinity; *cuts takes whether the lens's rims cut it.
BokehKernel
meshKernel(const LensTrace::LensTable& table,
           double u,
           double rho,
           double rInf,
           bool exact,
           bool* cuts = nullptr)
{
    // The lookup holds some tens of kilobytes of mesh.
    std::unique_ptr<LensTrace::KernelLookup> lookup(new LensTrace::KernelLookup());
    table.lookupAtAngle(u, rho, 1, 0., lookup.get());
    EXPECT_TRUE(lookup->useMesh);
    if (cuts) {
        *cuts = lookup->rim.cuts;
    }
    BokehTracedParams traced;
    traced.fieldX = 1.;
    traced.beyondFocus = u > 0.;
    traced.radiusAtInfinityX = rInf;
    traced.radiusAtInfinityY = rInf;
    const double r = std::abs(u) * rInf;

    return exact ? BokehKernel::fromTracedExact(*lookup, r, r, BokehShapeParams(), traced) : BokehKernel::fromTraced(*lookup, r, r, BokehShapeParams(), traced);
}

struct KernelMoments {
    double x = 0.;
    double y = 0.;
    // The mean squared distance of the weight from its centroid.
    double spread = 0.;
};

KernelMoments
kernelMoments(const BokehKernel& kernel)
{
    double sum = 0.;
    double mx = 0.;
    double my = 0.;
    double mxx = 0.;

    for (int dy = -kernel.haloY(); dy <= kernel.haloY(); ++dy) {
        for (int dx = -kernel.haloX(); dx <= kernel.haloX(); ++dx) {
            const double w = kernel.at(dx, dy);
            sum += w;
            mx += w * dx;
            my += w * dy;
            mxx += w * ((double)dx * dx + (double)dy * dy);
        }
    }
    KernelMoments m;
    if (sum > 0.) {
        m.x = mx / sum;
        m.y = my / sum;
        m.spread = mxx / sum - m.x * m.x - m.y * m.y;
    }

    return m;
}

// The part of exact's centroid offset from the centre tap that rounded's centroid keeps, along it.
double
centroidKept(const KernelMoments& rounded,
             const KernelMoments& exact)
{
    const double shift2 = exact.x * exact.x + exact.y * exact.y;

    return shift2 > 0. ? (rounded.x * exact.x + rounded.y * exact.y) / shift2 : 1.;
}
} // anonymous namespace

// Coma, a pupil phase ramp and a cat-eye cut move a traced spot's light to one side, much of it in
// weights far below the spot's caustic peak. Rounded for the gather, the kernel keeps that shift and
// its spread.
TEST(BokehKernel, TracedQuantisationKeepsTheCentroidAndSpread)
{
    Optics::PupilTerms coma;
    coma.coma = -0.8;
    const std::shared_ptr<const LensTrace::LensTable> comaTable = draftDoubleGauss(coma);
    const std::shared_ptr<const LensTrace::LensTable> phaseTable = draftDoubleGauss(rampPhase(1.));
    const std::shared_ptr<const LensTrace::LensTable> catEyeTable = doubleGauss();
    ASSERT_TRUE(comaTable != nullptr);
    ASSERT_TRUE(phaseTable != nullptr);
    ASSERT_TRUE(catEyeTable != nullptr);

    struct Fixture {
        const char* name;
        const LensTrace::LensTable* table;
        double rho;
        bool cut;
    };
    const Fixture fixtures[] = {
        { "pupil phase", phaseTable.get(), 0., false },
        { "coma", comaTable.get(), 0.7, false },
        { "cat-eye", catEyeTable.get(), 1., true },
    };
    const double u = -0.5;
    const double rInf = 48.;
    for (const Fixture& f : fixtures) {
        bool cuts = false;
        const BokehKernel exact = meshKernel(*f.table, u, f.rho, rInf, true, &cuts);
        const BokehKernel gathered = meshKernel(*f.table, u, f.rho, rInf, false);
        if (f.cut) {
            EXPECT_TRUE(cuts) << f.name;
        }
        ASSERT_EQ(exact.haloX(), gathered.haloX()) << f.name;
        ASSERT_EQ(exact.haloY(), gathered.haloY()) << f.name;
        EXPECT_EQ(exact.tracedQuantised().weights(), gathered.weights()) << f.name;
        EXPECT_NEAR(kernelSum(gathered), 1., 1e-5) << f.name;

        const KernelMoments e = kernelMoments(exact);
        const KernelMoments g = kernelMoments(gathered);
        ASSERT_GT(std::hypot(e.x, e.y), 1.) << f.name << ": the fixture must move the light measurably";
        const double kept = centroidKept(g, e);
        EXPECT_GE(kept, 0.95) << f.name;
        EXPECT_LE(kept, 1.05) << f.name;
        EXPECT_NEAR(g.spread / e.spread, 1., 0.02) << f.name;

        const BokehKernel coarse = exact.quantised(BokehKernel::kTextureLevels);
        const KernelMoments c = kernelMoments(coarse);
        const std::size_t coarseRuns = coarse.runs().size();
        const std::size_t gatheredRuns = gathered.runs().size();
        std::printf("%s: centroid (%.3f, %.3f) px, kept %.4f traced, %.4f at %d levels; spread %+.4f, %+.4f; "
                    "runs %zu traced, %zu at %d levels (x%.2f), exact %zu\n",
                    f.name, e.x, e.y, kept, centroidKept(c, e), BokehKernel::kTextureLevels, g.spread / e.spread - 1.,
                    c.spread / e.spread - 1., gatheredRuns, coarseRuns, BokehKernel::kTextureLevels,
                    coarseRuns ? (double)gatheredRuns / (double)coarseRuns : 0., exact.runs().size());
    }
}

namespace {
// tracedQuantised() as a plain search over every candidate on the whole window, the choice the
// faster search must make for every kernel.
struct ReferenceMoments {
    double x = 0.;
    double y = 0.;
    double spread = 0.;
};

ReferenceMoments
referenceMoments(const std::vector<float>& weights,
                 int haloX,
                 int haloY)
{
    const int w = 2 * haloX + 1;
    double sum = 0., mx = 0., my = 0., mrr = 0.;

    for (int dy = -haloY; dy <= haloY; ++dy) {
        const float* row = &weights[(std::size_t)(dy + haloY) * w];
        for (int dx = -haloX; dx <= haloX; ++dx) {
            const double v = row[dx + haloX];
            sum += v;
            mx += v * dx;
            my += v * dy;
            mrr += v * ((double)dx * dx + (double)dy * dy);
        }
    }
    ReferenceMoments m;
    if (sum > 0.) {
        m.x = mx / sum;
        m.y = my / sum;
        m.spread = mrr / sum - m.x * m.x - m.y * m.y;
    }

    return m;
}

constexpr int kReferenceHarmonics = 6;

struct ReferenceHarmonics {
    std::complex<double> h[kReferenceHarmonics + 1];
    double reach[kReferenceHarmonics + 1] = {};
};

ReferenceHarmonics
referenceHarmonics(const std::vector<float>& weights,
                   int haloX,
                   int haloY,
                   double cx,
                   double cy)
{
    const int w = 2 * haloX + 1;
    ReferenceHarmonics out;
    double sum = 0.;

    for (int dy = -haloY; dy <= haloY; ++dy) {
        const float* row = &weights[(std::size_t)(dy + haloY) * w];
        for (int dx = -haloX; dx <= haloX; ++dx) {
            const double v = row[dx + haloX];
            if (v == 0.) {
                continue;
            }
            sum += v;
            const std::complex<double> z((double)dx - cx, (double)dy - cy);
            const double r = std::abs(z);
            std::complex<double> zm = z;
            double rm = r;
            for (int m = 2; m <= kReferenceHarmonics; ++m) {
                zm *= z;
                rm *= r;
                out.h[m] += v * zm;
                out.reach[m] += v * rm;
            }
        }
    }
    if (sum > 0.) {
        for (int m = 2; m <= kReferenceHarmonics; ++m) {
            out.h[m] /= sum;
            out.reach[m] /= sum;
        }
    }

    return out;
}

std::size_t
referenceRunCount(const std::vector<float>& weights,
                  int width)
{
    std::size_t n = 0;

    for (std::size_t start = 0; start + width <= weights.size(); start += width) {
        for (int k = 0; k < width; ++k) {
            const float v = weights[start + k];
            if ((v != 0.f) && ((k == 0) || (v != weights[start + k - 1]))) {
                ++n;
            }
        }
    }

    return n;
}

std::vector<float>
referenceOctaveRounded(const std::vector<float>& weights,
                       float peak,
                       int steps,
                       int octaves,
                       int linear)
{
    std::vector<float> out(weights.size(), 0.f);
    const double linearStep = (double)peak / linear;

    for (std::size_t i = 0; i < weights.size(); ++i) {
        const float w = weights[i];
        if (!(w > 0.f)) {
            continue;
        }
        const int octave = std::clamp(std::ilogb((double)peak / (double)w), 0, octaves);
        const double step = std::min(linearStep, std::ldexp((double)peak / steps, -(octave + 1)));
        out[i] = (float)(std::round(w / step) * step);
    }

    return out;
}

bool
referenceNormalise(std::vector<float>* weights)
{
    double sum = 0.;

    for (float w : *weights) {
        sum += w;
    }
    if (!(sum > 0.) || !std::isfinite(sum)) {
        return false;
    }
    for (float& w : *weights) {
        w = (float)(w / sum);
    }

    return true;
}

std::vector<float>
referenceTracedQuantised(const BokehKernel& kernel)
{
    const std::vector<float>& weights = kernel.weights();
    if (kernel.isIdentity()) {
        return weights;
    }
    float peak = 0.f;
    for (float w : weights) {
        peak = std::max(peak, w);
    }
    if (!(peak > 0.f)) {
        return weights;
    }
    const int haloX = kernel.haloX();
    const int haloY = kernel.haloY();
    const int w = kernel.width();
    const ReferenceMoments exact = referenceMoments(weights, haloX, haloY);
    const double shiftTolerance = 0.02 * std::hypot(exact.x, exact.y) + 0.02;
    const double spreadTolerance = 0.015 * exact.spread;
    const ReferenceHarmonics exactShape = referenceHarmonics(weights, haloX, haloY, exact.x, exact.y);
    const auto keepsShape = [&](const std::vector<float>& candidate) {
        const ReferenceHarmonics shape = referenceHarmonics(candidate, haloX, haloY, exact.x, exact.y);
        for (int m = 2; m <= kReferenceHarmonics; ++m) {
            if (std::abs(shape.h[m] - exactShape.h[m]) > 0.01 * exactShape.reach[m]) {
                return false;
            }
        }

        return true;
    };
    std::vector<float> best = weights;
    std::size_t bestRuns = referenceRunCount(weights, w);
    for (const int steps : { 2, 3, 4 }) {
        for (const int octaves : { 4, 6, 8, 10, 12, 16, 20 }) {
            std::vector<float> candidate = referenceOctaveRounded(weights, peak, steps, octaves, BokehKernel::kTextureLevels);
            if (!referenceNormalise(&candidate)) {
                continue;
            }
            const ReferenceMoments m = referenceMoments(candidate, haloX, haloY);
            if ((std::hypot(m.x - exact.x, m.y - exact.y) > shiftTolerance) || (std::abs(m.spread - exact.spread) > spreadTolerance) || !keepsShape(candidate)) {
                continue;
            }
            const std::size_t runs = referenceRunCount(candidate, w);
            if (runs < bestRuns) {
                best = std::move(candidate);
                bestRuns = runs;
            }
            break;
        }
    }

    return best;
}
} // anonymous namespace

// The rounding of traced kernels searches only the candidates that can change its choice, over the
// box of their light: across lenses, defocus, field and size it chooses as the whole search does.
TEST(BokehKernel, TracedQuantisationChoosesAsTheFullSearch)
{
    Optics::PupilTerms coma;
    coma.coma = -0.8;
    const std::shared_ptr<const LensTrace::LensTable> comaTable = draftDoubleGauss(coma);
    const std::shared_ptr<const LensTrace::LensTable> phaseTable = draftDoubleGauss(rampPhase(1.));
    const std::shared_ptr<const LensTrace::LensTable> gaussTable = doubleGauss();
    ASSERT_TRUE(comaTable != nullptr);
    ASSERT_TRUE(phaseTable != nullptr);
    ASSERT_TRUE(gaussTable != nullptr);

    const std::pair<const char*, const LensTrace::LensTable*> tables[] = {
        { "pupil phase", phaseTable.get() },
        { "coma", comaTable.get() },
        { "double gauss", gaussTable.get() },
    };
    int compared = 0;
    int rounded = 0;
    for (const auto& table : tables) {
        for (const double u : { -1., -0.5, -0.15, 0.3, 0.9 }) {
            for (const double rho : { 0., 0.5, 0.8, 1. }) {
                for (const double rInf : { 6., 20., 48. }) {
                    for (const bool mesh : { true, false }) {
                        std::unique_ptr<LensTrace::KernelLookup> lookup(new LensTrace::KernelLookup());
                        if (mesh) {
                            table.second->lookupAtAngle(u, rho, 1, 0.3, lookup.get());
                        } else {
                            table.second->lookup(u, rho, 1, lookup.get());
                        }
                        BokehTracedParams traced;
                        traced.fieldX = rho * std::cos(0.3);
                        traced.fieldY = rho * std::sin(0.3);
                        traced.beyondFocus = u > 0.;
                        traced.radiusAtInfinityX = rInf;
                        traced.radiusAtInfinityY = rInf;
                        const double r = std::abs(u) * rInf;
                        const BokehKernel exact = BokehKernel::fromTracedExact(*lookup, r, r, BokehShapeParams(), traced);
                        const std::vector<float> expected = referenceTracedQuantised(exact);
                        const BokehKernel chosen = exact.tracedQuantised();
                        EXPECT_EQ(chosen.haloX(), exact.haloX()) << table.first << " " << u << " " << rho << " " << rInf << " " << mesh;
                        EXPECT_EQ(chosen.haloY(), exact.haloY()) << table.first << " " << u << " " << rho << " " << rInf << " " << mesh;
                        EXPECT_TRUE(chosen.weights() == expected) << table.first << " " << u << " " << rho << " " << rInf << " " << mesh;
                        ++compared;
                        rounded += (expected != exact.weights()) ? 1 : 0;
                    }
                }
            }
        }
    }
    for (const double radius : { 3., 11.5, 40. }) {
        BokehShapeParams disc;
        const BokehKernel exact = BokehKernel::shaped(disc, radius, radius * 0.7);
        EXPECT_TRUE(exact.tracedQuantised().weights() == referenceTracedQuantised(exact)) << radius;
    }
    // The spread must reach kernels the search rounds, not only ones it keeps exact.
    EXPECT_GT(rounded, 0);
    std::printf("%d of %d traced kernels rounded\n", rounded, compared);
}

namespace {

LensAberration
denseCells()
{
    LensAberrationParams params;
    params.perCell = true;
    params.cellSize = kLensCellSize;
    params.coverage = 1.;

    return LensAberration(params, RectI(0, 0, 400, 300), 1., 1., 1.);
}

BokehRunCache::TracedKey
denseTestKey(uint64_t table)
{
    BokehRunCache::TracedKey key;
    key.table = table;
    key.u = -0.5;
    key.rho = 0.9;
    key.traced.radiusAtInfinityX = 6.;
    key.traced.radiusAtInfinityY = 6.;

    return key;
}

BokehDenseKernel
oneTap()
{
    BokehDenseKernel dense;
    dense.weights.assign(1, 1.f);

    return dense;
}

} // anonymous namespace

// A cell's dense kernel is fromTracedExact() of the cell's own lookup, unrounded, with the centre
// its exact runs give, and Kernel Precision, which only rounds runs, does not change it.
TEST(TracedDenseKernel, IsFromTracedExactOfTheCellsLookup)
{
    const std::shared_ptr<const LensTrace::LensTable> table = doubleGauss();
    ASSERT_NE(table, nullptr);
    const LensAberration cells = denseCells();
    const TracedLensSettings settings {};
    const BokehShapeParams shape {};
    const int group = 1;
    const int i = 3;
    const int j = -2;
    const double u = -0.5;
    const double radius = 8.;
    const double infinity = 16.;
    const int cap = 40;
    BokehRunCache cache;
    const BokehRunCache::Dense dense = tracedKernelDense(*table, settings, cells, shape, cache, u, radius, radius, infinity, infinity, cap, cap, group, i, j);
    ASSERT_TRUE(bool(dense));

    const double stopScale = tracedStopScale(*table, settings);
    double px = 0.;
    double py = 0.;
    cells.cellPosition(i, j, &px, &py);
    const double frameRadius = std::hypot(px, py);
    px /= tracedDesqueeze(*table, settings);
    LensTrace::LobeLookup lobes;
    lobes.frameRadius = frameRadius;
    std::unique_ptr<LensTrace::KernelLookup> lookup(new LensTrace::KernelLookup());
    if (table->fieldGrid()) {
        table->lookup(u, px, py, 1, lookup.get(), lobes);
    } else {
        table->lookupAtAngle(u, std::min(1., std::hypot(px, py)), 1, std::atan2(py, px), lookup.get(), lobes);
    }
    for (double& a : lookup->a) {
        a *= stopScale;
    }
    lookup->shiftX *= stopScale;
    lookup->shiftY *= stopScale;
    BokehShapeParams iris = shape;
    iris.maskChannel = group;
    BokehTracedParams traced;
    traced.character = settings.character;
    traced.clipSoftness = settings.clipSoftness;
    traced.fieldX = px;
    traced.fieldY = py;
    traced.beyondFocus = false;
    traced.radiusAtInfinityX = stopScale * infinity;
    traced.radiusAtInfinityY = stopScale * infinity;
    traced.maxHaloX = cap;
    traced.maxHaloY = cap;
    const BokehKernel exact = BokehKernel::fromTracedExact(*lookup, radius, radius, iris, traced);

    EXPECT_EQ(exact.haloX(), dense->haloX);
    EXPECT_EQ(exact.haloY(), dense->haloY);
    EXPECT_TRUE(exact.weights() == dense->weights);
    const LensCellCentre centre = lensCellCentre(exact.runs(), cap, cap);
    EXPECT_EQ(centre.x, dense->centre.x);
    EXPECT_EQ(centre.y, dense->centre.y);
    EXPECT_EQ(centre.loX, dense->centre.loX);
    EXPECT_EQ(centre.hiX, dense->centre.hiX);
    EXPECT_EQ(centre.loY, dense->centre.loY);
    EXPECT_EQ(centre.hiY, dense->centre.hiY);

    const std::size_t builds = cache.buildCount();
    TracedLensSettings fast = settings;
    fast.fastKernels = true;
    EXPECT_EQ(dense, tracedKernelDense(*table, fast, cells, shape, cache, u, radius, radius, infinity, infinity, cap, cap, group, i, j));
    EXPECT_EQ(builds, cache.buildCount());
}

// Tiles asking for one dense kernel at once build it once and all get that build; a dense kernel
// and the runs of the same key are kept apart.
TEST(TracedDenseKernel, ConcurrentRequestsBuildOnce)
{
    BokehRunCache cache;
    const BokehRunCache::TracedKey key = denseTestKey(1);
    std::atomic<int> calls(0);
    const auto build = [&calls]() {
        ++calls;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

        return oneTap();
    };

    const int count = 8;
    std::vector<BokehRunCache::Dense> got(count);
    std::vector<std::thread> tiles;
    for (int t = 0; t < count; ++t) {
        tiles.emplace_back([&, t] {
            got[t] = cache.tracedDense(BokehShapeParams(), 3., 3., key, build);
        });
    }
    for (std::thread& t : tiles) {
        t.join();
    }
    EXPECT_EQ(1, calls.load());
    EXPECT_EQ(1u, cache.buildCount());
    for (const BokehRunCache::Dense& dense : got) {
        EXPECT_TRUE(bool(dense));
        EXPECT_EQ(got[0], dense);
    }

    BokehRunCache::TracedKey other = key;
    other.table = 2;
    EXPECT_NE(cache.tracedDense(BokehShapeParams(), 3., 3., other, build), got[0]);
    other = key;
    other.traced.fastRounding = !key.traced.fastRounding;
    EXPECT_EQ(cache.tracedDense(BokehShapeParams(), 3., 3., other, build), got[0]);
    EXPECT_EQ(2, calls.load());

    const BokehRunCache::Runs runs = cache.tracedRuns(BokehShapeParams(), 3., 3., key, []() {
        return std::vector<BokehRun>(1, BokehRun());
    });
    EXPECT_TRUE(bool(runs));
    EXPECT_EQ(3u, cache.buildCount());
    EXPECT_EQ(cache.tracedDense(BokehShapeParams(), 3., 3., key, build), got[0]);
    EXPECT_EQ(2, calls.load());
}

// A dense build that throws leaves nothing behind, so that the next request builds again.
TEST(TracedDenseKernel, AFailedBuildIsNotKept)
{
    BokehRunCache cache;
    const BokehRunCache::TracedKey key = denseTestKey(4);
    bool threw = false;
    try {
        (void)cache.tracedDense(BokehShapeParams(), 3., 3., key, []() -> BokehDenseKernel {
            throw std::bad_alloc();
        });
    } catch (const std::bad_alloc&) {
        threw = true;
    }
    EXPECT_TRUE(threw);
    const BokehRunCache::Dense dense = cache.tracedDense(BokehShapeParams(), 3., 3., key, oneTap);
    EXPECT_TRUE(bool(dense));
    EXPECT_EQ(1u, cache.buildCount());
}

// A request waiting on another's build of its dense kernel returns null once cancelled, while the
// build goes on and still lands in the cache for the next request.
TEST(TracedDenseKernel, AWaitingRequestReturnsWhenCancelled)
{
    struct Shared {
        BokehRunCache cache;
        BokehRunCache::TracedKey key;
        std::atomic<bool> building { false };
        std::atomic<bool> release { false };
        std::atomic<bool> builderDone { false };
        std::atomic<bool> waiterDone { false };
        BokehRunCache::Dense built, waited;
    };
    const std::shared_ptr<Shared> sh = std::make_shared<Shared>();
    sh->key = denseTestKey(3);

    // Detached, holding the shared state, so that a hang fails the test instead of blocking it.
    std::thread([sh] {
        sh->built = sh->cache.tracedDense(BokehShapeParams(), 3., 3., sh->key, [sh]() {
            sh->building = true;
            while (!sh->release.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }

            return oneTap();
        });
        sh->builderDone = true;
    }).detach();
    const auto until = [](const std::function<bool()>& done) {
        const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!done() && (std::chrono::steady_clock::now() < deadline)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        return done();
    };
    Shared* const raw = sh.get();
    const bool building = until([raw] { return raw->building.load(); });
    if (building) {
        std::thread([sh] {
            const auto rebuild = []() -> BokehDenseKernel {
                ADD_FAILURE() << "a second build of a kernel already building";

                return oneTap();
            };
            sh->waited = sh->cache.tracedDense(BokehShapeParams(), 3., 3., sh->key, rebuild, [] { return true; });
            sh->waiterDone = true;
        }).detach();
    }
    const bool returned = building && until([raw] { return raw->waiterDone.load(); });
    sh->release = true;
    ASSERT_TRUE(building);
    EXPECT_TRUE(returned) << "the cancelled request still waits on the build";
    ASSERT_TRUE(until([raw] { return raw->builderDone.load(); }));
    EXPECT_FALSE(bool(sh->waited));
    ASSERT_TRUE(bool(sh->built));
    EXPECT_EQ(sh->cache.tracedDense(BokehShapeParams(), 3., 3., sh->key, oneTap), sh->built);
    EXPECT_EQ(1u, sh->cache.buildCount());
}
