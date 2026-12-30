// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QTemporaryDir>

#include "Engine/Nodes/Scene/MaterialBake.h"

NATRON_NAMESPACE_USING

namespace {
const int kTile = 32;
// The quad's UVs span [0.25, 0.75] of tile 1001, so texels 8 to 23 of each axis lie on it.
const int kIslandFirst = 8;
const int kIslandLast = 23;

PXR_NS::UsdStageRefPtr
makeQuadStage(float roughness)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdGeomMesh mesh = PXR_NS::UsdGeomMesh::Define(stage, PXR_NS::SdfPath("/World/Quad"));

    PXR_NS::VtVec3fArray points = { PXR_NS::GfVec3f(-1.f, -1.f, 0.f), PXR_NS::GfVec3f(1.f, -1.f, 0.f), PXR_NS::GfVec3f(1.f, 1.f, 0.f), PXR_NS::GfVec3f(-1.f, 1.f, 0.f) };
    mesh.CreatePointsAttr().Set(points);
    mesh.CreateFaceVertexCountsAttr().Set(PXR_NS::VtIntArray(1, 4));
    mesh.CreateFaceVertexIndicesAttr().Set(PXR_NS::VtIntArray({ 0, 1, 2, 3 }));
    PXR_NS::UsdGeomPrimvar st = PXR_NS::UsdGeomPrimvarsAPI(mesh.GetPrim()).CreatePrimvar(PXR_NS::TfToken("st"), PXR_NS::SdfValueTypeNames->TexCoord2fArray, PXR_NS::UsdGeomTokens->vertex);
    PXR_NS::VtVec2fArray uvs = { PXR_NS::GfVec2f(0.25f, 0.25f), PXR_NS::GfVec2f(0.75f, 0.25f), PXR_NS::GfVec2f(0.75f, 0.75f), PXR_NS::GfVec2f(0.25f, 0.75f) };
    st.Set(uvs);

    PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterial::Define(stage, PXR_NS::SdfPath("/World/Look"));
    PXR_NS::UsdShadeShader surface = PXR_NS::UsdShadeShader::Define(stage, PXR_NS::SdfPath("/World/Look/Surface"));
    surface.CreateIdAttr().Set(PXR_NS::TfToken("UsdPreviewSurface"));
    surface.CreateInput(PXR_NS::TfToken("roughness"), PXR_NS::SdfValueTypeNames->Float).Set(roughness);
    const PXR_NS::UsdShadeOutput shaded = surface.CreateOutput(PXR_NS::TfToken("surface"), PXR_NS::SdfValueTypeNames->Token);
    material.CreateSurfaceOutput().ConnectToSource(shaded);
    PXR_NS::UsdShadeMaterialBindingAPI::Apply(mesh.GetPrim()).Bind(material);

    return stage;
}

MaterialBake::TilesArgs
quadArgs(const PXR_NS::UsdStageRefPtr& stage,
         const QTemporaryDir& dir)
{
    MaterialBake::TilesArgs args;

    args.stage = stage;
    args.meshes.push_back(PXR_NS::SdfPath("/World/Quad"));
    args.size = kTile;
    args.pathPattern = dir.filePath(QString::fromUtf8("bake.<UDIM>.exr")).toStdString();

    return args;
}

std::string
pathOf(const MaterialBake::TilesArgs& args,
       const std::string& purpose)
{
    std::string path;
    std::string error;

    EXPECT_TRUE(MaterialBake::purposePath(args.pathPattern, purpose, 1001, &path, &error)) << error;

    return path;
}

std::vector<float>
readTile(const std::string& path)
{
    std::vector<float> rgba;
    bool resampled = false;
    std::string error;

    EXPECT_TRUE(MaterialBake::readBaseTile(path, kTile, &rgba, &resampled, &error)) << error;
    EXPECT_FALSE(resampled);

    return rgba;
}

float
texel(const std::vector<float>& rgba,
      int x,
      int y,
      int c)
{
    return rgba[((std::size_t)x + (std::size_t)y * kTile) * 4 + c];
}

// Writes R = x and G = y over the island, so a padded texel tells which texel it copied.
class GradientBackend
    : public MaterialBake::Backend {
public:
    virtual void addPurposes(const PXR_NS::UsdStageRefPtr& /*stage*/,
                             const PXR_NS::SdfPath& /*mesh*/,
                             PXR_NS::UsdTimeCode /*time*/,
                             std::set<std::string>* /*purposes*/) const OVERRIDE FINAL
    {
    }

    virtual bool bakeMesh(const MaterialBake::MeshArgs& args,
                          const std::vector<std::string>& purposes,
                          std::vector<std::vector<float>>* planes,
                          std::vector<std::uint8_t>* covered,
                          std::vector<std::string>* /*warnings*/,
                          std::string* /*error*/) OVERRIDE FINAL
    {
        for (int y = kIslandFirst; y <= kIslandLast; ++y) {
            for (int x = kIslandFirst; x <= kIslandLast; ++x) {
                const std::size_t i = (std::size_t)x + (std::size_t)y * (std::size_t)args.size;
                for (std::size_t p = 0; p < purposes.size(); ++p) {
                    float* out = (*planes)[p].data() + i * 4;
                    out[0] = (float)x;
                    out[1] = (float)y;
                    out[2] = 0.5f;
                    out[3] = 1.f;
                }
                (*covered)[i] = 1;
            }
        }

        return true;
    }
};

// A mesh of quads; st, when not empty, is per point.
PXR_NS::UsdGeomMesh
defineMesh(const PXR_NS::UsdStageRefPtr& stage,
           const std::string& path,
           const PXR_NS::VtVec3fArray& points,
           const PXR_NS::VtIntArray& indices,
           const PXR_NS::VtVec2fArray& st = PXR_NS::VtVec2fArray())
{
    PXR_NS::UsdGeomMesh mesh = PXR_NS::UsdGeomMesh::Define(stage, PXR_NS::SdfPath(path));

    mesh.CreatePointsAttr().Set(points);
    mesh.CreateFaceVertexCountsAttr().Set(PXR_NS::VtIntArray(indices.size() / 4, 4));
    mesh.CreateFaceVertexIndicesAttr().Set(indices);
    if (!st.empty()) {
        PXR_NS::UsdGeomPrimvarsAPI(mesh.GetPrim()).CreatePrimvar(PXR_NS::TfToken("st"), PXR_NS::SdfValueTypeNames->TexCoord2fArray, PXR_NS::UsdGeomTokens->vertex).Set(st);
    }

    return mesh;
}

// An axis-aligned rectangle at height z over [x0, x1] * [y0, y1], facing +Z unless down, with st
// spanning [0.25, 0.75] of tile 1001 when withSt is set.
PXR_NS::UsdGeomMesh
defineRectangle(const PXR_NS::UsdStageRefPtr& stage,
                const std::string& path,
                float x0,
                float y0,
                float x1,
                float y1,
                float z,
                bool down,
                bool withSt)
{
    const PXR_NS::VtVec3fArray points = { PXR_NS::GfVec3f(x0, y0, z), PXR_NS::GfVec3f(x1, y0, z), PXR_NS::GfVec3f(x1, y1, z), PXR_NS::GfVec3f(x0, y1, z) };
    const PXR_NS::VtIntArray indices = down ? PXR_NS::VtIntArray({ 0, 3, 2, 1 }) : PXR_NS::VtIntArray({ 0, 1, 2, 3 });
    const PXR_NS::VtVec2fArray st = { PXR_NS::GfVec2f(0.25f, 0.25f), PXR_NS::GfVec2f(0.75f, 0.25f), PXR_NS::GfVec2f(0.75f, 0.75f), PXR_NS::GfVec2f(0.25f, 0.75f) };

    return defineMesh(stage, path, points, indices, withSt ? st : PXR_NS::VtVec2fArray());
}

// A closed box from corner low to corner high.
void
defineBox(const PXR_NS::UsdStageRefPtr& stage,
          const std::string& path,
          const PXR_NS::GfVec3f& low,
          const PXR_NS::GfVec3f& high)
{
    PXR_NS::VtVec3fArray points;
    for (int k = 0; k < 8; ++k) {
        points.push_back(PXR_NS::GfVec3f((k & 1) ? high[0] : low[0], (k & 2) ? high[1] : low[1], (k & 4) ? high[2] : low[2]));
    }
    const PXR_NS::VtIntArray indices = { 0, 2, 3, 1, 4, 5, 7, 6, 0, 1, 5, 4, 2, 6, 7, 3, 0, 4, 6, 2, 1, 3, 7, 5 };
    (void)defineMesh(stage, path, points, indices);
}

// Binds a UsdPreviewSurface to mesh, its normal input set to normal unless that is null.
void
bindPreview(const PXR_NS::UsdStageRefPtr& stage,
            const PXR_NS::UsdGeomMesh& mesh,
            const std::string& look,
            const PXR_NS::GfVec3f* normal)
{
    PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterial::Define(stage, PXR_NS::SdfPath(look));
    PXR_NS::UsdShadeShader surface = PXR_NS::UsdShadeShader::Define(stage, PXR_NS::SdfPath(look + "/Surface"));

    surface.CreateIdAttr().Set(PXR_NS::TfToken("UsdPreviewSurface"));
    if (normal) {
        surface.CreateInput(PXR_NS::TfToken("normal"), PXR_NS::SdfValueTypeNames->Normal3f).Set(*normal);
    }
    const PXR_NS::UsdShadeOutput shaded = surface.CreateOutput(PXR_NS::TfToken("surface"), PXR_NS::SdfValueTypeNames->Token);
    material.CreateSurfaceOutput().ConnectToSource(shaded);
    PXR_NS::UsdShadeMaterialBindingAPI::Apply(mesh.GetPrim()).Bind(material);
}

// A unit sphere with columns * rows quads, u running round Z and v from the south pole up, its
// positions as its vertex normals and its st filling tile 1001.
PXR_NS::UsdGeomMesh
defineSphere(const PXR_NS::UsdStageRefPtr& stage,
             const std::string& path,
             int columns,
             int rows)
{
    PXR_NS::VtVec3fArray points;
    PXR_NS::VtVec2fArray st;
    PXR_NS::VtIntArray indices;

    for (int j = 0; j <= rows; ++j) {
        const double v = (double)j / rows;
        for (int i = 0; i <= columns; ++i) {
            const double u = (double)i / columns;
            points.push_back(PXR_NS::GfVec3f((float)(std::sin(M_PI * v) * std::cos(2. * M_PI * u)), (float)(std::sin(M_PI * v) * std::sin(2. * M_PI * u)), (float)-std::cos(M_PI * v)));
            st.push_back(PXR_NS::GfVec2f((float)u, (float)v));
        }
    }
    for (int j = 0; j < rows; ++j) {
        for (int i = 0; i < columns; ++i) {
            const int a = j * (columns + 1) + i;
            const int b = a + columns + 1;
            indices.push_back(a);
            indices.push_back(a + 1);
            indices.push_back(b + 1);
            indices.push_back(b);
        }
    }
    PXR_NS::UsdGeomMesh mesh = defineMesh(stage, path, points, indices, st);
    mesh.CreateNormalsAttr().Set(points);
    mesh.SetNormalsInterpolation(PXR_NS::UsdGeomTokens->vertex);

    return mesh;
}

// The point of the unit sphere defineSphere() lays at st.
PXR_NS::GfVec3f
spherePoint(float u,
            float v)
{
    return PXR_NS::GfVec3f((float)(std::sin(M_PI * v) * std::cos(2. * M_PI * u)), (float)(std::sin(M_PI * v) * std::sin(2. * M_PI * u)), (float)-std::cos(M_PI * v));
}

bool
bakeOne(const MaterialBake::TilesArgs& args,
        std::vector<float>* rgba,
        std::vector<std::string>* warnings)
{
    std::unique_ptr<MaterialBake::Backend> backend = MaterialBake::createPreviewSurfaceBackend();
    std::vector<MaterialBake::BakedFile> files;
    std::string error;

    if (!MaterialBake::bakeTiles(*backend, args, &files, warnings, &error)) {
        ADD_FAILURE() << error;

        return false;
    }
    EXPECT_EQ(1u, files.size());
    if (files.size() != 1) {
        return false;
    }
    *rgba = readTile(files[0].path);

    return rgba->size() == (std::size_t)kTile * kTile * 4;
}

// Texel x's ambient occlusion over the island's rows.
float
columnMean(const std::vector<float>& rgba,
           int x)
{
    float sum = 0.f;

    for (int y = kIslandFirst; y <= kIslandLast; ++y) {
        sum += texel(rgba, x, y, 0);
    }

    return sum / (kIslandLast - kIslandFirst + 1);
}

} // anonymous namespace

TEST(MaterialBake, ChosenPurposesAloneAreBaked)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::unique_ptr<MaterialBake::Backend> backend = MaterialBake::createPreviewSurfaceBackend();
    MaterialBake::TilesArgs args = quadArgs(makeQuadStage(0.3f), dir);
    args.purposes.insert("roughness");
    std::vector<MaterialBake::BakedFile> files;
    std::vector<std::string> warnings;
    std::string error;

    ASSERT_TRUE(MaterialBake::bakeTiles(*backend, args, &files, &warnings, &error)) << error;
    ASSERT_EQ(1u, files.size());
    EXPECT_EQ(std::string("roughness"), files[0].purpose);
    EXPECT_EQ(1001, files[0].udimTile);
    EXPECT_EQ(pathOf(args, "roughness"), files[0].path);
    EXPECT_FALSE(std::filesystem::exists(pathOf(args, kMaterialBakePurposeDiffuseColor)));
    const std::vector<float> rgba = readTile(files[0].path);
    ASSERT_EQ((std::size_t)kTile * kTile * 4, rgba.size());
    EXPECT_NEAR(0.3f, texel(rgba, 16, 16, 0), 1e-3f);
    EXPECT_EQ(0.f, texel(rgba, kIslandFirst - 1, 16, 3));
}

TEST(MaterialBake, NoChosenPurposesBakesDiffuseAndEveryMaterialPurpose)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::unique_ptr<MaterialBake::Backend> backend = MaterialBake::createPreviewSurfaceBackend();
    const MaterialBake::TilesArgs args = quadArgs(makeQuadStage(0.3f), dir);
    std::vector<MaterialBake::BakedFile> files;
    std::vector<std::string> warnings;
    std::string error;

    ASSERT_TRUE(MaterialBake::bakeTiles(*backend, args, &files, &warnings, &error)) << error;
    ASSERT_EQ(2u, files.size());
    EXPECT_EQ(std::string(kMaterialBakePurposeDiffuseColor), files[0].purpose);
    EXPECT_EQ(std::string("roughness"), files[1].purpose);
}

TEST(MaterialBake, AnUnknownPurposeFailsBeforeWriting)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::unique_ptr<MaterialBake::Backend> backend = MaterialBake::createPreviewSurfaceBackend();
    MaterialBake::TilesArgs args = quadArgs(makeQuadStage(0.3f), dir);
    args.purposes.insert("roughness");
    args.purposes.insert("roughnes");
    std::vector<MaterialBake::BakedFile> files;
    std::vector<std::string> warnings;
    std::string error;

    EXPECT_FALSE(MaterialBake::bakeTiles(*backend, args, &files, &warnings, &error));
    EXPECT_NE(std::string::npos, error.find("roughnes"));
    EXPECT_TRUE(files.empty());
    EXPECT_FALSE(std::filesystem::exists(pathOf(args, "roughness")));
}

TEST(MaterialBake, APurposeNoMaterialGivesLeavesNothingToBake)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::unique_ptr<MaterialBake::Backend> backend = MaterialBake::createPreviewSurfaceBackend();
    MaterialBake::TilesArgs args = quadArgs(makeQuadStage(0.3f), dir);
    args.purposes.insert("metallic");
    std::vector<MaterialBake::BakedFile> files;
    std::vector<std::string> warnings;
    std::string error;

    EXPECT_FALSE(MaterialBake::bakeTiles(*backend, args, &files, &warnings, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(files.empty());
}

TEST(MaterialBake, PaddingCopiesTheIslandEdgeOutwardsForItsWidth)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    GradientBackend backend;
    MaterialBake::TilesArgs args = quadArgs(makeQuadStage(0.3f), dir);
    args.padding = 4;
    std::vector<MaterialBake::BakedFile> files;
    std::vector<std::string> warnings;
    std::string error;

    ASSERT_TRUE(MaterialBake::bakeTiles(backend, args, &files, &warnings, &error)) << error;
    ASSERT_EQ(1u, files.size());
    const std::vector<float> rgba = readTile(files[0].path);
    ASSERT_EQ((std::size_t)kTile * kTile * 4, rgba.size());

    for (int a = kIslandFirst; a <= kIslandLast; ++a) {
        for (int ring = 1; ring <= 4; ++ring) {
            EXPECT_EQ((float)kIslandFirst, texel(rgba, kIslandFirst - ring, a, 0)) << "left " << ring << " row " << a;
            EXPECT_EQ((float)a, texel(rgba, kIslandFirst - ring, a, 1)) << "left " << ring << " row " << a;
            EXPECT_EQ((float)kIslandLast, texel(rgba, kIslandLast + ring, a, 0)) << "right " << ring << " row " << a;
            EXPECT_EQ((float)a, texel(rgba, kIslandLast + ring, a, 1)) << "right " << ring << " row " << a;
            EXPECT_EQ((float)a, texel(rgba, a, kIslandFirst - ring, 0)) << "bottom " << ring << " column " << a;
            EXPECT_EQ((float)kIslandFirst, texel(rgba, a, kIslandFirst - ring, 1)) << "bottom " << ring << " column " << a;
            EXPECT_EQ((float)a, texel(rgba, a, kIslandLast + ring, 0)) << "top " << ring << " column " << a;
            EXPECT_EQ((float)kIslandLast, texel(rgba, a, kIslandLast + ring, 1)) << "top " << ring << " column " << a;
        }
        for (int c = 0; c < 4; ++c) {
            EXPECT_EQ(0.f, texel(rgba, kIslandFirst - 5, a, c));
            EXPECT_EQ(0.f, texel(rgba, kIslandLast + 5, a, c));
            EXPECT_EQ(0.f, texel(rgba, a, kIslandFirst - 5, c));
            EXPECT_EQ(0.f, texel(rgba, a, kIslandLast + 5, c));
        }
    }
    EXPECT_EQ((float)kIslandFirst, texel(rgba, kIslandFirst - 4, kIslandFirst - 4, 0));
    EXPECT_EQ((float)kIslandFirst, texel(rgba, kIslandFirst - 4, kIslandFirst - 4, 1));
    EXPECT_EQ(0.f, texel(rgba, kIslandFirst - 5, kIslandFirst - 5, 3));
}

TEST(MaterialBake, PaddingGrowsTheMaterialsOwnCoverage)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::unique_ptr<MaterialBake::Backend> backend = MaterialBake::createPreviewSurfaceBackend();
    MaterialBake::TilesArgs args = quadArgs(makeQuadStage(0.3f), dir);
    args.purposes.insert("roughness");
    args.padding = 2;
    std::vector<MaterialBake::BakedFile> files;
    std::vector<std::string> warnings;
    std::string error;

    ASSERT_TRUE(MaterialBake::bakeTiles(*backend, args, &files, &warnings, &error)) << error;
    ASSERT_EQ(1u, files.size());
    const std::vector<float> rgba = readTile(files[0].path);
    ASSERT_EQ((std::size_t)kTile * kTile * 4, rgba.size());
    EXPECT_NEAR(0.3f, texel(rgba, kIslandFirst - 2, 16, 0), 1e-3f);
    EXPECT_EQ(1.f, texel(rgba, kIslandFirst - 2, 16, 3));
    EXPECT_EQ(0.f, texel(rgba, kIslandFirst - 3, 16, 3));
}

TEST(MaterialBake, NegativePaddingIsAnError)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    GradientBackend backend;
    MaterialBake::TilesArgs args = quadArgs(makeQuadStage(0.3f), dir);
    args.padding = -1;
    std::vector<MaterialBake::BakedFile> files;
    std::vector<std::string> warnings;
    std::string error;

    EXPECT_FALSE(MaterialBake::bakeTiles(backend, args, &files, &warnings, &error));
    EXPECT_FALSE(error.empty());
}

TEST(MaterialBake, AmbientOcclusionUnderAParallelPlaneIsTheSquaredHeightOverDistance)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    PXR_NS::UsdStageRefPtr stage = makeQuadStage(0.3f);
    (void)defineRectangle(stage, "/World/Ceiling", -5.f, -5.f, 5.f, 5.f, 1.f, true, false);
    MaterialBake::TilesArgs args = quadArgs(stage, dir);
    args.purposes.insert(kMaterialBakePurposeAmbientOcclusion);
    args.occlusionSamples = 256;
    args.occlusionDistance = 1.25;
    std::vector<float> rgba;
    std::vector<std::string> warnings;
    ASSERT_TRUE(bakeOne(args, &rgba, &warnings));

    const float expected = (1.f / 1.25f) * (1.f / 1.25f);
    const float tolerance = 2.f / std::sqrt(256.f);
    float sum = 0.f;
    for (int y = kIslandFirst; y <= kIslandLast; ++y) {
        for (int x = kIslandFirst; x <= kIslandLast; ++x) {
            EXPECT_NEAR(expected, texel(rgba, x, y, 0), tolerance) << x << " " << y;
            EXPECT_EQ(texel(rgba, x, y, 0), texel(rgba, x, y, 1));
            EXPECT_EQ(texel(rgba, x, y, 0), texel(rgba, x, y, 2));
            EXPECT_EQ(1.f, texel(rgba, x, y, 3));
            sum += texel(rgba, x, y, 0);
        }
    }
    EXPECT_NEAR(expected, sum / 256.f, 0.02f);
    EXPECT_EQ(0.f, texel(rgba, kIslandFirst - 1, 16, 3));
}

TEST(MaterialBake, AmbientOcclusionRisesAwayFromABoxAndIsOnePastTheDistance)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    const PXR_NS::UsdGeomMesh floor = defineRectangle(stage, "/World/Floor", -4.f, -0.5f, 4.f, 0.5f, 0.f, false, true);
    bindPreview(stage, floor, "/World/Look", nullptr);
    defineBox(stage, "/World/Box", PXR_NS::GfVec3f(-5.5f, -3.f, 0.f), PXR_NS::GfVec3f(-4.5f, 3.f, 1.f));
    MaterialBake::TilesArgs args;
    args.stage = stage;
    args.meshes.push_back(PXR_NS::SdfPath("/World/Floor"));
    args.size = kTile;
    args.pathPattern = dir.filePath(QString::fromUtf8("bake.<UDIM>.exr")).toStdString();
    args.purposes.insert(kMaterialBakePurposeAmbientOcclusion);
    args.occlusionSamples = 256;
    args.occlusionDistance = 3.;
    std::vector<float> rgba;
    std::vector<std::string> warnings;
    ASSERT_TRUE(bakeOne(args, &rgba, &warnings));

    // Texel x lies at (x + 0.5) / 2 - 8 along the floor; from texel 14 on the box is past the distance.
    EXPECT_LT(columnMean(rgba, 8), columnMean(rgba, 10));
    EXPECT_LT(columnMean(rgba, 10), columnMean(rgba, 12));
    EXPECT_LT(columnMean(rgba, 8), 0.9f);
    for (int y = kIslandFirst; y <= kIslandLast; ++y) {
        for (int x = 14; x <= kIslandLast; ++x) {
            EXPECT_EQ(1.f, texel(rgba, x, y, 0)) << x << " " << y;
        }
    }

    args.occlusionScope = MaterialBake::eOcclusionScopeSelf;
    ASSERT_TRUE(bakeOne(args, &rgba, &warnings));
    for (int y = kIslandFirst; y <= kIslandLast; ++y) {
        for (int x = kIslandFirst; x <= kIslandLast; ++x) {
            EXPECT_EQ(1.f, texel(rgba, x, y, 0)) << x << " " << y;
        }
    }
}

TEST(MaterialBake, AbortingAnAmbientOcclusionBakeStopsWithoutAnError)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    PXR_NS::UsdStageRefPtr stage = makeQuadStage(0.3f);
    (void)defineRectangle(stage, "/World/Ceiling", -5.f, -5.f, 5.f, 5.f, 1.f, true, false);
    MaterialBake::TilesArgs args = quadArgs(stage, dir);
    args.purposes.insert(kMaterialBakePurposeAmbientOcclusion);
    std::shared_ptr<std::atomic<int>> calls = std::make_shared<std::atomic<int>>(0);
    args.cancelled = [calls]() -> bool {
        return ++*calls > 6;
    };
    std::unique_ptr<MaterialBake::Backend> backend = MaterialBake::createPreviewSurfaceBackend();
    std::vector<MaterialBake::BakedFile> files;
    std::vector<std::string> warnings;
    std::string error = "unset";

    EXPECT_FALSE(MaterialBake::bakeTiles(*backend, args, &files, &warnings, &error));
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_TRUE(files.empty());
}

TEST(MaterialBake, ASphereWithoutANormalInputBakesAFlatTangentMapAndAWarning)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    bindPreview(stage, defineSphere(stage, "/World/Ball", 64, 32), "/World/Look", nullptr);
    MaterialBake::TilesArgs args;
    args.stage = stage;
    args.meshes.push_back(PXR_NS::SdfPath("/World/Ball"));
    args.size = kTile;
    args.pathPattern = dir.filePath(QString::fromUtf8("bake.<UDIM>.exr")).toStdString();
    args.purposes.insert(kMaterialBakePurposeNormal);
    std::vector<float> rgba;
    std::vector<std::string> warnings;
    ASSERT_TRUE(bakeOne(args, &rgba, &warnings));
    EXPECT_TRUE(std::filesystem::exists(pathOf(args, kMaterialBakePurposeNormal)));

    const bool named = std::any_of(warnings.begin(), warnings.end(), [](const std::string& warning) {
        return warning.find("/World/Ball") != std::string::npos;
    });
    EXPECT_TRUE(named);
    for (int y = 0; y < kTile; ++y) {
        for (int x = 0; x < kTile; ++x) {
            EXPECT_NEAR(0.5f, texel(rgba, x, y, 0), 1e-3f) << x << " " << y;
            EXPECT_NEAR(0.5f, texel(rgba, x, y, 1), 1e-3f) << x << " " << y;
            EXPECT_NEAR(1.f, texel(rgba, x, y, 2), 1e-3f) << x << " " << y;
        }
    }
}

TEST(MaterialBake, AConstantNormalInputRoundTripsThroughATangentMap)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    PXR_NS::UsdStageRefPtr stage = makeQuadStage(0.3f);
    PXR_NS::UsdShadeShader(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Look/Surface"))).CreateInput(PXR_NS::TfToken("normal"), PXR_NS::SdfValueTypeNames->Normal3f).Set(PXR_NS::GfVec3f(0.6f, 0.f, 0.8f));
    MaterialBake::TilesArgs args = quadArgs(stage, dir);
    args.purposes.insert(kMaterialBakePurposeNormal);
    std::vector<float> rgba;
    std::vector<std::string> warnings;
    ASSERT_TRUE(bakeOne(args, &rgba, &warnings));
    EXPECT_TRUE(warnings.empty());

    for (int y = kIslandFirst; y <= kIslandLast; ++y) {
        for (int x = kIslandFirst; x <= kIslandLast; ++x) {
            EXPECT_NEAR(0.6f, texel(rgba, x, y, 0) * 2.f - 1.f, 1e-3f) << x << " " << y;
            EXPECT_NEAR(0.f, texel(rgba, x, y, 1) * 2.f - 1.f, 1e-3f) << x << " " << y;
            EXPECT_NEAR(0.8f, texel(rgba, x, y, 2) * 2.f - 1.f, 1e-3f) << x << " " << y;
        }
    }
}

TEST(MaterialBake, AnObjectSpaceNormalMapOfAMovedSphereHoldsItsUnmovedPositions)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
    PXR_NS::UsdGeomMesh ball = defineSphere(stage, "/World/Ball", 64, 32);
    ball.AddTranslateOp().Set(PXR_NS::GfVec3d(3., -2., 1.));
    ball.AddRotateZOp().Set(90.f);
    bindPreview(stage, ball, "/World/Look", nullptr);
    MaterialBake::TilesArgs args;
    args.stage = stage;
    args.meshes.push_back(PXR_NS::SdfPath("/World/Ball"));
    args.size = kTile;
    args.pathPattern = dir.filePath(QString::fromUtf8("bake.<UDIM>.exr")).toStdString();
    args.purposes.insert(kMaterialBakePurposeNormal);
    args.normalSpace = MaterialBake::eNormalSpaceObject;
    std::vector<float> object;
    std::vector<std::string> warnings;
    ASSERT_TRUE(bakeOne(args, &object, &warnings));
    EXPECT_TRUE(std::filesystem::exists(pathOf(args, kMaterialBakePurposeObjectNormal)));

    args.normalSpace = MaterialBake::eNormalSpaceWorld;
    std::vector<float> world;
    ASSERT_TRUE(bakeOne(args, &world, &warnings));
    EXPECT_TRUE(std::filesystem::exists(pathOf(args, kMaterialBakePurposeWorldNormal)));

    // Rows by the poles narrow towards a point, where the faceted sphere strays furthest.
    for (int y = 4; y < kTile - 4; ++y) {
        for (int x = 0; x < kTile; ++x) {
            const PXR_NS::GfVec3f p = spherePoint((x + 0.5f) / kTile, (y + 0.5f) / kTile);
            for (int c = 0; c < 3; ++c) {
                EXPECT_NEAR(p[c], texel(object, x, y, c), 5e-3f) << x << " " << y << " " << c;
            }
            EXPECT_NEAR(-p[1], texel(world, x, y, 0), 5e-3f) << x << " " << y;
            EXPECT_NEAR(p[0], texel(world, x, y, 1), 5e-3f) << x << " " << y;
            EXPECT_NEAR(p[2], texel(world, x, y, 2), 5e-3f) << x << " " << y;
        }
    }
}

TEST(MaterialBake, PathFileNamesAreFileSafeAndUnique)
{
    const PXR_NS::SdfPath box("/World/Geo/Box");
    const PXR_NS::SdfPath flat("/World/Geo_Box");
    const PXR_NS::SdfPath taken("/World/Geo_Box_2");
    const std::map<PXR_NS::SdfPath, std::string> names = MaterialBake::pathFileNames({ taken, flat, box });

    ASSERT_EQ(3u, names.size());
    EXPECT_EQ(std::string("World_Geo_Box"), names.at(box));
    EXPECT_EQ(std::string("World_Geo_Box_2"), names.at(taken));
    EXPECT_EQ(std::string("World_Geo_Box_3"), names.at(flat));
}

TEST(MaterialBake, AGroupPathPatternPlacesTheGroupNameOrAddsItsFolder)
{
    EXPECT_EQ(std::string("/t/tex_World_Box.<UDIM>.exr"), MaterialBake::groupPathPattern("/t/tex_<group>.<UDIM>.exr", "World_Box", false));
    EXPECT_EQ(std::string("/t/World_Box/World_Box.<UDIM>.exr"), MaterialBake::groupPathPattern("/t/<group>/<group>.<UDIM>.exr", "World_Box", true));
    EXPECT_EQ(std::string("/t/tex.<UDIM>.exr"), MaterialBake::groupPathPattern("/t/tex.<UDIM>.exr", "World_Box", false));
    EXPECT_EQ(std::string("/t/World_Box/tex.<UDIM>.exr"), MaterialBake::groupPathPattern("/t/tex.<UDIM>.exr", "World_Box", true));
    EXPECT_EQ(std::string("World_Box/tex.<UDIM>.exr"), MaterialBake::groupPathPattern("tex.<UDIM>.exr", "World_Box", true));

    const PXR_NS::SdfPath a("/A");
    const PXR_NS::SdfPath b("/B");
    const PXR_NS::SdfPath look("/Looks/Shared");
    const std::map<PXR_NS::SdfPath, std::string> one = MaterialBake::groupPathPatterns("/t/tex.<UDIM>.exr", { { a, a } });
    EXPECT_EQ(std::string("/t/tex.<UDIM>.exr"), one.at(a));
    const std::map<PXR_NS::SdfPath, std::string> two = MaterialBake::groupPathPatterns("/t/tex.<UDIM>.exr", { { a, a }, { b, b } });
    EXPECT_EQ(std::string("/t/A/tex.<UDIM>.exr"), two.at(a));
    EXPECT_EQ(std::string("/t/B/tex.<UDIM>.exr"), two.at(b));
    const std::map<PXR_NS::SdfPath, std::string> shared = MaterialBake::groupPathPatterns("/t/<group>/tex.<UDIM>.exr", { { a, look }, { b, look } });
    EXPECT_EQ(std::string("/t/Looks_Shared/tex.<UDIM>.exr"), shared.at(a));
    EXPECT_EQ(std::string("/t/Looks_Shared/tex.<UDIM>.exr"), shared.at(b));
}

TEST(MaterialBake, AChannelTokenNamesThePurposeInsteadOfASuffix)
{
    std::string path;
    std::string error;
    ASSERT_TRUE(MaterialBake::purposePath("/t/Box/<channel>.<UDIM>.####.exr", "roughness", 1001, &path, &error)) << error;
    EXPECT_EQ(std::string("/t/Box/roughness.1001.####.exr"), path);
    ASSERT_TRUE(MaterialBake::purposePath("/t/Box/<channel>.<UDIM>.####.exr", kMaterialBakePurposeDiffuseColor, 1002, &path, &error)) << error;
    EXPECT_EQ(std::string("/t/Box/diffuseColor.1002.####.exr"), path);
    ASSERT_TRUE(MaterialBake::purposePath("/t/Box/tex.<UDIM>.####.exr", "roughness", 1001, &path, &error)) << error;
    EXPECT_EQ(std::string("/t/Box/tex_roughness.1001.####.exr"), path);
}
