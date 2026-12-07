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

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QTemporaryDir>

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/Utility/Tracer.h"
#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityLight.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderBuffer.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/UtilitySubdiv.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"

#ifdef NATRON_HAVE_GPU
#include "Engine/Gpu/GpuBuffer.h"
#include "Engine/Gpu/GpuBufferPool.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuKernelRegistry.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuTexture.h"
#include "Engine/Nodes/Scene/Utility/GpuTracer.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"
#include "Gpu/GpuTestDevice.h"
#endif

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_USING

#ifdef NATRON_HAVE_GPU

namespace {
// The view spans [-kHalfWidth, kHalfWidth] in x and y over kSize by kSize texels, looking down -z.
const float kHalfWidth = 4.f;
const std::uint32_t kSize = 48;
// The orthographic view maps z from kDepthRange (depth 0) to -kDepthRange (depth 1).
const float kDepthRange = 10.f;

// An id pair: the instance and the primitive.
using Ids = std::array<std::uint32_t, 2>;

VtVec3fArray
quadPoints()
{
    return VtVec3fArray { GfVec3f(0.f, 0.f, 0.f), GfVec3f(1.f, 0.f, 0.f), GfVec3f(1.f, 1.f, 0.f), GfVec3f(0.f, 1.f, 0.f) };
}

VtVec3iArray
quadTriangles()
{
    return VtVec3iArray { GfVec3i(0, 1, 2), GfVec3i(0, 2, 3) };
}

// The cube from -1 to 1, two triangles per face.
void
addCube(UtilityScene& scene,
        UtilityScene::GeometryId id)
{
    VtVec3fArray points;

    for (int corner = 0; corner < 8; ++corner) {
        points.push_back(GfVec3f(corner & 1 ? 1.f : -1.f, corner & 2 ? 1.f : -1.f, corner & 4 ? 1.f : -1.f));
    }

    const int faces[6][4] = { { 0, 2, 3, 1 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 4, 6, 2 }, { 1, 3, 7, 5 } };
    VtVec3iArray triangles;

    for (const auto& face : faces) {
        triangles.push_back(GfVec3i(face[0], face[1], face[2]));
        triangles.push_back(GfVec3i(face[0], face[2], face[3]));
    }
    scene.setTopology(id, points, triangles);
}

GfMatrix4d
placed(const GfVec3d& axis,
       double degrees,
       const GfVec3d& at)
{
    GfMatrix4d rotation(1.);
    GfMatrix4d translation(1.);

    rotation.SetRotate(GfRotation(axis, degrees));
    translation.SetTranslate(at);

    return rotation * translation;
}

GfMatrix4d
translation(double x,
            double y,
            double z)
{
    GfMatrix4d matrix(1.);

    matrix.SetTranslate(GfVec3d(x, y, z));

    return matrix;
}

GfMatrix4d
spin(double degrees)
{
    GfMatrix4d matrix(1.);

    matrix.SetRotate(GfRotation(GfVec3d(0., 0., 1.), degrees));

    return matrix;
}

void
moveInstance(UtilityScene& scene,
             UtilityScene::GeometryId id,
             const GfMatrix4d& open,
             const GfMatrix4d& close)
{
    std::shared_ptr<UtilityScene::TransformMotion> motion = std::make_shared<UtilityScene::TransformMotion>();

    motion->times = { 0., 1. };
    motion->transforms = { { open }, { close } };
    scene.setInstances(id, { open });
    scene.setTransformMotion(id, motion);
}

// The world position of a texel's centre.
float
worldX(std::uint32_t x)
{
    return ((x + 0.5f) / kSize * 2.f - 1.f) * kHalfWidth;
}

// Vulkan's y runs down the attachment, and the view puts +y at its top.
float
worldY(std::uint32_t y)
{
    return -((y + 0.5f) / kSize * 2.f - 1.f) * kHalfWidth;
}

GpuTracer::VisibilityPass
orthographic(float time)
{
    GpuTracer::VisibilityPass pass;
    const float rows[4][4] = {
        { 1.f / kHalfWidth, 0.f, 0.f, 0.f },
        { 0.f, -1.f / kHalfWidth, 0.f, 0.f },
        { 0.f, 0.f, -0.5f / kDepthRange, 0.f },
        { 0.f, 0.f, 0.5f, 1.f },
    };

    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            pass.viewProjection[row][column] = rows[row][column];
        }
    }
    pass.time = time;

    return pass;
}

// The frames the executor draws: kFrameSize by kFrameSize pixels.
const int kFrameSize = 48;

// A camera at z = 12 looking down -z at the origin, its view 30 degrees wide.
WavefrontFrame
perspectiveFrame()
{
    GfFrustum camera;

    camera.SetPerspective(30., 1., 1., 100.);
    camera.SetPosition(GfVec3d(0., 0., 12.));

    WavefrontFrame frame;

    frame.worldToView = camera.ComputeViewMatrix();
    frame.projection = camera.ComputeProjectionMatrix();
    frame.window.width = kFrameSize;
    frame.window.height = kFrameSize;
    frame.sampling.samplesPerSide = 1;
    frame.sampling.filter = eKernelPixelFilterBox;
    frame.sampling.filterWidth = 1.f;
    frame.sampling.seed = 7;
    frame.maxRayDepth = 0;

    return frame;
}

// An orthographic camera over kFrameSize world units, one per pixel: pixel p spans x from p - kFrameSize / 2.
WavefrontFrame
pixelFrame()
{
    const double half = kFrameSize / 2.;
    GfFrustum camera;

    camera.SetOrthographic(-half, half, -half, half, 1., 100.);
    camera.SetPosition(GfVec3d(0., 0., 30.));

    WavefrontFrame frame = perspectiveFrame();

    frame.worldToView = camera.ComputeViewMatrix();
    frame.projection = camera.ComputeProjectionMatrix();

    return frame;
}

// With no lights in the scene, surfaces emit their displayColor, so that the colour is the interpolated primvar.
void
emitDisplayColor(UtilityScene& scene,
                 UtilityScene::GeometryId id)
{
    UtilityMaterialDesc emissive;

    emissive.diffuseColor = GfVec3f(0.f);
    emissive.emissiveFromDisplayColor = true;
    scene.setMaterial(SdfPath("/Emissive"), std::make_shared<const UtilityMaterialDesc>(emissive));
    scene.setMaterialId(id, SdfPath("/Emissive"));
}

// A card two units wide at z = 1, turned about y, its colour a gradient over its corners as a texture's lookup
// through the barycentrics would give, and a cube behind it.
void
cardAndCube(UtilityScene& scene)
{
    const UtilityScene::GeometryId card = scene.addGeometry(SdfPath("/card"), 1);
    const UtilityScene::GeometryId cube = scene.addGeometry(SdfPath("/cube"), 2);

    scene.setTopology(card, VtVec3fArray { GfVec3f(-1.f, -1.f, 0.f), GfVec3f(1.f, -1.f, 0.f), GfVec3f(1.f, 1.f, 0.f), GfVec3f(-1.f, 1.f, 0.f) }, quadTriangles());
    scene.setColors(card, UtilityScene::eColorBindingVertex, VtVec4fArray { GfVec4f(1.f, 0.f, 0.f, 1.f), GfVec4f(0.f, 1.f, 0.f, 1.f), GfVec4f(0.f, 0.f, 1.f, 1.f), GfVec4f(1.f, 1.f, 1.f, 1.f) });
    scene.setInstances(card, { placed(GfVec3d(0., 1., 0.), 30., GfVec3d(-0.6, 0.2, 1.)) });
    emitDisplayColor(scene, card);
    addCube(scene, cube);
    scene.setColors(cube, UtilityScene::eColorBindingTriangle, VtVec4fArray(12, GfVec4f(0.25f, 0.5f, 0.75f, 1.f)));
    scene.setInstances(cube, { placed(GfVec3d(1., 1., 0.), 35., GfVec3d(0.8, -0.4, -1.5)) });
    emitDisplayColor(scene, cube);
}

// A white stripe one pixel wide over [from, from + 1) along x and the whole frame along y, moving by
// distance along x from the shutter's opening to its closing.
void
movingStripe(UtilityScene& scene,
             double from,
             double distance)
{
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/stripe"), 1);
    const float a = static_cast<float>(from);
    const float b = static_cast<float>(from + 1.);
    const float tall = static_cast<float>(kFrameSize);

    scene.setTopology(id, VtVec3fArray { GfVec3f(a, -tall, 0.f), GfVec3f(b, -tall, 0.f), GfVec3f(b, tall, 0.f), GfVec3f(a, tall, 0.f) }, quadTriangles());
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 1.f, 1.f, 1.f) });
    scene.setInstances(id, { GfMatrix4d(1.) });
    emitDisplayColor(scene, id);
    if (distance != 0.) {
        moveInstance(scene, id, translation(0., 0., 0.), translation(distance, 0., 0.));
    }
}

// A white plane over x below edge, the whole frame along y, its edge moving by distance along x over the shutter.
void
movingEdge(UtilityScene& scene,
           double edge,
           double distance)
{
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/edge"), 1);
    const float a = static_cast<float>(-2 * kFrameSize);
    const float b = static_cast<float>(edge);
    const float tall = static_cast<float>(kFrameSize);

    scene.setTopology(id, VtVec3fArray { GfVec3f(a, -tall, 0.f), GfVec3f(b, -tall, 0.f), GfVec3f(b, tall, 0.f), GfVec3f(a, tall, 0.f) }, quadTriangles());
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 1.f, 1.f, 1.f) });
    scene.setInstances(id, { GfMatrix4d(1.) });
    emitDisplayColor(scene, id);
    moveInstance(scene, id, translation(0., 0., 0.), translation(distance, 0., 0.));
}

WavefrontMotion
openShutter()
{
    WavefrontMotion motion;

    motion.open = 0.;
    motion.close = 1.;

    return motion;
}

// Every AOV of each pixel: the colour filtered over the samples, the rest the heaviest sample's.
class AovFilm : public WavefrontFilm {
public:
    AovFilm()
        : color(kFrameSize * kFrameSize, GfVec4f(0.f))
        , weight(kFrameSize * kFrameSize, 0.f)
        , heaviest(kFrameSize * kFrameSize, -1.f)
        , depth(kFrameSize * kFrameSize, 0.f)
        , primId(kFrameSize * kFrameSize, -1)
        , instanceId(kFrameSize * kFrameSize, -1)
        , geometry(kFrameSize * kFrameSize, Tracer::kNoHit)
    {
    }

    virtual void writeTile(const WavefrontTile& tile) override
    {
        std::size_t index = 0;

        for (int row = 0; row < tile.rect.height; ++row) {
            for (int column = 0; column < tile.rect.width; ++column, ++index) {
                const std::size_t pixel = static_cast<std::size_t>(tile.rect.y + row) * kFrameSize + tile.rect.x + column;
                const bool hit = tile.hitGeometry[index] != Tracer::kNoHit;
                const float w = tile.weight ? tile.weight[index] : 1.f;

                if (hit && tile.color()) {
                    color[pixel] += w * GfVec4f(tile.color()[4 * index], tile.color()[4 * index + 1], tile.color()[4 * index + 2], tile.color()[4 * index + 3]);
                }
                weight[pixel] += w;
                if (w > heaviest[pixel]) {
                    heaviest[pixel] = w;
                    geometry[pixel] = tile.hitGeometry[index];
                    depth[pixel] = hit && tile.depth() ? tile.depth()[index] : 0.f;
                    primId[pixel] = hit && tile.primId() ? tile.primId()[index] : -1;
                    instanceId[pixel] = hit && tile.instanceId() ? tile.instanceId()[index] : -1;
                }
            }
        }
    }

    virtual void passDrawn() override
    {
        ++passes;
    }

    GfVec4f filtered(std::size_t pixel) const
    {
        return weight[pixel] > 0.f ? color[pixel] / weight[pixel] : GfVec4f(0.f);
    }

    std::vector<GfVec4f> color;
    std::vector<float> weight;
    std::vector<float> heaviest;
    std::vector<float> depth;
    std::vector<std::int32_t> primId;
    std::vector<std::int32_t> instanceId;
    std::vector<std::uint32_t> geometry;
    int passes = 0;
};

// Whether a pixel and its eight neighbours all see the same surface, so that a sub-texel difference in where
// raster and rays put an edge cannot change it.
bool
awayFromEdges(const AovFilm& film,
              int x,
              int y)
{
    if (x == 0 || y == 0 || x == kFrameSize - 1 || y == kFrameSize - 1) {
        return false;
    }

    const std::size_t pixel = static_cast<std::size_t>(y) * kFrameSize + x;

    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const std::size_t other = static_cast<std::size_t>(y + dy) * kFrameSize + x + dx;

            if (film.geometry[other] != film.geometry[pixel] || film.primId[other] != film.primId[pixel] || film.instanceId[other] != film.instanceId[pixel]) {
                return false;
            }
        }
    }

    return true;
}

std::string
addMaterial(UtilityScene& scene,
            const std::string& name,
            const UtilityMaterialDesc& desc)
{
    const std::string path = "/Materials/" + name;

    scene.setMaterial(SdfPath(path), std::make_shared<const UtilityMaterialDesc>(desc));

    return path;
}

UtilityMaterialDesc
emitting(const GfVec3f& color)
{
    UtilityMaterialDesc desc;

    desc.diffuseColor = GfVec3f(0.f);
    desc.emissiveColor = color;
    desc.metallic = 1.f;

    return desc;
}

// A rectangle centred at centre spanning +-u and +-v, whose outward side is u x v.
void
addPanel(UtilityScene& scene,
         const std::string& name,
         int primId,
         const GfVec3d& centre,
         const GfVec3d& u,
         const GfVec3d& v,
         const std::string& material)
{
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/" + name), primId);
    const GfVec3f c(centre);
    const GfVec3f a(u);
    const GfVec3f b(v);

    scene.setTopology(id, VtVec3fArray { c - a - b, c + a - b, c + a + b, c - a + b }, quadTriangles());
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 1.f, 1.f, 1.f) });
    scene.setInstances(id, { GfMatrix4d(1.) });
    scene.setMaterialId(id, SdfPath(material));
}

void
addBall(UtilityScene& scene,
        const std::string& name,
        int primId,
        const GfVec3d& centre,
        double radius,
        const std::string& material)
{
    const int rings = 32;
    const int segments = 64;
    VtVec3fArray points;
    VtVec3iArray triangles;

    for (int i = 0; i <= rings; ++i) {
        const double theta = M_PI * i / rings;

        for (int j = 0; j < segments; ++j) {
            const double phi = 2. * M_PI * j / segments;

            points.push_back(GfVec3f(centre + radius * GfVec3d(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi))));
        }
    }
    for (int i = 0; i < rings; ++i) {
        for (int j = 0; j < segments; ++j) {
            const int a = i * segments + j;
            const int b = i * segments + (j + 1) % segments;

            triangles.push_back(GfVec3i(a, a + segments, b));
            triangles.push_back(GfVec3i(b, a + segments, b + segments));
        }
    }

    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/" + name), primId);

    scene.setTopology(id, points, triangles);
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 1.f, 1.f, 1.f) });
    scene.setInstances(id, { GfMatrix4d(1.) });
    scene.setMaterialId(id, SdfPath(material));
}

// The mean over the pixels and the colour channels of how far the two filtered films differ.
double
meanDifference(const AovFilm& a,
               const AovFilm& b)
{
    double sum = 0.;

    for (std::size_t pixel = 0; pixel < a.color.size(); ++pixel) {
        const GfVec4f x = a.filtered(pixel);
        const GfVec4f y = b.filtered(pixel);

        for (int c = 0; c < 3; ++c) {
            sum += std::fabs(x[c] - y[c]);
        }
    }

    return sum / (3. * a.color.size());
}

// A white floor in the sun, and a panel high above it, out of the frame, whose shadow covers much of it.
void
shadowedFloor(UtilityScene& scene,
              bool withCaster)
{
    UtilityLightDesc sun;

    sun.type = UtilityLightDesc::eTypeDistant;
    sun.transform.SetRotate(GfRotation(GfVec3d(0., 1., 0.), 45.));
    sun.angleDegrees = 0.f;
    sun.emission = GfVec3f(3.f);
    scene.setLight(SdfPath("/Sun"), std::make_shared<const UtilityLightDesc>(sun));

    UtilityMaterialDesc floor;

    floor.diffuseColor = GfVec3f(1.f);
    addPanel(scene, "Floor", 1, GfVec3d(0.), GfVec3d(100., 0., 0.), GfVec3d(0., 100., 0.), addMaterial(scene, "Floor", floor));
    if (withCaster) {
        // At a height of 20 under a sun 45 degrees from the vertical, the panel's shadow falls 20 across, away
        // from the light's side: from 5 to 45 on that side of the frame's centre, which ends at 24.
        const GfVec3d toLight = sun.transform.TransformDir(GfVec3d(0., 0., 1.));
        const double side = toLight[0] > 0. ? 1. : -1.;

        addPanel(scene, "Caster", 2, GfVec3d(side * 45., 0., 20.), GfVec3d(20., 0., 0.), GfVec3d(0., 100., 0.), addMaterial(scene, "Caster", UtilityMaterialDesc()));
    }
}

// A mirror at 45 degrees turns the camera's rays up along +y onto a white ball above the frame, which shows in
// it as a disc of radius 14 at the frame's centre.
void
mirrorAndBall(UtilityScene& scene)
{
    const double s = std::sqrt(0.5);
    UtilityMaterialDesc mirror;

    mirror.diffuseColor = GfVec3f(1.f);
    mirror.metallic = 1.f;
    mirror.roughness = 0.f;
    addPanel(scene, "Mirror", 1, GfVec3d(0.), GfVec3d(40., 0., 0.), GfVec3d(0., 40. * s, -40. * s), addMaterial(scene, "Mirror", mirror));
    addBall(scene, "Ball", 2, GfVec3d(0., 45., 0.), 14., addMaterial(scene, "White", emitting(GfVec3f(1.f))));
}

// A glass ball in front of a backdrop, yellow on the left and cyan on the right, which it turns about.
void
glassBallAndBackdrop(UtilityScene& scene)
{
    UtilityMaterialDesc glass;

    glass.diffuseColor = GfVec3f(1.f);
    glass.opacity = 0.f;
    glass.roughness = 0.f;
    glass.ior = 1.5f;
    addPanel(scene, "Left", 1, GfVec3d(-20., 0., -20.), GfVec3d(20., 0., 0.), GfVec3d(0., 40., 0.), addMaterial(scene, "Yellow", emitting(GfVec3f(1.f, 1.f, 0.f))));
    addPanel(scene, "Right", 2, GfVec3d(20., 0., -20.), GfVec3d(20., 0., 0.), GfVec3d(0., 40., 0.), addMaterial(scene, "Cyan", emitting(GfVec3f(0.f, 1.f, 1.f))));
    addBall(scene, "Glass", 3, GfVec3d(0.), 16., addMaterial(scene, "Glass", glass));
}

class NatronUtilityRaster : public gputest::SkippableTest {
protected:
    void SetUp() override
    {
        const gpu::GpuStatus s = gputest::createDevice(_device);

        GPUTEST_DEVICE_OR_SKIP_TEST(s.ok(), s.message);

        const std::string missing = GpuTracer::missingRayQuerySupport(*_device);

        if (!missing.empty()) {
            GPUTEST_SKIP_TEST() << missing;
        }
        if (!_device->info().rasterVisibility) {
            GPUTEST_SKIP_TEST() << "the device cannot draw a visibility buffer";
        }
        _registry.reset(new gpu::GpuKernelRegistry(*_device));
        _pool.reset(new gpu::GpuBufferPool(*_device));
        _tracer = std::make_shared<GpuTracer>(*_registry, *_pool);
    }

    void TearDown() override
    {
        if (_device) {
            EXPECT_TRUE(WavefrontGpu::waitForWarmUps(*_device, std::chrono::milliseconds(60000)));
        }
        if (_tracer) {
            const GpuTracer::Outcome outcome = _tracer->status();

            EXPECT_TRUE(outcome.status == GpuTracer::Status::Ok) << outcome.message;
        }
        _tracer.reset();
        if (_device) {
            _device->waitIdle();
        }
        _pool.reset();
        _registry.reset();
        _device.reset();
        _check.expectClean("the test");
    }

    // The ids of each texel, row by row, of one visibility pass over the tracer's scene.
    std::vector<Ids> rasterIds(float time)
    {
        std::vector<Ids> ids;
        std::unique_ptr<gpu::GpuRecordContext> ctx;
        std::unique_ptr<gpu::GpuTexture> colour;
        std::unique_ptr<gpu::GpuTexture> depth;
        gpu::GpuBuffer readback;
        gpu::GpuStatus s = gpu::GpuRecordContext::createRaster(*_registry, ctx, _pool.get());

        EXPECT_TRUE(s.ok()) << s.message;
        if (s.ok()) {
            s = gpu::GpuTexture::createAttachment(*_device, kSize, kSize, VK_FORMAT_R32G32_UINT, colour);
            EXPECT_TRUE(s.ok()) << s.message;
        }
        if (s.ok()) {
            s = gpu::GpuTexture::createDepthAttachment(*_device, kSize, kSize, depth);
            EXPECT_TRUE(s.ok()) << s.message;
        }
        if (s.ok()) {
            s = gpu::GpuBuffer::createStaging(*_device, colour->packedBytes(), gpu::kGpuBufferDefaultUsage, readback);
            EXPECT_TRUE(s.ok()) << s.message;
        }
        if (s.ok()) {
            s = ctx->beginRasterUint(*colour, { Tracer::kNoHit, Tracer::kNoHit, 0u, 0u }, depth.get());
            EXPECT_TRUE(s.ok()) << s.message;
        }
        if (s.ok()) {
            s = _tracer->recordVisibility(*ctx, orthographic(time));
            EXPECT_TRUE(s.ok()) << s.message;
        }
        if (s.ok()) {
            s = ctx->endRaster();
            EXPECT_TRUE(s.ok()) << s.message;
        }
        if (s.ok()) {
            s = ctx->copyToImage(readback);
            EXPECT_TRUE(s.ok()) << s.message;
        }
        if (s.ok()) {
            s = ctx->submitAndWait();
            EXPECT_TRUE(s.ok()) << s.message;
        }
        if (s.ok()) {
            const std::uint32_t* texels = static_cast<const std::uint32_t*>(readback.mapped());

            for (std::size_t i = 0; i < std::size_t(kSize) * kSize; ++i) {
                ids.push_back({ texels[2 * i], texels[2 * i + 1] });
            }
        }

        return ids;
    }

    // The ids of a ray down -z through each texel's centre at time, row by row.
    std::vector<Ids> rayIds(float time)
    {
        const std::size_t count = std::size_t(kSize) * kSize;
        std::vector<float> originX, originY, originZ(count, 2.f * kDepthRange);
        std::vector<float> directionX(count, 0.f), directionY(count, 0.f), directionZ(count, -1.f);
        std::vector<float> tMin(count, 0.f), tMax(count, 4.f * kDepthRange), times(count, time);

        for (std::uint32_t y = 0; y < kSize; ++y) {
            for (std::uint32_t x = 0; x < kSize; ++x) {
                originX.push_back(worldX(x));
                originY.push_back(worldY(y));
            }
        }

        Tracer::RayBatch rays;

        rays.originX = originX.data();
        rays.originY = originY.data();
        rays.originZ = originZ.data();
        rays.directionX = directionX.data();
        rays.directionY = directionY.data();
        rays.directionZ = directionZ.data();
        rays.tMin = tMin.data();
        rays.tMax = tMax.data();
        rays.time = times.data();
        rays.count = count;

        std::vector<float> t(count), u(count), v(count);
        std::vector<std::uint32_t> geometry(count), instance(count), primitive(count);
        Tracer::HitBatch hits;

        hits.t = t.data();
        hits.u = u.data();
        hits.v = v.data();
        hits.geometry = geometry.data();
        hits.instance = instance.data();
        hits.primitive = primitive.data();
        _tracer->intersect(rays, hits);

        std::vector<Ids> ids(count);

        for (std::size_t i = 0; i < count; ++i) {
            ids[i] = { instance[i], primitive[i] };
        }

        return ids;
    }

    // Compares the raster ids at time with the rays', away from silhouettes, where the raster's top-left rule
    // and the ray's watertight test may give a texel centre on the edge to either side. With silhouettesOnly
    // the edges between one instance's triangles are compared too; without, they are also skipped, for shapes
    // whose shared edges pass exactly through texel centres. Fails unless at least minCompared texels hit
    // something.
    void expectRaysAgree(float time,
                         std::size_t minCompared,
                         bool silhouettesOnly = false)
    {
        const std::vector<Ids> raster = rasterIds(time);
        const std::vector<Ids> rays = rayIds(time);

        ASSERT_EQ(rays.size(), raster.size());

        std::size_t compared = 0;
        std::size_t covered = 0;
        std::size_t mismatches = 0;
        const int neighbours[4][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
        const auto differs = [silhouettesOnly](const Ids& a, const Ids& b) { return silhouettesOnly ? a[0] != b[0] : a != b; };

        for (std::uint32_t y = 0; y < kSize; ++y) {
            for (std::uint32_t x = 0; x < kSize; ++x) {
                const std::size_t i = std::size_t(y) * kSize + x;
                bool edge = false;

                for (const auto& step : neighbours) {
                    const int nx = int(x) + step[0];
                    const int ny = int(y) + step[1];

                    if (nx >= 0 && ny >= 0 && nx < int(kSize) && ny < int(kSize) && differs(rays[std::size_t(ny) * kSize + nx], rays[i])) {
                        edge = true;
                    }
                }
                if (edge) {
                    continue;
                }
                ++compared;
                if (rays[i][0] != Tracer::kNoHit) {
                    ++covered;
                }
                if (raster[i] != rays[i]) {
                    if (++mismatches <= 8) {
                        ADD_FAILURE() << "texel (" << x << ", " << y << "): raster " << raster[i][0] << "/" << raster[i][1] << ", ray " << rays[i][0] << "/" << rays[i][1];
                    }
                }
            }
        }
        EXPECT_EQ(0u, mismatches) << "of " << compared << " texels away from edges";
        EXPECT_GE(covered, minCompared);
    }

    // Draws one sample of every pixel.
    bool renderFrame(WavefrontGpu& executor,
                     const UtilityScene& scene,
                     const WavefrontFrame& frame,
                     AovFilm& film)
    {
        const std::atomic<bool> stop(false);
        const bool ok = executor.render(scene.snapshot(), frame, film, stop, 2);

        EXPECT_TRUE(ok) << executor.status().message;

        return ok;
    }

    // Draws every pass of a frame in Raster mode, as the render pass does.
    bool drawPasses(WavefrontGpu& executor,
                    const UtilityScene& scene,
                    const WavefrontFrame& frame,
                    const WavefrontMotion& motion,
                    AovFilm& film)
    {
        const std::atomic<bool> stop(false);
        const bool ok = wavefrontDrawSamples(executor, scene.snapshot(), frame, motion, film, stop, 2, std::function<void(std::size_t)>());

        EXPECT_TRUE(ok) << executor.status().message;
        EXPECT_EQ(frame.rasterSamples, film.passes);

        return ok;
    }

    // Draws a frame in Ray mode at samplesPerSide squared samples a pixel.
    bool drawRays(WavefrontGpu& executor,
                  const UtilityScene& scene,
                  WavefrontFrame frame,
                  int samplesPerSide,
                  AovFilm& film)
    {
        const std::atomic<bool> stop(false);

        frame.raster = false;
        frame.sampling.samplesPerSide = samplesPerSide;

        const bool ok = wavefrontDrawSamples(executor, scene.snapshot(), frame, WavefrontMotion(), film, stop, 2, std::function<void(std::size_t)>());

        EXPECT_TRUE(ok) << executor.status().message;

        return ok;
    }

    // The scene drawn in Raster mode shows what the path after the camera rays adds to it: with as many passes
    // as Ray mode has samples, it is within 0.05 of Ray mode on average, and so far from the plain render, the
    // same frame without the effect, that the effect must show in it.
    void expectRasterShowsTheEffect(const UtilityScene& scene,
                                    const WavefrontFrame& frame,
                                    const UtilityScene& plainScene,
                                    const WavefrontFrame& plainFrame)
    {
        const int side = 4;
        // An executor for each scene: the tracer tells scenes apart by their versions, which two scenes share.
        WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
        WavefrontGpu plainExecutor(*_registry, *_pool, std::make_shared<int>(0));
        WavefrontFrame rasterFrame = frame;
        AovFilm ray;
        AovFilm raster;
        AovFilm plain;

        rasterFrame.raster = true;
        rasterFrame.rasterSamples = side * side;
        ASSERT_TRUE(drawRays(executor, scene, frame, side, ray));
        ASSERT_TRUE(drawPasses(executor, scene, rasterFrame, WavefrontMotion(), raster));
        ASSERT_TRUE(drawRays(plainExecutor, plainScene, plainFrame, side, plain));

        const double effect = meanDifference(ray, plain);
        const double fromRay = meanDifference(raster, ray);
        const double fromPlain = meanDifference(raster, plain);

        std::printf("[   NOTE   ] the effect: %.4f; Raster from Ray: %.4f, from the plain render: %.4f\n", effect, fromRay, fromPlain);
        EXPECT_GT(effect, 0.1) << "the scene is too plain to test this";
        EXPECT_LT(fromRay, 0.05);
        EXPECT_GT(fromPlain, effect / 2.);
    }

    // The scene's Raster frame drawn from its camera hits alone shows what it shows when its cutouts are resolved
    // and its lights and bounces traced: the same surface, depth and ids at every pixel but a few where a hole's
    // edge falls by rounding, and the same colours but for those. The untraced frame builds no structure.
    void expectUntracedMatchesTraced(const UtilityScene& scene,
                                     WavefrontFrame frame,
                                     const WavefrontMotion& motion)
    {
        WavefrontGpu untraced(*_registry, *_pool, std::make_shared<int>(0));
        WavefrontGpu traced(*_registry, *_pool, std::make_shared<int>(0));
        AovFilm fast;
        AovFilm shared;

        frame.raster = true;
        traced.alwaysTraceRasterFrames(true);
        ASSERT_TRUE(drawPasses(untraced, scene, frame, motion, fast));
        EXPECT_TRUE(untraced.drewUntraced());
        EXPECT_EQ(0u, untraced.tracerStats().geometryBuilds);
        EXPECT_EQ(0u, untraced.tracerStats().instanceSceneBuilds);
        ASSERT_TRUE(drawPasses(traced, scene, frame, motion, shared));
        EXPECT_FALSE(traced.drewUntraced());

        int hits = 0;
        int mismatches = 0;
        std::map<std::uint32_t, int> seen;

        for (std::size_t pixel = 0; pixel < fast.geometry.size(); ++pixel) {
            if (shared.geometry[pixel] != Tracer::kNoHit) {
                ++hits;
                ++seen[shared.geometry[pixel]];
            }
            if (fast.geometry[pixel] != shared.geometry[pixel] || fast.primId[pixel] != shared.primId[pixel] || fast.instanceId[pixel] != shared.instanceId[pixel]
                || std::fabs(fast.depth[pixel] - shared.depth[pixel]) > 1e-4f * std::max(1.f, std::fabs(shared.depth[pixel]))) {
                ++mismatches;
            }
        }
        std::printf("[   NOTE   ] untraced from traced: %.6f; %d of %d hit pixels differ in depth or ids\n", meanDifference(fast, shared), mismatches, hits);
        EXPECT_GT(hits, kFrameSize * kFrameSize / 16);
        EXPECT_GE(seen.size(), 2u);
        EXPECT_LE(mismatches, hits / 100);
        EXPECT_LT(meanDifference(fast, shared), 1e-3);
    }

    gputest::ValidationCheck _check;
    std::unique_ptr<gpu::GpuDevice> _device;
    std::unique_ptr<gpu::GpuKernelRegistry> _registry;
    std::unique_ptr<gpu::GpuBufferPool> _pool;
    std::shared_ptr<GpuTracer> _tracer;
};

// One ctest entry runs a whole suite, and each case here compiles llvmpipe pipelines for tens of
// seconds, so the cases are spread over these suites to keep every entry well inside its timeout.
// They are grouped to balance run time, not by topic.
class NatronUtilityRasterPart1 : public NatronUtilityRaster { };
class NatronUtilityRasterPart2 : public NatronUtilityRaster { };
class NatronUtilityRasterPart3 : public NatronUtilityRaster { };
class NatronUtilityRasterPart4 : public NatronUtilityRaster { };
} // anon namespace

// Three turned cubes that hide parts of one another: the nearest surface wins whatever the draw order, and
// the ids are those a ray through each texel centre reports.
GPU_TEST_F(NatronUtilityRasterPart1, StaticCubesMatchTheRaysIds)
{
    UtilityScene scene;
    const UtilityScene::GeometryId cube = scene.addGeometry(SdfPath("/cube"), 1);
    const UtilityScene::GeometryId other = scene.addGeometry(SdfPath("/other"), 2);

    addCube(scene, cube);
    addCube(scene, other);
    // A turn about (1, 1, 0) keeps x + y, so the first cube's edges along its z lie on x + y = a + b - 1.55 for
    // corners (a, b). Texel centres sit on x + y = k / 6, so a translation summing to -1.5 would put centres on
    // those edges, a tie between the faces either side.
    scene.setInstances(cube, { placed(GfVec3d(1., 1., 0.), 35., GfVec3d(-1.05, -0.5, 0.)), placed(GfVec3d(0., 1., 1.), 60., GfVec3d(0.2, 1.2, -1.5)) });
    scene.setInstances(other, { placed(GfVec3d(1., 0., 1.), 20., GfVec3d(0.8, 0.3, 1.)) });
    ASSERT_TRUE(_tracer->update(scene.snapshot(), 2));

    std::shared_ptr<const GpuTracer::RasterScene> raster;
    const gpu::GpuStatus s = _tracer->rasterScene(raster);

    ASSERT_TRUE(s.ok()) << s.message;
    ASSERT_NE(nullptr, raster.get());
    ASSERT_EQ(2u, raster->geometries.size());
    EXPECT_EQ(3u, raster->geometries[0].instanceCount + raster->geometries[1].instanceCount);
    EXPECT_EQ(12u, raster->geometries[0].triangleCount);

    expectRaysAgree(0.5f, kSize * kSize / 8, true);
}

// At mid-shutter a quad that moves 4 to the right over it sits 2 along, which a ray at that time also sees.
GPU_TEST_F(NatronUtilityRasterPart1, ATranslatingQuadSitsAtItsInterpolatedPosition)
{
    UtilityScene scene;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/quad"), 1);

    scene.setTopology(id, quadPoints(), quadTriangles());
    moveInstance(scene, id, translation(-2., 0., 0.), translation(2., 0., 0.));
    ASSERT_TRUE(_tracer->update(UtilityScene::atShutter(scene.snapshot(), 0., 1., 1), 2));

    const std::vector<Ids> ids = rasterIds(0.5f);

    ASSERT_EQ(std::size_t(kSize) * kSize, ids.size());

    std::size_t inside = 0;
    std::size_t atOpen = 0;
    std::size_t elsewhere = 0;

    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            const bool hit = ids[std::size_t(y) * kSize + x][0] == 0u;
            const float wx = worldX(x);
            const float wy = worldY(y);

            if (wx > 0.f && wx < 1.f && wy > 0.f && wy < 1.f) {
                inside += hit ? 1 : 0;
            } else if (hit) {
                ++(wx > -2.f && wx < -1.f && wy > 0.f && wy < 1.f ? atOpen : elsewhere);
            }
        }
    }
    // The quad covers 6 by 6 texel centres there.
    EXPECT_EQ(36u, inside);
    EXPECT_EQ(0u, atOpen) << "the quad has left where the shutter opened";
    EXPECT_EQ(0u, elsewhere);
    // The quad's diagonal runs through texel centres, so only texels at least two from it and one in from its
    // sides are compared: three on each side of it.
    expectRaysAgree(0.5f, 6);
}

// Rotation is slerped: half-way through a quarter turn the quad has turned 45 degrees and kept its size,
// where blending the matrices would have shrunk it.
GPU_TEST_F(NatronUtilityRasterPart1, ASpinningQuadMatchesTheRaysAtItsTime)
{
    UtilityScene scene;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/quad"), 1);
    VtVec3fArray points = quadPoints();

    for (GfVec3f& point : points) {
        point = point * 3.f;
    }
    scene.setTopology(id, points, quadTriangles());
    moveInstance(scene, id, spin(0.), spin(90.));
    ASSERT_TRUE(_tracer->update(UtilityScene::atShutter(scene.snapshot(), 0., 1., 1), 2));
    for (const float time : { 0.f, 0.5f, 0.8f }) {
        SCOPED_TRACE(time);
        expectRaysAgree(time, 100);
    }
}

// One pass at the pixel centres and mid-shutter rebuilds the hits a ray query finds: away from the edges the
// colour, through the barycentrics, and the depth agree, and every id is the same.
GPU_TEST_F(NatronUtilityRasterPart1, OnePassMatchesRayModeOnACardAndACube)
{
    UtilityScene scene;

    cardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    WavefrontFrame frame = perspectiveFrame();
    AovFilm rays;
    AovFilm raster;

    ASSERT_TRUE(renderFrame(executor, scene, frame, rays));
    frame.raster = true;
    frame.rasterPass = WavefrontRasterPass();
    ASSERT_TRUE(renderFrame(executor, scene, frame, raster));

    int compared = 0;
    int idMismatches = 0;
    std::map<std::uint32_t, int> seen;

    for (int y = 0; y < kFrameSize; ++y) {
        for (int x = 0; x < kFrameSize; ++x) {
            const std::size_t pixel = static_cast<std::size_t>(y) * kFrameSize + x;

            if (!awayFromEdges(rays, x, y)) {
                continue;
            }
            ++compared;
            if (raster.geometry[pixel] != rays.geometry[pixel] || raster.primId[pixel] != rays.primId[pixel] || raster.instanceId[pixel] != rays.instanceId[pixel]) {
                if (++idMismatches <= 8) {
                    ADD_FAILURE() << "pixel (" << x << ", " << y << "): raster ids " << raster.geometry[pixel] << "/" << raster.primId[pixel] << "/" << raster.instanceId[pixel]
                                  << ", ray ids " << rays.geometry[pixel] << "/" << rays.primId[pixel] << "/" << rays.instanceId[pixel];
                }
                continue;
            }
            if (rays.geometry[pixel] == Tracer::kNoHit) {
                continue;
            }
            ++seen[rays.geometry[pixel]];

            const GfVec4f a = raster.filtered(pixel);
            const GfVec4f b = rays.filtered(pixel);

            for (int c = 0; c < 4; ++c) {
                EXPECT_NEAR(b[c], a[c], 1e-4f) << "colour " << c << " of pixel (" << x << ", " << y << ")";
            }
            EXPECT_NEAR(rays.depth[pixel], raster.depth[pixel], 1e-4f * std::max(1.f, std::fabs(rays.depth[pixel]))) << "depth of pixel (" << x << ", " << y << ")";
        }
    }
    EXPECT_EQ(0, idMismatches) << "of " << compared << " pixels away from edges";
    ASSERT_EQ(2u, seen.size());
    for (const auto& [geometry, pixels] : seen) {
        EXPECT_GE(pixels, 20) << "pixels of geometry " << geometry;
    }
}

// A stripe that moves one pixel over the shutter smears into a box: with the pixel filter narrowed to its
// centre, each pixel is white for the part of the shutter the stripe covers its centre, which N passes at
// the centres of N equal spans of the shutter find to within one span.
GPU_TEST_F(NatronUtilityRasterPart1, AStripeMovingOnePixelSmearsIntoABox)
{
    const int passes = 16;
    const double from = -0.25;
    UtilityScene scene;

    movingStripe(scene, from, 1.);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    WavefrontFrame frame = pixelFrame();
    AovFilm film;

    frame.raster = true;
    frame.rasterSamples = passes;
    frame.sampling.filterWidth = 1e-3f;
    ASSERT_TRUE(drawPasses(executor, scene, frame, openShutter(), film));

    const int row = kFrameSize / 2;
    double total = 0.;

    for (int x = 0; x < kFrameSize; ++x) {
        const double centre = x - kFrameSize / 2. + 0.5;
        const double expected = std::max(0., std::min(1., centre - from) - std::max(0., centre - from - 1.));
        const float got = film.filtered(static_cast<std::size_t>(row) * kFrameSize + x)[0];

        EXPECT_NEAR(expected, got, 1. / passes + 1e-3) << "pixel " << x;
        total += got;
    }
    EXPECT_NEAR(1., total, 1. / passes);
}

// Under the default Blackman-Harris filter an edge moving two pixels a pass smears into an even ramp: every pass
// adds a ninth of the edge's brightness, which the pixel filter's 1.5 pixels of jitter can move by a pixel but
// never weigh up or down, so no pixel steps by more than about a pass's share and the ramp's mean sits where
// the edge is at mid-shutter.
GPU_TEST_F(NatronUtilityRasterPart1, AnEdgeMovingUnderTheDefaultFilterSmearsEvenlyOverThePasses)
{
    const int passes = 9;
    const double distance = 2. * passes;
    UtilityScene scene;

    movingEdge(scene, -distance / 2., distance);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    WavefrontFrame frame = pixelFrame();
    AovFilm film;

    frame.raster = true;
    frame.rasterSamples = passes;
    frame.sampling.filter = eKernelPixelFilterBlackmanHarris;
    frame.sampling.filterWidth = 1.5f;
    ASSERT_TRUE(drawPasses(executor, scene, frame, openShutter(), film));

    const int row = kFrameSize / 2;
    std::vector<float> ramp(kFrameSize);
    double total = 0.;
    int partial = 0;

    for (int x = 0; x < kFrameSize; ++x) {
        ramp[x] = film.filtered(static_cast<std::size_t>(row) * kFrameSize + x)[0];
        total += ramp[x];
        partial += ramp[x] > 0.1f && ramp[x] < 0.9f ? 1 : 0;
    }
    for (int x = 0; x + 1 < kFrameSize; ++x) {
        EXPECT_LE(std::fabs(ramp[x + 1] - ramp[x]), 1.5f / passes) << "between pixels " << x << " and " << x + 1;
    }
    // The pixels left of the frame's centre are white at mid-shutter.
    EXPECT_NEAR(kFrameSize / 2., total, 0.5);
    EXPECT_GE(partial, static_cast<int>(0.7 * distance));
}

// A closed shutter draws every pass at the frame's own time, which is the scene without its motion.
GPU_TEST_F(NatronUtilityRasterPart2, AClosedShutterEqualsTheStaticRender)
{
    UtilityScene moving;
    UtilityScene still;

    movingStripe(moving, -0.25, 3.);
    movingStripe(still, -0.25, 0.);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    WavefrontFrame frame = pixelFrame();
    AovFilm closed;
    AovFilm reference;

    frame.raster = true;
    frame.rasterSamples = 4;
    ASSERT_TRUE(drawPasses(executor, moving, frame, WavefrontMotion(), closed));
    ASSERT_TRUE(drawPasses(executor, still, frame, WavefrontMotion(), reference));
    for (std::size_t pixel = 0; pixel < closed.color.size(); ++pixel) {
        for (int c = 0; c < 4; ++c) {
            ASSERT_NEAR(reference.filtered(pixel)[c], closed.filtered(pixel)[c], 1e-6f) << "pixel " << pixel;
        }
    }
}

// Tiles of a few pixels draw the same frame as one tile does.
GPU_TEST_F(NatronUtilityRasterPart2, SmallTilesEqualOneTile)
{
    UtilityScene scene;

    cardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    WavefrontFrame frame = perspectiveFrame();
    AovFilm whole;
    AovFilm tiled;

    frame.raster = true;
    frame.rasterSamples = 4;
    ASSERT_TRUE(drawPasses(executor, scene, frame, openShutter(), whole));
    executor.limitRasterTile(7);
    ASSERT_TRUE(drawPasses(executor, scene, frame, openShutter(), tiled));
    for (std::size_t pixel = 0; pixel < whole.color.size(); ++pixel) {
        ASSERT_EQ(whole.geometry[pixel], tiled.geometry[pixel]) << "pixel " << pixel;
        ASSERT_EQ(whole.primId[pixel], tiled.primId[pixel]) << "pixel " << pixel;
        for (int c = 0; c < 4; ++c) {
            ASSERT_NEAR(whole.filtered(pixel)[c], tiled.filtered(pixel)[c], 1e-5f) << "pixel " << pixel;
        }
    }
}

namespace {
// Counts the tiles of a frame of any size, each of which is one batch of the executor's.
class BatchCountingFilm : public WavefrontFilm {
public:
    virtual void writeTile(const WavefrontTile& tile) override
    {
        ++tiles;
        rows += tile.rect.height;
    }

    virtual WavefrontAovs aovs() const override
    {
        WavefrontAovs wanted(utilityAovBit(UtilityAov::Color));

        return wanted;
    }

    int tiles = 0;
    int rows = 0;
};
} // anon namespace

// A frame of more rays than the smallest batch, on a device with the memory for all of them, draws each pass
// in one batch: one compute submission in Ray mode, and in Raster mode one visibility submission before it, or none
// where one queue does both and the draws go into the compute submission.
GPU_TEST_F(NatronUtilityRasterPart2, APassThatFitsInMemoryIsOneSubmission)
{
    UtilityScene scene;

    cardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);
    const int side = 576;

    for (const bool raster : { false, true }) {
        SCOPED_TRACE(raster ? "Raster" : "Ray");

        WavefrontFrame frame = perspectiveFrame();
        BatchCountingFilm film;

        frame.window.width = side;
        frame.window.height = side;
        frame.raster = raster;
        frame.rasterPass = WavefrontRasterPass();
        ASSERT_TRUE(executor.render(scene.snapshot(), frame, film, stop, 2)) << executor.status().message;
        EXPECT_EQ(1, film.tiles);
        EXPECT_EQ(side, film.rows);
        EXPECT_EQ((raster && !executor.drawsVisibilityInComputeSubmissions()) ? 2u : 1u, executor.submissions());
    }
}

// The camera rays' hits come from the visibility buffer, and the shadow rays from them are traced: the panel
// above the frame shades the floor as in Ray mode.
GPU_TEST_F(NatronUtilityRasterPart3, ShadowsShowAsInRayMode)
{
    UtilityScene scene;
    UtilityScene plain;

    shadowedFloor(scene, true);
    shadowedFloor(plain, false);
    expectRasterShowsTheEffect(scene, pixelFrame(), plain, pixelFrame());
}

GPU_TEST_F(NatronUtilityRasterPart3, AMirrorReflectionShowsAsInRayMode)
{
    UtilityScene scene;

    mirrorAndBall(scene);

    WavefrontFrame reflected = pixelFrame();

    reflected.maxRayDepth = kWavefrontDefaultMaxRayDepth;

    WavefrontFrame unreflected = reflected;

    unreflected.maxRayDepth = 0;
    expectRasterShowsTheEffect(scene, reflected, scene, unreflected);
}

GPU_TEST_F(NatronUtilityRasterPart3, ARefractingBallShowsAsInRayMode)
{
    UtilityScene scene;

    glassBallAndBackdrop(scene);

    WavefrontFrame refracted = pixelFrame();

    refracted.maxRayDepth = kWavefrontDefaultMaxRayDepth;

    WavefrontFrame unrefracted = refracted;

    unrefracted.refractionDepth = 0;
    expectRasterShowsTheEffect(scene, refracted, scene, unrefracted);
}

// With no cutouts, lights or bounces every hit comes from the visibility buffer, so the frame builds no
// structure, and draws as it does with them built. A later frame that bounces builds them over the same scene.
GPU_TEST_F(NatronUtilityRasterPart3, ARasterFrameWithNothingToTraceBuildsNoStructures)
{
    UtilityScene scene;

    cardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    WavefrontGpu traced(*_registry, *_pool, std::make_shared<int>(0));
    WavefrontFrame frame = perspectiveFrame();
    AovFilm raster;
    AovFilm ray;
    AovFilm rasterAfterRay;

    frame.raster = true;
    frame.rasterSamples = 4;
    ASSERT_TRUE(drawPasses(executor, scene, frame, WavefrontMotion(), raster));
    EXPECT_EQ(0u, executor.tracerStats().geometryBuilds);
    EXPECT_EQ(0u, executor.tracerStats().instanceSceneBuilds);

    ASSERT_TRUE(drawRays(traced, scene, frame, 1, ray));
    EXPECT_EQ(2u, traced.tracerStats().geometryBuilds);
    ASSERT_TRUE(drawPasses(traced, scene, frame, WavefrontMotion(), rasterAfterRay));
    EXPECT_EQ(2u, traced.tracerStats().geometryBuilds);
    EXPECT_EQ(rasterAfterRay.geometry, raster.geometry);
    EXPECT_EQ(rasterAfterRay.primId, raster.primId);
    EXPECT_EQ(rasterAfterRay.instanceId, raster.instanceId);
    EXPECT_LT(meanDifference(rasterAfterRay, raster), 1e-6);

    WavefrontFrame bounced = frame;
    AovFilm bouncedFilm;

    bounced.maxRayDepth = kWavefrontDefaultMaxRayDepth;
    ASSERT_TRUE(drawPasses(executor, scene, bounced, WavefrontMotion(), bouncedFilm));
    EXPECT_EQ(2u, executor.tracerStats().geometryBuilds);
    EXPECT_EQ(1u, executor.tracerStats().instanceSceneBuilds);

    const Tracer::Stats built = executor.tracerStats();
    AovFilm rayAfter;

    ASSERT_TRUE(drawRays(executor, scene, frame, 1, rayAfter));
    EXPECT_EQ(built.geometryBuilds, executor.tracerStats().geometryBuilds);
    EXPECT_EQ(built.instanceSceneBuilds, executor.tracerStats().instanceSceneBuilds);
    EXPECT_EQ(built.instanceSceneUpdates, executor.tracerStats().instanceSceneUpdates);
}

// A Raster frame that traces shadows or bounces builds the structures itself when it is the executor's first,
// and matches Ray mode as it does after a Ray frame built them.
GPU_TEST_F(NatronUtilityRasterPart3, AFirstRasterFrameWithShadowsOrBouncesTracesAsRayMode)
{
    const int side = 4;

    for (const bool shadows : { true, false }) {
        SCOPED_TRACE(shadows ? "shadows" : "bounces");

        UtilityScene scene;
        WavefrontFrame frame = pixelFrame();

        if (shadows) {
            shadowedFloor(scene, true);
        } else {
            mirrorAndBall(scene);
            frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
        }

        WavefrontGpu rasterExecutor(*_registry, *_pool, std::make_shared<int>(0));
        WavefrontGpu rayExecutor(*_registry, *_pool, std::make_shared<int>(0));
        WavefrontFrame rasterFrame = frame;
        AovFilm raster;
        AovFilm ray;

        rasterFrame.raster = true;
        rasterFrame.rasterSamples = side * side;
        ASSERT_TRUE(drawPasses(rasterExecutor, scene, rasterFrame, WavefrontMotion(), raster));
        EXPECT_GT(rasterExecutor.tracerStats().geometryBuilds, 0u);
        EXPECT_EQ(1u, rasterExecutor.tracerStats().instanceSceneBuilds);
        ASSERT_TRUE(drawRays(rayExecutor, scene, frame, side, ray));
        EXPECT_LT(meanDifference(raster, ray), 0.05);
    }
}

// Over a moving panel, a frame that changes only its seed takes no new shutter snapshot and builds, refits and
// rebuilds nothing; an edit of the panel's points takes the snapshot again and refits its structure.
GPU_TEST_F(NatronUtilityRasterPart2, OnlyAGeometryEditRedoesTheFramesSetup)
{
    for (const bool raster : { false, true }) {
        SCOPED_TRACE(raster ? "Raster" : "Ray");

        UtilityScene scene;
        const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/panel"), 1);

        scene.setTopology(id, VtVec3fArray { GfVec3f(-10.f, -10.f, 0.f), GfVec3f(10.f, -10.f, 0.f), GfVec3f(10.f, 10.f, 0.f), GfVec3f(-10.f, 10.f, 0.f) }, quadTriangles());
        scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 1.f, 1.f, 1.f) });
        emitDisplayColor(scene, id);
        moveInstance(scene, id, translation(0., 0., 0.), translation(4., 0., 0.));

        WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
        const WavefrontMotion motion = openShutter();
        WavefrontFrame frame = pixelFrame();

        frame.raster = raster;
        frame.rasterSamples = 4;
        // Ray mode always traces; a light makes Raster mode trace too, so that both have structures to reuse.
        if (raster) {
            UtilityLightDesc sun;

            sun.type = UtilityLightDesc::eTypeDistant;
            sun.emission = GfVec3f(1.f);
            scene.setLight(SdfPath("/Sun"), std::make_shared<const UtilityLightDesc>(sun));
        }

        const auto draw = [&](const WavefrontFrame& drawn) {
            AovFilm film;
            const std::atomic<bool> stop(false);
            const bool ok = wavefrontDrawSamples(executor, scene.snapshot(), drawn, motion, film, stop, 2, std::function<void(std::size_t)>());

            EXPECT_TRUE(ok) << executor.status().message;

            return ok;
        };

        ASSERT_TRUE(draw(frame));
        EXPECT_EQ(1u, executor.shutterSnapshotsTaken());

        const Tracer::Stats first = executor.tracerStats();

        EXPECT_EQ(1u, first.geometryBuilds);
        EXPECT_EQ(1u, first.instanceSceneBuilds);

        WavefrontFrame reseeded = frame;

        reseeded.sampling.seed = frame.sampling.seed + 1;
        ASSERT_TRUE(draw(reseeded));
        EXPECT_EQ(1u, executor.shutterSnapshotsTaken());
        EXPECT_EQ(first.geometryBuilds, executor.tracerStats().geometryBuilds);
        EXPECT_EQ(first.geometryRefits, executor.tracerStats().geometryRefits);
        EXPECT_EQ(first.instanceSceneBuilds, executor.tracerStats().instanceSceneBuilds);
        EXPECT_EQ(first.instanceSceneUpdates, executor.tracerStats().instanceSceneUpdates);

        scene.setPoints(id, VtVec3fArray { GfVec3f(-10.f, -12.f, 0.f), GfVec3f(10.f, -12.f, 0.f), GfVec3f(10.f, 8.f, 0.f), GfVec3f(-10.f, 8.f, 0.f) });
        ASSERT_TRUE(draw(reseeded));
        EXPECT_EQ(2u, executor.shutterSnapshotsTaken());
        EXPECT_EQ(first.geometryRefits + 1, executor.tracerStats().geometryRefits);
        EXPECT_EQ(first.geometryBuilds, executor.tracerStats().geometryBuilds);
        EXPECT_EQ(first.instanceSceneBuilds + first.instanceSceneUpdates + 1, executor.tracerStats().instanceSceneBuilds + executor.tracerStats().instanceSceneUpdates);
    }
}

GPU_TEST_F(NatronUtilityRasterPart2, AnEditThatLeavesTheShadingTablesAsTheyWereUploadsNone)
{
    UtilityScene scene;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/panel"), 1);

    scene.setTopology(id, VtVec3fArray { GfVec3f(-10.f, -10.f, 0.f), GfVec3f(10.f, -10.f, 0.f), GfVec3f(10.f, 10.f, 0.f), GfVec3f(-10.f, 10.f, 0.f) }, quadTriangles());
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 1.f, 1.f, 1.f) });
    emitDisplayColor(scene, id);
    moveInstance(scene, id, translation(0., 0., 0.), translation(4., 0., 0.));

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    const WavefrontMotion motion = openShutter();
    const WavefrontFrame frame = pixelFrame();
    const auto draw = [&]() {
        AovFilm film;
        const std::atomic<bool> stop(false);
        const bool ok = wavefrontDrawSamples(executor, scene.snapshot(), frame, motion, film, stop, 2, std::function<void(std::size_t)>());

        EXPECT_TRUE(ok) << executor.status().message;

        return ok;
    };

    ASSERT_TRUE(draw());

    const std::size_t all = executor.shadeTablesUploaded();

    EXPECT_GT(all, 0u);
    EXPECT_EQ(0u, executor.shadeTableSetsKept());

    // The same motion again is a new scene version holding the same tables.
    const std::uint64_t before = scene.snapshot().version;

    moveInstance(scene, id, translation(0., 0., 0.), translation(4., 0., 0.));
    ASSERT_NE(before, scene.snapshot().version);
    ASSERT_TRUE(draw());
    EXPECT_EQ(all, executor.shadeTablesUploaded());
    EXPECT_EQ(1u, executor.shadeTableSetsKept());

    // A move changes the instance tables alone.
    moveInstance(scene, id, translation(1., 0., 0.), translation(5., 0., 0.));
    ASSERT_TRUE(draw());

    const std::size_t moved = executor.shadeTablesUploaded() - all;

    EXPECT_GT(moved, 0u);
    EXPECT_LT(moved, all);
    EXPECT_EQ(1u, executor.shadeTableSetsKept());

    // Points that move go up again, with the tables laid out from them.
    scene.setPoints(id, VtVec3fArray { GfVec3f(-10.f, -12.f, 0.f), GfVec3f(10.f, -12.f, 0.f), GfVec3f(10.f, 8.f, 0.f), GfVec3f(-10.f, 8.f, 0.f) });
    ASSERT_TRUE(draw());
    EXPECT_GT(executor.shadeTablesUploaded(), all + moved);
    EXPECT_EQ(1u, executor.shadeTableSetsKept());
}

GPU_TEST_F(NatronUtilityRasterPart2, ChangingTheSamplesOrTheSeedUploadsNoShadingTablesAndRendersAsAFreshFrameDoes)
{
    UtilityScene scene;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/panel"), 1);

    scene.setTopology(id, VtVec3fArray { GfVec3f(-10.f, -10.f, 0.f), GfVec3f(10.f, -10.f, 0.f), GfVec3f(10.f, 10.f, 0.f), GfVec3f(-10.f, 10.f, 0.f) }, quadTriangles());
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 1.f, 1.f, 1.f) });
    emitDisplayColor(scene, id);
    moveInstance(scene, id, translation(0., 0., 0.), translation(4., 0., 0.));

    const WavefrontMotion motion = openShutter();
    const auto frameAt = [](int passes, std::uint32_t seed) {
        WavefrontFrame frame = pixelFrame();

        frame.raster = true;
        frame.rasterSamples = passes;
        frame.sampling.seed = seed;

        return frame;
    };
    const auto draw = [&](WavefrontGpu& executor, const WavefrontFrame& frame, AovFilm& film) {
        const std::atomic<bool> stop(false);
        const bool ok = wavefrontDrawSamples(executor, scene.snapshot(), frame, motion, film, stop, 2, std::function<void(std::size_t)>());

        EXPECT_TRUE(ok) << executor.status().message;

        return ok;
    };

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    AovFilm first;

    ASSERT_TRUE(draw(executor, frameAt(4, 1), first));

    const std::size_t uploaded = executor.shadeTablesUploaded();
    const std::size_t kept = executor.shadeTableSetsKept();

    EXPECT_GT(uploaded, 0u);

    AovFilm moreSamples;

    ASSERT_TRUE(draw(executor, frameAt(7, 1), moreSamples));
    EXPECT_EQ(uploaded, executor.shadeTablesUploaded());
    EXPECT_EQ(kept, executor.shadeTableSetsKept());

    AovFilm reseeded;

    ASSERT_TRUE(draw(executor, frameAt(7, 9), reseeded));
    EXPECT_EQ(uploaded, executor.shadeTablesUploaded());
    EXPECT_EQ(kept, executor.shadeTableSetsKept());

    WavefrontGpu fresh(*_registry, *_pool, std::make_shared<int>(0));
    AovFilm freshMoreSamples;
    AovFilm freshReseeded;

    ASSERT_TRUE(draw(fresh, frameAt(7, 1), freshMoreSamples));
    ASSERT_TRUE(draw(fresh, frameAt(7, 9), freshReseeded));
    EXPECT_LT(meanDifference(moreSamples, freshMoreSamples), 1e-6);
    EXPECT_LT(meanDifference(reseeded, freshReseeded), 1e-6);
}

GPU_TEST_F(NatronUtilityRasterPart2, ChangingAMaterialStillUploadsTheShadingTables)
{
    UtilityScene scene;
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/panel"), 1);

    scene.setTopology(id, VtVec3fArray { GfVec3f(-10.f, -10.f, 0.f), GfVec3f(10.f, -10.f, 0.f), GfVec3f(10.f, 10.f, 0.f), GfVec3f(-10.f, 10.f, 0.f) }, quadTriangles());
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 1.f, 1.f, 1.f) });
    scene.setInstances(id, { GfMatrix4d(1.) });
    emitDisplayColor(scene, id);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    WavefrontFrame frame = pixelFrame();

    frame.raster = true;
    frame.rasterSamples = 2;

    const auto draw = [&](WavefrontGpu& tested, AovFilm& film) {
        const std::atomic<bool> stop(false);
        const bool ok = wavefrontDrawSamples(tested, scene.snapshot(), frame, WavefrontMotion(), film, stop, 2, std::function<void(std::size_t)>());

        EXPECT_TRUE(ok) << tested.status().message;

        return ok;
    };
    AovFilm before;

    ASSERT_TRUE(draw(executor, before));

    const std::size_t uploaded = executor.shadeTablesUploaded();

    UtilityMaterialDesc green;

    green.diffuseColor = GfVec3f(0.f);
    green.emissiveColor = GfVec3f(0.f, 1.f, 0.f);
    scene.setMaterial(SdfPath("/Emissive"), std::make_shared<const UtilityMaterialDesc>(green));

    AovFilm after;

    ASSERT_TRUE(draw(executor, after));
    EXPECT_GT(executor.shadeTablesUploaded(), uploaded);
    EXPECT_GT(meanDifference(before, after), 0.01);

    WavefrontGpu fresh(*_registry, *_pool, std::make_shared<int>(0));
    AovFilm freshAfter;

    ASSERT_TRUE(draw(fresh, freshAfter));
    EXPECT_LT(meanDifference(after, freshAfter), 1e-6);
}

namespace {
// Writes a checkerboard of 32-texel squares, so that a smeared plate shows in the shading cost as it would in a shot.
bool
writeCheckerPlate(const std::string& path,
                  int size)
{
    std::vector<unsigned char> bytes;

    bytes.reserve(static_cast<std::size_t>(size) * size * 4);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const bool light = ((x / 32) + (y / 32)) % 2 == 0;

            bytes.push_back(light ? 230 : 40);
            bytes.push_back(light ? 200 : 60);
            bytes.push_back(light ? 120 : 90);
            bytes.push_back(255);
        }
    }

    HioImage::StorageSpec spec;

    spec.width = size;
    spec.height = size;
    spec.depth = 1;
    spec.format = HioFormatUNorm8Vec4;
    spec.flipped = false;
    spec.data = bytes.data();

    const HioImageSharedPtr image = HioImage::OpenForWriting(path);

    return image && image->Write(spec);
}

class DiscardingFilm : public WavefrontFilm {
public:
    virtual void writeTile(const WavefrontTile&) override
    {
        ++tiles;
    }

    virtual WavefrontAovs aovs() const override
    {
        WavefrontAovs aovs(utilityAovBit(UtilityAov::Color));

        return aovs;
    }

    std::size_t tiles = 0;
};
} // anon namespace

// Set NATRON_UTILITY_RASTER_BENCH to run: an HD frame of a card carrying a plate projected from a camera, sliding
// and turning over an open shutter, drawn in Ray mode and in Raster mode at the same samples a pixel.
GPU_TEST_F(NatronUtilityRasterPart2, BenchAProjectedCardWithMotionBlurInRayAndRasterModes)
{
    if (!std::getenv("NATRON_UTILITY_RASTER_BENCH")) {
        std::printf("[  SKIPPED ] set NATRON_UTILITY_RASTER_BENCH to run the bench\n");

        return;
    }
    const int width = 1920;
    const int height = 1080;
    const int side = 6;
    const int reps = 3;
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    const std::string plate = dir.filePath(QString::fromUtf8("plate.png")).toStdString();

    ASSERT_TRUE(writeCheckerPlate(plate, 1024));

    GfFrustum camera;

    camera.SetPerspective(40., double(width) / height, 0.5, 100.);
    camera.SetPosition(GfVec3d(0., 0., 10.));

    GfMatrix4d toUnit(1.);

    toUnit.SetRow(0, GfVec4d(0.5, 0., 0., 0.));
    toUnit.SetRow(1, GfVec4d(0., 0.5, 0., 0.));
    toUnit.SetRow(3, GfVec4d(0.5, 0.5, 0., 1.));

    UtilityTextureRef texture;

    texture.asset = plate;
    texture.colorSpace = UtilityTextureRef::eColorSpaceRaw;

    UtilityMaterialDesc material;

    material.kind = UtilityMaterialDesc::eKindProject3D;
    material.projection.worldToProjector = camera.ComputeViewMatrix() * camera.ComputeProjectionMatrix() * toUnit;
    material.projection.projectorOrigin = GfVec4f(0.f, 0.f, 10.f, 1.f);
    material.projection.plate = 0;
    material.textureRefs.push_back(texture);

    UtilityScene scene;
    const UtilityScene::GeometryId card = scene.addGeometry(SdfPath("/card"), 1);

    scene.setTopology(card, VtVec3fArray { GfVec3f(-6.f, -4.f, 0.f), GfVec3f(6.f, -4.f, 0.f), GfVec3f(6.f, 4.f, 0.f), GfVec3f(-6.f, 4.f, 0.f) }, quadTriangles());
    scene.setMaterial(SdfPath("/Projection"), std::make_shared<const UtilityMaterialDesc>(material));
    scene.setMaterialId(card, SdfPath("/Projection"));
    moveInstance(scene, card, placed(GfVec3d(0., 1., 0.), -10., GfVec3d(-0.8, 0., 0.)), placed(GfVec3d(0., 1., 0.), 10., GfVec3d(0.8, 0., 0.)));
    EXPECT_TRUE(scene.warnings().empty());

    WavefrontFrame frame;

    frame.worldToView = camera.ComputeViewMatrix();
    frame.projection = camera.ComputeProjectionMatrix();
    frame.window.width = width;
    frame.window.height = height;
    frame.sampling.samplesPerSide = side;
    frame.sampling.seed = 7;
    frame.maxRayDepth = 0;
    frame.rasterSamples = side * side;

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    const WavefrontMotion motion = openShutter();
    const std::atomic<bool> stop(false);
    const auto seconds = [&](bool raster) {
        WavefrontFrame drawn = frame;
        DiscardingFilm film;

        drawn.raster = raster;

        const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        const bool ok = wavefrontDrawSamples(executor, scene.snapshot(), drawn, motion, film, stop, 2, std::function<void(std::size_t)>());
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();

        EXPECT_TRUE(ok) << executor.status().message;
        EXPECT_GT(film.tiles, 0u);

        return elapsed;
    };

    // Each mode once untimed, for its kernels' pipelines and the scene's device tables.
    seconds(false);
    seconds(true);
    EXPECT_TRUE(WavefrontGpu::waitForWarmUps(*_device, std::chrono::milliseconds(60000)));

    double ray = 0.;
    double raster = 0.;

    for (int rep = 0; rep < reps; ++rep) {
        ray += seconds(false) / reps;
        raster += seconds(true) / reps;
    }
    std::printf("[   BENCH  ] projected card, %dx%d, %d samples a pixel, open shutter, on %s: Ray %.3f s, Raster %.3f s, Raster %.2fx as fast\n",
                width,
                height,
                side * side,
                _device->info().name.c_str(),
                ray,
                raster,
                raster > 0. ? ray / raster : 0.);
}

namespace {
// Keeps every AOV on the device, as the render pass's film does, and reads them back once the frame is drawn.
class DeviceFilm : public WavefrontFilm {
public:
    // Without deviceMisses the device leaves misses as zero, which the buffers clearing ids to -1 patch on the host.
    explicit DeviceFilm(bool deviceMisses = true)
        : color(SdfPath("/color"))
        , depth(SdfPath("/depth"))
        , primId(SdfPath("/primId"))
        , instanceId(SdfPath("/instanceId"))
    {
        const GfVec3i size(kFrameSize, kFrameSize, 1);

        color.Allocate(size, HdFormatFloat32Vec4, false);
        depth.Allocate(size, HdFormatFloat32, false);
        primId.Allocate(size, HdFormatInt32, false);
        instanceId.Allocate(size, HdFormatInt32, false);
        // The tile film's miss values.
        color.clear(VtValue(GfVec4f(0.f)));
        depth.clear(VtValue(0.f));
        primId.clear(VtValue(-1));
        instanceId.clear(VtValue(-1));
        if (deviceMisses) {
            picks.setMisses({ &depth }, { &primId }, { &instanceId });
        }
    }

    // As the render pass starts a frame.
    void startOver()
    {
        color.clear(VtValue(GfVec4f(0.f)));
        depth.clear(VtValue(0.f));
        primId.clear(VtValue(-1));
        instanceId.clear(VtValue(-1));
        picks.drop();
    }

    virtual void writeTile(const WavefrontTile&) override
    {
        ++tiles;
    }

    virtual UtilityRenderBuffer* deviceColor() const override
    {
        return &color;
    }

    virtual UtilityDeviceAovs* deviceAovs() const override
    {
        return &picks;
    }

    virtual WavefrontAovs aovs() const override
    {
        return wavefrontBaseAovs();
    }

    virtual void frameDrawn() override
    {
        std::string error;

        color.publishPass();
        resolved = picks.publish({ &depth }, { &primId }, { &instanceId }, &error);
        EXPECT_TRUE(resolved) << error;
    }

    template <typename T>
    std::vector<T> read(UtilityRenderBuffer& buffer)
    {
        const T* pixels = static_cast<const T*>(buffer.Map());
        std::vector<T> values(pixels, pixels + static_cast<std::size_t>(kFrameSize) * kFrameSize);

        buffer.Unmap();

        return values;
    }

    mutable UtilityRenderBuffer color;
    UtilityRenderBuffer depth;
    UtilityRenderBuffer primId;
    UtilityRenderBuffer instanceId;
    mutable UtilityDeviceAovs picks;
    std::size_t tiles = 0;
    bool resolved = false;
};
} // anon namespace

// Every pass's depth and ids kept on the device and read back at the end are those a film taking each pass's
// tiles keeps: each pixel's heaviest sample, the first of equal ones, and the clear values where it missed.
GPU_TEST_F(NatronUtilityRasterPart4, DepthAndIdsKeptOnTheDeviceMatchThoseTakenInTiles)
{
    UtilityScene scene;

    cardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);

    for (const bool raster : { false, true }) {
        SCOPED_TRACE(raster ? "Raster" : "Ray");

        WavefrontFrame frame = perspectiveFrame();

        frame.raster = raster;
        frame.rasterSamples = 4;
        frame.sampling.samplesPerSide = 2;
        frame.sampling.filter = eKernelPixelFilterBlackmanHarris;
        frame.sampling.filterWidth = 2.f;

        AovFilm tiles;
        DeviceFilm device;

        ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), tiles, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
        ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), device, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
        EXPECT_EQ(0u, device.tiles);
        ASSERT_TRUE(device.resolved);

        // Publishing reads nothing back: each AOV comes back on its own, when it is mapped.
        const std::uint64_t readbacks = UtilityRenderBuffer::pickReadbackCount();

        (void)device.read<float>(device.color);
        EXPECT_EQ(readbacks, UtilityRenderBuffer::pickReadbackCount());

        const std::vector<float> depth = device.read<float>(device.depth);

        EXPECT_EQ(readbacks + 1, UtilityRenderBuffer::pickReadbackCount());
        const std::vector<std::int32_t> primId = device.read<std::int32_t>(device.primId);
        const std::vector<std::int32_t> instanceId = device.read<std::int32_t>(device.instanceId);
        int hits = 0;
        int mismatches = 0;

        for (std::size_t pixel = 0; pixel < depth.size(); ++pixel) {
            hits += tiles.geometry[pixel] != Tracer::kNoHit;
            if ((depth[pixel] != tiles.depth[pixel]) || (primId[pixel] != tiles.primId[pixel]) || (instanceId[pixel] != tiles.instanceId[pixel])) {
                if (++mismatches <= 8) {
                    ADD_FAILURE() << "pixel " << pixel << ": device " << depth[pixel] << "/" << primId[pixel] << "/" << instanceId[pixel] << ", tiles " << tiles.depth[pixel] << "/"
                                  << tiles.primId[pixel] << "/" << tiles.instanceId[pixel];
                }
            }
        }
        EXPECT_EQ(0, mismatches);
        EXPECT_GT(hits, 100);
        EXPECT_LT(hits, kFrameSize * kFrameSize);
    }
}

// Frames whose depth and ids nobody maps read none of them back, and a later frame's mapped after them are its own.
GPU_TEST_F(NatronUtilityRasterPart4, DepthAndIdsReadBackOnlyWhenMapped)
{
    UtilityScene scene;

    cardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);
    WavefrontFrame frame = perspectiveFrame();

    frame.raster = true;
    frame.rasterSamples = 4;

    for (const bool deviceMisses : { true, false }) {
        SCOPED_TRACE(deviceMisses ? "misses written on the device" : "misses patched on the host");

        AovFilm tiles;
        DeviceFilm device(deviceMisses);
        const std::uint64_t before = UtilityRenderBuffer::pickReadbackCount();
        const std::uint64_t copies = UtilityRenderBuffer::pickCopyCount();

        for (int colourOnly = 0; colourOnly < 2; ++colourOnly) {
            device.startOver();
            ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), device, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
            ASSERT_TRUE(device.resolved);
            (void)device.read<float>(device.color);
        }
        EXPECT_EQ(before, UtilityRenderBuffer::pickReadbackCount());
        // Published once, at the frame's end, the picks are handed over as they are.
        EXPECT_EQ(copies, UtilityRenderBuffer::pickCopyCount());

        device.startOver();
        ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), device, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
        ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), tiles, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;

        const std::vector<float> depth = device.read<float>(device.depth);
        const std::vector<std::int32_t> primId = device.read<std::int32_t>(device.primId);
        const std::vector<std::int32_t> instanceId = device.read<std::int32_t>(device.instanceId);

        // One plane each, and the hit plane too for each id buffer whose misses are patched on the host.
        EXPECT_EQ(before + (deviceMisses ? 3u : 5u), UtilityRenderBuffer::pickReadbackCount());

        int hits = 0;
        int mismatches = 0;

        for (std::size_t pixel = 0; pixel < depth.size(); ++pixel) {
            hits += tiles.geometry[pixel] != Tracer::kNoHit;
            if ((depth[pixel] != tiles.depth[pixel]) || (primId[pixel] != tiles.primId[pixel]) || (instanceId[pixel] != tiles.instanceId[pixel])) {
                if (++mismatches <= 8) {
                    ADD_FAILURE() << "pixel " << pixel << ": device " << depth[pixel] << "/" << primId[pixel] << "/" << instanceId[pixel] << ", tiles " << tiles.depth[pixel] << "/"
                                  << tiles.primId[pixel] << "/" << tiles.instanceId[pixel];
                }
            }
        }
        EXPECT_EQ(0, mismatches);
        EXPECT_GT(hits, 100);
        EXPECT_LT(hits, kFrameSize * kFrameSize);
    }
}

namespace {
// Publishes after every pass, as a watched frame does: the first pass's depth to buffers of its own, read back at
// once into earlySeen through one of them.
class EveryPassFilm : public DeviceFilm {
public:
    EveryPassFilm()
        : firstDepth(SdfPath("/firstDepth"))
        , earlyDepth(SdfPath("/earlyDepth"))
    {
        const GfVec3i size(kFrameSize, kFrameSize, 1);

        for (UtilityRenderBuffer* buffer : { &firstDepth, &earlyDepth }) {
            buffer->Allocate(size, HdFormatFloat32, false);
            buffer->clear(VtValue(0.f));
        }
    }

    virtual void passDrawn() override
    {
        std::string error;

        if (++passes == 1) {
            EXPECT_TRUE(picks.publish({ &firstDepth, &earlyDepth }, {}, {}, &error)) << error;
            earlySeen = read<float>(earlyDepth);
        } else {
            EXPECT_TRUE(picks.publish({ &depth }, { &primId }, { &instanceId }, &error)) << error;
        }
    }

    UtilityRenderBuffer firstDepth;
    UtilityRenderBuffer earlyDepth;
    std::vector<float> earlySeen;
    int passes = 0;
};
} // anon namespace

// Picks published after every pass are handed over without a copy, and the passes after merge into a copy of
// their own: a reader of earlier picks still sees them as they were, and the frame's last ones are those a film
// taking tiles keeps.
GPU_TEST_F(NatronUtilityRasterPart4, PicksPublishedEveryPassStayAsTheyWere)
{
    UtilityScene scene;

    cardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);
    WavefrontFrame frame = perspectiveFrame();

    // Ray mode, whose filter weighs each pass's samples differently, so that later passes replace some of the
    // first's: every Raster pass weighs the same, and a pixel keeps the first of equal samples.
    frame.raster = false;
    frame.sampling.samplesPerSide = 2;
    frame.sampling.filter = eKernelPixelFilterBlackmanHarris;
    frame.sampling.filterWidth = 2.f;

    AovFilm tiles;
    EveryPassFilm device;
    const std::uint64_t copies = UtilityRenderBuffer::pickCopyCount();

    ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), device, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
    ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), tiles, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
    ASSERT_EQ(4, device.passes);
    EXPECT_EQ(copies + 3u, UtilityRenderBuffer::pickCopyCount());

    const std::vector<float> first = device.read<float>(device.firstDepth);

    ASSERT_EQ(device.earlySeen.size(), first.size());
    EXPECT_TRUE(device.earlySeen == first);

    const std::vector<float> depth = device.read<float>(device.depth);
    const std::vector<std::int32_t> primId = device.read<std::int32_t>(device.primId);
    int mismatches = 0;

    EXPECT_FALSE(depth == first);
    for (std::size_t pixel = 0; pixel < depth.size(); ++pixel) {
        if ((depth[pixel] != tiles.depth[pixel]) || (primId[pixel] != tiles.primId[pixel])) {
            if (++mismatches <= 8) {
                ADD_FAILURE() << "pixel " << pixel << ": device " << depth[pixel] << "/" << primId[pixel] << ", tiles " << tiles.depth[pixel] << "/" << tiles.primId[pixel];
            }
        }
    }
    EXPECT_EQ(0, mismatches);
}

namespace {
// Shows only the frame's last pass, so that the executor may leave the passes before it running.
class LastPassFilm : public DeviceFilm {
public:
    virtual bool showsNextPass() override
    {
        return false;
    }
};
} // anon namespace

// Passes left running on the device, several ahead of the host, accumulate the colour that passes waited for one by one
// do, in Ray and Raster mode and with the short submissions of an interactive frame.
GPU_TEST_F(NatronUtilityRasterPart4, PassesLeftRunningDrawWhatPassesWaitedForDraw)
{
    UtilityScene scene;

    cardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);

    for (const bool raster : { false, true }) {
        for (const bool interactive : { false, true }) {
            SCOPED_TRACE(std::string(raster ? "Raster" : "Ray") + (interactive ? ", interactive" : ""));

            WavefrontFrame frame = perspectiveFrame();

            frame.raster = raster;
            frame.rasterSamples = 8;
            frame.sampling.samplesPerSide = 3;
            frame.sampling.filter = eKernelPixelFilterBlackmanHarris;
            frame.sampling.filterWidth = 2.f;
            frame.interactive = interactive;

            DeviceFilm waited;
            LastPassFilm ahead;

            ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), waited, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
            ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), ahead, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
            EXPECT_EQ(0u, ahead.tiles);
            ASSERT_TRUE(ahead.resolved);

            const std::vector<GfVec4f> expected = waited.read<GfVec4f>(waited.color);
            const std::vector<GfVec4f> colour = ahead.read<GfVec4f>(ahead.color);
            int mismatches = 0;
            int lit = 0;

            ASSERT_EQ(expected.size(), colour.size());
            for (std::size_t pixel = 0; pixel < colour.size(); ++pixel) {
                lit += expected[pixel][3] > 0.f;
                if (colour[pixel] != expected[pixel]) {
                    if (++mismatches <= 8) {
                        ADD_FAILURE() << "pixel " << pixel << ": ahead " << colour[pixel] << ", waited " << expected[pixel];
                    }
                }
            }
            EXPECT_EQ(0, mismatches);
            EXPECT_GT(lit, 100);
        }
    }
}

namespace {
WavefrontFrame
batchedRasterFrame()
{
    WavefrontFrame frame = perspectiveFrame();

    frame.raster = true;
    frame.rasterSamples = 8;
    frame.sampling.samplesPerSide = 3;
    frame.sampling.filter = eKernelPixelFilterBlackmanHarris;
    frame.sampling.filterWidth = 2.f;

    return frame;
}

int
colourMismatches(const std::vector<GfVec4f>& colour,
                 const std::vector<GfVec4f>& expected)
{
    int mismatches = 0;

    for (std::size_t pixel = 0; pixel < colour.size(); ++pixel) {
        if (colour[pixel] != expected[pixel]) {
            if (++mismatches <= 8) {
                ADD_FAILURE() << "pixel " << pixel << ": " << colour[pixel] << ", expected " << expected[pixel];
            }
        }
    }

    return mismatches;
}

// A device time per kernel thread far below any device's, so that the most passes allowed fit one submission of
// even an interactive frame. A loaded runner times passes slow enough that each takes a submission of its own.
const double kFastPassNsPerWork = 1e-3;
} // anon namespace

// On a device fast enough, the passes the film does not show go several to a submission, and draw what passes
// submitted and waited for one by one draw.
GPU_TEST_F(NatronUtilityRasterPart4, PassesBatchedIntoOneSubmissionDrawWhatPassesWaitedForDraw)
{
    UtilityScene scene;

    cardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);

    // The fixed time below would hide passes never timed, which leave every pass a submission of its own. That one
    // frame learns a time holds however fast the device is.
    {
        DeviceFilm timed;

        ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), batchedRasterFrame(), openShutter(), timed, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
        EXPECT_GT(executor.passTimeForTesting(true), 0.);
    }

    executor.fixPassTimeForTesting(kFastPassNsPerWork);

    for (const bool interactive : { false, true }) {
        SCOPED_TRACE(interactive ? "interactive" : "final");

        WavefrontFrame frame = batchedRasterFrame();

        frame.interactive = interactive;

        DeviceFilm waited;
        LastPassFilm batched;

        ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), waited, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;

        const std::size_t joinedBefore = executor.batchesJoined();

        ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), batched, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
        EXPECT_GT(executor.batchesJoined(), joinedBefore);
        ASSERT_TRUE(batched.resolved);

        const std::vector<GfVec4f> expected = waited.read<GfVec4f>(waited.color);
        const std::vector<GfVec4f> colour = batched.read<GfVec4f>(batched.color);

        ASSERT_EQ(expected.size(), colour.size());
        EXPECT_EQ(0, colourMismatches(colour, expected));
    }
}

// A stop between submissions ends the frame at once, dropping the passes recorded and not yet submitted, and the
// next frame draws all its passes as though none had been. Passes shaded together are recorded as one, so a stop
// lands between them only at their group's ends: one pass to a batch, it ends the frame between any two passes,
// and with several, at least after the first pass, which is always drawn alone.
GPU_TEST_F(NatronUtilityRasterPart4, AStopBetweenBatchedSubmissionsEndsTheFrameAndTheNextDrawsWhole)
{
    UtilityScene scene;

    cardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    std::atomic<bool> stop(false);
    const WavefrontFrame frame = batchedRasterFrame();
    DeviceFilm waited;

    executor.fixPassTimeForTesting(kFastPassNsPerWork);

    ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), waited, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
    EXPECT_GT(executor.rasterLayersDrawn(), 1u);

    const std::vector<GfVec4f> expected = waited.read<GfVec4f>(waited.color);

    for (const std::uint32_t layers : { 1u, 0u }) {
        SCOPED_TRACE(layers == 1 ? "one pass to a batch" : "several passes to a batch");

        const std::size_t stopAt = layers == 1 ? 4 : 1;
        const std::size_t joinedBefore = executor.batchesJoined();
        std::size_t passesDone = 0;
        LastPassFilm stopped;
        const auto stopAfter = [&stop, &passesDone, stopAt](std::size_t done) {
            passesDone = done;
            if (done == stopAt) {
                stop.store(true);
            }
        };

        executor.limitRasterLayers(layers);
        EXPECT_FALSE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), stopped, stop, 2, stopAfter));
        EXPECT_EQ(Tracer::Status::Stopped, executor.status().status) << executor.status().message;
        EXPECT_EQ(stopAt, passesDone);
        if (layers == 1) {
            EXPECT_GT(executor.batchesJoined(), joinedBefore);
        }
        EXPECT_FALSE(stopped.resolved);

        stop.store(false);
        executor.limitRasterLayers(0);

        LastPassFilm whole;

        ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), whole, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
        ASSERT_TRUE(whole.resolved);

        const std::vector<GfVec4f> colour = whole.read<GfVec4f>(whole.color);

        ASSERT_EQ(expected.size(), colour.size());
        EXPECT_EQ(0, colourMismatches(colour, expected));
    }
}

namespace {
// cardAndCube() unlit: both black, fully metallic and emitting their displayColor, under a sun, so that what a
// camera ray hits first decides its pixel whatever the lights and the bounces.
void
unlitCardAndCube(UtilityScene& scene)
{
    cardAndCube(scene);

    UtilityMaterialDesc unlit = emitting(GfVec3f(0.f));

    unlit.emissiveFromDisplayColor = true;
    scene.setMaterial(SdfPath("/Emissive"), std::make_shared<const UtilityMaterialDesc>(unlit));

    UtilityLightDesc sun;

    sun.type = UtilityLightDesc::eTypeDistant;
    sun.angleDegrees = 0.f;
    sun.emission = GfVec3f(3.f);
    scene.setLight(SdfPath("/Sun"), std::make_shared<const UtilityLightDesc>(sun));
}

// A card sliding and turning over the shutter in front of an emitting backdrop, carrying a plate projected
// from a camera whose view covers only the card's middle: the rest of the card is a hole the backdrop shows
// through.
void
projectedCardOverBackdrop(UtilityScene& scene,
                          const std::string& plate)
{
    GfFrustum projector;

    projector.SetPerspective(14., 1., 0.5, 100.);
    projector.SetPosition(GfVec3d(0., 0., 10.));

    GfMatrix4d toUnit(1.);

    toUnit.SetRow(0, GfVec4d(0.5, 0., 0., 0.));
    toUnit.SetRow(1, GfVec4d(0., 0.5, 0., 0.));
    toUnit.SetRow(3, GfVec4d(0.5, 0.5, 0., 1.));

    UtilityTextureRef texture;

    texture.asset = plate;
    texture.colorSpace = UtilityTextureRef::eColorSpaceRaw;

    UtilityMaterialDesc material;

    material.kind = UtilityMaterialDesc::eKindProject3D;
    material.projection.worldToProjector = projector.ComputeViewMatrix() * projector.ComputeProjectionMatrix() * toUnit;
    material.projection.projectorOrigin = GfVec4f(0.f, 0.f, 10.f, 1.f);
    material.projection.plate = 0;
    material.textureRefs.push_back(texture);

    const UtilityScene::GeometryId card = scene.addGeometry(SdfPath("/card"), 1);

    scene.setTopology(card, VtVec3fArray { GfVec3f(-2.f, -2.f, 0.f), GfVec3f(2.f, -2.f, 0.f), GfVec3f(2.f, 2.f, 0.f), GfVec3f(-2.f, 2.f, 0.f) }, quadTriangles());
    scene.setMaterial(SdfPath("/Projection"), std::make_shared<const UtilityMaterialDesc>(material));
    scene.setMaterialId(card, SdfPath("/Projection"));
    moveInstance(scene, card, placed(GfVec3d(0., 1., 0.), -10., GfVec3d(-0.3, 0., 0.)), placed(GfVec3d(0., 1., 0.), 10., GfVec3d(0.3, 0., 0.)));
    addPanel(scene, "Backdrop", 2, GfVec3d(0., 0., -3.), GfVec3d(6., 0., 0.), GfVec3d(0., 6., 0.), addMaterial(scene, "Backdrop", emitting(GfVec3f(0.2f, 0.4f, 0.9f))));
}
} // anon namespace

// Where one queue does both graphics and compute, the visibility buffers drawn into the compute submissions, with
// the passes their batches share left running, draw to the bit what drawing them in submissions of their own draws:
// in one tile and in several, over a plain scene and one whose projection leaves holes.
GPU_TEST_F(NatronUtilityRasterPart4, VisibilityDrawnInTheComputeSubmissionsDrawsWhatSeparateSubmissionsDraw)
{
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    const std::string plate = dir.filePath(QString::fromUtf8("plate.png")).toStdString();

    ASSERT_TRUE(writeCheckerPlate(plate, 256));

    WavefrontGpu together(*_registry, *_pool, std::make_shared<int>(0));
    WavefrontGpu apart(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);

    if (!together.drawsVisibilityInComputeSubmissions()) {
        GPUTEST_SKIP_TEST() << "the device draws on a queue apart from its compute work";
    }
    apart.drawVisibilityApartForTesting(true);
    EXPECT_FALSE(apart.drawsVisibilityInComputeSubmissions());
    together.fixPassTimeForTesting(kFastPassNsPerWork);
    apart.fixPassTimeForTesting(kFastPassNsPerWork);

    for (const bool projected : { false, true }) {
        UtilityScene scene;

        if (projected) {
            projectedCardOverBackdrop(scene, plate);
        } else {
            cardAndCube(scene);
        }

        WavefrontFrame frame = batchedRasterFrame();

        if (projected) {
            frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
        }
        for (const std::uint32_t tile : { 0u, 16u }) {
            together.limitRasterTile(tile);
            apart.limitRasterTile(tile);
            for (const bool ahead : { false, true }) {
                SCOPED_TRACE(std::string(projected ? "projected" : "card and cube") + (tile ? ", in tiles" : "") + (ahead ? ", passes left running" : ""));

                DeviceFilm waitedExpected;
                DeviceFilm waitedDrawn;
                LastPassFilm aheadExpected;
                LastPassFilm aheadDrawn;
                DeviceFilm& expected = ahead ? aheadExpected : waitedExpected;
                DeviceFilm& drawn = ahead ? aheadDrawn : waitedDrawn;

                ASSERT_TRUE(wavefrontDrawSamples(apart, scene.snapshot(), frame, openShutter(), expected, stop, 2, std::function<void(std::size_t)>())) << apart.status().message;
                ASSERT_TRUE(wavefrontDrawSamples(together, scene.snapshot(), frame, openShutter(), drawn, stop, 2, std::function<void(std::size_t)>())) << together.status().message;
                ASSERT_TRUE(expected.resolved);
                ASSERT_TRUE(drawn.resolved);

                const std::vector<GfVec4f> colour = expected.read<GfVec4f>(expected.color);
                const std::vector<float> depth = expected.read<float>(expected.depth);
                const std::vector<float> drawnDepth = drawn.read<float>(drawn.depth);
                const std::vector<std::int32_t> primId = expected.read<std::int32_t>(expected.primId);
                const std::vector<std::int32_t> drawnPrimId = drawn.read<std::int32_t>(drawn.primId);
                int lit = 0;
                int mismatches = 0;

                for (const GfVec4f& pixel : colour) {
                    lit += pixel[3] > 0.f;
                }
                EXPECT_GT(lit, 100);
                EXPECT_EQ(0, colourMismatches(drawn.read<GfVec4f>(drawn.color), colour));
                ASSERT_EQ(depth.size(), drawnDepth.size());
                ASSERT_EQ(primId.size(), drawnPrimId.size());
                for (std::size_t pixel = 0; pixel < depth.size(); ++pixel) {
                    if (((depth[pixel] != drawnDepth[pixel]) || (primId[pixel] != drawnPrimId[pixel])) && (++mismatches <= 8)) {
                        ADD_FAILURE() << "pixel " << pixel << ": " << drawnDepth[pixel] << "/" << drawnPrimId[pixel] << ", expected " << depth[pixel] << "/" << primId[pixel];
                    }
                }
                EXPECT_EQ(0, mismatches);
            }
        }
    }
}

// Where one queue does both graphics and compute, the passes of a Raster frame the film does not show take less
// than a third of a submission each on a device fast enough, as the executor's count after each pass tells.
GPU_TEST_F(NatronUtilityRasterPart4, PassesLeftRunningTakeAFractionOfASubmissionEach)
{
    UtilityScene scene;

    cardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);

    if (!executor.drawsVisibilityInComputeSubmissions()) {
        GPUTEST_SKIP_TEST() << "the device draws on a queue apart from its compute work";
    }
    executor.fixPassTimeForTesting(kFastPassNsPerWork);

    WavefrontFrame frame = batchedRasterFrame();
    LastPassFilm film;
    std::size_t submits = 0;
    std::size_t passes = 0;

    frame.rasterSamples = 32;
    ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), film, stop, 2, [&executor, &submits, &passes](std::size_t done) {
        submits += executor.submissions();
        passes = done;
    })) << executor.status().message;
    ASSERT_TRUE(film.resolved);
    ASSERT_EQ(32u, passes);
    EXPECT_GT(submits, 0u);

    const double perPass = static_cast<double>(submits) / static_cast<double>(passes);

    std::printf("[   NOTE   ] %zu submissions for %zu passes\n", submits, passes);
    EXPECT_LE(perPass, 0.3);
}

// Every pass of a frame recorded in one executor call draws exactly what a render() for each pass draws, in Ray
// and Raster mode with motion blur, on the device and in tiles, whether the film waits for every pass or only the
// last; the scene, its tables and its tracer are checked once for the frame instead of once a pass.
GPU_TEST_F(NatronUtilityRasterPart3, PassesRecordedInOneCallDrawWhatARenderAPassDraws)
{
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    const std::string plate = dir.filePath(QString::fromUtf8("plate.png")).toStdString();

    ASSERT_TRUE(writeCheckerPlate(plate, 256));

    UtilityScene scene;

    projectedCardOverBackdrop(scene, plate);

    WavefrontGpu together(*_registry, *_pool, std::make_shared<int>(0));
    WavefrontGpu oneByOne(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);

    oneByOne.renderPassesOneByOne(true);

    const auto expectSame = [](const char* what, const auto& expected, const auto& drawn) {
        int mismatches = 0;

        ASSERT_EQ(expected.size(), drawn.size()) << what;
        for (std::size_t pixel = 0; pixel < drawn.size(); ++pixel) {
            if (!(drawn[pixel] == expected[pixel]) && (++mismatches <= 8)) {
                ADD_FAILURE() << what << " at pixel " << pixel << ": one call " << drawn[pixel] << ", one render a pass " << expected[pixel];
            }
        }
        EXPECT_EQ(0, mismatches) << what;
    };

    for (const bool raster : { false, true }) {
        WavefrontFrame frame = perspectiveFrame();

        frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
        frame.raster = raster;
        frame.rasterSamples = 8;
        frame.sampling.samplesPerSide = 3;
        frame.sampling.filter = eKernelPixelFilterBlackmanHarris;
        frame.sampling.filterWidth = 2.f;

        const std::size_t passes = raster ? 8u : 9u;
        const auto draw = [&](WavefrontGpu& executor, WavefrontFilm& film) {
            const std::size_t prepared = executor.framesPrepared();
            std::size_t progressed = 0;
            const bool ok = wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), film, stop, 2, [&progressed](std::size_t done) {
                progressed = done;
            });

            EXPECT_TRUE(ok) << executor.status().message;
            EXPECT_EQ(passes, progressed);
            EXPECT_EQ(prepared + (&executor == &oneByOne ? passes : 1u), executor.framesPrepared());

            return ok;
        };

        for (const bool waits : { true, false }) {
            SCOPED_TRACE(std::string(raster ? "Raster" : "Ray") + (waits ? ", every pass waited for" : ", passes left running"));

            DeviceFilm waitedExpected;
            DeviceFilm waitedDrawn;
            LastPassFilm aheadExpected;
            LastPassFilm aheadDrawn;
            DeviceFilm& expected = waits ? waitedExpected : aheadExpected;
            DeviceFilm& drawn = waits ? waitedDrawn : aheadDrawn;

            ASSERT_TRUE(draw(oneByOne, expected));
            ASSERT_TRUE(draw(together, drawn));
            ASSERT_TRUE(expected.resolved);
            ASSERT_TRUE(drawn.resolved);

            const std::vector<GfVec4f> colour = expected.read<GfVec4f>(expected.color);
            int lit = 0;

            for (const GfVec4f& pixel : colour) {
                lit += pixel[3] > 0.f;
            }
            EXPECT_GT(lit, 100);
            expectSame("colour", colour, drawn.read<GfVec4f>(drawn.color));
            expectSame("depth", expected.read<float>(expected.depth), drawn.read<float>(drawn.depth));
            expectSame("primId", expected.read<std::int32_t>(expected.primId), drawn.read<std::int32_t>(drawn.primId));
            expectSame("instanceId", expected.read<std::int32_t>(expected.instanceId), drawn.read<std::int32_t>(drawn.instanceId));
        }

        SCOPED_TRACE(std::string(raster ? "Raster" : "Ray") + ", in tiles");

        AovFilm expected;
        AovFilm drawn;

        ASSERT_TRUE(draw(oneByOne, expected));
        ASSERT_TRUE(draw(together, drawn));
        EXPECT_EQ(static_cast<int>(passes), drawn.passes);
        expectSame("colour", expected.color, drawn.color);
        expectSame("weight", expected.weight, drawn.weight);
        expectSame("depth", expected.depth, drawn.depth);
        expectSame("primId", expected.primId, drawn.primId);
        expectSame("instanceId", expected.instanceId, drawn.instanceId);
        expectSame("geometry", expected.geometry, drawn.geometry);
    }
}

// Unlit surfaces under a sun, at the default ray depth: neither the light nor the bounces change a pixel, so the
// frame is drawn from its camera hits alone and matches the frame that traces them.
GPU_TEST_F(NatronUtilityRasterPart1, AnUnlitCardAndCubeDrawUntracedAsTraced)
{
    UtilityScene scene;

    unlitCardAndCube(scene);

    WavefrontFrame frame = perspectiveFrame();

    frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
    frame.rasterSamples = 4;
    expectUntracedMatchesTraced(scene, frame, WavefrontMotion());
}

// A projection's holes are left undrawn by the visibility pass, which shows the backdrop behind them as tracing
// past them does, over a shutter that moves the card between the passes.
GPU_TEST_F(NatronUtilityRasterPart2, AProjectedCardWithHolesAndMotionBlurDrawsUntracedAsTraced)
{
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    const std::string plate = dir.filePath(QString::fromUtf8("plate.png")).toStdString();

    ASSERT_TRUE(writeCheckerPlate(plate, 256));

    UtilityScene scene;

    projectedCardOverBackdrop(scene, plate);
    EXPECT_TRUE(scene.warnings().empty());

    WavefrontFrame frame = perspectiveFrame();

    frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
    frame.rasterSamples = 9;
    expectUntracedMatchesTraced(scene, frame, openShutter());

    // The holes show: the backdrop is seen through the card's edges as well as around it.
    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    AovFilm film;

    frame.raster = true;
    ASSERT_TRUE(drawPasses(executor, scene, frame, openShutter(), film));

    int card = 0;
    int backdrop = 0;

    for (int y = kFrameSize / 4; y < 3 * kFrameSize / 4; ++y) {
        for (int x = kFrameSize / 4; x < 3 * kFrameSize / 4; ++x) {
            const std::uint32_t geometry = film.geometry[static_cast<std::size_t>(y) * kFrameSize + x];

            card += geometry != Tracer::kNoHit && geometry == film.geometry[static_cast<std::size_t>(kFrameSize / 2) * kFrameSize + kFrameSize / 2];
            backdrop += geometry != Tracer::kNoHit && geometry != film.geometry[static_cast<std::size_t>(kFrameSize / 2) * kFrameSize + kFrameSize / 2];
        }
    }
    EXPECT_GT(card, 20);
    EXPECT_GT(backdrop, 20);
}

// What lights or bounces change keeps tracing: a lit floor under a sun with a shadow on it, a mirror at the
// default ray depth, and a black PreviewSurface that emits but whose default specular lobe still reflects.
GPU_TEST_F(NatronUtilityRasterPart3, AFrameThatShadowsOrReflectsIsTraced)
{
    for (int which = 0; which < 3; ++which) {
        SCOPED_TRACE(which == 0 ? "shadows" : which == 1 ? "mirror"
                                                         : "specular");

        UtilityScene scene;
        WavefrontFrame frame = which == 2 ? perspectiveFrame() : pixelFrame();

        if (which == 0) {
            shadowedFloor(scene, true);
        } else if (which == 1) {
            mirrorAndBall(scene);
        } else {
            cardAndCube(scene);
        }
        frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
        frame.raster = true;
        frame.rasterSamples = 1;

        WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
        AovFilm film;

        ASSERT_TRUE(drawPasses(executor, scene, frame, WavefrontMotion(), film));
        EXPECT_FALSE(executor.drewUntraced());
        EXPECT_GT(executor.tracerStats().instanceSceneBuilds, 0u);
    }
}

namespace {
// A white square twelve pixels wide about the origin, moving from open to close over the shutter.
void
movingSquare(UtilityScene& scene,
             const GfMatrix4d& open,
             const GfMatrix4d& close)
{
    const UtilityScene::GeometryId id = scene.addGeometry(SdfPath("/square"), 1);

    scene.setTopology(id, VtVec3fArray { GfVec3f(-6.f, -6.f, 0.f), GfVec3f(6.f, -6.f, 0.f), GfVec3f(6.f, 6.f, 0.f), GfVec3f(-6.f, 6.f, 0.f) }, quadTriangles());
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { GfVec4f(1.f, 1.f, 1.f, 1.f) });
    emitDisplayColor(scene, id);
    moveInstance(scene, id, open, close);
}

const int kAnalyticPasses = 32;

class NatronUtilityRasterPart5 : public NatronUtilityRaster {
protected:
    // Draws the frame's 32 passes one by one and from lists of slotCount entries a pixel. The lists keep the passes'
    // times and jitters, but solve each pixel's coverage in single precision rather than draw it, so where an edge
    // crosses a pixel its samples may fall to the other side: the two differ by under meanBound on average and not
    // at all in which surface a pixel away from the edges sees.
    void expectListsMatchPasses(const UtilityScene& scene,
                                WavefrontFrame frame,
                                std::uint32_t slotCount,
                                std::uint32_t tileLimit,
                                double meanBound,
                                AovFilm& passes,
                                AovFilm& lists,
                                WavefrontAnalyticStats& stats)
    {
        WavefrontGpu oneByOne(*_registry, *_pool, std::make_shared<int>(0));
        WavefrontGpu analytic(*_registry, *_pool, std::make_shared<int>(0));

        frame.raster = true;
        frame.rasterSamples = kAnalyticPasses;
        oneByOne.useAnalyticRaster(0);
        analytic.useAnalyticRaster(slotCount);
        if (tileLimit > 0) {
            oneByOne.limitRasterTile(tileLimit);
            analytic.limitRasterTile(tileLimit);
        }
        ASSERT_TRUE(drawPasses(oneByOne, scene, frame, openShutter(), passes));
        ASSERT_TRUE(drawPasses(analytic, scene, frame, openShutter(), lists));
        stats = analytic.analyticRasterStats();
        EXPECT_EQ(0u, oneByOne.analyticRasterStats().frames);

        int compared = 0;
        int mismatches = 0;

        for (int y = 0; y < kFrameSize; ++y) {
            for (int x = 0; x < kFrameSize; ++x) {
                const std::size_t pixel = static_cast<std::size_t>(y) * kFrameSize + x;

                if (!awayFromEdges(passes, x, y)) {
                    continue;
                }
                ++compared;
                if (passes.geometry[pixel] != lists.geometry[pixel] || passes.primId[pixel] != lists.primId[pixel]) {
                    ++mismatches;
                }
            }
        }

        const double mean = meanDifference(lists, passes);

        std::printf("[   NOTE   ] lists from passes: %.5f; %d of %d pixels away from edges see another surface; %zu tiles, %zu fell back\n",
                    mean, mismatches, compared, stats.tiles, stats.fallbackTiles);
        EXPECT_LT(mean, meanBound);
        EXPECT_EQ(0, mismatches);
        EXPECT_GT(compared, kFrameSize * kFrameSize / 2);
    }

    // Draws the frame's 32 passes from lists of slotCount entries a pixel, shaded as shading and buckets say.
    void drawShaded(const UtilityScene& scene,
                    WavefrontFrame frame,
                    std::uint32_t slotCount,
                    WavefrontAnalyticShading shading,
                    std::uint32_t buckets,
                    AovFilm& film,
                    WavefrontAnalyticStats& stats)
    {
        WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));

        frame.raster = true;
        frame.rasterSamples = kAnalyticPasses;
        executor.useAnalyticRaster(slotCount, shading, buckets);
        ASSERT_TRUE(drawPasses(executor, scene, frame, openShutter(), film));
        stats = executor.analyticRasterStats();
    }
};
} // anon namespace

// The lists are off unless the executor or the environment asks for them, and asked for they draw a moving frame.
GPU_TEST_F(NatronUtilityRasterPart5, ListsAreOnlyDrawnWhenAskedFor)
{
    UtilityScene scene;

    movingStripe(scene, -0.25, 3.);

    WavefrontFrame frame = pixelFrame();

    frame.raster = true;
    frame.rasterSamples = 8;

    const char* const was = std::getenv("NATRON_UTILITY_ANALYTIC_RASTER");
    const std::string saved = was ? was : "";

    unsetenv("NATRON_UTILITY_ANALYTIC_RASTER");

    WavefrontGpu plain(*_registry, *_pool, std::make_shared<int>(0));

    setenv("NATRON_UTILITY_ANALYTIC_RASTER", "4", 1);

    WavefrontGpu fromEnvironment(*_registry, *_pool, std::make_shared<int>(0));

    if (was) {
        setenv("NATRON_UTILITY_ANALYTIC_RASTER", saved.c_str(), 1);
    } else {
        unsetenv("NATRON_UTILITY_ANALYTIC_RASTER");
    }

    WavefrontGpu set(*_registry, *_pool, std::make_shared<int>(0));
    AovFilm plainFilm;
    AovFilm environmentFilm;
    AovFilm setFilm;

    set.useAnalyticRaster(4);
    ASSERT_TRUE(drawPasses(plain, scene, frame, openShutter(), plainFilm));
    ASSERT_TRUE(drawPasses(fromEnvironment, scene, frame, openShutter(), environmentFilm));
    ASSERT_TRUE(drawPasses(set, scene, frame, openShutter(), setFilm));
    EXPECT_EQ(0u, plain.analyticRasterStats().frames);
    EXPECT_EQ(0u, plain.analyticRasterStats().framesFallenBack);
    EXPECT_EQ(1u, fromEnvironment.analyticRasterStats().frames);
    EXPECT_EQ(1u, set.analyticRasterStats().frames);
    EXPECT_GT(set.analyticRasterStats().tiles, 0u);

    // A closed shutter puts every pass at one time, which bins cannot tell apart.
    AovFilm closed;

    ASSERT_TRUE(drawPasses(set, scene, frame, WavefrontMotion(), closed));
    EXPECT_EQ(1u, set.analyticRasterStats().frames);
    EXPECT_EQ(1u, set.analyticRasterStats().framesFallenBack);
    EXPECT_EQ(1u, set.analyticRasterStats().framesUnbinned);
    EXPECT_EQ(0u, set.analyticRasterStats().framesOverBudget);
    EXPECT_EQ(0u, set.analyticRasterStats().framesOverVertices);
}

// The lists take a ray a bin unless told to share fewer, never more than the bins, and their tiles are cut to the
// side asked for.
GPU_TEST_F(NatronUtilityRasterPart5, TheListsJittersAndTileSideFollowTheExecutor)
{
    UtilityScene scene;

    movingStripe(scene, -0.25, 3.);

    WavefrontFrame frame = pixelFrame();

    frame.raster = true;
    frame.rasterSamples = 8;

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));

    executor.useAnalyticRaster(4);
    executor.setAnalyticJitters(0);
    executor.setAnalyticTileSide(0);

    AovFilm film;

    ASSERT_TRUE(drawPasses(executor, scene, frame, openShutter(), film));
    EXPECT_EQ(1u, executor.analyticRasterStats().frames);
    EXPECT_EQ(8u, executor.analyticRasterStats().jitters);
    EXPECT_EQ(1u, executor.analyticRasterStats().tiles);
    EXPECT_GE(executor.analyticRasterStats().tileSide, static_cast<std::uint32_t>(kFrameSize));

    executor.setAnalyticJitters(3);
    executor.setAnalyticTileSide(kFrameSize / 2);
    EXPECT_EQ(3u, executor.analyticJitters());
    EXPECT_EQ(static_cast<std::uint32_t>(kFrameSize / 2), executor.analyticTileSide());

    AovFilm shared;

    ASSERT_TRUE(drawPasses(executor, scene, frame, openShutter(), shared));
    EXPECT_EQ(2u, executor.analyticRasterStats().frames);
    EXPECT_EQ(3u, executor.analyticRasterStats().jitters);
    EXPECT_EQ(1u + 4u, executor.analyticRasterStats().tiles);
    EXPECT_EQ(static_cast<std::uint32_t>(kFrameSize / 2), executor.analyticRasterStats().tileSide);

    executor.setAnalyticJitters(100);

    AovFilm capped;

    ASSERT_TRUE(drawPasses(executor, scene, frame, openShutter(), capped));
    EXPECT_EQ(3u, executor.analyticRasterStats().frames);
    EXPECT_EQ(8u, executor.analyticRasterStats().jitters);
}

// A square sliding eight pixels.
GPU_TEST_F(NatronUtilityRasterPart5, ATranslatingQuadDrawnFromListsMatchesItsPasses)
{
    UtilityScene scene;

    movingSquare(scene, translation(-4., 0., 0.), translation(4., 0., 0.));

    AovFilm passes;
    AovFilm lists;
    WavefrontAnalyticStats stats;

    ASSERT_NO_FATAL_FAILURE(expectListsMatchPasses(scene, pixelFrame(), 4, 0, 0.01, passes, lists, stats));
    EXPECT_EQ(1u, stats.frames);
    EXPECT_EQ(0u, stats.fallbackTiles);
}

// A square turning 40 degrees about its centre, its corners sweeping arcs the hulls split into spans.
GPU_TEST_F(NatronUtilityRasterPart5, ASpinningQuadDrawnFromListsMatchesItsPasses)
{
    UtilityScene scene;

    movingSquare(scene, spin(0.), spin(40.));

    AovFilm passes;
    AovFilm lists;
    WavefrontAnalyticStats stats;

    ASSERT_NO_FATAL_FAILURE(expectListsMatchPasses(scene, pixelFrame(), 4, 0, 0.01, passes, lists, stats));
    EXPECT_EQ(1u, stats.frames);
    EXPECT_EQ(0u, stats.fallbackTiles);
}

// Under a filter too narrow to jitter, the lists' jitters are the passes' own, so a stripe smeared over a
// pixel matches pixel for pixel, within a pass's share for a sample that lands exactly on an edge.
GPU_TEST_F(NatronUtilityRasterPart5, ASmearedStripeDrawnFromListsMatchesItsPasses)
{
    UtilityScene scene;

    movingStripe(scene, -0.25, 1.);

    WavefrontFrame frame = pixelFrame();
    AovFilm passes;
    AovFilm lists;
    WavefrontAnalyticStats stats;

    frame.sampling.filterWidth = 1e-3f;
    ASSERT_NO_FATAL_FAILURE(expectListsMatchPasses(scene, frame, 4, 0, 1e-3, passes, lists, stats));
    EXPECT_EQ(1u, stats.frames);
    EXPECT_EQ(0u, stats.fallbackTiles);

    const int row = kFrameSize / 2;
    double total = 0.;

    for (int x = 0; x < kFrameSize; ++x) {
        const std::size_t pixel = static_cast<std::size_t>(row) * kFrameSize + x;

        EXPECT_NEAR(passes.filtered(pixel)[0], lists.filtered(pixel)[0], 1. / kAnalyticPasses + 1e-3) << "pixel " << x;
        total += lists.filtered(pixel)[0];
    }
    EXPECT_NEAR(1., total, 1. / kAnalyticPasses);
}

// The projected card's holes are found per bin in the lists, so no tile falls back to drawing pass by pass.
GPU_TEST_F(NatronUtilityRasterPart5, AProjectedCardWithHolesDrawsFromListsWithNoFallback)
{
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    const std::string plate = dir.filePath(QString::fromUtf8("plate.png")).toStdString();

    ASSERT_TRUE(writeCheckerPlate(plate, 256));

    UtilityScene scene;

    projectedCardOverBackdrop(scene, plate);

    WavefrontFrame frame = perspectiveFrame();
    AovFilm passes;
    AovFilm lists;
    WavefrontAnalyticStats stats;

    frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
    ASSERT_NO_FATAL_FAILURE(expectListsMatchPasses(scene, frame, 8, 0, 0.02, passes, lists, stats));
    EXPECT_EQ(1u, stats.frames);
    EXPECT_EQ(0u, stats.framesFallenBack);
    EXPECT_EQ(0u, stats.overflowTiles);
    EXPECT_EQ(0u, stats.nearPlaneTiles);
    EXPECT_EQ(0u, stats.fallbackTiles);
}

// With NATRON_UTILITY_PROFILE set, the device times the shading of a batch and, where the draws are recorded into
// the compute submissions, the visibility-to-hits dispatch inside the raster draw's time.
GPU_TEST_F(NatronUtilityRasterPart5, ProfiledFramesTimeTheShadingOnTheDevice)
{
    if (!utilityProfile::enabled()) {
        std::printf("[  SKIPPED ] set NATRON_UTILITY_PROFILE to time the stages on the device\n");

        return;
    }

    UtilityScene scene;

    movingStripe(scene, -0.25, 3.);

    WavefrontFrame frame = pixelFrame();
    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    AovFilm film;
    double shadeMs = 0.;
    double hitsMs = 0.;
    double rasterMs = 0.;

    frame.raster = true;
    frame.rasterSamples = 4;
    {
        UtilityProfileFrame profile("Raster", _device->info().name, kFrameSize, kFrameSize, frame.rasterSamples);

        ASSERT_TRUE(drawPasses(executor, scene, frame, openShutter(), film));

        const utilityProfile::FrameState* state = utilityProfile::currentFrame();

        ASSERT_TRUE(state != nullptr);
        shadeMs = state->gpuMs[static_cast<std::size_t>(utilityProfile::Stage::Shade)];
        hitsMs = state->gpuMs[static_cast<std::size_t>(utilityProfile::Stage::RasterHits)];
        rasterMs = state->gpuMs[static_cast<std::size_t>(utilityProfile::Stage::Raster)];
    }
    EXPECT_GT(shadeMs, 0.);
    if (hitsMs > 0.) {
        EXPECT_GT(rasterMs, 0.);
    }
    EXPECT_TRUE(utilityProfile::gpuTimeNested(utilityProfile::Stage::Shade));
    EXPECT_TRUE(utilityProfile::gpuTimeNested(utilityProfile::Stage::RasterHits));
}

// Project3D plates read as one constant colour when asked, and as their texels otherwise.
GPU_TEST_F(NatronUtilityRasterPart5, ConstantProject3DShadesPlatesWithoutReadingThem)
{
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    const std::string plate = dir.filePath(QString::fromUtf8("plate.png")).toStdString();

    ASSERT_TRUE(writeCheckerPlate(plate, 256));

    UtilityScene scene;

    projectedCardOverBackdrop(scene, plate);

    WavefrontFrame frame = perspectiveFrame();
    WavefrontGpu textured(*_registry, *_pool, std::make_shared<int>(0));
    WavefrontGpu constant(*_registry, *_pool, std::make_shared<int>(0));
    AovFilm texturedFilm;
    AovFilm constantFilm;

    frame.raster = true;
    frame.rasterSamples = 2;
    EXPECT_FALSE(textured.constantProject3D());
    constant.setConstantProject3D(true);
    EXPECT_TRUE(constant.constantProject3D());
    ASSERT_TRUE(drawPasses(textured, scene, frame, openShutter(), texturedFilm));
    ASSERT_TRUE(drawPasses(constant, scene, frame, openShutter(), constantFilm));

    bool differs = false;

    for (std::size_t i = 0; i < texturedFilm.color.size(); ++i) {
        differs = differs || texturedFilm.color[i] != constantFilm.color[i];
    }
    EXPECT_TRUE(differs);
}

// With one slot a pixel, the texels on the stripe's diagonal, which both its triangles cover, overflow: their tiles
// fall back to drawing pass by pass, the others still draw from the lists, and the frame matches its passes.
GPU_TEST_F(NatronUtilityRasterPart5, TilesWhoseListsOverflowFallBackAndStillMatch)
{
    UtilityScene scene;

    movingStripe(scene, -0.25, 3.);

    AovFilm passes;
    AovFilm lists;
    WavefrontAnalyticStats stats;

    ASSERT_NO_FATAL_FAILURE(expectListsMatchPasses(scene, pixelFrame(), 1, 16, 0.01, passes, lists, stats));
    EXPECT_EQ(1u, stats.frames);
    EXPECT_GT(stats.overflowTiles, 0u);
    EXPECT_GT(stats.fallbackTiles, 0u);
    EXPECT_LT(stats.fallbackTiles, stats.tiles);
}

// A stop while the lists of a large frame are drawn ends it within the bound a stop has elsewhere.
GPU_TEST_F(NatronUtilityRasterPart5, AStopWhileListsAreDrawnEndsTheFrameQuickly)
{
    const std::chrono::milliseconds bound(500);
    UtilityScene scene;

    movingStripe(scene, -0.25, 3.);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));

    executor.useAnalyticRaster(4);

    // The first frame compiles the kernels, which no stop check reaches.
    WavefrontFrame warm = pixelFrame();
    AovFilm warmFilm;

    warm.raster = true;
    warm.rasterSamples = 8;
    ASSERT_TRUE(drawPasses(executor, scene, warm, openShutter(), warmFilm));

    WavefrontFrame frame = warm;

    frame.window.width = 512;
    frame.window.height = 512;
    frame.rasterSamples = kAnalyticPasses;
    executor.limitRasterTile(32);

    DiscardingFilm film;
    std::atomic<bool> stop(false);
    std::chrono::steady_clock::time_point stopped;
    std::thread stopper([&stop, &stopped]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        stopped = std::chrono::steady_clock::now();
        stop = true;
    });
    const bool finished = wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), film, stop, 2, std::function<void(std::size_t)>());
    const std::chrono::steady_clock::time_point returned = std::chrono::steady_clock::now();

    stopper.join();
    if (finished) {
        GPUTEST_SKIP_TEST() << "the device drew the frame before the stop came";
    }

    const std::chrono::milliseconds took = std::chrono::duration_cast<std::chrono::milliseconds>(returned - stopped);

    std::printf("[   NOTE   ] a stop while drawing lists took %lld ms\n", static_cast<long long>(took.count()));
    EXPECT_EQ(Tracer::Status::Stopped, executor.status().status) << executor.status().message;
    EXPECT_LT(took.count(), bound.count());
    EXPECT_EQ(0u, executor.analyticRasterStats().framesFallenBack);
}

// A stop while the passes of a Raster frame of many passes are left running, one submission on the device while
// the next is recorded, ends it within the bound a stop has elsewhere, and the next frame draws whole.
GPU_TEST_F(NatronUtilityRasterPart5, AStopWhilePassesAreLeftRunningEndsTheFrameQuicklyAndTheNextDrawsWhole)
{
    const std::chrono::milliseconds bound(500);
    UtilityScene scene;

    cardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    std::atomic<bool> stop(false);
    DeviceFilm waited;

    // The first frame compiles the kernels, which no stop check reaches, and times the passes.
    ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), batchedRasterFrame(), openShutter(), waited, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;

    WavefrontFrame frame = batchedRasterFrame();
    LastPassFilm film;
    std::size_t passesDone = 0;
    std::chrono::steady_clock::time_point stopped;

    frame.rasterSamples = 1 << 15;

    std::thread stopper([&stop, &stopped]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        stopped = std::chrono::steady_clock::now();
        stop = true;
    });
    const bool finished = wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), film, stop, 2, [&passesDone](std::size_t done) {
        passesDone = done;
    });
    const std::chrono::steady_clock::time_point returned = std::chrono::steady_clock::now();

    stopper.join();
    if (finished) {
        GPUTEST_SKIP_TEST() << "the device drew the frame before the stop came";
    }

    const std::chrono::milliseconds took = std::chrono::duration_cast<std::chrono::milliseconds>(returned - stopped);

    std::printf("[   NOTE   ] a stop after %zu passes left running took %lld ms\n", passesDone, static_cast<long long>(took.count()));
    EXPECT_EQ(Tracer::Status::Stopped, executor.status().status) << executor.status().message;
    EXPECT_LT(took.count(), bound.count());
    EXPECT_FALSE(film.resolved);

    stop = false;

    LastPassFilm whole;

    ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), batchedRasterFrame(), openShutter(), whole, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
    ASSERT_TRUE(whole.resolved);

    const std::vector<GfVec4f> expected = waited.read<GfVec4f>(waited.color);
    const std::vector<GfVec4f> colour = whole.read<GfVec4f>(whole.color);

    ASSERT_EQ(expected.size(), colour.size());
    EXPECT_EQ(0, colourMismatches(colour, expected));
}

// Each cheaper shading sees what the bins see and shades fewer of them, so a translating quad stays near its
// passes while fewer passes shade anything. Shading each surface once a pixel loses the most, the bins between the
// passes' times blending into one.
GPU_TEST_F(NatronUtilityRasterPart5, CheaperShadingsDrawATranslatingQuadNearItsPasses)
{
    struct Variant {
        const char* name;
        WavefrontAnalyticShading shading;
        std::uint32_t buckets;
        double bound;
    };
    const Variant variants[] = {
        { "middle", WavefrontAnalyticShading::Middle, 8, 0.02 },
        { "ends", WavefrontAnalyticShading::Ends, 8, 0.01 },
        { "8 buckets", WavefrontAnalyticShading::Buckets, 8, 0.01 },
        { "16 buckets", WavefrontAnalyticShading::Buckets, 16, 0.01 },
        { "coarse", WavefrontAnalyticShading::Coarse, 8, 0.01 },
    };
    UtilityScene scene;

    movingSquare(scene, translation(-4., 0., 0.), translation(4., 0., 0.));

    AovFilm passes;
    WavefrontAnalyticStats passStats;

    ASSERT_NO_FATAL_FAILURE(drawShaded(scene, pixelFrame(), 0, WavefrontAnalyticShading::EveryBin, 8, passes, passStats));
    EXPECT_EQ(0u, passStats.frames);
    for (const Variant& variant : variants) {
        AovFilm film;
        WavefrontAnalyticStats stats;

        ASSERT_NO_FATAL_FAILURE(drawShaded(scene, pixelFrame(), 4, variant.shading, variant.buckets, film, stats));

        const double mean = meanDifference(film, passes);

        std::printf("[   NOTE   ] %s shading from passes: %.5f, %zu passes shaded\n", variant.name, mean, stats.shadedPasses);
        EXPECT_LT(mean, variant.bound) << variant.name;
        EXPECT_EQ(1u, stats.frames) << variant.name;
        EXPECT_EQ(0u, stats.fallbackTiles) << variant.name;
        EXPECT_LT(stats.shadedPasses, static_cast<std::size_t>(kAnalyticPasses)) << variant.name;
        EXPECT_EQ(static_cast<std::size_t>(kAnalyticPasses), stats.shadedPasses + stats.skippedPasses) << variant.name;
        EXPECT_EQ(kAnalyticPasses, film.passes) << variant.name;
    }
}

// With a bucket for every bin, each bin is shaded once at its own weight and in the passes' order, so the frame is
// the one shading every bin draws, to the bit.
GPU_TEST_F(NatronUtilityRasterPart5, AsManyBucketsAsBinsDrawEveryBinExactly)
{
    UtilityScene scene;

    movingSquare(scene, spin(0.), spin(40.));

    AovFilm everyBin;
    AovFilm buckets;
    WavefrontAnalyticStats everyBinStats;
    WavefrontAnalyticStats bucketStats;

    ASSERT_NO_FATAL_FAILURE(drawShaded(scene, pixelFrame(), 4, WavefrontAnalyticShading::EveryBin, 8, everyBin, everyBinStats));
    ASSERT_NO_FATAL_FAILURE(drawShaded(scene, pixelFrame(), 4, WavefrontAnalyticShading::Buckets, kAnalyticPasses, buckets, bucketStats));
    EXPECT_EQ(1u, everyBinStats.frames);
    EXPECT_EQ(1u, bucketStats.frames);
    EXPECT_EQ(0u, bucketStats.fallbackTiles);
    EXPECT_EQ(static_cast<std::size_t>(kAnalyticPasses), bucketStats.shadedPasses);

    std::size_t differing = 0;

    for (std::size_t pixel = 0; pixel < everyBin.color.size(); ++pixel) {
        const bool same = everyBin.color[pixel] == buckets.color[pixel] && everyBin.weight[pixel] == buckets.weight[pixel]
            && everyBin.geometry[pixel] == buckets.geometry[pixel] && everyBin.primId[pixel] == buckets.primId[pixel];

        differing += same ? 0 : 1;
    }
    EXPECT_EQ(0u, differing);
}

namespace {
// Sums each pixel's colour and filter weight over its samples, and which surfaces, and whether the background, they
// saw, so that the pixels where two surfaces or a surface and the background meet over the shutter can be told apart.
// On the device, as approximate frames need, the colour is the film's means, taken by takeDeviceColor().
class BenchFilm : public WavefrontFilm {
public:
    static constexpr std::uint32_t kBackground = 1u << 31;

    BenchFilm(int width,
              int height,
              bool onDevice = false)
        : width(width)
        , color(static_cast<std::size_t>(width) * height, GfVec3d(0.))
        , weight(static_cast<std::size_t>(width) * height, 0.)
        , seen(static_cast<std::size_t>(width) * height, 0u)
    {
        if (onDevice) {
            device.reset(new UtilityRenderBuffer(SdfPath("/color")));
            EXPECT_TRUE(device->Allocate(GfVec3i(width, height, 1), HdFormatFloat32Vec4, false));
            device->clear(VtValue(GfVec4f(0.f)));
        }
    }

    virtual UtilityRenderBuffer* deviceColor() const override
    {
        return device.get();
    }

    virtual void frameDrawn() override
    {
        if (device) {
            device->publishPass();
        }
    }

    void takeDeviceColor()
    {
        if (!device) {
            return;
        }

        const GfVec4f* pixels = static_cast<const GfVec4f*>(device->Map());

        EXPECT_TRUE(pixels != nullptr);
        for (std::size_t pixel = 0; pixels && pixel < color.size(); ++pixel) {
            color[pixel] = GfVec3d(pixels[pixel][0], pixels[pixel][1], pixels[pixel][2]);
            weight[pixel] = 1.;
        }
        device->Unmap();
    }

    virtual void writeTile(const WavefrontTile& tile) override
    {
        std::size_t index = 0;

        for (int row = 0; row < tile.rect.height; ++row) {
            for (int column = 0; column < tile.rect.width; ++column, ++index) {
                const std::size_t pixel = static_cast<std::size_t>(tile.rect.y + row) * width + tile.rect.x + column;
                const std::uint32_t geometry = tile.hitGeometry[index];
                const double w = tile.weight ? tile.weight[index] : 1.;

                if (geometry != Tracer::kNoHit && tile.color()) {
                    color[pixel] += w * GfVec3d(tile.color()[4 * index], tile.color()[4 * index + 1], tile.color()[4 * index + 2]);
                }
                weight[pixel] += w;
                seen[pixel] |= geometry == Tracer::kNoHit ? kBackground : 1u << (geometry % 31);
            }
        }
    }

    virtual void passDrawn() override
    {
        ++passes;
    }

    virtual WavefrontAovs aovs() const override
    {
        WavefrontAovs aovs(utilityAovBit(UtilityAov::Color));

        return aovs;
    }

    GfVec3d filtered(std::size_t pixel) const
    {
        return weight[pixel] > 0. ? color[pixel] / weight[pixel] : GfVec3d(0.);
    }

    int width;
    std::vector<GfVec3d> color;
    std::vector<double> weight;
    std::vector<std::uint32_t> seen;
    int passes = 0;
    std::unique_ptr<UtilityRenderBuffer> device;
};

int
bitsSet(std::uint32_t bits)
{
    int count = 0;

    for (; bits; bits &= bits - 1) {
        ++count;
    }

    return count;
}

void
moveInstanceThrough(UtilityScene& scene,
                    UtilityScene::GeometryId id,
                    const std::vector<GfMatrix4d>& keys)
{
    std::shared_ptr<UtilityScene::TransformMotion> motion = std::make_shared<UtilityScene::TransformMotion>();

    for (std::size_t i = 0; i < keys.size(); ++i) {
        motion->times.push_back(static_cast<double>(i) / (keys.size() - 1));
        motion->transforms.push_back({ keys[i] });
    }
    scene.setInstances(id, { keys.front() });
    scene.setTransformMotion(id, motion);
}

void
addFlatQuad(UtilityScene& scene,
            UtilityScene::GeometryId id,
            float halfWidth,
            float halfHeight,
            const GfVec4f& rgba)
{
    scene.setTopology(id,
                      VtVec3fArray { GfVec3f(-halfWidth, -halfHeight, 0.f), GfVec3f(halfWidth, -halfHeight, 0.f), GfVec3f(halfWidth, halfHeight, 0.f), GfVec3f(-halfWidth, halfHeight, 0.f) },
                      quadTriangles());
    scene.setColors(id, UtilityScene::eColorBindingConstant, VtVec4fArray { rgba });
    emitDisplayColor(scene, id);
}

// Three quads of exclusive colours crossing one another at different depths, each several times its own width
// over the shutter.
void
overlappingFastQuads(UtilityScene& scene)
{
    const UtilityScene::GeometryId red = scene.addGeometry(SdfPath("/red"), 1);
    const UtilityScene::GeometryId green = scene.addGeometry(SdfPath("/green"), 2);
    const UtilityScene::GeometryId blue = scene.addGeometry(SdfPath("/blue"), 3);

    addFlatQuad(scene, red, 4.f, 6.f, GfVec4f(1.f, 0.f, 0.f, 1.f));
    addFlatQuad(scene, green, 4.f, 6.f, GfVec4f(0.f, 1.f, 0.f, 1.f));
    addFlatQuad(scene, blue, 6.f, 3.f, GfVec4f(0.f, 0.f, 1.f, 1.f));
    moveInstance(scene, red, translation(-22., 2., 0.), translation(18., -2., 0.));
    moveInstance(scene, green, translation(20., -1., 2.), translation(-20., 3., 2.));
    moveInstance(scene, blue, translation(-4., -14., 1.), translation(6., 14., 1.));
}

// A long card with a colour gradient turning two thirds of a circle about its centre.
void
spinningCard(UtilityScene& scene)
{
    const UtilityScene::GeometryId card = scene.addGeometry(SdfPath("/card"), 1);

    scene.setTopology(card, VtVec3fArray { GfVec3f(-14.f, -3.f, 0.f), GfVec3f(14.f, -3.f, 0.f), GfVec3f(14.f, 3.f, 0.f), GfVec3f(-14.f, 3.f, 0.f) }, quadTriangles());
    scene.setColors(card, UtilityScene::eColorBindingVertex, VtVec4fArray { GfVec4f(1.f, 0.f, 0.f, 1.f), GfVec4f(0.f, 1.f, 0.f, 1.f), GfVec4f(0.f, 0.f, 1.f, 1.f), GfVec4f(1.f, 1.f, 1.f, 1.f) });
    emitDisplayColor(scene, card);
    moveInstanceThrough(scene, card, { spin(0.), spin(60.), spin(120.), spin(180.), spin(240.) });
}

// A grid whose points ripple across the frame over the shutter, so that its triangles stretch, shear and fold.
void
deformingMesh(UtilityScene& scene)
{
    const int cells = 16;
    const UtilityScene::GeometryId mesh = scene.addGeometry(SdfPath("/mesh"), 1);
    VtVec3fArray open;
    VtVec3fArray close;
    VtVec4fArray colors;
    VtVec3iArray triangles;

    for (int j = 0; j <= cells; ++j) {
        for (int i = 0; i <= cells; ++i) {
            const float u = static_cast<float>(i) / cells;
            const float v = static_cast<float>(j) / cells;
            const GfVec3f point(-16.f + 32.f * u, -10.f + 20.f * v, 0.f);

            open.push_back(point);
            close.push_back(point + GfVec3f(8.f * std::sin(6.f * v), 4.f * std::cos(5.f * u), 2.f * std::sin(4.f * (u + v))));
            colors.push_back(GfVec4f(u, v, (i + j) % 2 ? 1.f : 0.f, 1.f));
        }
    }
    for (int j = 0; j < cells; ++j) {
        for (int i = 0; i < cells; ++i) {
            const int corner = j * (cells + 1) + i;

            triangles.push_back(GfVec3i(corner, corner + 1, corner + cells + 2));
            triangles.push_back(GfVec3i(corner, corner + cells + 2, corner + cells + 1));
        }
    }
    scene.setTopology(mesh, open, triangles);
    scene.setColors(mesh, UtilityScene::eColorBindingVertex, colors);
    emitDisplayColor(scene, mesh);
    scene.setInstances(mesh, { GfMatrix4d(1.) });

    std::shared_ptr<UtilityScene::PointMotion> motion = std::make_shared<UtilityScene::PointMotion>();

    motion->times = { 0., 1. };
    motion->points = { open, close };
    scene.setPointMotion(mesh, motion);
}

// A backdrop standing still and a card sliding and turning in front of it, both carrying a plate projected from a
// camera that stands still, so that the plate stays sharp on both while the card's silhouette smears.
bool
staticAndMovingProjectedPlate(UtilityScene& scene,
                              const std::string& plate)
{
    if (!writeCheckerPlate(plate, 512)) {
        return false;
    }

    GfFrustum projector;

    projector.SetPerspective(50., 16. / 9., 1., 100.);
    projector.SetPosition(GfVec3d(0., 0., 40.));

    GfMatrix4d toUnit(1.);

    toUnit.SetRow(0, GfVec4d(0.5, 0., 0., 0.));
    toUnit.SetRow(1, GfVec4d(0., 0.5, 0., 0.));
    toUnit.SetRow(3, GfVec4d(0.5, 0.5, 0., 1.));

    UtilityTextureRef texture;

    texture.asset = plate;
    texture.colorSpace = UtilityTextureRef::eColorSpaceRaw;

    UtilityMaterialDesc material;

    material.kind = UtilityMaterialDesc::eKindProject3D;
    material.projection.worldToProjector = projector.ComputeViewMatrix() * projector.ComputeProjectionMatrix() * toUnit;
    material.projection.projectorOrigin = GfVec4f(0.f, 0.f, 40.f, 1.f);
    material.projection.plate = 0;
    material.textureRefs.push_back(texture);
    scene.setMaterial(SdfPath("/Projection"), std::make_shared<const UtilityMaterialDesc>(material));

    const UtilityScene::GeometryId backdrop = scene.addGeometry(SdfPath("/backdrop"), 1);
    const UtilityScene::GeometryId card = scene.addGeometry(SdfPath("/card"), 2);

    scene.setTopology(backdrop, VtVec3fArray { GfVec3f(-26.f, -14.f, 0.f), GfVec3f(26.f, -14.f, 0.f), GfVec3f(26.f, 14.f, 0.f), GfVec3f(-26.f, 14.f, 0.f) }, quadTriangles());
    scene.setMaterialId(backdrop, SdfPath("/Projection"));
    scene.setInstances(backdrop, { translation(0., 0., -4.) });
    scene.setTopology(card, VtVec3fArray { GfVec3f(-6.f, -4.f, 0.f), GfVec3f(6.f, -4.f, 0.f), GfVec3f(6.f, 4.f, 0.f), GfVec3f(-6.f, 4.f, 0.f) }, quadTriangles());
    scene.setMaterialId(card, SdfPath("/Projection"));
    moveInstance(scene, card, placed(GfVec3d(0., 1., 0.), -30., GfVec3d(-14., 0., 2.)), placed(GfVec3d(0., 1., 0.), 30., GfVec3d(14., 0., 2.)));

    return scene.warnings().empty();
}

const std::uint32_t kBenchTileSide = 256;

// What a draw cost: the executor's counts and the analytic lists' tiles, and, when NATRON_UTILITY_PROFILE is set,
// the renderer's profile. computeGpuMs leaves out the stages timed within other stages' submissions, which the
// analytic ones' cpu and gpu times stand apart from: building the lists, planning the samples and resolving the hits.
// rasterGpuMs counts the draws in the compute submissions too, which frameGpuMs counts once, within computeGpuMs.
struct BenchCost {
    double seconds = 0.;
    std::size_t submits = 0;
    WavefrontAnalyticStats lists;
    WavefrontApproximateStats approximate;
    bool profiled = false;
    double rasterGpuMs = 0.;
    double computeGpuMs = 0.;
    double frameGpuMs = 0.;
    double rasterStageMs = 0.;
    double buildMs = 0.;
    double buildGpuMs = 0.;
    double planMs = 0.;
    double planGpuMs = 0.;
    double resolveMs = 0.;
    double resolveGpuMs = 0.;
    std::string stages;
};

// One way to draw the frame: samples passes, each from a visibility buffer of its own when slotCount is 0 and otherwise
// from lists of that many triangles a pixel, shaded as shading and buckets say, their bins sharing jitters rays a
// pixel, 0 for one a bin, or, with approximateSteps, that many real steps spread along their motion. A line of
// benchModes() is all a new mode takes.
struct BenchMode {
    std::string name;
    int samples;
    std::uint32_t slotCount;
    WavefrontAnalyticShading shading = WavefrontAnalyticShading::EveryBin;
    std::uint32_t buckets = 8;
    std::uint32_t jitters = 0;
    int approximateSteps = 0;
};

std::vector<BenchMode>
benchModes()
{
    const WavefrontAnalyticShading every = WavefrontAnalyticShading::EveryBin;

    return {
        { "per-pass-32", 32, 0 },
        { "per-pass-64", 64, 0 },
        { "analytic-4x-32", 32, 4 },
        { "analytic-8x-32", 32, 8 },
        { "analytic-8x-32-j4", 32, 8, every, 8, 4 },
        { "analytic-8x-32-j8", 32, 8, every, 8, 8 },
        { "analytic-4x-64", 64, 4 },
        { "analytic-8x-64", 64, 8 },
        { "analytic-8x-64-j4", 64, 8, every, 8, 4 },
        { "analytic-8x-64-j16", 64, 8, every, 8, 16 },
        { "middle-8x-32", 32, 8, WavefrontAnalyticShading::Middle },
        { "ends-8x-32", 32, 8, WavefrontAnalyticShading::Ends },
        { "buckets8-8x-32", 32, 8, WavefrontAnalyticShading::Buckets, 8 },
        { "buckets16-8x-32", 32, 8, WavefrontAnalyticShading::Buckets, 16 },
        { "coarse-8x-32", 32, 8, WavefrontAnalyticShading::Coarse },
        { "middle-8x-64", 64, 8, WavefrontAnalyticShading::Middle },
        { "ends-8x-64", 64, 8, WavefrontAnalyticShading::Ends },
        { "buckets8-8x-64", 64, 8, WavefrontAnalyticShading::Buckets, 8 },
        { "buckets16-8x-64", 64, 8, WavefrontAnalyticShading::Buckets, 16 },
        { "coarse-8x-64", 64, 8, WavefrontAnalyticShading::Coarse },
        { "approximate-4-32", 32, 0, every, 8, 0, 4 },
        { "approximate-8-32", 32, 0, every, 8, 0, 8 },
    };
}

std::string
benchJsonText(const std::string& text)
{
    std::string quoted = "\"";

    for (const char c : text) {
        if (c == '"' || c == '\\') {
            quoted += '\\';
        }
        quoted += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
    }

    return quoted + "\"";
}

WavefrontAnalyticStats
benchStatsSince(const WavefrontAnalyticStats& now,
                const WavefrontAnalyticStats& before)
{
    WavefrontAnalyticStats delta;

    delta.frames = now.frames - before.frames;
    delta.framesFallenBack = now.framesFallenBack - before.framesFallenBack;
    delta.framesUnbinned = now.framesUnbinned - before.framesUnbinned;
    delta.framesOverBudget = now.framesOverBudget - before.framesOverBudget;
    delta.framesOverVertices = now.framesOverVertices - before.framesOverVertices;
    delta.tiles = now.tiles - before.tiles;
    delta.overflowTiles = now.overflowTiles - before.overflowTiles;
    delta.nearPlaneTiles = now.nearPlaneTiles - before.nearPlaneTiles;
    delta.fallbackTiles = now.fallbackTiles - before.fallbackTiles;
    delta.shadedPasses = now.shadedPasses - before.shadedPasses;
    delta.skippedPasses = now.skippedPasses - before.skippedPasses;
    delta.jitters = now.frames > before.frames ? now.jitters : 0;
    delta.tileSide = now.frames > before.frames ? now.tileSide : 0;

    return delta;
}
} // anon namespace

namespace {
// A film of the colour alone on the device, with no depth or ids, so that the fused shading writes no picks.
class DeviceColourFilm : public DeviceFilm {
public:
    virtual UtilityDeviceAovs* deviceAovs() const override
    {
        return nullptr;
    }

    virtual WavefrontAovs aovs() const override
    {
        return WavefrontAovs(utilityAovBit(UtilityAov::Color));
    }

    virtual void frameDrawn() override
    {
        color.publishPass();
        resolved = true;
    }
};

// The camera of perspectiveFrame() sliding right and up over the shutter.
WavefrontMotion
slidingCamera()
{
    WavefrontMotion motion = openShutter();

    for (int key = 0; key < 2; ++key) {
        GfFrustum camera;

        camera.SetPerspective(30., 1., 1., 100.);
        camera.SetPosition(GfVec3d(1.5 * key, 0.5 * key, 12.));
        motion.cameraTimes.push_back(key);
        motion.cameraViews.push_back(camera.ComputeViewMatrix());
        motion.cameraProjections.push_back(camera.ComputeProjectionMatrix());
    }

    return motion;
}

// Pixels whose colour differs from expected's by more than 1e-4 in a channel, or whose depth or ids differ at all
// when withPicks. The fused kernel runs the unfused stages' code, but a driver may contract a multiply and an add
// differently once they share one shader, which moves a texture lookup's last bits; nothing else may differ.
int
fusedMismatches(DeviceFilm& drawn,
                DeviceFilm& expected,
                bool withPicks)
{
    const std::vector<GfVec4f> colour = drawn.read<GfVec4f>(drawn.color);
    const std::vector<GfVec4f> expectedColour = expected.read<GfVec4f>(expected.color);
    int mismatches = 0;
    int exact = 0;

    EXPECT_EQ(expectedColour.size(), colour.size());
    for (std::size_t pixel = 0; pixel < std::min(colour.size(), expectedColour.size()); ++pixel) {
        float worst = 0.f;

        for (int c = 0; c < 4; ++c) {
            worst = std::max(worst, std::fabs(colour[pixel][c] - expectedColour[pixel][c]));
        }
        exact += colour[pixel] == expectedColour[pixel];
        if (worst > 1e-4f && (++mismatches <= 8)) {
            ADD_FAILURE() << "pixel " << pixel << ": " << colour[pixel] << ", expected " << expectedColour[pixel];
        }
    }
    std::printf("[   NOTE   ] %d of %zu fused pixels are bit for bit the unfused ones\n", exact, colour.size());
    if (!withPicks) {
        return mismatches;
    }

    const std::vector<float> depth = drawn.read<float>(drawn.depth);
    const std::vector<float> expectedDepth = expected.read<float>(expected.depth);
    const std::vector<std::int32_t> primId = drawn.read<std::int32_t>(drawn.primId);
    const std::vector<std::int32_t> expectedPrimId = expected.read<std::int32_t>(expected.primId);
    const std::vector<std::int32_t> instanceId = drawn.read<std::int32_t>(drawn.instanceId);
    const std::vector<std::int32_t> expectedInstanceId = expected.read<std::int32_t>(expected.instanceId);

    for (std::size_t pixel = 0; pixel < depth.size() && pixel < expectedDepth.size(); ++pixel) {
        if (((std::fabs(depth[pixel] - expectedDepth[pixel]) > 1e-6f) || (primId[pixel] != expectedPrimId[pixel]) || (instanceId[pixel] != expectedInstanceId[pixel]))
            && (++mismatches <= 8)) {
            ADD_FAILURE() << "pixel " << pixel << ": " << depth[pixel] << "/" << primId[pixel] << "/" << instanceId[pixel] << ", expected " << expectedDepth[pixel] << "/"
                          << expectedPrimId[pixel] << "/" << expectedInstanceId[pixel];
        }
    }

    return mismatches;
}
} // anon namespace

// A Raster frame that nothing lights, shadows or bounces, shaded from its visibility buffers straight into a film on
// the device, draws what its batches' hits and colours shaded and scattered stage by stage draw: under a moving
// camera, over moving and deforming geometry, and through a textured projection's holes, in one tile and in several,
// with the passes waited for and left running, with and without depth and ids, and with the visibility drawn in the
// compute submissions or in submissions of its own.
GPU_TEST_F(NatronUtilityRasterPart4, FusedShadingDrawsWhatTheUnfusedStagesDraw)
{
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    const std::string plate = dir.filePath(QString::fromUtf8("plate.png")).toStdString();

    ASSERT_TRUE(writeCheckerPlate(plate, 256));

    WavefrontGpu together(*_registry, *_pool, std::make_shared<int>(0));
    WavefrontGpu apart(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);

    apart.drawVisibilityApartForTesting(true);
    for (WavefrontGpu* executor : { &together, &apart }) {
        executor->useAnalyticRaster(0);
        executor->fixPassTimeForTesting(kFastPassNsPerWork);
    }

    const std::vector<std::string> scenes { "unlit card and cube under a moving camera", "projected card over a backdrop", "spinning card", "deforming mesh" };

    for (const std::string& name : scenes) {
        UtilityScene scene;
        WavefrontFrame frame = batchedRasterFrame();
        WavefrontMotion motion = openShutter();

        if (name == scenes[0]) {
            unlitCardAndCube(scene);
            frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
            motion = slidingCamera();
        } else if (name == scenes[1]) {
            projectedCardOverBackdrop(scene, plate);
            frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
        } else if (name == scenes[2]) {
            spinningCard(scene);
        } else {
            deformingMesh(scene);
        }
        for (WavefrontGpu* executor : { &together, &apart }) {
            for (const std::uint32_t tile : { 0u, 16u }) {
                for (const bool picks : { true, false }) {
                    const bool ahead = tile != 0;

                    SCOPED_TRACE(name + (executor == &apart ? ", visibility apart" : "") + (tile ? ", in tiles, passes left running" : "") + (picks ? "" : ", colour only"));

                    DeviceFilm waitedExpected;
                    DeviceFilm waitedDrawn;
                    LastPassFilm aheadExpected;
                    LastPassFilm aheadDrawn;
                    DeviceColourFilm colourExpected;
                    DeviceColourFilm colourDrawn;
                    DeviceFilm& expected = !picks ? colourExpected : (ahead ? aheadExpected : waitedExpected);
                    DeviceFilm& drawn = !picks ? colourDrawn : (ahead ? aheadDrawn : waitedDrawn);

                    executor->limitRasterTile(tile);
                    executor->setFusedRasterShading(false);

                    const std::size_t unfusedBefore = executor->fusedRasterBatches();

                    ASSERT_TRUE(wavefrontDrawSamples(*executor, scene.snapshot(), frame, motion, expected, stop, 2, std::function<void(std::size_t)>())) << executor->status().message;
                    EXPECT_EQ(unfusedBefore, executor->fusedRasterBatches());
                    EXPECT_TRUE(executor->drewUntraced());
                    executor->setFusedRasterShading(true);
                    ASSERT_TRUE(wavefrontDrawSamples(*executor, scene.snapshot(), frame, motion, drawn, stop, 2, std::function<void(std::size_t)>())) << executor->status().message;
                    EXPECT_GT(executor->fusedRasterBatches(), unfusedBefore);
                    ASSERT_TRUE(expected.resolved);
                    ASSERT_TRUE(drawn.resolved);

                    int lit = 0;

                    for (const GfVec4f& pixel : expected.read<GfVec4f>(expected.color)) {
                        lit += pixel[3] > 0.f;
                    }
                    EXPECT_GT(lit, 100);
                    EXPECT_EQ(0, fusedMismatches(drawn, expected, picks));
                }
            }
        }
    }
}

namespace {
// Pixels whose colour differs from expected's in any bit, or whose depth or ids differ at all when withPicks.
int
exactMismatches(DeviceFilm& drawn,
                DeviceFilm& expected,
                bool withPicks)
{
    const std::vector<GfVec4f> colour = drawn.read<GfVec4f>(drawn.color);
    const std::vector<GfVec4f> expectedColour = expected.read<GfVec4f>(expected.color);

    EXPECT_EQ(expectedColour.size(), colour.size());
    if (colour.size() != expectedColour.size()) {
        return 1;
    }

    int mismatches = colourMismatches(colour, expectedColour);

    if (!withPicks) {
        return mismatches;
    }

    const std::vector<float> depth = drawn.read<float>(drawn.depth);
    const std::vector<float> expectedDepth = expected.read<float>(expected.depth);
    const std::vector<std::int32_t> primId = drawn.read<std::int32_t>(drawn.primId);
    const std::vector<std::int32_t> expectedPrimId = expected.read<std::int32_t>(expected.primId);
    const std::vector<std::int32_t> instanceId = drawn.read<std::int32_t>(drawn.instanceId);
    const std::vector<std::int32_t> expectedInstanceId = expected.read<std::int32_t>(expected.instanceId);

    for (std::size_t pixel = 0; pixel < depth.size() && pixel < expectedDepth.size(); ++pixel) {
        if (((depth[pixel] != expectedDepth[pixel]) || (primId[pixel] != expectedPrimId[pixel]) || (instanceId[pixel] != expectedInstanceId[pixel])) && (++mismatches <= 8)) {
            ADD_FAILURE() << "pixel " << pixel << ": " << depth[pixel] << "/" << primId[pixel] << "/" << instanceId[pixel] << ", expected " << expectedDepth[pixel] << "/"
                          << expectedPrimId[pixel] << "/" << expectedInstanceId[pixel];
        }
    }

    return mismatches;
}

// A film for the fused frames' comparisons: with depth and ids, waited for pass by pass or with the passes left
// running, or of the colour alone.
std::unique_ptr<DeviceFilm>
fusedFilm(bool picks,
          bool ahead)
{
    if (!picks) {
        return std::make_unique<DeviceColourFilm>();
    }
    if (ahead) {
        return std::make_unique<LastPassFilm>();
    }

    return std::make_unique<DeviceFilm>();
}
} // anon namespace

// The passes of a Raster frame shaded straight into the film draw, bit for bit, the same several to a batch as one
// to a batch, as each pass is shaded and added to a pixel's sums and picks in pass order either way, and a batch of
// several shades fewer batches: over the scenes, tiles, films and queues the fused shading is checked on.
GPU_TEST_F(NatronUtilityRasterPart4, FusedPassesShadedSeveralToABatchDrawWhatOneToABatchDraws)
{
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    const std::string plate = dir.filePath(QString::fromUtf8("plate.png")).toStdString();

    ASSERT_TRUE(writeCheckerPlate(plate, 256));

    WavefrontGpu together(*_registry, *_pool, std::make_shared<int>(0));
    WavefrontGpu apart(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);

    apart.drawVisibilityApartForTesting(true);
    for (WavefrontGpu* executor : { &together, &apart }) {
        executor->useAnalyticRaster(0);
        executor->fixPassTimeForTesting(kFastPassNsPerWork);
    }

    const std::vector<std::string> scenes { "unlit card and cube under a moving camera", "projected card over a backdrop", "spinning card", "deforming mesh" };

    for (const std::string& name : scenes) {
        UtilityScene scene;
        WavefrontFrame frame = batchedRasterFrame();
        WavefrontMotion motion = openShutter();

        if (name == scenes[0]) {
            unlitCardAndCube(scene);
            frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
            motion = slidingCamera();
        } else if (name == scenes[1]) {
            projectedCardOverBackdrop(scene, plate);
            frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
        } else if (name == scenes[2]) {
            spinningCard(scene);
        } else {
            deformingMesh(scene);
        }
        for (WavefrontGpu* executor : { &together, &apart }) {
            for (const std::uint32_t tile : { 0u, 16u }) {
                for (const bool picks : { true, false }) {
                    const bool ahead = tile != 0;
                    const std::string traced = name + (executor == &apart ? ", visibility apart" : "") + (tile ? ", in tiles, passes left running" : "") + (picks ? "" : ", colour only");
                    std::unique_ptr<DeviceFilm> expected = fusedFilm(picks, ahead);

                    SCOPED_TRACE(traced);
                    executor->limitRasterTile(tile);
                    executor->limitRasterLayers(1);

                    const std::size_t before = executor->fusedRasterBatches();

                    ASSERT_TRUE(wavefrontDrawSamples(*executor, scene.snapshot(), frame, motion, *expected, stop, 2, std::function<void(std::size_t)>())) << executor->status().message;
                    ASSERT_TRUE(expected->resolved);
                    EXPECT_EQ(1u, executor->rasterLayersDrawn());

                    const std::size_t oneByOne = executor->fusedRasterBatches() - before;

                    EXPECT_GT(oneByOne, 0u);
                    for (const std::uint32_t layers : { 2u, 4u }) {
                        SCOPED_TRACE(std::to_string(layers) + " passes to a batch");

                        std::unique_ptr<DeviceFilm> drawn = fusedFilm(picks, ahead);

                        executor->limitRasterLayers(layers);

                        const std::size_t layeredBefore = executor->fusedRasterBatches();

                        ASSERT_TRUE(wavefrontDrawSamples(*executor, scene.snapshot(), frame, motion, *drawn, stop, 2, std::function<void(std::size_t)>())) << executor->status().message;
                        ASSERT_TRUE(drawn->resolved);
                        EXPECT_EQ(layers, executor->rasterLayersDrawn());
                        EXPECT_LT(executor->fusedRasterBatches() - layeredBefore, oneByOne);
                        EXPECT_EQ(0, exactMismatches(*drawn, *expected, picks));
                    }
                }
            }
            executor->limitRasterLayers(0);
        }
    }
}

// Passes whose visibility buffers would not fit the memory left are drawn as many to a batch as do fit, down to one
// at a time, and draw what they draw several to a batch.
GPU_TEST_F(NatronUtilityRasterPart4, FusedPassesThatDoNotFitTogetherAreShadedFewerToABatch)
{
    UtilityScene scene;

    unlitCardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);
    WavefrontFrame frame = batchedRasterFrame();
    const std::uint64_t layerBytes = static_cast<std::uint64_t>(frame.window.width) * static_cast<std::uint64_t>(frame.window.height) * 2 * sizeof(std::uint32_t);
    DeviceFilm together;

    executor.useAnalyticRaster(0);
    executor.fixPassTimeForTesting(kFastPassNsPerWork);
    frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
    ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, slidingCamera(), together, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
    ASSERT_TRUE(together.resolved);
    EXPECT_GT(executor.rasterLayersDrawn(), 2u);

    const std::size_t togetherBatches = executor.fusedRasterBatches();
    const std::uint32_t togetherLayers = executor.rasterLayersDrawn();

    for (const std::uint32_t fitting : { 2u, 1u }) {
        SCOPED_TRACE(std::to_string(fitting) + " passes' buffers fit");

        DeviceFilm film;

        executor.setRasterLayerBudgetForTests(fitting * layerBytes + layerBytes / 2);

        const std::size_t before = executor.fusedRasterBatches();

        ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, slidingCamera(), film, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
        ASSERT_TRUE(film.resolved);
        EXPECT_EQ(fitting, executor.rasterLayersDrawn());
        EXPECT_GT(executor.fusedRasterBatches() - before, togetherBatches);
        EXPECT_EQ(0, exactMismatches(film, together, true));
    }
    executor.setRasterLayerBudgetForTests(0);

    DeviceFilm again;

    ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, slidingCamera(), again, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
    EXPECT_EQ(togetherLayers, executor.rasterLayersDrawn());
}

// Passes drawn together reserve their work in one go, so as many go to a batch as one submission's work holds over
// the whole window, down to one at a time, and draw what they draw one at a time.
GPU_TEST_F(NatronUtilityRasterPart4, FusedPassesAreShadedNoMoreToABatchThanOneSubmissionHolds)
{
    UtilityScene scene;

    unlitCardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);
    WavefrontFrame frame = batchedRasterFrame();
    const std::uint64_t passWork = 3 * static_cast<std::uint64_t>(frame.window.width) * static_cast<std::uint64_t>(frame.window.height);
    DeviceFilm alone;

    executor.useAnalyticRaster(0);
    executor.fixPassTimeForTesting(kFastPassNsPerWork);
    frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
    executor.limitRasterLayers(1);
    ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, slidingCamera(), alone, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
    ASSERT_TRUE(alone.resolved);
    EXPECT_EQ(1u, executor.rasterLayersDrawn());
    executor.limitRasterLayers(0);

    DeviceFilm together;

    ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, slidingCamera(), together, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
    ASSERT_TRUE(together.resolved);
    EXPECT_GT(executor.rasterLayersDrawn(), 2u);
    EXPECT_EQ(0, exactMismatches(together, alone, true));

    for (const std::uint32_t holding : { 2u, 1u }) {
        SCOPED_TRACE(std::to_string(holding) + " passes' work fits a submission");

        DeviceFilm film;

        executor.setSubmitWorkForTests(holding * passWork + passWork / 2);
        ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, slidingCamera(), film, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
        ASSERT_TRUE(film.resolved);
        EXPECT_EQ(holding, executor.rasterLayersDrawn());
        EXPECT_EQ(0, exactMismatches(film, alone, true));
    }
    executor.setSubmitWorkForTests(0);

    DeviceFilm again;

    ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, slidingCamera(), again, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
    EXPECT_GT(executor.rasterLayersDrawn(), 2u);
}

// A stop while a fused frame of many passes is left running ends it quickly, and the next frame draws whole.
GPU_TEST_F(NatronUtilityRasterPart5, AStopWhileFusedPassesAreLeftRunningEndsTheFrameQuicklyAndTheNextDrawsWhole)
{
    const std::chrono::milliseconds bound(500);
    UtilityScene scene;

    unlitCardAndCube(scene);

    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    std::atomic<bool> stop(false);
    WavefrontFrame frame = batchedRasterFrame();
    DeviceFilm waited;

    executor.useAnalyticRaster(0);
    frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
    // The first frame compiles the kernels, which no stop check reaches, and times the passes.
    ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), waited, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
    EXPECT_GT(executor.fusedRasterBatches(), 0u);
    EXPECT_GT(executor.rasterLayersDrawn(), 1u);

    WavefrontFrame many = frame;
    LastPassFilm film;
    std::size_t passesDone = 0;
    std::chrono::steady_clock::time_point stopped;

    many.rasterSamples = 1 << 15;

    std::thread stopper([&stop, &stopped]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        stopped = std::chrono::steady_clock::now();
        stop = true;
    });
    const bool finished = wavefrontDrawSamples(executor, scene.snapshot(), many, openShutter(), film, stop, 2, [&passesDone](std::size_t done) {
        passesDone = done;
    });
    const std::chrono::steady_clock::time_point returned = std::chrono::steady_clock::now();

    stopper.join();
    if (finished) {
        GPUTEST_SKIP_TEST() << "the device drew the frame before the stop came";
    }

    const std::chrono::milliseconds took = std::chrono::duration_cast<std::chrono::milliseconds>(returned - stopped);

    std::printf("[   NOTE   ] a stop after %zu fused passes left running took %lld ms\n", passesDone, static_cast<long long>(took.count()));
    EXPECT_EQ(Tracer::Status::Stopped, executor.status().status) << executor.status().message;
    EXPECT_LT(took.count(), bound.count());
    EXPECT_FALSE(film.resolved);

    stop = false;

    LastPassFilm whole;

    ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), whole, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;
    ASSERT_TRUE(whole.resolved);

    const std::vector<GfVec4f> expected = waited.read<GfVec4f>(waited.color);
    const std::vector<GfVec4f> colour = whole.read<GfVec4f>(whole.color);

    ASSERT_EQ(expected.size(), colour.size());
    EXPECT_EQ(0, colourMismatches(colour, expected));
}

// With NATRON_UTILITY_PROFILE set, the device times a fused frame's shading as the Shade stage.
GPU_TEST_F(NatronUtilityRasterPart5, ProfiledFusedFramesTimeTheShadingOnTheDevice)
{
    if (!utilityProfile::enabled()) {
        std::printf("[  SKIPPED ] set NATRON_UTILITY_PROFILE to time the stages on the device\n");

        return;
    }

    UtilityScene scene;

    unlitCardAndCube(scene);

    WavefrontFrame frame = batchedRasterFrame();
    WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
    const std::atomic<bool> stop(false);
    DeviceFilm film;
    double shadeMs = 0.;

    executor.useAnalyticRaster(0);
    frame.maxRayDepth = kWavefrontDefaultMaxRayDepth;
    {
        UtilityProfileFrame profile("Raster", _device->info().name, kFrameSize, kFrameSize, frame.rasterSamples);

        ASSERT_TRUE(wavefrontDrawSamples(executor, scene.snapshot(), frame, openShutter(), film, stop, 2, std::function<void(std::size_t)>())) << executor.status().message;

        const utilityProfile::FrameState* state = utilityProfile::currentFrame();

        ASSERT_TRUE(state != nullptr);
        shadeMs = state->gpuMs[static_cast<std::size_t>(utilityProfile::Stage::Shade)];
    }
    EXPECT_GT(executor.fusedRasterBatches(), 0u);
    EXPECT_GT(shadeMs, 0.);
}

// Set NATRON_UTILITY_RASTER_BENCH to run: how far Raster frames drawn from analytic lists, and frames drawn a pass at
// a time at 32 and 64 passes, are from a frame drawn a pass at a time at many more passes, over four scenes, and
// what each costs. Small frames and a 256-pass reference unless NATRON_UTILITY_RASTER_BENCH_FULL is set, which draws
// HD frames against the 1024-pass one. Prints one [   BENCH  ] JSON record a scene and mode, which
// tools/bench/utility_raster_bench.py tables. The lists' tiles are 256 pixels a side, so that a list running short
// sends only its own tile pass by pass, unless NATRON_UTILITY_ANALYTIC_TILE says otherwise; a mode's jitters
// override NATRON_UTILITY_ANALYTIC_JITTERS.
GPU_TEST_F(NatronUtilityRasterPart5, BenchAnalyticRasterQualityAndCost)
{
    if (!std::getenv("NATRON_UTILITY_RASTER_BENCH")) {
        std::printf("[  SKIPPED ] set NATRON_UTILITY_RASTER_BENCH to run the bench\n");

        return;
    }

    const bool full = std::getenv("NATRON_UTILITY_RASTER_BENCH_FULL") != nullptr;
    const int width = full ? 1920 : 160;
    const int height = full ? 1080 : 90;
    const int referencePasses = full ? 1024 : 256;
    const double halfWidth = 32.;
    const double halfHeight = halfWidth * height / width;
    const gpu::GpuDeviceInfo& info = _device->info();
    const std::vector<BenchMode> modes = benchModes();
    QTemporaryDir dir;

    ASSERT_TRUE(dir.isValid());

    GfFrustum camera;

    camera.SetOrthographic(-halfWidth, halfWidth, -halfHeight, halfHeight, 1., 100.);
    camera.SetPosition(GfVec3d(0., 0., 30.));

    WavefrontFrame frame;

    frame.worldToView = camera.ComputeViewMatrix();
    frame.projection = camera.ComputeProjectionMatrix();
    frame.window.width = width;
    frame.window.height = height;
    frame.sampling.samplesPerSide = 1;
    frame.sampling.filter = eKernelPixelFilterBox;
    frame.sampling.filterWidth = 1.f;
    frame.sampling.seed = 7;
    frame.maxRayDepth = 0;
    frame.raster = true;

    const std::vector<std::string> scenes { "overlapping fast quads", "spinning card", "deforming mesh", "static and moving projected plate" };
    const WavefrontMotion motion = openShutter();
    const std::atomic<bool> stop(false);

    for (const std::string& name : scenes) {
        UtilityScene scene;

        if (name == scenes[0]) {
            overlappingFastQuads(scene);
        } else if (name == scenes[1]) {
            spinningCard(scene);
        } else if (name == scenes[2]) {
            deformingMesh(scene);
        } else {
            ASSERT_TRUE(staticAndMovingProjectedPlate(scene, dir.filePath(QString::fromUtf8("plate.png")).toStdString()));
        }

        WavefrontGpu executor(*_registry, *_pool, std::make_shared<int>(0));
        const std::uint32_t environmentJitters = executor.analyticJitters();

        if (executor.analyticTileSide() == 0) {
            executor.setAnalyticTileSide(kBenchTileSide);
        }

        const auto draw = [&](int samples, const BenchMode& mode, BenchFilm& film, BenchCost& cost) {
            WavefrontFrame drawn = frame;

            drawn.rasterSamples = samples;
            drawn.approximateSteps = mode.approximateSteps;
            executor.useAnalyticRaster(mode.slotCount, mode.shading, mode.buckets);
            executor.setAnalyticJitters(mode.jitters > 0 ? mode.jitters : environmentJitters);

            const WavefrontAnalyticStats before = executor.analyticRasterStats();
            const WavefrontApproximateStats approximateBefore = executor.approximateRasterStats();
            const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
            bool ok = false;

            {
                UtilityProfileFrame profile("Raster", info.name, width, height, samples);
                const std::function<void(std::size_t)> counted = [&](std::size_t) { cost.submits += executor.submissions(); };

                ok = wavefrontDrawSamples(executor, scene.snapshot(), drawn, motion, film, stop, 2, counted);

                const utilityProfile::FrameState* state = utilityProfile::enabled() ? utilityProfile::currentFrame() : nullptr;

                if (state) {
                    cost.profiled = true;
                    for (const double ms : state->rasterGpuMs) {
                        cost.rasterGpuMs += ms;
                        cost.frameGpuMs += ms;
                    }
                    const auto at = [](utilityProfile::Stage stage) {
                        return static_cast<std::size_t>(stage);
                    };

                    cost.rasterGpuMs += state->gpuMs[at(utilityProfile::Stage::Raster)];

                    cost.rasterStageMs = state->ms[at(utilityProfile::Stage::Raster)];
                    cost.buildMs = state->ms[at(utilityProfile::Stage::AnalyticBuild)];
                    cost.buildGpuMs = state->gpuMs[at(utilityProfile::Stage::AnalyticBuild)];
                    cost.planMs = state->ms[at(utilityProfile::Stage::AnalyticPlan)];
                    cost.planGpuMs = state->gpuMs[at(utilityProfile::Stage::AnalyticPlan)];
                    cost.resolveMs = state->ms[at(utilityProfile::Stage::AnalyticResolve)];
                    cost.resolveGpuMs = state->gpuMs[at(utilityProfile::Stage::AnalyticResolve)];
                    for (std::size_t stage = 0; stage < utilityProfile::kStageCount; ++stage) {
                        if (!utilityProfile::gpuTimeNested(static_cast<utilityProfile::Stage>(stage))) {
                            cost.computeGpuMs += state->gpuMs[stage];
                            cost.frameGpuMs += state->gpuMs[stage];
                        }
                        if (state->calls[stage] > 0) {
                            char field[160];

                            std::snprintf(field,
                                          sizeof(field),
                                          "%s\"%s\":{\"ms\":%.3f,\"gpu_ms\":%.3f,\"calls\":%llu}",
                                          cost.stages.empty() ? "" : ",",
                                          utilityProfile::stageName(static_cast<utilityProfile::Stage>(stage)),
                                          state->ms[stage],
                                          state->gpuMs[stage],
                                          static_cast<unsigned long long>(state->calls[stage]));
                            cost.stages += field;
                        }
                    }
                }
            }
            cost.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            cost.lists = benchStatsSince(executor.analyticRasterStats(), before);

            const WavefrontApproximateStats approximateAfter = executor.approximateRasterStats();

            cost.approximate.frames = approximateAfter.frames - approximateBefore.frames;
            cost.approximate.steps = approximateAfter.steps - approximateBefore.steps;
            cost.approximate.fills = approximateAfter.fills - approximateBefore.fills;
            cost.approximate.fallbacks = approximateAfter.fallbacks - approximateBefore.fallbacks;
            film.takeDeviceColor();
            EXPECT_TRUE(ok) << executor.status().message;

            return ok;
        };

        // Once untimed, a pass at a time, from each slot count's lists and in approximate steps, for their kernels'
        // pipelines and the scene's tables.
        {
            BenchFilm warm(width, height);
            BenchCost unused;

            draw(1, BenchMode { "warm", 1, 0 }, warm, unused);
        }
        for (const BenchMode& mode : modes) {
            BenchFilm warm(width, height, mode.approximateSteps > 0);
            BenchCost unused;

            if (mode.slotCount > 0) {
                draw(8, mode, warm, unused);
            } else if (mode.approximateSteps > 0) {
                draw(mode.samples, mode, warm, unused);
            }
        }
        EXPECT_TRUE(WavefrontGpu::waitForWarmUps(*_device, std::chrono::milliseconds(60000)));

        BenchFilm reference(width, height);
        BenchCost referenceCost;

        ASSERT_TRUE(draw(referencePasses, BenchMode { "reference", referencePasses, 0 }, reference, referenceCost));

        const auto record = [&](const std::string& modeName, int samples, std::uint32_t slotCount, const BenchFilm& film, const BenchCost& cost) {
            double squared = 0.;
            double absolute = 0.;
            double signedSum = 0.;
            double overlapSquared = 0.;
            double edgeSquared = 0.;
            std::size_t overlapPixels = 0;
            std::size_t edgePixels = 0;
            const std::size_t pixels = film.color.size();

            for (std::size_t pixel = 0; pixel < pixels; ++pixel) {
                const GfVec3d difference = film.filtered(pixel) - reference.filtered(pixel);
                const double pixelSquared = difference.GetLengthSq();
                const std::uint32_t seen = reference.seen[pixel];

                squared += pixelSquared;
                absolute += std::fabs(difference[0]) + std::fabs(difference[1]) + std::fabs(difference[2]);
                signedSum += difference[0] + difference[1] + difference[2];
                if (bitsSet(seen & ~BenchFilm::kBackground) >= 2) {
                    overlapSquared += pixelSquared;
                    ++overlapPixels;
                }
                if (bitsSet(seen) >= 2) {
                    edgeSquared += pixelSquared;
                    ++edgePixels;
                }
            }

            const double values = 3. * pixels;
            // The passes that shaded anything, each shading every pixel once, whether with a sample or a miss.
            double shadingSamples = cost.lists.frames > 0 ? static_cast<double>(cost.lists.shadedPasses) / cost.lists.frames : static_cast<double>(samples);

            if (cost.approximate.frames > 0) {
                shadingSamples = static_cast<double>(cost.approximate.steps) / cost.approximate.frames;
            }
            std::string line = "{\"record\":\"utility_raster_analytic\"";
            char numbers[2048];

            line += ",\"scene\":" + benchJsonText(name) + ",\"mode\":" + benchJsonText(modeName) + ",\"device\":" + benchJsonText(info.name);
            std::snprintf(numbers,
                          sizeof(numbers),
                          ",\"width\":%d,\"height\":%d,\"samples\":%d,\"slots\":%u,\"reference_passes\":%d,\"passes\":%d,\"submits\":%zu"
                          ",\"seconds\":%.4f,\"rmse\":%.6f,\"mean_error\":%.6f,\"bias\":%.6f,\"overlap_rmse\":%.6f,\"overlap_pixels\":%zu"
                          ",\"edge_rmse\":%.6f,\"edge_pixels\":%zu,\"profiled\":%s,\"raster_gpu_ms\":%.3f,\"compute_gpu_ms\":%.3f"
                          ",\"frame_gpu_ms\":%.3f,\"raster_stage_ms\":%.3f,\"analytic_frames\":%zu,\"analytic_frames_fallen_back\":%zu"
                          ",\"tiles\":%zu,\"overflow_tiles\":%zu,\"near_plane_tiles\":%zu,\"fallback_tiles\":%zu"
                          ",\"shading_samples_per_pixel\":%.3f,\"analytic_tile\":%u,\"analytic_jitters\":%u"
                          ",\"frames_unbinned\":%zu,\"frames_over_budget\":%zu,\"frames_over_vertices\":%zu"
                          ",\"analytic_build_ms\":%.3f,\"analytic_build_gpu_ms\":%.3f,\"analytic_plan_ms\":%.3f"
                          ",\"analytic_plan_gpu_ms\":%.3f,\"analytic_resolve_ms\":%.3f,\"analytic_resolve_gpu_ms\":%.3f"
                          ",\"approximate_frames\":%zu,\"approximate_steps\":%zu,\"approximate_fills\":%zu,\"approximate_fallbacks\":%zu",
                          width,
                          height,
                          samples,
                          static_cast<unsigned>(slotCount),
                          referencePasses,
                          film.passes,
                          cost.submits,
                          cost.seconds,
                          std::sqrt(squared / values),
                          absolute / values,
                          signedSum / values,
                          overlapPixels ? std::sqrt(overlapSquared / (3. * overlapPixels)) : -1.,
                          overlapPixels,
                          edgePixels ? std::sqrt(edgeSquared / (3. * edgePixels)) : -1.,
                          edgePixels,
                          cost.profiled ? "true" : "false",
                          cost.rasterGpuMs,
                          cost.computeGpuMs,
                          cost.frameGpuMs,
                          cost.rasterStageMs,
                          cost.lists.frames,
                          cost.lists.framesFallenBack,
                          cost.lists.tiles,
                          cost.lists.overflowTiles,
                          cost.lists.nearPlaneTiles,
                          cost.lists.fallbackTiles,
                          shadingSamples,
                          static_cast<unsigned>(cost.lists.tileSide),
                          static_cast<unsigned>(cost.lists.jitters),
                          cost.lists.framesUnbinned,
                          cost.lists.framesOverBudget,
                          cost.lists.framesOverVertices,
                          cost.buildMs,
                          cost.buildGpuMs,
                          cost.planMs,
                          cost.planGpuMs,
                          cost.resolveMs,
                          cost.resolveGpuMs,
                          cost.approximate.frames,
                          cost.approximate.steps,
                          cost.approximate.fills,
                          cost.approximate.fallbacks);
            line += numbers;
            line += ",\"stages\":{" + cost.stages + "}}";
            std::printf("[   BENCH  ] %s\n", line.c_str());
        };

        record("reference", referencePasses, 0, reference, referenceCost);
        for (const BenchMode& mode : modes) {
            BenchFilm film(width, height, mode.approximateSteps > 0);
            BenchCost cost;

            if (draw(mode.samples, mode, film, cost)) {
                record(mode.name, mode.samples, mode.slotCount, film, cost);
                if (mode.slotCount > 0) {
                    EXPECT_EQ(1u, cost.lists.frames) << name << ", " << mode.name << " was drawn pass by pass";
                    if (name == scenes[3] && mode.slotCount >= 8) {
                        EXPECT_EQ(0u, cost.lists.fallbackTiles) << name << ", " << mode.name;
                    }
                }
                if (mode.approximateSteps > 0) {
                    EXPECT_EQ(1u, cost.approximate.frames) << name << ", " << mode.name << " was drawn pass by pass";
                    EXPECT_EQ(static_cast<std::size_t>(mode.approximateSteps), cost.approximate.steps) << name << ", " << mode.name;
                    EXPECT_EQ(0u, cost.approximate.fallbacks) << name << ", " << mode.name;
                }
            }
        }
    }
}

#endif // NATRON_HAVE_GPU

#ifdef NATRON_HAVE_GPU
// Raster passes are the shutter's time samples too, so the pixel filter shapes where their jitter falls rather
// than how much each weighs: under every filter each pass weighs 1 and its jitter stays within the filter's
// width, and a filter that favours the centre draws jitter nearer it than Box does.
TEST(NatronUtilityRasterPasses, WeighTheSameAndDrawTheirJitterFromTheFilter)
{
    const int passes = 64;
    WavefrontSampling sampling;

    sampling.filterWidth = 1.5f;
    sampling.seed = 7;

    double boxSpread = 0.;

    for (const KernelPixelFilter filter : { eKernelPixelFilterBox, eKernelPixelFilterTriangle, eKernelPixelFilterGaussian, eKernelPixelFilterBlackmanHarris }) {
        SCOPED_TRACE(static_cast<int>(filter));
        sampling.filter = filter;

        double spread = 0.;

        for (int i = 0; i < passes; ++i) {
            const WavefrontRasterPass pass = wavefrontRasterPass(sampling, i, passes);

            EXPECT_EQ(1.f, pass.weight) << "pass " << i;
            for (int axis = 0; axis < 2; ++axis) {
                EXPECT_LE(std::fabs(pass.jitter[axis]), sampling.filterWidth / 2.f + 1e-5f) << "pass " << i;
                spread += pass.jitter[axis] * pass.jitter[axis];
            }
        }
        if (filter == eKernelPixelFilterBox) {
            boxSpread = spread;
        } else {
            EXPECT_LT(spread, 0.75 * boxSpread);
        }
    }
}

TEST(NatronUtilityRasterAnalytic, ReadsItsSlotsShadingAndBucketsFromTheEnvironmentsForm)
{
    std::uint32_t slotCount = 7;
    WavefrontAnalyticShading shading = WavefrontAnalyticShading::Coarse;
    std::uint32_t buckets = 3;

    EXPECT_TRUE(wavefrontParseAnalyticRaster("4", slotCount, shading, buckets));
    EXPECT_EQ(4u, slotCount);
    EXPECT_TRUE(shading == WavefrontAnalyticShading::EveryBin);
    EXPECT_EQ(8u, buckets);
    EXPECT_TRUE(wavefrontParseAnalyticRaster("8,B", slotCount, shading, buckets));
    EXPECT_EQ(8u, slotCount);
    EXPECT_TRUE(shading == WavefrontAnalyticShading::Middle);
    EXPECT_TRUE(wavefrontParseAnalyticRaster("4,d,16", slotCount, shading, buckets));
    EXPECT_EQ(4u, slotCount);
    EXPECT_TRUE(shading == WavefrontAnalyticShading::Buckets);
    EXPECT_EQ(16u, buckets);
    EXPECT_TRUE(wavefrontParseAnalyticRaster("2,e", slotCount, shading, buckets));
    EXPECT_TRUE(shading == WavefrontAnalyticShading::Coarse);
    EXPECT_EQ(8u, buckets);

    const char* refused[] = { "", "x", "4,", "4,f", "4,d,", "4,d,0", "4,d,8,", "-4", "4 " };

    for (const char* text : refused) {
        EXPECT_FALSE(wavefrontParseAnalyticRaster(text, slotCount, shading, buckets)) << text;
    }
    EXPECT_EQ(2u, slotCount);
    EXPECT_TRUE(shading == WavefrontAnalyticShading::Coarse);
}

TEST(NatronUtilityRasterAnalytic, ReadsItsTileSideAndJittersAsWholeNumbers)
{
    std::uint32_t value = 7;

    EXPECT_TRUE(wavefrontParseWholeNumber("256", value));
    EXPECT_EQ(256u, value);
    EXPECT_TRUE(wavefrontParseWholeNumber("0", value));
    EXPECT_EQ(0u, value);
    EXPECT_TRUE(wavefrontParseWholeNumber("99999999999", value));
    EXPECT_EQ(std::numeric_limits<std::uint32_t>::max(), value);

    const char* refused[] = { "", "x", "-4", "+4", " 4", "4 ", "4x", "4,8" };

    value = 5;
    for (const char* text : refused) {
        EXPECT_FALSE(wavefrontParseWholeNumber(text, value)) << text;
    }
    EXPECT_FALSE(wavefrontParseWholeNumber(nullptr, value));
    EXPECT_EQ(5u, value);
}

TEST(NatronUtilityRasterSupport, NamesWhatTheGpuLacks)
{
    gpu::GpuDeviceInfo info;

    info.rasterVisibility = true;
    info.rasterFloatBlend = true;
    EXPECT_EQ(std::string(), WavefrontGpu::missingRasterSupport(info));

    info.rasterFloatBlend = false;
    EXPECT_NE(std::string::npos, WavefrontGpu::missingRasterSupport(info).find("blend float attachments"));

    info.rasterVisibility = false;
    EXPECT_NE(std::string::npos, WavefrontGpu::missingRasterSupport(info).find("visibility buffers"));
}
#endif // NATRON_HAVE_GPU

namespace {

const int kModeSize = 16;

// Renders a lit card through the engine the node drives the delegate with, in one render mode.
class ModeRender {
public:
    ModeRender(const char* device,
               const char* mode,
               const char* projection)
    {
        RenderDelegates::list();
        _layer = SdfLayer::CreateAnonymous(".usda");
        EXPECT_TRUE(_layer->ImportFromString("#usda 1.0\n"
                                             "def Mesh \"Card\" {\n"
                                             "    int[] faceVertexCounts = [4]\n"
                                             "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                             "    point3f[] points = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]\n"
                                             "    color3f[] primvars:displayColor = [(1, 0.5, 0.25)] (interpolation = \"constant\")\n"
                                             "}\n"
                                             "def DistantLight \"Light\" {\n"
                                             "    float inputs:intensity = 1\n"
                                             "}\n"));
        _stage = UsdStage::Open(_layer);

        UsdImagingGLEngine::Parameters parameters;

        parameters.rendererPluginId = TfToken(kRenderDelegateUtilityId);
        parameters.gpuEnabled = false;
        {
            const EngineLifecycle::Section section;

            _engine.reset(new UsdImagingGLEngine(parameters));
        }
        _engine->SetEnablePresentation(false);
        EXPECT_TRUE(_engine->SetRendererAovs({ HdAovTokens->color }));
        _engine->SetRendererSetting(TfToken(kUtilitySettingDevice), VtValue(TfToken(device)));
        _engine->SetRendererSetting(TfToken(kUtilitySettingRenderMode), VtValue(TfToken(mode)));
        _engine->SetRendererSetting(TfToken(kUtilitySettingRasterSamples), VtValue(4));
        _engine->SetRendererSetting(TfToken(kUtilitySettingProjection), VtValue(TfToken(projection)));
        _engine->SetRendererSetting(TfToken(kUtilitySettingPixelSamples), VtValue(1));
        _engine->SetRendererSetting(TfToken(kUtilitySettingSubdivLevel), VtValue(0));
        _engine->SetRendererSetting(TfToken(kUtilitySettingMaxRayDepth), VtValue(0));
    }

    void render()
    {
        const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::seconds(180);

        renderOnce();
        while (!_engine->IsConverged() && std::chrono::steady_clock::now() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            renderOnce();
        }
        EXPECT_TRUE(_engine->IsConverged());
    }

    std::vector<GfVec4f> pixels() const
    {
        HdRenderBuffer* buffer = _engine->GetAovRenderBuffer(HdAovTokens->color);

        if (!buffer) {
            ADD_FAILURE() << "no colour buffer";

            return {};
        }

        const GfVec4f* mapped = static_cast<const GfVec4f*>(buffer->Map());
        std::vector<GfVec4f> copy(mapped, mapped + kModeSize * kModeSize);

        buffer->Unmap();

        return copy;
    }

    std::string warning() const
    {
        return VtDictionaryGet<std::string>(_engine->GetRenderStats(), kUtilityStatWarning, VtDefault = std::string());
    }

private:
    void renderOnce()
    {
        GfFrustum camera;

        camera.SetPerspective(45., 1., 0.1, 100.);
        camera.SetPosition(GfVec3d(0., 0., 4.));
        _engine->SetRenderBufferSize(GfVec2i(kModeSize, kModeSize));
        _engine->SetFraming(CameraUtilFraming(GfRect2i(GfVec2i(0, 0), kModeSize, kModeSize)));
        _engine->SetCameraState(camera.ComputeViewMatrix(), camera.ComputeProjectionMatrix());

        UsdImagingGLRenderParams params;

        params.drawMode = UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
        params.clearColor = GfVec4f(0.f, 0.f, 0.f, 0.f);
        params.colorCorrectionMode = HdxColorCorrectionTokens->disabled;
        params.highlight = false;
        _engine->Render(_stage->GetPseudoRoot(), params);
    }

    SdfLayerRefPtr _layer;
    UsdStageRefPtr _stage;
    std::unique_ptr<UsdImagingGLEngine, EngineLifecycle::Deleter<UsdImagingGLEngine>> _engine;
};

// A Raster frame that cannot rasterize is the Ray frame, warned about with the reason.
void
expectRayWithWarning(const char* device,
                     const char* projection,
                     const char* reason)
{
    ModeRender ray(device, kUtilityRenderModeRay, projection);
    ModeRender raster(device, kUtilityRenderModeRaster, projection);

    ray.render();
    raster.render();

    const std::vector<GfVec4f> rayPixels = ray.pixels();
    const std::vector<GfVec4f> rasterPixels = raster.pixels();
    float coverage = 0.f;

    ASSERT_EQ(rayPixels.size(), rasterPixels.size());
    for (std::size_t i = 0; i < rayPixels.size(); ++i) {
        coverage += rayPixels[i][3];
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(rayPixels[i][c], rasterPixels[i][c], 1e-6f) << "pixel " << i % kModeSize << ", " << i / kModeSize;
        }
    }
    EXPECT_GT(coverage, 0.f);
    EXPECT_EQ(std::string::npos, ray.warning().find("Raster")) << ray.warning();

    const std::string warning = raster.warning();

    EXPECT_NE(std::string::npos, warning.find("rendered in Ray mode")) << warning;
    EXPECT_NE(std::string::npos, warning.find(reason)) << warning;
}

} // namespace

TEST(NatronUtilityRasterFallback, OnTheCpuRendersAsRayAndWarns)
{
    expectRayWithWarning(kUtilityDeviceCpu, kUtilityProjectionCamera, "Device is CPU");
}

TEST(NatronUtilityRasterFallback, ASphericalProjectionRendersAsRayAndWarns)
{
    expectRayWithWarning(kUtilityDeviceCpu, kUtilityProjectionSpherical, "Spherical projection");
}

TEST(NatronUtilityRasterFallback, ACylindricalProjectionOnAutoRendersAsRayAndWarns)
{
    expectRayWithWarning(kUtilityDeviceAuto, kUtilityProjectionCylindrical, "Cylindrical projection");
}
