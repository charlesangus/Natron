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

#include <map>
#include <string>

#include <gtest/gtest.h>

#include <QString>

#include "Scene/CyclesShaderTestUtils.h"
#include "Scene/ProjectionTestUtils.h"

#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING
using namespace CyclesShaderTestUtils;

/*
 * Whole materials of the kind a user builds, each rendered against a reference the user approved.
 * A failure here, with the smoke and terminal tests passing, is a change in how a look renders.
 * Every look is lit by a sun and a soft grey dome in front of a dark grey backdrop.
 */
namespace {
const char* const kNormalMap = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-normalmap.png";
// A 5 x 5 card tilted back, st running 0..1 along x and y.
const char* const kLookPlaneFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-looks-plane.usda";
const char* const kLookPlane = "/World/Plane";
// A sphere of radius 1.6 at the origin.
const char* const kLookSphereFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-looks-sphere.usda";
// The same sphere with a black and white checker card close behind it.
const char* const kLookGlassFixture = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-looks-glass.usda";
const char* const kLookSphere = "/World/Sphere";
const int kLookSize = 128;
const int kLookSamples = 32;
} // anon namespace

class USDRenderCyclesLooksTest
    : public CyclesShaderTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        CyclesShaderTest::SetUp();
        _size = kLookSize;
        std::map<std::string, PXR_NS::VtValue> settings = CyclesTestUtils::fixedSampling(kLookSamples);
        // Caustics through the glass sphere from the small sun disc are fireflies at this sample count.
        settings["cycles:integrator:caustics_reflective"] = PXR_NS::VtValue(false);
        settings["cycles:integrator:caustics_refractive"] = PXR_NS::VtValue(false);
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, settings);
    }

    // Renders the material and compares it with the reference look; it must render without a warning.
    void expectLook(const char* look)
    {
        CyclesRender rendered;
        ASSERT_TRUE(render(&rendered));
        EXPECT_TRUE(rendered.warning.empty()) << rendered.warning;
        ProjectionTestUtils::matchGoldenCrop(rendered.rgba, RectI(0, 0, _size, _size), (std::string("cycles-looks-") + look).c_str());
    }
};

// A Principled BSDF whose base colour and roughness are plates: a checkerboard fed to the builder
// reaches its image textures as natron:// textures.
TEST_F(USDRenderCyclesLooksTest, GoldenPrincipledWithPlates)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    // At the default format, the checkerboard's squares are finer than the render's pixels.
    ProjectPtr project = getApp()->getProject();
    project->setAutoSetProjectFormatEnabled(true);
    project->setOrAddProjectFormat(Format(0, 0, 256, 256, "plates", 1.));
    ASSERT_TRUE(buildGraph(kLookPlaneFixture, kLookPlane));
    NodePtr plate = createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD));
    NodePtr input = shader(PLUGINID_NATRON_INPUT);
    NodePtr color = shader("cycles_image_texture");
    NodePtr rough = shader("cycles_image_texture");
    NodePtr principled = shader("cycles_principled_bsdf");
    ASSERT_TRUE(plate && input && color && rough && principled);
    ASSERT_EQ(1, _builder->getNInputs());
    ASSERT_TRUE(_builder->connectInput(plate, 0));
    ASSERT_TRUE(connect(input, std::string(), color, "filename"));
    ASSERT_TRUE(connect(input, std::string(), rough, "filename"));
    ASSERT_TRUE(set(principled, "metallic", { 0.2 }));
    ASSERT_TRUE(connect(color, "color", principled, "base_color"));
    ASSERT_TRUE(connect(rough, "alpha", principled, "roughness"));
    ASSERT_TRUE(connectTerminal(principled, "BSDF", "cycles_surface"));
    expectLook("principled-plates");
}

// Layering with Mix Shader: a checker in object space picks, square by square, between a red
// diffuse and a pale blue glossy that reflects the dome and the sun.
TEST_F(USDRenderCyclesLooksTest, GoldenMixShaderLayering)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kLookSphereFixture, kLookSphere));
    NodePtr coordinates = shader("cycles_texture_coordinate");
    NodePtr checker = shader("cycles_checker_texture");
    NodePtr diffuse = shader("cycles_diffuse_bsdf");
    NodePtr glossy = shader("cycles_glossy_bsdf");
    NodePtr mix = shader("cycles_mix_closure");
    ASSERT_TRUE(coordinates && checker && diffuse && glossy && mix);
    ASSERT_TRUE(set(checker, "scale", { 1.5 }));
    ASSERT_TRUE(set(diffuse, "color", { 0.8, 0.1, 0.05 }));
    ASSERT_TRUE(set(glossy, "color", { 0.5, 0.7, 1. }));
    ASSERT_TRUE(set(glossy, "roughness", { 0.15 }));
    ASSERT_TRUE(connect(coordinates, "object", checker, "vector"));
    ASSERT_TRUE(connect(checker, "fac", mix, "fac"));
    ASSERT_TRUE(connect(diffuse, "BSDF", mix, "closure1"));
    ASSERT_TRUE(connect(glossy, "BSDF", mix, "closure2"));
    ASSERT_TRUE(connectTerminal(mix, "closure", "cycles_surface"));
    expectLook("mix-layering");
}

// A clear glass sphere, which shows the checker card behind it upside down and the dome and sun in
// its reflections.
TEST_F(USDRenderCyclesLooksTest, GoldenGlass)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kLookGlassFixture, kLookSphere));
    NodePtr glass = shader("cycles_glass_bsdf");
    ASSERT_TRUE(glass != nullptr);
    ASSERT_TRUE(set(glass, "color", { 0.9, 0.95, 1. }));
    ASSERT_TRUE(set(glass, "IOR", { 1.45 }));
    ASSERT_TRUE(set(glass, "roughness", { 0. }));
    ASSERT_TRUE(connectTerminal(glass, "BSDF", "cycles_surface"));
    expectLook("glass");
}

// Procedurals through their named outputs, all on the card's UVs: Voronoi's distance shades its
// cells from navy at the centres to yellow at the edges, and a wave's factor bands that with
// noise's colour.
TEST_F(USDRenderCyclesLooksTest, GoldenProceduralsWithNamedOutputs)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kLookPlaneFixture, kLookPlane));
    NodePtr coordinates = shader("cycles_texture_coordinate");
    NodePtr voronoi = shader("cycles_voronoi_texture");
    NodePtr cells = shader("cycles_mix");
    NodePtr noise = shader("cycles_noise_texture");
    NodePtr wave = shader("cycles_wave_texture");
    NodePtr bands = shader("cycles_mix");
    NodePtr diffuse = shader("cycles_diffuse_bsdf");
    ASSERT_TRUE(coordinates && voronoi && cells && noise && wave && bands && diffuse);
    // A flat card has no depth for generated coordinates to span, so the textures read UV instead.
    ASSERT_TRUE(connect(coordinates, "UV", voronoi, "vector"));
    ASSERT_TRUE(connect(coordinates, "UV", noise, "vector"));
    ASSERT_TRUE(connect(coordinates, "UV", wave, "vector"));
    ASSERT_TRUE(set(voronoi, "scale", { 5. }));
    ASSERT_TRUE(set(noise, "scale", { 4. }));
    ASSERT_TRUE(set(noise, "detail", { 1. }));
    ASSERT_TRUE(set(cells, "color1", { 0.05, 0.1, 0.35 }));
    ASSERT_TRUE(set(cells, "color2", { 1., 0.75, 0.2 }));
    ASSERT_TRUE(connect(voronoi, "distance", cells, "fac"));
    ASSERT_TRUE(connect(cells, "color", bands, "color1"));
    ASSERT_TRUE(connect(noise, "color", bands, "color2"));
    ASSERT_TRUE(connect(wave, "fac", bands, "fac"));
    ASSERT_TRUE(connect(bands, "color", diffuse, "color"));
    ASSERT_TRUE(connectTerminal(diffuse, "BSDF", "cycles_surface"));
    expectLook("procedurals");
}

// A tangent-space normal map read as data, not colour, bends the shading of a grey Principled BSDF.
TEST_F(USDRenderCyclesLooksTest, GoldenNormalMap)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kLookPlaneFixture, kLookPlane));
    NodePtr texture = shader("cycles_image_texture");
    NodePtr normalMap = shader("cycles_normal_map");
    NodePtr principled = shader("cycles_principled_bsdf");
    ASSERT_TRUE(texture && normalMap && principled);
    ASSERT_TRUE(setText(texture, "filename", std::string(kNormalMap)));
    ASSERT_TRUE(setText(texture, "colorspace", std::string("data")));
    ASSERT_TRUE(set(principled, "base_color", { 0.5, 0.5, 0.5 }));
    ASSERT_TRUE(set(principled, "roughness", { 0.3 }));
    ASSERT_TRUE(connect(texture, "color", normalMap, "color"));
    ASSERT_TRUE(connect(normalMap, "normal", principled, "normal"));
    ASSERT_TRUE(connectTerminal(principled, "BSDF", "cycles_surface"));
    expectLook("normal-map");
}
