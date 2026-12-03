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

#include <string>

#include <gtest/gtest.h>

#include <QString>

#include "Scene/MoonRayShaderTestUtils.h"
#include "Scene/ProjectionTestUtils.h"

#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_USING
using namespace MoonRayShaderTestUtils;

/*
 * Whole materials of the kind a user builds, each rendered against a reference the user approved.
 * A failure here, with the smoke and terminal tests passing, is a change in how a look renders.
 * Every look is lit by a sun and a soft grey dome in front of a dark grey backdrop.
 */

namespace {
const char* const kNormalMap = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-normalmap.png";
// A 5 x 5 card tilted back, st running 0..1 along x and y.
const char* const kLookPlaneFixture = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-looks-plane.usda";
const char* const kLookPlane = "/World/Plane";
// A sphere of radius 1.6 at the origin.
const char* const kLookSphereFixture = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-looks-sphere.usda";
// The same sphere with a black and white checker card close behind it.
const char* const kLookGlassFixture = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-looks-glass.usda";
const char* const kLookSphere = "/World/Sphere";
const int kLookSize = 128;
const int kLookSamples = 16;
} // anon namespace

class USDRenderMoonRayLooksTest
    : public MoonRayShaderTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        MoonRayShaderTest::SetUp();
        _size = kLookSize;
        HydraRender::setRendererSettings(kMoonRayRendererId, pixelSamples(kLookSamples));
    }

    // Renders the material and compares it with the reference look; it must render without a warning.
    void expectLook(const char* look)
    {
        MoonRayRender rendered;
        ASSERT_TRUE(render(&rendered));
        EXPECT_TRUE(rendered.warning.empty()) << rendered.warning;
        ProjectionTestUtils::matchGoldenCrop(rendered.rgba, RectI(0, 0, _size, _size), (std::string("moonray-looks-") + look).c_str());
    }
};

// A DwaBaseMaterial whose albedo and roughness are plates: a checkerboard fed to the builder reaches
// its image maps as natron:// textures.
TEST_F(USDRenderMoonRayLooksTest, GoldenDwaBaseMaterialWithPlates)
{
    if (!moonRayOrSkip()) {
        return;
    }
    // At the default format, the checkerboard's squares are finer than the render's pixels.
    ProjectPtr project = getApp()->getProject();
    project->setAutoSetProjectFormatEnabled(true);
    project->setOrAddProjectFormat(Format(0, 0, 256, 256, "plates", 1.));
    ASSERT_TRUE(buildGraph(kLookPlaneFixture, kLookPlane));
    NodePtr plate = createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD));
    NodePtr input = shader(PLUGINID_NATRON_INPUT);
    NodePtr color = shader("ImageMap");
    NodePtr rough = shader("ImageMap");
    NodePtr material = shader("DwaBaseMaterial");
    ASSERT_TRUE(plate && input && color && rough && material);
    ASSERT_EQ(1, _builder->getNInputs());
    ASSERT_TRUE(_builder->connectInput(plate, 0));
    ASSERT_TRUE(connect(input, std::string(), color, "texture"));
    ASSERT_TRUE(connect(input, std::string(), rough, "texture"));
    ASSERT_TRUE(set(material, "metallic", { 0.2 }));
    ASSERT_TRUE(connect(color, "out", material, "albedo"));
    ASSERT_TRUE(connect(rough, "out", material, "roughness"));
    ASSERT_TRUE(connectTerminal(material, "out", "moonray_surface"));
    expectLook("dwabase-plates");
}

// Layering with DwaLayerMaterial: a checker in the sphere's texture space picks, square by square,
// between a red matte material and a pale blue glossy one that reflects the dome and the sun.
TEST_F(USDRenderMoonRayLooksTest, GoldenDwaLayerMaterial)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kLookSphereFixture, kLookSphere));
    NodePtr checker = shader("CheckerboardMap");
    NodePtr matte = shader("DwaBaseMaterial");
    NodePtr glossy = shader("DwaBaseMaterial");
    NodePtr layer = shader("DwaLayerMaterial");
    ASSERT_TRUE(checker && matte && glossy && layer);
    ASSERT_TRUE(set(checker, "num_u_tiles", { 8 }));
    ASSERT_TRUE(set(checker, "num_v_tiles", { 4 }));
    ASSERT_TRUE(set(matte, "albedo", { 0.8, 0.1, 0.05 }));
    ASSERT_TRUE(set(matte, "specular", { 0. }));
    ASSERT_TRUE(set(glossy, "albedo", { 0.5, 0.7, 1. }));
    ASSERT_TRUE(set(glossy, "roughness", { 0.15 }));
    ASSERT_TRUE(connect(checker, "out", layer, "mask"));
    ASSERT_TRUE(connect(matte, "out", layer, "material_A"));
    ASSERT_TRUE(connect(glossy, "out", layer, "material_B"));
    ASSERT_TRUE(connectTerminal(layer, "out", "moonray_surface"));
    expectLook("dwalayer");
}

// A clear refractive sphere, which shows the checker card behind it upside down and the dome and
// sun in its reflections.
TEST_F(USDRenderMoonRayLooksTest, GoldenGlass)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kLookGlassFixture, kLookSphere));
    NodePtr glass = shader("DwaRefractiveMaterial");
    ASSERT_TRUE(glass != nullptr);
    ASSERT_TRUE(set(glass, "transmission_color", { 0.9, 0.95, 1. }));
    ASSERT_TRUE(set(glass, "refractive_index", { 1.45 }));
    ASSERT_TRUE(set(glass, "roughness", { 0. }));
    ASSERT_TRUE(connectTerminal(glass, "out", "moonray_surface"));
    expectLook("glass");
}

// Procedurals on the card's UVs: a coarse grey noise blends between a fine colour noise and a
// checker, feeding the albedo of a matte material.
TEST_F(USDRenderMoonRayLooksTest, GoldenProcedurals)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kLookPlaneFixture, kLookPlane));
    NodePtr colourNoise = shader("NoiseMap_v2");
    NodePtr greyNoise = shader("NoiseMap_v2");
    NodePtr checker = shader("CheckerboardMap");
    NodePtr blend = shader("BlendMap");
    NodePtr material = shader("DwaBaseMaterial");
    ASSERT_TRUE(colourNoise && greyNoise && checker && blend && material);
    ASSERT_TRUE(setText(colourNoise, "space", std::string("texture")));
    ASSERT_TRUE(setText(greyNoise, "space", std::string("texture")));
    ASSERT_TRUE(set(colourNoise, "color", { 1. }));
    ASSERT_TRUE(set(colourNoise, "frequency_multiplier", { 12. }));
    ASSERT_TRUE(set(greyNoise, "frequency_multiplier", { 3. }));
    ASSERT_TRUE(set(greyNoise, "max_level", { 4. }));
    ASSERT_TRUE(set(checker, "num_u_tiles", { 6 }));
    ASSERT_TRUE(set(checker, "num_v_tiles", { 6 }));
    ASSERT_TRUE(set(checker, "color_A", { 0.05, 0.1, 0.35 }));
    ASSERT_TRUE(set(checker, "color_B", { 1., 0.75, 0.2 }));
    ASSERT_TRUE(connect(colourNoise, "out", blend, "color_A"));
    ASSERT_TRUE(connect(checker, "out", blend, "color_B"));
    ASSERT_TRUE(connect(greyNoise, "out", blend, "blend_amount"));
    ASSERT_TRUE(set(material, "specular", { 0. }));
    ASSERT_TRUE(connect(blend, "out", material, "albedo"));
    ASSERT_TRUE(connectTerminal(material, "out", "moonray_surface"));
    expectLook("procedurals");
}

// A tangent-space normal map bends the shading of a grey DwaBaseMaterial.
TEST_F(USDRenderMoonRayLooksTest, GoldenNormalMap)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kLookPlaneFixture, kLookPlane));
    NodePtr normals = shader("ImageNormalMap");
    NodePtr material = shader("DwaBaseMaterial");
    ASSERT_TRUE(normals && material);
    ASSERT_TRUE(setText(normals, "tangent_space_normal_texture", std::string(kNormalMap)));
    ASSERT_TRUE(set(material, "albedo", { 0.5, 0.5, 0.5 }));
    ASSERT_TRUE(set(material, "roughness", { 0.3 }));
    ASSERT_TRUE(connect(normals, "out", material, "input_normal"));
    ASSERT_TRUE(connectTerminal(material, "out", "moonray_surface"));
    expectLook("normal-map");
}
