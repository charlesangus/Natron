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

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix3d.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/ray.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdGeom/xformCache.h>

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include "CyclesTestUtils.h"

#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/ScenePayload.h"

#ifdef NATRON_HAVE_GPU
#include "Gpu/GpuTestDevice.h"
#include "UtilityGpuRuntime.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

namespace {
typedef std::map<std::string, VtValue> RenderSettingsMap;

// A low-poly UV sphere: kSegments around, kRings from pole to pole, its texture coordinates sheared by kShear along u
// per unit of v and each interior corner moved by up to kJitter of a cell. The jitter turns each triangle's own
// position-and-UV frame away from its neighbours', which the vertex-averaged MikkTSpace frame smooths over; the shear
// keeps u off the triangles' edges.
const int kSegments = 12;
const int kRings = 8;
const double kShear = 0.25;
const double kJitter = 0.35;

// The high-detail surface is the unit sphere displaced by kBumpAmplitude * sin(kx) sin(ky) sin(kz) with k =
// kBumpFrequency, which tilts its normal up to about 25 degrees off the radial one.
const double kBumpAmplitude = 0.12;
const double kBumpFrequency = 4.;

// At 96 pixels a texel of the 256 texel map spans about one pixel near the centre of the sphere, so the
// lookups stay in the finest mip level there.
const int kMapSize = 256;
const int kRenderSize = 96;
const double kCameraZ = 4.;
const double kFieldOfView = 35.;
// Texels beyond the UV island filled by extrapolation, so that bilinear lookups at its edge, the UV seam among them,
// read a continuation of the map rather than a copy of its last texel.
const int kPadding = 4;

// Tolerances on n . L, which is what each pixel holds. With these parameters a render that decodes in the per-triangle
// frame differs from the reference by about 0.17 at worst, 0.016 on average and 0.026 across the seam; the baked map
// decoded in its own frame differs by 0.013 at worst, because the baker normalizes the interpolated tangent and
// normal the decoder leaves as they are, and by under 0.001 across the seam. Each expectation also checks that the per-triangle
// decode, computed here from the same map, misses its tolerance by a factor of two.
const double kSeamTolerance = 0.008;
const double kMaxTolerance = 0.04;
const double kMeanTolerance = 0.005;
const double kCyclesMeanTolerance = 0.006;

const char* const kMeshPath = "/Sphere";
const char* const kLightPath = "/Sun";

GfVec3d
spherePoint(double theta,
            double phi)
{
    return GfVec3d(std::sin(theta) * std::sin(phi), std::cos(theta), std::sin(theta) * std::cos(phi));
}

double
hashUnit(int ring,
         int segment,
         int axis)
{
    std::uint32_t h = static_cast<std::uint32_t>(ring) * 73856093u ^ static_cast<std::uint32_t>(segment) * 19349663u ^ static_cast<std::uint32_t>(axis) * 83492791u;

    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;

    return (h & 0xffffu) / 65535. * 2. - 1.;
}

struct Sphere {
    std::vector<GfVec3d> points;
    std::vector<GfVec3i> triangles;
    // Three per triangle, in its corners' order.
    std::vector<GfVec2d> st;
};

// Corner (ring, segment) of the UV layout, segment a multiple of 0.5 at the poles; segment kSegments is the far side of
// the seam, which runs along phi = 0, facing the camera.
GfVec2d
cornerSt(int ring,
         double segment)
{
    const double v = 1. - static_cast<double>(ring) / kRings;
    GfVec2d st((1. - kShear) * segment / kSegments + kShear * v, v);

    if (ring > 0 && ring < kRings && segment == std::floor(segment)) {
        const int s = static_cast<int>(segment);

        st[0] += kJitter * (1. - kShear) / kSegments * hashUnit(ring, s, 0);
        st[1] += kJitter / kRings * hashUnit(ring, s, 1);
    }

    return st;
}

Sphere
lowPolySphere()
{
    Sphere sphere;

    sphere.points.push_back(GfVec3d(0., 1., 0.));
    for (int ring = 1; ring < kRings; ++ring) {
        for (int segment = 0; segment < kSegments; ++segment) {
            sphere.points.push_back(spherePoint(M_PI * ring / kRings, 2. * M_PI * segment / kSegments));
        }
    }
    sphere.points.push_back(GfVec3d(0., -1., 0.));

    const int last = static_cast<int>(sphere.points.size()) - 1;
    auto index = [last](int ring, int segment) {
        if (ring == 0) {
            return 0;
        }
        if (ring == kRings) {
            return last;
        }

        return 1 + (ring - 1) * kSegments + segment % kSegments;
    };
    auto add = [&sphere](int a, int b, int c, const GfVec2d& sa, const GfVec2d& sb, const GfVec2d& sc) {
        sphere.triangles.push_back(GfVec3i(a, b, c));
        sphere.st.push_back(sa);
        sphere.st.push_back(sb);
        sphere.st.push_back(sc);
    };

    for (int ring = 0; ring < kRings; ++ring) {
        for (int segment = 0; segment < kSegments; ++segment) {
            const int a = index(ring, segment);
            const int b = index(ring, segment + 1);
            const int c = index(ring + 1, segment + 1);
            const int d = index(ring + 1, segment);

            if (ring == 0) {
                add(a, d, c, cornerSt(0, segment + 0.5), cornerSt(1, segment), cornerSt(1, segment + 1));
            } else if (ring == kRings - 1) {
                add(a, d, b, cornerSt(ring, segment), cornerSt(kRings, segment + 0.5), cornerSt(ring, segment + 1));
            } else {
                add(a, d, c, cornerSt(ring, segment), cornerSt(ring + 1, segment), cornerSt(ring + 1, segment + 1));
                add(a, c, b, cornerSt(ring, segment), cornerSt(ring + 1, segment + 1), cornerSt(ring, segment + 1));
            }
        }
    }

    return sphere;
}

// The normal of the high-detail surface over the direction of p.
GfVec3d
highDetailNormal(const GfVec3d& p)
{
    const GfVec3d r = p.GetNormalized();
    const double k = kBumpFrequency;
    const double a = k * (r[0] + 0.2);
    const double b = k * (r[1] + 0.1);
    const double c = k * (r[2] + 0.3);
    GfVec3d gradient(kBumpAmplitude * k * std::cos(a) * std::sin(b) * std::sin(c),
                     kBumpAmplitude * k * std::sin(a) * std::cos(b) * std::sin(c),
                     kBumpAmplitude * k * std::sin(a) * std::sin(b) * std::cos(c));

    gradient -= r * GfDot(r, gradient);

    return (r - gradient).GetNormalized();
}

std::string
usdaOf(const Sphere& sphere,
       const std::string& mapPath)
{
    std::ostringstream out;

    out << std::setprecision(9);
    out << "#usda 1.0\n"
           "(\n"
           "    upAxis = \"Y\"\n"
           ")\n"
           "def Mesh \"Sphere\" (prepend apiSchemas = [\"MaterialBindingAPI\"]) {\n"
           "    uniform token subdivisionScheme = \"none\"\n"
           "    int[] faceVertexCounts = [";
    for (std::size_t t = 0; t < sphere.triangles.size(); ++t) {
        out << (t ? ", " : "") << 3;
    }
    out << "]\n    int[] faceVertexIndices = [";
    for (std::size_t t = 0; t < sphere.triangles.size(); ++t) {
        const GfVec3i& tri = sphere.triangles[t];

        out << (t ? ", " : "") << tri[0] << ", " << tri[1] << ", " << tri[2];
    }
    out << "]\n    point3f[] points = [";
    for (std::size_t i = 0; i < sphere.points.size(); ++i) {
        const GfVec3d& p = sphere.points[i];

        out << (i ? ", " : "") << "(" << p[0] << ", " << p[1] << ", " << p[2] << ")";
    }
    out << "]\n    normal3f[] normals = [";
    for (std::size_t i = 0; i < sphere.points.size(); ++i) {
        const GfVec3d& p = sphere.points[i];

        out << (i ? ", " : "") << "(" << p[0] << ", " << p[1] << ", " << p[2] << ")";
    }
    out << "] (interpolation = \"vertex\")\n    texCoord2f[] primvars:st = [";
    for (std::size_t i = 0; i < sphere.st.size(); ++i) {
        out << (i ? ", " : "") << "(" << sphere.st[i][0] << ", " << sphere.st[i][1] << ")";
    }
    out << "] (interpolation = \"faceVarying\")\n"
           "    rel material:binding = </Bumps>\n"
           "}\n"
           "def Material \"Bumps\" {\n"
           "    token outputs:surface.connect = </Bumps/Surface.outputs:surface>\n"
           "    def Shader \"Surface\" {\n"
           "        uniform token info:id = \"UsdPreviewSurface\"\n"
           "        color3f inputs:diffuseColor = (1, 1, 1)\n"
           "        int inputs:useSpecularWorkflow = 1\n"
           "        color3f inputs:specularColor = (0, 0, 0)\n"
           "        float inputs:roughness = 1\n"
           "        float inputs:ior = 1\n"
           "        normal3f inputs:normal.connect = </Bumps/Map.outputs:rgb>\n"
           "        token outputs:surface\n"
           "    }\n"
           "    def Shader \"Map\" {\n"
           "        uniform token info:id = \"UsdUVTexture\"\n"
           "        asset inputs:file = @"
        << mapPath << "@\n"
                      "        token inputs:sourceColorSpace = \"raw\"\n"
                      "        token inputs:wrapS = \"clamp\"\n"
                      "        token inputs:wrapT = \"clamp\"\n"
                      "        float4 inputs:scale = (2, 2, 2, 1)\n"
                      "        float4 inputs:bias = (-1, -1, -1, 0)\n"
                      "        float2 inputs:st.connect = </Bumps/St.outputs:result>\n"
                      "        float3 outputs:rgb\n"
                      "    }\n"
                      "    def Shader \"St\" {\n"
                      "        uniform token info:id = \"UsdPrimvarReader_float2\"\n"
                      "        string inputs:varname = \"st\"\n"
                      "        float2 outputs:result\n"
                      "    }\n"
                      "}\n"
                      "def DistantLight \"Sun\" {\n"
                      "    float inputs:angle = 0\n"
                      "    float inputs:intensity = "
        << M_PI << "\n"
                   "    float xformOp:rotateY = 30\n"
                   "    float xformOp:rotateX = -20\n"
                   "    uniform token[] xformOpOrder = [\"xformOp:rotateY\", \"xformOp:rotateX\"]\n"
                   "}\n";

    return out.str();
}

// Fills the unfilled texels of a line of count texels, start and stride apart, within kPadding of a filled one, by
// extrapolating the two filled texels nearest it.
void
extrapolateLine(std::vector<GfVec3f>* map,
                std::vector<std::uint8_t>* filled,
                std::size_t start,
                std::size_t stride,
                int count)
{
    const std::vector<std::uint8_t> before(*filled);
    auto at = [start, stride](int k) { return start + static_cast<std::size_t>(k) * stride; };

    for (int k = 0; k < count; ++k) {
        if (before[at(k)]) {
            continue;
        }

        int best = -1;
        int step = 0;

        for (int distance = 1; distance <= kPadding && best < 0; ++distance) {
            if (k - distance >= 0 && before[at(k - distance)]) {
                best = k - distance;
                step = -1;
            } else if (k + distance < count && before[at(k + distance)]) {
                best = k + distance;
                step = 1;
            }
        }
        if (best < 0) {
            continue;
        }

        const GfVec3f edge = (*map)[at(best)];
        const int inner = best + step;
        const GfVec3f slope = (inner >= 0 && inner < count && before[at(inner)]) ? edge - (*map)[at(inner)] : GfVec3f(0.f);

        (*map)[at(k)] = edge + slope * static_cast<float>(std::abs(k - best));
        (*filled)[at(k)] = 1;
    }
}

// The bilinear lookup of a bottom-up map at st, clamped at its edges as the material's wrap modes say.
GfVec3f
lookup(const std::vector<GfVec3f>& map,
       const GfVec2d& st)
{
    const double x = std::min(std::max(st[0] * kMapSize - 0.5, 0.), kMapSize - 1.);
    const double y = std::min(std::max(st[1] * kMapSize - 0.5, 0.), kMapSize - 1.);
    const int x0 = std::min(static_cast<int>(x), kMapSize - 2);
    const int y0 = std::min(static_cast<int>(y), kMapSize - 2);
    const float fx = static_cast<float>(x - x0);
    const float fy = static_cast<float>(y - y0);
    auto texel = [&map](int tx, int ty) { return map[static_cast<std::size_t>(ty) * kMapSize + tx]; };

    return (texel(x0, y0) * (1.f - fx) + texel(x0 + 1, y0) * fx) * (1.f - fy) + (texel(x0, y0 + 1) * (1.f - fx) + texel(x0 + 1, y0 + 1) * fx) * fy;
}

// A tangent-space normal through the frame applyNormalMap() builds from a triangle's edges and texture coordinates.
GfVec3d
perTriangleDecode(const GfVec3d& shading,
                  const GfVec3d& mapped,
                  const GfVec3d& dp1,
                  const GfVec3d& dp2,
                  const GfVec2d& duv1,
                  const GfVec2d& duv2)
{
    const double r = 1. / (duv1[0] * duv2[1] - duv1[1] * duv2[0]);
    GfVec3d t = (dp1 * duv2[1] - dp2 * duv1[1]) * r;
    const GfVec3d b = (dp2 * duv1[0] - dp1 * duv2[0]) * r;

    t = (t - shading * GfDot(shading, t)).GetNormalized();

    GfVec3d bitangent = GfCross(shading, t);

    if (GfDot(bitangent, b) < 0.) {
        bitangent = -bitangent;
    }

    return (t * mapped[0] + bitangent * mapped[1] + shading * mapped[2]).GetNormalized();
}

// n . L per pixel, rows bottom to top; negative where a pixel is left out of the comparisons.
typedef std::vector<double> Shading;

struct BakedScene {
    std::string usda;
    // The high-detail surface's shading over the low-poly sphere, as a correct decode of the map gives it.
    Shading reference;
    // The shading a decode of the same map in each triangle's own frame gives.
    Shading perTriangle;
    std::size_t compared = 0;
};

GfFrustum
camera()
{
    GfFrustum frustum;

    frustum.SetPerspective(kFieldOfView, 1., 0.1, 100.);
    frustum.SetPosition(GfVec3d(0., 0., kCameraZ));

    return frustum;
}

// The map's directory, removed with it.
class MapDirectory {
public:
    MapDirectory()
    {
        static int counter = 0;

        _dir = std::filesystem::temp_directory_path() / ("utility_normal_map_" + std::to_string(::getpid()) + "_" + std::to_string(counter++));
        std::filesystem::create_directories(_dir);
    }

    ~MapDirectory()
    {
        std::error_code ignored;

        std::filesystem::remove_all(_dir, ignored);
    }

    MapDirectory(const MapDirectory&) = delete;
    MapDirectory& operator=(const MapDirectory&) = delete;

    std::string mapPath() const
    {
        return (_dir / "sphere_normal.exr").string();
    }

private:
    std::filesystem::path _dir;
};

// Bakes the high-detail sphere's normals into a tangent-space map of the low-poly one through the texel frames
// USDBakeTextures bakes its normal maps in, writes the map to mapPath and traces the reference and per-triangle
// shading of the scene. False after a gtest failure.
bool
bakeScene(const std::string& mapPath,
          BakedScene* baked)
{
    const Sphere sphere = lowPolySphere();

    baked->usda = usdaOf(sphere, mapPath);

    const SdfLayerRefPtr layer = SdfLayer::CreateAnonymous(".usda");

    if (!layer->ImportFromString(baked->usda)) {
        ADD_FAILURE() << "the sphere stage does not parse";

        return false;
    }

    const UsdStageRefPtr stage = UsdStage::Open(layer);
    SceneRaster::BakeArgs args;

    args.primPath = SdfPath(kMeshPath);
    args.width = kMapSize;
    args.height = kMapSize;
    args.shadingFrame = true;

    SceneRaster::BakeBuffers buffers;
    std::string error;

    if (!SceneRaster::bakeUV(stage, args, &buffers, &error)) {
        ADD_FAILURE() << error;

        return false;
    }

    const std::size_t texels = static_cast<std::size_t>(kMapSize) * kMapSize;

    if (buffers.coverage.size() != texels || buffers.worldTangent.size() != texels || buffers.worldShadingNormal.size() != texels) {
        ADD_FAILURE() << "the bake gave " << buffers.coverage.size() << " texels";

        return false;
    }

    std::vector<GfVec3f> map(texels, GfVec3f(0.5f, 0.5f, 1.f));
    std::vector<std::uint8_t> filled(buffers.coverage);

    for (std::size_t i = 0; i < texels; ++i) {
        if (!buffers.coverage[i]) {
            continue;
        }

        const GfVec3d normal(buffers.worldShadingNormal[i]);
        const GfVec4f& t4 = buffers.worldTangent[i];
        const GfVec3d tangent(t4[0], t4[1], t4[2]);
        const GfVec3d bitangent = GfCross(normal, tangent) * static_cast<double>(t4[3]);
        const GfMatrix3d frame(tangent[0], tangent[1], tangent[2], bitangent[0], bitangent[1], bitangent[2], normal[0], normal[1], normal[2]);
        const GfVec3d mapped = (highDetailNormal(GfVec3d(buffers.worldPosition[i])) * frame.GetInverse()).GetNormalized();

        map[i] = GfVec3f(mapped * 0.5 + GfVec3d(0.5));
    }
    for (int y = 0; y < kMapSize; ++y) {
        extrapolateLine(&map, &filled, static_cast<std::size_t>(y) * kMapSize, 1, kMapSize);
    }
    for (int x = 0; x < kMapSize; ++x) {
        extrapolateLine(&map, &filled, static_cast<std::size_t>(x), kMapSize, kMapSize);
    }

    {
        std::vector<float> rows;

        rows.reserve(texels * 3);
        for (int y = kMapSize - 1; y >= 0; --y) {
            for (int x = 0; x < kMapSize; ++x) {
                const GfVec3f& texel = map[static_cast<std::size_t>(y) * kMapSize + x];

                rows.insert(rows.end(), { texel[0], texel[1], texel[2] });
            }
        }

        std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(mapPath);

        if (!out) {
            ADD_FAILURE() << OIIO::geterror();

            return false;
        }

        const OIIO::ImageSpec spec(kMapSize, kMapSize, 3, OIIO::TypeDesc::FLOAT);

        if (!out->open(mapPath, spec) || !out->write_image(OIIO::TypeDesc::FLOAT, rows.data()) || !out->close()) {
            ADD_FAILURE() << out->geterror();

            return false;
        }
    }

    UsdGeomXformCache xforms;
    const GfVec3d light = xforms.GetLocalToWorldTransform(stage->GetPrimAtPath(SdfPath(kLightPath))).TransformDir(GfVec3d(0., 0., 1.)).GetNormalized();
    const GfFrustum frustum = camera();

    baked->reference.assign(static_cast<std::size_t>(kRenderSize) * kRenderSize, -1.);
    baked->perTriangle.assign(baked->reference.size(), -1.);
    baked->compared = 0;
    for (int y = 0; y < kRenderSize; ++y) {
        for (int x = 0; x < kRenderSize; ++x) {
            const GfRay ray = frustum.ComputeRay(GfVec2d(2. * (x + 0.5) / kRenderSize - 1., 2. * (y + 0.5) / kRenderSize - 1.));
            const GfVec3d origin = ray.GetStartPoint();
            const GfVec3d direction = ray.GetDirection().GetNormalized();
            double nearest = 1e30;
            int hit = -1;
            double hitU = 0.;
            double hitV = 0.;

            for (std::size_t t = 0; t < sphere.triangles.size(); ++t) {
                const GfVec3d& p0 = sphere.points[sphere.triangles[t][0]];
                const GfVec3d e1 = sphere.points[sphere.triangles[t][1]] - p0;
                const GfVec3d e2 = sphere.points[sphere.triangles[t][2]] - p0;
                const GfVec3d pv = GfCross(direction, e2);
                const double det = GfDot(e1, pv);

                if (std::abs(det) < 1e-12) {
                    continue;
                }

                const GfVec3d tv = origin - p0;
                const double u = GfDot(tv, pv) / det;

                if (u < 0. || u > 1.) {
                    continue;
                }

                const GfVec3d q = GfCross(tv, e1);
                const double v = GfDot(direction, q) / det;

                if (v < 0. || u + v > 1.) {
                    continue;
                }

                const double distance = GfDot(e2, q) / det;

                if (distance > 1e-6 && distance < nearest) {
                    nearest = distance;
                    hit = static_cast<int>(t);
                    hitU = u;
                    hitV = v;
                }
            }
            if (hit < 0) {
                continue;
            }

            const GfVec3i& tri = sphere.triangles[hit];
            const GfVec3d& p0 = sphere.points[tri[0]];
            const GfVec3d& p1 = sphere.points[tri[1]];
            const GfVec3d& p2 = sphere.points[tri[2]];
            const double w[3] = { 1. - hitU - hitV, hitU, hitV };
            const GfVec3d position = p0 * w[0] + p1 * w[1] + p2 * w[2];
            const GfVec3d geometric = GfCross(p1 - p0, p2 - p0).GetNormalized();
            const GfVec3d reference = highDetailNormal(position);

            // Grazing pixels mix lookups from coarser mip levels and their silhouette, and where the low-poly face
            // turns from the light while the mapped normal does not, the delegates differ on self-shadowing.
            if (GfDot(geometric, light) < 0.05 || -GfDot(direction, geometric) < 0.4 || GfDot(reference, light) < 0.05) {
                continue;
            }

            const GfVec2d& st0 = sphere.st[3 * hit];
            const GfVec2d& st1 = sphere.st[3 * hit + 1];
            const GfVec2d& st2 = sphere.st[3 * hit + 2];
            const GfVec3d shading = (p0 * w[0] + p1 * w[1] + p2 * w[2]).GetNormalized();
            const GfVec3d mapped = GfVec3d(lookup(map, st0 * w[0] + st1 * w[1] + st2 * w[2])) * 2. - GfVec3d(1.);
            const GfVec3d perTriangle = perTriangleDecode(shading, mapped, p1 - p0, p2 - p0, st1 - st0, st2 - st0);
            const std::size_t i = static_cast<std::size_t>(y) * kRenderSize + x;

            baked->reference[i] = GfDot(reference, light);
            baked->perTriangle[i] = std::max(0., GfDot(perTriangle, light));
            ++baked->compared;
        }
    }

    return true;
}

// What renderer draws of usda through camera(), as n . L per pixel when gain is 1, rows bottom to top; *coverage
// holds each pixel's alpha.
Shading
render(const std::string& usda,
       const std::string& renderer,
       const RenderSettingsMap& settings,
       std::vector<float>* coverage)
{
    const SdfLayerRefPtr layer = SceneOps::createNodeLayer("utilityNormalMap");

    if (!layer || !layer->ImportFromString(usda)) {
        ADD_FAILURE() << "the stage does not parse";

        return Shading();
    }

    HydraRender::Request request;
    const void* const owner = &request;

    request.owner = owner;
    request.scene = SceneOps::appendLayer(ScenePayload(), layer, 0x6710003ull);
    request.time = UsdTimeCode(1.);
    request.frustum = camera();
    request.width = kRenderSize;
    request.height = kRenderSize;
    request.renderer = renderer;
    request.settings = settings;

    HydraRender::Result result;
    std::string error;
    const bool rendered = HydraRender::render(request, &result, &error);

    EXPECT_TRUE(rendered) << renderer << ": " << error;
    EXPECT_TRUE(renderer != kRenderDelegateUtilityId || result.warning.empty()) << result.warning;
    HydraRender::release(owner);
    HydraRender::releaseAllCpuEngines();

    const std::size_t pixels = static_cast<std::size_t>(kRenderSize) * kRenderSize;

    if (!rendered || result.rgba.size() != pixels * 4) {
        ADD_FAILURE() << renderer << " gave " << result.rgba.size() << " values";

        return Shading();
    }

    Shading shading(pixels);

    coverage->assign(pixels, 0.f);
    for (std::size_t i = 0; i < pixels; ++i) {
        shading[i] = result.rgba[i * 4];
        (*coverage)[i] = result.rgba[i * 4 + 3];
    }

    return shading;
}

RenderSettingsMap
utilitySettings(const char* device)
{
    RenderSettingsMap settings;

    settings[kUtilitySettingDevice] = VtValue(TfToken(device));
    settings[kUtilitySettingRenderMode] = VtValue(TfToken(kUtilityRenderModeRay));
    settings[kUtilitySettingPixelSamples] = VtValue(int(1));
    settings[kUtilitySettingMaxRayDepth] = VtValue(int(0));

    return settings;
}

struct Differences {
    double max = 0.;
    std::size_t worst = 0;
    double mean = 0.;
    // The largest change in the difference from the pixel left of the UV seam to the one right of it.
    double seam = 0.;
    int seamRows = 0;
};

// How far shading is from target, times gain, over the pixels baked compares.
Differences
differences(const BakedScene& baked,
            const Shading& target,
            const Shading& shading,
            double gain)
{
    Differences d;
    double sum = 0.;
    std::size_t count = 0;

    for (std::size_t i = 0; i < baked.reference.size(); ++i) {
        if (baked.reference[i] < 0.) {
            continue;
        }

        const double e = std::abs(shading[i] - gain * target[i]);

        if (e > d.max) {
            d.max = e;
            d.worst = i;
        }
        sum += e;
        ++count;
    }
    d.mean = count ? sum / count : 0.;

    const int right = kRenderSize / 2;

    for (int y = 0; y < kRenderSize; ++y) {
        const std::size_t a = static_cast<std::size_t>(y) * kRenderSize + right - 1;
        const std::size_t b = a + 1;

        if (baked.reference[a] < 0. || baked.reference[b] < 0.) {
            continue;
        }
        d.seam = std::max(d.seam, std::abs((shading[b] - gain * target[b]) - (shading[a] - gain * target[a])));
        ++d.seamRows;
    }

    return d;
}

// Fails when the pixels the reference covers are not the ones renderer covers, as a camera that frames the sphere
// otherwise would make every other difference meaningless.
void
expectSameCoverage(const BakedScene& baked,
                   const std::vector<float>& coverage,
                   const char* renderer)
{
    int uncovered = 0;

    for (std::size_t i = 0; i < baked.reference.size(); ++i) {
        if (baked.reference[i] >= 0. && coverage[i] < 0.999f) {
            ++uncovered;
        }
    }
    EXPECT_EQ(0, uncovered) << renderer << " leaves pixels of the sphere uncovered";
}

void
expectSeamFree(const char* device)
{
    MapDirectory dir;
    BakedScene baked;

    ASSERT_TRUE(bakeScene(dir.mapPath(), &baked));
    ASSERT_GT(baked.compared, static_cast<std::size_t>(kRenderSize * kRenderSize / 8));

    std::vector<float> coverage;
    const Shading utility = render(baked.usda, kRenderDelegateUtilityId, utilitySettings(device), &coverage);

    ASSERT_FALSE(utility.empty());
    expectSameCoverage(baked, coverage, device);

    const Differences decoded = differences(baked, baked.reference, utility, 1.);
    const Differences perTriangle = differences(baked, baked.reference, baked.perTriangle, 1.);

    std::printf("[   NOTE   ] %s: from the reference, max %.4f, mean %.4f, across the seam %.4f over %d rows; the per-triangle "
                "frame gives %.4f, %.4f and %.4f\n",
                device, decoded.max, decoded.mean, decoded.seam, decoded.seamRows, perTriangle.max, perTriangle.mean, perTriangle.seam);

    ASSERT_GE(decoded.seamRows, kRenderSize / 4);
    EXPECT_GT(perTriangle.seam, 2. * kSeamTolerance);
    EXPECT_GT(perTriangle.max, 2. * kMaxTolerance);
    EXPECT_GT(perTriangle.mean, 2. * kMeanTolerance);
    EXPECT_LE(decoded.seam, kSeamTolerance);
    EXPECT_LE(decoded.max, kMaxTolerance);
    EXPECT_LE(decoded.mean, kMeanTolerance);
}
} // anon namespace

TEST(UtilityNormalMap, CpuDecodesABakedMapWithoutSeams)
{
    expectSeamFree(kUtilityDeviceCpu);
}

#ifdef NATRON_HAVE_GPU
TEST(UtilityNormalMap, GpuDecodesABakedMapWithoutSeams)
{
    UtilityGpuRuntime runtime;

    GPUTEST_DEVICE_OR_SKIP(runtime.unavailable.empty(), runtime.unavailable);

    const std::string missing = runtime.missingSupport();

    if (!missing.empty()) {
        GPUTEST_SKIP() << missing;
    }
    expectSeamFree(kUtilityDeviceGpu);
}
#endif

// Cycles decodes UsdPreviewSurface's tangent-space normal through its normal map node, in the MikkTSpace tangents
// it generates for the st primvar, so the two delegates agree on the baked map wherever they shade alike.
TEST(UtilityNormalMap, CpuMatchesCyclesOnABakedMap)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }

    MapDirectory dir;
    BakedScene baked;

    ASSERT_TRUE(bakeScene(dir.mapPath(), &baked));

    RenderSettingsMap cyclesSettings = CyclesTestUtils::fixedSampling(64);

    cyclesSettings["cycles:background:use_shader"] = VtValue(false);
    cyclesSettings["cycles:background:transparent"] = VtValue(true);

    std::vector<float> utilityCoverage;
    std::vector<float> cyclesCoverage;
    const Shading utility = render(baked.usda, kRenderDelegateUtilityId, utilitySettings(kUtilityDeviceCpu), &utilityCoverage);
    const Shading cycles = render(baked.usda, kRenderDelegateCyclesId, cyclesSettings, &cyclesCoverage);

    ASSERT_FALSE(utility.empty());
    ASSERT_FALSE(cycles.empty());

    // Cycles' pixel filter reaches past the silhouette, so a compared pixel within its width of the edge blends in
    // the transparent background; those few are left out, and only a misframed camera leaves out many.
    BakedScene inside = baked;
    std::size_t partial = 0;

    for (std::size_t i = 0; i < inside.reference.size(); ++i) {
        if (inside.reference[i] >= 0. && cyclesCoverage[i] < 0.999f) {
            inside.reference[i] = -1.;
            ++partial;
        }
    }
    EXPECT_LE(partial, baked.compared / 50) << "Cycles leaves pixels of the sphere uncovered";

    // The reference leaves out grazing and unlit pixels that both delegates still draw, so Utility's own alpha is the
    // measure of what it covers; a misframed Utility camera moves its silhouette off Cycles' by many pixels.
    ASSERT_EQ(utilityCoverage.size(), cyclesCoverage.size());

    std::size_t extra = 0;

    for (std::size_t i = 0; i < cyclesCoverage.size(); ++i) {
        if (cyclesCoverage[i] >= 0.999f && utilityCoverage[i] < 0.5f) {
            ++extra;
        }
    }
    EXPECT_LE(extra, baked.compared / 50) << "Cycles covers pixels Utility leaves empty";

    // Light levels have tests of their own; this compares the shading's pattern, so Cycles is scaled to fit Utility.
    double cross = 0.;
    double square = 0.;

    for (std::size_t i = 0; i < inside.reference.size(); ++i) {
        if (inside.reference[i] >= 0.) {
            cross += utility[i] * cycles[i];
            square += cycles[i] * cycles[i];
        }
    }
    ASSERT_GT(square, 0.);

    const double gain = cross / square;
    const Differences decoded = differences(inside, cycles, utility, gain);
    const Differences perTriangle = differences(inside, cycles, inside.perTriangle, gain);

    const std::size_t w = decoded.worst;

    std::printf("[   NOTE   ] Cycles scaled by %.4f, %zu edge pixels left out: Utility differs by max %.4f, mean %.4f, across the "
                "seam %.4f; the per-triangle frame by %.4f, %.4f and %.4f; worst at (%zu, %zu): Utility %.4f, scaled Cycles %.4f, "
                "reference %.4f\n",
                gain, partial, decoded.max, decoded.mean, decoded.seam, perTriangle.max, perTriangle.mean, perTriangle.seam,
                w % kRenderSize, w / kRenderSize, utility[w], gain * cycles[w], inside.reference[w]);

    // No bound on the largest difference: it is set by a pixel where the two renderers shade apart whatever the
    // tangent frame, as the per-triangle decode is out by nearly as much there, so it cannot tell the decodes apart.
    // The largest difference from the analytic reference is bounded where the frame alone decides it. The seam is left
    // to the analytic check too: the per-triangle decode's seam difference there, about 0.026, is under twice any bound
    // that leaves room for Cycles' own departures from the reference.
    EXPECT_GT(perTriangle.mean, 2. * kCyclesMeanTolerance);
    EXPECT_LE(decoded.mean, kCyclesMeanTolerance);
}
