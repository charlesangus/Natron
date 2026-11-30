// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <cstdint>
#include <filesystem>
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
