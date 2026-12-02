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
#include <vector>

#include <gtest/gtest.h>

#include "Scene/MoonRayShaderTestUtils.h"

NATRON_NAMESPACE_USING
using namespace MoonRayShaderTestUtils;

namespace {
const char* const kNormalMap = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-normalmap.png";
const char* const kHalves = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-halves.png";
// A card with the coordinate system proj bound to a projector prim, and the same card with that
// prim moved to the right.
const char* const kCoordSysFixture = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-coordsys.usda";
const char* const kCoordSysMovedFixture = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-coordsys-moved.usda";
const char* const kCard = "/World/Card";
const double kChangedMean = 0.01;
} // anon namespace

class USDRenderMoonRayBindingsTest
    : public MoonRayShaderTest {
protected:
    // A DwaBaseMaterial of albedo, matte.
    NodePtr matte(const std::vector<double>& albedo)
    {
        NodePtr node = shader("DwaBaseMaterial");
        EXPECT_TRUE(node && set(node, "albedo", albedo) && set(node, "specular", { 0. }));

        return node;
    }

    bool renderTerminal(const NodePtr& surface,
                        MoonRayRender* out)
    {
        if (!connectTerminal(surface, "out", "moonray_surface") || !render(out)) {
            return false;
        }
        EXPECT_TRUE(out->warning.empty()) << out->warning;

        return true;
    }
};

// A DwaLayerMaterial binds two materials, so its half and half blend differs from either alone.
TEST_F(USDRenderMoonRayBindingsTest, ALayerOfTwoMaterialsDiffersFromEitherAlone)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
    NodePtr red = matte({ 0.8, 0.1, 0.1 });
    NodePtr blue = matte({ 0.1, 0.1, 0.8 });
    NodePtr layer = shader("DwaLayerMaterial");
    ASSERT_TRUE(red && blue && layer);
    ASSERT_TRUE(set(layer, "mask", { 0.5 }));
    ASSERT_TRUE(connect(red, "out", layer, "material_A"));
    ASSERT_TRUE(connect(blue, "out", layer, "material_B"));

    MoonRayRender redAlone;
    MoonRayRender blueAlone;
    MoonRayRender layered;
    ASSERT_TRUE(renderTerminal(red, &redAlone));
    ASSERT_TRUE(renderTerminal(blue, &blueAlone));
    ASSERT_TRUE(renderTerminal(layer, &layered));
    EXPECT_GT(meanDifference(layered, redAlone), kChangedMean);
    EXPECT_GT(meanDifference(layered, blueAlone), kChangedMean);
    const float* centre = pixelAt(layered, kSize / 2, kSize / 2);
    EXPECT_GT(centre[0], centre[1]) << "the layer shows no red";
    EXPECT_GT(centre[2], centre[1]) << "the layer shows no blue";
}

// A normal map bound to a material's input normal changes its shading.
TEST_F(USDRenderMoonRayBindingsTest, ANormalMapChangesTheShading)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kPlaneFixture, kPlane));
    NodePtr material = matte({ 0.6, 0.6, 0.6 });
    ASSERT_TRUE(bool(material));
    MoonRayRender flat;
    ASSERT_TRUE(renderTerminal(material, &flat));

    NodePtr normals = shader("ImageNormalMap");
    ASSERT_TRUE(bool(normals));
    ASSERT_TRUE(setText(normals, "tangent_space_normal_texture", std::string(kNormalMap)));
    ASSERT_TRUE(connect(normals, "out", material, "input_normal"));
    MoonRayRender bumped;
    ASSERT_TRUE(render(&bumped));
    EXPECT_TRUE(bumped.warning.empty()) << bumped.warning;
    EXPECT_GT(meanDifference(flat, bumped), kChangedMean);
}

// A planar projection takes its space from the coordinate system its projector names, bound to the
// geometry: the image follows when that system's prim moves, and naming a system the geometry
// has no binding for is reported.
TEST_F(USDRenderMoonRayBindingsTest, ACoordinateSystemBoundMapFollowsItsTransform)
{
    if (!moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(kCoordSysFixture, kCard));
    NodePtr projection = shader("ProjectPlanarMap");
    NodePtr image = shader("ImageMap");
    NodePtr material = shader("DwaBaseMaterial");
    ASSERT_TRUE(projection && image && material);
    ASSERT_TRUE(setText(projection, "projector", std::string("proj")));
    ASSERT_TRUE(setText(image, "texture", std::string(kHalves)));
    ASSERT_TRUE(setText(image, "texture_coordinates", std::string("input texture coordinates")));
    ASSERT_TRUE(connect(projection, "out", image, "input_texture_coordinates"));
    ASSERT_TRUE(connect(image, "out", material, "albedo"));
    MoonRayRender centred;
    ASSERT_TRUE(renderTerminal(material, &centred));

    KnobFile* file = dynamic_cast<KnobFile*>(_read->getKnobByName(kUSDReadParamFile).get());
    ASSERT_TRUE(file != nullptr);
    file->setValue(std::string(kCoordSysMovedFixture));
    MoonRayRender moved;
    ASSERT_TRUE(render(&moved));
    EXPECT_TRUE(moved.warning.empty()) << moved.warning;
    EXPECT_GT(meanDifference(centred, moved), kChangedMean);

    ASSERT_TRUE(setText(projection, "projector", std::string("elsewhere")));
    MoonRayRender unbound;
    ASSERT_TRUE(render(&unbound));
    EXPECT_NE(std::string::npos, unbound.warning.find("no coordinate system named elsewhere")) << unbound.warning;
}
