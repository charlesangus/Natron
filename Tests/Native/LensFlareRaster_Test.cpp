/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <numbers>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/Nodes/Generator/LensFlareGhosts.h"
#include "Engine/Nodes/Generator/LensFlareRaster.h"
#include "Engine/Optics/Spectral.h"

using namespace Natron::LensFlareRaster;
using Natron::LensFlareGhosts::DiscMesh;
using Natron::LensFlareGhosts::GhostMesh;
using Natron::LensFlareGhosts::GhostWavelengthMesh;
using Natron::LensFlareGhosts::Vec2;
using Natron::Optics::Rgb;

namespace {

constexpr int kSize = 100;

// A 100 x 100 format on a 100 mm film: one mm is one pixel and the film's centre is pixel (50, 50).
RasterSettings
unitSettings()
{
    RasterSettings s;
    s.format = { 0., 0., (double)kSize, (double)kSize };
    s.sensorWidthMm = kSize;
    s.window = { 0, 0, kSize, kSize };

    return s;
}

// A mesh with every vertex at unit intensity and reflectance, inside the housing and at the stop's
// centre. pixels are buffer coordinates under unitSettings(); wavelength w moves them by w * shift.
GhostMesh
meshAt(int ghostIndex,
       const std::vector<Vec2>& pixels,
       const std::vector<int>& indices,
       int wavelengths = 1,
       Vec2 shift = Vec2())
{
    GhostMesh mesh;
    mesh.ghostIndex = ghostIndex;
    mesh.indices = indices;
    mesh.wavelengths.resize(wavelengths);
    for (int w = 0; w < wavelengths; ++w) {
        GhostWavelengthMesh& m = mesh.wavelengths[w];
        for (const Vec2& p : pixels) {
            m.position.push_back(Vec2 { p.x - kSize / 2. + w * shift.x, p.y - kSize / 2. + w * shift.y });
        }
        m.intensity.assign(pixels.size(), 1.f);
        m.reflectance.assign(pixels.size(), 1.f);
        m.rrel.assign(pixels.size(), 0.f);
        m.stop.assign(pixels.size(), Vec2());
    }

    return mesh;
}

GhostMesh
discAt(int ghostIndex,
       double cx,
       double cy,
       double radius,
       int divisions,
       int wavelengths = 1,
       Vec2 shift = Vec2())
{
    std::vector<Vec2> pixels = DiscMesh::vertices(radius, divisions);
    for (Vec2& p : pixels) {
        p.x += cx;
        p.y += cy;
    }
    std::vector<int> indices;
    for (const std::array<int, 3>& t : DiscMesh::triangles(divisions)) {
        indices.insert(indices.end(), t.begin(), t.end());
    }

    return meshAt(ghostIndex, pixels, indices, wavelengths, shift);
}

double
regularPolygonArea(double radius,
                   int sides)
{
    return 0.5 * sides * radius * radius * std::sin(2. * std::numbers::pi / sides);
}

// A flat white disc filling the image's [-1, 1] square.
struct WhiteDisc {
    static constexpr int kRes = 64;
    std::vector<float> pixels;

    WhiteDisc()
        : pixels(kRes * kRes, 0.f)
    {
        for (int y = 0; y < kRes; ++y) {
            for (int x = 0; x < kRes; ++x) {
                const double u = (x + 0.5) / kRes * 2. - 1.;
                const double v = (y + 0.5) / kRes * 2. - 1.;
                pixels[y * kRes + x] = u * u + v * v <= 1. ? 1.f : 0.f;
            }
        }
    }

    GhostImage image() const
    {
        GhostImage i;
        i.pixels = pixels.data();
        i.width = kRes;
        i.height = kRes;

        return i;
    }
};

std::vector<float>
render(const std::vector<GhostMesh>& meshes,
       const RasterSettings& settings,
       const std::vector<Rgb>& colours = { Rgb { 1., 1., 1. } },
       int threads = 4)
{
    const WhiteDisc disc;
    std::vector<float> rgb((size_t)settings.window.width() * settings.window.height() * 3, 0.f);
    EXPECT_TRUE(rasteriseGhosts(meshes, disc.image(), colours, settings, threads, std::function<bool()>(), rgb.data()));

    return rgb;
}

double
channelSum(const std::vector<float>& rgb,
           int channel)
{
    double sum = 0.;
    for (size_t i = channel; i < rgb.size(); i += 3) {
        sum += rgb[i];
    }

    return sum;
}

float
red(const std::vector<float>& rgb,
    int x,
    int y,
    int width = kSize)
{
    return rgb[((size_t)y * width + x) * 3];
}

} // namespace

TEST(LensFlareRaster, SampleCountsAndWavelengths)
{
    EXPECT_EQ(sampleCount(0, 3), 0);
    EXPECT_EQ(sampleCount(1, 3), 1);
    EXPECT_EQ(sampleCount(5, 1), 5);
    EXPECT_EQ(sampleCount(3, 2), 5);

    const std::vector<double> nm = sampleWavelengths({ 400., 500., 600. }, 2);
    ASSERT_EQ(nm.size(), 5u);
    EXPECT_DOUBLE_EQ(nm[0], 400.);
    EXPECT_DOUBLE_EQ(nm[1], 450.);
    EXPECT_DOUBLE_EQ(nm[2], 500.);
    EXPECT_DOUBLE_EQ(nm[3], 550.);
    EXPECT_DOUBLE_EQ(nm[4], 600.);
    EXPECT_EQ(sampleWavelengths({ 560. }, 4).size(), 1u);
}

TEST(LensFlareRaster, SampleColoursScaleWithIntensityAndTint)
{
    const std::vector<double> traced = Natron::Optics::sampleWavelengths(5);
    std::vector<Rgb> unit;
    std::vector<Rgb> tinted;
    ASSERT_TRUE(sampleColours(traced, 2, "D65", Natron::Optics::kXyzD65ToRec709, Natron::Optics::SpectralWhite::Physical,
                              Rgb { 1., 1., 1. }, 1., &unit));
    ASSERT_TRUE(sampleColours(traced, 2, "D65", Natron::Optics::kXyzD65ToRec709, Natron::Optics::SpectralWhite::Physical,
                              Rgb { 2., 1., 0. }, 3., &tinted));
    ASSERT_EQ(unit.size(), (size_t)sampleCount(5, 2));
    ASSERT_EQ(tinted.size(), unit.size());
    for (size_t i = 0; i < unit.size(); ++i) {
        EXPECT_NEAR(tinted[i][0], 6. * unit[i][0], 1e-12);
        EXPECT_NEAR(tinted[i][1], 3. * unit[i][1], 1e-12);
        EXPECT_EQ(tinted[i][2], 0.);
    }
    std::vector<Rgb> none;
    EXPECT_FALSE(sampleColours(traced, 1, "no such illuminant", Natron::Optics::kXyzD65ToRec709,
                               Natron::Optics::SpectralWhite::Physical, Rgb { 1., 1., 1. }, 1., &none));
}

TEST(LensFlareRaster, UnitTriangleSumsToItsArea)
{
    const Vec2 a { 10.2, 12.7 }, b { 80.6, 20.1 }, c { 35.3, 88.4 };
    const double area = std::fabs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) / 2.;
    const std::vector<float> rgb = render({ meshAt(0, { a, b, c }, { 0, 1, 2 }) }, unitSettings());
    EXPECT_NEAR(channelSum(rgb, 0), area, 0.01 * area);
    EXPECT_NEAR(channelSum(rgb, 1), area, 0.01 * area);
    EXPECT_NEAR(channelSum(rgb, 2), area, 0.01 * area);
    EXPECT_FLOAT_EQ(red(rgb, 40, 40), 1.f);
    EXPECT_EQ(red(rgb, 5, 5), 0.f);
    EXPECT_EQ(red(rgb, 90, 90), 0.f);

    // Wound the other way, the same pixels.
    const std::vector<float> flipped = render({ meshAt(0, { a, c, b }, { 0, 1, 2 }) }, unitSettings());
    EXPECT_EQ(std::memcmp(rgb.data(), flipped.data(), rgb.size() * sizeof(float)), 0);
}

TEST(LensFlareRaster, SharedEdgesCoverEachPixelOnce)
{
    // Corners and diagonal on pixel centres: every tie goes to exactly one triangle.
    const std::vector<Vec2> square { { 10.5, 10.5 }, { 40.5, 10.5 }, { 40.5, 40.5 }, { 10.5, 40.5 } };
    for (const std::vector<int>& split : { std::vector<int> { 0, 1, 2, 0, 2, 3 }, std::vector<int> { 0, 1, 3, 1, 2, 3 } }) {
        const std::vector<float> rgb = render({ meshAt(0, square, split) }, unitSettings());
        int covered = 0;
        for (size_t i = 0; i < rgb.size(); i += 3) {
            EXPECT_TRUE(rgb[i] == 0.f || rgb[i] == 1.f) << "pixel " << i / 3 << " = " << rgb[i];
            covered += rgb[i] == 1.f;
        }
        EXPECT_EQ(covered, 30 * 30);
    }

    // Every vertex of a disc is shared by up to six triangles.
    const GhostMesh disc = discAt(0, 50.25, 49.75, 40., 9);
    const std::vector<float> rgb = render({ disc }, unitSettings());
    for (size_t i = 0; i < rgb.size(); i += 3) {
        EXPECT_LE(rgb[i], 1.f + 1e-5f) << "pixel " << i / 3;
    }
    for (int y = 25; y < 75; ++y) {
        for (int x = 25; x < 75; ++x) {
            EXPECT_NEAR(red(rgb, x, y), 1.f, 1e-5f) << x << ", " << y;
        }
    }
}

TEST(LensFlareRaster, SupersamplingPreservesEnergy)
{
    const GhostMesh disc = discAt(0, 50.37, 49.21, 37.3, 8);
    RasterSettings settings = unitSettings();
    const double single = channelSum(render({ disc }, settings), 0);
    settings.supersample = true;
    const double doubled = channelSum(render({ disc }, settings), 0);
    const double area = regularPolygonArea(37.3, 6 * 8);
    EXPECT_NEAR(single, area, 0.01 * area);
    EXPECT_NEAR(doubled, single, 0.005 * single);
}

TEST(LensFlareRaster, RenderScaleRastersAtTheScaledResolution)
{
    const GhostMesh disc = discAt(0, 50.37, 49.21, 37.3, 8);
    RasterSettings settings = unitSettings();
    settings.renderScale = 0.5;
    settings.window = { 0, 0, kSize / 2, kSize / 2 };
    const double area = regularPolygonArea(37.3, 6 * 8) / 4.;
    EXPECT_NEAR(channelSum(render({ disc }, settings), 0), area, 0.01 * area);
}

TEST(LensFlareRaster, WindowOffsetsThePixels)
{
    const GhostMesh disc = discAt(0, 50., 50., 10., 4);
    const std::vector<float> full = render({ disc }, unitSettings());
    RasterSettings settings = unitSettings();
    settings.window = { 30, 40, 70, 60 };
    const std::vector<float> part = render({ disc }, settings);
    for (int y = 0; y < 20; ++y) {
        for (int x = 0; x < 40; ++x) {
            EXPECT_FLOAT_EQ(red(part, x, y, 40), red(full, x + 30, y + 40)) << x << ", " << y;
        }
    }
}

TEST(LensFlareRaster, IsolateKeepsOneGhost)
{
    const GhostMesh left = discAt(3, 25., 50., 15., 6);
    const GhostMesh right = discAt(7, 75., 50., 20., 6);
    RasterSettings settings = unitSettings();
    const std::vector<float> both = render({ left, right }, settings);
    const std::vector<float> rightAlone = render({ right }, settings);
    settings.isolateGhost = 7;
    const std::vector<float> isolated = render({ left, right }, settings);
    EXPECT_EQ(std::memcmp(isolated.data(), rightAlone.data(), isolated.size() * sizeof(float)), 0);
    EXPECT_GT(channelSum(isolated, 0), 0.);
    settings.isolateGhost = 3;
    const double leftEnergy = channelSum(render({ left, right }, settings), 0);
    EXPECT_GT(leftEnergy, 0.);
    EXPECT_NEAR(leftEnergy + channelSum(isolated, 0), channelSum(both, 0), 1e-6);
    settings.isolateGhost = 5;
    EXPECT_EQ(channelSum(render({ left, right }, settings), 0), 0.);
}

TEST(LensFlareRaster, ResultDoesNotDependOnTheThreadCount)
{
    const GhostMesh disc = discAt(0, 48.3, 51.7, 44., 12, 3, Vec2 { 0.7, -0.4 });
    RasterSettings settings = unitSettings();
    settings.subWavelengths = 3;
    const std::vector<Rgb> colours(sampleCount(3, 3), Rgb { 0.2, 0.3, 0.5 });
    const std::vector<float> one = render({ disc }, settings, colours, 1);
    const std::vector<float> many = render({ disc }, settings, colours, 8);
    EXPECT_GT(channelSum(one, 2), 0.);
    EXPECT_EQ(std::memcmp(one.data(), many.data(), one.size() * sizeof(float)), 0);
}

TEST(LensFlareRaster, SubWavelengthsAddOneDrawPerSample)
{
    const GhostMesh disc = discAt(0, 50.3, 49.6, 30., 6, 2, Vec2 { 4., 0. });
    RasterSettings settings = unitSettings();
    const double area = regularPolygonArea(30., 36);
    EXPECT_NEAR(channelSum(render({ disc }, settings, { Rgb { 1., 1., 1. }, Rgb { 1., 1., 1. } }), 0), 2. * area, 0.01 * 2. * area);
    settings.subWavelengths = 4;
    const std::vector<Rgb> colours(sampleCount(2, 4), Rgb { 1., 1., 1. });
    EXPECT_NEAR(channelSum(render({ disc }, settings, colours), 0), 5. * area, 0.01 * 5. * area);
    // Colours for another sample count draw nothing.
    EXPECT_EQ(channelSum(render({ disc }, settings, { Rgb { 1., 1., 1. } }), 0), 0.);
}

TEST(LensFlareRaster, HousingApertureAndWeightsDimFragments)
{
    GhostMesh disc = discAt(0, 50., 50., 30., 6);
    std::vector<float> rgb = render({ disc }, unitSettings(), { Rgb { 0.5, 2., 0. } });
    EXPECT_FLOAT_EQ(red(rgb, 50, 50), 0.5f);
    EXPECT_FLOAT_EQ(rgb[(50 * kSize + 50) * 3 + 1], 2.f);
    EXPECT_EQ(rgb[(50 * kSize + 50) * 3 + 2], 0.f);

    disc.wavelengths[0].rrel.assign(disc.wavelengths[0].rrel.size(), 1.01f);
    EXPECT_EQ(channelSum(render({ disc }, unitSettings()), 0), 0.);

    disc = discAt(0, 50., 50., 30., 6);
    disc.wavelengths[0].stop.assign(disc.wavelengths[0].stop.size(), Vec2 { 0.9, 0.9 });
    EXPECT_EQ(channelSum(render({ disc }, unitSettings()), 0), 0.);

    disc = discAt(0, 50., 50., 30., 6);
    disc.wavelengths[0].reflectance.assign(disc.wavelengths[0].reflectance.size(), 0.25f);
    disc.wavelengths[0].intensity.assign(disc.wavelengths[0].intensity.size(), 2.f);
    rgb = render({ disc }, unitSettings());
    EXPECT_FLOAT_EQ(red(rgb, 50, 50), 0.5f);
}

TEST(LensFlareRaster, WireframeDrawsOnlyEdges)
{
    const std::vector<Vec2> square { { 10.2, 10.3 }, { 60.1, 10.4 }, { 60.3, 60.2 }, { 10.1, 60.3 } };
    RasterSettings settings = unitSettings();
    settings.wireframe = true;
    const std::vector<float> rgb = render({ meshAt(0, square, { 0, 1, 2, 0, 2, 3 }) }, settings);
    EXPECT_EQ(red(rgb, 20, 40), 0.f);
    EXPECT_GT(red(rgb, 30, 10), 0.f);
    EXPECT_GT(red(rgb, 10, 30), 0.f);
    EXPECT_GT(red(rgb, 35, 35), 0.f);
    const double sum = channelSum(rgb, 0);
    EXPECT_GT(sum, 200.);
    EXPECT_LT(sum, 400.);
}

TEST(LensFlareRaster, PixelAspectRatioWidensPixelsNotTheFilm)
{
    RasterSettings settings;
    settings.format = { 0., 0., 100., 100. };
    settings.sensorWidthMm = 100.;
    settings.pixelAspectRatio = 2.;
    settings.window = { 0, 0, 50, 100 };

    // 20 mm right of the film's centre is 10 pixels right of pixel column 25 with pixels twice as wide.
    const std::vector<float> rgb = render({ discAt(0, 70., 50., 10., 6) }, settings);
    double sum = 0.;
    double weightedX = 0.;
    for (int y = 0; y < 100; ++y) {
        for (int x = 0; x < 50; ++x) {
            const double v = red(rgb, x, y, 50);
            sum += v;
            weightedX += v * (x + 0.5);
        }
    }
    ASSERT_GT(sum, 0.);
    EXPECT_NEAR(weightedX / sum, 35., 0.2);
    EXPECT_GT(red(rgb, 35, 50, 50), 0.f);
    EXPECT_EQ(red(rgb, 45, 50, 50), 0.f);
}

TEST(LensFlareRaster, AbortStopsTheRaster)
{
    const GhostMesh disc = discAt(0, 50., 50., 30., 6);
    const WhiteDisc white;
    std::vector<float> rgb((size_t)kSize * kSize * 3, 0.f);
    EXPECT_FALSE(rasteriseGhosts({ disc }, white.image(), { Rgb { 1., 1., 1. } }, unitSettings(), 4, [] { return true; }, rgb.data()));
}

namespace {

// Every vertex of an n x n grid on the segment from (12, 38.3) to (88, 59.7): a ghost whose image
// has collapsed to a tilted line, each of its 2 * n * n triangles carrying cellArea of light.
GhostMesh
collapsedGrid(int n,
              double cellArea)
{
    std::vector<Vec2> pixels;
    for (int j = 0; j <= n; ++j) {
        for (int i = 0; i <= n; ++i) {
            const double t = (i + 0.37 * j) / (n * 1.37);
            pixels.push_back(Vec2 { 12. + 76. * t, 38.3 + 21.4 * t });
        }
    }
    std::vector<int> indices;
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const int a = j * (n + 1) + i;
            indices.insert(indices.end(), { a, a + 1, a + n + 2, a, a + n + 2, a + n + 1 });
        }
    }
    GhostMesh mesh = meshAt(0, pixels, indices);
    mesh.triangleArea = cellArea;

    return mesh;
}

// A triangle of zero height along y = 50.2, carrying 2.5 mm squared of light.
GhostMesh
flatTriangle()
{
    GhostMesh mesh = meshAt(0, { { 20.3, 50.2 }, { 80.6, 50.2 }, { 47.1, 50.2 } }, { 0, 1, 2 });
    mesh.triangleArea = 2.5;

    return mesh;
}

int
litRows(const std::vector<float>& rgb)
{
    int rows = 0;
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            if (red(rgb, x, y) > 0.f) {
                ++rows;
                break;
            }
        }
    }

    return rows;
}

} // namespace

TEST(LensFlareRaster, CollapsedGhostKeepsItsLight)
{
    const int n = 8;
    const double cellArea = 0.25;
    GhostMesh mesh = collapsedGrid(n, cellArea);
    mesh.sourceJacobian = { 0., 0., 0., 50. };
    const double beam = cellArea * 2 * n * n;
    for (double size : { 0., 0.05, 0.1 }) {
        RasterSettings settings = unitSettings();
        settings.lightSize = size;
        const std::vector<float> rgb = render({ mesh }, settings);
        EXPECT_NEAR(channelSum(rgb, 0), beam, 0.03 * beam) << "light size " << size;
    }
}

TEST(LensFlareRaster, LineGrowsWithLightSize)
{
    // dy/dv of 50 mm per radian on a 1 px per mm film: a light of radius r spreads the line over
    // 2 * 50 * r pixels of height.
    GhostMesh mesh = flatTriangle();
    mesh.sourceJacobian = { 0., 0., 0., 50. };
    int previous = 0;
    for (double size : { 0., 0.05, 0.1, 0.2 }) {
        RasterSettings settings = unitSettings();
        settings.lightSize = size;
        const int rows = litRows(render({ mesh }, settings));
        EXPECT_GT(rows, previous) << "light size " << size;
        EXPECT_NEAR(rows, std::max(1., 2. * 50. * size), 1.5) << "light size " << size;
        previous = rows;
    }
}

TEST(LensFlareRaster, ZeroLightSizeIgnoresTheSourceJacobian)
{
    GhostMesh moving = collapsedGrid(8, 0.25);
    moving.sourceJacobian = { -248., -3.6, 2.4, 50.6 };
    GhostMesh still = moving;
    still.sourceJacobian = { 0., 0., 0., 0. };
    const std::vector<float> a = render({ moving }, unitSettings());
    const std::vector<float> b = render({ still }, unitSettings());
    EXPECT_GT(channelSum(a, 0), 0.);
    EXPECT_EQ(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)), 0);
}

TEST(LensFlareRaster, WideTrianglesAreNotWidened)
{
    const std::vector<Vec2> corners { { 10.2, 12.7 }, { 80.6, 20.1 }, { 35.3, 88.4 } };
    const GhostMesh plain = meshAt(0, corners, { 0, 1, 2 });
    GhostMesh carried = plain;
    carried.triangleArea = 1e6;
    const std::vector<float> a = render({ plain }, unitSettings());
    const std::vector<float> b = render({ carried }, unitSettings());
    EXPECT_EQ(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)), 0);
}

TEST(LensFlareRaster, HealthyTrianglesFinerThanAPixelAreNotWidened)
{
    // Triangles about 0.4 pixels across that keep the area they started with.
    const double radius = 3.;
    const int divisions = 8;
    const GhostMesh plain = discAt(0, 40.3, 51.7, radius, divisions);
    GhostMesh carried = plain;
    carried.triangleArea = DiscMesh::triangleArea(radius, divisions);
    const std::vector<float> a = render({ plain }, unitSettings());
    const std::vector<float> b = render({ carried }, unitSettings());
    EXPECT_GT(channelSum(a, 0), 0.);
    EXPECT_EQ(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)), 0);
}

TEST(LensFlareRaster, FoldsAreNotWidened)
{
    RasterSettings settings = unitSettings();
    settings.lightSize = 0.1;
    GhostMesh oneWinding = flatTriangle();
    oneWinding.sourceJacobian = { 0., 0., 0., 50. };
    oneWinding.orientations.assign(3, 1u);
    EXPECT_GT(channelSum(render({ oneWinding }, settings), 0), 0.);

    // Both windings at a corner put the triangle on a fold, where it is drawn as traced: a zero
    // height lights nothing.
    GhostMesh folded = oneWinding;
    folded.orientations[1] = 3u;
    EXPECT_EQ(channelSum(render({ folded }, settings), 0), 0.);
}
