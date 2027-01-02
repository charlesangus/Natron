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

#include <pxr/usd/sdf/variantSetSpec.h>
#include <pxr/usd/sdf/variantSpec.h>
#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/basisCurves.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/xformCache.h>
#include <pxr/usd/usdShade/udimUtils.h>
#include <pxr/usd/usdSkel/animation.h>

#include "Global/Macros.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "Engine/Geo/GeoOpenVDB.h"

#include "BaseTest.h"
#include "LensMapTestUtils.h"
#include "SceneTestEffect.h"
#include "UdimTilesTestEffect.h"

#include "Engine/AbortPollHook.h"
#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerCustomData.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Geometry/VDBRead.h"
#include "Engine/Nodes/Image/ExtentKnobs.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Nodes/Metadata/MetadataModify.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MaterialBake.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneLensMapBake.h"
#include "Engine/Nodes/Scene/SceneLensMaps.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneSchemas.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDCard.h"
#include "Engine/Nodes/Scene/USDConfigureLayer.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDLayerBegin.h"
#include "Engine/Nodes/Scene/USDLayerBreak.h"
#include "Engine/Nodes/Scene/USDLayerEnd.h"
#include "Engine/Nodes/Scene/USDLensDistortion.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDPreviewSurface.h"
#include "Engine/Nodes/Scene/USDProject3D.h"
#include "Engine/Nodes/Scene/USDPrune.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDReference.h"
#include "Engine/Nodes/Scene/USDSetAttribute.h"
#include "Engine/Nodes/Scene/USDVariant.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"
#include "Engine/Nodes/Scene/USDWriteFiles.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/Nodes/Scene/VdbMapStore.h"
#include "Engine/Nodes/Transform/LensModelParams.h"
#include "Engine/Nodes/Transform/LensModels.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"
#include "Tests/Scene/CyclesTestUtils.h"
#include "Tests/Scene/LiveViewerRender.h"
#include "Tests/Scene/ShaderBuilderTestUtils.h"

#include <OpenImageIO/imageio.h>

NATRON_NAMESPACE_USING

namespace {
const char* const kReferenceScene = NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda";

// An animated scene at 48 time codes per second, against the project's 24 frames per second.
const char* const kFastScene = "#usda 1.0\n"
                               "(\n"
                               "    defaultPrim = \"World\"\n"
                               "    timeCodesPerSecond = 48\n"
                               "    upAxis = \"Y\"\n"
                               ")\n"
                               "def Xform \"World\"\n{\n"
                               "    def Sphere \"Ball\"\n    {\n"
                               "        double3 xformOp:translate.timeSamples = {\n"
                               "            0: (0, 0, 0),\n"
                               "            96: (0, 4, 0),\n"
                               "        }\n"
                               "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                               "    }\n}\n";

// A Z-up centimetre file: a mesh from (0, 0, 0) to (100, 200, 300) and a camera, under an Xform.
const char* const kZUpCentimetreScene = "#usda 1.0\n"
                                        "(\n"
                                        "    defaultPrim = \"World\"\n"
                                        "    metersPerUnit = 0.01\n"
                                        "    upAxis = \"Z\"\n"
                                        ")\n"
                                        "def Xform \"World\"\n{\n"
                                        "    double3 xformOp:translate = (0, 0, 50)\n"
                                        "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                        "    def Mesh \"Box\"\n    {\n"
                                        "        point3f[] points = [(0, 0, 0), (100, 200, 300)]\n"
                                        "        int[] faceVertexCounts = [2]\n"
                                        "        int[] faceVertexIndices = [0, 1]\n"
                                        "    }\n"
                                        "    def Camera \"Cam\"\n    {\n"
                                        "        float2 clippingRange = (1, 100000)\n"
                                        "    }\n}\n";

PXR_NS::GfRange3d
worldBounds(const PXR_NS::UsdStageRefPtr& stage,
            const char* path)
{
    PXR_NS::UsdGeomBBoxCache cache(PXR_NS::UsdTimeCode::Default(), { PXR_NS::UsdGeomTokens->default_ });

    return cache.ComputeWorldBound(stage->GetPrimAtPath(PXR_NS::SdfPath(path))).ComputeAlignedRange();
}

void
expectNear(const PXR_NS::GfVec3d& expected,
           const PXR_NS::GfVec3d& actual)
{
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[i], actual[i], 1e-6) << "component " << i;
    }
}

QString
cleanAbsolute(const QString& path)
{
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

QStringList
fileNames(const QString& dir)
{
    return QDir(dir).entryList(QDir::Files | QDir::Hidden, QDir::Name);
}

// The image files in dir, without the record of the tile files the exports wrote there.
QStringList
exrNames(const QString& dir)
{
    return QDir(dir).entryList(QStringList() << QString::fromUtf8("*.exr"), QDir::Files | QDir::Hidden, QDir::Name);
}

std::map<QString, QByteArray>
fileContents(const QString& dir)
{
    std::map<QString, QByteArray> contents;

    for (const QString& name : fileNames(dir)) {
        QFile f(QDir(dir).filePath(name));
        EXPECT_TRUE(f.open(QIODevice::ReadOnly)) << name.toStdString();
        contents[name] = f.readAll();
    }

    return contents;
}

void
writeTextFile(const QString& path,
              const char* content)
{
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate)) << path.toStdString();
    f.write(content);
}
} // anonymous namespace

// The graph of a read scene and a card each placed under a prim of their own, merged and written:
//
//   USDRead ----------------> USDXformPrim /Transform1 --\
//                                                      USDMerge -> USDWrite
//   USDPreviewSurface -> Card ----> USDXformPrim /Transform2 --/
//
// Each USDXformPrim references the layer stack of its input from an anonymous layer, and the card
// so references its material's.
class USDWriteTest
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

    static void setString(const NodePtr& node,
                          const char* name,
                          const char* value)
    {
        KnobString* knob = getKnob<KnobString>(node, name);
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(std::string(value));
    }

    // The example graph reading path with frameOffset; returns its USDMerge.
    NodePtr createGraph(const std::string& path,
                        double frameOffset)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr transform1 = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
        NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
        NodePtr card = createNode(QString::fromUtf8(kTestPluginIDSceneGeometry));
        NodePtr transform2 = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
        NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
        EXPECT_TRUE(reader && transform1 && material && card && transform2 && merge);
        if (!(reader && transform1 && material && card && transform2 && merge)) {
            return NodePtr();
        }

        KnobFile* file = getKnob<KnobFile>(reader, kUSDReadParamFile);
        KnobDouble* offset = getKnob<KnobDouble>(reader, kUSDReadParamFrameOffset);
        KnobDouble* translate1 = getKnob<KnobDouble>(transform1, kSceneParamTranslate);
        KnobDouble* translate2 = getKnob<KnobDouble>(transform2, kSceneParamTranslate);
        KnobColor* diffuse = getKnob<KnobColor>(material, kUSDPreviewSurfaceParamDiffuseColor);
        EXPECT_TRUE(file && offset && translate1 && translate2 && diffuse);
        if (!(file && offset && translate1 && translate2 && diffuse)) {
            return NodePtr();
        }
        file->setValue(path);
        offset->setValue(frameOffset);
        setString(transform1, kSceneParamPrimPath, "/Transform1");
        translate1->setValue(10., ViewSpec::all(), 0);
        setString(transform2, kSceneParamPrimPath, "/Transform2");
        translate2->setValue(-10., ViewSpec::all(), 0);
        setString(card, kSceneParamPrimPath, "/Card");
        setString(material, kSceneParamPrimPath, "/Red");
        diffuse->setValue(1., ViewSpec::all(), 0);
        diffuse->setValue(0., ViewSpec::all(), 1);
        diffuse->setValue(0., ViewSpec::all(), 2);

        EXPECT_TRUE(transform1->connectInput(reader, 0));
        EXPECT_TRUE(card->connectInput(material, 0));
        EXPECT_TRUE(transform2->connectInput(card, 0));
        EXPECT_TRUE(merge->connectInput(transform1, 0));
        EXPECT_TRUE(merge->connectInput(transform2, 1));

        return merge;
    }

    NodePtr createWriter(const NodePtr& input,
                         const QString& path,
                         USDWrite::ExportModeEnum exportMode,
                         int firstFrame,
                         int lastFrame)
    {
        NodePtr writer = createNode(QString::fromUtf8(PLUGINID_NATRON_USDWRITE));
        if (!writer) {
            return writer;
        }
        EXPECT_TRUE(writer->connectInput(input, 0));
        KnobOutputFile* file = getKnob<KnobOutputFile>(writer, kUSDWriteParamFile);
        KnobChoice* exportModeKnob = getKnob<KnobChoice>(writer, kUSDWriteParamExportMode);
        KnobChoice* pathModeKnob = getKnob<KnobChoice>(writer, kUSDWriteParamPathMode);
        KnobChoice* frameRange = getKnob<KnobChoice>(writer, kUSDWriteParamFrameRange);
        KnobInt* first = getKnob<KnobInt>(writer, kUSDWriteParamFirstFrame);
        KnobInt* last = getKnob<KnobInt>(writer, kUSDWriteParamLastFrame);
        EXPECT_TRUE(file && exportModeKnob && pathModeKnob && frameRange && first && last);
        if (file && exportModeKnob && pathModeKnob && frameRange && first && last) {
            file->setValue(path.toStdString());
            exportModeKnob->setValue((int)exportMode);
            pathModeKnob->setValue((int)USDWrite::ePathModeRelative);
            frameRange->setValue((int)USDWrite::eFrameRangeManual);
            first->setValue(firstFrame);
            last->setValue(lastFrame);
        }

        return writer;
    }

    static USDWrite* getWriter(const NodePtr& node)
    {
        return dynamic_cast<USDWrite*>(node->getEffectInstance().get());
    }

    static QString messageOf(const NodePtr& node)
    {
        QString message;
        int type = 0;

        node->getPersistentMessage(&message, &type, false);

        return message;
    }

    // A write runs on a render thread, and the live textures it exports are not rendered on the
    // main thread, which the tests run on. The write is under the abort state of abortInfo when set.
    static StatusEnum writeOffMainThread(const NodePtr& node,
                                         int firstFrame,
                                         int lastFrame,
                                         const AbortableRenderInfoPtr& abortInfo = AbortableRenderInfoPtr())
    {
        StatusEnum status = eStatusFailed;
        std::thread renderThread([&]() {
            const EffectInstance::InheritedAbortScope scope(false, abortInfo, EffectInstancePtr());
            status = getWriter(node)->writeFrameRange(firstFrame, lastFrame, ViewIdx(0));
        });
        renderThread.join();

        return status;
    }

    static PXR_NS::UsdStageRefPtr composeOutput(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }

    static std::string exportStage(const PXR_NS::UsdStageRefPtr& stage)
    {
        std::string text;
        EXPECT_TRUE(stage && stage->ExportToString(&text, false));

        return text;
    }

    // The composed prim tree path's USDRead composes.
    std::string readBack(const QString& path)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        KnobFile* file = reader ? getKnob<KnobFile>(reader, kUSDReadParamFile) : NULL;
        EXPECT_TRUE(file != NULL);
        if (!file) {
            return std::string();
        }
        file->setValue(path.toStdString());

        return exportStage(composeOutput(reader));
    }
};

// Written in either mode and read back, the scene composes the prim tree it had, with the read
// file's time offset and a time code rate other than the project's carried through the
// references.
TEST_F(USDWriteTest, GraftedScenesRoundTripInBothModes)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString fastPath = tmp.path() + QString::fromUtf8("/fast.usda");
    writeTextFile(fastPath, kFastScene);

    struct Case {
        std::string path;
        double frameOffset;
        const char* name;
    };
    const Case cases[] = {
        { kReferenceScene, 3., "reference" },
        { fastPath.toStdString(), 2., "fast" },
    };
    for (const Case& c : cases) {
        NodePtr merge = createGraph(c.path, c.frameOffset);
        ASSERT_TRUE(bool(merge));
        const std::string original = exportStage(composeOutput(merge));
        ASSERT_FALSE(original.empty());
        ASSERT_NE(std::string::npos, original.find("Transform1")) << original;
        ASSERT_NE(std::string::npos, original.find("Red")) << original;

        const USDWrite::ExportModeEnum modes[] = { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened };
        for (USDWrite::ExportModeEnum mode : modes) {
            const QString path = tmp.path() + QString::fromUtf8("/%1/%2").arg(QString::fromUtf8(c.name)).arg(QString::fromUtf8(mode == USDWrite::eExportModeLayered ? "layered.usda" : "flattened.usdc"));
            NodePtr writer = createWriter(merge, path, mode, -10, 100);
            ASSERT_TRUE(writer && getWriter(writer));
            ASSERT_EQ(eStatusOK, getWriter(writer)->writeFrameRange(-10, 100, ViewIdx(0)));
            ASSERT_TRUE(QFile::exists(path));

            EXPECT_EQ(original, readBack(path)) << c.name << " mode " << (int)mode;

            // A fresh stage on the written file composes the same prims, bound as they were.
            PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
            ASSERT_TRUE(static_cast<bool>(stage));
            EXPECT_EQ(PXR_NS::TfToken("Sphere"), stage->GetPrimAtPath(PXR_NS::SdfPath("/Transform1/World/Ball")).GetTypeName());
            EXPECT_EQ(PXR_NS::TfToken("Cube"), stage->GetPrimAtPath(PXR_NS::SdfPath("/Transform2/Card")).GetTypeName());
            const PXR_NS::UsdShadeMaterial bound = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/Transform2/Card"))).ComputeBoundMaterial();
            ASSERT_TRUE(static_cast<bool>(bound));
            EXPECT_EQ(PXR_NS::SdfPath("/Transform2/Card/Red"), bound.GetPath());
        }
    }
}

// Layered mode writes the layer each reference names beside the written file and points the
// reference at it, relative to the written file: no written layer names an anonymous layer, and
// the read file stays a sublayer, referred to rather than copied.
TEST_F(USDWriteTest, LayeredWritesReferencedLayersAsSidecarsAndKeepsTheReadFile)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr merge = createGraph(kReferenceScene, 0.);
    ASSERT_TRUE(bool(merge));
    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    const QString path = outDir + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(merge, path, USDWrite::eExportModeLayered, 1, 24);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, getWriter(writer)->writeFrameRange(1, 24, ViewIdx(0)));

    // The two inputs of the USDXformPrims, and the card's material.
    const QStringList expected = QStringList() << QString::fromUtf8("scene.usda") << QString::fromUtf8("scene_layer1.usda")
                                               << QString::fromUtf8("scene_layer2.usda") << QString::fromUtf8("scene_layer3.usda");
    ASSERT_EQ(expected, fileNames(outDir));

    const QString fixture = cleanAbsolute(QString::fromUtf8(kReferenceScene));
    int fixtureSublayers = 0;
    for (const QString& name : expected) {
        PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(QDir(outDir).filePath(name).toStdString());
        ASSERT_TRUE(static_cast<bool>(layer)) << name.toStdString();
        std::string text;
        ASSERT_TRUE(layer->ExportToString(&text));
        EXPECT_EQ(std::string::npos, text.find("anon:")) << name.toStdString() << "\n"
                                                         << text;
        // Referred to, not copied.
        EXPECT_FALSE(static_cast<bool>(layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Box")))) << name.toStdString();
        EXPECT_FALSE(static_cast<bool>(layer->GetPrimAtPath(PXR_NS::SdfPath("/Transform1/World/Box")))) << name.toStdString();
        for (const std::string& subLayer : layer->GetSubLayerPaths()) {
            const QString sub = QString::fromStdString(subLayer);
            EXPECT_TRUE(QDir::isRelativePath(sub)) << subLayer;
            if (QDir::cleanPath(QDir(outDir).absoluteFilePath(sub)) == fixture) {
                ++fixtureSublayers;
            }
        }
    }
    EXPECT_EQ(1, fixtureSublayers);

    // The written file references its sidecars by relative path.
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(layer));
    const char* const grafted[] = { "/Transform1/World", "/Transform2/Card" };
    for (const char* graftedPath : grafted) {
        PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(PXR_NS::SdfPath(graftedPath));
        ASSERT_TRUE(static_cast<bool>(spec)) << graftedPath;
        EXPECT_EQ(PXR_NS::SdfSpecifierDef, spec->GetSpecifier());
        PXR_NS::SdfReferenceListOp referenceList;
        ASSERT_TRUE(layer->HasField(spec->GetPath(), PXR_NS::SdfFieldKeys->References, &referenceList)) << graftedPath;
        const std::vector<PXR_NS::SdfReference> references = referenceList.GetAppliedItems();
        ASSERT_EQ((std::size_t)1, references.size()) << graftedPath;
        const QString asset = QString::fromStdString(references[0].GetAssetPath());
        EXPECT_TRUE(asset.startsWith(QString::fromUtf8("./scene_layer"))) << references[0].GetAssetPath();
    }

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_EQ(PXR_NS::TfToken("Cube"), stage->GetPrimAtPath(PXR_NS::SdfPath("/Transform1/World/Box")).GetTypeName());
    EXPECT_EQ(PXR_NS::TfToken("Material"), stage->GetPrimAtPath(PXR_NS::SdfPath("/Transform2/Card/Red")).GetTypeName());
    const PXR_NS::GfVec3d boxAt = PXR_NS::UsdGeomXformable(stage->GetPrimAtPath(PXR_NS::SdfPath("/Transform1/World/Box")))
                                      .ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(1.))
                                      .ExtractTranslation();
    EXPECT_NEAR(10., boxAt[0], 1e-9);
}

// The sidecar names follow the scene: writing it again writes the same files, byte for byte, and
// removes sidecars an earlier write left that this one does not produce. A flattened write to the
// same name removes them all, with a warning.
TEST_F(USDWriteTest, SidecarsAreStableAndStaleOnesAreRemoved)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr merge = createGraph(kReferenceScene, 0.);
    ASSERT_TRUE(bool(merge));
    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    ASSERT_TRUE(QDir().mkpath(outDir));
    writeTextFile(outDir + QString::fromUtf8("/notes.txt"), "keep\n");
    writeTextFile(outDir + QString::fromUtf8("/scene_layer7.usda"), "#usda 1.0\n");
    const QString path = outDir + QString::fromUtf8("/scene.usda");

    NodePtr writer = createWriter(merge, path, USDWrite::eExportModeLayered, 1, 24);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, getWriter(writer)->writeFrameRange(1, 24, ViewIdx(0)));
    const QStringList expected = QStringList() << QString::fromUtf8("notes.txt") << QString::fromUtf8("scene.usda") << QString::fromUtf8("scene_layer1.usda")
                                               << QString::fromUtf8("scene_layer2.usda") << QString::fromUtf8("scene_layer3.usda");
    ASSERT_EQ(expected, fileNames(outDir));
    EXPECT_FALSE(writer->hasPersistentMessage());
    const std::map<QString, QByteArray> first = fileContents(outDir);

    ASSERT_EQ(eStatusOK, getWriter(writer)->writeFrameRange(1, 24, ViewIdx(0)));
    EXPECT_EQ(expected, fileNames(outDir));
    EXPECT_TRUE(first == fileContents(outDir));

    NodePtr again = createWriter(merge, path, USDWrite::eExportModeLayered, 1, 24);
    ASSERT_TRUE(again && getWriter(again));
    ASSERT_EQ(eStatusOK, getWriter(again)->writeFrameRange(1, 24, ViewIdx(0)));
    EXPECT_TRUE(first == fileContents(outDir));

    NodePtr flattened = createWriter(merge, path, USDWrite::eExportModeFlattened, 1, 24);
    ASSERT_TRUE(flattened && getWriter(flattened));
    ASSERT_EQ(eStatusOK, getWriter(flattened)->writeFrameRange(1, 24, ViewIdx(0)));
    EXPECT_EQ(QStringList() << QString::fromUtf8("notes.txt") << QString::fromUtf8("scene.usda"), fileNames(outDir));
    ASSERT_TRUE(flattened->hasPersistentMessage());
    QString message;
    int type = 0;
    flattened->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("scene_layer3.usda"))) << message.toStdString();

    // The flattened file stands on its own.
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(layer));
    EXPECT_TRUE(layer->GetSubLayerPaths().empty());
    EXPECT_TRUE(static_cast<bool>(layer->GetPrimAtPath(PXR_NS::SdfPath("/Transform1/World/Box"))));
    EXPECT_TRUE(static_cast<bool>(layer->GetPrimAtPath(PXR_NS::SdfPath("/Transform2/Card/Red"))));
}

// A shared material assigned and then moved with the asset under a USDXformPrim writes, in either
// mode, one material in the Materials Scope that the moved prims stay bound to, with no layer
// naming an anonymous one and, layered, every reference relative to the written file.
TEST_F(USDWriteTest, ASharedMaterialAssignmentRoundTripsInBothModes)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
    NodePtr assign = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDXFORMPRIM));
    ASSERT_TRUE(reader && material && assign && transform);
    KnobFile* file = getKnob<KnobFile>(reader, kUSDReadParamFile);
    ASSERT_TRUE(file != NULL);
    file->setValue(std::string(kReferenceScene));
    setString(material, kSceneParamPrimPath, "/Material1");
    setString(assign, kUSDAssignMaterialParamPrimPattern, "/World/Box /World/Ball");
    setString(transform, kSceneParamPrimPath, "/T1");
    ASSERT_TRUE(assign->connectInput(reader, kUSDAssignMaterialInputScene));
    ASSERT_TRUE(assign->connectInput(material, kUSDAssignMaterialInputMaterial));
    ASSERT_TRUE(transform->connectInput(assign, 0));

    const char* const boundPrims[] = { "/T1/World/Box", "/T1/World/Ball" };
    const PXR_NS::UsdStageRefPtr original = composeOutput(transform);
    ASSERT_TRUE(static_cast<bool>(original));
    for (const char* prim : boundPrims) {
        const PXR_NS::UsdShadeMaterial bound = PXR_NS::UsdShadeMaterialBindingAPI(original->GetPrimAtPath(PXR_NS::SdfPath(prim))).ComputeBoundMaterial();
        ASSERT_TRUE(static_cast<bool>(bound)) << prim;
        ASSERT_EQ(PXR_NS::SdfPath("/materials/Material1"), bound.GetPath()) << prim;
    }

    const USDWrite::ExportModeEnum modes[] = { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened };
    for (USDWrite::ExportModeEnum mode : modes) {
        const bool layered = (mode == USDWrite::eExportModeLayered);
        const QString outDir = tmp.path() + QString::fromUtf8(layered ? "/layered" : "/flattened");
        const QString path = outDir + QString::fromUtf8(layered ? "/scene.usda" : "/scene.usdc");
        NodePtr writer = createWriter(transform, path, mode, 1, 24);
        ASSERT_TRUE(writer && getWriter(writer));
        ASSERT_EQ(eStatusOK, getWriter(writer)->writeFrameRange(1, 24, ViewIdx(0)));
        ASSERT_TRUE(QFile::exists(path));

        EXPECT_EQ(exportStage(original), readBack(path)) << "mode " << (int)mode;

        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        ASSERT_TRUE(static_cast<bool>(stage));
        // Exactly one copy of the material, in the scope, and none carried along under /T1.
        int materials = 0;
        for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
            if (prim.IsA<PXR_NS::UsdShadeMaterial>()) {
                ++materials;
                EXPECT_EQ(PXR_NS::SdfPath("/materials/Material1"), prim.GetPath());
            }
        }
        EXPECT_EQ(1, materials) << "mode " << (int)mode;
        for (const char* prim : boundPrims) {
            const PXR_NS::UsdShadeMaterial bound = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath(prim))).ComputeBoundMaterial();
            ASSERT_TRUE(static_cast<bool>(bound)) << prim << " mode " << (int)mode;
            EXPECT_EQ(PXR_NS::SdfPath("/materials/Material1"), bound.GetPath()) << prim << " mode " << (int)mode;
        }

        for (const QString& name : fileNames(outDir)) {
            PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(QDir(outDir).filePath(name).toStdString());
            ASSERT_TRUE(static_cast<bool>(layer)) << name.toStdString();
            std::string text;
            ASSERT_TRUE(layer->ExportToString(&text));
            EXPECT_EQ(std::string::npos, text.find("anon:")) << name.toStdString() << "\n"
                                                             << text;
            if (!layered) {
                continue;
            }
            for (const PXR_NS::SdfPrimSpecHandle& root : layer->GetRootPrims()) {
                PXR_NS::SdfReferenceListOp referenceList;
                if (!layer->HasField(root->GetPath(), PXR_NS::SdfFieldKeys->References, &referenceList)) {
                    continue;
                }
                for (const PXR_NS::SdfReference& reference : referenceList.GetAppliedItems()) {
                    if (!reference.GetAssetPath().empty()) {
                        EXPECT_TRUE(QDir::isRelativePath(QString::fromStdString(reference.GetAssetPath()))) << reference.GetAssetPath();
                    }
                }
            }
        }
    }
}

// A read corrected to the project's metrics writes as it composes in both modes: flattened bakes
// the corrective ops in, layered keeps them over the file, which it still sublayers by relative
// path, and both carry the project's metrics. An uncorrected read keeps the file's.
TEST_F(USDWriteTest, CorrectedReadsRoundTripInBothModes)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString filePath = tmp.path() + QString::fromUtf8("/zcm.usda");
    writeTextFile(filePath, kZUpCentimetreScene);

    for (bool corrected : { true, false }) {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        ASSERT_TRUE(bool(reader));
        KnobFile* file = getKnob<KnobFile>(reader, kUSDReadParamFile);
        KnobBool* matchUpAxis = getKnob<KnobBool>(reader, kUSDReadParamMatchUpAxis);
        KnobBool* matchUnits = getKnob<KnobBool>(reader, kUSDReadParamMatchUnits);
        ASSERT_TRUE(file && matchUpAxis && matchUnits);
        file->setValue(filePath.toStdString());
        matchUpAxis->setValue(corrected);
        matchUnits->setValue(corrected);

        const std::string original = exportStage(composeOutput(reader));
        ASSERT_FALSE(original.empty());
        const PXR_NS::TfToken upAxis = corrected ? PXR_NS::UsdGeomTokens->y : PXR_NS::UsdGeomTokens->z;
        const double metersPerUnit = corrected ? 1. : 0.01;

        const USDWrite::ExportModeEnum modes[] = { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened };
        for (USDWrite::ExportModeEnum mode : modes) {
            const QString outDir = tmp.path() + QString::fromUtf8(corrected ? "/corrected" : "/uncorrected");
            const QString path = outDir + QString::fromUtf8(mode == USDWrite::eExportModeLayered ? "/layered.usda" : "/flattened.usda");
            NodePtr writer = createWriter(reader, path, mode, 1, 24);
            ASSERT_TRUE(writer && getWriter(writer));
            ASSERT_EQ(eStatusOK, getWriter(writer)->writeFrameRange(1, 24, ViewIdx(0)));
            ASSERT_TRUE(QFile::exists(path));

            EXPECT_EQ(original, readBack(path)) << "corrected " << corrected << " mode " << (int)mode;

            PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
            ASSERT_TRUE(static_cast<bool>(stage));
            EXPECT_EQ(upAxis, PXR_NS::UsdGeomGetStageUpAxis(stage));
            EXPECT_DOUBLE_EQ(metersPerUnit, PXR_NS::UsdGeomGetStageMetersPerUnit(stage));
            const PXR_NS::GfRange3d bounds = worldBounds(stage, "/World/Box");
            const PXR_NS::UsdGeomCamera camera(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Cam")));
            ASSERT_TRUE(static_cast<bool>(camera));
            PXR_NS::GfVec2f clippingRange;
            ASSERT_TRUE(camera.GetClippingRangeAttr().Get(&clippingRange));
            if (corrected) {
                // Scaled to metres, then Z-up turned Y-up: (x, y, z) becomes (x, z, -y).
                expectNear(PXR_NS::GfVec3d(0, 0.5, -2), bounds.GetMin());
                expectNear(PXR_NS::GfVec3d(1, 3.5, 0), bounds.GetMax());
                EXPECT_FLOAT_EQ(0.01f, clippingRange[0]);
                EXPECT_FLOAT_EQ(1000.f, clippingRange[1]);
            } else {
                expectNear(PXR_NS::GfVec3d(0, 0, 50), bounds.GetMin());
                expectNear(PXR_NS::GfVec3d(100, 200, 350), bounds.GetMax());
                EXPECT_FLOAT_EQ(1.f, clippingRange[0]);
            }

            PXR_NS::SdfLayerRefPtr written = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
            ASSERT_TRUE(static_cast<bool>(written));
            const PXR_NS::SdfAttributeSpecHandle rotate = written->GetAttributeAtPath(PXR_NS::SdfPath("/World.xformOp:rotateX:upAxisCorrection"));
            EXPECT_EQ(corrected, static_cast<bool>(rotate));
            if (mode == USDWrite::eExportModeLayered) {
                // The corrective opinions over the file, which is referred to, not copied.
                const std::vector<std::string> subLayers = written->GetSubLayerPaths();
                ASSERT_EQ((std::size_t)1, subLayers.size());
                EXPECT_TRUE(QDir::isRelativePath(QString::fromStdString(subLayers[0]))) << subLayers[0];
                EXPECT_EQ(cleanAbsolute(filePath), QDir::cleanPath(QDir(outDir).absoluteFilePath(QString::fromStdString(subLayers[0]))));
                EXPECT_FALSE(static_cast<bool>(written->GetAttributeAtPath(PXR_NS::SdfPath("/World/Box.points"))));
            } else {
                EXPECT_TRUE(written->GetSubLayerPaths().empty());
                EXPECT_TRUE(static_cast<bool>(written->GetAttributeAtPath(PXR_NS::SdfPath("/World/Box.points"))));
            }
        }
    }
}

// A file's renderSettingsPrimPath stage metadata reaches the composed stage through USDRead and
// the written file's root layer through USDWrite, in either mode.
TEST_F(USDWriteTest, RenderSettingsPrimPathRoundTripsInBothModes)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString filePath = tmp.path() + QString::fromUtf8("/render.usda");
    writeTextFile(filePath, "#usda 1.0\n"
                            "(\n"
                            "    renderSettingsPrimPath = \"/Render/Final\"\n"
                            ")\n"
                            "def Xform \"World\"\n{\n}\n"
                            "def Scope \"Render\"\n{\n"
                            "    def RenderSettings \"Final\"\n    {\n"
                            "        uniform int2 resolution = (320, 240)\n"
                            "    }\n}\n");

    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    ASSERT_TRUE(bool(reader));
    KnobFile* file = getKnob<KnobFile>(reader, kUSDReadParamFile);
    ASSERT_TRUE(file != NULL);
    file->setValue(filePath.toStdString());

    PXR_NS::UsdStageRefPtr composed = composeOutput(reader);
    ASSERT_TRUE(static_cast<bool>(composed));
    const PXR_NS::UsdRenderSettings active = PXR_NS::UsdRenderSettings::GetStageRenderSettings(composed);
    ASSERT_TRUE(static_cast<bool>(active));
    EXPECT_EQ(PXR_NS::SdfPath("/Render/Final"), active.GetPath());

    const USDWrite::ExportModeEnum modes[] = { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened };
    for (USDWrite::ExportModeEnum mode : modes) {
        const QString path = tmp.path() + QString::fromUtf8(mode == USDWrite::eExportModeLayered ? "/out/layered.usda" : "/out/flattened.usda");
        NodePtr writer = createWriter(reader, path, mode, 1, 1);
        ASSERT_TRUE(writer && getWriter(writer));
        ASSERT_EQ(eStatusOK, getWriter(writer)->writeFrameRange(1, 1, ViewIdx(0)));

        PXR_NS::SdfLayerRefPtr written = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
        ASSERT_TRUE(static_cast<bool>(written));
        std::string value;
        EXPECT_TRUE(written->HasField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdRenderTokens->renderSettingsPrimPath, &value)) << (int)mode;
        EXPECT_EQ(std::string("/Render/Final"), value) << (int)mode;

        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        ASSERT_TRUE(static_cast<bool>(stage));
        const PXR_NS::UsdRenderSettings reopened = PXR_NS::UsdRenderSettings::GetStageRenderSettings(stage);
        ASSERT_TRUE(static_cast<bool>(reopened)) << (int)mode;
        PXR_NS::GfVec2i resolution;
        EXPECT_TRUE(reopened.GetResolutionAttr().Get(&resolution));
        EXPECT_EQ(PXR_NS::GfVec2i(320, 240), resolution);
    }
}

namespace {
// The red of the pixel at the centre of the OpenEXR file path, or -1 when it cannot be read.
float
centreRedOf(const QString& path)
{
    std::unique_ptr<OIIO::ImageInput> in = OIIO::ImageInput::open(path.toStdString());

    if (!in) {
        return -1.f;
    }
    const OIIO::ImageSpec& spec = in->spec();
    std::vector<float> row((std::size_t)spec.width * (std::size_t)spec.nchannels);
    const bool ok = in->read_scanline(spec.height / 2, 0, OIIO::TypeDesc::FLOAT, row.data());
    in->close();

    return ok ? row[(std::size_t)(spec.width / 2) * (std::size_t)spec.nchannels] : -1.f;
}

// The pixel size of the image at path, (0, 0) when it cannot be read.
std::pair<int, int>
sizeOf(const QString& path)
{
    std::unique_ptr<OIIO::ImageInput> in = OIIO::ImageInput::open(path.toStdString());

    if (!in) {
        return std::make_pair(0, 0);
    }
    const std::pair<int, int> size(in->spec().width, in->spec().height);
    in->close();

    return size;
}
} // anonymous namespace

// A USDPreviewSurface whose Diffuse Color input is a Constant, its red 0.1, or keyed 0.1, 0.2 and 0.3 at
// frames 1 to 3 when animated.
class USDWriteLiveTextureTest
    : public USDWriteTest {
protected:
    NodePtr createMaterial(bool animated)
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
        if (!constant || !material) {
            ADD_FAILURE() << "Constant or USDPreviewSurface is not registered";

            return NodePtr();
        }
        constant->setScriptName("Constant1");
        material->setScriptName("Material1");
        KnobColor* color = getKnob<KnobColor>(constant, kConstantParamColor);
        EXPECT_TRUE(color != NULL);
        if (!color) {
            return NodePtr();
        }
        if (animated) {
            for (int frame = 1; frame <= 3; ++frame) {
                color->setValueAtTime(frame, 0.1 * frame, ViewSpec::all(), 0);
            }
        } else {
            color->setValue(0.1, ViewSpec::all(), 0);
        }
        EXPECT_TRUE(material->connectInput(constant, kUSDPreviewSurfaceInputDiffuseColor));

        return material;
    }

    // The file attribute of Material1's diffuse texture.
    static PXR_NS::UsdAttribute diffuseFileOf(const PXR_NS::UsdStageRefPtr& stage)
    {
        const PXR_NS::UsdPrim texture = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath("/Material1/diffuseColorTexture")) : PXR_NS::UsdPrim();

        EXPECT_TRUE(texture.IsValid());

        return texture ? texture.GetAttribute(PXR_NS::TfToken("inputs:file")) : PXR_NS::UsdAttribute();
    }
};

TEST_F(USDWriteLiveTextureTest, AnAnimatedLiveTextureIsExportedOneFilePerFrame)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createMaterial(true);
    ASSERT_TRUE(bool(material));
    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    const QString path = outDir + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(material, path, USDWrite::eExportModeLayered, 1, 3);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3));
    EXPECT_FALSE(writer->hasPersistentMessage());

    const QString texturesDir = outDir + QString::fromUtf8("/scene.usda_textures");
    const QStringList expected = QStringList() << QString::fromUtf8("Constant1_rgba.0001.exr") << QString::fromUtf8("Constant1_rgba.0002.exr")
                                               << QString::fromUtf8("Constant1_rgba.0003.exr");
    EXPECT_EQ(expected, fileNames(texturesDir));

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdAttribute file = diffuseFileOf(stage);
    ASSERT_TRUE(bool(file));
    std::vector<double> times;
    ASSERT_TRUE(file.GetTimeSamples(&times));
    ASSERT_EQ((std::size_t)3, times.size());
    for (int i = 0; i < 3; ++i) {
        PXR_NS::SdfAssetPath asset;
        ASSERT_TRUE(file.Get(&asset, PXR_NS::UsdTimeCode(times[i])));
        EXPECT_EQ("./scene.usda_textures/" + expected[i].toStdString(), asset.GetAssetPath());
        const QString exported = texturesDir + QLatin1Char('/') + expected[i];
        EXPECT_EQ(cleanAbsolute(exported).toStdString(), QDir::cleanPath(QString::fromStdString(asset.GetResolvedPath())).toStdString());
        // Half floats: 0.1, 0.2 and 0.3 to within their precision.
        EXPECT_NEAR(0.1 * (i + 1), centreRedOf(exported), 1e-3) << exported.toStdString();
    }
}

TEST_F(USDWriteLiveTextureTest, AWriteAbortedBetweenTwoTexturesLeavesTheEarlierExportWhole)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createMaterial(true);
    ASSERT_TRUE(bool(material));
    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    const QString texturesDir = outDir + QString::fromUtf8("/scene.usda_textures");
    NodePtr writer = createWriter(material, outDir + QString::fromUtf8("/scene.usda"), USDWrite::eExportModeLayered, 1, 3);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3)) << messageOf(writer).toStdString();
    const std::map<QString, QByteArray> scene = fileContents(outDir);
    const std::map<QString, QByteArray> textures = fileContents(texturesDir);
    ASSERT_EQ((std::size_t)3, textures.size());

    KnobColor* color = getKnob<KnobColor>(material->getEffectInstance()->getInput(0)->getNode(), kConstantParamColor);
    ASSERT_TRUE(color != NULL);
    for (int frame = 1; frame <= 3; ++frame) {
        color->setValueAtTime(frame, 0.2 * frame, ViewSpec::all(), 1);
    }
    const AbortableRenderInfoPtr abortInfo = AbortableRenderInfo::create(true, 0);
    int reached = 0;
    AbortPollHook::setForTesting([&reached, abortInfo](const char* loop) {
        if ((std::strcmp(loop, "USDWriteTextures") == 0) && (++reached == 2)) {
            abortInfo->setAborted();
        }
    });
    const StatusEnum status = writeOffMainThread(writer, 1, 3, abortInfo);
    AbortPollHook::setForTesting(AbortPollHook::Callback());
    EXPECT_EQ(eStatusFailed, status);
    EXPECT_EQ(2, reached);
    EXPECT_EQ(scene, fileContents(outDir));
    EXPECT_EQ(textures, fileContents(texturesDir));
    EXPECT_TRUE(QDir(texturesDir).entryList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty());

    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3)) << messageOf(writer).toStdString();
    EXPECT_EQ(textures.size(), fileContents(texturesDir).size());
    EXPECT_NE(textures, fileContents(texturesDir));
}

// Whichever of the textures is written first, none is replaced when one of them cannot be.
TEST_F(USDWriteLiveTextureTest, ADirectoryInTheWayOfATextureLeavesTheEarlierExportWhole)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createMaterial(true);
    ASSERT_TRUE(bool(material));
    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    const QString texturesDir = outDir + QString::fromUtf8("/scene.usda_textures");
    NodePtr writer = createWriter(material, outDir + QString::fromUtf8("/scene.usda"), USDWrite::eExportModeLayered, 1, 3);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3)) << messageOf(writer).toStdString();
    const std::map<QString, QByteArray> scene = fileContents(outDir);
    const std::map<QString, QByteArray> textures = fileContents(texturesDir);
    ASSERT_EQ((std::size_t)3, textures.size());

    KnobColor* color = getKnob<KnobColor>(material->getEffectInstance()->getInput(0)->getNode(), kConstantParamColor);
    ASSERT_TRUE(color != NULL);
    for (int frame = 1; frame <= 3; ++frame) {
        color->setValueAtTime(frame, 0.2 * frame, ViewSpec::all(), 1);
    }
    for (const std::pair<const QString, QByteArray>& blocked : textures) {
        SCOPED_TRACE(blocked.first.toStdString());
        const QString path = QDir(texturesDir).filePath(blocked.first);
        ASSERT_TRUE(QFile::remove(path));
        ASSERT_TRUE(QDir().mkdir(path));
        std::map<QString, QByteArray> others = textures;
        others.erase(blocked.first);
        EXPECT_EQ(eStatusFailed, writeOffMainThread(writer, 1, 3));
        EXPECT_TRUE(messageOf(writer).contains(blocked.first)) << messageOf(writer).toStdString();
        EXPECT_EQ(scene, fileContents(outDir));
        EXPECT_EQ(others, fileContents(texturesDir));
        ASSERT_TRUE(QDir().rmdir(path));
        QFile restored(path);
        ASSERT_TRUE(restored.open(QIODevice::WriteOnly));
        ASSERT_EQ((qint64)blocked.second.size(), restored.write(blocked.second));
    }
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3)) << messageOf(writer).toStdString();
    EXPECT_EQ(textures.size(), fileContents(texturesDir).size());
    EXPECT_NE(textures, fileContents(texturesDir));
}

// Read1's layer a_b and Read1_a's layer b would both go to Read1_a_b.exr.
TEST_F(USDWriteLiveTextureTest, TwoTexturesOfOneFileNameAreExportedToTwoFiles)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(node));
    std::string text = "#usda 1.0\ndef Material \"Mat\"\n{\n";
    LiveTextureSourceList sources;
    const float reds[] = { 0.25f, 0.75f };
    const std::pair<const char*, const char*> names[] = { { "Read1", "a_b" }, { "Read1_a", "b" } };
    for (int i = 0; i < 2; ++i) {
        LiveTextureSource source;
        source.node = node;
        source.nodeName = names[i].first;
        source.layer = names[i].second;
        source.contentHash = 1;
        const std::shared_ptr<LiveTextureBuffer> buffer = LiveTextureBuffer::create(4, 4);
        ASSERT_TRUE(buffer != nullptr);
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                float* texel = buffer->getRow(y) + 4 * x;
                texel[0] = reds[i];
                texel[1] = texel[2] = 0.f;
                texel[3] = 1.f;
            }
        }
        LiveTextureStore::instance().insert(source.getUri(1.), buffer);
        text += "    def Shader \"T" + std::to_string(i) + "\"\n    {\n        uniform token info:id = \"UsdUVTexture\"\n        asset inputs:file = @" + source.getUri(1.) + "@\n    }\n";
        sources.push_back(source);
    }
    text += "}\n";
    const PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous(".usda");
    ASSERT_TRUE(layer->ImportFromString(text));
    SceneLayerEntry entry = SceneOps::getLayers(SceneOps::appendLayer(ScenePayload(), layer, 1)).front();
    entry.liveTextures = std::make_shared<const LiveTextureSourceList>(sources);
    const ScenePayload scene = SceneOps::appendEntry(ScenePayload(), entry);

    ExportSettings settings;
    settings.outputPath = tmp.path() + QString::fromUtf8("/scene.usda");
    settings.exportMode = USDWrite::eExportModeFlattened;
    settings.view = ViewIdx(0);
    UsdExport::ExportReport report;
    bool written = false;
    std::thread worker([&]() { written = UsdExport::writeScene(scene, settings, &report); });
    worker.join();
    LiveTextureStore::instance().clear();
    ASSERT_TRUE(written) << report.error.toStdString();

    const QStringList files = fileNames(tmp.path() + QString::fromUtf8("/scene.usda_textures"));
    EXPECT_EQ(2, files.size());
    EXPECT_TRUE(files.contains(QString::fromUtf8("Read1_a_b.exr"))) << files.join(QLatin1Char(' ')).toStdString();
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(settings.outputPath.toStdString());
    ASSERT_TRUE(bool(stage));
    for (int i = 0; i < 2; ++i) {
        SCOPED_TRACE(i);
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/Mat/T" + std::to_string(i)));
        ASSERT_TRUE(prim.IsValid());
        PXR_NS::SdfAssetPath asset;
        ASSERT_TRUE(prim.GetAttribute(PXR_NS::TfToken("inputs:file")).Get(&asset));
        EXPECT_NEAR(reds[i], centreRedOf(QString::fromStdString(asset.GetResolvedPath())), 1e-3) << asset.GetAssetPath();
    }
}

TEST_F(USDWriteLiveTextureTest, AStaticLiveTextureIsExportedOnce)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createMaterial(false);
    ASSERT_TRUE(bool(material));
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(material, path, USDWrite::eExportModeFlattened, 1, 3);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3));

    const QString texturesDir = tmp.path() + QString::fromUtf8("/scene.usda_textures");
    EXPECT_EQ(QStringList() << QString::fromUtf8("Constant1_rgba.exr"), fileNames(texturesDir));
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    const PXR_NS::UsdAttribute file = diffuseFileOf(stage);
    ASSERT_TRUE(bool(file));
    EXPECT_EQ((std::size_t)0, file.GetNumTimeSamples());
    PXR_NS::SdfAssetPath asset;
    ASSERT_TRUE(file.Get(&asset));
    EXPECT_EQ(std::string("./scene.usda_textures/Constant1_rgba.exr"), asset.GetAssetPath());
    EXPECT_NEAR(0.1, centreRedOf(texturesDir + QString::fromUtf8("/Constant1_rgba.exr")), 1e-3);
}

// A USDPreviewSurface whose Diffuse Color input is a Constant declaring tiles 1001 and 1002.
class USDWriteUdimTest
    : public USDWriteLiveTextureTest {
protected:
    NodePtr createUdimMaterial()
    {
        NodePtr material = createMaterial(false);
        NodePtr modify = createNode(QString::fromUtf8(PLUGINID_NATRON_METADATAMODIFY));
        if (!material || !modify) {
            ADD_FAILURE() << "MetadataModify or USDPreviewSurface is not registered";

            return NodePtr();
        }
        NodePtr constant = material->getInput(kUSDPreviewSurfaceInputDiffuseColor);
        EXPECT_TRUE(modify->connectInput(constant, 0));
        dynamic_cast<KnobChoice*>(modify->getKnobByName("operation1").get())->setValue((int)MetadataModify::eOperationSet);
        dynamic_cast<KnobStringBase*>(modify->getKnobByName("key1").get())->setValue(std::string(kNatronMetadataKeyUdimTiles));
        dynamic_cast<KnobChoice*>(modify->getKnobByName("type1").get())->setValue((int)MetadataModify::eValueTypeString);
        dynamic_cast<KnobStringBase*>(modify->getKnobByName("stringValue1").get())->setValue(std::string("1001,1002"));
        material->disconnectInput(kUSDPreviewSurfaceInputDiffuseColor);
        EXPECT_TRUE(material->connectInput(modify, kUSDPreviewSurfaceInputDiffuseColor));

        return material;
    }

    // A USDPreviewSurface whose Diffuse Color input is a Tiles1 UdimTilesTestEffect, which declares tiles
    // 1001, 1002 and 1011 and fills each with its number less 1000 in red.
    NodePtr createTilesMaterial(UdimTilesTestEffect** effect)
    {
        registerUdimTilesTestEffectOnce();
        NodePtr tiles = createNode(QString::fromUtf8(kUdimTilesTestPluginID));
        NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
        *effect = tiles ? dynamic_cast<UdimTilesTestEffect*>(tiles->getEffectInstance().get()) : NULL;
        if (!*effect || !material) {
            ADD_FAILURE() << "The UDIM tiles test effect or USDPreviewSurface is not registered";

            return NodePtr();
        }
        tiles->setScriptName("Tiles1");
        material->setScriptName("Material1");
        EXPECT_TRUE(material->connectInput(tiles, kUSDPreviewSurfaceInputDiffuseColor));

        return material;
    }

    static QString warningOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message;
    }
};

TEST_F(USDWriteUdimTest, ATileSetIsExportedOneFilePerTileUnderAUdimPath)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createUdimMaterial();
    ASSERT_TRUE(bool(material));
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(material, path, USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));
    EXPECT_FALSE(writer->hasPersistentMessage());

    const QString texturesDir = tmp.path() + QString::fromUtf8("/scene.usda_textures");
    const QStringList written = exrNames(texturesDir);
    ASSERT_EQ(2, written.size());
    EXPECT_TRUE(written[0].endsWith(QString::fromUtf8(".udim.1001.exr"))) << written[0].toStdString();
    EXPECT_TRUE(written[1].endsWith(QString::fromUtf8(".udim.1002.exr"))) << written[1].toStdString();

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    const PXR_NS::UsdAttribute file = diffuseFileOf(stage);
    ASSERT_TRUE(bool(file));
    PXR_NS::SdfAssetPath asset;
    ASSERT_TRUE(file.Get(&asset));
    const std::string prefix = "./scene.usda_textures/";
    const std::string assetPath = asset.GetAssetPath();
    EXPECT_EQ(prefix, assetPath.substr(0, prefix.size())) << assetPath;
    EXPECT_NE(std::string::npos, assetPath.find(".udim.<UDIM>.exr")) << assetPath;
    const std::vector<PXR_NS::UsdShadeUdimUtils::ResolvedPathAndTile> resolved = PXR_NS::UsdShadeUdimUtils::ResolveUdimTilePaths(assetPath, stage->GetRootLayer());
    ASSERT_EQ((std::size_t)2, resolved.size());
    EXPECT_EQ("1001", resolved[0].second);
    EXPECT_EQ("1002", resolved[1].second);
    for (const PXR_NS::UsdShadeUdimUtils::ResolvedPathAndTile& tile : resolved) {
        EXPECT_NEAR(0.1, centreRedOf(QString::fromStdString(tile.first)), 1e-3) << tile.first;
    }
}

TEST_F(USDWriteUdimTest, EachTileFileHoldsTheRenderOfItsTile)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createUdimMaterial();
    ASSERT_TRUE(bool(material));
    KnobColor* color = getKnob<KnobColor>(material->getInput(kUSDPreviewSurfaceInputDiffuseColor)->getInput(0), kConstantParamColor);
    ASSERT_TRUE(color != NULL);
    ASSERT_NO_THROW(color->setExpression(0, "((udim.tile or 1000) - 1000) * 0.25", false, true));
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(material, path, USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));
    EXPECT_FALSE(writer->hasPersistentMessage()) << warningOf(writer).toStdString();

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    const PXR_NS::UsdAttribute file = diffuseFileOf(stage);
    ASSERT_TRUE(bool(file));
    PXR_NS::SdfAssetPath asset;
    ASSERT_TRUE(file.Get(&asset, PXR_NS::UsdTimeCode(1.)));
    const std::vector<PXR_NS::UsdShadeUdimUtils::ResolvedPathAndTile> resolved = PXR_NS::UsdShadeUdimUtils::ResolveUdimTilePaths(asset.GetAssetPath(), stage->GetRootLayer());
    ASSERT_EQ((std::size_t)2, resolved.size()) << asset.GetAssetPath();
    EXPECT_EQ("1001", resolved[0].second);
    EXPECT_EQ("1002", resolved[1].second);
    EXPECT_NEAR(0.25, centreRedOf(QString::fromStdString(resolved[0].first)), 1e-3) << resolved[0].first;
    EXPECT_NEAR(0.5, centreRedOf(QString::fromStdString(resolved[1].first)), 1e-3) << resolved[1].first;
}

TEST_F(USDWriteUdimTest, AFailedTileIsWarnedAndItsEarlierFileRemoved)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    UdimTilesTestEffect* effect = NULL;
    NodePtr material = createTilesMaterial(&effect);
    ASSERT_TRUE(material && effect);
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(material, path, USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    const QString texturesDir = tmp.path() + QString::fromUtf8("/scene.usda_textures");
    const QString failedTile = texturesDir + QString::fromUtf8("/Tiles1_rgba.udim.1002.exr");

    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));
    EXPECT_FALSE(writer->hasPersistentMessage()) << warningOf(writer).toStdString();
    ASSERT_TRUE(QFileInfo(failedTile).exists());

    // Painting the tile gives it a new version, so the second export renders it again.
    effect->setFailing(1002, true);
    effect->paint(1002);
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));
    EXPECT_EQ(QStringList() << QString::fromUtf8("Tiles1_rgba.udim.1001.exr") << QString::fromUtf8("Tiles1_rgba.udim.1011.exr"), exrNames(texturesDir));
    EXPECT_FALSE(QFileInfo(failedTile).exists());
    ASSERT_TRUE(writer->hasPersistentMessage());
    const QString warning = warningOf(writer);
    EXPECT_TRUE(warning.contains(QString::fromUtf8("UDIM tile 1002"))) << warning.toStdString();
    EXPECT_FALSE(warning.contains(QString::fromUtf8("UDIM tile 1001"))) << warning.toStdString();
}

TEST_F(USDWriteUdimTest, ATileNoLongerDeclaredLosesItsFileFromAnEarlierExport)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createUdimMaterial();
    ASSERT_TRUE(bool(material));
    NodePtr modify = material->getInput(kUSDPreviewSurfaceInputDiffuseColor);
    KnobStringBase* tiles = dynamic_cast<KnobStringBase*>(modify->getKnobByName("stringValue1").get());
    ASSERT_TRUE(tiles != NULL);
    tiles->setValue(std::string("1001,1002,1003"));
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(material, path, USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    const QString texturesDir = tmp.path() + QString::fromUtf8("/scene.usda_textures");
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));
    const QStringList first = exrNames(texturesDir);
    ASSERT_EQ(3, first.size());
    ASSERT_TRUE(first[2].endsWith(QString::fromUtf8(".udim.1003.exr"))) << first[2].toStdString();
    // Files no export wrote are the user's, even named as a tile of this very set.
    QString userTile = first[0];
    userTile.replace(QString::fromUtf8(".udim.1001.exr"), QString::fromUtf8(".udim.1004.exr"));
    for (const QString& name : { QString::fromUtf8("Other_rgba.udim.1003.exr"), userTile }) {
        QFile f(texturesDir + QLatin1Char('/') + name);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly)) << name.toStdString();
    }

    tiles->setValue(std::string("1001,1002"));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));
    EXPECT_FALSE(writer->hasPersistentMessage()) << warningOf(writer).toStdString();
    EXPECT_EQ(QStringList() << first[0] << first[1] << userTile << QString::fromUtf8("Other_rgba.udim.1003.exr"), exrNames(texturesDir));
}

TEST_F(USDWriteUdimTest, ASourceWhoseTilesChangeOverTimeIsExportedWithEachFramesTiles)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    UdimTilesTestEffect* effect = NULL;
    NodePtr material = createTilesMaterial(&effect);
    ASSERT_TRUE(material && effect);
    std::map<int, std::string> byFrame;
    byFrame[1] = "1001,1002";
    byFrame[2] = "1001,1003";
    effect->setTilesByFrame(byFrame);
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(material, path, USDWrite::eExportModeFlattened, 1, 2);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 2));
    EXPECT_FALSE(writer->hasPersistentMessage()) << warningOf(writer).toStdString();

    const QString texturesDir = tmp.path() + QString::fromUtf8("/scene.usda_textures");
    const QStringList expected = QStringList() << QString::fromUtf8("Tiles1_rgba.udim.1001.0001.exr") << QString::fromUtf8("Tiles1_rgba.udim.1001.0002.exr")
                                               << QString::fromUtf8("Tiles1_rgba.udim.1002.0001.exr") << QString::fromUtf8("Tiles1_rgba.udim.1003.0002.exr");
    EXPECT_EQ(expected, exrNames(texturesDir));

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    const PXR_NS::UsdAttribute file = diffuseFileOf(stage);
    ASSERT_TRUE(bool(file));
    const char* frameTiles[2][2] = { { "1001", "1002" }, { "1001", "1003" } };
    for (int frame = 1; frame <= 2; ++frame) {
        PXR_NS::SdfAssetPath asset;
        ASSERT_TRUE(file.Get(&asset, PXR_NS::UsdTimeCode(frame)));
        const std::vector<PXR_NS::UsdShadeUdimUtils::ResolvedPathAndTile> resolved = PXR_NS::UsdShadeUdimUtils::ResolveUdimTilePaths(asset.GetAssetPath(), stage->GetRootLayer());
        ASSERT_EQ((std::size_t)2, resolved.size()) << asset.GetAssetPath();
        for (int i = 0; i < 2; ++i) {
            EXPECT_EQ(frameTiles[frame - 1][i], resolved[i].second) << asset.GetAssetPath();
            EXPECT_NEAR(std::atoi(frameTiles[frame - 1][i]) - 1000, centreRedOf(QString::fromStdString(resolved[i].first)), 1e-3) << resolved[i].first;
        }
    }
}

TEST_F(USDWriteUdimTest, AFrameTileNoLongerDeclaredLosesItsFileFromAnEarlierExport)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    UdimTilesTestEffect* effect = NULL;
    NodePtr material = createTilesMaterial(&effect);
    ASSERT_TRUE(material && effect);
    std::map<int, std::string> byFrame;
    byFrame[1] = "1001,1002";
    byFrame[2] = "1001,1003";
    effect->setTilesByFrame(byFrame);
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(material, path, USDWrite::eExportModeFlattened, 1, 2);
    ASSERT_TRUE(writer && getWriter(writer));
    const QString texturesDir = tmp.path() + QString::fromUtf8("/scene.usda_textures");
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 2));
    ASSERT_TRUE(QFileInfo(texturesDir + QString::fromUtf8("/Tiles1_rgba.udim.1003.0002.exr")).exists());

    byFrame[2] = "1001";
    effect->setTilesByFrame(byFrame);
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 2));
    EXPECT_FALSE(writer->hasPersistentMessage()) << warningOf(writer).toStdString();
    EXPECT_EQ(QStringList() << QString::fromUtf8("Tiles1_rgba.udim.1001.0001.exr") << QString::fromUtf8("Tiles1_rgba.udim.1001.0002.exr")
                            << QString::fromUtf8("Tiles1_rgba.udim.1002.0001.exr"),
              exrNames(texturesDir));
}

TEST_F(USDWriteUdimTest, OutputsSharingAFolderKeepTheirTilesApart)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createUdimMaterial();
    ASSERT_TRUE(bool(material));
    NodePtr modify = material->getInput(kUSDPreviewSurfaceInputDiffuseColor);
    KnobStringBase* tiles = dynamic_cast<KnobStringBase*>(modify->getKnobByName("stringValue1").get());
    ASSERT_TRUE(tiles != NULL);
    NodePtr text = createWriter(material, tmp.path() + QString::fromUtf8("/scene.usda"), USDWrite::eExportModeFlattened, 1, 1);
    NodePtr binary = createWriter(material, tmp.path() + QString::fromUtf8("/scene.usdc"), USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(text && getWriter(text) && binary && getWriter(binary));
    ASSERT_EQ(eStatusOK, writeOffMainThread(text, 1, 1));
    ASSERT_EQ(eStatusOK, writeOffMainThread(binary, 1, 1));
    const QString textTextures = tmp.path() + QString::fromUtf8("/scene.usda_textures");
    const QString binaryTextures = tmp.path() + QString::fromUtf8("/scene.usdc_textures");
    const QStringList both = exrNames(textTextures);
    ASSERT_EQ(2, both.size());
    ASSERT_EQ(both, exrNames(binaryTextures));

    tiles->setValue(std::string("1001"));
    ASSERT_EQ(eStatusOK, writeOffMainThread(text, 1, 1));
    EXPECT_EQ(QStringList() << both[0], exrNames(textTextures));
    EXPECT_EQ(both, exrNames(binaryTextures));
}

TEST_F(USDWriteUdimTest, AFrameDeclaringNoTilesIsWarnedWhateverTheCurrentFrame)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    UdimTilesTestEffect* effect = NULL;
    NodePtr material = createTilesMaterial(&effect);
    ASSERT_TRUE(material && effect);
    std::map<int, std::string> byFrame;
    byFrame[1] = "1001,1002";
    byFrame[2] = std::string();
    effect->setTilesByFrame(byFrame);
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(material, path, USDWrite::eExportModeFlattened, 1, 2);
    ASSERT_TRUE(writer && getWriter(writer));
    const QString texturesDir = tmp.path() + QString::fromUtf8("/scene.usda_textures");

    std::vector<std::string> firstPaths;
    QStringList firstFiles;
    for (SequenceTime current = 1; current <= 2; ++current) {
        getApp()->getTimeLine()->seekFrame(current, false, NULL, eTimelineChangeReasonOtherSeek);
        ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 2)) << current;
        const QString warning = warningOf(writer);
        EXPECT_TRUE(warning.contains(QString::fromUtf8("frame 2"))) << current << ": " << warning.toStdString();
        EXPECT_FALSE(warning.contains(QString::fromUtf8("frame 1"))) << current << ": " << warning.toStdString();
        const QStringList files = exrNames(texturesDir);
        EXPECT_EQ(QStringList() << QString::fromUtf8("Tiles1_rgba.udim.1001.0001.exr") << QString::fromUtf8("Tiles1_rgba.udim.1002.0001.exr"), files) << current;

        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        const PXR_NS::UsdAttribute file = diffuseFileOf(stage);
        ASSERT_TRUE(bool(file)) << current;
        std::vector<std::string> paths;
        for (int frame = 1; frame <= 2; ++frame) {
            PXR_NS::SdfAssetPath asset;
            ASSERT_TRUE(file.Get(&asset, PXR_NS::UsdTimeCode(frame))) << current;
            EXPECT_NE(std::string::npos, asset.GetAssetPath().find(kLiveTextureUdimToken)) << asset.GetAssetPath();
            paths.push_back(asset.GetAssetPath());
        }
        if (current == 1) {
            firstPaths = paths;
            firstFiles = files;
        } else {
            EXPECT_EQ(firstPaths, paths);
            EXPECT_EQ(firstFiles, files);
        }
    }
}

TEST_F(USDWriteUdimTest, WithoutExportTheTileSetUriIsKeptWithAWarning)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createUdimMaterial();
    ASSERT_TRUE(bool(material));
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(material, path, USDWrite::eExportModeLayered, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    getKnob<KnobBool>(writer, kUSDWriteParamExportLiveTextures)->setValue(false);
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));

    EXPECT_FALSE(QFileInfo(tmp.path() + QString::fromUtf8("/scene.usda_textures")).exists());
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    const PXR_NS::UsdAttribute file = diffuseFileOf(stage);
    ASSERT_TRUE(bool(file));
    PXR_NS::SdfAssetPath asset;
    ASSERT_TRUE(file.Get(&asset));
    const std::string uri = asset.GetAssetPath();
    EXPECT_EQ(0u, uri.rfind(std::string(kLiveTextureScheme) + "://", 0)) << uri;
    EXPECT_NE(std::string::npos, uri.find(kLiveTextureUdimToken)) << uri;
    ASSERT_TRUE(writer->hasPersistentMessage());
    QString message;
    int type = 0;
    writer->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromStdString(uri))) << message.toStdString();
}

TEST_F(USDWriteLiveTextureTest, ATextureThatCannotBeWrittenLeavesNoUsdFile)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createMaterial(false);
    ASSERT_TRUE(bool(material));
    // A file where the textures' folder goes.
    QFile blocker(tmp.path() + QString::fromUtf8("/scene.usda_textures"));
    ASSERT_TRUE(blocker.open(QIODevice::WriteOnly));
    blocker.close();
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(material, path, USDWrite::eExportModeLayered, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));

    EXPECT_EQ(eStatusFailed, writeOffMainThread(writer, 1, 1));
    EXPECT_FALSE(QFile::exists(path));
}

TEST_F(USDWriteLiveTextureTest, AUriWhoseSourceIsGoneWarnsAsSuch)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createMaterial(false);
    ASSERT_TRUE(bool(material));
    const QString earlier = tmp.path() + QString::fromUtf8("/earlier.usda");
    NodePtr earlierWriter = createWriter(material, earlier, USDWrite::eExportModeLayered, 1, 1);
    ASSERT_TRUE(earlierWriter && getWriter(earlierWriter));
    getKnob<KnobBool>(earlierWriter, kUSDWriteParamExportLiveTextures)->setValue(false);
    ASSERT_EQ(eStatusOK, writeOffMainThread(earlierWriter, 1, 1));

    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    ASSERT_TRUE(bool(reader));
    getKnob<KnobFile>(reader, kUSDReadParamFile)->setValue(earlier.toStdString());
    NodePtr writer = createWriter(reader, tmp.path() + QString::fromUtf8("/later.usda"), USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));

    ASSERT_TRUE(writer->hasPersistentMessage());
    QString message;
    int type = 0;
    writer->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("no longer available"))) << message.toStdString();
    EXPECT_FALSE(message.contains(QString::fromUtf8("Export Live Textures"))) << message.toStdString();
}

TEST_F(USDWriteLiveTextureTest, ADeletedSourceIsWrittenAsTheMaterialsOwnColourWithAWarning)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createMaterial(false);
    ASSERT_TRUE(bool(material));
    NodePtr constant = material->getInput(kUSDPreviewSurfaceInputDiffuseColor);
    ASSERT_TRUE(bool(constant));
    constant->destroyNode(true, false);
    constant.reset();
    ASSERT_FALSE(material->getInput(kUSDPreviewSurfaceInputDiffuseColor));

    const USDWrite::ExportModeEnum modes[] = { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened };
    const bool exports[] = { true, false };
    for (USDWrite::ExportModeEnum mode : modes) {
        for (bool exportLiveTextures : exports) {
            const std::string name = std::string(mode == USDWrite::eExportModeLayered ? "layered" : "flattened") + (exportLiveTextures ? "_exported" : "_unexported");
            SCOPED_TRACE(name);
            const QString dir = tmp.path() + QLatin1Char('/') + QString::fromStdString(name);
            const QString path = dir + QString::fromUtf8("/scene.usda");
            NodePtr writer = createWriter(material, path, mode, 1, 1);
            ASSERT_TRUE(writer && getWriter(writer));
            KnobBool* exportKnob = getKnob<KnobBool>(writer, kUSDWriteParamExportLiveTextures);
            ASSERT_TRUE(exportKnob != NULL);
            exportKnob->setValue(exportLiveTextures);
            ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));

            ASSERT_TRUE(writer->hasPersistentMessage());
            QString message;
            int type = 0;
            writer->getPersistentMessage(&message, &type, false);
            EXPECT_EQ((int)eMessageTypeWarning, type);
            EXPECT_TRUE(message.contains(QString::fromStdString(material->getFullyQualifiedName()))) << message.toStdString();
            EXPECT_TRUE(message.contains(QString::fromUtf8("own colour"))) << message.toStdString();
            EXPECT_FALSE(message.contains(QString::fromUtf8("Export Live Textures"))) << message.toStdString();
            EXPECT_FALSE(QFileInfo(dir + QString::fromUtf8("/scene.usda_textures")).exists());

            PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
            ASSERT_TRUE(bool(stage));
            EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Material1/diffuseColorTexture")).IsValid());
            const PXR_NS::UsdShadeShader surface(stage->GetPrimAtPath(PXR_NS::SdfPath("/Material1/PreviewSurface")));
            ASSERT_TRUE(bool(surface));
            const PXR_NS::UsdShadeInput diffuse = surface.GetInput(PXR_NS::TfToken("diffuseColor"));
            ASSERT_TRUE(bool(diffuse));
            EXPECT_FALSE(diffuse.HasConnectedSource());
            PXR_NS::GfVec3f colour;
            ASSERT_TRUE(diffuse.Get(&colour));
            EXPECT_NEAR(0.18f, colour[0], 1e-6f);
            const PXR_NS::UsdShadeInput opacity = surface.GetInput(PXR_NS::TfToken("opacity"));
            EXPECT_FALSE(opacity && opacity.HasConnectedSource());
        }
    }
}

TEST_F(USDWriteLiveTextureTest, WithoutExportTheUrisAreWrittenWithAWarning)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createMaterial(false);
    ASSERT_TRUE(bool(material));
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(material, path, USDWrite::eExportModeLayered, 1, 3);
    ASSERT_TRUE(writer && getWriter(writer));
    KnobBool* exportLiveTextures = getKnob<KnobBool>(writer, kUSDWriteParamExportLiveTextures);
    ASSERT_TRUE(exportLiveTextures != NULL);
    exportLiveTextures->setValue(false);
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3));

    EXPECT_FALSE(QFileInfo(tmp.path() + QString::fromUtf8("/scene.usda_textures")).exists());
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    const PXR_NS::UsdAttribute file = diffuseFileOf(stage);
    ASSERT_TRUE(bool(file));
    PXR_NS::SdfAssetPath asset;
    ASSERT_TRUE(file.Get(&asset));
    const std::string uri = asset.GetAssetPath();
    EXPECT_EQ(0u, uri.rfind(std::string(kLiveTextureScheme) + "://", 0)) << uri;
    ASSERT_TRUE(writer->hasPersistentMessage());
    QString message;
    int type = 0;
    writer->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromStdString(uri))) << message.toStdString();
}

// A MoonRay OpenVdbMap reading the density grid of a VDBRead, on the albedo of a DwaBaseMaterial.
class USDWriteVdbMapTest
    : public USDWriteTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        VdbMapStore::instance().clear();
        USDWriteTest::TearDown();
    }

    NodePtr createMaterial(const QString& vdbPath)
    {
        geoInitializeOpenVDB();
        openvdb::FloatGrid::Ptr density = openvdb::FloatGrid::create(0.f);
        density->setName("density");
        density->setGridClass(openvdb::GRID_FOG_VOLUME);
        density->tree().setValue(openvdb::Coord(1, 2, 3), 0.5f);
        openvdb::GridPtrVec grids { density };
        openvdb::io::File out(vdbPath.toStdString());
        out.write(grids);
        out.close();

        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_VDBREAD));
        NodePtr builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        if (!read || !builder) {
            ADD_FAILURE() << "VDBRead or USDMaterialBuilder is not registered";

            return NodePtr();
        }
        read->setScriptName("Smoke1");
        builder->setScriptName("Material1");
        getKnob<KnobFile>(read, kVDBReadParamFile)->setValue(vdbPath.toStdString());
        KnobStringBase* primPath = getKnob<KnobStringBase>(builder, kSceneParamPrimPath);
        EXPECT_TRUE(primPath != NULL);
        if (primPath) {
            primPath->setValue(std::string("/Material1"));
        }
        const NodeCollectionPtr graph = builderGraph(builder);
        const NodePtr output = builderOutput(builder);
        const NodePtr dwa = createShaderNode(getApp(), "DwaBaseMaterial", graph);
        _map = createShaderNode(getApp(), "OpenVdbMap", graph);
        const NodePtr input = createShaderNode(getApp(), PLUGINID_NATRON_INPUT, graph);
        if (!output || !dwa || !_map || !input || !shaderEffect(_map)->showPort("texture")) {
            ADD_FAILURE() << "The MoonRay OpenVdbMap network could not be built";

            return NodePtr();
        }
        const KnobStringBasePtr gridName = std::dynamic_pointer_cast<KnobStringBase>(shaderEffect(_map)->getAttributeKnob("grid_name"));
        EXPECT_TRUE(gridName != nullptr);
        if (gridName) {
            gridName->setValue(std::string("density"));
        }
        EXPECT_TRUE(connectShaderPort(_map, dwa, "albedo"));
        EXPECT_TRUE(connectShaderPort(dwa, output, "moonray_surface"));
        EXPECT_TRUE(connectShaderPort(input, _map, "texture"));
        EXPECT_TRUE(builder->connectInput(read, 0));

        return builder;
    }

    PXR_NS::UsdAttribute textureOf(const PXR_NS::UsdStageRefPtr& stage) const
    {
        const PXR_NS::UsdPrim map = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath("/Material1/moonray/" + _map->getScriptName())) : PXR_NS::UsdPrim();

        EXPECT_TRUE(map.IsValid());

        return map ? map.GetAttribute(PXR_NS::TfToken("inputs:texture")) : PXR_NS::UsdAttribute();
    }

    NodePtr _map;
};

TEST_F(USDWriteVdbMapTest, TheGridIsExportedBesideTheLayer)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createMaterial(tmp.path() + QString::fromUtf8("/smoke.vdb"));
    ASSERT_TRUE(bool(material));
    const USDWrite::ExportModeEnum modes[] = { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened };
    for (USDWrite::ExportModeEnum mode : modes) {
        const QString name = QString::fromUtf8(mode == USDWrite::eExportModeLayered ? "layered" : "flattened");
        const QString path = tmp.path() + QString::fromUtf8("/out/") + name + QString::fromUtf8(".usda");
        NodePtr writer = createWriter(material, path, mode, 1, 1);
        ASSERT_TRUE(writer && getWriter(writer));
        const QStringList cached = fileNames(QString::fromStdString(geoVDBCacheDirectory()));
        ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));
        EXPECT_FALSE(writer->hasPersistentMessage()) << name.toStdString();
        // The sidecar is written directly, not through the disk cache.
        EXPECT_EQ(cached, fileNames(QString::fromStdString(geoVDBCacheDirectory()))) << name.toStdString();

        const QString texturesDir = path + QString::fromUtf8("_textures");
        EXPECT_EQ(QStringList() << QString::fromUtf8("Smoke1_density.vdb"), fileNames(texturesDir));
        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        ASSERT_TRUE(bool(stage));
        const PXR_NS::UsdAttribute texture = textureOf(stage);
        ASSERT_TRUE(bool(texture));
        PXR_NS::SdfAssetPath asset;
        ASSERT_TRUE(texture.Get(&asset));
        EXPECT_EQ("./" + name.toStdString() + ".usda_textures/Smoke1_density.vdb", asset.GetAssetPath());
        const std::string exported = asset.GetResolvedPath();
        EXPECT_EQ(cleanAbsolute(texturesDir + QString::fromUtf8("/Smoke1_density.vdb")).toStdString(), QDir::cleanPath(QString::fromStdString(exported)).toStdString());

        GeoVDBGridBaseConstPtr grid;
        std::string error;
        ASSERT_TRUE(geoReadVDBGrid(exported, "density", &grid, &error)) << error;
        const openvdb::FloatGrid::ConstPtr density = openvdb::GridBase::constGrid<openvdb::FloatGrid>(grid);
        ASSERT_TRUE(density != nullptr);
        EXPECT_EQ(0.5f, density->tree().getValue(openvdb::Coord(1, 2, 3)));
    }
}

TEST_F(USDWriteVdbMapTest, AGridNoLongerHeldWarnsAsSuch)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createMaterial(tmp.path() + QString::fromUtf8("/smoke.vdb"));
    ASSERT_TRUE(bool(material));
    const QString earlier = tmp.path() + QString::fromUtf8("/earlier.usda");
    NodePtr earlierWriter = createWriter(material, earlier, USDWrite::eExportModeLayered, 1, 1);
    ASSERT_TRUE(earlierWriter && getWriter(earlierWriter));
    getKnob<KnobBool>(earlierWriter, kUSDWriteParamExportLiveTextures)->setValue(false);
    ASSERT_EQ(eStatusOK, writeOffMainThread(earlierWriter, 1, 1));

    VdbMapStore::instance().clear();
    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    ASSERT_TRUE(bool(reader));
    getKnob<KnobFile>(reader, kUSDReadParamFile)->setValue(earlier.toStdString());
    NodePtr writer = createWriter(reader, tmp.path() + QString::fromUtf8("/later.usda"), USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));

    EXPECT_FALSE(QFileInfo(tmp.path() + QString::fromUtf8("/later.usda_textures")).exists());
    ASSERT_TRUE(writer->hasPersistentMessage());
    QString message;
    int type = 0;
    writer->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8(kVdbMapScheme "://"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("no longer available"))) << message.toStdString();
}

TEST_F(USDWriteVdbMapTest, AGridLeftUnexportedWarnsAsAVdbMap)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr material = createMaterial(tmp.path() + QString::fromUtf8("/smoke.vdb"));
    ASSERT_TRUE(bool(material));
    NodePtr writer = createWriter(material, tmp.path() + QString::fromUtf8("/scene.usda"), USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    getKnob<KnobBool>(writer, kUSDWriteParamExportLiveTextures)->setValue(false);
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));

    EXPECT_FALSE(QFileInfo(tmp.path() + QString::fromUtf8("/scene.usda_textures")).exists());
    ASSERT_TRUE(writer->hasPersistentMessage());
    QString message;
    int type = 0;
    writer->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("1 VDB maps"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8(kVdbMapScheme "://"))) << message.toStdString();
    EXPECT_FALSE(message.contains(QString::fromUtf8("live textures,"))) << message.toStdString();
}

class USDWriteProjectionTest
    : public USDWriteTest {
protected:
    // A Constant projected through a camera on +Z framing a 2:1 card at the origin exactly, onto
    // that card. The card's prim is /Card1.
    void createRig()
    {
        ProjectPtr project = getApp()->getProject();
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, 2000, 1000, "wide2to1", 1.));

        plate = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
        projector = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECT3D));
        card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
        ASSERT_TRUE(plate && camera && projector && card);
        plate->setScriptName("Plate1");
        projector->setScriptName("Project1");
        card->setScriptName("Card1");
        ASSERT_DOUBLE_EQ(2., getKnob<KnobDouble>(card, kSceneParamScale)->getValue(0));
        getKnob<KnobDouble>(camera, kUSDCameraParamFocalLength)->setValue(50.);
        getKnob<KnobDouble>(camera, kUSDCameraParamHorizontalAperture)->setValue(36.);
        getKnob<KnobDouble>(camera, kUSDCameraParamVerticalAperture)->setValue(18.);
        getKnob<KnobDouble>(camera, kSceneParamTranslate)->setValue(50. / 18., ViewSpec::all(), 2);
        ASSERT_TRUE(projector->connectInput(plate, kUSDProject3DInputImage));
        ASSERT_TRUE(projector->connectInput(camera, kUSDProject3DInputCamera));
        ASSERT_TRUE(card->connectInput(projector, 0));
    }

    static PXR_NS::UsdGeomPrimvar stOf(const PXR_NS::UsdStageRefPtr& stage)
    {
        const PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath("/Card1")) : PXR_NS::UsdPrim();

        EXPECT_TRUE(prim.IsValid());

        return prim ? PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(PXR_NS::TfToken("st")) : PXR_NS::UsdGeomPrimvar();
    }

    // Inserts a barrel lens after the rig's camera, and returns its undistort-map request at frame 1 as the
    // scene authors it.
    bool giveCameraALens(const NodePtr& output,
                         SceneLensMapBake::Request* request)
    {
        std::string error;
        EXPECT_TRUE(SceneSchemas::registerLensSchema(&error)) << error;
        NodePtr lens = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLENSDISTORTION));
        EXPECT_TRUE(bool(lens));
        KnobDouble* k1 = lens ? getKnob<KnobDouble>(lens, kLensDistortionParamK1) : NULL;
        EXPECT_TRUE(k1 != NULL);
        if (!k1) {
            return false;
        }
        getKnob<KnobString>(lens, kUSDLensDistortionParamPrimPattern)->setValue("/" + camera->getScriptName_mt_safe());
        getKnob<KnobChoice>(lens, kUSDLensDistortionParamAddToLenses)->setValueFromID("replace", 0);
        k1->setValue(-0.1);
        EXPECT_TRUE(lens->connectInput(camera, 0));
        projector->disconnectInput(kUSDProject3DInputCamera);
        EXPECT_TRUE(projector->connectInput(lens, kUSDProject3DInputCamera));
        ScenePayload payload;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  output->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
        for (const LiveTextureSource& source : SceneOps::getLiveTextures(payload)) {
            if ((source.kind == LiveTextureSource::eKindLensMap) && !source.lensMaps.empty()) {
                *request = *source.lensMaps.front().request;

                return true;
            }
        }
        ADD_FAILURE() << "the scene lists no lens map";

        return false;
    }

    // Gives the rig's camera a lens whose undistort map is the file at mapPath, and no model.
    void giveCameraAMap(const std::string& mapPath)
    {
        NodePtr lens = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLENSDISTORTION));
        ASSERT_TRUE(bool(lens));
        getKnob<KnobString>(lens, kUSDLensDistortionParamPrimPattern)->setValue("/" + camera->getScriptName_mt_safe());
        getKnob<KnobChoice>(lens, kUSDLensDistortionParamAddToLenses)->setValueFromID("append", 0);
        getKnob<KnobChoice>(lens, "model")->setValueFromID(kSceneLensModelNone, 0);
        getKnob<KnobFile>(lens, kUSDLensDistortionParamUndistortMapFile)->setValue(mapPath);
        ASSERT_TRUE(lens->connectInput(camera, 0));
        projector->disconnectInput(kUSDProject3DInputCamera);
        ASSERT_TRUE(projector->connectInput(lens, kUSDProject3DInputCamera));
    }

    // The bounds of the card's UVs at time.
    // A quad filling the projector's frame when offset is 0.
    static PXR_NS::VtVec3fArray framePoints(float offset)
    {
        PXR_NS::VtVec3fArray points(4);
        points[0] = PXR_NS::GfVec3f(offset - 1.f, -0.5f, 0.f);
        points[1] = PXR_NS::GfVec3f(offset + 1.f, -0.5f, 0.f);
        points[2] = PXR_NS::GfVec3f(offset + 1.f, 0.5f, 0.f);
        points[3] = PXR_NS::GfVec3f(offset - 1.f, 0.5f, 0.f);

        return points;
    }

    static PXR_NS::UsdGeomMesh defineFrameQuad(const PXR_NS::UsdStageRefPtr& stage,
                                               const char* path)
    {
        PXR_NS::UsdGeomMesh mesh = PXR_NS::UsdGeomMesh::Define(stage, PXR_NS::SdfPath(path));
        PXR_NS::VtIntArray indices(4);
        for (int i = 0; i < 4; ++i) {
            indices[i] = i;
        }
        mesh.CreateFaceVertexCountsAttr().Set(PXR_NS::VtIntArray(1, 4));
        mesh.CreateFaceVertexIndicesAttr().Set(indices);

        return mesh;
    }

    // The rig's projection held at frame 1, assigned to pattern in the scene at file, in place of the card.
    NodePtr createHeldAssignOf(const QString& file,
                               const std::string& pattern,
                               NodePtr* readerOut = nullptr)
    {
        createRig();
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr assign = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));
        if (!projector || !card || !reader || !assign) {
            ADD_FAILURE() << "a node is not registered";

            return NodePtr();
        }
        if (readerOut) {
            *readerOut = reader;
        }
        card->disconnectInput(0);
        getKnob<KnobChoice>(projector, kUSDProject3DParamProjectionSpace)->setValue((int)USDProject3D::eProjectionSpaceGeometry);
        getKnob<KnobBool>(projector, kUSDProject3DParamUseFrameHold)->setValue(true);
        getKnob<KnobDouble>(projector, kUSDProject3DParamFrameHold)->setValue(1.);
        getKnob<KnobFile>(reader, kUSDReadParamFile)->setValue(file.toStdString());
        getKnob<KnobString>(assign, kUSDAssignMaterialParamPrimPattern)->setValue(pattern);
        EXPECT_TRUE(assign->connectInput(reader, kUSDAssignMaterialInputScene));
        EXPECT_TRUE(assign->connectInput(projector, kUSDAssignMaterialInputMaterial));

        return assign;
    }

    static void expectNoProjectionData(const QString& dir,
                                       const char* what)
    {
        for (const std::pair<const QString, QByteArray>& file : fileContents(dir)) {
            for (const char* needle : { "natronProjectionFrame", "natronReferencePoints", "natronReferencePresent", kUSDProject3DFrameReaderName, kUSDProject3DReferenceReaderName, kUSDProject3DInputGeometryFrame, kUSDProject3DInputReferencePoints, kUSDProject3DAttrFrameHold }) {
                EXPECT_FALSE(file.second.contains(needle)) << what << " " << file.first.toStdString() << " holds " << needle;
            }
        }
    }

    // That st holds one set of values for all time, the frame's bottom left to its top right around the quad.
    static void expectFrameQuadUVs(const PXR_NS::UsdPrim& prim,
                                   const PXR_NS::TfToken& interpolation,
                                   const char* what)
    {
        const PXR_NS::UsdGeomPrimvar st = PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(PXR_NS::TfToken("st"));
        ASSERT_TRUE(bool(st)) << what;
        EXPECT_EQ(interpolation, st.GetInterpolation()) << what;
        EXPECT_EQ((std::size_t)0, st.GetAttr().GetNumTimeSamples()) << what;
        const PXR_NS::GfVec2f expected[] = { PXR_NS::GfVec2f(0.f, 0.f), PXR_NS::GfVec2f(1.f, 0.f), PXR_NS::GfVec2f(1.f, 1.f), PXR_NS::GfVec2f(0.f, 1.f) };
        for (const double time : { 1., 3. }) {
            PXR_NS::VtVec2fArray uvs;
            ASSERT_TRUE(st.ComputeFlattened(&uvs, PXR_NS::UsdTimeCode(time))) << what;
            ASSERT_EQ((std::size_t)4, uvs.size()) << what;
            for (std::size_t i = 0; i < 4; ++i) {
                EXPECT_NEAR(expected[i][0], uvs[i][0], 1e-4f) << what << " corner " << i << " at " << time;
                EXPECT_NEAR(expected[i][1], uvs[i][1], 1e-4f) << what << " corner " << i << " at " << time;
            }
        }
    }

    PXR_NS::UsdStageRefPtr writeAndOpen(const NodePtr& input,
                                        const QString& dir,
                                        USDWrite::ExportModeEnum mode)
    {
        EXPECT_TRUE(QDir().mkpath(dir));
        const QString path = dir + QString::fromUtf8("/scene.usda");
        NodePtr writer = createWriter(input, path, mode, 1, 3);
        if (!writer || !getWriter(writer)) {
            ADD_FAILURE() << "no writer";

            return PXR_NS::UsdStageRefPtr();
        }
        EXPECT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3));

        return PXR_NS::UsdStage::Open(path.toStdString());
    }

    static std::pair<PXR_NS::GfVec2f, PXR_NS::GfVec2f> boundsOf(const PXR_NS::UsdGeomPrimvar& st,
                                                                PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default())
    {
        PXR_NS::GfVec2f low(HUGE_VALF, HUGE_VALF);
        PXR_NS::GfVec2f high(-HUGE_VALF, -HUGE_VALF);
        PXR_NS::VtVec2fArray uvs;

        EXPECT_TRUE(st.ComputeFlattened(&uvs, time));
        EXPECT_FALSE(uvs.empty());
        for (const PXR_NS::GfVec2f& uv : uvs) {
            for (int c = 0; c < 2; ++c) {
                low[c] = std::min(low[c], uv[c]);
                high[c] = std::max(high[c], uv[c]);
            }
        }

        return std::make_pair(low, high);
    }

    NodePtr plate;
    NodePtr projector;
    NodePtr camera;
    NodePtr card;
};

// The bake finds the mesh through whichever purpose the assign bound the projection for.
TEST_F(USDWriteProjectionTest, AnAssignedProjectionIsBakedAsADirectOneIs)
{
    createRig();
    ASSERT_TRUE(bool(card));
    card->disconnectInput(0);
    const std::pair<USDAssignMaterial::PurposeEnum, PXR_NS::TfToken> purposes[] = {
        { USDAssignMaterial::ePurposeAll, PXR_NS::UsdShadeTokens->allPurpose },
        { USDAssignMaterial::ePurposeFull, PXR_NS::UsdShadeTokens->full },
        { USDAssignMaterial::ePurposePreview, PXR_NS::UsdShadeTokens->preview },
    };
    for (const std::pair<USDAssignMaterial::PurposeEnum, PXR_NS::TfToken>& purpose : purposes) {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        NodePtr assign = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));
        ASSERT_TRUE(bool(assign));
        getKnob<KnobString>(assign, kUSDAssignMaterialParamPrimPattern)->setValue("/Card1");
        getKnob<KnobChoice>(assign, kUSDAssignMaterialParamPurpose)->setValue((int)purpose.first);
        ASSERT_TRUE(assign->connectInput(card, kUSDAssignMaterialInputScene));
        ASSERT_TRUE(assign->connectInput(projector, kUSDAssignMaterialInputMaterial));

        const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
        NodePtr writer = createWriter(assign, path, USDWrite::eExportModeFlattened, 1, 3);
        ASSERT_TRUE(writer && getWriter(writer));
        ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3));
        EXPECT_FALSE(writer->hasPersistentMessage()) << purpose.second.GetString() << ": " << messageOf(writer).toStdString();

        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        ASSERT_TRUE(bool(stage));
        const PXR_NS::UsdGeomPrimvar st = stOf(stage);
        ASSERT_TRUE(bool(st)) << purpose.second.GetString();
        const std::pair<PXR_NS::GfVec2f, PXR_NS::GfVec2f> bounds = boundsOf(st);
        EXPECT_NEAR(0.f, bounds.first[0], 1e-4f);
        EXPECT_NEAR(0.f, bounds.first[1], 1e-4f);
        EXPECT_NEAR(1.f, bounds.second[0], 1e-4f);
        EXPECT_NEAR(1.f, bounds.second[1], 1e-4f);

        const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/Card1"))).ComputeBoundMaterial(purpose.second);
        ASSERT_TRUE(bool(material)) << purpose.second.GetString();
        const PXR_NS::UsdShadeShader surface = material.ComputeSurfaceSource();
        ASSERT_TRUE(bool(surface));
        PXR_NS::TfToken id;
        ASSERT_TRUE(surface.GetShaderId(&id));
        EXPECT_EQ(std::string("UsdPreviewSurface"), id.GetString());

        assign->disconnectInput(kUSDAssignMaterialInputMaterial);
        assign->disconnectInput(kUSDAssignMaterialInputScene);
    }
}

// Exported, the projection is the plate's texture on a preview surface, read through UVs that put
// the frame's corners at (0, 0) and (1, 1); the Storm shader is left inactive.
TEST_F(USDWriteProjectionTest, AProjectionIsBakedToUVsAndAPreviewSurface)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(bool(card));
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(card, path, USDWrite::eExportModeFlattened, 1, 3);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3));
    // Facing the camera, the card's UVs are exact: no warning.
    EXPECT_FALSE(writer->hasPersistentMessage()) << messageOf(writer).toStdString();
    EXPECT_EQ(QStringList() << QString::fromUtf8("Plate1_rgba.exr"), fileNames(tmp.path() + QString::fromUtf8("/scene.usda_textures")));

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPrimvar st = stOf(stage);
    ASSERT_TRUE(bool(st));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->faceVarying, st.GetInterpolation());
    EXPECT_EQ((std::size_t)0, st.GetAttr().GetNumTimeSamples());
    PXR_NS::VtVec2fArray uvs;
    ASSERT_TRUE(st.ComputeFlattened(&uvs));
    ASSERT_FALSE(uvs.empty());
    PXR_NS::GfVec2f low(HUGE_VALF, HUGE_VALF);
    PXR_NS::GfVec2f high(-HUGE_VALF, -HUGE_VALF);
    for (const PXR_NS::GfVec2f& uv : uvs) {
        for (int c = 0; c < 2; ++c) {
            low[c] = std::min(low[c], uv[c]);
            high[c] = std::max(high[c], uv[c]);
        }
    }
    EXPECT_NEAR(0.f, low[0], 1e-4f);
    EXPECT_NEAR(0.f, low[1], 1e-4f);
    EXPECT_NEAR(1.f, high[0], 1e-4f);
    EXPECT_NEAR(1.f, high[1], 1e-4f);

    const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/Card1"))).ComputeBoundMaterial();
    ASSERT_TRUE(bool(material));
    const PXR_NS::UsdShadeShader surface = material.ComputeSurfaceSource();
    ASSERT_TRUE(bool(surface));
    PXR_NS::TfToken id;
    ASSERT_TRUE(surface.GetShaderId(&id));
    EXPECT_EQ(std::string("UsdPreviewSurface"), id.GetString());
    PXR_NS::UsdShadeConnectableAPI source;
    PXR_NS::TfToken sourceName;
    PXR_NS::UsdShadeAttributeType sourceType;
    ASSERT_TRUE(surface.GetInput(PXR_NS::TfToken("emissiveColor")).GetConnectedSource(&source, &sourceName, &sourceType));
    EXPECT_EQ(std::string("rgb"), sourceName.GetString());
    PXR_NS::SdfAssetPath file;
    ASSERT_TRUE(PXR_NS::UsdShadeShader(source.GetPrim()).GetInput(PXR_NS::TfToken("file")).Get(&file));
    EXPECT_EQ(std::string("./scene.usda_textures/Plate1_rgba.exr"), file.GetAssetPath());
    // Unlit and alpha-blended, as the live projection is: the plate's straight colour is the
    // emission, its alpha the opacity in the presence mode that multiplies the two.
    const PXR_NS::SdfPath texturePath = source.GetPath();
    ASSERT_TRUE(surface.GetInput(PXR_NS::TfToken("opacity")).GetConnectedSource(&source, &sourceName, &sourceType));
    EXPECT_EQ(texturePath, source.GetPath());
    EXPECT_EQ(std::string("a"), sourceName.GetString());
    EXPECT_FALSE(bool(surface.GetInput(PXR_NS::TfToken("opacityThreshold"))));
    PXR_NS::TfToken opacityMode;
    ASSERT_TRUE(surface.GetInput(PXR_NS::TfToken("opacityMode")).Get(&opacityMode));
    EXPECT_EQ(std::string("presence"), opacityMode.GetString());
    PXR_NS::GfVec3f color(1.f);
    ASSERT_TRUE(surface.GetInput(PXR_NS::TfToken("diffuseColor")).Get(&color));
    EXPECT_EQ(PXR_NS::GfVec3f(0.f), color);
    int specularWorkflow = 0;
    ASSERT_TRUE(surface.GetInput(PXR_NS::TfToken("useSpecularWorkflow")).Get(&specularWorkflow));
    EXPECT_EQ(1, specularWorkflow);
    color = PXR_NS::GfVec3f(1.f);
    ASSERT_TRUE(surface.GetInput(PXR_NS::TfToken("specularColor")).Get(&color));
    EXPECT_EQ(PXR_NS::GfVec3f(0.f), color);
    const PXR_NS::UsdPrim projection = material.GetPrim().GetChild(PXR_NS::TfToken(kUSDProject3DShaderName));
    ASSERT_TRUE(projection.IsValid());
    EXPECT_FALSE(projection.IsActive());
}

// Through a lens, every baked UV is where the lens puts that vertex's projected position on the
// plate, as the shaders read it from the map, and the export carries no lens map.
TEST_F(USDWriteProjectionTest, ABakedProjectionThroughALensBakesTheLensIntoItsUVs)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(bool(card));
    SceneLensMapBake::Request request;
    ASSERT_TRUE(giveCameraALens(card, &request));
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(card, path, USDWrite::eExportModeFlattened, 1, 3);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3));
    EXPECT_FALSE(writer->hasPersistentMessage()) << messageOf(writer).toStdString();

    EXPECT_EQ(QStringList() << QString::fromUtf8("Plate1_rgba.exr"), fileNames(tmp.path() + QString::fromUtf8("/scene.usda_textures")));
    for (const std::pair<const QString, QByteArray>& file : fileContents(tmp.path())) {
        for (const char* needle : { kUSDProject3DLensMapTextureName, kUSDProject3DInputLensMap, kUSDProject3DInputLensMapTransform, kUSDProject3DInputHasLensMap, "lensMap_" }) {
            EXPECT_FALSE(file.second.contains(needle)) << file.first.toStdString() << " holds " << needle;
        }
    }

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPrimvar st = stOf(stage);
    ASSERT_TRUE(bool(st));
    PXR_NS::VtVec2fArray uvs;
    ASSERT_TRUE(st.ComputeFlattened(&uvs));
    const PXR_NS::UsdGeomMesh mesh(stage->GetPrimAtPath(PXR_NS::SdfPath("/Card1")));
    ASSERT_TRUE(static_cast<bool>(mesh));
    PXR_NS::VtVec3fArray points;
    PXR_NS::VtIntArray indices;
    ASSERT_TRUE(mesh.GetPointsAttr().Get(&points, PXR_NS::UsdTimeCode(1.)));
    ASSERT_TRUE(mesh.GetFaceVertexIndicesAttr().Get(&indices, PXR_NS::UsdTimeCode(1.)));
    ASSERT_EQ(indices.size(), uvs.size());
    ASSERT_GT(uvs.size(), (std::size_t)4);
    const PXR_NS::GfMatrix4d toWorld = PXR_NS::UsdGeomXformCache(PXR_NS::UsdTimeCode(1.)).GetLocalToWorldTransform(mesh.GetPrim());

    // The camera frames the card exactly, so a vertex's undistorted projected position is its
    // world position over the card's 2 x 1 extent.
    const RectI& format = request.window.format;
    std::size_t movedCount = 0;
    for (std::size_t i = 0; i < uvs.size(); ++i) {
        ASSERT_LT((std::size_t)indices[i], points.size());
        const PXR_NS::GfVec3d world = toWorld.Transform(PXR_NS::GfVec3d(points[indices[i]]));
        const double frameX = (world[0] + 1.) / 2.;
        const double frameY = world[1] + 0.5;
        LensModels::Sample sample;
        ASSERT_TRUE(request.model.map(LensModels::eDirectionDistort, format.x1 + frameX * format.width(), format.y1 + frameY * format.height(), &sample));
        const double u = (sample.x - format.x1) / format.width();
        const double v = (sample.y - format.y1) / format.height();
        const bool inside = (u >= 0.) && (u < 1.) && (v >= 0.) && (v < 1.);
        const PXR_NS::GfVec2f expected = inside ? PXR_NS::GfVec2f((float)u, (float)v) : PXR_NS::GfVec2f(-16.f, -16.f);
        EXPECT_NEAR(expected[0], uvs[i][0], 1e-4f) << "vertex " << i;
        EXPECT_NEAR(expected[1], uvs[i][1], 1e-4f) << "vertex " << i;
        if ((std::fabs(uvs[i][0] - frameX) > 1e-3) || (std::fabs(uvs[i][1] - frameY) > 1e-3)) {
            ++movedCount;
        }
    }
    EXPECT_GT(movedCount, (std::size_t)0);
}

// A lens with a map and no model has nothing to evaluate but the map: here one that halves the
// plate about its centre, which bilinear reads reproduce exactly between texel centres.
TEST_F(USDWriteProjectionTest, ABakedProjectionThroughAMappedLensBakesTheMapIntoItsUVs)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(projector && camera && card);
    ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
    const std::string mapPath = (tmp.path() + QString::fromUtf8("/undistort.exr")).toStdString();
    ASSERT_TRUE(LensMapTest::writeScalingMap(mapPath, 200, 100, 0.5)) << mapPath;
    giveCameraAMap(mapPath);
    if (HasFatalFailure()) {
        return;
    }

    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(card, path, USDWrite::eExportModeFlattened, 1, 3);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3)) << messageOf(writer).toStdString();

    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPrimvar st = stOf(stage);
    ASSERT_TRUE(bool(st));
    PXR_NS::VtVec2fArray uvs;
    ASSERT_TRUE(st.ComputeFlattened(&uvs));
    const PXR_NS::UsdGeomMesh mesh(stage->GetPrimAtPath(PXR_NS::SdfPath("/Card1")));
    ASSERT_TRUE(static_cast<bool>(mesh));
    PXR_NS::VtVec3fArray points;
    PXR_NS::VtIntArray indices;
    ASSERT_TRUE(mesh.GetPointsAttr().Get(&points, PXR_NS::UsdTimeCode(1.)));
    ASSERT_TRUE(mesh.GetFaceVertexIndicesAttr().Get(&indices, PXR_NS::UsdTimeCode(1.)));
    ASSERT_EQ(indices.size(), uvs.size());
    const PXR_NS::GfMatrix4d toWorld = PXR_NS::UsdGeomXformCache(PXR_NS::UsdTimeCode(1.)).GetLocalToWorldTransform(mesh.GetPrim());
    int compared = 0;
    for (std::size_t i = 0; i < uvs.size(); ++i) {
        ASSERT_LT((std::size_t)indices[i], points.size());
        const PXR_NS::GfVec3d world = toWorld.Transform(PXR_NS::GfVec3d(points[indices[i]]));
        const double frameX = (world[0] + 1.) / 2.;
        const double frameY = world[1] + 0.5;
        // On the map's border rounding decides which side a vertex is on.
        if ((frameX < 0.01) || (frameX > 0.99) || (frameY < 0.01) || (frameY > 0.99)) {
            continue;
        }
        ++compared;
        EXPECT_NEAR(0.25 + 0.5 * frameX, uvs[i][0], 1e-4) << "vertex " << i;
        EXPECT_NEAR(0.25 + 0.5 * frameY, uvs[i][1], 1e-4) << "vertex " << i;
    }
    EXPECT_GT(compared, 0);
}

TEST_F(USDWriteProjectionTest, AWriteAbortedInALensMapLoadWritesNothingAndLeavesNoMessage)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(projector && camera && card);
    ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
    // Large enough to be read in several bands.
    const std::string mapPath = (tmp.path() + QString::fromUtf8("/undistort.exr")).toStdString();
    ASSERT_TRUE(LensMapTest::writeScalingMap(mapPath, 1024, 512, 0.5)) << mapPath;
    giveCameraAMap(mapPath);
    if (HasFatalFailure()) {
        return;
    }
    QDir(tmp.path()).mkdir(QString::fromUtf8("out"));
    const QDir out(tmp.path() + QString::fromUtf8("/out"));
    const QString path = out.filePath(QString::fromUtf8("scene.usda"));
    NodePtr writer = createWriter(card, path, USDWrite::eExportModeFlattened, 1, 3);
    ASSERT_TRUE(writer && getWriter(writer));

    SceneLensMaps::clearCache();
    {
        const LensMapTest::AbortInMapRead abort;
        EXPECT_EQ(eStatusFailed, writeOffMainThread(writer, 1, 3, abort.abortInfo()));
        EXPECT_TRUE(abort.reached());
    }
    EXPECT_TRUE(messageOf(writer).isEmpty()) << messageOf(writer).toStdString();
    EXPECT_TRUE(out.entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());

    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3)) << messageOf(writer).toStdString();
    EXPECT_TRUE(messageOf(writer).isEmpty()) << messageOf(writer).toStdString();
    ASSERT_TRUE(QFileInfo(path).isFile());

    // The evaluated scene is kept, so this time the write itself reads the map.
    const QByteArray earlier("an earlier export");
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    ASSERT_EQ((qint64)earlier.size(), file.write(earlier));
    file.close();
    SceneLensMaps::clearCache();
    {
        const LensMapTest::AbortInMapRead abort;
        EXPECT_EQ(eStatusFailed, writeOffMainThread(writer, 1, 3, abort.abortInfo()));
        EXPECT_TRUE(abort.reached());
    }
    EXPECT_TRUE(messageOf(writer).isEmpty()) << messageOf(writer).toStdString();
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    EXPECT_TRUE(file.readAll() == earlier);
    SceneLensMaps::clearCache();
}

// A projection whose camera is only downstream leaves its map to whoever composes the scene.
TEST_F(USDWriteProjectionTest, AnAbortedLoadOfADownstreamProjectionsLensMapSaysSo)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(projector && camera && card);
    ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
    SceneLensMaps::Request request;
    request.undistortMap = (tmp.path() + QString::fromUtf8("/undistort.exr")).toStdString();
    ASSERT_TRUE(LensMapTest::writeScalingMap(request.undistortMap, 200, 100, 0.5)) << request.undistortMap;
    giveCameraAMap(request.undistortMap);
    if (HasFatalFailure()) {
        return;
    }
    const NodePtr lens = projector->getInput(kUSDProject3DInputCamera);
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    ASSERT_TRUE(lens && merge);
    projector->disconnectInput(kUSDProject3DInputCamera);
    getKnob<KnobString>(projector, kUSDProject3DParamCameraPath)->setValue("/" + camera->getScriptName_mt_safe());
    ASSERT_TRUE(merge->connectInput(card, 0));
    ASSERT_TRUE(merge->connectInput(lens, 1));

    ScenePayload payload;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, merge->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
    ASSERT_TRUE(SceneOps::hasDeferredProjections(payload));
    bool finished = true;
    std::thread abortedLoad([&]() { finished = SceneOps::loadProjectionLensMaps(payload, []() { return true; }); });
    abortedLoad.join();
    EXPECT_FALSE(finished);
    EXPECT_TRUE(SceneLensMaps::findLoaded(request, SceneLensMaps::eDirectionUndistort) == nullptr);

    std::thread load([&]() { finished = SceneOps::loadProjectionLensMaps(payload, std::function<bool()>()); });
    load.join();
    EXPECT_TRUE(finished);
    EXPECT_FALSE(SceneLensMaps::findLoaded(request, SceneLensMaps::eDirectionUndistort) == nullptr);
    SceneLensMaps::clearCache();
}

// A projection that stays live exports its lens map as an EXR the written texture reads, whose
// texels are the bake's, in full float.
TEST_F(USDWriteProjectionTest, AnUnbakedProjectionThroughALensExportsItsLensMap)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        const PXR_NS::UsdGeomBasisCurves curves = PXR_NS::UsdGeomBasisCurves::Define(file, PXR_NS::SdfPath("/Curves"));
        curves.CreateCurveVertexCountsAttr().Set(PXR_NS::VtIntArray(1, 4));
        curves.CreatePointsAttr().Set(framePoints(0.f));
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr assign = createHeldAssignOf(source, "/Curves");
    ASSERT_TRUE(bool(assign));
    SceneLensMapBake::Request request;
    ASSERT_TRUE(giveCameraALens(assign, &request));

    const QString dir = tmp.path() + QString::fromUtf8("/out");
    const PXR_NS::UsdStageRefPtr stage = writeAndOpen(assign, dir, USDWrite::eExportModeFlattened);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdShadeShader texture;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (prim.GetName() == PXR_NS::TfToken(kUSDProject3DLensMapTextureName)) {
            texture = PXR_NS::UsdShadeShader(prim);
        }
    }
    ASSERT_TRUE(static_cast<bool>(texture));
    PXR_NS::SdfAssetPath asset;
    ASSERT_TRUE(texture.GetInput(PXR_NS::TfToken("file")).Get(&asset));
    EXPECT_EQ(0u, asset.GetAssetPath().find("./")) << asset.GetAssetPath();
    const QString exported = QDir::cleanPath(QString::fromStdString(asset.GetResolvedPath()));
    ASSERT_TRUE(QFileInfo(exported).isFile()) << asset.GetAssetPath();
    EXPECT_EQ(QString::fromUtf8("lensMap_%1.exr").arg((qulonglong)SceneLensMapBake::getHash(request), 16, 16, QLatin1Char('0')), QFileInfo(exported).fileName());

    std::string bakeError;
    LiveTextureBufferConstPtr baked = SceneLensMapBake::bake(request, std::function<bool()>(), &bakeError);
    ASSERT_TRUE(static_cast<bool>(baked)) << bakeError;
    std::unique_ptr<OIIO::ImageInput> in = OIIO::ImageInput::open(exported.toStdString());
    ASSERT_TRUE(static_cast<bool>(in));
    const OIIO::ImageSpec& spec = in->spec();
    ASSERT_EQ(baked->getWidth(), spec.width);
    ASSERT_EQ(baked->getHeight(), spec.height);
    ASSERT_EQ(4, spec.nchannels);
    EXPECT_TRUE(spec.format == OIIO::TypeDesc::FLOAT);
    std::vector<float> row((std::size_t)spec.width * 4);
    double worst = 0.;
    for (int y = 0; y < spec.height; ++y) {
        ASSERT_TRUE(in->read_scanline(y, 0, OIIO::TypeDesc::FLOAT, row.data()));
        const float* expectedRow = baked->getRow(baked->getHeight() - 1 - y);
        for (std::size_t i = 0; i < row.size(); ++i) {
            worst = std::max(worst, (double)std::fabs(row[i] - expectedRow[i]));
        }
    }
    in->close();
    EXPECT_LT(worst, 1e-5);
}

// Exported, a projection keeps no Cycles or MoonRay network: those renderers resolve the material
// to the baked preview surface Storm reads, and neither the networks nor the frame primvars they
// read are written, in World space or held in Geometry space, flattened or layered.
TEST_F(USDWriteProjectionTest, ABakedProjectionDropsItsCyclesAndMoonRayNetworks)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(projector && card);
    KnobDouble* translate = getKnob<KnobDouble>(card, kSceneParamTranslate);
    translate->setValueAtTime(1., 0., ViewSpec::all(), 0);
    translate->setValueAtTime(3., 0.5, ViewSpec::all(), 0);
    struct Case {
        const char* dir;
        USDWrite::ExportModeEnum mode;
        bool held;
    };
    const Case cases[] = {
        { "/world-flattened", USDWrite::eExportModeFlattened, false },
        { "/world-layered", USDWrite::eExportModeLayered, false },
        { "/held-flattened", USDWrite::eExportModeFlattened, true },
        { "/held-layered", USDWrite::eExportModeLayered, true },
    };
    for (const Case& c : cases) {
        getKnob<KnobChoice>(projector, kUSDProject3DParamProjectionSpace)->setValue((int)(c.held ? USDProject3D::eProjectionSpaceGeometry : USDProject3D::eProjectionSpaceWorld));
        getKnob<KnobBool>(projector, kUSDProject3DParamUseFrameHold)->setValue(c.held);
        getKnob<KnobDouble>(projector, kUSDProject3DParamFrameHold)->setValue(1.);
        const QString dir = tmp.path() + QString::fromUtf8(c.dir);
        const PXR_NS::UsdStageRefPtr stage = writeAndOpen(card, dir, c.mode);
        ASSERT_TRUE(bool(stage)) << c.dir;

        for (const std::pair<const QString, QByteArray>& file : fileContents(dir)) {
            for (const char* needle : { "cycles:", "moonray:", "cycles_", "AttributeMap", "OpMap", "natronProjectionFrame", "natronReferencePoints", "natronReferencePresent" }) {
                EXPECT_FALSE(file.second.contains(needle)) << c.dir << " " << file.first.toStdString() << " holds " << needle;
            }
        }
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/Card1"));
        ASSERT_TRUE(bool(prim)) << c.dir;
        for (const PXR_NS::UsdGeomPrimvar& primvar : PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvars()) {
            EXPECT_EQ(std::string::npos, primvar.GetPrimvarName().GetString().find("natronProjectionFrame")) << c.dir;
        }
        const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial();
        ASSERT_TRUE(bool(material)) << c.dir;
        const PXR_NS::UsdShadeShader storm = material.ComputeSurfaceSource();
        ASSERT_TRUE(bool(storm)) << c.dir;
        PXR_NS::TfToken id;
        ASSERT_TRUE(storm.GetShaderId(&id)) << c.dir;
        EXPECT_EQ(std::string("UsdPreviewSurface"), id.GetString()) << c.dir;
        for (const char* context : { "cycles", "moonray" }) {
            EXPECT_FALSE(bool(material.GetSurfaceOutput(PXR_NS::TfToken(context)))) << c.dir << " " << context;
            const PXR_NS::UsdShadeShader surface = material.ComputeSurfaceSource(PXR_NS::TfTokenVector { PXR_NS::TfToken(context), PXR_NS::UsdShadeTokens->universalRenderContext });
            EXPECT_EQ(storm.GetPath(), surface.GetPath()) << c.dir << " " << context;
        }
        for (const PXR_NS::UsdPrim& child : material.GetPrim().GetChildren()) {
            const std::string name = child.GetName().GetString();
            EXPECT_NE(0u, name.rfind("Cycles", 0)) << c.dir << " keeps " << name;
            EXPECT_NE(0u, name.rfind("MoonRay", 0)) << c.dir << " keeps " << name;
        }
        const PXR_NS::UsdGeomPrimvar st = stOf(stage);
        ASSERT_TRUE(bool(st)) << c.dir;
        const std::pair<PXR_NS::GfVec2f, PXR_NS::GfVec2f> bounds = boundsOf(st, PXR_NS::UsdTimeCode(1.));
        EXPECT_NEAR(0.f, bounds.first[0], 1e-4f) << c.dir;
        EXPECT_NEAR(0.f, bounds.first[1], 1e-4f) << c.dir;
        EXPECT_NEAR(1.f, bounds.second[0], 1e-4f) << c.dir;
        EXPECT_NEAR(1.f, bounds.second[1], 1e-4f) << c.dir;
    }
}

// The bake strips what the projection authored, not what shares its names: a shader the user
// put under the projection's material stays.
TEST_F(USDWriteProjectionTest, ABakeKeepsAShaderTheUserPutUnderTheMaterial)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(projector && card);
    getKnob<KnobString>(projector, kSceneParamPrimPath)->setValue("/Projection");
    const QString source = tmp.path() + QString::fromUtf8("/user.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        // The card grafts the material it is given under itself.
        PXR_NS::UsdShadeShader user = PXR_NS::UsdShadeShader::Define(file, PXR_NS::SdfPath("/Card1/Projection/CyclesUser"));
        user.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPrimvarReader_float2")));
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    ASSERT_TRUE(reader && merge);
    getKnob<KnobFile>(reader, kUSDReadParamFile)->setValue(source.toStdString());
    ASSERT_TRUE(merge->connectInput(card, 0));
    ASSERT_TRUE(merge->connectInput(reader, 1));

    const std::pair<const char*, USDWrite::ExportModeEnum> modes[] = {
        { "/flattened", USDWrite::eExportModeFlattened },
        { "/layered", USDWrite::eExportModeLayered },
    };
    for (const std::pair<const char*, USDWrite::ExportModeEnum>& mode : modes) {
        const PXR_NS::UsdStageRefPtr stage = writeAndOpen(merge, tmp.path() + QString::fromUtf8(mode.first), mode.second);
        ASSERT_TRUE(bool(stage)) << mode.first;
        const PXR_NS::UsdGeomPrimvar st = stOf(stage);
        EXPECT_TRUE(st.GetAttr() && st.HasValue()) << mode.first << ": not baked";
        const PXR_NS::UsdPrim user = stage->GetPrimAtPath(PXR_NS::SdfPath("/Card1/Projection/CyclesUser"));
        ASSERT_TRUE(user.IsValid()) << mode.first;
        PXR_NS::TfToken id;
        EXPECT_TRUE(PXR_NS::UsdShadeShader(user).GetShaderId(&id)) << mode.first;
        EXPECT_EQ(std::string("UsdPrimvarReader_float2"), id.GetString()) << mode.first;
        for (const PXR_NS::UsdPrim& child : stage->GetPrimAtPath(PXR_NS::SdfPath("/Card1/Projection")).GetChildren()) {
            EXPECT_FALSE(child.GetCustomDataByKey(PXR_NS::TfToken(kSceneProjectionNetworkMark)).IsHolding<bool>()) << mode.first << " keeps " << child.GetName().GetString();
        }
    }
}

// Curves keep Storm's projection unbaked, read through the frame primvars; a layered export of
// them with the camera named by path keeps that and nothing of the other delegates' networks.
TEST_F(USDWriteProjectionTest, AnUnbakedProjectionWithADeferredCameraExportsStormsAlone)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        const PXR_NS::UsdGeomBasisCurves curves = PXR_NS::UsdGeomBasisCurves::Define(file, PXR_NS::SdfPath("/Curves"));
        curves.CreateCurveVertexCountsAttr().Set(PXR_NS::VtIntArray(1, 4));
        curves.CreatePointsAttr().Set(framePoints(0.f));
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr assign = createHeldAssignOf(source, "/Curves");
    ASSERT_TRUE(bool(assign));
    camera->setScriptName("Camera1");
    projector->disconnectInput(kUSDProject3DInputCamera);
    getKnob<KnobString>(projector, kUSDProject3DParamCameraPath)->setValue("/Camera1");
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    ASSERT_TRUE(bool(merge));
    ASSERT_TRUE(merge->connectInput(assign, 0));
    ASSERT_TRUE(merge->connectInput(camera, 1));

    const QString dir = tmp.path() + QString::fromUtf8("/out");
    const PXR_NS::UsdStageRefPtr stage = writeAndOpen(merge, dir, USDWrite::eExportModeLayered);
    ASSERT_TRUE(bool(stage));
    for (const std::pair<const QString, QByteArray>& file : fileContents(dir)) {
        for (const char* needle : { "cycles:", "moonray:", "cycles_", "AttributeMap", "OpMap" }) {
            EXPECT_FALSE(file.second.contains(needle)) << file.first.toStdString() << " holds " << needle;
        }
    }
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/Curves"));
    ASSERT_TRUE(bool(prim));
    const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial();
    ASSERT_TRUE(bool(material));
    SceneGeometryProjection projection;
    ASSERT_TRUE(SceneNodeAuthoring::readGeometryProjection(material.GetPrim(), &projection));
    const PXR_NS::UsdGeomPrimvarsAPI primvars(prim);
    const PXR_NS::UsdGeomPrimvar frame = primvars.GetPrimvar(PXR_NS::TfToken(projection.framePrimvar));
    EXPECT_TRUE(frame.GetAttr() && frame.HasValue());
    for (int column = 0; column < 3; ++column) {
        EXPECT_FALSE(bool(primvars.GetPrimvar(PXR_NS::TfToken(SceneProjectionCameras::frameColumnPrimvar(projection.framePrimvar, column))).GetAttr())) << column;
    }
    for (int part = 0; part < 4; ++part) {
        EXPECT_FALSE(bool(primvars.GetPrimvar(PXR_NS::TfToken(SceneProjectionCameras::moonRayFramePrimvar(projection.framePrimvar, part))).GetAttr())) << part;
    }
    for (const char* context : { "cycles", "moonray" }) {
        EXPECT_FALSE(bool(material.GetSurfaceOutput(PXR_NS::TfToken(context)))) << context;
    }
    for (const PXR_NS::UsdPrim& child : material.GetPrim().GetChildren()) {
        EXPECT_FALSE(child.GetCustomDataByKey(PXR_NS::TfToken(kSceneProjectionNetworkMark)).IsHolding<bool>()) << child.GetName().GetString();
    }
}

TEST_F(USDWriteProjectionTest, AProjectionBoundToNothingWarns)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(bool(projector));
    NodePtr writer = createWriter(projector, tmp.path() + QString::fromUtf8("/scene.usda"), USDWrite::eExportModeLayered, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));

    ASSERT_TRUE(writer->hasPersistentMessage());
    const QString message = messageOf(writer);
    EXPECT_TRUE(message.contains(QString::fromUtf8("Project1"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("bound to no geometry"))) << message.toStdString();
}

TEST_F(USDWriteProjectionTest, ControlsTheBakeCannotHonourWarn)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(bool(card));
    getKnob<KnobChoice>(projector, kUSDProject3DParamProjectOn)->setValue((int)USDProject3D::eProjectOnFront);
    getKnob<KnobBool>(projector, kUSDProject3DParamClipNearFar)->setValue(true);
    getKnob<KnobChoice>(projector, kUSDProject3DParamOutside)->setValue((int)USDProject3D::eOutsideTransparent);
    NodePtr writer = createWriter(card, tmp.path() + QString::fromUtf8("/scene.usda"), USDWrite::eExportModeLayered, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));

    ASSERT_TRUE(writer->hasPersistentMessage());
    const QString message = messageOf(writer);
    EXPECT_TRUE(message.contains(QString::fromUtf8("Project On"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("Clip Near Far"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("Outside"))) << message.toStdString();
}

// compose() resolves a camera named by path into a layer of its own, which a layered write does
// not write.
TEST_F(USDWriteProjectionTest, ALayeredWriteHoldsTheResolvedCameraOfAnUnbakedProjection)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(bool(projector));
    camera->setScriptName("Camera1");
    projector->disconnectInput(kUSDProject3DInputCamera);
    getKnob<KnobString>(projector, kUSDProject3DParamCameraPath)->setValue("/Camera1");
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    ASSERT_TRUE(bool(merge));
    ASSERT_TRUE(merge->connectInput(projector, 0));
    ASSERT_TRUE(merge->connectInput(camera, 1));
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(merge, path, USDWrite::eExportModeLayered, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));

    const auto matrixOf = [](const PXR_NS::UsdStageRefPtr& stage) {
        PXR_NS::GfMatrix4d matrix(0.);
        bool found = false;
        if (stage) {
            for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
                if (prim.GetAttribute(PXR_NS::TfToken(kUSDProject3DAttrCamera))) {
                    found = PXR_NS::UsdShadeShader(prim).GetInput(PXR_NS::TfToken(kUSDProject3DInputWorldToProjector)).Get(&matrix);
                }
            }
        }
        EXPECT_TRUE(found);

        return matrix;
    };
    const PXR_NS::GfMatrix4d resolved = matrixOf(composeOutput(merge));
    EXPECT_FALSE(PXR_NS::GfIsClose(resolved, PXR_NS::GfMatrix4d(1.), 1e-6));
    EXPECT_FALSE(PXR_NS::GfIsClose(resolved, PXR_NS::GfMatrix4d(0.), 1e-6));
    EXPECT_TRUE(PXR_NS::GfIsClose(resolved, matrixOf(PXR_NS::UsdStage::Open(path.toStdString())), 1e-9));
}

TEST_F(USDWriteProjectionTest, AMovingCameraBakesUVsPerFrame)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(bool(card));
    KnobDouble* translate = getKnob<KnobDouble>(camera, kSceneParamTranslate);
    translate->setValueAtTime(1., 0., ViewSpec::all(), 0);
    translate->setValueAtTime(3., 0.5, ViewSpec::all(), 0);
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(card, path, USDWrite::eExportModeLayered, 1, 3);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3));

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPrimvar st = stOf(stage);
    ASSERT_TRUE(bool(st));
    std::vector<double> times;
    ASSERT_TRUE(st.GetAttr().GetTimeSamples(&times));
    ASSERT_EQ((std::size_t)3, times.size());
    // The camera half a unit right at the last frame: the card a quarter of the frame left.
    PXR_NS::VtVec2fArray first, last;
    ASSERT_TRUE(st.ComputeFlattened(&first, PXR_NS::UsdTimeCode(times.front())));
    ASSERT_TRUE(st.ComputeFlattened(&last, PXR_NS::UsdTimeCode(times.back())));
    ASSERT_EQ(first.size(), last.size());
    for (std::size_t i = 0; i < first.size(); ++i) {
        EXPECT_NEAR(first[i][0] - 0.25f, last[i][0], 1e-4f) << i;
        EXPECT_NEAR(first[i][1], last[i][1], 1e-4f) << i;
    }
}

// Per-vertex UVs on a tilted coarse card are not the live projection between its vertices; the export
// takes them as they are, without a warning.
TEST_F(USDWriteProjectionTest, ATiltedCoarseCardBakesWithoutAWarning)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(bool(card));
    getKnob<KnobDouble>(card, kSceneParamRotate)->setValue(60., ViewSpec::all(), 1);
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(card, path, USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));
    EXPECT_FALSE(writer->hasPersistentMessage()) << messageOf(writer).toStdString();
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(bool(stOf(stage)));
}

// In Geometry space with the camera held, the bake keeps the card's UVs where the projection put them
// at the hold frame, however the card moves after it.
TEST_F(USDWriteProjectionTest, AHeldGeometrySpaceProjectionBakesUVsThatStickToTheCard)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(projector && card);
    getKnob<KnobChoice>(projector, kUSDProject3DParamProjectionSpace)->setValue((int)USDProject3D::eProjectionSpaceGeometry);
    getKnob<KnobBool>(projector, kUSDProject3DParamUseFrameHold)->setValue(true);
    getKnob<KnobDouble>(projector, kUSDProject3DParamFrameHold)->setValue(1.);
    KnobDouble* translate = getKnob<KnobDouble>(card, kSceneParamTranslate);
    translate->setValueAtTime(1., 0., ViewSpec::all(), 0);
    translate->setValueAtTime(3., 0.5, ViewSpec::all(), 0);
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(card, path, USDWrite::eExportModeFlattened, 1, 3);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3));

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPrimvar st = stOf(stage);
    ASSERT_TRUE(bool(st));
    // The card moved a quarter of the frame right by the last frame: in World space its UVs would
    // span 0.25 to 1.25 there.
    for (const double time : { 1., 3. }) {
        const std::pair<PXR_NS::GfVec2f, PXR_NS::GfVec2f> bounds = boundsOf(st, PXR_NS::UsdTimeCode(time));
        EXPECT_NEAR(0.f, bounds.first[0], 1e-4f) << time;
        EXPECT_NEAR(0.f, bounds.first[1], 1e-4f) << time;
        EXPECT_NEAR(1.f, bounds.second[0], 1e-4f) << time;
        EXPECT_NEAR(1.f, bounds.second[1], 1e-4f) << time;
    }
}

// Each mesh bakes from its own placement, as a direct connection to it does, and the export holds
// nothing of how Storm read those placements.
TEST_F(USDWriteProjectionTest, OneProjectionOnTwoCardsApartBakesEachFromItsOwnPlacement)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(projector && card);
    getKnob<KnobChoice>(projector, kUSDProject3DParamProjectionSpace)->setValue((int)USDProject3D::eProjectionSpaceGeometry);
    getKnob<KnobBool>(projector, kUSDProject3DParamUseFrameHold)->setValue(true);
    getKnob<KnobDouble>(projector, kUSDProject3DParamFrameHold)->setValue(1.);
    NodePtr other = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    NodePtr assign = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));
    ASSERT_TRUE(other && merge && assign);
    other->setScriptName("Card2");
    KnobDouble* translate = getKnob<KnobDouble>(card, kSceneParamTranslate);
    translate->setValueAtTime(1., 0., ViewSpec::all(), 0);
    translate->setValueAtTime(3., 0.5, ViewSpec::all(), 0);
    KnobDouble* otherTranslate = getKnob<KnobDouble>(other, kSceneParamTranslate);
    otherTranslate->setValueAtTime(1., 0.5, ViewSpec::all(), 0);
    otherTranslate->setValueAtTime(3., 0.25, ViewSpec::all(), 0);
    ASSERT_TRUE(merge->connectInput(card, 0));
    ASSERT_TRUE(merge->connectInput(other, 1));

    const auto check = [&](const NodePtr& input, const char* name, USDWrite::ExportModeEnum mode) {
        const QString dir = tmp.path() + QLatin1Char('/') + QString::fromUtf8(name);
        ASSERT_TRUE(QDir().mkpath(dir));
        const QString path = dir + QString::fromUtf8("/scene.usda");
        NodePtr writer = createWriter(input, path, mode, 1, 3);
        ASSERT_TRUE(writer && getWriter(writer));
        ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3)) << name;
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        ASSERT_TRUE(bool(stage)) << name;
        // A quarter of the frame is 0.5 world units: the second card starts that far right of the first.
        const std::pair<const char*, float> cards[] = { std::make_pair("/Card1", 0.f), std::make_pair("/Card2", 0.25f) };
        for (const std::pair<const char*, float>& expected : cards) {
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(expected.first));
            ASSERT_TRUE(bool(prim)) << name << " " << expected.first;
            const PXR_NS::UsdGeomPrimvar st = PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(PXR_NS::TfToken("st"));
            ASSERT_TRUE(bool(st)) << name << " " << expected.first;
            for (const double time : { 1., 3. }) {
                const std::pair<PXR_NS::GfVec2f, PXR_NS::GfVec2f> bounds = boundsOf(st, PXR_NS::UsdTimeCode(time));
                EXPECT_NEAR(expected.second, bounds.first[0], 1e-4f) << name << " " << expected.first << " at " << time;
                EXPECT_NEAR(expected.second + 1.f, bounds.second[0], 1e-4f) << name << " " << expected.first << " at " << time;
                EXPECT_NEAR(0.f, bounds.first[1], 1e-4f) << name << " " << expected.first << " at " << time;
                EXPECT_NEAR(1.f, bounds.second[1], 1e-4f) << name << " " << expected.first << " at " << time;
            }
        }
        for (const std::pair<const QString, QByteArray>& file : fileContents(dir)) {
            for (const char* needle : { "natronProjectionFrame", kUSDProject3DFrameReaderName, kUSDProject3DInputGeometryFrame, kUSDProject3DAttrFrameHold }) {
                EXPECT_FALSE(file.second.contains(needle)) << name << " " << file.first.toStdString() << " holds " << needle;
            }
        }
    };

    ASSERT_TRUE(other->connectInput(projector, 0));
    check(merge, "direct", USDWrite::eExportModeFlattened);

    card->disconnectInput(0);
    other->disconnectInput(0);
    getKnob<KnobString>(assign, kUSDAssignMaterialParamPrimPattern)->setValue("/Card1 /Card2");
    ASSERT_TRUE(assign->connectInput(merge, kUSDAssignMaterialInputScene));
    ASSERT_TRUE(assign->connectInput(projector, kUSDAssignMaterialInputMaterial));
    check(assign, "flattened", USDWrite::eExportModeFlattened);
    check(assign, "layered", USDWrite::eExportModeLayered);
}

TEST_F(USDWriteProjectionTest, ADeformingMeshBakesOneSetOfUVsFromItsPointsAtTheHold)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        const PXR_NS::UsdGeomMesh mesh = defineFrameQuad(file, "/Moving");
        mesh.CreatePointsAttr().Set(framePoints(0.f), PXR_NS::UsdTimeCode(1.));
        mesh.CreatePointsAttr().Set(framePoints(1.f), PXR_NS::UsdTimeCode(3.));
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr assign = createHeldAssignOf(source, "/Moving");
    ASSERT_TRUE(bool(assign));

    const std::pair<const char*, USDWrite::ExportModeEnum> modes[] = {
        std::make_pair("flattened", USDWrite::eExportModeFlattened),
        std::make_pair("layered", USDWrite::eExportModeLayered),
    };
    for (const std::pair<const char*, USDWrite::ExportModeEnum>& mode : modes) {
        const QString dir = tmp.path() + QLatin1Char('/') + QString::fromUtf8(mode.first);
        const PXR_NS::UsdStageRefPtr stage = writeAndOpen(assign, dir, mode.second);
        ASSERT_TRUE(bool(stage)) << mode.first;
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/Moving"));
        ASSERT_TRUE(bool(prim)) << mode.first;
        expectFrameQuadUVs(prim, PXR_NS::UsdGeomTokens->faceVarying, mode.first);
        PXR_NS::VtVec3fArray moved;
        ASSERT_TRUE(PXR_NS::UsdGeomMesh(prim).GetPointsAttr().Get(&moved, PXR_NS::UsdTimeCode(3.))) << mode.first;
        ASSERT_EQ((std::size_t)4, moved.size()) << mode.first;
        EXPECT_NEAR(0.f, moved[0][0], 1e-5f) << mode.first;
        expectNoProjectionData(dir, mode.first);
    }
}

// A box from z = 0 to z = 4 around the projector, which sits at z = 50 / 18: its z = 0 cap faces
// the projector inside the frame, on tile 1001; its z = 4 cap is behind the projector, on tile
// 1002; its sides keep to the lower left of tile 1001.
// zOffset moves its points along z.
static void
defineUdimBox(const PXR_NS::UsdStageRefPtr& stage,
              const char* path,
              float zOffset = 0.f)
{
    PXR_NS::UsdGeomMesh mesh = PXR_NS::UsdGeomMesh::Define(stage, PXR_NS::SdfPath(path));
    PXR_NS::VtVec3fArray points(8);
    for (int i = 0; i < 8; ++i) {
        points[i] = PXR_NS::GfVec3f((i & 1) ? 0.5f : -0.5f, (i & 2) ? 0.5f : -0.5f, ((i & 4) ? 4.f : 0.f) + zOffset);
    }
    const int faces[6][4] = { { 0, 1, 3, 2 }, { 4, 5, 7, 6 }, { 0, 2, 6, 4 }, { 1, 5, 7, 3 }, { 0, 4, 5, 1 }, { 2, 3, 7, 6 } };
    PXR_NS::VtIntArray indices;
    PXR_NS::VtVec2fArray st;
    for (int f = 0; f < 6; ++f) {
        float u0 = 0.5f, v0 = 0.5f, u1 = 1.f, v1 = 1.f;
        if (f == 1) {
            u0 = 1.f;
            v0 = 0.f;
            u1 = 2.f;
        } else if (f > 1) {
            u0 = 0.1f * (float)(f - 2);
            v0 = 0.f;
            u1 = u0 + 0.08f;
            v1 = 0.4f;
        }
        const PXR_NS::GfVec2f corners[4] = { PXR_NS::GfVec2f(u0, v0), PXR_NS::GfVec2f(u1, v0), PXR_NS::GfVec2f(u1, v1), PXR_NS::GfVec2f(u0, v1) };
        for (int c = 0; c < 4; ++c) {
            indices.push_back(faces[f][c]);
            st.push_back(corners[c]);
        }
    }
    mesh.CreatePointsAttr().Set(points);
    mesh.CreateFaceVertexCountsAttr().Set(PXR_NS::VtIntArray(6, 4));
    mesh.CreateFaceVertexIndicesAttr().Set(indices);
    PXR_NS::UsdGeomPrimvarsAPI(mesh.GetPrim()).CreatePrimvar(PXR_NS::TfToken("st"), PXR_NS::SdfValueTypeNames->TexCoord2fArray, PXR_NS::UsdGeomTokens->faceVarying).Set(st);
}

// The RGBA of one texel of a baked tile.
static PXR_NS::GfVec4f
bakedTexel(const QString& path,
           int size,
           int x,
           int y)
{
    std::vector<float> rgba;
    bool resampled = false;
    std::string error;

    EXPECT_TRUE(MaterialBake::readBaseTile(path.toStdString(), size, &rgba, &resampled, &error)) << path.toStdString() << ": " << error;
    EXPECT_FALSE(resampled);
    if (rgba.size() != (std::size_t)size * size * 4) {
        ADD_FAILURE() << path.toStdString() << " holds " << rgba.size() << " values";

        return PXR_NS::GfVec4f(-1.f);
    }
    const std::size_t i = ((std::size_t)y * size + x) * 4;

    return PXR_NS::GfVec4f(rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3]);
}

// With Bake To Texture on, a mesh with UVs of its own keeps them and reads the projection from
// UDIM tiles baked through them; off, the projection is baked to UVs written over them.
TEST_F(USDWriteProjectionTest, BakeToTextureBakesAMeshWithItsOwnUVsToUdimTiles)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        defineUdimBox(file, "/Box");
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    PXR_NS::VtVec2fArray authored;
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::Open(source.toStdString());
        ASSERT_TRUE(bool(file));
        ASSERT_TRUE(PXR_NS::UsdGeomPrimvarsAPI(file->GetPrimAtPath(PXR_NS::SdfPath("/Box"))).GetPrimvar(PXR_NS::TfToken("st")).ComputeFlattened(&authored));
        ASSERT_EQ((std::size_t)24, authored.size());
    }
    NodePtr assign = createHeldAssignOf(source, "/Box");
    ASSERT_TRUE(bool(assign));
    KnobColor* colour = getKnob<KnobColor>(plate, kConstantParamColor);
    ASSERT_NE(colour, nullptr);
    const double plateColour[4] = { 0.25, 0.5, 0.75, 0.5 };
    for (int c = 0; c < 4; ++c) {
        colour->setValue(plateColour[c], ViewSpec::all(), c);
    }
    getKnob<KnobChoice>(projector, kUSDProject3DParamOutside)->setValue((int)USDProject3D::eOutsideBlack);

    const int resolution = 64;
    for (const bool bake : { false, true }) {
        const char* what = bake ? "on" : "off";
        const QString dir = tmp.path() + QString::fromUtf8(bake ? "/on" : "/off");
        ASSERT_TRUE(QDir().mkpath(dir));
        const QString path = dir + QString::fromUtf8("/scene.usda");
        NodePtr writer = createWriter(assign, path, USDWrite::eExportModeFlattened, 1, 3);
        ASSERT_TRUE(writer && getWriter(writer));
        KnobBool* bakeToTexture = getKnob<KnobBool>(writer, kUSDWriteParamBakeToTexture);
        KnobOutputFile* bakeTexturePath = getKnob<KnobOutputFile>(writer, kUSDWriteParamBakeTexturePath);
        KnobChoice* bakeGrouping = getKnob<KnobChoice>(writer, kUSDWriteParamBakeGrouping);
        KnobInt* bakeResolution = getKnob<KnobInt>(writer, kUSDWriteParamBakeResolution);
        ASSERT_NE(bakeToTexture, nullptr);
        ASSERT_NE(bakeTexturePath, nullptr);
        ASSERT_NE(bakeGrouping, nullptr);
        ASSERT_NE(bakeResolution, nullptr);
        EXPECT_EQ(std::string("Bake To Texture"), bakeToTexture->getLabel());
        EXPECT_EQ(std::string("Bake Texture Path"), bakeTexturePath->getLabel());
        EXPECT_EQ(std::string("Bake Grouping"), bakeGrouping->getLabel());
        EXPECT_EQ(std::string("Bake Resolution"), bakeResolution->getLabel());
        EXPECT_FALSE(bakeToTexture->getValue());
        EXPECT_EQ(std::string("<file>_textures/<group>/proj.<UDIM>.exr"), bakeTexturePath->getValue());
        EXPECT_EQ((int)USDWrite::eBakeGroupingPerMesh, bakeGrouping->getValue());
        EXPECT_EQ(2, bakeGrouping->getNumEntries());
        EXPECT_FALSE(bakeTexturePath->getHintToolTip().empty());
        EXPECT_FALSE(bakeGrouping->getHintToolTip().empty());
        EXPECT_FALSE(bakeTexturePath->isEnabled(0));
        EXPECT_FALSE(bakeGrouping->isEnabled(0));
        EXPECT_FALSE(bakeResolution->isEnabled(0));
        bakeToTexture->setValue(bake);
        EXPECT_EQ(bake, bakeTexturePath->isEnabled(0)) << what;
        EXPECT_EQ(bake, bakeGrouping->isEnabled(0)) << what;
        EXPECT_EQ(bake, bakeResolution->isEnabled(0)) << what;
        bakeResolution->setValue(resolution);

        ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3)) << what;
        const QString message = messageOf(writer);
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        ASSERT_TRUE(bool(stage)) << what;
        const PXR_NS::UsdPrim box = stage->GetPrimAtPath(PXR_NS::SdfPath("/Box"));
        ASSERT_TRUE(bool(box)) << what;
        const PXR_NS::UsdGeomPrimvar st = PXR_NS::UsdGeomPrimvarsAPI(box).GetPrimvar(PXR_NS::TfToken("st"));
        ASSERT_TRUE(bool(st)) << what;
        EXPECT_EQ((std::size_t)0, st.GetAttr().GetNumTimeSamples()) << what;
        PXR_NS::VtVec2fArray uvs;
        ASSERT_TRUE(st.ComputeFlattened(&uvs)) << what;
        const QString tile1001 = dir + QString::fromUtf8("/scene.usda_textures/Box/proj.1001.exr");
        const QString tile1002 = dir + QString::fromUtf8("/scene.usda_textures/Box/proj.1002.exr");

        if (!bake) {
            EXPECT_NE(authored, uvs) << "the projection's UVs replace the box's own";
            EXPECT_FALSE(QFileInfo::exists(tile1001));
            EXPECT_FALSE(QFileInfo::exists(tile1002));
            bakeToTexture->setValue(true);
            EXPECT_TRUE(bakeTexturePath->isEnabled(0));
            EXPECT_TRUE(bakeResolution->isEnabled(0));
            bakeToTexture->setValue(false);
            EXPECT_FALSE(bakeTexturePath->isEnabled(0));
            EXPECT_FALSE(bakeResolution->isEnabled(0));
            continue;
        }

        EXPECT_EQ(authored, uvs) << "the box's own UVs are written as they were";
        EXPECT_FALSE(message.contains(QString::fromUtf8("behind"))) << message.toStdString();
        EXPECT_EQ(QStringList() << QString::fromUtf8("proj.1001.exr") << QString::fromUtf8("proj.1002.exr"),
                  fileNames(dir + QString::fromUtf8("/scene.usda_textures/Box")));

        // The plate's pixels are premultiplied, so the files hold their straight colour with the alpha, which the surface reads as opacity.
        const double expectedTexel[4] = { plateColour[0] / plateColour[3], plateColour[1] / plateColour[3], plateColour[2] / plateColour[3], plateColour[3] };
        const PXR_NS::GfVec4f front = bakedTexel(tile1001, resolution, resolution * 3 / 4, resolution * 3 / 4);
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(expectedTexel[c], front[c], 1e-3f) << "channel " << c;
        }
        // Behind the projector, Outside Black.
        const PXR_NS::GfVec4f back = bakedTexel(tile1002, resolution, resolution / 2, resolution / 2);
        EXPECT_NEAR(0.f, back[0], 1e-5f);
        EXPECT_NEAR(0.f, back[1], 1e-5f);
        EXPECT_NEAR(0.f, back[2], 1e-5f);
        EXPECT_NEAR(1.f, back[3], 1e-5f);

        const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(box).ComputeBoundMaterial();
        ASSERT_TRUE(bool(material));
        const PXR_NS::UsdShadeShader surface = material.ComputeSurfaceSource();
        ASSERT_TRUE(bool(surface));
        PXR_NS::TfToken id;
        ASSERT_TRUE(surface.GetShaderId(&id));
        EXPECT_EQ(std::string("UsdPreviewSurface"), id.GetString());
        PXR_NS::UsdShadeConnectableAPI texture;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        ASSERT_TRUE(surface.GetInput(PXR_NS::TfToken("emissiveColor")).GetConnectedSource(&texture, &sourceName, &sourceType));
        EXPECT_EQ(std::string("rgb"), sourceName.GetString());
        const PXR_NS::UsdShadeShader textureShader(texture.GetPrim());
        PXR_NS::SdfAssetPath file;
        ASSERT_TRUE(textureShader.GetInput(PXR_NS::TfToken("file")).Get(&file));
        EXPECT_EQ(std::string("./scene.usda_textures/Box/proj.<UDIM>.exr"), file.GetAssetPath());
        EXPECT_EQ((std::size_t)0, textureShader.GetInput(PXR_NS::TfToken("file")).GetAttr().GetNumTimeSamples());
        PXR_NS::UsdShadeConnectableAPI reader;
        ASSERT_TRUE(textureShader.GetInput(PXR_NS::TfToken("st")).GetConnectedSource(&reader, &sourceName, &sourceType));
        std::string varname;
        ASSERT_TRUE(PXR_NS::UsdShadeShader(reader.GetPrim()).GetInput(PXR_NS::TfToken("varname")).Get(&varname));
        EXPECT_EQ(std::string("st"), varname);
        expectNoProjectionData(dir, what);
    }
}

// Two meshes under one projection, so bound to one material, both laid out over tile 1001. Per
// Mesh, each bakes files of its own, read by a material of its own: the box facing the projector
// holds the plate, the one wholly behind it Outside Black. Per Material, they bake into one set
// named after the material, which reads it.
TEST_F(USDWriteProjectionTest, BakeGroupingBakesEachMeshOrEachMaterialIntoFilesOfItsOwn)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        defineUdimBox(file, "/Box");
        PXR_NS::UsdGeomXform::Define(file, PXR_NS::SdfPath("/Far"));
        defineUdimBox(file, "/Far/Box", 10.f);
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr assign = createHeldAssignOf(source, "/Box /Far/Box");
    ASSERT_TRUE(bool(assign));
    KnobColor* colour = getKnob<KnobColor>(plate, kConstantParamColor);
    ASSERT_NE(colour, nullptr);
    const double plateColour[4] = { 0.25, 0.5, 0.75, 0.5 };
    for (int c = 0; c < 4; ++c) {
        colour->setValue(plateColour[c], ViewSpec::all(), c);
    }
    getKnob<KnobChoice>(projector, kUSDProject3DParamOutside)->setValue((int)USDProject3D::eOutsideBlack);

    const auto fileOf = [](const PXR_NS::UsdShadeMaterial& material) {
        const PXR_NS::UsdShadeShader surface = material.ComputeSurfaceSource();
        PXR_NS::UsdShadeConnectableAPI texture;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        PXR_NS::SdfAssetPath file;
        if (surface && surface.GetInput(PXR_NS::TfToken("emissiveColor")).GetConnectedSource(&texture, &sourceName, &sourceType)) {
            PXR_NS::UsdShadeShader(texture.GetPrim()).GetInput(PXR_NS::TfToken("file")).Get(&file);
        }

        return file.GetAssetPath();
    };
    const int resolution = 64;
    for (const bool perMaterial : { false, true }) {
        const char* what = perMaterial ? "per material" : "per mesh";
        const QString dir = tmp.path() + QString::fromUtf8(perMaterial ? "/material" : "/mesh");
        ASSERT_TRUE(QDir().mkpath(dir));
        const QString path = dir + QString::fromUtf8("/scene.usda");
        NodePtr writer = createWriter(assign, path, USDWrite::eExportModeFlattened, 1, 3);
        ASSERT_TRUE(writer && getWriter(writer));
        KnobBool* bakeToTexture = getKnob<KnobBool>(writer, kUSDWriteParamBakeToTexture);
        KnobChoice* bakeGrouping = getKnob<KnobChoice>(writer, kUSDWriteParamBakeGrouping);
        KnobInt* bakeResolution = getKnob<KnobInt>(writer, kUSDWriteParamBakeResolution);
        ASSERT_NE(bakeToTexture, nullptr);
        ASSERT_NE(bakeGrouping, nullptr);
        ASSERT_NE(bakeResolution, nullptr);
        bakeToTexture->setValue(true);
        bakeGrouping->setValue((int)(perMaterial ? USDWrite::eBakeGroupingPerMaterial : USDWrite::eBakeGroupingPerMesh));
        bakeResolution->setValue(resolution);

        ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3)) << what << ": " << messageOf(writer).toStdString();
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        ASSERT_TRUE(bool(stage)) << what;
        const auto materialOf = [&stage](const char* prim) {
            return PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath(prim))).ComputeBoundMaterial();
        };
        const PXR_NS::UsdShadeMaterial facing = materialOf("/Box");
        const PXR_NS::UsdShadeMaterial behind = materialOf("/Far/Box");
        ASSERT_TRUE(bool(facing)) << what;
        ASSERT_TRUE(bool(behind)) << what;
        const QDir textures(dir + QString::fromUtf8("/scene.usda_textures"));
        const QStringList tiles = QStringList() << QString::fromUtf8("proj.1001.exr") << QString::fromUtf8("proj.1002.exr");

        if (perMaterial) {
            EXPECT_EQ(facing.GetPath(), behind.GetPath());
            const QString folder = QString::fromStdString(facing.GetPath().GetString().substr(1)).replace(QLatin1Char('/'), QLatin1Char('_'));
            EXPECT_EQ(QStringList() << folder, textures.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name));
            EXPECT_EQ(tiles, fileNames(textures.filePath(folder)));
            EXPECT_EQ("./scene.usda_textures/" + folder.toStdString() + "/proj.<UDIM>.exr", fileOf(facing));
            expectNoProjectionData(dir, what);
            continue;
        }

        EXPECT_EQ(QStringList() << QString::fromUtf8("Box") << QString::fromUtf8("Far_Box"), textures.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name));
        EXPECT_EQ(tiles, fileNames(textures.filePath(QString::fromUtf8("Box"))));
        EXPECT_EQ(tiles, fileNames(textures.filePath(QString::fromUtf8("Far_Box"))));
        // The plate's pixels are premultiplied, so the files hold their straight colour with the alpha.
        const double expectedTexel[4] = { plateColour[0] / plateColour[3], plateColour[1] / plateColour[3], plateColour[2] / plateColour[3], plateColour[3] };
        const PXR_NS::GfVec4f front = bakedTexel(textures.filePath(QString::fromUtf8("Box/proj.1001.exr")), resolution, resolution * 3 / 4, resolution * 3 / 4);
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(expectedTexel[c], front[c], 1e-3f) << "channel " << c;
        }
        const PXR_NS::GfVec4f hidden = bakedTexel(textures.filePath(QString::fromUtf8("Far_Box/proj.1001.exr")), resolution, resolution * 3 / 4, resolution * 3 / 4);
        EXPECT_NEAR(0.f, hidden[0], 1e-5f);
        EXPECT_NEAR(0.f, hidden[1], 1e-5f);
        EXPECT_NEAR(0.f, hidden[2], 1e-5f);
        EXPECT_NEAR(1.f, hidden[3], 1e-5f);

        EXPECT_NE(facing.GetPath(), behind.GetPath());
        EXPECT_NE(std::string::npos, facing.GetPath().GetName().find("_Box_bakedTexture")) << facing.GetPath().GetString();
        EXPECT_EQ(std::string::npos, facing.GetPath().GetName().find("Far")) << facing.GetPath().GetString();
        EXPECT_NE(std::string::npos, behind.GetPath().GetName().find("_Far_Box_bakedTexture")) << behind.GetPath().GetString();
        EXPECT_EQ(std::string("./scene.usda_textures/Box/proj.<UDIM>.exr"), fileOf(facing));
        EXPECT_EQ(std::string("./scene.usda_textures/Far_Box/proj.<UDIM>.exr"), fileOf(behind));
        expectNoProjectionData(dir, what);
    }
}

// An ancestor binding the projection's material strongerThanDescendants would still win over the
// baked mesh's own binding, so the baked mesh is taken by a collection binding on that ancestor,
// and its sibling without UVs of its own keeps the ancestor's binding. A collection of the same
// name already on the ancestor keeps its members out of that binding.
TEST_F(USDWriteProjectionTest, ABakedMeshBeatsAnAncestorBindingStrongerThanItsDescendants)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    // Authors the scene at path with /Group binding bound strongerThanDescendants when it is not empty,
    // and a collection named collision on /Group holding the unbaked quad when that is not empty.
    const auto author = [](const QString& path, const std::string& bound, const std::string& collision) {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(path.toStdString());
        ASSERT_TRUE(bool(file));
        const PXR_NS::UsdGeomXform group = PXR_NS::UsdGeomXform::Define(file, PXR_NS::SdfPath("/Group"));
        defineUdimBox(file, "/Group/Box");
        defineFrameQuad(file, "/Group/Quad").CreatePointsAttr().Set(framePoints(0.f));
        if (!bound.empty()) {
            const PXR_NS::UsdShadeMaterial material(file->DefinePrim(PXR_NS::SdfPath(bound), PXR_NS::TfToken("Material")));
            ASSERT_TRUE(PXR_NS::UsdShadeMaterialBindingAPI::Apply(group.GetPrim()).Bind(material, PXR_NS::UsdShadeTokens->strongerThanDescendants));
        }
        if (!collision.empty()) {
            const PXR_NS::UsdCollectionAPI taken = PXR_NS::UsdCollectionAPI::Apply(group.GetPrim(), PXR_NS::TfToken(collision));
            ASSERT_TRUE(taken.CreateIncludesRel().AddTarget(PXR_NS::SdfPath("/Group/Quad")));
        }
        ASSERT_TRUE(file->GetRootLayer()->Save());
    };
    author(source, std::string(), std::string());
    NodePtr reader;
    NodePtr assign = createHeldAssignOf(source, "/Group/Box", &reader);
    ASSERT_TRUE(bool(assign));
    ASSERT_TRUE(bool(reader));

    // The projection's material has the path the project's scope gives it, which only the scene knows.
    const QString probePath = tmp.path() + QString::fromUtf8("/probe.usda");
    NodePtr probe = createWriter(assign, probePath, USDWrite::eExportModeFlattened, 1, 3);
    ASSERT_TRUE(probe && getWriter(probe));
    ASSERT_EQ(eStatusOK, writeOffMainThread(probe, 1, 3)) << messageOf(probe).toStdString();
    const PXR_NS::UsdStageRefPtr probed = PXR_NS::UsdStage::Open(probePath.toStdString());
    ASSERT_TRUE(bool(probed));
    std::string projectionMaterial;
    for (const PXR_NS::UsdPrim& prim : probed->Traverse()) {
        if (projectionMaterial.empty() && prim.IsA<PXR_NS::UsdShadeMaterial>()) {
            projectionMaterial = prim.GetPath().GetString();
        }
    }
    ASSERT_FALSE(projectionMaterial.empty());

    std::string bakedName;
    for (const bool collide : { false, true }) {
        const QString scene = tmp.path() + QString::fromUtf8(collide ? "/collide.usda" : "/bound.usda");
        author(scene, projectionMaterial, collide ? bakedName : std::string());
        getKnob<KnobFile>(reader, kUSDReadParamFile)->setValue(scene.toStdString());

        const QString path = tmp.path() + QString::fromUtf8(collide ? "/out_collide.usda" : "/out.usda");
        NodePtr writer = createWriter(assign, path, USDWrite::eExportModeFlattened, 1, 3);
        ASSERT_TRUE(writer && getWriter(writer));
        getKnob<KnobBool>(writer, kUSDWriteParamBakeToTexture)->setValue(true);
        getKnob<KnobInt>(writer, kUSDWriteParamBakeResolution)->setValue(64);

        ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3)) << collide << ": " << messageOf(writer).toStdString();
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        ASSERT_TRUE(bool(stage)) << collide;
        const PXR_NS::UsdShadeMaterialBindingAPI groupBinding(stage->GetPrimAtPath(PXR_NS::SdfPath("/Group")));
        ASSERT_TRUE(bool(groupBinding.GetDirectBindingRel())) << collide;
        EXPECT_EQ(PXR_NS::UsdShadeTokens->strongerThanDescendants, PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(groupBinding.GetDirectBindingRel())) << collide;
        const PXR_NS::UsdShadeMaterial group = groupBinding.ComputeBoundMaterial();
        const PXR_NS::UsdShadeMaterial box = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/Group/Box"))).ComputeBoundMaterial();
        const PXR_NS::UsdShadeMaterial quad = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/Group/Quad"))).ComputeBoundMaterial();
        ASSERT_TRUE(bool(group)) << collide;
        ASSERT_TRUE(bool(box)) << collide;
        ASSERT_TRUE(bool(quad)) << collide;
        EXPECT_NE(group.GetPath(), box.GetPath()) << collide;
        EXPECT_NE(std::string::npos, box.GetPath().GetName().find("_bakedTexture")) << box.GetPath().GetString();
        EXPECT_EQ(group.GetPath(), quad.GetPath()) << collide;
        bakedName = box.GetPath().GetName();
    }
}

// A relative Bake Texture Path is relative to File's folder, and the exported scene refers to the
// files relative to itself or by their absolute path as Asset Paths says.
TEST_F(USDWriteProjectionTest, BakedTexturesFollowAssetPaths)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        defineUdimBox(file, "/Box");
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr assign = createHeldAssignOf(source, "/Box");
    ASSERT_TRUE(bool(assign));

    for (const bool absolute : { false, true }) {
        const char* what = absolute ? "absolute" : "relative";
        const QString dir = QDir::cleanPath(tmp.path() + QString::fromUtf8(absolute ? "/absolute/usd" : "/relative/usd"));
        ASSERT_TRUE(QDir().mkpath(dir));
        const QString path = dir + QString::fromUtf8("/scene.usda");
        NodePtr writer = createWriter(assign, path, USDWrite::eExportModeFlattened, 1, 1);
        ASSERT_TRUE(writer && getWriter(writer));
        KnobBool* bakeToTexture = getKnob<KnobBool>(writer, kUSDWriteParamBakeToTexture);
        KnobOutputFile* bakeTexturePath = getKnob<KnobOutputFile>(writer, kUSDWriteParamBakeTexturePath);
        KnobInt* bakeResolution = getKnob<KnobInt>(writer, kUSDWriteParamBakeResolution);
        KnobChoice* pathMode = getKnob<KnobChoice>(writer, kUSDWriteParamPathMode);
        ASSERT_NE(bakeToTexture, nullptr);
        ASSERT_NE(bakeTexturePath, nullptr);
        ASSERT_NE(bakeResolution, nullptr);
        ASSERT_NE(pathMode, nullptr);
        bakeToTexture->setValue(true);
        bakeTexturePath->setValue("../textures/<group>/proj.<UDIM>.exr");
        bakeResolution->setValue(16);
        pathMode->setValue((int)(absolute ? USDWrite::ePathModeAbsolute : USDWrite::ePathModeRelative));

        ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1)) << what << ": " << messageOf(writer).toStdString();
        const QString textures = QDir::cleanPath(dir + QString::fromUtf8("/../textures/Box"));
        EXPECT_EQ(QStringList() << QString::fromUtf8("proj.1001.exr") << QString::fromUtf8("proj.1002.exr"), fileNames(textures)) << what;

        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        ASSERT_TRUE(bool(stage)) << what;
        const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/Box"))).ComputeBoundMaterial();
        ASSERT_TRUE(bool(material)) << what;
        const PXR_NS::UsdShadeShader surface = material.ComputeSurfaceSource();
        ASSERT_TRUE(bool(surface)) << what;
        PXR_NS::UsdShadeConnectableAPI texture;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        ASSERT_TRUE(surface.GetInput(PXR_NS::TfToken("emissiveColor")).GetConnectedSource(&texture, &sourceName, &sourceType)) << what;
        PXR_NS::SdfAssetPath file;
        ASSERT_TRUE(PXR_NS::UsdShadeShader(texture.GetPrim()).GetInput(PXR_NS::TfToken("file")).Get(&file)) << what;
        const std::string expected = absolute ? (textures + QString::fromUtf8("/proj.<UDIM>.exr")).toStdString() : std::string("../textures/Box/proj.<UDIM>.exr");
        EXPECT_EQ(expected, file.GetAssetPath()) << what;
    }
}

// The Bake To Texture settings are part of the background export check: a bad Bake Texture Path
// is the node's error before anything renders it, and it clears as soon as the path is fixed or
// Bake To Texture is turned off.
TEST_F(USDWriteProjectionTest, ABadBakeTexturePathIsTheNodesErrorBeforeARender)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        defineUdimBox(file, "/Box");
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr assign = createHeldAssignOf(source, "/Box");
    ASSERT_TRUE(bool(assign));

    const QString dir = tmp.path() + QString::fromUtf8("/out");
    NodePtr writer = createWriter(assign, dir + QString::fromUtf8("/scene.usda"), USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    KnobBool* bakeToTexture = getKnob<KnobBool>(writer, kUSDWriteParamBakeToTexture);
    KnobOutputFile* bakeTexturePath = getKnob<KnobOutputFile>(writer, kUSDWriteParamBakeTexturePath);
    ASSERT_NE(bakeToTexture, nullptr);
    ASSERT_NE(bakeTexturePath, nullptr);

    const auto pumpUntil = [](const std::function<bool()>& condition) {
        const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!condition() && (std::chrono::steady_clock::now() < end)) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        return condition();
    };
    const auto shown = [&writer]() {
        return writer->hasPersistentMessage() ? messageOf(writer) : QString();
    };
    const auto showsUdimError = [&shown]() {
        return shown().contains(QString::fromUtf8("no <UDIM> token"));
    };

    bakeTexturePath->setValue("<file>_textures/<group>/proj.exr");
    bakeToTexture->setValue(true);
    ASSERT_TRUE(pumpUntil(showsUdimError)) << shown().toStdString();
    EXPECT_TRUE(shown().contains(dir + QString::fromUtf8("/scene.usda_textures/<group>/proj.exr"))) << shown().toStdString();
    EXPECT_EQ(0u, getWriter(writer)->getWriteCount());
    EXPECT_FALSE(QFileInfo::exists(dir));

    bakeTexturePath->setValue("<file>_textures/<group>/proj.<UDIM>.exr");
    EXPECT_TRUE(pumpUntil([&writer]() { return !writer->hasPersistentMessage(); })) << shown().toStdString();

    bakeTexturePath->setValue("<file>_textures/<group>/proj.<UDIM>.tif");
    ASSERT_TRUE(pumpUntil([&shown]() { return shown().contains(QString::fromUtf8("not an OpenEXR file name")); })) << shown().toStdString();
    bakeToTexture->setValue(false);
    EXPECT_TRUE(pumpUntil([&writer]() { return !writer->hasPersistentMessage(); })) << shown().toStdString();

    bakeTexturePath->setValue("<file>_textures/<group>/proj.exr");
    bakeToTexture->setValue(true);
    ASSERT_TRUE(pumpUntil(showsUdimError)) << shown().toStdString();
    EXPECT_EQ(eStatusFailed, writeOffMainThread(writer, 1, 1));
    EXPECT_TRUE(showsUdimError()) << shown().toStdString();
    EXPECT_EQ(0u, getWriter(writer)->getWriteCount());
    EXPECT_FALSE(QFileInfo::exists(dir + QString::fromUtf8("/scene.usda")));
}

// The default Bake Texture Path is named after the whole file name, as live textures are, so that
// outputs differing only in their extension bake into folders of their own.
TEST_F(USDWriteProjectionTest, OutputsSharingAFolderKeepTheirBakesApart)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        defineUdimBox(file, "/Box");
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr assign = createHeldAssignOf(source, "/Box");
    ASSERT_TRUE(bool(assign));

    const QString dir = tmp.path() + QString::fromUtf8("/out");
    const QStringList tiles = QStringList() << QString::fromUtf8("proj.1001.exr") << QString::fromUtf8("proj.1002.exr");
    for (const char* name : { "scene.usda", "scene.usdc" }) {
        const QString path = dir + QLatin1Char('/') + QString::fromUtf8(name);
        NodePtr writer = createWriter(assign, path, USDWrite::eExportModeFlattened, 1, 1);
        ASSERT_TRUE(writer && getWriter(writer)) << name;
        KnobBool* bakeToTexture = getKnob<KnobBool>(writer, kUSDWriteParamBakeToTexture);
        KnobInt* bakeResolution = getKnob<KnobInt>(writer, kUSDWriteParamBakeResolution);
        ASSERT_NE(bakeToTexture, nullptr);
        ASSERT_NE(bakeResolution, nullptr);
        bakeToTexture->setValue(true);
        bakeResolution->setValue(16);
        ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1)) << name << ": " << messageOf(writer).toStdString();

        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        ASSERT_TRUE(bool(stage)) << name;
        const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/Box"))).ComputeBoundMaterial();
        ASSERT_TRUE(bool(material)) << name;
        const PXR_NS::UsdShadeShader surface = material.ComputeSurfaceSource();
        ASSERT_TRUE(bool(surface)) << name;
        PXR_NS::UsdShadeConnectableAPI texture;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        ASSERT_TRUE(surface.GetInput(PXR_NS::TfToken("emissiveColor")).GetConnectedSource(&texture, &sourceName, &sourceType)) << name;
        PXR_NS::SdfAssetPath file;
        ASSERT_TRUE(PXR_NS::UsdShadeShader(texture.GetPrim()).GetInput(PXR_NS::TfToken("file")).Get(&file)) << name;
        EXPECT_EQ("./" + std::string(name) + "_textures/Box/proj.<UDIM>.exr", file.GetAssetPath());
    }
    EXPECT_EQ(tiles, exrNames(dir + QString::fromUtf8("/scene.usda_textures/Box")));
    EXPECT_EQ(tiles, exrNames(dir + QString::fromUtf8("/scene.usdc_textures/Box")));
    EXPECT_FALSE(QFileInfo::exists(dir + QString::fromUtf8("/scene_textures")));
}

TEST_F(USDWriteProjectionTest, ASkinnedMeshBakesOneSetOfUVsFromItsSkinnedPointsAtTheHold)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        PXR_NS::UsdSkelRoot::Define(file, PXR_NS::SdfPath("/Rig"));
        const PXR_NS::UsdSkelSkeleton skeleton = PXR_NS::UsdSkelSkeleton::Define(file, PXR_NS::SdfPath("/Rig/Skeleton"));
        const PXR_NS::VtTokenArray joints(1, PXR_NS::TfToken("Joint"));
        const PXR_NS::VtMatrix4dArray identity(1, PXR_NS::GfMatrix4d(1.));
        skeleton.CreateJointsAttr().Set(joints);
        skeleton.CreateBindTransformsAttr().Set(identity);
        skeleton.CreateRestTransformsAttr().Set(identity);
        const PXR_NS::UsdSkelAnimation animation = PXR_NS::UsdSkelAnimation::Define(file, PXR_NS::SdfPath("/Rig/Skeleton/Animation"));
        animation.CreateJointsAttr().Set(joints);
        animation.CreateRotationsAttr().Set(PXR_NS::VtQuatfArray(1, PXR_NS::GfQuatf(1.f)));
        animation.CreateScalesAttr().Set(PXR_NS::VtVec3hArray(1, PXR_NS::GfVec3h(1.f, 1.f, 1.f)));
        animation.CreateTranslationsAttr().Set(PXR_NS::VtVec3fArray(1, PXR_NS::GfVec3f(0.f)), PXR_NS::UsdTimeCode(1.));
        animation.CreateTranslationsAttr().Set(PXR_NS::VtVec3fArray(1, PXR_NS::GfVec3f(1.f, 0.f, 0.f)), PXR_NS::UsdTimeCode(3.));
        PXR_NS::UsdSkelBindingAPI::Apply(skeleton.GetPrim()).CreateAnimationSourceRel().SetTargets({ animation.GetPath() });
        const PXR_NS::UsdGeomMesh mesh = defineFrameQuad(file, "/Rig/Moving");
        mesh.CreatePointsAttr().Set(framePoints(0.f));
        const PXR_NS::UsdSkelBindingAPI binding = PXR_NS::UsdSkelBindingAPI::Apply(mesh.GetPrim());
        binding.CreateSkeletonRel().SetTargets({ skeleton.GetPath() });
        binding.CreateJointIndicesPrimvar(true, 1).Set(PXR_NS::VtIntArray(1, 0));
        binding.CreateJointWeightsPrimvar(true, 1).Set(PXR_NS::VtFloatArray(1, 1.f));
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr assign = createHeldAssignOf(source, "/Rig/Moving");
    ASSERT_TRUE(bool(assign));

    const QString dir = tmp.path() + QString::fromUtf8("/out");
    const PXR_NS::UsdStageRefPtr stage = writeAndOpen(assign, dir, USDWrite::eExportModeFlattened);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/Rig/Moving"));
    ASSERT_TRUE(bool(prim));
    expectFrameQuadUVs(prim, PXR_NS::UsdGeomTokens->faceVarying, "the skinned mesh");
    expectNoProjectionData(dir, "the skinned mesh");
}

TEST_F(USDWriteProjectionTest, DeformingCurvesAndPointsBakeOneSetOfVertexUVs)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        const PXR_NS::UsdGeomBasisCurves curves = PXR_NS::UsdGeomBasisCurves::Define(file, PXR_NS::SdfPath("/Curves"));
        curves.CreateCurveVertexCountsAttr().Set(PXR_NS::VtIntArray(1, 4));
        curves.CreatePointsAttr().Set(framePoints(0.f), PXR_NS::UsdTimeCode(1.));
        curves.CreatePointsAttr().Set(framePoints(1.f), PXR_NS::UsdTimeCode(3.));
        const PXR_NS::UsdGeomPoints points = PXR_NS::UsdGeomPoints::Define(file, PXR_NS::SdfPath("/Points"));
        points.CreatePointsAttr().Set(framePoints(0.f), PXR_NS::UsdTimeCode(1.));
        points.CreatePointsAttr().Set(framePoints(1.f), PXR_NS::UsdTimeCode(3.));
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr assign = createHeldAssignOf(source, "/Curves /Points");
    ASSERT_TRUE(bool(assign));

    const QString dir = tmp.path() + QString::fromUtf8("/out");
    const PXR_NS::UsdStageRefPtr stage = writeAndOpen(assign, dir, USDWrite::eExportModeFlattened);
    ASSERT_TRUE(bool(stage));
    for (const char* name : { "/Curves", "/Points" }) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(name));
        ASSERT_TRUE(bool(prim)) << name;
        expectFrameQuadUVs(prim, PXR_NS::UsdGeomTokens->vertex, name);
    }
    expectNoProjectionData(dir, "curves and points");
}

// A still prim holds no reference points to bake from, so it keeps the live projection as it always has.
TEST_F(USDWriteProjectionTest, StillCurvesAndPointsStayUnbaked)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        const PXR_NS::UsdGeomBasisCurves curves = PXR_NS::UsdGeomBasisCurves::Define(file, PXR_NS::SdfPath("/Curves"));
        curves.CreateCurveVertexCountsAttr().Set(PXR_NS::VtIntArray(1, 4));
        curves.CreatePointsAttr().Set(framePoints(0.f));
        const PXR_NS::UsdGeomPoints points = PXR_NS::UsdGeomPoints::Define(file, PXR_NS::SdfPath("/Points"));
        points.CreatePointsAttr().Set(framePoints(0.f));
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr assign = createHeldAssignOf(source, "/Curves /Points");
    ASSERT_TRUE(bool(assign));

    const QString dir = tmp.path() + QString::fromUtf8("/out");
    const PXR_NS::UsdStageRefPtr stage = writeAndOpen(assign, dir, USDWrite::eExportModeFlattened);
    ASSERT_TRUE(bool(stage));
    for (const char* name : { "/Curves", "/Points" }) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(name));
        ASSERT_TRUE(bool(prim)) << name;
        const PXR_NS::UsdGeomPrimvar st = PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(PXR_NS::TfToken("st"));
        EXPECT_FALSE(st.GetAttr() && st.HasValue()) << name;
        const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial();
        ASSERT_TRUE(bool(material)) << name;
        SceneGeometryProjection projection;
        EXPECT_TRUE(SceneNodeAuthoring::readGeometryProjection(material.GetPrim(), &projection)) << name;
        const PXR_NS::UsdGeomPrimvar frame = PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(PXR_NS::TfToken(projection.framePrimvar));
        EXPECT_TRUE(frame.GetAttr() && frame.HasValue()) << name;
    }
}

TEST_F(USDWriteProjectionTest, AnExportLeavesAPropertyThatOnlySharesAProjectionPrimvarsName)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string name("natronReferencePointsHold1");
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        const PXR_NS::UsdGeomMesh mesh = defineFrameQuad(file, "/Moving");
        mesh.CreatePointsAttr().Set(framePoints(0.f), PXR_NS::UsdTimeCode(1.));
        mesh.CreatePointsAttr().Set(framePoints(1.f), PXR_NS::UsdTimeCode(3.));
        const PXR_NS::UsdPrim prim = file->DefinePrim(PXR_NS::SdfPath("/Elsewhere"), PXR_NS::TfToken("Scope"));
        PXR_NS::UsdGeomPrimvarsAPI(prim).CreatePrimvar(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->Point3fArray, PXR_NS::UsdGeomTokens->vertex).Set(framePoints(2.f));
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr assign = createHeldAssignOf(source, "/Moving");
    ASSERT_TRUE(bool(assign));

    const std::pair<const char*, USDWrite::ExportModeEnum> modes[] = {
        { "/flattened", USDWrite::eExportModeFlattened },
        { "/layered", USDWrite::eExportModeLayered },
    };
    for (const std::pair<const char*, USDWrite::ExportModeEnum>& mode : modes) {
        const PXR_NS::UsdStageRefPtr stage = writeAndOpen(assign, tmp.path() + QString::fromUtf8(mode.first), mode.second);
        ASSERT_TRUE(bool(stage)) << mode.first;
        const PXR_NS::UsdGeomPrimvar baked = PXR_NS::UsdGeomPrimvarsAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/Moving"))).GetPrimvar(PXR_NS::TfToken(name));
        EXPECT_FALSE(baked.GetAttr() && baked.HasValue()) << mode.first;
        const PXR_NS::UsdGeomPrimvar unrelated = PXR_NS::UsdGeomPrimvarsAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/Elsewhere"))).GetPrimvar(PXR_NS::TfToken(name));
        EXPECT_TRUE(unrelated.GetAttr() && unrelated.HasValue()) << mode.first;
    }
}

TEST_F(USDWriteProjectionTest, ABakedProjectionLosesItsDataWhileAnUnbakedOneKeepsItsOwn)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        const PXR_NS::UsdGeomMesh mesh = defineFrameQuad(file, "/Moving");
        mesh.CreatePointsAttr().Set(framePoints(0.f), PXR_NS::UsdTimeCode(1.));
        mesh.CreatePointsAttr().Set(framePoints(1.f), PXR_NS::UsdTimeCode(3.));
        const PXR_NS::UsdGeomBasisCurves curves = PXR_NS::UsdGeomBasisCurves::Define(file, PXR_NS::SdfPath("/Curves"));
        curves.CreateCurveVertexCountsAttr().Set(PXR_NS::VtIntArray(1, 4));
        curves.CreatePointsAttr().Set(framePoints(0.f));
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr first = createHeldAssignOf(source, "/Moving");
    ASSERT_TRUE(bool(first));
    NodePtr other = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECT3D));
    NodePtr second = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));
    ASSERT_TRUE(other && second);
    other->setScriptName("Project2");
    ASSERT_TRUE(other->connectInput(plate, kUSDProject3DInputImage));
    ASSERT_TRUE(other->connectInput(camera, kUSDProject3DInputCamera));
    getKnob<KnobChoice>(other, kUSDProject3DParamProjectionSpace)->setValue((int)USDProject3D::eProjectionSpaceGeometry);
    getKnob<KnobBool>(other, kUSDProject3DParamUseFrameHold)->setValue(true);
    getKnob<KnobDouble>(other, kUSDProject3DParamFrameHold)->setValue(1.);
    getKnob<KnobString>(second, kUSDAssignMaterialParamPrimPattern)->setValue("/Curves");
    ASSERT_TRUE(second->connectInput(first, kUSDAssignMaterialInputScene));
    ASSERT_TRUE(second->connectInput(other, kUSDAssignMaterialInputMaterial));

    const std::pair<const char*, USDWrite::ExportModeEnum> modes[] = {
        { "/flattened", USDWrite::eExportModeFlattened },
        { "/layered", USDWrite::eExportModeLayered },
    };
    for (const std::pair<const char*, USDWrite::ExportModeEnum>& mode : modes) {
        const PXR_NS::UsdStageRefPtr stage = writeAndOpen(second, tmp.path() + QString::fromUtf8(mode.first), mode.second);
        ASSERT_TRUE(bool(stage)) << mode.first;

        const PXR_NS::UsdPrim moving = stage->GetPrimAtPath(PXR_NS::SdfPath("/Moving"));
        ASSERT_TRUE(bool(moving)) << mode.first;
        for (const PXR_NS::UsdGeomPrimvar& primvar : PXR_NS::UsdGeomPrimvarsAPI(moving).GetPrimvars()) {
            EXPECT_EQ(std::string::npos, primvar.GetPrimvarName().GetString().find("natronProjectionFrame")) << mode.first;
            EXPECT_EQ(std::string::npos, primvar.GetPrimvarName().GetString().find("natronReferencePoints")) << mode.first;
            EXPECT_EQ(std::string::npos, primvar.GetPrimvarName().GetString().find("natronReferencePresent")) << mode.first;
        }
        const PXR_NS::UsdShadeMaterial baked = PXR_NS::UsdShadeMaterialBindingAPI(moving).ComputeBoundMaterial();
        ASSERT_TRUE(bool(baked)) << mode.first;
        EXPECT_FALSE(baked.GetPrim().GetChild(PXR_NS::TfToken(kUSDProject3DFrameReaderName)).IsValid()) << mode.first;
        EXPECT_FALSE(baked.GetPrim().GetChild(PXR_NS::TfToken(kUSDProject3DReferenceReaderName)).IsValid()) << mode.first;

        const PXR_NS::UsdPrim curves = stage->GetPrimAtPath(PXR_NS::SdfPath("/Curves"));
        ASSERT_TRUE(bool(curves)) << mode.first;
        const PXR_NS::UsdShadeMaterial kept = PXR_NS::UsdShadeMaterialBindingAPI(curves).ComputeBoundMaterial();
        ASSERT_TRUE(bool(kept)) << mode.first;
        SceneGeometryProjection projection;
        ASSERT_TRUE(SceneNodeAuthoring::readGeometryProjection(kept.GetPrim(), &projection)) << mode.first;
        const PXR_NS::UsdGeomPrimvar frame = PXR_NS::UsdGeomPrimvarsAPI(curves).GetPrimvar(PXR_NS::TfToken(projection.framePrimvar));
        EXPECT_TRUE(frame.GetAttr() && frame.HasValue()) << mode.first;
        EXPECT_TRUE(kept.GetPrim().GetChild(PXR_NS::TfToken(kUSDProject3DFrameReaderName)).IsValid()) << mode.first;
    }
}

// The mesh bakes under its Full projection, while its Preview one stays a Storm shader because of
// the curves, and both read one primvar on the mesh.
TEST_F(USDWriteProjectionTest, APrimvarSharedByABakedAndAnUnbakedProjectionStays)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString source = tmp.path() + QString::fromUtf8("/source.usda");
    {
        const PXR_NS::UsdStageRefPtr file = PXR_NS::UsdStage::CreateNew(source.toStdString());
        ASSERT_TRUE(bool(file));
        const PXR_NS::UsdGeomMesh mesh = defineFrameQuad(file, "/Moving");
        mesh.CreatePointsAttr().Set(framePoints(0.f), PXR_NS::UsdTimeCode(1.));
        mesh.CreatePointsAttr().Set(framePoints(1.f), PXR_NS::UsdTimeCode(3.));
        const PXR_NS::UsdGeomBasisCurves curves = PXR_NS::UsdGeomBasisCurves::Define(file, PXR_NS::SdfPath("/Curves"));
        curves.CreateCurveVertexCountsAttr().Set(PXR_NS::VtIntArray(1, 4));
        curves.CreatePointsAttr().Set(framePoints(0.f));
        ASSERT_TRUE(file->GetRootLayer()->Save());
    }
    NodePtr first = createHeldAssignOf(source, "/Moving");
    ASSERT_TRUE(bool(first));
    getKnob<KnobChoice>(first, kUSDAssignMaterialParamPurpose)->setValue((int)USDAssignMaterial::ePurposeFull);
    NodePtr other = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPROJECT3D));
    NodePtr second = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));
    ASSERT_TRUE(other && second);
    other->setScriptName("Project2");
    ASSERT_TRUE(other->connectInput(plate, kUSDProject3DInputImage));
    ASSERT_TRUE(other->connectInput(camera, kUSDProject3DInputCamera));
    getKnob<KnobChoice>(other, kUSDProject3DParamProjectionSpace)->setValue((int)USDProject3D::eProjectionSpaceGeometry);
    getKnob<KnobBool>(other, kUSDProject3DParamUseFrameHold)->setValue(true);
    getKnob<KnobDouble>(other, kUSDProject3DParamFrameHold)->setValue(1.);
    getKnob<KnobString>(second, kUSDAssignMaterialParamPrimPattern)->setValue("/Moving /Curves");
    getKnob<KnobChoice>(second, kUSDAssignMaterialParamPurpose)->setValue((int)USDAssignMaterial::ePurposePreview);
    ASSERT_TRUE(second->connectInput(first, kUSDAssignMaterialInputScene));
    ASSERT_TRUE(second->connectInput(other, kUSDAssignMaterialInputMaterial));

    const std::pair<const char*, USDWrite::ExportModeEnum> modes[] = {
        { "/flattened", USDWrite::eExportModeFlattened },
        { "/layered", USDWrite::eExportModeLayered },
    };
    for (const std::pair<const char*, USDWrite::ExportModeEnum>& mode : modes) {
        const PXR_NS::UsdStageRefPtr stage = writeAndOpen(second, tmp.path() + QString::fromUtf8(mode.first), mode.second);
        ASSERT_TRUE(bool(stage)) << mode.first;
        const PXR_NS::UsdPrim moving = stage->GetPrimAtPath(PXR_NS::SdfPath("/Moving"));
        ASSERT_TRUE(bool(moving)) << mode.first;
        const PXR_NS::UsdGeomPrimvarsAPI primvars(moving);
        const PXR_NS::UsdGeomPrimvar frame = primvars.GetPrimvar(PXR_NS::TfToken("natronProjectionFrameHold1"));
        const PXR_NS::UsdGeomPrimvar reference = primvars.GetPrimvar(PXR_NS::TfToken("natronReferencePointsHold1"));
        EXPECT_TRUE(frame.GetAttr() && frame.HasValue()) << mode.first;
        EXPECT_TRUE(reference.GetAttr() && reference.HasValue()) << mode.first;

        const PXR_NS::UsdShadeMaterialBindingAPI binding(moving);
        const PXR_NS::UsdShadeMaterial baked = binding.ComputeBoundMaterial(PXR_NS::UsdShadeTokens->full);
        const PXR_NS::UsdShadeMaterial kept = binding.ComputeBoundMaterial(PXR_NS::UsdShadeTokens->preview);
        ASSERT_TRUE(baked && kept) << mode.first;
        EXPECT_NE(baked.GetPath(), kept.GetPath()) << mode.first;
        EXPECT_FALSE(baked.GetPrim().GetChild(PXR_NS::TfToken(kUSDProject3DFrameReaderName)).IsValid()) << mode.first;
        EXPECT_TRUE(kept.GetPrim().GetChild(PXR_NS::TfToken(kUSDProject3DFrameReaderName)).IsValid()) << mode.first;
        EXPECT_TRUE(kept.GetPrim().GetChild(PXR_NS::TfToken(kUSDProject3DReferenceReaderName)).IsValid()) << mode.first;
    }
}

// The camera's frame is the plate's format: with overscan, the baked UVs reach only the format's part
// of the exported texture, and as UVs cannot crop, the export warns that the overscan shows.
TEST_F(USDWriteProjectionTest, AnOverscanPlateBakesUVsSpanningItsFormat)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(plate && card);
    getKnob<KnobChoice>(plate, kNativeGeneratorParamExtent)->setValue((int)ExtentKnobs::eExtentSize);
    KnobDouble* bottomLeft = getKnob<KnobDouble>(plate, kNativeGeneratorParamBottomLeft);
    KnobDouble* size = getKnob<KnobDouble>(plate, kNativeGeneratorParamSize);
    ASSERT_TRUE(bottomLeft && size);
    bottomLeft->setValue(-200., ViewSpec::all(), 0);
    bottomLeft->setValue(-100., ViewSpec::all(), 1);
    size->setValue(2400., ViewSpec::all(), 0);
    size->setValue(1200., ViewSpec::all(), 1);
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    NodePtr writer = createWriter(card, path, USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));
    ASSERT_TRUE(writer->hasPersistentMessage());
    const QString message = messageOf(writer);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/Project1"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("format"))) << message.toStdString();

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdGeomPrimvar st = stOf(stage);
    ASSERT_TRUE(bool(st));
    const std::pair<PXR_NS::GfVec2f, PXR_NS::GfVec2f> bounds = boundsOf(st);
    EXPECT_NEAR(200.f / 2400.f, bounds.first[0], 1e-4f);
    EXPECT_NEAR(100.f / 1200.f, bounds.first[1], 1e-4f);
    EXPECT_NEAR(2200.f / 2400.f, bounds.second[0], 1e-4f);
    EXPECT_NEAR(1100.f / 1200.f, bounds.second[1], 1e-4f);
    // The exported texture holds the whole data window, overscan included.
    EXPECT_EQ(std::make_pair(2400, 1200), sizeOf(tmp.path() + QString::fromUtf8("/scene.usda_textures/Plate1_rgba.exr")));
}

// Through a lens the baked UVs crop as the render does: with Crop on a point the lens puts beyond
// the format is off the plate, and no warning claims the export shows the overscan; with Crop off
// it finds the plate's data there.
TEST_F(USDWriteProjectionTest, ThroughALensCropDecidesWhetherTheBakedUVsReachTheOverscan)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    createRig();
    ASSERT_TRUE(plate && card && projector);
    getKnob<KnobChoice>(plate, kNativeGeneratorParamExtent)->setValue((int)ExtentKnobs::eExtentSize);
    KnobDouble* bottomLeft = getKnob<KnobDouble>(plate, kNativeGeneratorParamBottomLeft);
    KnobDouble* size = getKnob<KnobDouble>(plate, kNativeGeneratorParamSize);
    ASSERT_TRUE(bottomLeft && size);
    bottomLeft->setValue(-200., ViewSpec::all(), 0);
    bottomLeft->setValue(-100., ViewSpec::all(), 1);
    size->setValue(2400., ViewSpec::all(), 0);
    size->setValue(1200., ViewSpec::all(), 1);
    // Nearer, so the card reaches a tenth of the frame beyond each of its sides, with vertices
    // close enough together that some land in the overscan whichever way the lens bends.
    const double nearer = 1.2;
    getKnob<KnobDouble>(camera, kSceneParamTranslate)->setValue(50. / 18. / nearer, ViewSpec::all(), 2);
    getKnob<KnobInt>(card, kUSDCardParamColumns)->setValue(40);
    getKnob<KnobInt>(card, kUSDCardParamRows)->setValue(20);
    SceneLensMapBake::Request request;
    ASSERT_TRUE(giveCameraALens(card, &request));
    const RectI& format = request.window.format;
    // The plate's format within its 2400 by 1200 data window, as the exported texture spans it.
    const double scale[2] = { 2000. / 2400., 1000. / 1200. };
    const double translation[2] = { 200. / 2400., 100. / 1200. };

    for (const bool crop : { true, false }) {
        getKnob<KnobBool>(projector, kUSDProject3DParamCrop)->setValue(crop);
        const QString path = tmp.path() + QString::fromUtf8(crop ? "/cropped.usda" : "/uncropped.usda");
        NodePtr writer = createWriter(card, path, USDWrite::eExportModeFlattened, 1, 1);
        ASSERT_TRUE(writer && getWriter(writer));
        ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1)) << messageOf(writer).toStdString();
        EXPECT_FALSE(writer->hasPersistentMessage()) << crop << ": " << messageOf(writer).toStdString();

        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        ASSERT_TRUE(bool(stage));
        const PXR_NS::UsdGeomPrimvar st = stOf(stage);
        ASSERT_TRUE(bool(st));
        PXR_NS::VtVec2fArray uvs;
        ASSERT_TRUE(st.ComputeFlattened(&uvs));
        const PXR_NS::UsdGeomMesh mesh(stage->GetPrimAtPath(PXR_NS::SdfPath("/Card1")));
        ASSERT_TRUE(static_cast<bool>(mesh));
        PXR_NS::VtVec3fArray points;
        PXR_NS::VtIntArray indices;
        ASSERT_TRUE(mesh.GetPointsAttr().Get(&points, PXR_NS::UsdTimeCode(1.)));
        ASSERT_TRUE(mesh.GetFaceVertexIndicesAttr().Get(&indices, PXR_NS::UsdTimeCode(1.)));
        ASSERT_EQ(indices.size(), uvs.size());
        ASSERT_GT(uvs.size(), (std::size_t)4);
        const PXR_NS::GfMatrix4d toWorld = PXR_NS::UsdGeomXformCache(PXR_NS::UsdTimeCode(1.)).GetLocalToWorldTransform(mesh.GetPrim());

        std::size_t inOverscan = 0;
        for (std::size_t i = 0; i < uvs.size(); ++i) {
            ASSERT_LT((std::size_t)indices[i], points.size());
            const PXR_NS::GfVec3d world = toWorld.Transform(PXR_NS::GfVec3d(points[indices[i]]));
            const double frameX = 0.5 + world[0] * nearer / 2.;
            const double frameY = 0.5 + world[1] * nearer;
            LensModels::Sample sample;
            ASSERT_TRUE(request.model.map(LensModels::eDirectionDistort, format.x1 + frameX * format.width(), format.y1 + frameY * format.height(), &sample));
            const double u = (sample.x - format.x1) / format.width();
            const double v = (sample.y - format.y1) / format.height();
            const double low = crop ? 0. : -0.1;
            const double high = crop ? 1. : 1.1;
            // On the coverage's border rounding decides which side a vertex is on.
            const double margin = 1e-4;
            if ((std::fabs(u - low) < margin) || (std::fabs(u - high) < margin) || (std::fabs(v - low) < margin) || (std::fabs(v - high) < margin)) {
                continue;
            }
            const bool covered = (u >= low) && (u < high) && (v >= low) && (v < high);
            const double plateU = covered ? u : -16.;
            const double plateV = covered ? v : -16.;
            EXPECT_NEAR(plateU * scale[0] + translation[0], uvs[i][0], 1e-4) << crop << ": vertex " << i;
            EXPECT_NEAR(plateV * scale[1] + translation[1], uvs[i][1], 1e-4) << crop << ": vertex " << i;
            const bool beyondTheFormat = (u < 0.) || (u >= 1.) || (v < 0.) || (v >= 1.);
            if (beyondTheFormat && (u >= -0.1) && (u < 1.1) && (v >= -0.1) && (v < 1.1)) {
                ++inOverscan;
            }
        }
        EXPECT_GT(inOverscan, (std::size_t)0) << crop;
    }
}

TEST_F(USDWriteTest, ExportsCarryNoNatronCustomData)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr merge = createGraph(kReferenceScene, 0.);
    ASSERT_TRUE(bool(merge));

    const USDWrite::ExportModeEnum modes[] = { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened };
    for (USDWrite::ExportModeEnum mode : modes) {
        const QString dir = tmp.path() + QString::fromUtf8(mode == USDWrite::eExportModeLayered ? "/layered" : "/flattened");
        const QString path = dir + QString::fromUtf8("/out.usda");
        NodePtr writer = createWriter(merge, path, mode, 1, 1);
        ASSERT_TRUE(writer && getWriter(writer));
        ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));
        ASSERT_TRUE(QFile::exists(path));

        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
        ASSERT_TRUE(static_cast<bool>(stage));
        for (const PXR_NS::UsdPrim& prim : stage->TraverseAll()) {
            for (const std::pair<const std::string, PXR_NS::VtValue>& entry : prim.GetCustomData()) {
                EXPECT_TRUE(entry.first.rfind("natron:", 0) != 0) << prim.GetPath().GetString() << " " << entry.first;
            }
        }
        for (const std::pair<const QString, QByteArray>& file : fileContents(dir)) {
            EXPECT_FALSE(file.second.contains("natron:")) << file.first.toStdString();
        }
    }
}

// The lighting-over-landscape graphs: reads of the layer-stack fixture with a USDLayerBreak, edits
// after it, and what USDWrite writes of them.
class USDWriteLayerBreakTest
    : public USDWriteTest {
protected:
    NodePtr read(const char* path)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        KnobFile* file = node ? getKnob<KnobFile>(node, kUSDReadParamFile) : NULL;
        EXPECT_TRUE(file != NULL);
        if (!file) {
            return NodePtr();
        }
        file->setValue(std::string(path));

        return node;
    }

    NodePtr prune(const NodePtr& input,
                  const char* pattern)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPRUNE));
        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        setString(node, kUSDPruneParamPrimPattern, pattern);
        EXPECT_TRUE(node->connectInput(input, 0));

        return node;
    }

    NodePtr layerBreak(const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLAYERBREAK));
        EXPECT_TRUE(bool(node));
        if (node) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    NodePtr light(const char* path)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
        EXPECT_TRUE(bool(node));
        if (node) {
            setString(node, kSceneParamPrimPath, path);
        }

        return node;
    }

    NodePtr merge(const std::vector<NodePtr>& inputs)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
        EXPECT_TRUE(bool(node));
        for (std::size_t i = 0; node && i < inputs.size(); ++i) {
            EXPECT_TRUE(node->connectInput(inputs[i], (int)i)) << i;
        }

        return node;
    }

    // Read -> Break -> Prune /World/Cam, merged with a light at /Key.
    NodePtr createLightingGraph(NodePtr* layerBreakNode = NULL)
    {
        NodePtr reader = read(kLayerStackScene);
        NodePtr brk = reader ? layerBreak(reader) : NodePtr();
        NodePtr pruned = brk ? prune(brk, "/World/Cam") : NodePtr();
        NodePtr key = light("/Key");
        if (!pruned || !key) {
            return NodePtr();
        }
        if (layerBreakNode) {
            *layerBreakNode = brk;
        }

        return merge({ pruned, key });
    }

    NodePtr writeTo(const NodePtr& input,
                    const QString& path,
                    USDWrite::ExportModeEnum mode,
                    bool strip)
    {
        NodePtr writer = createWriter(input, path, mode, 1, 1);
        KnobBool* stripKnob = writer ? getKnob<KnobBool>(writer, kUSDWriteParamStripLayersAboveBreaks) : NULL;
        EXPECT_TRUE(stripKnob != NULL);
        if (!stripKnob) {
            return NodePtr();
        }
        EXPECT_TRUE(stripKnob->getValue()) << "on by default";
        stripKnob->setValue(strip);
        EXPECT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));
        EXPECT_TRUE(QFile::exists(path)) << path.toStdString();

        return writer;
    }

    // The sublayers of layer, as absolute clean paths.
    static QStringList absoluteSubLayers(const PXR_NS::SdfLayerRefPtr& layer)
    {
        QStringList paths;
        const QString dir = QFileInfo(QString::fromStdString(layer->GetRealPath())).absolutePath();
        for (const std::string& subLayer : layer->GetSubLayerPaths()) {
            paths.push_back(QDir::cleanPath(QDir(dir).absoluteFilePath(QString::fromStdString(subLayer))));
        }

        return paths;
    }

    // Every prim stage composes, inactive ones included, with its type and whether it is active.
    static std::vector<std::string> describePrims(const PXR_NS::UsdStageRefPtr& stage)
    {
        std::vector<std::string> prims;
        EXPECT_TRUE(static_cast<bool>(stage));
        if (!stage) {
            return prims;
        }
        for (const PXR_NS::UsdPrim& prim : stage->Traverse(PXR_NS::UsdPrimAllPrimsPredicate)) {
            prims.push_back(prim.GetPath().GetString() + " " + prim.GetTypeName().GetString() + (prim.IsActive() ? "" : " inactive"));
        }

        return prims;
    }

    static void expectOnlyLightingEdits(const PXR_NS::SdfLayerRefPtr& layer)
    {
        ASSERT_TRUE(static_cast<bool>(layer));
        EXPECT_TRUE(layer->GetSubLayerPaths().empty());

        PXR_NS::SdfPrimSpecHandle cam = layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Cam"));
        ASSERT_TRUE(static_cast<bool>(cam));
        EXPECT_EQ(PXR_NS::SdfSpecifierOver, cam->GetSpecifier());
        EXPECT_TRUE(cam->HasActive());
        EXPECT_FALSE(cam->GetActive());
        EXPECT_TRUE(cam->GetTypeName().IsEmpty());
        PXR_NS::SdfPrimSpecHandle world = layer->GetPrimAtPath(PXR_NS::SdfPath("/World"));
        ASSERT_TRUE(static_cast<bool>(world));
        EXPECT_EQ(PXR_NS::SdfSpecifierOver, world->GetSpecifier());
        EXPECT_TRUE(world->GetTypeName().IsEmpty());

        PXR_NS::SdfPrimSpecHandle key = layer->GetPrimAtPath(PXR_NS::SdfPath("/Key"));
        ASSERT_TRUE(static_cast<bool>(key));
        EXPECT_EQ(PXR_NS::SdfSpecifierDef, key->GetSpecifier());
        EXPECT_FALSE(key->GetTypeName().IsEmpty());

        // Nothing the fixture defines.
        EXPECT_FALSE(static_cast<bool>(layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset"))));
        EXPECT_FALSE(static_cast<bool>(layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset/Geo"))));
        EXPECT_EQ((std::size_t)1, world->GetNameChildren().size()) << "only Cam under World";

        // The stage metadata is the scene's, though the context layer authored it.
        EXPECT_EQ(PXR_NS::TfToken("World"), layer->GetDefaultPrim());
    }

    static const char* const kLayerStackScene;
    static const char* const kReferencedScene;
};

const char* const USDWriteLayerBreakTest::kLayerStackScene = NATRON_TESTS_FIXTURES_DIR "/m52-layer-stack.usda";
const char* const USDWriteLayerBreakTest::kReferencedScene = NATRON_TESTS_FIXTURES_DIR "/m52-referenced.usda";

TEST_F(USDWriteLayerBreakTest, LayerBreakWritesOnlyEditsAfterTheBreak)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr brk;
    NodePtr graph = createLightingGraph(&brk);
    ASSERT_TRUE(graph && brk);

    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    const QString path = outDir + QString::fromUtf8("/lighting.usda");
    ASSERT_TRUE(bool(writeTo(graph, path, USDWrite::eExportModeLayered, true)));
    EXPECT_EQ(QStringList() << QString::fromUtf8("lighting.usda"), fileNames(outDir));
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    expectOnlyLightingEdits(layer);

    // Layered over the fixture, the delta composes the graph's scene.
    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("lighting-over-landscape");
    root->SetSubLayerPaths({ path.toStdString(), std::string(kLayerStackScene) });
    const std::vector<std::string> layeredPrims = describePrims(PXR_NS::UsdStage::Open(root));
    EXPECT_EQ(describePrims(composeOutput(graph)), layeredPrims);
    EXPECT_NE(layeredPrims.end(), std::find(layeredPrims.begin(), layeredPrims.end(), std::string("/World/Cam Camera inactive")));
    EXPECT_NE(layeredPrims.end(), std::find(layeredPrims.begin(), layeredPrims.end(), std::string("/World/Asset/Geo Cube")));

    // Off, the write is the one of the same graph without a break.
    const QString offPath = outDir + QString::fromUtf8("/off.usda");
    ASSERT_TRUE(bool(writeTo(graph, offPath, USDWrite::eExportModeLayered, false)));
    brk->setNodeDisabled(true);
    const QString unbrokenPath = outDir + QString::fromUtf8("/unbroken.usda");
    ASSERT_TRUE(bool(writeTo(graph, unbrokenPath, USDWrite::eExportModeLayered, true)));
    std::map<QString, QByteArray> contents = fileContents(outDir);
    EXPECT_FALSE(contents[QString::fromUtf8("off.usda")].isEmpty());
    EXPECT_EQ(contents[QString::fromUtf8("unbroken.usda")], contents[QString::fromUtf8("off.usda")]);
    PXR_NS::SdfLayerRefPtr off = PXR_NS::SdfLayer::FindOrOpen(offPath.toStdString());
    ASSERT_TRUE(static_cast<bool>(off));
    EXPECT_EQ(QStringList() << cleanAbsolute(QString::fromUtf8(kLayerStackScene)), absoluteSubLayers(off));
}

TEST_F(USDWriteLayerBreakTest, LayerBreakFlattenedHoldsOnlyEdits)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr graph = createLightingGraph();
    ASSERT_TRUE(bool(graph));

    const QString path = tmp.path() + QString::fromUtf8("/lighting.usda");
    ASSERT_TRUE(bool(writeTo(graph, path, USDWrite::eExportModeFlattened, true)));
    expectOnlyLightingEdits(PXR_NS::SdfLayer::FindOrOpen(path.toStdString()));

    // Off, the fixture is baked in.
    const QString offPath = tmp.path() + QString::fromUtf8("/off.usda");
    ASSERT_TRUE(bool(writeTo(graph, offPath, USDWrite::eExportModeFlattened, false)));
    PXR_NS::SdfLayerRefPtr off = PXR_NS::SdfLayer::FindOrOpen(offPath.toStdString());
    ASSERT_TRUE(static_cast<bool>(off));
    EXPECT_TRUE(static_cast<bool>(off->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset/Geo"))));
}

// A merge of a branch through a break and a branch without one: only the broken branch's read is
// left out, and both branches' edits are written.
TEST_F(USDWriteLayerBreakTest, AnUnbrokenMergeBranchIsWrittenWhole)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr landscape = read(kLayerStackScene);
    ASSERT_TRUE(bool(landscape));
    NodePtr brk = layerBreak(landscape);
    ASSERT_TRUE(bool(brk));
    NodePtr broken = prune(brk, "/World/Cam");
    NodePtr marker = read(kReferencedScene);
    ASSERT_TRUE(broken && marker);
    NodePtr unbroken = prune(marker, "/Root/Marker");
    ASSERT_TRUE(bool(unbroken));
    NodePtr graph = merge({ broken, unbroken });
    ASSERT_TRUE(bool(graph));

    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    const QString path = outDir + QString::fromUtf8("/merged.usda");
    ASSERT_TRUE(bool(writeTo(graph, path, USDWrite::eExportModeLayered, true)));

    const QString landscapeFile = cleanAbsolute(QString::fromUtf8(kLayerStackScene));
    const QString markerFile = cleanAbsolute(QString::fromUtf8(kReferencedScene));
    int markerSublayers = 0;
    for (const QString& name : fileNames(outDir)) {
        PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(QDir(outDir).filePath(name).toStdString());
        ASSERT_TRUE(static_cast<bool>(layer)) << name.toStdString();
        const QStringList subLayers = absoluteSubLayers(layer);
        EXPECT_FALSE(subLayers.contains(landscapeFile)) << name.toStdString();
        markerSublayers += subLayers.count(markerFile);
    }
    EXPECT_EQ(1, markerSublayers);

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    const std::vector<std::string> prims = describePrims(stage);
    EXPECT_NE(prims.end(), std::find(prims.begin(), prims.end(), std::string("/World/Cam  inactive")));
    EXPECT_NE(prims.end(), std::find(prims.begin(), prims.end(), std::string("/Root/Marker Cube inactive")));
    EXPECT_NE(prims.end(), std::find(prims.begin(), prims.end(), std::string("/Root Xform")));
    for (const std::string& prim : prims) {
        EXPECT_NE(0u, prim.rfind("/World/Asset", 0)) << prim;
    }
}

// One read feeding both merge inputs, one through a break: the unbroken path relies on it, so it is
// still sublayered.
TEST_F(USDWriteLayerBreakTest, AReadAlsoReachedWithoutABreakIsWritten)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr landscape = read(kLayerStackScene);
    ASSERT_TRUE(bool(landscape));
    NodePtr brk = layerBreak(landscape);
    ASSERT_TRUE(bool(brk));
    NodePtr broken = prune(brk, "/World/Cam");
    NodePtr unbroken = prune(landscape, "/World/Asset");
    ASSERT_TRUE(broken && unbroken);
    NodePtr graph = merge({ broken, unbroken });
    ASSERT_TRUE(bool(graph));

    const QString path = tmp.path() + QString::fromUtf8("/merged.usda");
    ASSERT_TRUE(bool(writeTo(graph, path, USDWrite::eExportModeLayered, true)));
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(layer));
    EXPECT_EQ(QStringList() << cleanAbsolute(QString::fromUtf8(kLayerStackScene)), absoluteSubLayers(layer));
    EXPECT_EQ(describePrims(composeOutput(graph)), describePrims(PXR_NS::UsdStage::Open(layer)));
}

// A reference made after the break to a scene without one: the referenced stack is written beside
// the file with its read file sublayered, and the written file holds the arc but not the read
// above the break.
TEST_F(USDWriteLayerBreakTest, AReferenceAfterTheBreakIsWrittenAsASidecar)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr landscape = read(kLayerStackScene);
    ASSERT_TRUE(bool(landscape));
    NodePtr brk = layerBreak(landscape);
    NodePtr marker = read(kReferencedScene);
    ASSERT_TRUE(brk && marker);
    NodePtr source = prune(marker, "/Root/Nothing");
    NodePtr reference = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREFERENCE));
    ASSERT_TRUE(source && reference);
    setString(reference, kSceneParamPrimPath, "/World/Ext");
    KnobChoice* sourceKnob = getKnob<KnobChoice>(reference, kUSDReferenceParamSource);
    ASSERT_TRUE(sourceKnob != NULL);
    sourceKnob->setValueFromID("input", 0);
    ASSERT_TRUE(reference->connectInput(brk, 0));
    ASSERT_TRUE(reference->connectInput(source, 1));

    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    const QString path = outDir + QString::fromUtf8("/ext.usda");
    ASSERT_TRUE(bool(writeTo(reference, path, USDWrite::eExportModeLayered, true)));

    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(layer));
    EXPECT_TRUE(layer->GetSubLayerPaths().empty());
    EXPECT_FALSE(static_cast<bool>(layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset"))));
    PXR_NS::SdfPrimSpecHandle ext = layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Ext"));
    ASSERT_TRUE(static_cast<bool>(ext));
    PXR_NS::SdfReferenceListOp referenceList;
    ASSERT_TRUE(layer->HasField(ext->GetPath(), PXR_NS::SdfFieldKeys->References, &referenceList));
    const std::vector<PXR_NS::SdfReference> references = referenceList.GetAppliedItems();
    ASSERT_EQ((std::size_t)1, references.size());
    EXPECT_TRUE(QString::fromStdString(references[0].GetAssetPath()).startsWith(QString::fromUtf8("./ext_layer"))) << references[0].GetAssetPath();

    const QString landscapeFile = cleanAbsolute(QString::fromUtf8(kLayerStackScene));
    const QString markerFile = cleanAbsolute(QString::fromUtf8(kReferencedScene));
    int markerSublayers = 0;
    for (const QString& name : fileNames(outDir)) {
        PXR_NS::SdfLayerRefPtr written = PXR_NS::SdfLayer::FindOrOpen(QDir(outDir).filePath(name).toStdString());
        ASSERT_TRUE(static_cast<bool>(written)) << name.toStdString();
        const QStringList subLayers = absoluteSubLayers(written);
        EXPECT_FALSE(subLayers.contains(landscapeFile)) << name.toStdString();
        markerSublayers += subLayers.count(markerFile);
    }
    EXPECT_EQ(1, markerSublayers);
    EXPECT_TRUE(QFile::exists(QString::fromUtf8(kLayerStackScene)));
}

namespace {
// What the composed stage makes of the fixture's /World/Asset/Geo at frame 1: the look selected,
// its colour, a custom attribute, where it sits and the targets of a relationship.
std::string
describeAsset(const PXR_NS::UsdStageRefPtr& stage)
{
    EXPECT_TRUE(static_cast<bool>(stage));
    const PXR_NS::UsdPrim asset = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset")) : PXR_NS::UsdPrim();
    const PXR_NS::UsdPrim geo = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset/Geo")) : PXR_NS::UsdPrim();
    if (!asset || !geo) {
        return std::string("missing");
    }
    const PXR_NS::UsdTimeCode time(1.);
    std::string text = "look=" + asset.GetVariantSets().GetVariantSelection("look");
    const PXR_NS::UsdGeomPrimvar color = PXR_NS::UsdGeomPrimvarsAPI(geo).GetPrimvar(PXR_NS::TfToken("displayColor"));
    PXR_NS::VtValue value;
    if (color && color.Get(&value, time)) {
        text += " color=" + PXR_NS::TfStringify(value);
    }
    const PXR_NS::UsdAttribute weight = geo.GetAttribute(PXR_NS::TfToken("userProperties:weight"));
    if (weight && weight.Get(&value, time)) {
        text += " weight=" + PXR_NS::TfStringify(value);
    }
    text += " world=" + PXR_NS::TfStringify(PXR_NS::UsdGeomXformable(geo).ComputeLocalToWorldTransform(time));
    const PXR_NS::UsdRelationship relationship = geo.GetRelationship(PXR_NS::TfToken("testTargets"));
    PXR_NS::SdfPathVector targets;
    if (relationship) {
        relationship.GetTargets(&targets);
    }
    for (const PXR_NS::SdfPath& target : targets) {
        text += " target=" + target.GetString();
    }

    return text;
}
} // anonymous namespace

// Edits after the break to prims the context defines, written flattened: a variant selection, an
// attribute, a transform and a relationship append keep their effect once the file is layered over
// the context, as the composed scene shows them, rather than composing to nothing without it.
TEST_F(USDWriteLayerBreakTest, FlattenedEditsOfContextPrimsComposeOverTheContext)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    // The fixture with a relationship of its own, which the edits append to.
    const std::string basePath = (tmp.path() + QString::fromUtf8("/landscape.usda")).toStdString();
    {
        PXR_NS::SdfLayerRefPtr fixture = PXR_NS::SdfLayer::FindOrOpen(kLayerStackScene);
        ASSERT_TRUE(static_cast<bool>(fixture));
        PXR_NS::SdfLayerRefPtr base = PXR_NS::SdfLayer::CreateNew(basePath);
        ASSERT_TRUE(static_cast<bool>(base));
        base->TransferContent(fixture);
        PXR_NS::SdfPrimSpecHandle geo = base->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset/Geo"));
        ASSERT_TRUE(static_cast<bool>(geo));
        PXR_NS::SdfRelationshipSpecHandle targets = PXR_NS::SdfRelationshipSpec::New(geo, "testTargets");
        ASSERT_TRUE(static_cast<bool>(targets));
        base->SetField(targets->GetPath(), PXR_NS::SdfFieldKeys->TargetPaths, PXR_NS::SdfPathListOp::CreateExplicit({ PXR_NS::SdfPath("/World/Cam") }));
        ASSERT_TRUE(base->Save());
    }
    const std::string editsPath = (tmp.path() + QString::fromUtf8("/appends.usda")).toStdString();
    writeTextFile(QString::fromStdString(editsPath),
                  "#usda 1.0\n"
                  "over \"World\"\n"
                  "{\n"
                  "    over \"Asset\"\n"
                  "    {\n"
                  "        over \"Geo\"\n"
                  "        {\n"
                  "            append rel testTargets = </World/Asset>\n"
                  "        }\n"
                  "    }\n"
                  "}\n");

    NodePtr landscape = read(basePath.c_str());
    ASSERT_TRUE(bool(landscape));
    NodePtr brk = layerBreak(landscape);
    NodePtr variant = createNode(QString::fromUtf8(PLUGINID_NATRON_USDVARIANT));
    NodePtr setAttribute = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSETATTRIBUTE));
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
    NodePtr appends = read(editsPath.c_str());
    ASSERT_TRUE(brk && variant && setAttribute && transform && appends);
    setString(variant, kUSDVariantParamPrimPattern, "/World/Asset");
    setString(variant, kUSDVariantParamVariantSet, "look");
    setString(variant, kUSDVariantParamVariant, "right");
    setString(setAttribute, kUSDSetAttributeParamPrimPattern, "/World/Asset/Geo");
    setString(setAttribute, kUSDSetAttributeParamAttributeName, "userProperties:weight");
    KnobChoice* valueType = getKnob<KnobChoice>(setAttribute, kUSDSetAttributeParamValueType);
    ASSERT_TRUE(valueType != NULL);
    valueType->setValueFromID("float", 0);
    KnobDouble* weight = getKnob<KnobDouble>(setAttribute, kUSDSetAttributeParamValue);
    ASSERT_TRUE(weight != NULL);
    weight->setValue(2.5);
    setString(transform, kUSDEditTransformParamPrimPattern, "/World/Asset/Geo");
    KnobDouble* translate = getKnob<KnobDouble>(transform, kSceneParamTranslate);
    ASSERT_TRUE(translate != NULL);
    translate->setValue(5., ViewSpec::all(), 1);
    ASSERT_TRUE(variant->connectInput(brk, 0));
    ASSERT_TRUE(setAttribute->connectInput(variant, 0));
    ASSERT_TRUE(transform->connectInput(setAttribute, 0));
    NodePtr graph = merge({ transform, appends });
    ASSERT_TRUE(bool(graph));

    const std::string composed = describeAsset(composeOutput(graph));
    EXPECT_NE(std::string::npos, composed.find("look=right")) << composed;
    EXPECT_NE(std::string::npos, composed.find("weight=2.5")) << composed;
    EXPECT_NE(std::string::npos, composed.find("target=/World/Cam target=/World/Asset")) << composed;

    const QString path = tmp.path() + QString::fromUtf8("/out/lighting.usda");
    ASSERT_TRUE(bool(writeTo(graph, path, USDWrite::eExportModeFlattened, true)));
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(layer));
    EXPECT_TRUE(layer->GetSubLayerPaths().empty());
    PXR_NS::SdfPrimSpecHandle geo = layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset/Geo"));
    ASSERT_TRUE(static_cast<bool>(geo));
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, geo->GetSpecifier());
    EXPECT_FALSE(static_cast<bool>(layer->GetAttributeAtPath(PXR_NS::SdfPath("/World/Asset/Geo.size")))) << "nothing the context authors";
    PXR_NS::SdfPrimSpecHandle asset = layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset"));
    ASSERT_TRUE(static_cast<bool>(asset));
    PXR_NS::SdfVariantSelectionMap selections;
    ASSERT_TRUE(layer->HasField(asset->GetPath(), PXR_NS::SdfFieldKeys->VariantSelection, &selections));
    EXPECT_EQ(std::string("right"), selections["look"]);
    PXR_NS::SdfPathListOp targets;
    ASSERT_TRUE(layer->HasField(PXR_NS::SdfPath("/World/Asset/Geo.testTargets"), PXR_NS::SdfFieldKeys->TargetPaths, &targets));
    EXPECT_FALSE(targets.IsExplicit());
    EXPECT_EQ(PXR_NS::SdfPathVector(1, PXR_NS::SdfPath("/World/Asset")), targets.GetAppendedItems());

    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("edits-over-landscape");
    root->SetSubLayerPaths({ path.toStdString(), basePath });
    EXPECT_EQ(composed, describeAsset(PXR_NS::UsdStage::Open(root)));
}

// A reference after the break whose source is all context: the referenced stack is still written,
// as a sidecar with the read file sublayered in layered mode and baked in in flattened mode, and the
// read above the break is not written over.
TEST_F(USDWriteLayerBreakTest, AReferenceToTheContextIsStillWritten)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr landscape = read(kLayerStackScene);
    ASSERT_TRUE(bool(landscape));
    NodePtr brk = layerBreak(landscape);
    NodePtr reference = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREFERENCE));
    ASSERT_TRUE(brk && reference);
    setString(reference, kSceneParamPrimPath, "/World/Ext");
    KnobChoice* sourceKnob = getKnob<KnobChoice>(reference, kUSDReferenceParamSource);
    ASSERT_TRUE(sourceKnob != NULL);
    sourceKnob->setValueFromID("input", 0);
    ASSERT_TRUE(reference->connectInput(brk, 0));
    ASSERT_TRUE(reference->connectInput(brk, 1));
    const QString landscapeFile = cleanAbsolute(QString::fromUtf8(kLayerStackScene));

    const QString outDir = tmp.path() + QString::fromUtf8("/layered");
    const QString path = outDir + QString::fromUtf8("/ext.usda");
    NodePtr writer = writeTo(reference, path, USDWrite::eExportModeLayered, true);
    ASSERT_TRUE(bool(writer));
    EXPECT_FALSE(writer->hasPersistentMessage());
    EXPECT_EQ(QStringList() << QString::fromUtf8("ext.usda") << QString::fromUtf8("ext_layer1.usda"), fileNames(outDir));
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(layer));
    EXPECT_TRUE(layer->GetSubLayerPaths().empty());
    EXPECT_FALSE(static_cast<bool>(layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset"))));
    PXR_NS::SdfReferenceListOp referenceList;
    ASSERT_TRUE(layer->HasField(PXR_NS::SdfPath("/World/Ext"), PXR_NS::SdfFieldKeys->References, &referenceList));
    const std::vector<PXR_NS::SdfReference> references = referenceList.GetAppliedItems();
    ASSERT_EQ((std::size_t)1, references.size());
    EXPECT_EQ(std::string("./ext_layer1.usda"), references[0].GetAssetPath());
    PXR_NS::SdfLayerRefPtr sidecar = PXR_NS::SdfLayer::FindOrOpen((outDir + QString::fromUtf8("/ext_layer1.usda")).toStdString());
    ASSERT_TRUE(static_cast<bool>(sidecar));
    EXPECT_EQ(QStringList() << landscapeFile, absoluteSubLayers(sidecar));
    EXPECT_TRUE(QFile::exists(landscapeFile));

    const QString flatDir = tmp.path() + QString::fromUtf8("/flattened");
    const QString flatPath = flatDir + QString::fromUtf8("/ext.usda");
    writer = writeTo(reference, flatPath, USDWrite::eExportModeFlattened, true);
    ASSERT_TRUE(bool(writer));
    EXPECT_FALSE(writer->hasPersistentMessage());
    EXPECT_EQ(QStringList() << QString::fromUtf8("ext.usda"), fileNames(flatDir));
    PXR_NS::SdfLayerRefPtr flat = PXR_NS::SdfLayer::FindOrOpen(flatPath.toStdString());
    ASSERT_TRUE(static_cast<bool>(flat));
    EXPECT_TRUE(flat->GetSubLayerPaths().empty());
    EXPECT_FALSE(static_cast<bool>(flat->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset"))));
    PXR_NS::SdfReferenceListOp flatReferences;
    if (flat->HasField(PXR_NS::SdfPath("/World/Ext"), PXR_NS::SdfFieldKeys->References, &flatReferences)) {
        EXPECT_TRUE(flatReferences.GetAppliedItems().empty()) << "baked in";
    }
    PXR_NS::SdfPrimSpecHandle ext = flat->GetPrimAtPath(PXR_NS::SdfPath("/World/Ext"));
    ASSERT_TRUE(static_cast<bool>(ext));
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, ext->GetSpecifier());
    PXR_NS::SdfPrimSpecHandle geo = flat->GetPrimAtPath(PXR_NS::SdfPath("/World/Ext/Asset/Geo"));
    ASSERT_TRUE(static_cast<bool>(geo));
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, geo->GetSpecifier());
    EXPECT_EQ(PXR_NS::TfToken("Cube"), geo->GetTypeName());

    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("ext-over-landscape");
    root->SetSubLayerPaths({ flatPath.toStdString(), std::string(kLayerStackScene) });
    EXPECT_EQ(describePrims(composeOutput(reference)), describePrims(PXR_NS::UsdStage::Open(root)));
}

// Written over a file read above the break, the file would keep only the edits after it: both
// modes refuse, while with the toggle off a flattened write, which holds the whole scene, may.
TEST_F(USDWriteLayerBreakTest, AFileReadAboveTheBreakIsNotWrittenOverWithEdits)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString landscapePath = tmp.path() + QString::fromUtf8("/landscape.usda");
    ASSERT_TRUE(QFile::copy(QString::fromUtf8(kLayerStackScene), landscapePath));
    ASSERT_TRUE(QFile::setPermissions(landscapePath, QFile::ReadOwner | QFile::WriteOwner));
    const std::string landscapeFile = landscapePath.toStdString();
    NodePtr landscape = read(landscapeFile.c_str());
    ASSERT_TRUE(bool(landscape));
    NodePtr brk = layerBreak(landscape);
    ASSERT_TRUE(bool(brk));
    NodePtr pruned = prune(brk, "/World/Cam");
    ASSERT_TRUE(bool(pruned));
    const QByteArray original = fileContents(tmp.path())[QString::fromUtf8("landscape.usda")];
    ASSERT_FALSE(original.isEmpty());

    for (const USDWrite::ExportModeEnum mode : { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened }) {
        NodePtr writer = createWriter(pruned, landscapePath, mode, 1, 1);
        ASSERT_TRUE(bool(writer));
        KnobBool* strip = getKnob<KnobBool>(writer, kUSDWriteParamStripLayersAboveBreaks);
        ASSERT_TRUE(strip != NULL);
        EXPECT_TRUE(strip->getValue());
        EXPECT_EQ(eStatusFailed, writeOffMainThread(writer, 1, 1)) << mode;
        QString message;
        int type = 0;
        writer->getPersistentMessage(&message, &type, false);
        EXPECT_EQ((int)eMessageTypeError, type) << mode;
        EXPECT_TRUE(message.contains(QString::fromUtf8("read above a USDLayerBreak"))) << mode << ": " << message.toStdString();
        EXPECT_EQ(QStringList() << QString::fromUtf8("landscape.usda"), fileNames(tmp.path())) << mode;
        EXPECT_EQ(original, fileContents(tmp.path())[QString::fromUtf8("landscape.usda")]) << mode;
    }

    NodePtr writer = createWriter(pruned, landscapePath, USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(bool(writer));
    KnobBool* strip = getKnob<KnobBool>(writer, kUSDWriteParamStripLayersAboveBreaks);
    ASSERT_TRUE(strip != NULL);
    strip->setValue(false);
    QString message;
    int type = 0;
    EXPECT_EQ(eStatusOK, writeOffMainThread(writer, 1, 1));
    writer->getPersistentMessage(&message, &type, false);
    EXPECT_NE((int)eMessageTypeError, type) << message.toStdString();
    PXR_NS::SdfLayerRefPtr written = PXR_NS::SdfLayer::OpenAsAnonymous(landscapeFile);
    ASSERT_TRUE(static_cast<bool>(written));
    PXR_NS::SdfPrimSpecHandle geo = written->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset/Geo"));
    ASSERT_TRUE(static_cast<bool>(geo));
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, geo->GetSpecifier());
}

// A projection the context alone authors, material and card, is no edit: neither mode bakes it into
// a file of edits, nor exports its plate.
TEST_F(USDWriteProjectionTest, AProjectionAboveABreakIsNotBaked)
{
    createRig();
    ASSERT_TRUE(bool(card));
    NodePtr brk = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLAYERBREAK));
    NodePtr key = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    ASSERT_TRUE(brk && key && merge);
    setString(key, kSceneParamPrimPath, "/Key");
    ASSERT_TRUE(brk->connectInput(card, 0));
    ASSERT_TRUE(merge->connectInput(brk, 0));
    ASSERT_TRUE(merge->connectInput(key, 1));

    for (const USDWrite::ExportModeEnum mode : { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened }) {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
        NodePtr writer = createWriter(merge, path, mode, 1, 3);
        ASSERT_TRUE(writer && getWriter(writer));
        ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 3)) << mode << ": " << messageOf(writer).toStdString();
        EXPECT_EQ(QStringList() << QString::fromUtf8("scene.usda"), fileNames(tmp.path())) << mode;
        EXPECT_FALSE(QDir(tmp.path() + QString::fromUtf8("/scene.usda_textures")).exists()) << mode;

        PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
        ASSERT_TRUE(static_cast<bool>(layer));
        EXPECT_TRUE(layer->GetSubLayerPaths().empty()) << mode;
        EXPECT_TRUE(static_cast<bool>(layer->GetPrimAtPath(PXR_NS::SdfPath("/Key")))) << mode;
        const PXR_NS::SdfPath keyPath("/Key");
        layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& specPath) {
            if (specPath.IsPrimPath()) {
                EXPECT_TRUE(specPath.HasPrefix(keyPath)) << mode << ": " << specPath.GetString();
            }
        });
    }
}

namespace {
// The prims stage composes, with their types, attribute values at times and relationship targets,
// classes left out: what a written file must compose to for the graph's stage. Asset values are
// left out too, as a written file names its assets relative to itself.
std::vector<std::string>
describeComposed(const PXR_NS::UsdStageRefPtr& stage,
                 const std::vector<double>& times)
{
    std::vector<std::string> lines;
    EXPECT_TRUE(static_cast<bool>(stage));
    if (!stage) {
        return lines;
    }
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        lines.push_back(prim.GetPath().GetString() + " " + prim.GetTypeName().GetString());
        for (const PXR_NS::UsdAttribute& attribute : prim.GetAttributes()) {
            const PXR_NS::SdfValueTypeName type = attribute.GetTypeName();
            if ((type == PXR_NS::SdfValueTypeNames->Asset) || (type == PXR_NS::SdfValueTypeNames->AssetArray)) {
                continue;
            }
            for (double time : times) {
                PXR_NS::VtValue value;
                if (attribute.Get(&value, PXR_NS::UsdTimeCode(time))) {
                    lines.push_back(attribute.GetPath().GetString() + "@" + PXR_NS::TfStringify(time) + "=" + PXR_NS::TfStringify(value));
                }
            }
        }
        for (const PXR_NS::UsdRelationship& relationship : prim.GetRelationships()) {
            PXR_NS::SdfPathVector targets;
            relationship.GetTargets(&targets);
            for (const PXR_NS::SdfPath& target : targets) {
                lines.push_back(relationship.GetPath().GetString() + "->" + target.GetString());
            }
        }
    }

    return lines;
}
} // anonymous namespace

class USDWriteSaveRegionTest
    : public USDWriteLayerBreakTest {
protected:
    NodePtr after(const char* pluginID,
                  const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));
        EXPECT_TRUE(bool(node));
        if (node && input) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    // Sets the float userProperties:<name> of the fixture's /World/Asset/Geo to value.
    NodePtr edit(const NodePtr& input,
                 const char* name,
                 double value)
    {
        NodePtr node = after(PLUGINID_NATRON_USDSETATTRIBUTE, input);
        if (!node) {
            return node;
        }
        setString(node, kUSDSetAttributeParamPrimPattern, "/World/Asset/Geo");
        setString(node, kUSDSetAttributeParamAttributeName, (std::string("userProperties:") + name).c_str());
        KnobChoice* valueType = getKnob<KnobChoice>(node, kUSDSetAttributeParamValueType);
        KnobDouble* knob = getKnob<KnobDouble>(node, kUSDSetAttributeParamValue);
        EXPECT_TRUE(valueType && knob);
        if (valueType && knob) {
            valueType->setValueFromID("float", 0);
            knob->setValue(value);
        }

        return node;
    }

    NodePtr configure(const NodePtr& input,
                      const char* appliesTo,
                      const char* savePath)
    {
        NodePtr node = after(PLUGINID_NATRON_USDCONFIGURELAYER, input);
        if (!node) {
            return node;
        }
        KnobChoice* mode = getKnob<KnobChoice>(node, kUSDConfigureLayerParamAppliesTo);
        EXPECT_TRUE(mode != NULL);
        if (mode) {
            mode->setValueFromID(appliesTo, 0);
        }
        setString(node, kUSDConfigureLayerParamSavePath, savePath);

        return node;
    }

    // Turns on the Authored toggle of the ConfigureLayer field name.
    static void author(const NodePtr& node,
                       const char* name)
    {
        KnobBool* authored = getKnob<KnobBool>(node, (std::string(name) + "Authored").c_str());
        EXPECT_TRUE(authored != NULL) << name;
        if (authored) {
            authored->setValue(true);
        }
    }

    // Writes input to path over frames 1 and 2, expecting status.
    NodePtr write(const NodePtr& input,
                  const QString& path,
                  USDWrite::ExportModeEnum mode,
                  StatusEnum status = eStatusOK)
    {
        NodePtr writer = createWriter(input, path, mode, 1, 2);
        EXPECT_TRUE(writer && getWriter(writer));
        if (!writer || !getWriter(writer)) {
            return NodePtr();
        }
        EXPECT_EQ(status, writeOffMainThread(writer, 1, 2)) << message(writer).toStdString();

        return writer;
    }

    void setSaveCollisions(const NodePtr& writer,
                           USDWrite::SaveCollisionsEnum collisions)
    {
        KnobChoice* knob = getKnob<KnobChoice>(writer, kUSDWriteParamSaveCollisions);
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue((int)collisions);
        }
    }

    static QString message(const NodePtr& node)
    {
        QString text;
        int type = 0;
        if (node->hasPersistentMessage()) {
            node->getPersistentMessage(&text, &type, false);
        }

        return text;
    }

    static bool hasEdit(const PXR_NS::SdfLayerRefPtr& layer,
                        const char* name)
    {
        return layer && static_cast<bool>(layer->GetAttributeAtPath(PXR_NS::SdfPath(std::string("/World/Asset/Geo.userProperties:") + name)));
    }

    static std::vector<std::string> describeGraph(const NodePtr& node)
    {
        return describeComposed(composeOutput(node), { 1., 2. });
    }

    static std::vector<std::string> describeFile(const QString& path)
    {
        return describeComposed(PXR_NS::UsdStage::Open(path.toStdString()), { 1., 2. });
    }
};

TEST_F(USDWriteSaveRegionTest, SaveRegionsWriteNestedLayerFiles)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr b = edit(a, "b", 2.);
    NodePtr lighting = configure(b, "preceding", "lighting.usda");
    NodePtr begin = after(PLUGINID_NATRON_USDLAYERBEGIN, lighting);
    NodePtr key = configure(begin, "following", "key/lights_key.usda");
    NodePtr c = edit(key, "c", 3.);
    NodePtr end = after(PLUGINID_NATRON_USDLAYEREND, c);
    NodePtr d = edit(end, "d", 4.);
    ASSERT_TRUE(reader && a && b && lighting && begin && key && c && end && d);

    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    const QString path = outDir + QString::fromUtf8("/shot.usda");
    ASSERT_TRUE(bool(write(d, path, USDWrite::eExportModeLayered)));
    EXPECT_EQ(QStringList() << QString::fromUtf8("lighting.usda") << QString::fromUtf8("shot.usda"), fileNames(outDir));
    EXPECT_EQ(QStringList() << QString::fromUtf8("lights_key.usda"), fileNames(outDir + QString::fromUtf8("/key")));

    const QString lightingPath = outDir + QString::fromUtf8("/lighting.usda");
    const QString keyPath = outDir + QString::fromUtf8("/key/lights_key.usda");
    PXR_NS::SdfLayerRefPtr shot = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    PXR_NS::SdfLayerRefPtr lightingLayer = PXR_NS::SdfLayer::FindOrOpen(lightingPath.toStdString());
    PXR_NS::SdfLayerRefPtr keyLayer = PXR_NS::SdfLayer::FindOrOpen(keyPath.toStdString());
    ASSERT_TRUE(shot && lightingLayer && keyLayer);

    // Strongest first: the key region is stacked after the lighting one.
    EXPECT_EQ(QStringList() << keyPath << lightingPath, absoluteSubLayers(shot));
    EXPECT_TRUE(hasEdit(shot, "d"));
    EXPECT_FALSE(hasEdit(shot, "a") || hasEdit(shot, "b") || hasEdit(shot, "c"));

    EXPECT_EQ(QStringList() << cleanAbsolute(QString::fromUtf8(kLayerStackScene)), absoluteSubLayers(lightingLayer));
    EXPECT_TRUE(hasEdit(lightingLayer, "a") && hasEdit(lightingLayer, "b"));
    EXPECT_FALSE(hasEdit(lightingLayer, "c") || hasEdit(lightingLayer, "d"));

    EXPECT_TRUE(keyLayer->GetSubLayerPaths().empty());
    EXPECT_TRUE(hasEdit(keyLayer, "c"));
    EXPECT_FALSE(hasEdit(keyLayer, "a") || hasEdit(keyLayer, "b") || hasEdit(keyLayer, "d"));

    EXPECT_EQ(describeGraph(d), describeFile(path));
}

TEST_F(USDWriteSaveRegionTest, ThePlanListsTheFilesTheWriteProducesAndWritesNothing)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr b = edit(a, "b", 2.);
    NodePtr lighting = configure(b, "preceding", "lighting.usda");
    NodePtr begin = after(PLUGINID_NATRON_USDLAYERBEGIN, lighting);
    NodePtr key = configure(begin, "following", "key/lights_key.usda");
    NodePtr c = edit(key, "c", 3.);
    NodePtr end = after(PLUGINID_NATRON_USDLAYEREND, c);
    NodePtr d = edit(end, "d", 4.);
    ASSERT_TRUE(reader && a && b && lighting && begin && key && c && end && d);

    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    const QString path = outDir + QString::fromUtf8("/shot.usda");
    ASSERT_TRUE(QDir().mkpath(outDir));

    ScenePayload scene;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk,
              d->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &scene, &error))
        << error;
    ProjectPtr project = getApp()->getProject();
    ExportSettings settings;
    settings.outputPath = path;
    settings.exportMode = USDWrite::eExportModeLayered;
    settings.firstFrame = 1;
    settings.lastFrame = 2;
    settings.view = ViewIdx(0);
    settings.fps = project->getProjectFrameRate();
    settings.views = project->getProjectViewNames();
    project->getEnvironmentVariables(settings.env);
    const ExportPlan plan = planExport(scene, settings);
    EXPECT_TRUE(plan.errors.empty()) << (plan.errors.empty() ? std::string() : plan.errors.front().message.toStdString());
    EXPECT_TRUE(bool(plan.layout));
    EXPECT_TRUE(QDir(outDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).isEmpty());

    QStringList planned;
    std::map<QString, std::vector<std::string>> authorsOfFile;
    std::map<QString, std::vector<std::string>> sublayersOfFile;
    for (const ExportPlanFile& file : plan.files) {
        const QString name = QDir(outDir).relativeFilePath(file.path);
        planned.push_back(name);
        for (const SceneLayerEntry& entry : file.entries) {
            authorsOfFile[name].push_back(entry.authorName);
        }
        for (const std::string& sublayer : file.externalSublayers) {
            sublayersOfFile[name].push_back(cleanAbsolute(QString::fromStdString(sublayer)).toStdString());
        }
    }
    planned.sort();
    EXPECT_EQ(QStringList() << QString::fromUtf8("key/lights_key.usda") << QString::fromUtf8("lighting.usda") << QString::fromUtf8("shot.usda"), planned);

    const auto holds = [&authorsOfFile](const char* file,
                                        const NodePtr& node) {
        const std::vector<std::string>& authors = authorsOfFile[QString::fromUtf8(file)];

        return std::find(authors.begin(), authors.end(), node->getFullyQualifiedName()) != authors.end();
    };
    EXPECT_TRUE(holds("lighting.usda", a) && holds("lighting.usda", b));
    EXPECT_FALSE(holds("lighting.usda", c) || holds("lighting.usda", d));
    EXPECT_TRUE(holds("key/lights_key.usda", c));
    EXPECT_FALSE(holds("key/lights_key.usda", a) || holds("key/lights_key.usda", b) || holds("key/lights_key.usda", d));
    EXPECT_TRUE(holds("shot.usda", d));
    EXPECT_FALSE(holds("shot.usda", a) || holds("shot.usda", b) || holds("shot.usda", c));
    EXPECT_EQ(std::vector<std::string>(1, cleanAbsolute(QString::fromUtf8(kLayerStackScene)).toStdString()), sublayersOfFile[QString::fromUtf8("lighting.usda")]);

    ASSERT_TRUE(bool(write(d, path, USDWrite::eExportModeLayered)));
    QStringList written;
    for (QDirIterator it(outDir, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories); it.hasNext();) {
        written.push_back(QDir(outDir).relativeFilePath(it.next()));
    }
    written.sort();
    EXPECT_EQ(planned, written);
}

TEST_F(USDWriteSaveRegionTest, SaveRegionMetadataIsAuthored)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr region = configure(a, "preceding", "region.usda");
    NodePtr b = edit(region, "b", 2.);
    NodePtr notes = configure(b, "preceding", "");
    ASSERT_TRUE(reader && a && region && b && notes);

    KnobChoice* upAxis = getKnob<KnobChoice>(region, kUSDConfigureLayerParamUpAxis);
    KnobLayerCustomData* customData = getKnob<KnobLayerCustomData>(region, kUSDConfigureLayerParamCustomData);
    ASSERT_TRUE(upAxis && customData);
    upAxis->setValueFromID("Z", 0);
    author(region, kUSDConfigureLayerParamUpAxis);
    setString(region, kUSDConfigureLayerParamComment, "lighting pass");
    author(region, kUSDConfigureLayerParamComment);
    std::list<std::vector<std::string>> rows;
    rows.push_back({ "department", "String", "lighting" });
    customData->setTable(rows);
    setString(region, kUSDConfigureLayerParamDefaultPrim, "Other");
    // Editing a value knob turns its toggle on; turn it back off to leave the value unauthored.
    KnobBool* defaultPrimAuthored = getKnob<KnobBool>(region, (std::string(kUSDConfigureLayerParamDefaultPrim) + "Authored").c_str());
    ASSERT_TRUE(defaultPrimAuthored != NULL);
    defaultPrimAuthored->setValue(false);
    setString(notes, kUSDConfigureLayerParamComment, "shot notes");
    author(notes, kUSDConfigureLayerParamComment);

    const QString path = tmp.path() + QString::fromUtf8("/shot.usda");
    ASSERT_TRUE(bool(write(notes, path, USDWrite::eExportModeLayered)));

    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen((tmp.path() + QString::fromUtf8("/region.usda")).toStdString());
    ASSERT_TRUE(static_cast<bool>(layer));
    PXR_NS::VtValue axis;
    ASSERT_TRUE(layer->HasField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdGeomTokens->upAxis, &axis));
    EXPECT_EQ(PXR_NS::VtValue(PXR_NS::UsdGeomTokens->z), axis);
    EXPECT_EQ(std::string("lighting pass"), layer->GetDocumentation());
    const PXR_NS::VtDictionary custom = layer->GetCustomLayerData();
    const PXR_NS::VtDictionary::const_iterator department = custom.find("department");
    ASSERT_TRUE(department != custom.end());
    EXPECT_EQ(PXR_NS::VtValue(std::string("lighting")), department->second);
    // The read file's own default prim reaches the region file; the untoggled value must not.
    EXPECT_NE(PXR_NS::TfToken("Other"), layer->GetDefaultPrim());
    EXPECT_FALSE(layer->HasStartTimeCode());

    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(root));
    EXPECT_EQ(std::string("shot notes"), root->GetDocumentation());
    EXPECT_TRUE(hasEdit(root, "b"));
    EXPECT_FALSE(hasEdit(root, "a"));
}

class USDWriteExplicitMetadataTest
    : public USDWriteSaveRegionTest {
protected:
    static void setNumber(const NodePtr& node,
                          const char* name,
                          double value)
    {
        KnobDouble* knob = getKnob<KnobDouble>(node, name);
        ASSERT_TRUE(knob != NULL) << name;
        knob->setValue(value);
        author(node, name);
    }

    static void setComment(const NodePtr& node,
                           const char* comment)
    {
        setString(node, kUSDConfigureLayerParamComment, comment);
        author(node, kUSDConfigureLayerParamComment);
    }

    static void setUpAxisZ(const NodePtr& node)
    {
        KnobChoice* knob = getKnob<KnobChoice>(node, kUSDConfigureLayerParamUpAxis);
        ASSERT_TRUE(knob != NULL);
        knob->setValueFromID("Z", 0);
        author(node, kUSDConfigureLayerParamUpAxis);
    }

    static void setCustomStrings(const NodePtr& node,
                                 const std::map<std::string, std::string>& values)
    {
        KnobLayerCustomData* knob = getKnob<KnobLayerCustomData>(node, kUSDConfigureLayerParamCustomData);
        ASSERT_TRUE(knob != NULL);
        std::list<std::vector<std::string>> rows;
        for (const std::pair<const std::string, std::string>& value : values) {
            rows.push_back({ value.first, "String", value.second });
        }
        knob->setTable(rows);
    }

    // The string LOOK and the integer TAKE.
    static void setStageVariables(const NodePtr& node,
                                  const char* look,
                                  const char* take)
    {
        KnobLayerCustomData* knob = getKnob<KnobLayerCustomData>(node, kUSDConfigureLayerParamStageVariables);
        ASSERT_TRUE(knob != NULL);
        knob->setTable({ { "LOOK", "String", look }, { "TAKE", "Integer", take } });
    }

    static void expectStageVariables(const PXR_NS::SdfLayerRefPtr& layer,
                                     const std::string& look,
                                     std::int64_t take)
    {
        PXR_NS::VtDictionary expected;
        expected["LOOK"] = PXR_NS::VtValue(look);
        expected["TAKE"] = PXR_NS::VtValue(take);
        EXPECT_TRUE(expected == layer->GetExpressionVariables()) << PXR_NS::TfStringify(layer->GetExpressionVariables());
    }

    // The fixture's float userProperties:<name>, animated from frame 1 to frame 2.
    NodePtr animate(const NodePtr& input,
                    const char* name)
    {
        NodePtr node = edit(input, name, 1.);
        KnobDouble* knob = node ? getKnob<KnobDouble>(node, kUSDSetAttributeParamValue) : NULL;
        EXPECT_TRUE(knob != NULL) << name;
        if (knob) {
            knob->setValueAtTime(1., 1., ViewSpec::all(), 0);
            knob->setValueAtTime(2., 2., ViewSpec::all(), 0);
        }

        return node;
    }

    static ScenePayload evaluate(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return payload;
    }

    // Writes input over frames 1 and 2 as shot.usda, in a directory of tmp of the mode's own.
    PXR_NS::SdfLayerRefPtr writeShot(const NodePtr& input,
                                     const QTemporaryDir& tmp,
                                     USDWrite::ExportModeEnum mode)
    {
        const QString path = shotDir(tmp, mode) + QString::fromUtf8("/shot.usda");
        if (!write(input, path, mode)) {
            return PXR_NS::SdfLayerRefPtr();
        }

        return PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    }

    static QString shotDir(const QTemporaryDir& tmp,
                           USDWrite::ExportModeEnum mode)
    {
        return tmp.path() + QString::fromUtf8("/mode%1").arg((int)mode);
    }

    // The file name beside the shot written in layered mode.
    static PXR_NS::SdfLayerRefPtr openRegion(const QTemporaryDir& tmp,
                                             const char* name)
    {
        return PXR_NS::SdfLayer::FindOrOpen((shotDir(tmp, USDWrite::eExportModeLayered) + QString::fromUtf8("/") + QString::fromUtf8(name)).toStdString());
    }

    static std::string upAxisOf(const PXR_NS::SdfLayerRefPtr& layer)
    {
        PXR_NS::TfToken axis;
        layer->HasField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdGeomTokens->upAxis, &axis);

        return axis.GetString();
    }

    static double metersPerUnitOf(const PXR_NS::SdfLayerRefPtr& layer)
    {
        double metersPerUnit = 0.;
        layer->HasField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdGeomTokens->metersPerUnit, &metersPerUnit);

        return metersPerUnit;
    }

    // The string layer's custom data holds under name, empty when it holds none.
    static std::string customStringOf(const PXR_NS::SdfLayerRefPtr& layer,
                                      const char* name)
    {
        const PXR_NS::VtDictionary customData = layer->GetCustomLayerData();

        return PXR_NS::VtDictionaryIsHolding<std::string>(customData, name) ? PXR_NS::VtDictionaryGet<std::string>(customData, name) : std::string();
    }

    static void expectTimeRange(const PXR_NS::SdfLayerRefPtr& layer,
                                double start,
                                double end)
    {
        EXPECT_TRUE(layer->HasStartTimeCode());
        EXPECT_DOUBLE_EQ(start, layer->GetStartTimeCode());
        EXPECT_TRUE(layer->HasEndTimeCode());
        EXPECT_DOUBLE_EQ(end, layer->GetEndTimeCode());
    }

    // Every field payload sets explicitly, as layer has it.
    static void expectAgrees(const ScenePayload& payload,
                             const PXR_NS::SdfLayerRefPtr& layer)
    {
        const SceneLayerRegionSettings& settings = SceneOps::getExplicitMetadata(payload);

        EXPECT_FALSE(settings.isEmpty());
        EXPECT_EQ(std::string((payload.getMetadata().upAxis == SceneMetadata::eUpAxisZ) ? "Z" : "Y"), upAxisOf(layer));
        EXPECT_EQ(payload.getMetadata().metersPerUnit, metersPerUnitOf(layer));
        if (settings.comment) {
            EXPECT_EQ(*settings.comment, layer->GetDocumentation());
        }
        if (settings.startTime) {
            EXPECT_EQ(*settings.startTime, layer->GetStartTimeCode());
        }
        if (settings.endTime) {
            EXPECT_EQ(*settings.endTime, layer->GetEndTimeCode());
        }
        if (settings.framesPerSecond) {
            EXPECT_EQ(*settings.framesPerSecond, layer->GetFramesPerSecond());
        }
        const PXR_NS::VtDictionary customData = layer->GetCustomLayerData();
        for (const SceneLayerCustomDatum& datum : settings.customData) {
            const PXR_NS::VtDictionary::const_iterator found = customData.find(datum.name);
            EXPECT_TRUE((found != customData.end()) && (found->second == datum.value)) << datum.name;
        }
        const PXR_NS::VtDictionary variables = layer->GetExpressionVariables();
        for (const SceneLayerCustomDatum& datum : settings.expressionVariables) {
            const PXR_NS::VtDictionary::const_iterator found = variables.find(datum.name);
            EXPECT_TRUE((found != variables.end()) && (found->second == datum.value)) << datum.name;
        }
    }

    // Writes looks/red.usda and looks/blue.usda in tmp, whose default prims hold a child Red and
    // Blue, and returns the expression that names one by the variable LOOK.
    static std::string writeLooks(const QTemporaryDir& tmp)
    {
        const std::string dir = tmp.path().toStdString() + "/looks";
        EXPECT_TRUE(QDir().mkpath(QString::fromStdString(dir)));
        for (const std::pair<const char*, const char*>& look : { std::make_pair("red", "Red"), std::make_pair("blue", "Blue") }) {
            PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateNew(dir + "/" + look.first + ".usda");
            EXPECT_TRUE(layer && layer->ImportFromString(std::string("#usda 1.0\n(\n    defaultPrim = \"Look\"\n)\n\ndef Xform \"Look\"\n{\n    def Scope \"") + look.second + "\"\n    {\n    }\n}\n") && layer->Save());
        }

        return "`\"" + dir + "/${LOOK}.usda\"`";
    }

    // /Variable references a look through expression, and /Fixed always the red one.
    static std::string expressionScene(const std::string& expression,
                                       const QTemporaryDir& tmp)
    {
        return "#usda 1.0\n\n"
               "def Xform \"Variable\" (\n"
               "    prepend references = @"
            + expression + "@\n"
                           ")\n"
                           "{\n"
                           "    asset texture = @`\"./${LOOK}.png\"`@\n"
                           "}\n\n"
                           "def Xform \"Fixed\" (\n"
                           "    prepend references = @"
            + tmp.path().toStdString() + "/looks/red.usda@\n"
                                         ")\n"
                                         "{\n"
                                         "}\n";
    }

    // The stage of root, whose variable LOOK is red, has the red look, and the blue one once LOOK is.
    static void expectFollowsLook(const PXR_NS::SdfLayerRefPtr& root)
    {
        const PXR_NS::SdfPath red("/Variable/Red");
        const PXR_NS::SdfPath blue("/Variable/Blue");
        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(root);
        ASSERT_TRUE(static_cast<bool>(stage));
        EXPECT_TRUE(static_cast<bool>(stage->GetPrimAtPath(red)));
        EXPECT_FALSE(static_cast<bool>(stage->GetPrimAtPath(blue)));
        EXPECT_TRUE(static_cast<bool>(stage->GetPrimAtPath(PXR_NS::SdfPath("/Fixed/Red"))));

        const PXR_NS::VtDictionary written = root->GetExpressionVariables();
        PXR_NS::VtDictionary changed = written;
        changed["LOOK"] = PXR_NS::VtValue(std::string("blue"));
        root->SetExpressionVariables(changed);
        EXPECT_FALSE(static_cast<bool>(stage->GetPrimAtPath(red)));
        EXPECT_TRUE(static_cast<bool>(stage->GetPrimAtPath(blue)));
        root->SetExpressionVariables(written);
    }

    static const std::vector<USDWrite::ExportModeEnum> kModes;
};

const std::vector<USDWrite::ExportModeEnum> USDWriteExplicitMetadataTest::kModes = {
    USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened, USDWrite::eExportModeFlattenLayers
};

TEST_F(USDWriteExplicitMetadataTest, TheRootHasTheProjectsValuesWhenNoNodeSetsThem)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    ASSERT_TRUE(reader && a);
    ProjectPtr project = getApp()->getProject();

    for (const USDWrite::ExportModeEnum mode : kModes) {
        SCOPED_TRACE((int)mode);
        PXR_NS::SdfLayerRefPtr root = writeShot(a, tmp, mode);
        ASSERT_TRUE(static_cast<bool>(root));
        EXPECT_EQ(std::string(project->isProjectUpAxisZ() ? "Z" : "Y"), upAxisOf(root));
        EXPECT_EQ(project->getProjectMetersPerUnit(), metersPerUnitOf(root));
        EXPECT_EQ(project->getProjectFrameRate(), root->GetFramesPerSecond());
        expectTimeRange(root, 1., 2.);
        EXPECT_EQ(std::string(), root->GetDocumentation());
    }
}

// The region lands in the root file, or in flattened mode is not written at all: either way the
// root has the values the payload has.
TEST_F(USDWriteExplicitMetadataTest, ExplicitMetadataLandsOnTheRoot)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr notes = configure(a, "preceding", "");
    NodePtr b = edit(notes, "b", 2.);
    ASSERT_TRUE(reader && a && notes && b);
    setUpAxisZ(notes);
    setNumber(notes, kUSDConfigureLayerParamMetersPerUnit, 0.5);
    setNumber(notes, kUSDConfigureLayerParamStartTime, 10.);
    setNumber(notes, kUSDConfigureLayerParamFramesPerSecond, 30.);
    setComment(notes, "shot notes");
    setCustomStrings(notes, { { "department", "lighting" } });

    for (const USDWrite::ExportModeEnum mode : kModes) {
        SCOPED_TRACE((int)mode);
        PXR_NS::SdfLayerRefPtr root = writeShot(b, tmp, mode);
        ASSERT_TRUE(static_cast<bool>(root));
        EXPECT_EQ(std::string("Z"), upAxisOf(root));
        EXPECT_EQ(0.5, metersPerUnitOf(root));
        // The end time is not set, so it stays the written range's.
        expectTimeRange(root, 10., 2.);
        EXPECT_EQ(30., root->GetFramesPerSecond());
        EXPECT_EQ(std::string("shot notes"), root->GetDocumentation());
        EXPECT_EQ(std::string("lighting"), customStringOf(root, "department"));
        expectAgrees(evaluate(b), root);
    }
}

TEST_F(USDWriteExplicitMetadataTest, SamplesOutsideAnExplicitTimeRangeAreWritten)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = animate(reader, "a");
    NodePtr notes = configure(a, "preceding", "");
    ASSERT_TRUE(reader && a && notes);
    setNumber(notes, kUSDConfigureLayerParamStartTime, 10.);
    setNumber(notes, kUSDConfigureLayerParamEndTime, 20.);

    const PXR_NS::SdfPath attributePath("/World/Asset/Geo.userProperties:a");
    const auto expectSamples = [&attributePath](const PXR_NS::SdfLayerRefPtr& layer) {
        const std::set<double> times = layer->ListTimeSamplesForPath(attributePath);
        ASSERT_FALSE(times.empty());
        EXPECT_DOUBLE_EQ(1., *times.begin());
        EXPECT_DOUBLE_EQ(2., *times.rbegin());
    };
    for (const USDWrite::ExportModeEnum mode : kModes) {
        SCOPED_TRACE((int)mode);
        PXR_NS::SdfLayerRefPtr root = writeShot(notes, tmp, mode);
        ASSERT_TRUE(static_cast<bool>(root));
        expectTimeRange(root, 10., 20.);
        expectSamples(root);
    }

    // The same, saved to a file of its own.
    setString(notes, kUSDConfigureLayerParamSavePath, "region.usda");
    QTemporaryDir saved;
    ASSERT_TRUE(saved.isValid());
    PXR_NS::SdfLayerRefPtr root = writeShot(notes, saved, USDWrite::eExportModeLayered);
    PXR_NS::SdfLayerRefPtr region = openRegion(saved, "region.usda");
    ASSERT_TRUE(root && region);
    expectTimeRange(root, 10., 20.);
    expectTimeRange(region, 10., 20.);
    expectSamples(region);
}

TEST_F(USDWriteExplicitMetadataTest, ASavedRegionsMetadataIsOnItsFileAndOnTheRoot)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr region = configure(a, "preceding", "region.usda");
    NodePtr b = edit(region, "b", 2.);
    ASSERT_TRUE(reader && a && region && b);
    setUpAxisZ(region);
    setNumber(region, kUSDConfigureLayerParamStartTime, 10.);
    setNumber(region, kUSDConfigureLayerParamEndTime, 20.);
    setNumber(region, kUSDConfigureLayerParamFramesPerSecond, 30.);
    setComment(region, "lighting pass");
    setCustomStrings(region, { { "department", "lighting" } });

    const auto expectConfigured = [](const PXR_NS::SdfLayerRefPtr& layer) {
        EXPECT_EQ(std::string("Z"), upAxisOf(layer));
        expectTimeRange(layer, 10., 20.);
        EXPECT_EQ(30., layer->GetFramesPerSecond());
        EXPECT_EQ(std::string("lighting pass"), layer->GetDocumentation());
        EXPECT_EQ(std::string("lighting"), customStringOf(layer, "department"));
    };
    for (const USDWrite::ExportModeEnum mode : kModes) {
        SCOPED_TRACE((int)mode);
        PXR_NS::SdfLayerRefPtr root = writeShot(b, tmp, mode);
        ASSERT_TRUE(static_cast<bool>(root));
        expectConfigured(root);
    }
    PXR_NS::SdfLayerRefPtr file = openRegion(tmp, "region.usda");
    ASSERT_TRUE(static_cast<bool>(file));
    EXPECT_TRUE(hasEdit(file, "a"));
    expectConfigured(file);
}

TEST_F(USDWriteExplicitMetadataTest, StageVariablesLandOnTheRoot)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr variables = configure(a, "preceding", "");
    NodePtr b = edit(variables, "b", 2.);
    ASSERT_TRUE(reader && a && variables && b);
    setStageVariables(variables, "red", "3");

    for (const USDWrite::ExportModeEnum mode : kModes) {
        SCOPED_TRACE((int)mode);
        PXR_NS::SdfLayerRefPtr root = writeShot(b, tmp, mode);
        ASSERT_TRUE(static_cast<bool>(root));
        expectStageVariables(root, "red", 3);
        expectAgrees(evaluate(b), root);
    }
}

TEST_F(USDWriteExplicitMetadataTest, ASavedRegionsStageVariablesAreOnItsFileAndOnTheRoot)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr region = configure(a, "preceding", "region.usda");
    NodePtr b = edit(region, "b", 2.);
    ASSERT_TRUE(reader && a && region && b);
    setStageVariables(region, "red", "3");

    PXR_NS::SdfLayerRefPtr root = writeShot(b, tmp, USDWrite::eExportModeLayered);
    PXR_NS::SdfLayerRefPtr file = openRegion(tmp, "region.usda");
    ASSERT_TRUE(root && file);
    EXPECT_TRUE(hasEdit(file, "a"));
    expectStageVariables(root, "red", 3);
    expectStageVariables(file, "red", 3);
}

TEST_F(USDWriteExplicitMetadataTest, AReferenceThroughAnExpressionInAFileFollowsTheVariable)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string expression = writeLooks(tmp);
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    PXR_NS::SdfLayerRefPtr scene = PXR_NS::SdfLayer::CreateNew(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(scene));
    ASSERT_TRUE(scene->ImportFromString(expressionScene(expression, tmp)));
    ASSERT_TRUE(scene->Save());
    NodePtr reader = after(PLUGINID_NATRON_USDREAD, NodePtr());
    KnobFile* file = reader ? getKnob<KnobFile>(reader, kUSDReadParamFile) : NULL;
    ASSERT_TRUE(file != NULL);
    file->setValue(path.toStdString());
    NodePtr variables = configure(reader, "preceding", "");
    ASSERT_TRUE(bool(variables));
    setStageVariables(variables, "red", "3");

    for (const USDWrite::ExportModeEnum mode : { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattenLayers }) {
        SCOPED_TRACE((int)mode);
        PXR_NS::SdfLayerRefPtr root = writeShot(variables, tmp, mode);
        ASSERT_TRUE(static_cast<bool>(root));
        expectStageVariables(root, "red", 3);
        expectFollowsLook(root);
    }
}

TEST_F(USDWriteExplicitMetadataTest, ASublayerThroughAnExpressionInAFileFollowsTheVariable)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string expression = writeLooks(tmp);
    const QString path = tmp.path() + QString::fromUtf8("/scene.usda");
    PXR_NS::SdfLayerRefPtr scene = PXR_NS::SdfLayer::CreateNew(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(scene));
    ASSERT_TRUE(scene->ImportFromString("#usda 1.0\n(\n    subLayers = [\n        @" + expression + "@\n    ]\n)\n"));
    ASSERT_TRUE(scene->Save());
    NodePtr reader = after(PLUGINID_NATRON_USDREAD, NodePtr());
    KnobFile* file = reader ? getKnob<KnobFile>(reader, kUSDReadParamFile) : NULL;
    ASSERT_TRUE(file != NULL);
    file->setValue(path.toStdString());
    NodePtr variables = configure(reader, "preceding", "");
    ASSERT_TRUE(bool(variables));
    setStageVariables(variables, "red", "3");

    PXR_NS::SdfLayerRefPtr root = writeShot(variables, tmp, USDWrite::eExportModeLayered);
    ASSERT_TRUE(static_cast<bool>(root));
    expectStageVariables(root, "red", 3);
    const std::vector<std::string> subLayers = scene->GetSubLayerPaths();
    EXPECT_EQ(std::vector<std::string>(1, expression), subLayers);

    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(root);
    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_TRUE(static_cast<bool>(stage->GetPrimAtPath(PXR_NS::SdfPath("/Look/Red"))));
    PXR_NS::VtDictionary changed = root->GetExpressionVariables();
    changed["LOOK"] = PXR_NS::VtValue(std::string("blue"));
    root->SetExpressionVariables(changed);
    EXPECT_FALSE(static_cast<bool>(stage->GetPrimAtPath(PXR_NS::SdfPath("/Look/Red"))));
    EXPECT_TRUE(static_cast<bool>(stage->GetPrimAtPath(PXR_NS::SdfPath("/Look/Blue"))));
}

// A layer of the scene itself, whose asset paths the write rewrites in both modes.
TEST_F(USDWriteExplicitMetadataTest, AReferenceThroughAnExpressionInTheSceneIsWrittenAsAuthored)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const std::string expression = writeLooks(tmp);
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("expression");
    ASSERT_TRUE(layer->ImportFromString(expressionScene(expression, tmp)));
    NodePtr variables = configure(read(kLayerStackScene), "preceding", "");
    ASSERT_TRUE(bool(variables));
    setStageVariables(variables, "red", "3");
    const ScenePayload scene = SceneOps::appendLayer(evaluate(variables), layer, 1);

    for (const USDWrite::ExportModeEnum mode : { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattenLayers }) {
        SCOPED_TRACE((int)mode);
        ExportSettings settings;
        settings.outputPath = shotDir(tmp, mode) + QString::fromUtf8("/shot.usda");
        settings.exportMode = mode;
        UsdExport::ExportReport report;
        ASSERT_TRUE(UsdExport::writeScene(scene, settings, &report)) << report.error.toStdString();
        PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::FindOrOpen(settings.outputPath.toStdString());
        ASSERT_TRUE(static_cast<bool>(root));
        expectStageVariables(root, "red", 3);
        expectFollowsLook(root);

        const auto referenceOf = [&root](const char* path) {
            PXR_NS::SdfReferenceListOp references;
            root->HasField(PXR_NS::SdfPath(path), PXR_NS::SdfFieldKeys->References, &references);
            const std::vector<PXR_NS::SdfReference> items = references.GetAppliedItems();

            return (items.size() == 1) ? items[0].GetAssetPath() : std::string();
        };
        EXPECT_EQ(expression, referenceOf("/Variable"));
        EXPECT_EQ(std::string("../looks/red.usda"), referenceOf("/Fixed"));
        const PXR_NS::SdfAttributeSpecHandle texture = root->GetAttributeAtPath(PXR_NS::SdfPath("/Variable.texture"));
        ASSERT_TRUE(static_cast<bool>(texture));
        const PXR_NS::VtValue texturePath = texture->GetDefaultValue();
        ASSERT_TRUE(texturePath.IsHolding<PXR_NS::SdfAssetPath>());
        EXPECT_EQ(std::string("`\"./${LOOK}.png\"`"), texturePath.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath());
    }
}

TEST_F(USDWriteExplicitMetadataTest, ALayerBreakKeepsTheMetadataOnTheRoot)
{
    NodePtr reader = read(kLayerStackScene);
    ASSERT_TRUE(bool(reader));

    for (const bool breakFirst : { true, false }) {
        SCOPED_TRACE(breakFirst ? "break, then configure" : "configure, then break");
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        NodePtr a = edit(reader, "a", 1.);
        NodePtr above = (a && breakFirst) ? layerBreak(a) : a;
        NodePtr notes = configure(above, "preceding", "");
        NodePtr below = (notes && !breakFirst) ? layerBreak(notes) : notes;
        NodePtr b = edit(below, "b", 2.);
        ASSERT_TRUE(a && above && notes && below && b);
        setUpAxisZ(notes);
        setNumber(notes, kUSDConfigureLayerParamStartTime, 10.);
        setComment(notes, "shot notes");
        setCustomStrings(notes, { { "department", "lighting" } });

        for (const USDWrite::ExportModeEnum mode : kModes) {
            SCOPED_TRACE((int)mode);
            PXR_NS::SdfLayerRefPtr root = writeShot(b, tmp, mode);
            ASSERT_TRUE(static_cast<bool>(root));
            EXPECT_TRUE(hasEdit(root, "b"));
            EXPECT_FALSE(hasEdit(root, "a"));
            EXPECT_EQ(std::string("Z"), upAxisOf(root));
            expectTimeRange(root, 10., 2.);
            EXPECT_EQ(std::string("shot notes"), root->GetDocumentation());
            EXPECT_EQ(std::string("lighting"), customStringOf(root, "department"));
        }
    }
}

// The region with no Save Path is the root file's own, so its values win there over those of the
// stronger region, which has a file. Only a layered write tells the two apart.
TEST_F(USDWriteExplicitMetadataTest, ARegionOfTheRootWinsOverAStrongerSavedOne)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr notes = configure(a, "preceding", "");
    NodePtr b = edit(notes, "b", 2.);
    NodePtr saved = configure(b, "preceding", "region.usda");
    NodePtr c = edit(saved, "c", 3.);
    ASSERT_TRUE(reader && a && notes && b && saved && c);
    setNumber(notes, kUSDConfigureLayerParamStartTime, 10.);
    setComment(notes, "root notes");
    setCustomStrings(notes, { { "owner", "root" } });
    setNumber(saved, kUSDConfigureLayerParamStartTime, 20.);
    setNumber(saved, kUSDConfigureLayerParamEndTime, 90.);
    setComment(saved, "region notes");
    setCustomStrings(saved, { { "owner", "region" }, { "department", "lighting" } });

    for (const USDWrite::ExportModeEnum mode : kModes) {
        SCOPED_TRACE((int)mode);
        const bool layered = (mode == USDWrite::eExportModeLayered);
        PXR_NS::SdfLayerRefPtr root = writeShot(c, tmp, mode);
        ASSERT_TRUE(static_cast<bool>(root));
        expectTimeRange(root, layered ? 10. : 20., 90.);
        EXPECT_EQ(std::string(layered ? "root notes" : "region notes"), root->GetDocumentation());
        EXPECT_EQ(std::string(layered ? "root" : "region"), customStringOf(root, "owner"));
        EXPECT_EQ(std::string("lighting"), customStringOf(root, "department"));
    }
    PXR_NS::SdfLayerRefPtr file = openRegion(tmp, "region.usda");
    ASSERT_TRUE(static_cast<bool>(file));
    EXPECT_TRUE(hasEdit(file, "b"));
    EXPECT_FALSE(hasEdit(file, "a"));
    expectTimeRange(file, 20., 90.);
    EXPECT_EQ(std::string("region notes"), file->GetDocumentation());
    EXPECT_EQ(std::string("region"), customStringOf(file, "owner"));
}

TEST_F(USDWriteExplicitMetadataTest, MergedConfiguredBranchesReachTheRootFieldByField)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr weaker = configure(a, "preceding", "weaker.usda");
    NodePtr stronger = configure(light("/Key"), "preceding", "stronger.usda");
    ASSERT_TRUE(reader && a && weaker && stronger);
    NodePtr merged = merge({ weaker, stronger });
    NodePtr d = edit(merged, "d", 4.);
    ASSERT_TRUE(merged && d);
    setUpAxisZ(weaker);
    setNumber(weaker, kUSDConfigureLayerParamStartTime, 10.);
    setComment(weaker, "weaker");
    setCustomStrings(weaker, { { "owner", "weaker" }, { "first", "1" } });
    setNumber(stronger, kUSDConfigureLayerParamEndTime, 90.);
    setComment(stronger, "stronger");
    setCustomStrings(stronger, { { "owner", "stronger" }, { "second", "2" } });

    for (const USDWrite::ExportModeEnum mode : kModes) {
        SCOPED_TRACE((int)mode);
        PXR_NS::SdfLayerRefPtr root = writeShot(d, tmp, mode);
        ASSERT_TRUE(static_cast<bool>(root));
        EXPECT_EQ(std::string("Z"), upAxisOf(root));
        expectTimeRange(root, 10., 90.);
        EXPECT_EQ(std::string("stronger"), root->GetDocumentation());
        EXPECT_EQ(std::string("stronger"), customStringOf(root, "owner"));
        EXPECT_EQ(std::string("1"), customStringOf(root, "first"));
        EXPECT_EQ(std::string("2"), customStringOf(root, "second"));
        expectAgrees(evaluate(d), root);
    }

    PXR_NS::SdfLayerRefPtr weakerFile = openRegion(tmp, "weaker.usda");
    PXR_NS::SdfLayerRefPtr strongerFile = openRegion(tmp, "stronger.usda");
    ASSERT_TRUE(weakerFile && strongerFile);
    EXPECT_EQ(10., weakerFile->GetStartTimeCode());
    EXPECT_FALSE(weakerFile->HasEndTimeCode());
    EXPECT_EQ(std::string("weaker"), weakerFile->GetDocumentation());
    EXPECT_EQ(std::string("weaker"), customStringOf(weakerFile, "owner"));
    EXPECT_EQ(std::string(), customStringOf(weakerFile, "second"));
    EXPECT_EQ(90., strongerFile->GetEndTimeCode());
    EXPECT_FALSE(strongerFile->HasStartTimeCode());
    EXPECT_EQ(std::string("stronger"), strongerFile->GetDocumentation());
    EXPECT_EQ(std::string("stronger"), customStringOf(strongerFile, "owner"));
    EXPECT_EQ(std::string(), customStringOf(strongerFile, "first"));
}

// Two branches each saving their layers to lights.usda.
class USDWriteSaveCollisionTest
    : public USDWriteSaveRegionTest {
protected:
    NodePtr createCollidingGraph(NodePtr* first,
                                 NodePtr* second)
    {
        NodePtr reader = read(kLayerStackScene);
        NodePtr a = edit(reader, "a", 1.);
        *first = configure(a, "preceding", "lights.usda");
        NodePtr key = light("/Key");
        *second = configure(key, "preceding", "lights.usda");
        if (!*first || !*second) {
            return NodePtr();
        }

        return merge({ *first, *second });
    }
};

TEST_F(USDWriteSaveCollisionTest, SharedSavePathsFailUnderError)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr first;
    NodePtr second;
    NodePtr graph = createCollidingGraph(&first, &second);
    ASSERT_TRUE(bool(graph));

    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    NodePtr writer = write(graph, outDir + QString::fromUtf8("/shot.usda"), USDWrite::eExportModeLayered, eStatusFailed);
    ASSERT_TRUE(bool(writer));
    const QString text = message(writer);
    EXPECT_TRUE(text.contains(QString::fromStdString(first->getFullyQualifiedName()))) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromStdString(second->getFullyQualifiedName()))) << text.toStdString();
    EXPECT_TRUE(fileNames(outDir).isEmpty());
}

// The node checks its export off the main thread whenever its input or controls change: the
// collision is its error before anything renders it. A change upstream leaves that error as it is
// until a viewer render or an open settings panel reports the node's hash; the check then clears
// it once the Save Paths differ.
TEST_F(USDWriteSaveCollisionTest, ACollisionIsTheNodesErrorBeforeARender)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr first;
    NodePtr second;
    NodePtr graph = createCollidingGraph(&first, &second);
    ASSERT_TRUE(bool(graph));

    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    NodePtr writer = createWriter(graph, outDir + QString::fromUtf8("/shot.usda"), USDWrite::eExportModeLayered, 1, 2);
    ASSERT_TRUE(writer && getWriter(writer));
    setSaveCollisions(writer, USDWrite::eSaveCollisionsError);

    const auto pumpUntil = [](const std::function<bool()>& condition) {
        const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!condition() && (std::chrono::steady_clock::now() < end)) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }

        return condition();
    };
    ASSERT_TRUE(pumpUntil([&writer]() { return writer->hasPersistentMessage(); }));
    const QString text = message(writer);
    EXPECT_TRUE(text.contains(QString::fromStdString(first->getFullyQualifiedName()))) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromStdString(second->getFullyQualifiedName()))) << text.toStdString();
    EXPECT_EQ(0u, getWriter(writer)->getWriteCount());
    EXPECT_FALSE(QFileInfo::exists(outDir));

    setString(second, kUSDConfigureLayerParamSavePath, "key.usda");
    const std::chrono::steady_clock::time_point settled = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (std::chrono::steady_clock::now() < settled) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_TRUE(writer->hasPersistentMessage());

    writer->getEffectInstance()->onNodeHashChanged(writer->getHashValue());
    EXPECT_TRUE(pumpUntil([&writer]() { return !writer->hasPersistentMessage(); })) << message(writer).toStdString();
    EXPECT_EQ(0u, getWriter(writer)->getWriteCount());
}

TEST_F(USDWriteSaveCollisionTest, SharedSavePathsMergeIntoOneFile)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr first;
    NodePtr second;
    NodePtr graph = createCollidingGraph(&first, &second);
    ASSERT_TRUE(bool(graph));

    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    const QString path = outDir + QString::fromUtf8("/shot.usda");
    NodePtr writer = createWriter(graph, path, USDWrite::eExportModeLayered, 1, 2);
    ASSERT_TRUE(writer && getWriter(writer));
    setSaveCollisions(writer, USDWrite::eSaveCollisionsMerge);
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 2)) << message(writer).toStdString();
    EXPECT_EQ(QStringList() << QString::fromUtf8("lights.usda") << QString::fromUtf8("shot.usda"), fileNames(outDir));

    const QString lightsPath = outDir + QString::fromUtf8("/lights.usda");
    PXR_NS::SdfLayerRefPtr lights = PXR_NS::SdfLayer::FindOrOpen(lightsPath.toStdString());
    PXR_NS::SdfLayerRefPtr shot = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(lights && shot);
    EXPECT_TRUE(hasEdit(lights, "a"));
    EXPECT_TRUE(static_cast<bool>(lights->GetPrimAtPath(PXR_NS::SdfPath("/Key"))));
    EXPECT_EQ(QStringList() << lightsPath, absoluteSubLayers(shot));
    EXPECT_FALSE(static_cast<bool>(shot->GetPrimAtPath(PXR_NS::SdfPath("/Key"))));
    EXPECT_EQ(describeGraph(graph), describeFile(path));
}

TEST_F(USDWriteSaveCollisionTest, ARegionSavedAsTheOutputAlwaysFails)
{
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr region = configure(a, "preceding", "shot.usda");
    ASSERT_TRUE(reader && a && region);
    for (const USDWrite::SaveCollisionsEnum collisions : { USDWrite::eSaveCollisionsError, USDWrite::eSaveCollisionsMerge }) {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        NodePtr writer = createWriter(region, tmp.path() + QString::fromUtf8("/shot.usda"), USDWrite::eExportModeLayered, 1, 2);
        ASSERT_TRUE(writer && getWriter(writer));
        setSaveCollisions(writer, collisions);
        EXPECT_EQ(eStatusFailed, writeOffMainThread(writer, 1, 2)) << collisions;
        EXPECT_TRUE(message(writer).contains(QString::fromStdString(region->getFullyQualifiedName()))) << message(writer).toStdString();
        EXPECT_TRUE(fileNames(tmp.path()).isEmpty()) << collisions;
    }
}

// A region nested in another saving to the same file is that file: under Merge Into One File it
// is flattened into it rather than sublayered by it, and under Error it collides.
TEST_F(USDWriteSaveCollisionTest, NestedRegionsSharingASavePath)
{
    NodePtr reader = read(kLayerStackScene);
    NodePtr outer = configure(reader, "following", "lights.usda");
    NodePtr a = edit(outer, "a", 1.);
    NodePtr inner = configure(a, "following", "lights.usda");
    NodePtr b = edit(inner, "b", 2.);
    NodePtr innerEnd = after(PLUGINID_NATRON_USDLAYEREND, b);
    NodePtr outerEnd = after(PLUGINID_NATRON_USDLAYEREND, innerEnd);
    NodePtr d = edit(outerEnd, "d", 4.);
    ASSERT_TRUE(reader && outer && a && inner && b && innerEnd && outerEnd && d);

    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        const QString outDir = tmp.path() + QString::fromUtf8("/out");
        NodePtr writer = write(d, outDir + QString::fromUtf8("/shot.usda"), USDWrite::eExportModeLayered, eStatusFailed);
        ASSERT_TRUE(bool(writer));
        const QString text = message(writer);
        EXPECT_TRUE(text.contains(QString::fromStdString(outer->getFullyQualifiedName()))) << text.toStdString();
        EXPECT_TRUE(text.contains(QString::fromStdString(inner->getFullyQualifiedName()))) << text.toStdString();
        EXPECT_TRUE(fileNames(outDir).isEmpty());
    }

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    const QString path = outDir + QString::fromUtf8("/shot.usda");
    NodePtr writer = createWriter(d, path, USDWrite::eExportModeLayered, 1, 2);
    ASSERT_TRUE(writer && getWriter(writer));
    setSaveCollisions(writer, USDWrite::eSaveCollisionsMerge);
    ASSERT_EQ(eStatusOK, writeOffMainThread(writer, 1, 2)) << message(writer).toStdString();

    const QString lightsPath = outDir + QString::fromUtf8("/lights.usda");
    PXR_NS::SdfLayerRefPtr lights = PXR_NS::SdfLayer::FindOrOpen(lightsPath.toStdString());
    PXR_NS::SdfLayerRefPtr shot = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(lights && shot);
    EXPECT_TRUE(hasEdit(lights, "a") && hasEdit(lights, "b"));
    EXPECT_FALSE(hasEdit(lights, "d"));
    EXPECT_FALSE(absoluteSubLayers(lights).contains(lightsPath));
    EXPECT_TRUE(absoluteSubLayers(shot).contains(lightsPath));
    EXPECT_TRUE(hasEdit(shot, "d"));
    EXPECT_EQ(describeGraph(d), describeFile(path));
}

// Two spellings of one file through a symbolic link are one Save Path: they collide, and an alias
// of the output is the output.
TEST_F(USDWriteSaveCollisionTest, SymbolicLinkAliasesAreOneSavePath)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString realDir = tmp.path() + QString::fromUtf8("/real");
    const QString aliasDir = tmp.path() + QString::fromUtf8("/alias");
    ASSERT_TRUE(QDir().mkpath(realDir));
    ASSERT_TRUE(QFile::link(realDir, aliasDir));

    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr first = configure(a, "preceding", (realDir + QString::fromUtf8("/lights.usda")).toStdString().c_str());
    NodePtr key = light("/Key");
    NodePtr second = configure(key, "preceding", (aliasDir + QString::fromUtf8("/lights.usda")).toStdString().c_str());
    ASSERT_TRUE(reader && a && first && key && second);
    NodePtr graph = merge({ first, second });
    ASSERT_TRUE(bool(graph));

    NodePtr writer = write(graph, realDir + QString::fromUtf8("/shot.usda"), USDWrite::eExportModeLayered, eStatusFailed);
    ASSERT_TRUE(bool(writer));
    QString text = message(writer);
    EXPECT_TRUE(text.contains(QString::fromStdString(first->getFullyQualifiedName()))) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromStdString(second->getFullyQualifiedName()))) << text.toStdString();
    EXPECT_TRUE(fileNames(realDir).isEmpty());

    setString(first, kUSDConfigureLayerParamSavePath, (aliasDir + QString::fromUtf8("/shot.usda")).toStdString().c_str());
    setString(second, kUSDConfigureLayerParamSavePath, "key.usda");
    writer = write(graph, realDir + QString::fromUtf8("/shot.usda"), USDWrite::eExportModeLayered, eStatusFailed);
    ASSERT_TRUE(bool(writer));
    text = message(writer);
    EXPECT_TRUE(text.contains(QString::fromStdString(first->getFullyQualifiedName()))) << text.toStdString();
    EXPECT_TRUE(fileNames(realDir).isEmpty());
}

// A Save Path named as the output's sidecars would be removed by a later write's sweep of stale
// sidecars once the region is gone, so it is refused.
TEST_F(USDWriteSaveCollisionTest, ASavePathNamedAsASidecarFails)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr region = configure(a, "preceding", "shot_layer1.usda");
    ASSERT_TRUE(reader && a && region);

    NodePtr writer = write(region, tmp.path() + QString::fromUtf8("/shot.usda"), USDWrite::eExportModeLayered, eStatusFailed);
    ASSERT_TRUE(bool(writer));
    EXPECT_TRUE(message(writer).contains(QString::fromStdString(region->getFullyQualifiedName()))) << message(writer).toStdString();
    EXPECT_TRUE(fileNames(tmp.path()).isEmpty());

    // Elsewhere than beside the output, the sweep never reaches it.
    setString(region, kUSDConfigureLayerParamSavePath, "sub/shot_layer1.usda");
    ASSERT_TRUE(bool(write(region, tmp.path() + QString::fromUtf8("/shot.usda"), USDWrite::eExportModeLayered)));
    EXPECT_TRUE(QFileInfo(tmp.path() + QString::fromUtf8("/sub/shot_layer1.usda")).exists());
}

// Time codes per second set on a region are metadata: the written files compose to the graph's
// stage at the times the graph has, whatever rates the root, an outer and a nested region declare.
TEST_F(USDWriteSaveRegionTest, RegionTimeCodesPerSecondKeepTheTiming)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const auto animate = [this](const NodePtr& input, const char* name, double first, double second) {
        NodePtr node = edit(input, name, first);
        KnobDouble* knob = node ? getKnob<KnobDouble>(node, kUSDSetAttributeParamValue) : NULL;
        EXPECT_TRUE(knob != NULL) << name;
        if (knob) {
            knob->setValueAtTime(1., first, ViewSpec::all(), 0);
            knob->setValueAtTime(2., second, ViewSpec::all(), 0);
        }

        return node;
    };
    const auto setRate = [](const NodePtr& node, double tcps) {
        KnobDouble* knob = getKnob<KnobDouble>(node, kUSDConfigureLayerParamTimeCodesPerSecond);
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(tcps);
        }
        author(node, kUSDConfigureLayerParamTimeCodesPerSecond);
    };
    NodePtr reader = read(kLayerStackScene);
    NodePtr outer = configure(reader, "following", "outer.usda");
    // b lies weaker than the nested region's file, so the write puts it in a sidecar of the
    // outer file, at the outer file's rate; a lies stronger and stays in the outer file.
    NodePtr b = animate(outer, "b", 1., 2.);
    NodePtr nested = configure(b, "following", "nested/inner.usda");
    NodePtr c = animate(nested, "c", 3., 4.);
    NodePtr innerEnd = after(PLUGINID_NATRON_USDLAYEREND, c);
    NodePtr a = animate(innerEnd, "a", 7., 8.);
    NodePtr outerEnd = after(PLUGINID_NATRON_USDLAYEREND, a);
    NodePtr d = animate(outerEnd, "d", 5., 6.);
    NodePtr root = configure(d, "preceding", "");
    ASSERT_TRUE(reader && outer && b && nested && c && innerEnd && a && outerEnd && d && root);
    setRate(outer, 48.);
    setRate(nested, 12.);
    setRate(root, 30.);

    const QString path = tmp.path() + QString::fromUtf8("/shot.usda");
    ASSERT_TRUE(bool(write(root, path, USDWrite::eExportModeLayered)));
    const QString outerPath = tmp.path() + QString::fromUtf8("/outer.usda");
    const QString innerPath = tmp.path() + QString::fromUtf8("/nested/inner.usda");
    PXR_NS::SdfLayerRefPtr shot = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    PXR_NS::SdfLayerRefPtr outerLayer = PXR_NS::SdfLayer::FindOrOpen(outerPath.toStdString());
    PXR_NS::SdfLayerRefPtr innerLayer = PXR_NS::SdfLayer::FindOrOpen(innerPath.toStdString());
    ASSERT_TRUE(shot && outerLayer && innerLayer);
    EXPECT_EQ(30., shot->GetTimeCodesPerSecond());
    EXPECT_EQ(48., outerLayer->GetTimeCodesPerSecond());
    EXPECT_EQ(12., innerLayer->GetTimeCodesPerSecond());
    EXPECT_TRUE(hasEdit(outerLayer, "a") && hasEdit(innerLayer, "c") && hasEdit(shot, "d"));
    EXPECT_FALSE(hasEdit(outerLayer, "b") || hasEdit(outerLayer, "c") || hasEdit(shot, "a") || hasEdit(shot, "b") || hasEdit(shot, "c"));

    // Composition scales a sublayer's times by parent rate / child rate, so each authored scale is
    // child rate / parent rate, and the sidecar shares its parent's rate and needs none.
    const QStringList shotSubLayers = absoluteSubLayers(shot);
    const int outerIndex = shotSubLayers.indexOf(outerPath);
    ASSERT_TRUE(outerIndex >= 0);
    EXPECT_DOUBLE_EQ(48. / 30., shot->GetSubLayerOffset(outerIndex).GetScale());
    EXPECT_DOUBLE_EQ(0., shot->GetSubLayerOffset(outerIndex).GetOffset());
    const QStringList outerSubLayers = absoluteSubLayers(outerLayer);
    ASSERT_EQ(2, outerSubLayers.size());
    EXPECT_EQ(innerPath, outerSubLayers[0]);
    EXPECT_DOUBLE_EQ(12. / 48., outerLayer->GetSubLayerOffset(0).GetScale());
    EXPECT_DOUBLE_EQ(0., outerLayer->GetSubLayerOffset(0).GetOffset());
    PXR_NS::SdfLayerRefPtr sidecar = PXR_NS::SdfLayer::FindOrOpen(outerSubLayers[1].toStdString());
    ASSERT_TRUE(static_cast<bool>(sidecar));
    EXPECT_TRUE(hasEdit(sidecar, "b"));
    EXPECT_FALSE(hasEdit(sidecar, "a") || hasEdit(sidecar, "c"));
    EXPECT_EQ(48., sidecar->GetTimeCodesPerSecond());
    EXPECT_TRUE(outerLayer->GetSubLayerOffset(1).IsIdentity());

    const std::vector<double> times = { 1., 1.5, 2. };
    EXPECT_EQ(describeComposed(composeOutput(root), times), describeComposed(PXR_NS::UsdStage::Open(path.toStdString()), times));
}

TEST_F(USDWriteSaveRegionTest, ARegionAboveABreakWritesNoFile)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr region = configure(a, "preceding", "above.usda");
    NodePtr brk = region ? layerBreak(region) : NodePtr();
    NodePtr b = edit(brk, "b", 2.);
    ASSERT_TRUE(reader && a && region && brk && b);

    const QString path = tmp.path() + QString::fromUtf8("/shot.usda");
    ASSERT_TRUE(bool(write(b, path, USDWrite::eExportModeLayered)));
    EXPECT_EQ(QStringList() << QString::fromUtf8("shot.usda"), fileNames(tmp.path()));
    PXR_NS::SdfLayerRefPtr shot = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(shot));
    EXPECT_TRUE(shot->GetSubLayerPaths().empty());
    EXPECT_TRUE(hasEdit(shot, "b"));
    EXPECT_FALSE(hasEdit(shot, "a"));
}

TEST_F(USDWriteSaveRegionTest, AFollowingRegionClosesAtAMerge)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr region = configure(reader, "following", "branch.usda");
    NodePtr a = edit(region, "a", 1.);
    NodePtr key = light("/Key");
    ASSERT_TRUE(reader && region && a && key);
    NodePtr merged = merge({ a, key });
    NodePtr c = edit(merged, "c", 3.);
    ASSERT_TRUE(merged && c);

    const QString path = tmp.path() + QString::fromUtf8("/shot.usda");
    ASSERT_TRUE(bool(write(c, path, USDWrite::eExportModeLayered)));
    // The read file lies below the region file in the stack, so it is written as a sidecar.
    EXPECT_EQ(QStringList() << QString::fromUtf8("branch.usda") << QString::fromUtf8("shot.usda") << QString::fromUtf8("shot_layer1.usda"), fileNames(tmp.path()));
    PXR_NS::SdfLayerRefPtr branch = PXR_NS::SdfLayer::FindOrOpen((tmp.path() + QString::fromUtf8("/branch.usda")).toStdString());
    PXR_NS::SdfLayerRefPtr shot = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(branch && shot);
    EXPECT_TRUE(hasEdit(branch, "a"));
    EXPECT_FALSE(static_cast<bool>(branch->GetPrimAtPath(PXR_NS::SdfPath("/Key"))));
    EXPECT_FALSE(hasEdit(branch, "c"));
    EXPECT_TRUE(static_cast<bool>(shot->GetPrimAtPath(PXR_NS::SdfPath("/Key"))));
    EXPECT_TRUE(hasEdit(shot, "c"));
    EXPECT_EQ(describeGraph(c), describeFile(path));
}

TEST_F(USDWriteSaveRegionTest, PrecedingAfterAMergeGathersBothBranches)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr key = light("/Key");
    ASSERT_TRUE(reader && a && key);
    NodePtr merged = merge({ a, key });
    NodePtr region = configure(merged, "preceding", "gathered.usda");
    NodePtr d = edit(region, "d", 4.);
    ASSERT_TRUE(merged && region && d);

    const QString path = tmp.path() + QString::fromUtf8("/shot.usda");
    ASSERT_TRUE(bool(write(d, path, USDWrite::eExportModeLayered)));
    EXPECT_EQ(QStringList() << QString::fromUtf8("gathered.usda") << QString::fromUtf8("shot.usda"), fileNames(tmp.path()));
    PXR_NS::SdfLayerRefPtr gathered = PXR_NS::SdfLayer::FindOrOpen((tmp.path() + QString::fromUtf8("/gathered.usda")).toStdString());
    PXR_NS::SdfLayerRefPtr shot = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(gathered && shot);
    EXPECT_TRUE(hasEdit(gathered, "a"));
    EXPECT_TRUE(static_cast<bool>(gathered->GetPrimAtPath(PXR_NS::SdfPath("/Key"))));
    EXPECT_FALSE(hasEdit(gathered, "d"));
    EXPECT_TRUE(hasEdit(shot, "d"));
    EXPECT_FALSE(static_cast<bool>(shot->GetPrimAtPath(PXR_NS::SdfPath("/Key"))));
    EXPECT_EQ(describeGraph(d), describeFile(path));
}

TEST_F(USDWriteSaveRegionTest, AnEndWithNoOpenRegionWritesAsIfAbsent)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr a = edit(reader, "a", 1.);
    NodePtr end = after(PLUGINID_NATRON_USDLAYEREND, a);
    NodePtr b = edit(end, "b", 2.);
    ASSERT_TRUE(reader && a && end && b);

    ASSERT_TRUE(bool(write(b, tmp.path() + QString::fromUtf8("/ended.usda"), USDWrite::eExportModeLayered)));
    end->setNodeDisabled(true);
    ASSERT_TRUE(bool(write(b, tmp.path() + QString::fromUtf8("/plain.usda"), USDWrite::eExportModeLayered)));
    std::map<QString, QByteArray> contents = fileContents(tmp.path());
    EXPECT_EQ(QStringList() << QString::fromUtf8("ended.usda") << QString::fromUtf8("plain.usda"), fileNames(tmp.path()));
    EXPECT_FALSE(contents[QString::fromUtf8("plain.usda")].isEmpty());
    EXPECT_EQ(contents[QString::fromUtf8("plain.usda")], contents[QString::fromUtf8("ended.usda")]);
}

TEST_F(USDWriteSaveRegionTest, FlattenLayersWritesOneFileKeepingArcs)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr reader = read(kLayerStackScene);
    NodePtr variant = after(PLUGINID_NATRON_USDVARIANT, reader);
    ASSERT_TRUE(reader && variant);
    setString(variant, kUSDVariantParamPrimPattern, "/World/Asset");
    setString(variant, kUSDVariantParamVariantSet, "look");
    setString(variant, kUSDVariantParamVariant, "right");
    NodePtr a = edit(variant, "a", 1.);
    NodePtr reference = after(PLUGINID_NATRON_USDREFERENCE, a);
    ASSERT_TRUE(a && reference);
    setString(reference, kSceneParamPrimPath, "/World/Ext");
    KnobChoice* sourceKnob = getKnob<KnobChoice>(reference, kUSDReferenceParamSource);
    KnobFile* fileKnob = getKnob<KnobFile>(reference, kUSDReferenceParamFile);
    ASSERT_TRUE(sourceKnob && fileKnob);
    sourceKnob->setValueFromID("file", 0);
    fileKnob->setValue(std::string(kReferencedScene));
    // A region is not written in this mode.
    NodePtr region = configure(reference, "preceding", "region.usda");
    ASSERT_TRUE(bool(region));

    const QString path = tmp.path() + QString::fromUtf8("/shot.usda");
    ASSERT_TRUE(bool(write(region, path, USDWrite::eExportModeFlattenLayers)));
    EXPECT_EQ(QStringList() << QString::fromUtf8("shot.usda"), fileNames(tmp.path()));

    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(layer));
    EXPECT_TRUE(layer->GetSubLayerPaths().empty());
    EXPECT_TRUE(static_cast<bool>(layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Cam"))));
    EXPECT_TRUE(hasEdit(layer, "a"));
    PXR_NS::SdfPrimSpecHandle asset = layer->GetPrimAtPath(PXR_NS::SdfPath("/World/Asset"));
    ASSERT_TRUE(static_cast<bool>(asset));
    const PXR_NS::SdfVariantSetsProxy variantSets = asset->GetVariantSets();
    ASSERT_TRUE(variantSets.count("look") != 0);
    const PXR_NS::SdfVariantSetSpecHandle look = (*variantSets.find("look")).second;
    ASSERT_TRUE(static_cast<bool>(look));
    EXPECT_EQ((std::size_t)2, look->GetVariantList().size());
    const PXR_NS::SdfVariantSelectionMap selections = asset->GetVariantSelections();
    ASSERT_TRUE(selections.count("look") != 0);
    EXPECT_EQ(std::string("right"), selections.find("look")->second);

    PXR_NS::SdfReferenceListOp referenceList;
    ASSERT_TRUE(layer->HasField(PXR_NS::SdfPath("/World/Ext"), PXR_NS::SdfFieldKeys->References, &referenceList));
    const std::vector<PXR_NS::SdfReference> references = referenceList.GetAppliedItems();
    ASSERT_EQ((std::size_t)1, references.size());
    EXPECT_EQ(cleanAbsolute(QString::fromUtf8(kReferencedScene)),
              cleanAbsolute(QDir(tmp.path()).absoluteFilePath(QString::fromStdString(references[0].GetAssetPath()))));

    EXPECT_EQ(describeGraph(region), describeFile(path));
}

TEST_F(USDWriteSaveRegionTest, FlattenLayersInlinesReferencedStacks)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr grafts = createGraph(kReferenceScene, 0.);
    NodePtr marker = read(kReferencedScene);
    NodePtr source = marker ? prune(marker, "/Root/Nothing") : NodePtr();
    NodePtr reference = after(PLUGINID_NATRON_USDREFERENCE, grafts);
    ASSERT_TRUE(grafts && source && reference);
    setString(reference, kSceneParamPrimPath, "/Ext");
    KnobChoice* sourceKnob = getKnob<KnobChoice>(reference, kUSDReferenceParamSource);
    ASSERT_TRUE(sourceKnob != NULL);
    sourceKnob->setValueFromID("input", 0);
    ASSERT_TRUE(reference->connectInput(source, 1));

    const QString path = tmp.path() + QString::fromUtf8("/shot.usda");
    ASSERT_TRUE(bool(write(reference, path, USDWrite::eExportModeFlattenLayers)));
    EXPECT_EQ(QStringList() << QString::fromUtf8("shot.usda"), fileNames(tmp.path()));

    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::FindOrOpen(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(layer));
    EXPECT_TRUE(layer->GetSubLayerPaths().empty());
    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& specPath) {
        PXR_NS::SdfReferenceListOp referenceList;
        if (specPath.IsPrimPath() && layer->HasField(specPath, PXR_NS::SdfFieldKeys->References, &referenceList)) {
            for (const PXR_NS::SdfReference& arc : referenceList.GetAppliedItems()) {
                EXPECT_FALSE(PXR_NS::SdfLayer::IsAnonymousLayerIdentifier(arc.GetAssetPath())) << specPath.GetString();
                EXPECT_EQ(std::string::npos, arc.GetAssetPath().find("_layer")) << arc.GetAssetPath();
            }
        }
    });
    PXR_NS::SdfPrimSpecHandle references = layer->GetPrimAtPath(PXR_NS::SdfPath("/_references"));
    ASSERT_TRUE(static_cast<bool>(references));
    EXPECT_EQ(PXR_NS::SdfSpecifierClass, references->GetSpecifier());

    EXPECT_EQ(describeGraph(reference), describeFile(path));
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_TRUE(static_cast<bool>(stage->GetPrimAtPath(PXR_NS::SdfPath("/Ext/Marker"))));
    const PXR_NS::UsdShadeMaterial bound = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/Transform2/Card"))).ComputeBoundMaterial();
    ASSERT_TRUE(static_cast<bool>(bound));
    EXPECT_EQ(PXR_NS::SdfPath("/Transform2/Card/Red"), bound.GetPath());
}

// A viewer's Cycles render alive in the same process, its draw rules hiding the box and boxing the
// card, leaves what USDWrite writes, in either mode, byte for byte as it is with no viewer: draw
// states never reach a write.
TEST_F(USDWriteTest, AViewersDrawRulesLeaveTheWriteAsItIs)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr merge = createGraph(kReferenceScene, 0.);
    ASSERT_TRUE(bool(merge));
    const QString outDir = tmp.path() + QString::fromUtf8("/out");
    const QString path = outDir + QString::fromUtf8("/scene.usda");
    const USDWrite::ExportModeEnum modes[] = { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened };
    std::map<QString, QByteArray> alone[2];
    for (int m = 0; m < 2; ++m) {
        ASSERT_TRUE(QDir(outDir).removeRecursively());
        NodePtr writer = createWriter(merge, path, modes[m], 1, 24);
        ASSERT_TRUE(writer && getWriter(writer));
        ASSERT_EQ(eStatusOK, getWriter(writer)->writeFrameRange(1, 24, ViewIdx(0)));
        alone[m] = fileContents(outDir);
        ASSERT_FALSE(alone[m].empty());
    }

    HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(16));
    {
        LiveViewerRender viewer;
        SceneDrawFilter::Rules rules;
        rules[PXR_NS::SdfPath("/Transform1/World/Box")] = SceneDrawFilter::eRuleHidden;
        rules[PXR_NS::SdfPath("/Transform2")] = SceneDrawFilter::eRuleHide;
        ScenePayload payload;
        std::string error;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, merge->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
        ASSERT_TRUE(viewer.start(payload, "/Transform1/World/Cam", 32, rules));
        ASSERT_TRUE(viewer.waitUntilDone());
        for (int m = 0; m < 2; ++m) {
            ASSERT_TRUE(QDir(outDir).removeRecursively());
            NodePtr writer = createWriter(merge, path, modes[m], 1, 24);
            ASSERT_TRUE(writer && getWriter(writer));
            ASSERT_EQ(eStatusOK, getWriter(writer)->writeFrameRange(1, 24, ViewIdx(0)));
            EXPECT_TRUE(viewer.render().getStatus().active);
            const std::map<QString, QByteArray> beside = fileContents(outDir);
            EXPECT_TRUE(alone[m] == beside) << "the " << ((m == 0) ? "layered" : "flattened") << " write differs with a viewer alive";
        }
    }
    HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
}

namespace {
SceneDrawRule
makeDrawRule(const std::string& pattern,
             SceneDrawStateEnum state,
             const std::string& origin)
{
    SceneDrawRule rule;

    rule.pattern = pattern;
    rule.state = state;
    rule.origin = origin;

    return rule;
}

SceneTestOp*
getTestOp(const NodePtr& node)
{
    return dynamic_cast<SceneTestOp*>(node->getEffectInstance().get());
}
} // anonymous namespace

// Draw rules ride beside the stack: a merge hands them on in input order, after the rules its
// inputs share, and the stack, its hash and a write of it are the same with or without them.
// The graph's USDRead sets its Initial Draw rule upstream of every node here.
TEST_F(USDWriteTest, DrawRulesReachDownstreamInInputOrderAndNeverReachAWrite)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    NodePtr merge = createGraph(kReferenceScene, 0.);
    ASSERT_TRUE(bool(merge));
    ScenePayload mergeScene;
    std::string mergeError;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, merge->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &mergeScene, &mergeError)) << mergeError;
    const SceneDrawRules readRules = mergeScene.getDrawRules();
    ASSERT_EQ((std::size_t)1, readRules.size());
    const auto after = [&readRules](const SceneDrawRules& rules) {
        SceneDrawRules all = readRules;
        all.insert(all.end(), rules.begin(), rules.end());

        return all;
    };
    NodePtr plain = createNode(QString::fromUtf8(kTestPluginIDSceneOp));
    NodePtr ruled = createNode(QString::fromUtf8(kTestPluginIDSceneOp));
    ASSERT_TRUE(plain && ruled && getTestOp(plain) && getTestOp(ruled));
    ASSERT_TRUE(plain->connectInput(merge, 0));
    ASSERT_TRUE(ruled->connectInput(merge, 0));
    const SceneDrawRule shared = makeDrawRule("/Transform1", eSceneDrawStateBBox, "DrawRuleShared");
    const SceneDrawRule own = makeDrawRule("/Transform2//*", eSceneDrawStateHidden, "DrawRuleOwn");
    getTestOp(ruled)->setDrawRules(SceneDrawRules { shared, own });

    ScenePayload plainScene;
    ScenePayload ruledScene;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, plain->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &plainScene, &error)) << error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, ruled->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &ruledScene, &error)) << error;
    EXPECT_EQ(readRules, plainScene.getDrawRules());
    EXPECT_EQ(after(SceneDrawRules { shared, own }), ruledScene.getDrawRules());
    EXPECT_EQ(plainScene.getStackHash(), ruledScene.getStackHash());
    EXPECT_EQ(exportStage(SceneOps::compose(plainScene)), exportStage(SceneOps::compose(ruledScene)));

    // Each input's own rules follow the ones before it; the one both inputs carry stays first.
    NodePtr second = createNode(QString::fromUtf8(kTestPluginIDSceneOp));
    NodePtr together = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    NodePtr below = createNode(QString::fromUtf8(kTestPluginIDSceneOp));
    ASSERT_TRUE(second && together && below && getTestOp(second) && getTestOp(below));
    const SceneDrawRule secondOwn = makeDrawRule("/Transform1/World", eSceneDrawStateFull, "DrawRuleSecond");
    const SceneDrawRule belowOwn = makeDrawRule("/Transform2", eSceneDrawStatePassThrough, "DrawRuleBelow");
    getTestOp(second)->setDrawRules(SceneDrawRules { shared, secondOwn });
    getTestOp(below)->setDrawRules(SceneDrawRules { belowOwn });
    ASSERT_TRUE(second->connectInput(merge, 0));
    ASSERT_TRUE(together->connectInput(ruled, 0));
    ASSERT_TRUE(together->connectInput(second, 1));
    ASSERT_TRUE(below->connectInput(together, 0));
    ScenePayload belowScene;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, below->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &belowScene, &error)) << error;
    EXPECT_EQ(after(SceneDrawRules { shared, own, secondOwn, belowOwn }), belowScene.getDrawRules());

    const USDWrite::ExportModeEnum modes[] = { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened };
    for (USDWrite::ExportModeEnum mode : modes) {
        const QString suffix = QString::number((int)mode);
        const QString plainDir = tmp.path() + QString::fromUtf8("/plain") + suffix;
        const QString ruledDir = tmp.path() + QString::fromUtf8("/ruled") + suffix;
        ASSERT_TRUE(QDir().mkpath(plainDir) && QDir().mkpath(ruledDir));
        NodePtr plainWriter = createWriter(plain, plainDir + QString::fromUtf8("/scene.usda"), mode, 1, 24);
        NodePtr ruledWriter = createWriter(ruled, ruledDir + QString::fromUtf8("/scene.usda"), mode, 1, 24);
        ASSERT_TRUE(plainWriter && getWriter(plainWriter) && ruledWriter && getWriter(ruledWriter));
        ASSERT_EQ(eStatusOK, writeOffMainThread(plainWriter, 1, 24));
        ASSERT_EQ(eStatusOK, writeOffMainThread(ruledWriter, 1, 24));
        const std::map<QString, QByteArray> plainFiles = fileContents(plainDir);
        EXPECT_FALSE(plainFiles.empty());
        EXPECT_TRUE(plainFiles == fileContents(ruledDir)) << "mode " << (int)mode;
        for (const std::pair<const QString, QByteArray>& file : fileContents(ruledDir)) {
            EXPECT_FALSE(file.second.contains("DrawRuleShared")) << file.first.toStdString();
            EXPECT_FALSE(file.second.contains("DrawRuleOwn")) << file.first.toStdString();
        }
    }
}

namespace {
const PXR_NS::SdfPath kWrittenLensCamera("/World/cam");

SceneLens::LensValues
keyedLensValues()
{
    SceneLens::LensValues values;
    values.model = LensModels::eModelNuke;
    values.params[LensModelParams::eParamK1].times = { 1., 2. };
    values.params[LensModelParams::eParamK1].values = { { 0.1, 0. }, { 0.3, 0. } };
    values.params[LensModelParams::eParamCenter].values = { { 0.25, -0.5 } };
    values.referenceWidth = 1920;
    values.referenceHeight = 1080;

    return values;
}

// A file holding /World/cam, with the keyed lens when withLens, and a second natron:lenses target
// no prim answers to when withDanglingTarget.
void
writeLensFile(const QString& path,
              bool withLens,
              bool withDanglingTarget)
{
    ASSERT_TRUE(SceneSchemas::registerLensSchema(nullptr));
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateNew(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(stage));
    stage->DefinePrim(PXR_NS::SdfPath("/World"), PXR_NS::TfToken("Xform"));
    const PXR_NS::UsdGeomCamera camera = PXR_NS::UsdGeomCamera::Define(stage, kWrittenLensCamera);
    ASSERT_TRUE(static_cast<bool>(camera));
    camera.GetHorizontalApertureAttr().Set(36.f);
    camera.GetVerticalApertureAttr().Set(20.25f);
    std::string error;
    if (withLens) {
        ASSERT_TRUE(SceneLens::authorLens(stage, kWrittenLensCamera, "lens", keyedLensValues(), SceneLens::eAddModeAppend, &error)) << error;
    }
    if (withDanglingTarget) {
        camera.GetPrim().CreateRelationship(PXR_NS::TfToken(kSceneLensRelationship), false).AddTarget(PXR_NS::SdfPath("/World/missing"));
    }
    ASSERT_TRUE(stage->GetRootLayer()->Save());
}

SceneLens::LensSample
resolveLens(const PXR_NS::UsdStageRefPtr& stage,
            double time)
{
    SceneLens::LensSample sample;
    std::string warning;
    std::string error;
    EXPECT_TRUE(SceneLens::resolve(stage, kWrittenLensCamera, SceneLens::LensChoice(), PXR_NS::UsdTimeCode(time), &sample, &warning, &error)) << error;

    return sample;
}
} // namespace

// The lens prim and the camera's natron:lenses travel with the scene in either mode: the written
// file resolves the same lens at keyed and in-between times.
TEST_F(USDWriteTest, ALensRoundTripsInBothModes)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString sourcePath = tmp.path() + QString::fromUtf8("/lens-source.usda");
    writeLensFile(sourcePath, true, false);
    const PXR_NS::UsdStageRefPtr source = PXR_NS::UsdStage::Open(sourcePath.toStdString());
    ASSERT_TRUE(static_cast<bool>(source));

    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    KnobFile* file = reader ? getKnob<KnobFile>(reader, kUSDReadParamFile) : NULL;
    ASSERT_TRUE(file != NULL);
    file->setValue(sourcePath.toStdString());

    const USDWrite::ExportModeEnum modes[] = { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened };
    for (USDWrite::ExportModeEnum mode : modes) {
        const QString path = tmp.path() + QString::fromUtf8(mode == USDWrite::eExportModeLayered ? "/layered.usda" : "/flattened.usdc");
        NodePtr writer = createWriter(reader, path, mode, 1, 2);
        ASSERT_TRUE(writer && getWriter(writer));
        ASSERT_EQ(eStatusOK, getWriter(writer)->writeFrameRange(1, 2, ViewIdx(0)));
        EXPECT_FALSE(writer->hasPersistentMessage());

        NodePtr back = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        KnobFile* backFile = back ? getKnob<KnobFile>(back, kUSDReadParamFile) : NULL;
        ASSERT_TRUE(backFile != NULL);
        backFile->setValue(path.toStdString());
        const PXR_NS::UsdStageRefPtr stage = composeOutput(back);
        ASSERT_TRUE(static_cast<bool>(stage));

        for (double time : { 1., 1.5, 2. }) {
            const SceneLens::LensSample expected = resolveLens(source, time);
            const SceneLens::LensSample actual = resolveLens(stage, time);
            ASSERT_TRUE(expected.active);
            ASSERT_TRUE(actual.active) << (int)mode << " at " << time;
            EXPECT_EQ(expected.lens, actual.lens);
            EXPECT_EQ(expected.model, actual.model);
            EXPECT_EQ(expected.referenceWidth, actual.referenceWidth);
            EXPECT_EQ(expected.referenceHeight, actual.referenceHeight);
            EXPECT_DOUBLE_EQ(expected.pixelAspectRatio, actual.pixelAspectRatio);
            for (int param = 0; param < LensModelParams::eParamCount; ++param) {
                EXPECT_NEAR(expected.params[param][0], actual.params[param][0], 1e-6) << param << " at " << time;
                EXPECT_NEAR(expected.params[param][1], actual.params[param][1], 1e-6) << param << " at " << time;
            }
        }
    }
}

TEST_F(USDWriteTest, AFileWithNoLensWritesNoDistortion)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString sourcePath = tmp.path() + QString::fromUtf8("/no-lens-source.usda");
    writeLensFile(sourcePath, false, false);

    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    KnobFile* file = reader ? getKnob<KnobFile>(reader, kUSDReadParamFile) : NULL;
    ASSERT_TRUE(file != NULL);
    file->setValue(sourcePath.toStdString());

    const QString path = tmp.path() + QString::fromUtf8("/flattened.usdc");
    NodePtr writer = createWriter(reader, path, USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(writer && getWriter(writer));
    ASSERT_EQ(eStatusOK, getWriter(writer)->writeFrameRange(1, 1, ViewIdx(0)));
    EXPECT_FALSE(writer->hasPersistentMessage());

    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    ASSERT_TRUE(static_cast<bool>(stage));
    EXPECT_FALSE(resolveLens(stage, 1.).active);
}

// A natron:lenses target that is no prim of the written stage dangles in the file.
TEST_F(USDWriteTest, ALensTargetOutsideTheWrittenStageWarns)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString sourcePath = tmp.path() + QString::fromUtf8("/dangling-source.usda");
    writeLensFile(sourcePath, true, true);

    NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
    KnobFile* file = reader ? getKnob<KnobFile>(reader, kUSDReadParamFile) : NULL;
    ASSERT_TRUE(file != NULL);
    file->setValue(sourcePath.toStdString());

    const USDWrite::ExportModeEnum modes[] = { USDWrite::eExportModeLayered, USDWrite::eExportModeFlattened };
    for (USDWrite::ExportModeEnum mode : modes) {
        const QString path = tmp.path() + QString::fromUtf8(mode == USDWrite::eExportModeLayered ? "/layered.usda" : "/flattened.usdc");
        NodePtr writer = createWriter(reader, path, mode, 1, 1);
        ASSERT_TRUE(writer && getWriter(writer));
        ASSERT_EQ(eStatusOK, getWriter(writer)->writeFrameRange(1, 1, ViewIdx(0)));

        ASSERT_TRUE(writer->hasPersistentMessage());
        QString message;
        int type = 0;
        writer->getPersistentMessage(&message, &type, false);
        EXPECT_EQ((int)eMessageTypeWarning, type);
        EXPECT_TRUE(message.contains(QString::fromUtf8("/World/missing"))) << message.toStdString();
        EXPECT_TRUE(message.contains(QString::fromUtf8("/World/cam"))) << message.toStdString();
        EXPECT_FALSE(message.contains(QString::fromUtf8("/World/cam/lens"))) << message.toStdString();
    }
}

namespace {
// The file the only OpenVDBAsset of the stage at path reads, resolved; empty when there is none.
std::string
exportedFieldFile(const QString& path)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path.toStdString());
    EXPECT_TRUE(bool(stage));
    if (!stage) {
        return std::string();
    }
    PXR_NS::UsdPrim field;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (prim.GetTypeName() == PXR_NS::TfToken("OpenVDBAsset")) {
            EXPECT_FALSE(field.IsValid()) << "a second field " << prim.GetPath().GetString();
            field = prim;
        }
    }
    EXPECT_TRUE(field.IsValid());
    if (!field.IsValid()) {
        return std::string();
    }
    PXR_NS::SdfAssetPath asset;
    EXPECT_TRUE(field.GetAttribute(PXR_NS::TfToken("filePath")).Get(&asset, PXR_NS::UsdTimeCode(1.)));

    return asset.GetResolvedPath();
}
} // namespace

// A volume served from a VDBRead references a file of the node cache that also holds the grid of
// ones MoonRay's Blackbody emission reads. An export of live textures copies the file beside the
// layer without it; otherwise the layer references the cache file as it is.
TEST_F(USDWriteTest, AServedVolumeIsExportedWithoutTheOnesGrid)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    geoInitializeOpenVDB();
    openvdb::FloatGrid::Ptr density = openvdb::FloatGrid::create(0.f);
    density->setName("density");
    density->setGridClass(openvdb::GRID_FOG_VOLUME);
    density->tree().setValue(openvdb::Coord(1, 2, 3), 0.5f);
    const std::string vdbPath = (tmp.path() + QString::fromUtf8("/smoke.vdb")).toStdString();
    {
        openvdb::GridPtrVec grids { density };
        openvdb::io::File out(vdbPath);
        out.write(grids);
        out.close();
    }
    NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_VDBREAD));
    NodePtr toUSD = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTOUSD));
    ASSERT_TRUE(read && toUSD);
    getKnob<KnobFile>(read, kVDBReadParamFile)->setValue(vdbPath);
    KnobStringBase* prefix = getKnob<KnobStringBase>(toUSD, kGeoToUSDParamPathPrefix);
    ASSERT_TRUE(prefix != NULL);
    prefix->setValue(std::string("/geo"));
    ASSERT_TRUE(toUSD->connectInput(read, kGeoToUSDInputGeometry));

    const QString copiedPath = tmp.path() + QString::fromUtf8("/copied/scene.usda");
    NodePtr copier = createWriter(toUSD, copiedPath, USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(copier && getWriter(copier));
    KnobBool* copies = getKnob<KnobBool>(copier, kUSDWriteParamExportLiveTextures);
    ASSERT_TRUE(copies != NULL);
    copies->setValue(true);
    ASSERT_EQ(eStatusOK, writeOffMainThread(copier, 1, 1));
    EXPECT_FALSE(copier->hasPersistentMessage());

    const std::string copied = exportedFieldFile(copiedPath);
    ASSERT_FALSE(copied.empty());
    const QString texturesDir = cleanAbsolute(tmp.path() + QString::fromUtf8("/copied/scene.usda_textures"));
    EXPECT_EQ(texturesDir.toStdString(), QFileInfo(QString::fromStdString(copied)).absolutePath().toStdString());

    std::vector<std::string> names;
    std::string error;
    ASSERT_TRUE(geoVDBFileGridNames(copied, &names, &error)) << error;
    EXPECT_EQ(std::vector<std::string> { "density" }, names);
    GeoVDBGridBaseConstPtr grid;
    ASSERT_TRUE(geoReadVDBGrid(copied, "density", &grid, &error)) << error;
    const openvdb::FloatGrid::ConstPtr stored = openvdb::GridBase::constGrid<openvdb::FloatGrid>(grid);
    ASSERT_TRUE(stored != nullptr);
    EXPECT_EQ(0.5f, stored->tree().getValue(openvdb::Coord(1, 2, 3)));

    const QString referencedPath = tmp.path() + QString::fromUtf8("/referenced/scene.usda");
    NodePtr referencer = createWriter(toUSD, referencedPath, USDWrite::eExportModeFlattened, 1, 1);
    ASSERT_TRUE(referencer && getWriter(referencer));
    KnobBool* references = getKnob<KnobBool>(referencer, kUSDWriteParamExportLiveTextures);
    ASSERT_TRUE(references != NULL);
    references->setValue(false);
    ASSERT_EQ(eStatusOK, writeOffMainThread(referencer, 1, 1));

    const std::string cached = exportedFieldFile(referencedPath);
    ASSERT_FALSE(cached.empty());
    EXPECT_FALSE(QFileInfo(QString::fromStdString(cached)).absolutePath().startsWith(cleanAbsolute(tmp.path() + QString::fromUtf8("/referenced"))))
        << cached;
    names.clear();
    ASSERT_TRUE(geoVDBFileGridNames(cached, &names, &error)) << error;
    // OpenVDB lists a file's grids by name, not in the order they are stored.
    EXPECT_EQ((std::vector<std::string> { kGeoVDBOnesGridName, "density" }), names);

    // The copy is stored as the file it is made from.
    int sourceCompression = -1;
    int copiedCompression = -2;
    ASSERT_TRUE(geoVDBFileCompression(cached, &sourceCompression, &error)) << error;
    ASSERT_TRUE(geoVDBFileCompression(copied, &copiedCompression, &error)) << error;
    EXPECT_EQ(sourceCompression, copiedCompression);
    GeoVDBGridBaseConstPtr source;
    ASSERT_TRUE(geoReadVDBGrid(cached, "density", &source, &error)) << error;
    EXPECT_EQ(source->saveFloatAsHalf(), stored->saveFloatAsHalf());
}
