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

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/Metadata/MetadataModify.h"
#include "Engine/Nodes/Scene/MaterialBake.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDBakeTextures.h"
#include "Engine/Nodes/Scene/USDLayerTexturePaint.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const int kTile = 32;

// Two quads under one material of constant inputs, one laid out over [0.25, 0.75] of tile 1001
// and the other over the same part of tile 1002.
const char* const kTwoTileScene = "#usda 1.0\n"
                                  "(\n"
                                  "    defaultPrim = \"World\"\n"
                                  "    upAxis = \"Y\"\n"
                                  ")\n"
                                  "def Xform \"World\"\n{\n"
                                  "    def Mesh \"Quads\" (\n"
                                  "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                                  "    )\n    {\n"
                                  "        int[] faceVertexCounts = [4, 4]\n"
                                  "        int[] faceVertexIndices = [0, 1, 2, 3, 4, 5, 6, 7]\n"
                                  "        point3f[] points = [(-3, -1, 0), (-1, -1, 0), (-1, 1, 0), (-3, 1, 0), "
                                  "(1, -1, 0), (3, -1, 0), (3, 1, 0), (1, 1, 0)]\n"
                                  "        texCoord2f[] primvars:st = [(0.25, 0.25), (0.75, 0.25), (0.75, 0.75), (0.25, 0.75), "
                                  "(1.25, 0.25), (1.75, 0.25), (1.75, 0.75), (1.25, 0.75)] (\n"
                                  "            interpolation = \"vertex\"\n"
                                  "        )\n"
                                  "        rel material:binding = </World/Look>\n"
                                  "    }\n"
                                  "    def Material \"Look\"\n    {\n"
                                  "        token outputs:surface.connect = </World/Look/Surface.outputs:surface>\n"
                                  "        def Shader \"Surface\"\n        {\n"
                                  "            uniform token info:id = \"UsdPreviewSurface\"\n"
                                  "            color3f inputs:diffuseColor = (0.2, 0.4, 0.6)\n"
                                  "            float inputs:roughness = 0.3\n"
                                  "            float inputs:metallic = 0.7\n"
                                  "            token outputs:surface\n"
                                  "        }\n"
                                  "    }\n"
                                  "}\n";

// Two quads, each under a material of its own constant inputs, both laid out over [0.25, 0.75]
// of tile 1001.
const char* const kTwoMeshScene = "#usda 1.0\n"
                                  "(\n"
                                  "    defaultPrim = \"World\"\n"
                                  "    upAxis = \"Y\"\n"
                                  ")\n"
                                  "def Xform \"World\"\n{\n"
                                  "    def Mesh \"Left\" (\n"
                                  "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                                  "    )\n    {\n"
                                  "        int[] faceVertexCounts = [4]\n"
                                  "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                  "        point3f[] points = [(-3, -1, 0), (-1, -1, 0), (-1, 1, 0), (-3, 1, 0)]\n"
                                  "        texCoord2f[] primvars:st = [(0.25, 0.25), (0.75, 0.25), (0.75, 0.75), (0.25, 0.75)] (\n"
                                  "            interpolation = \"vertex\"\n"
                                  "        )\n"
                                  "        rel material:binding = </World/LeftLook>\n"
                                  "    }\n"
                                  "    def Mesh \"Right\" (\n"
                                  "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                                  "    )\n    {\n"
                                  "        int[] faceVertexCounts = [4]\n"
                                  "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                  "        point3f[] points = [(1, -1, 0), (3, -1, 0), (3, 1, 0), (1, 1, 0)]\n"
                                  "        texCoord2f[] primvars:st = [(0.25, 0.25), (0.75, 0.25), (0.75, 0.75), (0.25, 0.75)] (\n"
                                  "            interpolation = \"vertex\"\n"
                                  "        )\n"
                                  "        rel material:binding = </World/RightLook>\n"
                                  "    }\n"
                                  "    def Material \"LeftLook\"\n    {\n"
                                  "        token outputs:surface.connect = </World/LeftLook/Surface.outputs:surface>\n"
                                  "        def Shader \"Surface\"\n        {\n"
                                  "            uniform token info:id = \"UsdPreviewSurface\"\n"
                                  "            color3f inputs:diffuseColor = (0.2, 0.4, 0.6)\n"
                                  "            float inputs:roughness = 0.3\n"
                                  "            token outputs:surface\n"
                                  "        }\n"
                                  "    }\n"
                                  "    def Material \"RightLook\"\n    {\n"
                                  "        token outputs:surface.connect = </World/RightLook/Surface.outputs:surface>\n"
                                  "        def Shader \"Surface\"\n        {\n"
                                  "            uniform token info:id = \"UsdPreviewSurface\"\n"
                                  "            color3f inputs:diffuseColor = (0.9, 0.1, 0.5)\n"
                                  "            float inputs:roughness = 0.8\n"
                                  "            token outputs:surface\n"
                                  "        }\n"
                                  "    }\n"
                                  "}\n";

std::vector<float>
readTile(const QString& path)
{
    std::vector<float> rgba;
    bool resampled = false;
    std::string error;

    EXPECT_TRUE(MaterialBake::readBaseTile(path.toStdString(), kTile, &rgba, &resampled, &error)) << error;
    EXPECT_FALSE(resampled);

    return rgba;
}

void
expectCentre(const QString& path,
             float r,
             float g,
             float b)
{
    ASSERT_TRUE(QFileInfo::exists(path)) << path.toStdString();
    const std::vector<float> rgba = readTile(path);
    ASSERT_EQ((std::size_t)kTile * kTile * 4, rgba.size());
    const std::size_t i = ((std::size_t)(kTile / 2) + (std::size_t)(kTile / 2) * kTile) * 4;
    EXPECT_NEAR(r, rgba[i + 0], 1e-3) << path.toStdString();
    EXPECT_NEAR(g, rgba[i + 1], 1e-3) << path.toStdString();
    EXPECT_NEAR(b, rgba[i + 2], 1e-3) << path.toStdString();
    EXPECT_NEAR(1.f, rgba[i + 3], 1e-3) << path.toStdString();
}
} // anonymous namespace

class USDBakeTexturesTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    template <typename KNOB>
    static KNOB* getKnob(const NodePtr& node,
                         const char* name)
    {
        return dynamic_cast<KNOB*>(node->getKnobByName(name).get());
    }

    static USDBakeTextures* getBaker(const NodePtr& node)
    {
        return dynamic_cast<USDBakeTextures*>(node->getEffectInstance().get());
    }

    static QString errorOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return (type == (int)eMessageTypeError) ? message : QString();
    }

    // USDRead of scene, the two-tile one by default, into a USDBakeTextures baking Diffuse Color
    // and Roughness at kTile texels, without padding, into dir.
    NodePtr createBaker(const QTemporaryDir& dir,
                        const char* scene = kTwoTileScene)
    {
        const QString scenePath = dir.filePath(QString::fromUtf8("scene.usda"));
        {
            QFile f(scenePath);
            EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(scene);
        }
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr baker = createNode(QString::fromUtf8(PLUGINID_NATRON_USDBAKETEXTURES));
        EXPECT_TRUE(reader && baker);
        if (!reader || !baker) {
            return NodePtr();
        }
        KnobFile* file = getKnob<KnobFile>(reader, kUSDReadParamFile);
        EXPECT_TRUE(file != NULL);
        if (!file) {
            return NodePtr();
        }
        file->setValue(scenePath.toStdString());
        EXPECT_TRUE(baker->connectInput(reader, 0));

        KnobOutputFile* filename = getKnob<KnobOutputFile>(baker, kUSDBakeTexturesParamFile);
        KnobInt* resolution = getKnob<KnobInt>(baker, kUSDBakeTexturesParamResolution);
        KnobInt* padding = getKnob<KnobInt>(baker, kUSDBakeTexturesParamPadding);
        KnobBool* roughness = getKnob<KnobBool>(baker, "roughness");
        EXPECT_TRUE(filename && resolution && padding && roughness);
        if (!(filename && resolution && padding && roughness)) {
            return NodePtr();
        }
        filename->setValue(dir.filePath(QString::fromUtf8("out/bake.<UDIM>.####.exr")).toStdString());
        resolution->setValue(kTile);
        padding->setValue(0);
        roughness->setValue(true);

        return baker;
    }

    // A bake runs on a render thread, and the live textures it prepares are never rendered on the
    // main thread, which the tests run on. abortInfo, when set, is the render's abort state there.
    static StatusEnum bakeOffMainThread(const NodePtr& node,
                                        int firstFrame,
                                        int lastFrame,
                                        const AbortableRenderInfoPtr& abortInfo = AbortableRenderInfoPtr())
    {
        StatusEnum status = eStatusFailed;
        std::thread renderThread([&]() {
            if (abortInfo) {
                EffectInstance::InheritedAbortScope scope(false, abortInfo, EffectInstancePtr());
                status = getBaker(node)->writeFrameRange(firstFrame, lastFrame, ViewIdx(0));
            } else {
                status = getBaker(node)->writeFrameRange(firstFrame, lastFrame, ViewIdx(0));
            }
        });
        renderThread.join();

        return status;
    }
};

TEST_F(USDBakeTexturesTest, KnobsHaveTheirNamesLabelsAndDefaults)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDBAKETEXTURES));
    ASSERT_NE(node, nullptr);

    const auto expectLabel = [&](const char* name, const char* label) {
        KnobIPtr knob = node->getKnobByName(name);
        EXPECT_NE(knob, nullptr) << name;
        if (knob) {
            EXPECT_EQ(std::string(label), knob->getLabel()) << name;
        }
    };
    const auto expectBool = [&](const char* name, const char* label, bool value) {
        expectLabel(name, label);
        KnobBool* knob = getKnob<KnobBool>(node, name);
        EXPECT_TRUE(knob != NULL) << name;
        if (knob) {
            EXPECT_EQ(value, knob->getDefaultValue(0)) << name;
        }
    };
    const auto expectInt = [&](const char* name, const char* label, int value) {
        expectLabel(name, label);
        KnobInt* knob = getKnob<KnobInt>(node, name);
        EXPECT_TRUE(knob != NULL) << name;
        if (knob) {
            EXPECT_EQ(value, knob->getDefaultValue(0)) << name;
        }
    };
    const auto expectChoice = [&](const char* name, const char* label, int value, int count) {
        expectLabel(name, label);
        KnobChoice* knob = getKnob<KnobChoice>(node, name);
        EXPECT_TRUE(knob != NULL) << name;
        if (knob) {
            EXPECT_EQ(value, knob->getDefaultValue(0)) << name;
            EXPECT_EQ(count, knob->getNumEntries()) << name;
        }
    };

    expectLabel(kUSDBakeTexturesParamFile, "Filename");
    EXPECT_TRUE(getKnob<KnobOutputFile>(node, kUSDBakeTexturesParamFile) != NULL);
    expectLabel(kUSDBakeTexturesParamPrimPattern, "Prim Pattern");
    KnobString* primPattern = getKnob<KnobString>(node, kUSDBakeTexturesParamPrimPattern);
    ASSERT_TRUE(primPattern != NULL);
    EXPECT_EQ(std::string("//*"), primPattern->getDefaultValue(0));
    expectChoice(kUSDBakeTexturesParamBakeGrouping, "Bake Grouping", (int)USDBakeTextures::eBakeGroupingPerMesh, 2);
    expectLabel(kUSDBakeTexturesParamUvPrimvar, "UV Primvar");
    KnobString* uvPrimvar = getKnob<KnobString>(node, kUSDBakeTexturesParamUvPrimvar);
    ASSERT_TRUE(uvPrimvar != NULL);
    EXPECT_EQ(std::string("st"), uvPrimvar->getDefaultValue(0));
    expectInt(kUSDBakeTexturesParamResolution, "Resolution", 1024);
    expectInt(kUSDBakeTexturesParamPadding, "Padding", 4);

    expectBool("diffuseColor", "Diffuse Color", true);
    expectBool("emissiveColor", "Emissive Color", false);
    expectBool("specularColor", "Specular Color", false);
    expectBool("metallic", "Metallic", false);
    expectBool("roughness", "Roughness", false);
    expectBool("clearcoat", "Clearcoat", false);
    expectBool("clearcoatRoughness", "Clearcoat Roughness", false);
    expectBool("opacity", "Opacity", false);
    expectBool("occlusion", "Occlusion", false);

    // Every channel MaterialBake reads from a material has its toggle.
    std::vector<std::string> channels(1, std::string(kMaterialBakePurposeDiffuseColor));
    channels.insert(channels.end(), MaterialBake::optionalPurposes().begin(), MaterialBake::optionalPurposes().end());
    EXPECT_EQ(channels, USDBakeTextures::materialChannels());

    expectBool(kUSDBakeTexturesParamAmbientOcclusion, "Ambient Occlusion", false);
    expectInt(kUSDBakeTexturesParamOcclusionSamples, "Occlusion Samples", 64);
    expectLabel(kUSDBakeTexturesParamOcclusionDistance, "Occlusion Distance");
    KnobDouble* occlusionDistance = getKnob<KnobDouble>(node, kUSDBakeTexturesParamOcclusionDistance);
    ASSERT_TRUE(occlusionDistance != NULL);
    EXPECT_DOUBLE_EQ(10., occlusionDistance->getDefaultValue(0));
    expectChoice(kUSDBakeTexturesParamOcclusionScope, "Occlusion Scope", (int)USDBakeTextures::eOcclusionScopeScene, 2);
    expectBool(kUSDBakeTexturesParamNormal, "Normal", false);
    expectChoice(kUSDBakeTexturesParamNormalSpace, "Normal Space", (int)USDBakeTextures::eNormalSpaceTangent, 3);
    expectChoice(kUSDBakeTexturesParamFrameRange, "Frame Range", (int)USDBakeTextures::eFrameRangeProject, 2);
    expectInt(kUSDBakeTexturesParamFirstFrame, "First Frame", 0);
    expectInt(kUSDBakeTexturesParamLastFrame, "Last Frame", 0);

    const char* const all[] = {
        kUSDBakeTexturesParamFile,
        kUSDBakeTexturesParamPrimPattern,
        kUSDBakeTexturesParamBakeGrouping,
        kUSDBakeTexturesParamUvPrimvar,
        kUSDBakeTexturesParamResolution,
        kUSDBakeTexturesParamPadding,
        "diffuseColor",
        "emissiveColor",
        "specularColor",
        "metallic",
        "roughness",
        "clearcoat",
        "clearcoatRoughness",
        "opacity",
        "occlusion",
        kUSDBakeTexturesParamAmbientOcclusion,
        kUSDBakeTexturesParamOcclusionSamples,
        kUSDBakeTexturesParamOcclusionDistance,
        kUSDBakeTexturesParamOcclusionScope,
        kUSDBakeTexturesParamNormal,
        kUSDBakeTexturesParamNormalSpace,
        kUSDBakeTexturesParamFrameRange,
        kUSDBakeTexturesParamFirstFrame,
        kUSDBakeTexturesParamLastFrame,
    };
    for (const char* name : all) {
        KnobIPtr knob = node->getKnobByName(name);
        ASSERT_NE(knob, nullptr) << name;
        EXPECT_FALSE(knob->getHintToolTip().empty()) << name;
    }

    EXPECT_TRUE(getBaker(node)->writesFrameRangeAtOnce());
    EXPECT_TRUE(node->getEffectInstance()->isWriter());
}

// Each chosen channel gets one file per tile and frame, with the material's constant value, and
// a channel left off gets none.
TEST_F(USDBakeTexturesTest, BakesEachChosenChannelPerTileAndFrame)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr baker = createBaker(dir);
    ASSERT_NE(baker, nullptr);

    ASSERT_EQ(eStatusOK, bakeOffMainThread(baker, 1, 2)) << errorOf(baker).toStdString();
    EXPECT_TRUE(errorOf(baker).isEmpty()) << errorOf(baker).toStdString();

    const QDir out(dir.filePath(QString::fromUtf8("out")));
    for (const char* frame : { "0001", "0002" }) {
        for (const char* tile : { "1001", "1002" }) {
            const QString suffix = QString::fromUtf8(".%1.%2.exr").arg(QString::fromUtf8(tile)).arg(QString::fromUtf8(frame));
            expectCentre(out.filePath(QString::fromUtf8("bake") + suffix), 0.2f, 0.4f, 0.6f);
            expectCentre(out.filePath(QString::fromUtf8("bake_roughness") + suffix), 0.3f, 0.3f, 0.3f);
            EXPECT_FALSE(QFileInfo::exists(out.filePath(QString::fromUtf8("bake_metallic") + suffix)));
        }
    }
    EXPECT_FALSE(QFileInfo::exists(out.filePath(QString::fromUtf8("bake.1003.0001.exr"))));
    EXPECT_EQ(8, (int)out.entryList(QStringList() << QString::fromUtf8("*.exr"), QDir::Files).size());
}

// Meshes laid out over the same tile bake files of their own, in a folder named after each mesh
// whether Filename places <group> or not, each with its own material's values.
TEST_F(USDBakeTexturesTest, EachMeshBakesItsOwnFileSet)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr baker = createBaker(dir, kTwoMeshScene);
    ASSERT_NE(baker, nullptr);
    KnobOutputFile* filename = getKnob<KnobOutputFile>(baker, kUSDBakeTexturesParamFile);
    ASSERT_TRUE(filename != NULL);

    const char* const patterns[] = { "added/bake.<UDIM>.####.exr", "placed/<group>/<channel>.<UDIM>.####.exr" };
    const char* const diffuse[] = { "bake", "diffuseColor" };
    const char* const roughness[] = { "bake_roughness", "roughness" };
    for (int p = 0; p < 2; ++p) {
        filename->setValue(dir.filePath(QString::fromUtf8(patterns[p])).toStdString());
        ASSERT_EQ(eStatusOK, bakeOffMainThread(baker, 1, 1)) << errorOf(baker).toStdString();
        EXPECT_TRUE(errorOf(baker).isEmpty()) << errorOf(baker).toStdString();

        const QDir out(dir.filePath(QString::fromUtf8(patterns[p]).section(QLatin1Char('/'), 0, 0)));
        const QDir left(out.filePath(QString::fromUtf8("World_Left")));
        const QDir right(out.filePath(QString::fromUtf8("World_Right")));
        const QString diffuseFile = QString::fromUtf8(diffuse[p]) + QString::fromUtf8(".1001.0001.exr");
        const QString roughnessFile = QString::fromUtf8(roughness[p]) + QString::fromUtf8(".1001.0001.exr");
        expectCentre(left.filePath(diffuseFile), 0.2f, 0.4f, 0.6f);
        expectCentre(left.filePath(roughnessFile), 0.3f, 0.3f, 0.3f);
        expectCentre(right.filePath(diffuseFile), 0.9f, 0.1f, 0.5f);
        expectCentre(right.filePath(roughnessFile), 0.8f, 0.8f, 0.8f);
        EXPECT_EQ(2, (int)left.entryList(QStringList() << QString::fromUtf8("*.exr"), QDir::Files).size()) << patterns[p];
        EXPECT_EQ(2, (int)right.entryList(QStringList() << QString::fromUtf8("*.exr"), QDir::Files).size()) << patterns[p];
        EXPECT_TRUE(out.entryList(QStringList() << QString::fromUtf8("*.exr"), QDir::Files).isEmpty()) << patterns[p];
    }
}

// Per Material bakes the meshes bound to one material into one set named after the material,
// and meshes of different materials into sets of their own.
TEST_F(USDBakeTexturesTest, PerMaterialBakesTheMeshesOfAMaterialIntoOneSet)
{
    const std::string shared = QString::fromUtf8(kTwoMeshScene).replace(QString::fromUtf8("</World/RightLook>"), QString::fromUtf8("</World/LeftLook>")).toStdString();
    const char* const scenes[] = { kTwoMeshScene, shared.c_str() };
    for (int s = 0; s < 2; ++s) {
        QTemporaryDir dir;
        ASSERT_TRUE(dir.isValid());
        NodePtr baker = createBaker(dir, scenes[s]);
        ASSERT_NE(baker, nullptr);
        KnobOutputFile* filename = getKnob<KnobOutputFile>(baker, kUSDBakeTexturesParamFile);
        KnobChoice* grouping = getKnob<KnobChoice>(baker, kUSDBakeTexturesParamBakeGrouping);
        ASSERT_TRUE(filename && grouping);
        filename->setValue(dir.filePath(QString::fromUtf8("out/<group>/<channel>.<UDIM>.####.exr")).toStdString());
        grouping->setValue((int)USDBakeTextures::eBakeGroupingPerMaterial);

        ASSERT_EQ(eStatusOK, bakeOffMainThread(baker, 1, 1)) << errorOf(baker).toStdString();
        EXPECT_TRUE(errorOf(baker).isEmpty()) << errorOf(baker).toStdString();

        const QDir out(dir.filePath(QString::fromUtf8("out")));
        const QDir leftLook(out.filePath(QString::fromUtf8("World_LeftLook")));
        expectCentre(leftLook.filePath(QString::fromUtf8("diffuseColor.1001.0001.exr")), 0.2f, 0.4f, 0.6f);
        expectCentre(leftLook.filePath(QString::fromUtf8("roughness.1001.0001.exr")), 0.3f, 0.3f, 0.3f);
        QStringList expected;
        expected << QString::fromUtf8("World_LeftLook");
        if (s == 0) {
            const QDir rightLook(out.filePath(QString::fromUtf8("World_RightLook")));
            expectCentre(rightLook.filePath(QString::fromUtf8("diffuseColor.1001.0001.exr")), 0.9f, 0.1f, 0.5f);
            expectCentre(rightLook.filePath(QString::fromUtf8("roughness.1001.0001.exr")), 0.8f, 0.8f, 0.8f);
            expected << QString::fromUtf8("World_RightLook");
        }
        EXPECT_EQ(expected, out.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) << s;
    }
}

TEST_F(USDBakeTexturesTest, APathWithoutUdimOrFrameIsAnErrorBeforeBaking)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr baker = createBaker(dir);
    ASSERT_NE(baker, nullptr);
    KnobOutputFile* filename = getKnob<KnobOutputFile>(baker, kUSDBakeTexturesParamFile);
    ASSERT_TRUE(filename != NULL);

    filename->setValue(dir.filePath(QString::fromUtf8("out/bake.####.exr")).toStdString());
    EXPECT_EQ(eStatusFailed, bakeOffMainThread(baker, 1, 1));
    EXPECT_TRUE(errorOf(baker).contains(QString::fromUtf8("<UDIM>"))) << errorOf(baker).toStdString();

    filename->setValue(dir.filePath(QString::fromUtf8("out/bake.<UDIM>.exr")).toStdString());
    EXPECT_EQ(eStatusFailed, bakeOffMainThread(baker, 1, 2));
    EXPECT_FALSE(errorOf(baker).isEmpty());
    EXPECT_FALSE(QDir(dir.filePath(QString::fromUtf8("out"))).exists());
}

// An abort before the bake writes nothing; one during it stops it; neither is an error.
TEST_F(USDBakeTexturesTest, AnAbortStopsTheBakeWithoutAnError)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr baker = createBaker(dir);
    ASSERT_NE(baker, nullptr);

    AbortableRenderInfoPtr aborted = AbortableRenderInfo::create(true, 0);
    aborted->setAborted();
    EXPECT_EQ(eStatusOK, bakeOffMainThread(baker, 1, 2, aborted));
    EXPECT_TRUE(errorOf(baker).isEmpty()) << errorOf(baker).toStdString();
    const QDir out(dir.filePath(QString::fromUtf8("out")));
    EXPECT_TRUE(out.entryList(QStringList() << QString::fromUtf8("*.exr"), QDir::Files).isEmpty());

    const int lastFrame = 200;
    AbortableRenderInfoPtr running = AbortableRenderInfo::create(true, 0);
    std::atomic<bool> done(false);
    std::thread aborter([&]() {
        const QString first = out.filePath(QString::fromUtf8("bake.1001.0001.exr"));
        while (!done.load() && !QFileInfo::exists(first)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        running->setAborted();
    });
    const StatusEnum status = bakeOffMainThread(baker, 1, lastFrame, running);
    done = true;
    aborter.join();
    EXPECT_EQ(eStatusOK, status);
    EXPECT_TRUE(errorOf(baker).isEmpty()) << errorOf(baker).toStdString();
    EXPECT_TRUE(QFileInfo::exists(out.filePath(QString::fromUtf8("bake.1001.0001.exr"))));
}

// Paint that a USDLayerTexturePaint lays from a natron:// UDIM set, as a USDTexturePaint's is, bakes
// over the material on the tile it covers, and the material shows through where it has no paint.
TEST_F(USDBakeTexturesTest, LayeredUdimPaintBakesOverTheMaterial)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    NodePtr baker = createBaker(dir);
    ASSERT_NE(baker, nullptr);
    NodePtr reader = baker->getInput(0);
    ASSERT_NE(reader, nullptr);

    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr tiles = createNode(QString::fromUtf8(PLUGINID_NATRON_METADATAMODIFY));
    NodePtr layer = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLAYERTEXTUREPAINT));
    ASSERT_NE(constant, nullptr);
    ASSERT_NE(tiles, nullptr);
    ASSERT_NE(layer, nullptr);

    KnobColor* color = getKnob<KnobColor>(constant, kConstantParamColor);
    ASSERT_TRUE(color != NULL);
    const double paint[4] = { 0.5, 0., 0., 0.5 };
    for (int c = 0; c < 4; ++c) {
        color->setValue(paint[c], ViewSpec::all(), c);
    }
    ASSERT_TRUE(tiles->connectInput(constant, 0));
    getKnob<KnobChoice>(tiles, "operation1")->setValue((int)MetadataModify::eOperationSet);
    getKnob<KnobString>(tiles, "key1")->setValue(std::string(kNatronMetadataKeyUdimTiles));
    getKnob<KnobChoice>(tiles, "type1")->setValue((int)MetadataModify::eValueTypeString);
    getKnob<KnobString>(tiles, "stringValue1")->setValue(std::string("1001"));

    getKnob<KnobString>(layer, kUSDLayerTexturePaintParamPrimPattern)->setValue(std::string("/World/Quads"));
    KnobChoice* diffuseLayer = getKnob<KnobChoice>(layer, "diffuseColor" kUSDLayerTexturePaintParamLayerSuffix);
    ASSERT_TRUE(diffuseLayer != NULL);
    ASSERT_TRUE(layer->connectInput(reader, kUSDLayerTexturePaintInputScene));
    ASSERT_TRUE(layer->connectInput(tiles, kUSDLayerTexturePaintInputPaint));
    diffuseLayer->setValueFromID("rgba", 0);
    baker->disconnectInput(0);
    ASSERT_TRUE(baker->connectInput(layer, 0));

    ASSERT_EQ(eStatusOK, bakeOffMainThread(baker, 1, 1)) << errorOf(baker).toStdString();
    EXPECT_TRUE(errorOf(baker).isEmpty()) << errorOf(baker).toStdString();

    // Premultiplied paint over the diffuse colour: paint + (0.2, 0.4, 0.6) * (1 - 0.5).
    const QDir out(dir.filePath(QString::fromUtf8("out")));
    expectCentre(out.filePath(QString::fromUtf8("bake.1001.0001.exr")), 0.6f, 0.2f, 0.3f);
    expectCentre(out.filePath(QString::fromUtf8("bake.1002.0001.exr")), 0.2f, 0.4f, 0.6f);
    expectCentre(out.filePath(QString::fromUtf8("bake_roughness.1001.0001.exr")), 0.3f, 0.3f, 0.3f);
}
