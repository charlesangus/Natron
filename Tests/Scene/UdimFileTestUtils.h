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

#ifndef NATRON_TESTS_SCENE_UDIMFILETESTUTILS_H
#define NATRON_TESTS_SCENE_UDIMFILETESTUTILS_H

#include <cstddef>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

/**
 * The scene and tiles the UDIM render suites share: a quad whose texture coordinates run 0 to 2 in
 * u, so its left half shows tile 1001 and its right half tile 1002, and small one-colour tiles.
 **/
namespace UdimFileTestUtils {
// A small opaque EXR of one colour, a tile of a UDIM file set.
inline bool
writeTileExr(const std::string& path,
             float r,
             float g,
             float b)
{
    const int size = 4;
    std::vector<float> pixels(std::size_t(size) * size * 4);
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        pixels[i + 0] = r;
        pixels[i + 1] = g;
        pixels[i + 2] = b;
        pixels[i + 3] = 1.f;
    }
    std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(path);
    if (!out) {
        ADD_FAILURE() << OIIO::geterror();

        return false;
    }
    const OIIO::ImageSpec spec(size, size, 4, OIIO::TypeDesc::FLOAT);
    const bool written = out->open(path, spec) && out->write_image(OIIO::TypeDesc::FLOAT, pixels.data());
    const bool closed = out->close();
    EXPECT_TRUE(written && closed) << out->geterror();

    return written && closed;
}

// The layer header and the quad's mesh, bound to material.
inline std::string
udimQuadLayer(const char* material)
{
    return std::string("#usda 1.0\n(\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                       "def Mesh \"Quad\" (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n"
                       "    int[] faceVertexCounts = [4]\n"
                       "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                       "    point3f[] points = [(-1.5, -0.5, 0), (1.5, -0.5, 0), (1.5, 0.5, 0), (-1.5, 0.5, 0)]\n"
                       "    texCoord2f[] primvars:st = [(0, 0), (2, 0), (2, 1), (0, 1)] (\n        interpolation = \"vertex\"\n    )\n"
                       "    uniform token subdivisionScheme = \"none\"\n"
                       "    rel material:binding = <")
        + material + ">\n}\n";
}

// The quad bound to /Live, which the graph's material authors.
inline bool
writeUdimQuad(const std::string& path)
{
    std::ofstream file(path.c_str());
    file << udimQuadLayer("/Live");

    return bool(file);
}

// The quad bound instead to an emissive UsdPreviewSurface of its own layer, which reads the UDIM
// file texturePath as written.
inline bool
writeQuadWithUdimFile(const std::string& path,
                      const std::string& texturePath)
{
    std::ofstream file(path.c_str());
    file << udimQuadLayer("/Saved")
         << "def Material \"Saved\"\n{\n"
            "    token outputs:surface.connect = </Saved/Surface.outputs:surface>\n"
            "    def Shader \"Surface\"\n    {\n"
            "        uniform token info:id = \"UsdPreviewSurface\"\n"
            "        color3f inputs:diffuseColor = (0, 0, 0)\n"
            "        float inputs:metallic = 0\n"
            "        float inputs:roughness = 1\n"
            "        int inputs:useSpecularWorkflow = 1\n"
            "        color3f inputs:specularColor = (0, 0, 0)\n"
            "        color3f inputs:emissiveColor.connect = </Saved/Texture.outputs:rgb>\n"
            "        token outputs:surface\n"
            "    }\n"
            "    def Shader \"Texture\"\n    {\n"
            "        uniform token info:id = \"UsdUVTexture\"\n"
            "        asset inputs:file = @"
         << texturePath
         << "@\n"
            "        token inputs:sourceColorSpace = \"auto\"\n"
            "        float2 inputs:st.connect = </Saved/St.outputs:result>\n"
            "        float3 outputs:rgb\n"
            "    }\n"
            "    def Shader \"St\"\n    {\n"
            "        uniform token info:id = \"UsdPrimvarReader_float2\"\n"
            "        string inputs:varname = \"st\"\n"
            "        float2 outputs:result\n"
            "    }\n"
            "}\n";

    return bool(file);
}
} // namespace UdimFileTestUtils

#endif // NATRON_TESTS_SCENE_UDIMFILETESTUTILS_H
