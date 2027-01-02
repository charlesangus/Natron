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

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hio/image.h>

#include <gtest/gtest.h>

#include <QFile>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDFogBox.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilitySubdiv.h"
#include "RenderSettingsTestUtils.h"
#include "Tests/Native/NativeGolden.h"
#include "ofxNatron.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/AppManager.h"
#include "Engine/Gpu/GpuRuntime.h"
#include "Engine/GpuContext.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"
#include "Gpu/GpuTestDevice.h"
#include "Gpu/GpuTestSelector.h"
#endif

NATRON_NAMESPACE_USING

namespace {
const char* const kFixture = NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda";
const char* const kGroup = "NatronUtility";

// The default clipping range of the reference scene's camera, which sets no clippingRange.
const double kNear = 1.;
const double kFar = 1e6;

// The stored depth is a distance along the view axis, recovered from a 32-bit window depth. The
// ray tracer's approximate reciprocals differ by runner CPU, which moves that window depth by about
// one of its ulps, many Z ulps near the far end of the range. So depth alone is accepted within
// that many window ulps at the stored Z; colour and primId stay bit for bit.
bool
depthWithin(float reference,
            float rendered,
            double windowUlps)
{
    if (!std::isfinite(reference) || !std::isfinite(rendered)) {
        return (reference == rendered) || (std::isnan(reference) && std::isnan(rendered));
    }
    const double z = reference;
    const double window = kFar * (1. - kNear / z) / (kFar - kNear);
    if (window <= 0.) {
        return reference == rendered;
    }
    const double windowUlp = std::ldexp(1., std::ilogb(window) - 23);
    const double zPerWindow = z * z * (kFar - kNear) / (kFar * kNear);
    const double tolerance = windowUlps * windowUlp * zPerWindow;

    return std::fabs(z - (double)rendered) <= tolerance;
}

bool
sameDepth(float reference,
          float rendered)
{
    return depthWithin(reference, rendered, 1.5);
}

// Smooth subdivided shading near a silhouette also shifts the edge pixels' hit distance by up to
// two window ulps between runner ISAs, which sameDepth's 1.5 does not cover.
bool
sameSubdividedDepth(float reference,
                    float rendered)
{
    return depthWithin(reference, rendered, 2.5);
}

// Texture filtering and smooth shading on a subdivided mesh are not bit reproducible across runner
// ISAs; colour values in [0, 4] move by a few ulps, so subdivision colour is accepted within 1e-5.
bool
sameColour(float reference,
           float rendered)
{
    if (!std::isfinite(reference) || !std::isfinite(rendered)) {
        return (reference == rendered) || (std::isnan(reference) && std::isnan(rendered));
    }

    return std::fabs((double)reference - (double)rendered) <= 1e-5;
}

const int kTextureSize = 8;

// A checker whose two colours shade the other way along each axis, so that any shift, flip or
// stretch of the texture coordinates changes the picture.
bool
writeCheckerTexture(const std::string& path)
{
    std::vector<unsigned char> bytes;

    for (int y = 0; y < kTextureSize; ++y) {
        for (int x = 0; x < kTextureSize; ++x) {
            const bool light = ((x + y) % 2) == 0;

            bytes.push_back(light ? 230 : 30);
            bytes.push_back((unsigned char)(light ? 60 + 20 * x : 50));
            bytes.push_back((unsigned char)(light ? 40 : 70 + 20 * y));
            bytes.push_back(255);
        }
    }

    PXR_NS::HioImage::StorageSpec spec;

    spec.width = kTextureSize;
    spec.height = kTextureSize;
    spec.depth = 1;
    spec.format = PXR_NS::HioFormatUNorm8Vec4;
    spec.flipped = false;
    spec.data = bytes.data();

    const PXR_NS::HioImageSharedPtr image = PXR_NS::HioImage::OpenForWriting(path);

    return image && image->Write(spec);
}

// A cube cage turned to show three faces, each face carrying the whole texture through one indexed
// face-varying st, so every cube edge is a UV seam. Refined, it is a rounded box.
bool
writeTexturedCubeScene(const std::string& scenePath,
                       const std::string& texturePath)
{
    const std::string usda = std::string("#usda 1.0\n"
                                         "(\n"
                                         "    defaultPrim = \"World\"\n"
                                         "    upAxis = \"Y\"\n"
                                         ")\n"
                                         "def Xform \"World\" {\n"
                                         "    def Camera \"Cam\" {\n"
                                         "        float focalLength = 35\n"
                                         "        double3 xformOp:translate = (0, 0, 8)\n"
                                         "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                         "    }\n"
                                         "    def Material \"Tex\" {\n"
                                         "        token outputs:surface.connect = </World/Tex/Surface.outputs:surface>\n"
                                         "        def Shader \"Surface\" {\n"
                                         "            uniform token info:id = \"UsdPreviewSurface\"\n"
                                         "            color3f inputs:diffuseColor.connect = </World/Tex/Image.outputs:rgb>\n"
                                         "            token outputs:surface\n"
                                         "        }\n"
                                         "        def Shader \"Image\" {\n"
                                         "            uniform token info:id = \"UsdUVTexture\"\n"
                                         "            asset inputs:file = @")
        + texturePath + "@\n"
                        "            token inputs:sourceColorSpace = \"raw\"\n"
                        "            token inputs:wrapS = \"clamp\"\n"
                        "            token inputs:wrapT = \"clamp\"\n"
                        "            float2 inputs:st.connect = </World/Tex/St.outputs:result>\n"
                        "            float3 outputs:rgb\n"
                        "        }\n"
                        "        def Shader \"St\" {\n"
                        "            uniform token info:id = \"UsdPrimvarReader_float2\"\n"
                        "            string inputs:varname = \"st\"\n"
                        "            float2 outputs:result\n"
                        "        }\n"
                        "    }\n"
                        "    def Mesh \"Box\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
                        "        int[] faceVertexCounts = [4, 4, 4, 4, 4, 4]\n"
                        "        int[] faceVertexIndices = [0, 1, 3, 2, 2, 3, 5, 4, 4, 5, 7, 6, 6, 7, 1, 0, 1, 7, 5, 3, 6, 0, 2, 4]\n"
                        "        point3f[] points = [(-1.2, -1.2, 1.2), (1.2, -1.2, 1.2), (-1.2, 1.2, 1.2), (1.2, 1.2, 1.2), "
                        "(-1.2, 1.2, -1.2), (1.2, 1.2, -1.2), (-1.2, -1.2, -1.2), (1.2, -1.2, -1.2)]\n"
                        "        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (interpolation = \"faceVarying\")\n"
                        "        int[] primvars:st:indices = [0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3, 0, 1, 2, 3]\n"
                        "        rel material:binding = </World/Tex>\n"
                        "        float3 xformOp:rotateXYZ = (30, 40, 0)\n"
                        "        uniform token[] xformOpOrder = [\"xformOp:rotateXYZ\"]\n"
                        "    }\n"
                        "}\n";
    QFile file(QString::fromStdString(scenePath));

    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }

    return file.write(usda.data(), (qint64)usda.size()) == (qint64)usda.size();
}

const int kHeightTextureSize = 16;

// A grey height map of one smooth hill per texel pair along each axis, so the displaced plane shows
// relief that a shifted or flipped texture would change.
bool
writeHeightTexture(const std::string& path)
{
    std::vector<unsigned char> bytes;

    for (int y = 0; y < kHeightTextureSize; ++y) {
        for (int x = 0; x < kHeightTextureSize; ++x) {
            const double u = 2. * M_PI * (x + 0.5) / kHeightTextureSize;
            const double v = 2. * M_PI * (y + 0.5) / kHeightTextureSize;
            const double height = 0.5 + 0.5 * std::sin(2. * u) * std::cos(v + 0.5 * u);
            const unsigned char grey = (unsigned char)std::lround(255. * height);

            bytes.push_back(grey);
            bytes.push_back(grey);
            bytes.push_back(grey);
            bytes.push_back(255);
        }
    }

    PXR_NS::HioImage::StorageSpec spec;

    spec.width = kHeightTextureSize;
    spec.height = kHeightTextureSize;
    spec.depth = 1;
    spec.format = PXR_NS::HioFormatUNorm8Vec4;
    spec.flipped = false;
    spec.data = bytes.data();

    const PXR_NS::HioImageSharedPtr image = PXR_NS::HioImage::OpenForWriting(path);

    return image && image->Write(spec);
}

// A flat 8 by 8 cage in the XZ plane, seen from a low camera so the headlight grazes it. Its material
// displaces it along the normal by the height texture's red channel, through the displacement terminal.
bool
writeDisplacedPlaneScene(const std::string& scenePath,
                         const std::string& texturePath)
{
    constexpr int cells = 8;
    constexpr double halfWidth = 4.;
    constexpr double nearZ = 3.;
    constexpr double farZ = -9.;
    std::ostringstream points;
    std::ostringstream st;
    std::ostringstream indices;

    for (int j = 0; j <= cells; ++j) {
        for (int i = 0; i <= cells; ++i) {
            const double s = (double)i / cells;
            const double t = (double)j / cells;
            const char* separator = (i + j > 0) ? ", " : "";

            points << separator << "(" << (-halfWidth + 2. * halfWidth * s) << ", 0, " << (nearZ + (farZ - nearZ) * t) << ")";
            st << separator << "(" << s << ", " << t << ")";
        }
    }
    for (int j = 0; j < cells; ++j) {
        for (int i = 0; i < cells; ++i) {
            const int a = j * (cells + 1) + i;
            const int b = (j + 1) * (cells + 1) + i;

            indices << (indices.tellp() > 0 ? ", " : "") << a << ", " << b << ", " << (b + 1) << ", " << (a + 1);
        }
    }

    std::ostringstream counts;

    for (int face = 0; face < cells * cells; ++face) {
        counts << (face > 0 ? ", " : "") << 4;
    }

    const std::string usda = std::string("#usda 1.0\n"
                                         "(\n"
                                         "    defaultPrim = \"World\"\n"
                                         "    upAxis = \"Y\"\n"
                                         ")\n"
                                         "def Xform \"World\" {\n"
                                         "    def Camera \"Cam\" {\n"
                                         "        float focalLength = 35\n"
                                         "        double3 xformOp:translate = (0, 1.6, 6)\n"
                                         "        float3 xformOp:rotateXYZ = (-9, 0, 0)\n"
                                         "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateXYZ\"]\n"
                                         "    }\n"
                                         "    def Material \"Hills\" {\n"
                                         "        token outputs:surface.connect = </World/Hills/Surface.outputs:surface>\n"
                                         "        token outputs:displacement.connect = </World/Hills/Surface.outputs:displacement>\n"
                                         "        def Shader \"Surface\" {\n"
                                         "            uniform token info:id = \"UsdPreviewSurface\"\n"
                                         "            color3f inputs:diffuseColor = (0.8, 0.7, 0.5)\n"
                                         "            float inputs:displacement.connect = </World/Hills/Height.outputs:r>\n"
                                         "            token outputs:surface\n"
                                         "            token outputs:displacement\n"
                                         "        }\n"
                                         "        def Shader \"Height\" {\n"
                                         "            uniform token info:id = \"UsdUVTexture\"\n"
                                         "            asset inputs:file = @")
        + texturePath + "@\n"
                        "            token inputs:sourceColorSpace = \"raw\"\n"
                        "            token inputs:wrapS = \"clamp\"\n"
                        "            token inputs:wrapT = \"clamp\"\n"
                        "            float4 inputs:scale = (0.7, 0.7, 0.7, 1)\n"
                        "            float2 inputs:st.connect = </World/Hills/St.outputs:result>\n"
                        "            float outputs:r\n"
                        "        }\n"
                        "        def Shader \"St\" {\n"
                        "            uniform token info:id = \"UsdPrimvarReader_float2\"\n"
                        "            string inputs:varname = \"st\"\n"
                        "            float2 outputs:result\n"
                        "        }\n"
                        "    }\n"
                        "    def Mesh \"Plane\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
                        "        int[] faceVertexCounts = ["
        + counts.str() + "]\n"
                         "        int[] faceVertexIndices = ["
        + indices.str() + "]\n"
                          "        point3f[] points = ["
        + points.str() + "]\n"
                         "        texCoord2f[] primvars:st = ["
        + st.str() + "] (interpolation = \"vertex\")\n"
                     "        uniform token subdivisionScheme = \"catmullClark\"\n"
                     "        rel material:binding = </World/Hills>\n"
                     "    }\n"
                     "}\n";
    QFile file(QString::fromStdString(scenePath));

    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }

    return file.write(usda.data(), (qint64)usda.size()) == (qint64)usda.size();
}

// A Catmull-Clark sphere cage of 8 segments and 6 rings, its poles on the Y axis, centred at x, y, z.
std::string
sphereCage(const char* name,
           double x,
           double y,
           double z,
           double radius,
           const char* material)
{
    constexpr int segments = 8;
    constexpr int rings = 6;
    std::ostringstream points;
    std::ostringstream counts;
    std::ostringstream indices;
    const auto ringPoint = [](int ring, int segment) { return 1 + (ring - 1) * segments + segment % segments; };
    const auto point = [&points](double px, double py, double pz) {
        points << (points.tellp() > 0 ? ", " : "") << "(" << px << ", " << py << ", " << pz << ")";
    };
    const auto face = [&counts, &indices](std::initializer_list<int> corners) {
        counts << (counts.tellp() > 0 ? ", " : "") << corners.size();
        for (const int corner : corners) {
            indices << (indices.tellp() > 0 ? ", " : "") << corner;
        }
    };

    point(0., radius, 0.);
    for (int ring = 1; ring < rings; ++ring) {
        const double theta = M_PI * ring / rings;

        for (int segment = 0; segment < segments; ++segment) {
            const double phi = 2. * M_PI * segment / segments;

            point(radius * std::sin(theta) * std::cos(phi), radius * std::cos(theta), -radius * std::sin(theta) * std::sin(phi));
        }
    }
    point(0., -radius, 0.);

    const int south = 1 + (rings - 1) * segments;

    for (int segment = 0; segment < segments; ++segment) {
        face({ 0, ringPoint(1, segment), ringPoint(1, segment + 1) });
    }
    for (int ring = 1; ring + 1 < rings; ++ring) {
        for (int segment = 0; segment < segments; ++segment) {
            face({ ringPoint(ring, segment), ringPoint(ring + 1, segment), ringPoint(ring + 1, segment + 1), ringPoint(ring, segment + 1) });
        }
    }
    for (int segment = 0; segment < segments; ++segment) {
        face({ south, ringPoint(rings - 1, segment + 1), ringPoint(rings - 1, segment) });
    }

    std::ostringstream usda;

    usda << "    def Mesh \"" << name << "\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
         << "        int[] faceVertexCounts = [" << counts.str() << "]\n"
         << "        int[] faceVertexIndices = [" << indices.str() << "]\n"
         << "        point3f[] points = [" << points.str() << "]\n"
         << "        uniform token subdivisionScheme = \"catmullClark\"\n"
         << "        rel material:binding = <" << material << ">\n"
         << "        double3 xformOp:translate = (" << x << ", " << y << ", " << z << ")\n"
         << "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
         << "    }\n";

    return usda.str();
}

std::string
diffuseMaterial(const char* name,
                const char* colour)
{
    return std::string("    def Material \"") + name + "\" {\n"
        + "        token outputs:surface.connect = </World/" + name + "/Surface.outputs:surface>\n"
        + "        def Shader \"Surface\" {\n"
          "            uniform token info:id = \"UsdPreviewSurface\"\n"
          "            color3f inputs:diffuseColor = "
        + colour + "\n"
                   "            token outputs:surface\n"
                   "        }\n"
                   "    }\n";
}

// Two copies of one sphere cage before a dark backdrop: the near one 16 pixels in radius on the left
// of the golden window and the far one 6 on its right. At a Dicing Rate of 6 pixels the near one's
// edges dice into 2 or 4 and the far one's stay whole, so the near outline is round and the far one
// the faceted limit of the cage.
bool
writeNearFarSpheresScene(const std::string& scenePath)
{
    const std::string usda = std::string("#usda 1.0\n"
                                         "(\n"
                                         "    defaultPrim = \"World\"\n"
                                         "    upAxis = \"Y\"\n"
                                         ")\n"
                                         "def Xform \"World\" {\n"
                                         "    def Camera \"Cam\" {\n"
                                         "        float focalLength = 35\n"
                                         "        double3 xformOp:translate = (0, 0, 10)\n"
                                         "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                         "    }\n")
        + diffuseMaterial("Light", "(0.9, 0.8, 0.3)") + diffuseMaterial("Dark", "(0.05, 0.1, 0.4)")
        + sphereCage("Near", -0.79, 0., 4., 0.9, "/World/Light") + sphereCage("Far", 8.4, 0., -40., 2.8, "/World/Light")
        + "    def Mesh \"Backdrop\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
          "        int[] faceVertexCounts = [4]\n"
          "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
          "        point3f[] points = [(-60, -60, -80), (60, -60, -80), (60, 60, -80), (-60, 60, -80)]\n"
          "        uniform token subdivisionScheme = \"none\"\n"
          "        rel material:binding = </World/Dark>\n"
          "    }\n"
          "}\n";
    QFile file(QString::fromStdString(scenePath));

    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }

    return file.write(usda.data(), (qint64)usda.size()) == (qint64)usda.size();
}

bool
writeUsda(const std::string& scenePath,
          const std::string& usda)
{
    QFile file(QString::fromStdString(scenePath));

    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }

    return file.write(usda.data(), (qint64)usda.size()) == (qint64)usda.size();
}

// The committed smoke sphere, unbound so it takes the viewer's default volume material, lit from
// the upper right and front by a small sphere light, before a grey backdrop that shows its
// transmittance and the light it lets through.
bool
writeSmokeScene(const std::string& scenePath)
{
    const std::string usda = std::string("#usda 1.0\n"
                                         "(\n"
                                         "    defaultPrim = \"World\"\n"
                                         "    upAxis = \"Y\"\n"
                                         ")\n"
                                         "def Xform \"World\" {\n"
                                         "    def Camera \"Cam\" {\n"
                                         "        float focalLength = 35\n"
                                         "        double3 xformOp:translate = (-0.625, 0, 4)\n"
                                         "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                         "    }\n"
                                         "    def Volume \"Smoke\" {\n"
                                         "        rel field:density = </World/Smoke/density>\n"
                                         "        def OpenVDBAsset \"density\" {\n"
                                         "            asset filePath = @" NATRON_TESTS_FIXTURES_DIR "/volume-sphere.0001.vdb@\n"
                                         "            token fieldName = \"density\"\n"
                                         "        }\n"
                                         "    }\n")
        + diffuseMaterial("Grey", "(0.5, 0.5, 0.5)")
        + "    def Mesh \"Backdrop\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
          "        int[] faceVertexCounts = [4]\n"
          "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
          "        point3f[] points = [(-4, -3, -1), (3, -3, -1), (3, 3, -1), (-4, 3, -1)]\n"
          "        uniform token subdivisionScheme = \"none\"\n"
          "        rel material:binding = </World/Grey>\n"
          "    }\n"
          "    def SphereLight \"Key\" {\n"
          "        float inputs:intensity = 2000\n"
          "        float inputs:radius = 0.1\n"
          "        double3 xformOp:translate = (1, 1.5, 2)\n"
          "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
          "    }\n"
          "}\n";

    return writeUsda(scenePath, usda);
}

// A spot above the fog box shining straight down through a square hole in a horizontal card at
// y = 3, above the box and out of the camera's view: the hole lets a shaft about 3 units wide down
// the middle of the haze, and the card shadows the haze to either side of it.
bool
writeShaftScene(const std::string& scenePath)
{
    const std::string usda = "#usda 1.0\n"
                             "(\n"
                             "    defaultPrim = \"World\"\n"
                             "    upAxis = \"Y\"\n"
                             ")\n"
                             "def Xform \"World\" {\n"
                             "    def Camera \"Cam\" {\n"
                             "        float focalLength = 35\n"
                             "        double3 xformOp:translate = (0, 0, 10)\n"
                             "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                             "    }\n"
                             "    def Mesh \"Card\" {\n"
                             "        int[] faceVertexCounts = [4, 4, 4, 4]\n"
                             "        int[] faceVertexIndices = [0, 1, 5, 4, 1, 2, 6, 5, 2, 3, 7, 6, 3, 0, 4, 7]\n"
                             "        point3f[] points = [(-5, 3, -5), (5, 3, -5), (5, 3, 5), (-5, 3, 5), "
                             "(-0.75, 3, -0.75), (0.75, 3, -0.75), (0.75, 3, 0.75), (-0.75, 3, 0.75)]\n"
                             "        float3[] extent = [(-5, 3, -5), (5, 3, 5)]\n"
                             "        uniform token subdivisionScheme = \"none\"\n"
                             "        uniform bool doubleSided = 1\n"
                             "    }\n"
                             "    def SphereLight \"Spot\" (\n"
                             "        prepend apiSchemas = [\"ShapingAPI\"]\n"
                             "    ) {\n"
                             "        float inputs:intensity = 20000\n"
                             "        float inputs:radius = 0.1\n"
                             "        float inputs:shaping:cone:angle = 25\n"
                             "        double3 xformOp:translate = (0, 6, 0)\n"
                             "        float3 xformOp:rotateXYZ = (-90, 0, 0)\n"
                             "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateXYZ\"]\n"
                             "    }\n"
                             "}\n";

    return writeUsda(scenePath, usda);
}

#ifdef NATRON_HAVE_GPU
// Puts a GPU context of the test's own in the application's place while it lives, able to pick a
// CPU-type device.
class OwnGpuContext {
public:
    OwnGpuContext()
    {
        GpuContextOptions options;
        std::shared_ptr<std::string> logged = std::make_shared<std::string>();

        options.mode = GpuResolvedMode::Force;
        options.device = gputest::cpuFallbackSelector();
        options.infoLog = [logged](const std::string& line) {
            *logged = line;
        };

        std::unique_ptr<GpuContext> own(new GpuContext(options));

        if (!own->waitForInit(std::chrono::seconds(60)) || !own->isAvailable()) {
            unavailable = logged->empty() ? std::string("the GPU context did not come up") : *logged;

            return;
        }
        _saved = appPTR->swapGpuContextForTests(std::move(own));
        _swapped = true;
    }

    ~OwnGpuContext()
    {
        HydraRender::releaseAll();
        appPTR->clearAllCaches();
        if (_swapped) {
            appPTR->swapGpuContextForTests(std::move(_saved));
        }
    }

    gpu::GpuRuntime* runtime() const
    {
        return _swapped ? appPTR->getGpuContext()->runtime() : nullptr;
    }

    std::string unavailable;

private:
    std::unique_ptr<GpuContext> _saved;
    bool _swapped = false;
};
#endif // NATRON_HAVE_GPU

class NatronUtilityGoldenTest
    : public BaseTest {
protected:
    // The goldens hold one ray through each pixel's centre, and are the cage, which subdivision would
    // refine. They are of direct lighting, with no reflections.
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, { { kUtilitySettingPixelSamples, PXR_NS::VtValue(1) }, { kUtilitySettingSubdivisionSurfaces, PXR_NS::VtValue(false) }, { kUtilitySettingMaxRayDepth, PXR_NS::VtValue(0) }, { kUtilitySettingRenderMode, PXR_NS::VtValue(PXR_NS::TfToken(kUtilityRenderModeRay)) } });
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAll();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    // On device, one ray through each pixel's centre, direct lighting only. Subdivided meshes dice every
    // edge into four, finer than the level cap allows, so the image does not hang on the camera.
    static void setUtilitySettings(const char* device,
                                   bool subdivided)
    {
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, { { kUtilitySettingPixelSamples, PXR_NS::VtValue(1) }, { kUtilitySettingSubdivisionSurfaces, PXR_NS::VtValue(subdivided) }, { kUtilitySettingAdaptiveSpace, PXR_NS::VtValue(PXR_NS::TfToken(kUtilityAdaptiveSpaceObject)) }, { kUtilitySettingDicingRate, PXR_NS::VtValue(0.1f) }, { kUtilitySettingMaxSubdivisionLevel, PXR_NS::VtValue(2) }, { kUtilitySettingDevice, PXR_NS::VtValue(PXR_NS::TfToken(device)) }, { kUtilitySettingMaxRayDepth, PXR_NS::VtValue(0) }, { kUtilitySettingRenderMode, PXR_NS::VtValue(PXR_NS::TfToken(kUtilityRenderModeRay)) } });
        HydraRender::releaseAll();
    }

    // The textured cube, subdivided, on device.
    void checkTexturedSubdivision(const char* device,
                                  const std::string& caseName)
    {
        QTemporaryDir dir;

        ASSERT_TRUE(dir.isValid());
        const std::string texture = dir.filePath(QString::fromUtf8("checker.png")).toStdString();
        const std::string scene = dir.filePath(QString::fromUtf8("box.usda")).toStdString();

        ASSERT_TRUE(writeCheckerTexture(texture));
        ASSERT_TRUE(writeTexturedCubeScene(scene, texture));
        setUtilitySettings(device, true);

        NodePtr render = createRender(scene);

        ASSERT_TRUE(render != nullptr);
        GoldenPlaneAcceptance acceptance;

        acceptance["depth"] = sameDepth;
        acceptance["rgba"] = sameColour;
        EXPECT_TRUE(checkGolden(render, kGroup, caseName, 0, 1., acceptance));
        HydraRender::releaseAll();
    }

    // The displaced plane, subdivided, on device.
    void checkDisplacedPlane(const char* device,
                             const std::string& caseName)
    {
        QTemporaryDir dir;

        ASSERT_TRUE(dir.isValid());
        const std::string texture = dir.filePath(QString::fromUtf8("height.png")).toStdString();
        const std::string scene = dir.filePath(QString::fromUtf8("hills.usda")).toStdString();

        ASSERT_TRUE(writeHeightTexture(texture));
        ASSERT_TRUE(writeDisplacedPlaneScene(scene, texture));
        setUtilitySettings(device, true);

        NodePtr render = createRender(scene);

        ASSERT_TRUE(render != nullptr);
        GoldenPlaneAcceptance acceptance;

        acceptance["depth"] = sameSubdividedDepth;
        acceptance["rgba"] = sameColour;
        EXPECT_TRUE(checkGolden(render, kGroup, caseName, 0, 1., acceptance));
        HydraRender::releaseAll();
    }

    // The near and far spheres on device, diced in Pixel space as the render camera sees them.
    void checkNearFarSpheres(const char* device,
                             const std::string& caseName)
    {
        QTemporaryDir dir;

        ASSERT_TRUE(dir.isValid());
        const std::string scene = dir.filePath(QString::fromUtf8("spheres.usda")).toStdString();

        ASSERT_TRUE(writeNearFarSpheresScene(scene));
        HydraRender::setRendererSettings(kRenderDelegateUtilityId, { { kUtilitySettingPixelSamples, PXR_NS::VtValue(1) }, { kUtilitySettingSubdivisionSurfaces, PXR_NS::VtValue(true) }, { kUtilitySettingAdaptiveSpace, PXR_NS::VtValue(PXR_NS::TfToken(kUtilityAdaptiveSpacePixel)) }, { kUtilitySettingDicingRate, PXR_NS::VtValue(6.f) }, { kUtilitySettingDevice, PXR_NS::VtValue(PXR_NS::TfToken(device)) }, { kUtilitySettingMaxRayDepth, PXR_NS::VtValue(0) }, { kUtilitySettingRenderMode, PXR_NS::VtValue(PXR_NS::TfToken(kUtilityRenderModeRay)) } });
        HydraRender::releaseAll();

        NodePtr render = createRender(scene);

        ASSERT_TRUE(render != nullptr);
        GoldenPlaneAcceptance acceptance;

        acceptance["depth"] = sameSubdividedDepth;
        acceptance["rgba"] = sameColour;
        EXPECT_TRUE(checkGolden(render, kGroup, caseName, 0, 1., acceptance));
        HydraRender::releaseAll();
    }

    // The smoke sphere under its light, on device.
    void checkSmoke(const char* device,
                    const std::string& caseName)
    {
        QTemporaryDir dir;

        ASSERT_TRUE(dir.isValid());
        const std::string scene = dir.filePath(QString::fromUtf8("smoke.usda")).toStdString();

        ASSERT_TRUE(writeSmokeScene(scene));
        setUtilitySettings(device, false);

        NodePtr render = createRender(scene, false);

        ASSERT_TRUE(render != nullptr);
        GoldenPlaneAcceptance acceptance;

        acceptance["depth"] = sameDepth;
        acceptance["rgba"] = sameColour;
        EXPECT_TRUE(checkGolden(render, kGroup, caseName, 0, 1., acceptance));
        HydraRender::releaseAll();
    }

    // A USDFogBox of Size (6, 4, 2) and Density 0.5 at the origin, the spot shining down into it
    // through the card's hole, on device.
    void checkFogBoxShaft(const char* device,
                          const std::string& caseName)
    {
        QTemporaryDir dir;

        ASSERT_TRUE(dir.isValid());
        const std::string scene = dir.filePath(QString::fromUtf8("shaft.usda")).toStdString();

        ASSERT_TRUE(writeShaftScene(scene));
        setUtilitySettings(device, false);

        NodePtr fog = createNode(QString::fromUtf8(PLUGINID_NATRON_USDFOGBOX));

        ASSERT_TRUE(fog != nullptr) << "USDFogBox is not registered";
        KnobDoublePtr size = std::dynamic_pointer_cast<KnobDouble>(fog->getKnobByName(kUSDFogBoxParamSize));
        KnobDoublePtr density = std::dynamic_pointer_cast<KnobDouble>(fog->getKnobByName(kUSDFogBoxParamDensity));

        ASSERT_TRUE(size && density) << "missing USDFogBox knobs";
        size->setValue(6., ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);
        size->setValue(4., ViewSpec::all(), 1, eValueChangedReasonUserEdited, 0);
        size->setValue(2., ViewSpec::all(), 2, eValueChangedReasonUserEdited, 0);
        density->setValue(0.5, ViewSpec::all(), 0, eValueChangedReasonUserEdited, 0);

        NodePtr render = createRender(scene, false, fog);

        ASSERT_TRUE(render != nullptr);
        GoldenPlaneAcceptance acceptance;

        acceptance["depth"] = sameDepth;
        acceptance["rgba"] = sameColour;
        EXPECT_TRUE(checkGolden(render, kGroup, caseName, 0, 1., acceptance));
        HydraRender::releaseAll();
    }

    // USDRead of scene, the reference scene by default, merged under extraScene when there is one,
    // through a USDRenderSettings framing its camera at the golden window's size, into a Natron
    // Utility USDRender.
    NodePtr createRender(const std::string& scene = kFixture,
                         bool withHeadlight = true,
                         const NodePtr& extraScene = NodePtr())
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));

        if (!reader || !settings || !render) {
            ADD_FAILURE() << "USDRead, USDRenderSettings or USDRender is not registered";

            return NodePtr();
        }
        KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        KnobChoice* renderer = dynamic_cast<KnobChoice*>(render->getKnobByName(kUSDRenderParamRenderer).get());
        KnobBool* headlight = dynamic_cast<KnobBool*>(render->getKnobByName(kUSDRenderParamHeadlight).get());

        if (!file || !renderer || !headlight) {
            ADD_FAILURE() << "missing knobs";

            return NodePtr();
        }
        file->setValue(scene);
        // The surface scenes have no lights, so only the headlight gives their colour goldens lit
        // shading; the volume scenes bring their own light and keep the headlight out of the haze.
        headlight->setValue(withHeadlight);
        if (!RenderSettingsTestUtils::configure(settings, "/World/Cam", kGoldenWidth, kGoldenHeight)) {
            return NodePtr();
        }

        const std::vector<ChoiceOption> entries = renderer->getEntries_mt_safe();
        bool selected = false;

        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].id == kRenderDelegateUtilityId) {
                renderer->setValue((int)i);
                selected = true;
            }
        }
        if (!selected) {
            ADD_FAILURE() << "USDRender does not list Natron Utility";

            return NodePtr();
        }
        if (extraScene) {
            NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));

            if (!merge) {
                ADD_FAILURE() << "USDMerge is not registered";

                return NodePtr();
            }
            connectNodes(reader, merge, 0, true);
            connectNodes(extraScene, merge, 1, true);
            connectNodes(merge, settings, 0, true);
        } else {
            connectNodes(reader, settings, 0, true);
        }
        connectNodes(settings, render, 0, true);

        return render;
    }
};
} // anon namespace

TEST_F(NatronUtilityGoldenTest, ReferenceScene)
{
    NodePtr render = createRender();

    ASSERT_TRUE(render != nullptr);
    GoldenPlaneAcceptance acceptance;

    acceptance["depth"] = sameDepth;
    EXPECT_TRUE(checkGolden(render, kGroup, "reference_f1", 0, 1., acceptance));
    EXPECT_TRUE(checkGolden(render, kGroup, "reference_f24", 0, 24., acceptance));
}

TEST_F(NatronUtilityGoldenTest, TexturedSubdivisionCpu)
{
    checkTexturedSubdivision(kUtilityDeviceCpu, "subdiv_textured_cpu");
}

#ifdef NATRON_HAVE_GPU
TEST_F(NatronUtilityGoldenTest, TexturedSubdivisionGpu)
{
    OwnGpuContext gpu;

    GPUTEST_DEVICE_OR_SKIP(gpu.unavailable.empty(), gpu.unavailable);

    const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime());

    if (!missing.empty()) {
        GPUTEST_SKIP() << "Natron Utility cannot render on this GPU: " << missing;
    }
    checkTexturedSubdivision(kUtilityDeviceGpu, "subdiv_textured_gpu");
}
#endif // NATRON_HAVE_GPU

TEST_F(NatronUtilityGoldenTest, NearAndFarSubdivisionCpu)
{
    checkNearFarSpheres(kUtilityDeviceCpu, "subdiv_near_far_cpu");
}

#ifdef NATRON_HAVE_GPU
TEST_F(NatronUtilityGoldenTest, NearAndFarSubdivisionGpu)
{
    OwnGpuContext gpu;

    GPUTEST_DEVICE_OR_SKIP(gpu.unavailable.empty(), gpu.unavailable);

    const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime());

    if (!missing.empty()) {
        GPUTEST_SKIP() << "Natron Utility cannot render on this GPU: " << missing;
    }
    checkNearFarSpheres(kUtilityDeviceGpu, "subdiv_near_far_gpu");
}
#endif // NATRON_HAVE_GPU

TEST_F(NatronUtilityGoldenTest, DisplacedPlaneCpu)
{
    checkDisplacedPlane(kUtilityDeviceCpu, "displacement_cpu");
}

#ifdef NATRON_HAVE_GPU
TEST_F(NatronUtilityGoldenTest, DisplacedPlaneGpu)
{
    OwnGpuContext gpu;

    GPUTEST_DEVICE_OR_SKIP(gpu.unavailable.empty(), gpu.unavailable);

    const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime());

    if (!missing.empty()) {
        GPUTEST_SKIP() << "Natron Utility cannot render on this GPU: " << missing;
    }
    checkDisplacedPlane(kUtilityDeviceGpu, "displacement_gpu");
}
#endif // NATRON_HAVE_GPU

TEST_F(NatronUtilityGoldenTest, VolumeCpu)
{
    checkSmoke(kUtilityDeviceCpu, "volume_smoke_cpu");
}

#ifdef NATRON_HAVE_GPU
TEST_F(NatronUtilityGoldenTest, VolumeGpu)
{
    OwnGpuContext gpu;

    GPUTEST_DEVICE_OR_SKIP(gpu.unavailable.empty(), gpu.unavailable);

    const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime());

    if (!missing.empty()) {
        GPUTEST_SKIP() << "Natron Utility cannot render on this GPU: " << missing;
    }
    checkSmoke(kUtilityDeviceGpu, "volume_smoke_gpu");
}
#endif // NATRON_HAVE_GPU

TEST_F(NatronUtilityGoldenTest, FogBoxShaftCpu)
{
    checkFogBoxShaft(kUtilityDeviceCpu, "fog_box_shaft_cpu");
}

#ifdef NATRON_HAVE_GPU
TEST_F(NatronUtilityGoldenTest, FogBoxShaftGpu)
{
    OwnGpuContext gpu;

    GPUTEST_DEVICE_OR_SKIP(gpu.unavailable.empty(), gpu.unavailable);

    const std::string missing = WavefrontGpu::missingSupport(*gpu.runtime());

    if (!missing.empty()) {
        GPUTEST_SKIP() << "Natron Utility cannot render on this GPU: " << missing;
    }
    checkFogBoxShaft(kUtilityDeviceGpu, "fog_box_shaft_gpu");
}
#endif // NATRON_HAVE_GPU
