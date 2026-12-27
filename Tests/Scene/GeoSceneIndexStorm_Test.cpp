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
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <QTemporaryDir>

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/half.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/garch/glApi.h>
#include <pxr/imaging/glf/simpleLight.h>
#include <pxr/imaging/glf/simpleMaterial.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/meshTopologySchema.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/imaging/hdx/pickTask.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>

#include "Engine/Nodes/Geometry/GeoSceneIndex.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/HeadlessGLContext.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneDrawFilter.h"
#include "Engine/Nodes/Scene/StormGLSection.h"
#include "Engine/Nodes/Scene/StormPrimvarClassFilter.h"
#include "Tests/Scene/GeoSceneIndexFixtures.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const int kSize = 64;

void
pointEGLAtMesa()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
}

bool
skipWithoutGL()
{
    pointEGLAtMesa();
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return false;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";

        return true;
    }
    std::cout << "[  SKIPPED ] GeoSceneIndexStorm: " << error << std::endl;

    return true;
}

// A Storm engine over an empty stage, built with @p geometry armed, drawn offscreen into its AOVs.
class StormView {
public:
    explicit StormView(const GeoSceneIndexRefPtr& geometry)
        : _stage(UsdStage::CreateInMemory())
    {
        std::string error;
        _context = HeadlessGLContext::create(&error);
        if (!_context || !GarchGLApiLoad()) {
            _error = error.empty() ? std::string("GL entry points could not be loaded") : error;

            return;
        }
        SceneDrawFilter::registerForAllRenderers();
        UsdImagingGLEngine::Parameters parameters;
        parameters.rendererPluginId = TfToken(kRenderDelegateStormId);
        StormGLSection section;
        {
            const GeoSceneIndex::Arming arming(geometry);
            const SceneDrawFilter::EngineScope scope;
            _engine.reset(new UsdImagingGLEngine(parameters));
        }
        section.collectWith(_engine->GetHgi());
        _engine->SetEnablePresentation(false);
        const TfTokenVector aovs = { HdAovTokens->color, HdAovTokens->primId, HdAovTokens->instanceId };
        if (!_engine->SetRendererAovs(aovs)) {
            _error = "Storm took no primId AOV";
        }
    }

    ~StormView()
    {
        if (_context && _context->makeCurrent()) {
            StormGLSection section;
            _engine.reset();
        } else {
            (void)_engine.release();
        }
        _context.reset();
    }

    StormView(const StormView&) = delete;
    StormView& operator=(const StormView&) = delete;

    const std::string& error() const { return _error; }

    // As the viewer lights a stage with no lights of its own, so that what is drawn depends on
    // the normals.
    void setHeadlight()
    {
        if (!_engine) {
            return;
        }
        GlfSimpleLight light;
        light.SetIsCameraSpaceLight(true);
        light.SetPosition(GfVec4f(0.f, 0.f, 0.f, 1.f));
        light.SetAmbient(GfVec4f(0.f, 0.f, 0.f, 1.f));
        light.SetDiffuse(GfVec4f(1.f, 1.f, 1.f, 1.f));
        light.SetSpecular(GfVec4f(0.2f, 0.2f, 0.2f, 1.f));
        GlfSimpleMaterial material;
        material.SetAmbient(GfVec4f(0.2f, 0.2f, 0.2f, 1.f));
        material.SetSpecular(GfVec4f(0.1f, 0.1f, 0.1f, 1.f));
        material.SetShininess(32.);
        _engine->SetLightingState(GlfSimpleLightVector(1, light), material, GfVec4f(0.01f, 0.01f, 0.01f, 1.f));
    }

    // The stage the engine draws, empty unless a test authors it.
    const UsdStageRefPtr& stage() const { return _stage; }

    // The prim paths the primId AOV of one frame names, through the engine's render index.
    std::set<std::string> drawnPaths()
    {
        std::set<std::string> paths;
        StormGLSection section;
        section.collectWith(_engine->GetHgi());
        const GfFrustum frustum = viewFrustum();
        _engine->SetRenderBufferSize(GfVec2i(kSize, kSize));
        _engine->SetFraming(CameraUtilFraming(GfRect2i(GfVec2i(0, 0), kSize, kSize)));
        _engine->SetCameraState(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix());
        const UsdImagingGLRenderParams params = renderParams();
        for (int pass = 0; pass < 8; ++pass) {
            _engine->Render(_stage->GetPseudoRoot(), params);
            if (_engine->IsConverged()) {
                break;
            }
        }
        HdRenderBuffer* primIds = _engine->GetAovRenderBuffer(HdAovTokens->primId);
        HdRenderBuffer* instanceIds = _engine->GetAovRenderBuffer(HdAovTokens->instanceId);
        if (!primIds || !instanceIds) {
            _error = "Storm rendered no primId or instanceId AOV";

            return paths;
        }
        primIds->Resolve();
        instanceIds->Resolve();
        const std::size_t width = primIds->GetWidth();
        const std::size_t height = primIds->GetHeight();
        const std::size_t primStride = HdDataSizeOfFormat(primIds->GetFormat());
        const std::size_t instanceStride = HdDataSizeOfFormat(instanceIds->GetFormat());
        const unsigned char* const prims = static_cast<const unsigned char*>(primIds->Map());
        const unsigned char* const instances = static_cast<const unsigned char*>(instanceIds->Map());
        if (prims && instances && (instanceIds->GetWidth() == width) && (instanceIds->GetHeight() == height)) {
            std::set<std::pair<std::int32_t, std::int32_t>> seen;
            for (std::size_t i = 0; i < width * height; ++i) {
                std::int32_t prim;
                std::int32_t instance;
                std::memcpy(&prim, prims + i * primStride, sizeof(prim));
                std::memcpy(&instance, instances + i * instanceStride, sizeof(instance));
                if ((prim < 0) || !seen.insert(std::make_pair(prim, instance)).second) {
                    continue;
                }
                SdfPath path;
                if (_engine->DecodeIntersection(prim, instance, &path) && !path.IsEmpty()) {
                    paths.insert(path.GetString());
                }
            }
        } else {
            _error = "the primId AOV could not be read back";
        }
        if (prims) {
            primIds->Unmap();
        }
        if (instances) {
            instanceIds->Unmap();
        }

        return paths;
    }

    // The colour AOV of one frame at the centre of the view, straight from the render buffer.
    GfVec4f centreColour()
    {
        const std::vector<GfVec4f> colours = coloursAt({ GfVec2i(kSize / 2, kSize / 2) });

        return colours.empty() ? GfVec4f(0.f) : colours.front();
    }

    // The pixel the view draws the world point @p world at, rows counted from the bottom as the
    // render buffer stores them.
    static GfVec2i pixelOf(const GfVec3d& world)
    {
        const GfFrustum frustum = viewFrustum();
        const GfVec3d ndc = (frustum.ComputeViewMatrix() * frustum.ComputeProjectionMatrix()).Transform(world);

        return GfVec2i(int((ndc[0] * 0.5 + 0.5) * kSize), int((ndc[1] * 0.5 + 0.5) * kSize));
    }

    // The colour AOV of one frame at each of @p pixels, straight from the render buffer; empty
    // with error() set when it cannot be read.
    std::vector<GfVec4f> coloursAt(const std::vector<GfVec2i>& pixels)
    {
        StormGLSection section;
        section.collectWith(_engine->GetHgi());
        const GfFrustum frustum = viewFrustum();
        _engine->SetRenderBufferSize(GfVec2i(kSize, kSize));
        _engine->SetFraming(CameraUtilFraming(GfRect2i(GfVec2i(0, 0), kSize, kSize)));
        _engine->SetCameraState(frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix());
        const UsdImagingGLRenderParams params = renderParams();
        for (int pass = 0; pass < 8; ++pass) {
            _engine->Render(_stage->GetPseudoRoot(), params);
            if (_engine->IsConverged()) {
                break;
            }
        }
        std::vector<GfVec4f> colours;
        HdRenderBuffer* buffer = _engine->GetAovRenderBuffer(HdAovTokens->color);
        if (!buffer) {
            _error = "Storm rendered no colour AOV";

            return colours;
        }
        buffer->Resolve();
        const std::size_t width = buffer->GetWidth();
        const std::size_t height = buffer->GetHeight();
        const HdFormat format = buffer->GetFormat();
        const unsigned char* const data = static_cast<const unsigned char*>(buffer->Map());
        if (!data) {
            _error = "the colour AOV could not be read back";

            return colours;
        }
        for (const GfVec2i& p : pixels) {
            if ((p[0] < 0) || (p[1] < 0) || (std::size_t(p[0]) >= width) || (std::size_t(p[1]) >= height)) {
                _error = "a pixel lies outside the colour AOV";
                colours.push_back(GfVec4f(0.f));
                continue;
            }
            const std::size_t pixel = std::size_t(p[1]) * width + std::size_t(p[0]);
            const unsigned char* const at = data + pixel * HdDataSizeOfFormat(format);
            GfVec4f colour(0.f);
            for (int c = 0; c < 4; ++c) {
                if (format == HdFormatFloat16Vec4) {
                    GfHalf h;
                    std::memcpy(&h, at + c * sizeof(GfHalf), sizeof(h));
                    colour[c] = float(h);
                } else if (format == HdFormatFloat32Vec4) {
                    std::memcpy(&colour[c], at + c * sizeof(float), sizeof(float));
                } else if (format == HdFormatUNorm8Vec4) {
                    colour[c] = float(at[c]) / 255.f;
                } else {
                    _error = "the colour AOV has an unexpected format";
                }
            }
            colours.push_back(colour);
        }
        buffer->Unmap();

        return colours;
    }

    // The prim paths a pick over the whole view reports, as the viewer's prim and marquee picks
    // read them.
    std::set<std::string> pickedPaths()
    {
        std::set<std::string> paths;
        StormGLSection section;
        section.collectWith(_engine->GetHgi());
        const GfFrustum frustum = viewFrustum();
        UsdImagingGLEngine::PickParams pickParams;
        pickParams.resolveMode = HdxPickTokens->resolveUnique;
        UsdImagingGLEngine::IntersectionResultVector results;
        if (_engine->TestIntersection(pickParams, frustum.ComputeViewMatrix(), frustum.ComputeProjectionMatrix(), _stage->GetPseudoRoot(),
                                      renderParams(), &results)) {
            for (const UsdImagingGLEngine::IntersectionResult& result : results) {
                paths.insert(result.hitPrimPath.GetString());
            }
        }

        return paths;
    }

private:
    static GfFrustum viewFrustum()
    {
        GfFrustum frustum;
        frustum.SetPerspective(45., 1., 0.1, 100.);
        frustum.SetPosition(GfVec3d(0.3, 0.4, 6.));

        return frustum;
    }

    static UsdImagingGLRenderParams renderParams()
    {
        UsdImagingGLRenderParams params;
        params.frame = UsdTimeCode::Default();
        params.enableLighting = true;
        params.clearColor = GfVec4f(0.f, 0.f, 0.f, 0.f);
        params.colorCorrectionMode = HdxColorCorrectionTokens->disabled;
        params.highlight = false;

        return params;
    }

    UsdStageRefPtr _stage;
    std::unique_ptr<HeadlessGLContext> _context;
    std::unique_ptr<UsdImagingGLEngine> _engine;
    std::string _error;
};

std::shared_ptr<GeoUsdConvert>
convertCube()
{
    return std::make_shared<GeoUsdConvert>(GeoSceneIndexFixtures::makeCube(), GeoUsdConvertOptions());
}

} // namespace

TEST(GeoSceneIndexStorm, ArmedEngineDrawsTheSceneIndexPrims)
{
    if (skipWithoutGL()) {
        return;
    }
    const GeoSceneIndexRefPtr geometry = GeoSceneIndex::New();
    geometry->update(convertCube());
    StormView view(geometry);
    ASSERT_TRUE(view.error().empty()) << view.error();
    const std::set<std::string> drawn = view.drawnPaths();
    ASSERT_TRUE(view.error().empty()) << view.error();
    ASSERT_FALSE(drawn.empty());
    for (const std::string& path : drawn) {
        EXPECT_EQ(geometry->GetPrim(SdfPath(path)).primType, HdPrimTypeTokens->mesh) << path;
    }
}

TEST(GeoSceneIndexStorm, UpdatesReachTheEngineAfterItIsBuilt)
{
    if (skipWithoutGL()) {
        return;
    }
    const GeoSceneIndexRefPtr geometry = GeoSceneIndex::New();
    StormView view(geometry);
    ASSERT_TRUE(view.error().empty()) << view.error();
    EXPECT_TRUE(view.drawnPaths().empty());
    geometry->update(convertCube());
    EXPECT_FALSE(view.drawnPaths().empty());
    geometry->update(std::shared_ptr<GeoUsdConvert>());
    EXPECT_TRUE(view.drawnPaths().empty());
    EXPECT_TRUE(view.error().empty()) << view.error();
}

TEST(GeoSceneIndexStorm, PicksReportTheConvertPaths)
{
    if (skipWithoutGL()) {
        return;
    }
    const GeoSceneIndexRefPtr geometry = GeoSceneIndex::New();
    const std::shared_ptr<GeoUsdConvert> cube = convertCube();
    geometry->update(cube);
    StormView view(geometry);
    ASSERT_TRUE(view.error().empty()) << view.error();
    const std::set<std::string> drawn = view.drawnPaths();
    ASSERT_TRUE(view.error().empty()) << view.error();
    const std::set<std::string> picked = view.pickedPaths();
    ASSERT_FALSE(picked.empty());
    EXPECT_EQ(picked, drawn);
    for (const std::string& path : picked) {
        EXPECT_GE(cube->specPartition(SdfPath(path)), 0) << path;
    }
}

TEST(GeoSceneIndexStorm, UnarmedEngineDrawsNoNativePrims)
{
    if (skipWithoutGL()) {
        return;
    }
    const GeoSceneIndexRefPtr geometry = GeoSceneIndex::New();
    geometry->update(convertCube());
    StormView view { GeoSceneIndexRefPtr() };
    ASSERT_TRUE(view.error().empty()) << view.error();
    EXPECT_TRUE(view.drawnPaths().empty());
    EXPECT_TRUE(view.error().empty()) << view.error();
}

TEST(GeoSceneIndexStorm, AServedFogVolumeDrawsAtItsCentre)
{
    if (skipWithoutGL()) {
        return;
    }
    std::vector<GeoVDBGridBaseConstPtr> grids;
    std::string error;
    ASSERT_TRUE(geoReadVDBFile(NATRON_TESTS_FIXTURES_DIR "/m417-fog-sphere.vdb", "*", &grids, &error)) << error;
    ASSERT_EQ(grids.size(), 1u);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    GeoUsdConvertOptions options;
    options.volumeDirectory = dir.path().toStdString();
    const std::shared_ptr<GeoUsdConvert> fog = std::make_shared<GeoUsdConvert>(GeoSceneIndexFixtures::makeVolume({ { grids.front(), "density" } }), options);

    const GeoSceneIndexRefPtr geometry = GeoSceneIndex::New();
    StormView view(geometry);
    ASSERT_TRUE(view.error().empty()) << view.error();
    const GfVec4f empty = view.centreColour();
    ASSERT_TRUE(view.error().empty()) << view.error();
    geometry->update(fog);
    const GfVec4f drawn = view.centreColour();
    ASSERT_TRUE(view.error().empty()) << view.error();
    float difference = 0.f;
    for (int c = 0; c < 4; ++c) {
        difference = std::max(difference, std::abs(drawn[c] - empty[c]));
    }
    EXPECT_GT(difference, 0.01f) << "empty " << empty << ", with the fog volume " << drawn;
}

TEST(GeoSceneIndexStorm, EachInstanceOfAPackedFogVolumeDrawsAtItsCentre)
{
    if (skipWithoutGL()) {
        return;
    }
    // The fog cube's voxels span [-0.625, 0.375] on each axis; the offsets put the instance
    // centres at the camera's height and depth 0, across the view.
    const double centre = -0.125;
    const double xs[] = { -1.5, 0.3, 2.1 };
    std::vector<std::array<double, 3>> offsets;
    std::vector<GfVec2i> pixels;
    for (const double x : xs) {
        offsets.push_back({ x - centre, 0.4 - centre, -centre });
        pixels.push_back(StormView::pixelOf(GfVec3d(x, 0.4, 0.)));
    }
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    GeoUsdConvertOptions options;
    options.volumeDirectory = dir.path().toStdString();
    const std::shared_ptr<GeoUsdConvert> fog = std::make_shared<GeoUsdConvert>(GeoSceneIndexFixtures::makeVolumeCopies(GeoSceneIndexFixtures::fogCube(4.f), offsets), options);

    const GeoSceneIndexRefPtr geometry = GeoSceneIndex::New();
    StormView view(geometry);
    ASSERT_TRUE(view.error().empty()) << view.error();
    const std::vector<GfVec4f> empty = view.coloursAt(pixels);
    ASSERT_TRUE(view.error().empty()) << view.error();
    geometry->update(fog);
    const std::vector<GfVec4f> drawn = view.coloursAt(pixels);
    ASSERT_TRUE(view.error().empty()) << view.error();
    ASSERT_EQ(drawn.size(), pixels.size());
    ASSERT_EQ(empty.size(), pixels.size());
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        float difference = 0.f;
        for (int c = 0; c < 4; ++c) {
            difference = std::max(difference, std::abs(drawn[i][c] - empty[i][c]));
        }
        EXPECT_GT(difference, 0.01f) << "instance " << i << " at pixel " << pixels[i] << ": empty " << empty[i] << ", with the fog volumes " << drawn[i];
    }
}

namespace {

// A closed cube mesh of half size @p half about the origin, picked as @p origin and placed as the
// geometry prim at its path places it, as the viewer's isosurface of a volume is.
HdContainerDataSourceHandle
cubeMeshSource(float half,
               const SdfPath& origin)
{
    VtVec3fArray points(8);
    for (std::size_t i = 0; i < 8; ++i) {
        points[i] = GfVec3f((i & 1) ? half : -half, (i & 2) ? half : -half, (i & 4) ? half : -half);
    }
    const VtIntArray counts(6, 4);
    const VtIntArray indices = { 0, 2, 3, 1, 4, 5, 7, 6, 0, 1, 5, 4, 2, 6, 7, 3, 0, 4, 6, 2, 1, 3, 7, 5 };
    const HdDataSourceBaseHandle pointsSource = HdPrimvarSchema::Builder()
                                                    .SetPrimvarValue(HdRetainedTypedSampledDataSource<VtVec3fArray>::New(points))
                                                    .SetInterpolation(HdPrimvarSchema::BuildInterpolationDataSource(HdPrimvarSchemaTokens->vertex))
                                                    .SetRole(HdPrimvarSchema::BuildRoleDataSource(HdPrimvarSchemaTokens->point))
                                                    .Build();
    const TfToken primvarNames[] = { HdPrimvarsSchemaTokens->points };

    return HdRetainedContainerDataSource::New(
        HdPrimOriginSchema::GetSchemaToken(),
        GeoSceneIndex::primOriginSource(origin),
        HdPrimvarsSchema::GetSchemaToken(),
        HdPrimvarsSchema::BuildRetained(1, primvarNames, &pointsSource),
        HdMeshSchema::GetSchemaToken(),
        HdMeshSchema::Builder()
            .SetTopology(HdMeshTopologySchema::Builder()
                             .SetFaceVertexCounts(HdRetainedTypedSampledDataSource<VtIntArray>::New(counts))
                             .SetFaceVertexIndices(HdRetainedTypedSampledDataSource<VtIntArray>::New(indices))
                             .Build())
            .SetDoubleSided(HdRetainedTypedSampledDataSource<bool>::New(true))
            .Build());
}

} // namespace

TEST(GeoSceneIndexStorm, AMeshAtAPackedLevelSetDrawsAtEachInstanceCentre)
{
    if (skipWithoutGL()) {
        return;
    }
    const double xs[] = { -1.5, 0.3, 2.1 };
    std::vector<std::array<double, 3>> offsets;
    std::vector<GfVec2i> pixels;
    for (const double x : xs) {
        offsets.push_back({ x, 0.4, 0. });
        pixels.push_back(StormView::pixelOf(GfVec3d(x, 0.4, 0.)));
    }
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    GeoUsdConvertOptions options;
    options.volumeDirectory = dir.path().toStdString();
    const std::shared_ptr<GeoUsdConvert> levelSets = std::make_shared<GeoUsdConvert>(GeoSceneIndexFixtures::makeVolumeCopies(GeoSceneIndexFixtures::levelSetSphere(0.5f), offsets), options);
    SdfPath volume;
    for (std::size_t partition = 0; partition < levelSets->partitionCount(); ++partition) {
        for (const std::shared_ptr<const GeoUsdConvert>& prototype : levelSets->partitionPrototypes(partition)) {
            for (std::size_t inner = 0; inner < prototype->partitionCount(); ++inner) {
                if (prototype->partitionKind(inner) == eGeoUsdPrimVolume) {
                    volume = prototype->partitionPath(inner);
                }
            }
        }
    }
    ASSERT_FALSE(volume.IsEmpty());

    const GeoSceneIndexRefPtr geometry = GeoSceneIndex::New();
    StormView view(geometry);
    ASSERT_TRUE(view.error().empty()) << view.error();
    const std::vector<GfVec4f> empty = view.coloursAt(pixels);
    ASSERT_TRUE(view.error().empty()) << view.error();
    geometry->update(levelSets);
    // The one mesh the viewer meshes the prototype's grid into, at the volume's path; the geometry
    // prim there places it once per instance.
    geometry->overlay()->AddPrims({ HdRetainedSceneIndex::AddedPrimEntry { geometry->indexPath(volume), HdPrimTypeTokens->mesh, cubeMeshSource(0.4f, volume) } });
    const std::vector<GfVec4f> drawn = view.coloursAt(pixels);
    ASSERT_TRUE(view.error().empty()) << view.error();
    ASSERT_EQ(drawn.size(), pixels.size());
    ASSERT_EQ(empty.size(), pixels.size());
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        float difference = 0.f;
        for (int c = 0; c < 4; ++c) {
            difference = std::max(difference, std::abs(drawn[i][c] - empty[i][c]));
        }
        EXPECT_GT(difference, 0.01f) << "instance " << i << " at pixel " << pixels[i] << ": empty " << empty[i] << ", with the meshes " << drawn[i];
    }
    geometry->overlay()->RemovePrims({ HdSceneIndexObserver::RemovedPrimEntry(geometry->indexPath(volume)) });
}

TEST(GeoSceneIndexStorm, ALevelSetTurnedFogDrawsWhenItsMeshLeavesBeforeTheAdd)
{
    if (skipWithoutGL()) {
        return;
    }
    std::vector<GeoVDBGridBaseConstPtr> grids;
    std::string error;
    ASSERT_TRUE(geoReadVDBFile(NATRON_TESTS_FIXTURES_DIR "/m417-fog-sphere.vdb", "*", &grids, &error)) << error;
    ASSERT_EQ(grids.size(), 1u);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    GeoUsdConvertOptions options;
    options.volumeDirectory = dir.path().toStdString();
    const std::shared_ptr<GeoUsdConvert> levelSet = std::make_shared<GeoUsdConvert>(GeoSceneIndexFixtures::makeVolume({ { GeoSceneIndexFixtures::levelSetSphere(0.5f), "surface" } }), options);
    const std::shared_ptr<GeoUsdConvert> fog = std::make_shared<GeoUsdConvert>(GeoSceneIndexFixtures::makeVolume({ { grids.front(), "density" } }), options);
    SdfPath volume;
    for (std::size_t partition = 0; partition < levelSet->partitionCount(); ++partition) {
        if (levelSet->partitionKind(partition) == eGeoUsdPrimVolume) {
            volume = levelSet->partitionPath(partition);
        }
    }
    ASSERT_FALSE(volume.IsEmpty());

    const GeoSceneIndexRefPtr geometry = GeoSceneIndex::New();
    StormView view(geometry);
    ASSERT_TRUE(view.error().empty()) << view.error();
    const GfVec4f empty = view.centreColour();
    ASSERT_TRUE(view.error().empty()) << view.error();
    geometry->update(levelSet);
    const SdfPath path = geometry->indexPath(volume);
    // The viewer draws a level set as the mesh it meshes the grid into, at the volume's path. The
    // view's centre ray crosses (0.3, 0.4) on the sphere's silhouette, so the cube must be at least
    // half size 0.5 to cover it.
    geometry->overlay()->AddPrims({ HdRetainedSceneIndex::AddedPrimEntry { path, HdPrimTypeTokens->mesh, cubeMeshSource(0.5f, volume) } });
    const GfVec4f surface = view.centreColour();
    ASSERT_TRUE(view.error().empty()) << view.error();
    float surfaceDifference = 0.f;
    for (int c = 0; c < 4; ++c) {
        surfaceDifference = std::max(surfaceDifference, std::abs(surface[c] - empty[c]));
    }
    ASSERT_GT(surfaceDifference, 0.01f) << "empty " << empty << ", with the level set's mesh " << surface;

    // Turned into fog at the same path, the volume is served once the mesh has left. GeoDisplay's
    // own callback, which this stands in for, is exercised by GeoDisplayMarkers_Test.
    bool meshLeft = false;
    geometry->update(fog, [&](const HdSceneIndexObserver::AddedPrimEntries& added) {
        for (const HdSceneIndexObserver::AddedPrimEntry& entry : added) {
            if (entry.primPath == path) {
                geometry->overlay()->RemovePrims({ HdSceneIndexObserver::RemovedPrimEntry(path) });
                meshLeft = true;
            }
        }
    });
    ASSERT_TRUE(meshLeft);
    ASSERT_EQ(geometry->GetPrim(path).primType, HdPrimTypeTokens->volume);
    const GfVec4f drawn = view.centreColour();
    ASSERT_TRUE(view.error().empty()) << view.error();
    float difference = 0.f;
    for (int c = 0; c < 4; ++c) {
        difference = std::max(difference, std::abs(drawn[c] - empty[c]));
    }
    EXPECT_GT(difference, 0.01f) << "empty " << empty << ", with the fog volume " << drawn;
    EXPECT_NE(drawn, surface) << "the level set's mesh is still drawn";
}

namespace {

// The normals a test steps through, each at its own values so that a stale buffer shows.
enum NormalsClassEnum {
    eNormalsFaceVarying,
    eNormalsVertex,
    eNormalsUniform,
    eNormalsAbsent,
};

const NormalsClassEnum kNormalsSteps[] = { eNormalsFaceVarying, eNormalsVertex, eNormalsUniform, eNormalsAbsent, eNormalsFaceVarying, eNormalsUniform, eNormalsVertex, eNormalsFaceVarying };

const char*
normalsClassName(NormalsClassEnum normals)
{
    switch (normals) {
    case eNormalsFaceVarying:
        return "faceVarying";
    case eNormalsVertex:
        return "vertex";
    case eNormalsUniform:
        return "uniform";
    case eNormalsAbsent:
        break;
    }

    return "absent";
}

// The normal of element i of a primvar at normals: tilted apart per corner, and per class.
GfVec3f
normalOf(NormalsClassEnum normals,
         std::size_t i)
{
    const float tilt = (normals == eNormalsFaceVarying) ? 0.6f : ((normals == eNormalsVertex) ? -0.5f : 0.3f);
    const float x = ((i % 4) < 2) ? -tilt : tilt;
    const float y = ((i % 2) == 0) ? 0.5f * tilt : -0.5f * tilt;

    return GfVec3f(x, y, 1.f).GetNormalized();
}

// Two quads side by side across the view, four points and vertices each, with N at normals.
GeoDetailConstPtr
quadsWithNormals(NormalsClassEnum normals,
                 const char* name = "N")
{
    GeoDetailBuilder b;
    GeoSceneIndexFixtures::addQuad(b, -1., -0.5, nullptr);
    GeoSceneIndexFixtures::addQuad(b, 0., -0.5, nullptr);
    if (normals != eNormalsAbsent) {
        const GeoAttribClassEnum cls = (normals == eNormalsFaceVarying) ? eGeoAttribClassVertex : ((normals == eNormalsVertex) ? eGeoAttribClassPoint : eGeoAttribClassPrimitive);
        GeoAttribute& n = GeoSceneIndexFixtures::addFloatAttribute(b, cls, name, 3, eGeoTypeInfoNormal);
        const std::size_t count = (normals == eNormalsUniform) ? 2 : 8;
        for (std::size_t i = 0; i < count; ++i) {
            const GfVec3f v = normalOf(normals, i);
            const float tuple[3] = { v[0], v[1], v[2] };
            n.setTuple<float>(i, std::span<const float>(tuple, 3));
        }
    }

    return GeoSceneIndexFixtures::finish(b);
}

// The quads of quadsWithNormals() as a mesh at /Quads on stage, normals as given.
void
authorQuads(const UsdStageRefPtr& stage,
            NormalsClassEnum normals)
{
    UsdGeomMesh mesh = UsdGeomMesh::Define(stage, SdfPath("/Quads"));
    mesh.CreatePointsAttr().Set(VtVec3fArray { GfVec3f(-1.f, -0.5f, 0.f), GfVec3f(0.f, -0.5f, 0.f), GfVec3f(0.f, 0.5f, 0.f), GfVec3f(-1.f, 0.5f, 0.f),
                                               GfVec3f(0.f, -0.5f, 0.f), GfVec3f(1.f, -0.5f, 0.f), GfVec3f(1.f, 0.5f, 0.f), GfVec3f(0.f, 0.5f, 0.f) });
    mesh.CreateFaceVertexCountsAttr().Set(VtIntArray { 4, 4 });
    mesh.CreateFaceVertexIndicesAttr().Set(VtIntArray { 0, 1, 2, 3, 4, 5, 6, 7 });
    mesh.CreateSubdivisionSchemeAttr().Set(UsdGeomTokens->none);
    if (normals == eNormalsAbsent) {
        mesh.GetPrim().RemoveProperty(UsdGeomTokens->normals);

        return;
    }
    const std::size_t count = (normals == eNormalsUniform) ? 2 : 8;
    VtVec3fArray values(count);
    for (std::size_t i = 0; i < count; ++i) {
        values[i] = normalOf(normals, i);
    }
    mesh.CreateNormalsAttr().Set(values);
    mesh.SetNormalsInterpolation((normals == eNormalsFaceVarying) ? UsdGeomTokens->faceVarying : ((normals == eNormalsVertex) ? UsdGeomTokens->vertex : UsdGeomTokens->uniform));
}

// Every pixel of one frame of view, rows from the bottom.
std::vector<GfVec4f>
frameOf(StormView& view)
{
    std::vector<GfVec2i> pixels;
    pixels.reserve(std::size_t(kSize) * std::size_t(kSize));
    for (int y = 0; y < kSize; ++y) {
        for (int x = 0; x < kSize; ++x) {
            pixels.push_back(GfVec2i(x, y));
        }
    }

    return view.coloursAt(pixels);
}

// The largest difference of a channel between two frames, and how many of their pixels are lit.
float
largestDifference(const std::vector<GfVec4f>& a,
                  const std::vector<GfVec4f>& b)
{
    if (a.size() != b.size()) {
        return 1.f;
    }
    float difference = 0.f;
    for (std::size_t i = 0; i < a.size(); ++i) {
        for (int c = 0; c < 4; ++c) {
            difference = std::max(difference, std::abs(a[i][c] - b[i][c]));
        }
    }

    return difference;
}

std::size_t
litPixels(const std::vector<GfVec4f>& frame)
{
    return std::size_t(std::count_if(frame.begin(), frame.end(), [](const GfVec4f& c) { return c[3] > 0.5f; }));
}

const float kSameFrame = 2.f / 255.f;

} // namespace

// Storm skips the buffers of an interpolation left with no sources unless a primvar dirty is
// set, so normals that change class with their values alone dirtied would keep the old ones
// bound: each frame must match the one an engine made afresh for the same geometry draws.
TEST(GeoSceneIndexStorm, NormalsChangingClassDrawAsOnAFreshEngine)
{
    if (skipWithoutGL()) {
        return;
    }
    StormPrimvarClassFilter::registerForStorm();
    std::vector<std::vector<GfVec4f>> drawn;
    {
        const GeoSceneIndexRefPtr geometry = GeoSceneIndex::New();
        geometry->update(std::make_shared<GeoUsdConvert>(quadsWithNormals(kNormalsSteps[0]), GeoUsdConvertOptions()));
        StormView view(geometry);
        ASSERT_TRUE(view.error().empty()) << view.error();
        view.setHeadlight();
        for (NormalsClassEnum normals : kNormalsSteps) {
            geometry->update(std::make_shared<GeoUsdConvert>(quadsWithNormals(normals), GeoUsdConvertOptions()));
            drawn.push_back(frameOf(view));
            ASSERT_TRUE(view.error().empty()) << view.error();
        }
    }
    for (std::size_t step = 0; step < drawn.size(); ++step) {
        const NormalsClassEnum normals = kNormalsSteps[step];
        const GeoSceneIndexRefPtr geometry = GeoSceneIndex::New();
        geometry->update(std::make_shared<GeoUsdConvert>(quadsWithNormals(normals), GeoUsdConvertOptions()));
        StormView fresh(geometry);
        ASSERT_TRUE(fresh.error().empty()) << fresh.error();
        fresh.setHeadlight();
        const std::vector<GfVec4f> expected = frameOf(fresh);
        ASSERT_TRUE(fresh.error().empty()) << fresh.error();
        EXPECT_GT(litPixels(expected), std::size_t(0)) << normalsClassName(normals);
        EXPECT_LE(largestDifference(drawn[step], expected), kSameFrame) << "step " << step << ", normals " << normalsClassName(normals);
    }
}

TEST(GeoSceneIndexStorm, UsdNormalsChangingClassDrawAsOnAFreshEngine)
{
    if (skipWithoutGL()) {
        return;
    }
    StormPrimvarClassFilter::registerForStorm();
    std::vector<std::vector<GfVec4f>> drawn;
    {
        StormView view { GeoSceneIndexRefPtr() };
        ASSERT_TRUE(view.error().empty()) << view.error();
        view.setHeadlight();
        authorQuads(view.stage(), kNormalsSteps[0]);
        (void)frameOf(view);
        for (NormalsClassEnum normals : kNormalsSteps) {
            authorQuads(view.stage(), normals);
            drawn.push_back(frameOf(view));
            ASSERT_TRUE(view.error().empty()) << view.error();
        }
    }
    for (std::size_t step = 0; step < drawn.size(); ++step) {
        const NormalsClassEnum normals = kNormalsSteps[step];
        StormView fresh { GeoSceneIndexRefPtr() };
        ASSERT_TRUE(fresh.error().empty()) << fresh.error();
        fresh.setHeadlight();
        authorQuads(fresh.stage(), normals);
        const std::vector<GfVec4f> expected = frameOf(fresh);
        ASSERT_TRUE(fresh.error().empty()) << fresh.error();
        EXPECT_GT(litPixels(expected), std::size_t(0)) << normalsClassName(normals);
        EXPECT_LE(largestDifference(drawn[step], expected), kSameFrame) << "step " << step << ", normals " << normalsClassName(normals);
    }
}

// N renamed away leaves a mesh with no normals and another vertex primvar: Storm must stop reading
// scene normals and shade it with the ones it makes, as a fresh engine does, not draw it black.
TEST(GeoSceneIndexStorm, NormalsRenamedAwayDrawAsOnAFreshEngine)
{
    if (skipWithoutGL()) {
        return;
    }
    StormPrimvarClassFilter::registerForStorm();
    const NormalsClassEnum steps[] = { eNormalsFaceVarying, eNormalsVertex, eNormalsUniform };
    for (NormalsClassEnum before : steps) {
        const GeoDetailConstPtr renamed = quadsWithNormals(eNormalsVertex, "notNormals");
        std::vector<GfVec4f> drawn;
        {
            const GeoSceneIndexRefPtr geometry = GeoSceneIndex::New();
            geometry->update(std::make_shared<GeoUsdConvert>(quadsWithNormals(before), GeoUsdConvertOptions()));
            StormView view(geometry);
            ASSERT_TRUE(view.error().empty()) << view.error();
            view.setHeadlight();
            (void)frameOf(view);
            geometry->update(std::make_shared<GeoUsdConvert>(renamed, GeoUsdConvertOptions()));
            drawn = frameOf(view);
            ASSERT_TRUE(view.error().empty()) << view.error();
        }
        const GeoSceneIndexRefPtr geometry = GeoSceneIndex::New();
        geometry->update(std::make_shared<GeoUsdConvert>(renamed, GeoUsdConvertOptions()));
        StormView fresh(geometry);
        ASSERT_TRUE(fresh.error().empty()) << fresh.error();
        fresh.setHeadlight();
        const std::vector<GfVec4f> expected = frameOf(fresh);
        ASSERT_TRUE(fresh.error().empty()) << fresh.error();
        EXPECT_GT(litPixels(expected), std::size_t(0)) << "renamed from " << normalsClassName(before);
        EXPECT_LE(largestDifference(drawn, expected), kSameFrame) << "renamed from " << normalsClassName(before);
    }
}
