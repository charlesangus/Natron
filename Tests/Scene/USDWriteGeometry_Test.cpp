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

#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/xformable.h>

#include "Global/Macros.h"

#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNormals.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Geometry/USDToGeo.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDConfigureLayer.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"
#include "Engine/Nodes/Scene/USDWriteFiles.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"
#include "Tests/Scene/GeoToUSDTestUtils.h"

NATRON_NAMESPACE_USING

namespace {

// /World/A is a quad with texture coordinates, /World/B a triangle.
const char* const kMeshScene = "#usda 1.0\n"
                               "(\n"
                               "    metersPerUnit = 0.01\n"
                               "    upAxis = \"Y\"\n"
                               ")\n"
                               "\n"
                               "def Xform \"World\"\n"
                               "{\n"
                               "    def Mesh \"A\"\n"
                               "    {\n"
                               "        int[] faceVertexCounts = [4]\n"
                               "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                               "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                               "        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (\n"
                               "            interpolation = \"vertex\"\n"
                               "        )\n"
                               "    }\n"
                               "\n"
                               "    def Mesh \"B\"\n"
                               "    {\n"
                               "        int[] faceVertexCounts = [3]\n"
                               "        int[] faceVertexIndices = [0, 1, 2]\n"
                               "        point3f[] points = [(0, 0, 0), (1, 0, 0), (0, 1, 0)]\n"
                               "    }\n"
                               "}\n";

// What a written mesh must carry over from the graph that authored it.
struct MeshData {
    PXR_NS::VtVec3fArray points;
    PXR_NS::VtVec3fArray normals;
    PXR_NS::VtVec2fArray st;
};

// Every mesh of stage, by path, read at time.
std::map<std::string, MeshData>
meshesOf(const PXR_NS::UsdStageRefPtr& stage,
         double time = 1.)
{
    std::map<std::string, MeshData> meshes;
    if (!stage) {
        return meshes;
    }
    const PXR_NS::UsdTimeCode at(time);
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (!prim.IsA<PXR_NS::UsdGeomMesh>()) {
            continue;
        }
        const PXR_NS::UsdGeomMesh mesh(prim);
        MeshData data;
        mesh.GetPointsAttr().Get(&data.points, at);
        mesh.GetNormalsAttr().Get(&data.normals, at);
        const PXR_NS::UsdGeomPrimvar st = PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(PXR_NS::TfToken("st"));
        if (st) {
            st.ComputeFlattened(&data.st, at);
        }
        meshes[prim.GetPath().GetString()] = data;
    }

    return meshes;
}

void
expectSameMeshes(const std::map<std::string, MeshData>& expected,
                 const std::map<std::string, MeshData>& actual)
{
    ASSERT_EQ(expected.size(), actual.size());
    for (const std::pair<const std::string, MeshData>& mesh : expected) {
        const std::map<std::string, MeshData>::const_iterator found = actual.find(mesh.first);
        ASSERT_TRUE(found != actual.end()) << mesh.first;
        EXPECT_FALSE(found->second.points.empty()) << mesh.first;
        EXPECT_TRUE(mesh.second.points == found->second.points) << mesh.first;
        EXPECT_TRUE(mesh.second.normals == found->second.normals) << mesh.first;
        EXPECT_TRUE(mesh.second.st == found->second.st) << mesh.first;
    }
}

} // anonymous namespace

class USDWriteGeometryTest
    : public BaseTest,
      public ::testing::WithParamInterface<int> {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        KnobDouble* metersPerUnit = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("metersPerUnit").get());
        ASSERT_TRUE(metersPerUnit != NULL);
        metersPerUnit->setValue(0.01);
        ASSERT_TRUE(_dir.isValid());
    }

    virtual void TearDown() OVERRIDE
    {
        dropNodes();
        BaseTest::TearDown();
    }

    // Destroys the graph, and with it the geometry layers it serves.
    void dropNodes()
    {
        for (auto it = _nodes.rbegin(); it != _nodes.rend(); ++it) {
            if (*it) {
                (*it)->destroyNode(false, false);
            }
        }
        _nodes.clear();
        SceneQueryPool::instance().releaseIdle();
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node)) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }
        pinGeoToUSDPathPrefix(node, pluginID);

        return node;
    }

    template <typename K>
    static K* knob(const NodePtr& node,
                   const char* name)
    {
        K* k = node ? dynamic_cast<K*>(node->getKnobByName(name).get()) : NULL;

        EXPECT_TRUE(k != NULL) << name;

        return k;
    }

    static void setString(const NodePtr& node,
                          const char* name,
                          const std::string& value)
    {
        KnobString* k = knob<KnobString>(node, name);
        ASSERT_TRUE(k != NULL);
        k->setValue(value);
    }

    static void setInt(const NodePtr& node,
                       const char* name,
                       int value)
    {
        KnobInt* k = knob<KnobInt>(node, name);
        ASSERT_TRUE(k != NULL);
        k->setValue(value);
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          const char* id)
    {
        KnobChoice* k = knob<KnobChoice>(node, name);
        ASSERT_TRUE(k != NULL);
        k->setValueFromID(id, 0);
    }

    void wire(const NodePtr& from,
              const NodePtr& to,
              int index)
    {
        ASSERT_TRUE(from && to);
        ASSERT_TRUE(to->connectInput(from, index));
    }

    NodePtr after(const NodePtr& input,
                  const char* pluginID)
    {
        NodePtr node = make(pluginID);
        if (node && input) {
            wire(input, node, 0);
        }

        return node;
    }

    QString path(const char* name) const
    {
        return QDir::cleanPath(_dir.path() + QString::fromUtf8("/") + QString::fromUtf8(name));
    }

    std::string writeText(const char* name,
                          const char* content) const
    {
        QFile f(path(name));

        EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(content);

        return path(name).toStdString();
    }

    static QString readText(const QString& file)
    {
        QFile f(file);
        if (!f.open(QIODevice::ReadOnly)) {
            return QString();
        }

        return QString::fromUtf8(f.readAll());
    }

    // A grid with uv, under GeoNormals, into a GeoToUSD.
    NodePtr gridToUSD()
    {
        NodePtr source = make(PLUGINID_NATRON_GEOPRIMITIVE);
        if (!source) {
            return NodePtr();
        }
        setChoice(source, kGeoPrimitiveParamType, "grid");
        setInt(source, kGeoPrimitiveParamGridRows, 3);
        setInt(source, kGeoPrimitiveParamGridColumns, 4);
        NodePtr normals = after(source, PLUGINID_NATRON_GEONORMALS);

        return normals ? after(normals, PLUGINID_NATRON_GEOTOUSD) : NodePtr();
    }

    // The meshes node's scene composes, at time.
    static std::map<std::string, MeshData> liveMeshes(const NodePtr& node,
                                                      double time = 1.)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(time, ViewIdx(0)), &payload, &error))
            << error;

        return meshesOf(SceneOps::compose(payload), time);
    }

    // Writes scene's output to file in the export mode the test runs with, for [first, last].
    bool write(const NodePtr& scene,
               const QString& file,
               int first = 1,
               int last = 1)
    {
        NodePtr writer = after(scene, PLUGINID_NATRON_USDWRITE);
        KnobOutputFile* fileKnob = knob<KnobOutputFile>(writer, kUSDWriteParamFile);
        KnobChoice* exportMode = knob<KnobChoice>(writer, kUSDWriteParamExportMode);
        KnobChoice* pathMode = knob<KnobChoice>(writer, kUSDWriteParamPathMode);
        KnobChoice* frameRange = knob<KnobChoice>(writer, kUSDWriteParamFrameRange);
        KnobInt* firstKnob = knob<KnobInt>(writer, kUSDWriteParamFirstFrame);
        KnobInt* lastKnob = knob<KnobInt>(writer, kUSDWriteParamLastFrame);
        if (!(fileKnob && exportMode && pathMode && frameRange && firstKnob && lastKnob)) {
            return false;
        }
        fileKnob->setValue(file.toStdString());
        exportMode->setValue(GetParam());
        pathMode->setValue((int)USDWrite::ePathModeRelative);
        frameRange->setValue((int)USDWrite::eFrameRangeManual);
        firstKnob->setValue(first);
        lastKnob->setValue(last);
        USDWrite* effect = dynamic_cast<USDWrite*>(writer->getEffectInstance().get());
        EXPECT_TRUE(effect != NULL);

        return effect && (effect->writeFrameRange(first, last, ViewIdx(0)) == eStatusOK);
    }

    // The written .usda files under the test's directory that still name a layer of the session.
    QStringList filesNamingSessionLayers() const
    {
        QStringList named;
        QDir dir(_dir.path());
        for (const QString& name : dir.entryList(QStringList() << QString::fromUtf8("*.usda"), QDir::Files)) {
            const QString text = readText(dir.filePath(name));
            if (text.contains(QString::fromUtf8("natrongeo")) || text.contains(QString::fromUtf8("anon:"))) {
                named.push_back(name);
            }
        }

        return named;
    }

    // Writes node's output, drops the graph and checks the file reads back as the graph's meshes.
    void expectWrittenGeometry(const NodePtr& node,
                               const char* name)
    {
        const std::map<std::string, MeshData> expected = liveMeshes(node);
        ASSERT_FALSE(expected.empty());
        for (const std::pair<const std::string, MeshData>& mesh : expected) {
            EXPECT_FALSE(mesh.second.normals.empty()) << mesh.first;
            EXPECT_FALSE(mesh.second.st.empty()) << mesh.first;
        }
        const QString file = path(name);
        ASSERT_TRUE(write(node, file));
        dropNodes();

        EXPECT_TRUE(filesNamingSessionLayers().isEmpty()) << filesNamingSessionLayers().join(QString::fromUtf8(", ")).toStdString();
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(file.toStdString());
        ASSERT_TRUE(static_cast<bool>(stage)) << file.toStdString();
        expectSameMeshes(expected, meshesOf(stage));
    }

    QTemporaryDir _dir;
    std::vector<NodePtr> _nodes;
};

TEST_P(USDWriteGeometryTest, GeometryOverAReadSceneIsWrittenIntoTheFile)
{
    const NodePtr scene = make(PLUGINID_NATRON_USDREAD);
    KnobFile* file = knob<KnobFile>(scene, kUSDReadParamFile);
    ASSERT_TRUE(file != NULL);
    file->setValue(writeText("meshes.usda", kMeshScene));
    const NodePtr toGeo = after(scene, PLUGINID_NATRON_USDTOGEO);
    ASSERT_TRUE(bool(toGeo));
    setString(toGeo, kUSDToGeoParamPrimPattern, "/World/A");
    const NodePtr normals = after(toGeo, PLUGINID_NATRON_GEONORMALS);
    const NodePtr toUSD = normals ? after(normals, PLUGINID_NATRON_GEOTOUSD) : NodePtr();
    ASSERT_TRUE(bool(toUSD));
    wire(scene, toUSD, kGeoToUSDInputScene);

    std::map<std::string, MeshData> expected = liveMeshes(toUSD);
    ASSERT_EQ((std::size_t)1, expected.count("/World/A"));
    EXPECT_FALSE(expected["/World/A"].normals.empty());
    EXPECT_FALSE(expected["/World/A"].st.empty());
    const QString output = path("shot.usda");
    ASSERT_TRUE(write(toUSD, output));
    dropNodes();

    EXPECT_TRUE(filesNamingSessionLayers().isEmpty()) << filesNamingSessionLayers().join(QString::fromUtf8(", ")).toStdString();
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(output.toStdString());
    ASSERT_TRUE(static_cast<bool>(stage));
    expectSameMeshes(expected, meshesOf(stage));
}

TEST_P(USDWriteGeometryTest, GeometryAloneIsWrittenIntoTheFile)
{
    const NodePtr toUSD = gridToUSD();
    ASSERT_TRUE(bool(toUSD));
    expectWrittenGeometry(toUSD, "alone.usda");
}

TEST_P(USDWriteGeometryTest, GeometryLoadedAsAReferenceIsWrittenIntoTheFiles)
{
    const NodePtr toUSD = gridToUSD();
    ASSERT_TRUE(bool(toUSD));
    KnobBool* asReference = knob<KnobBool>(toUSD, kGeoToUSDParamLoadAsReference);
    ASSERT_TRUE(asReference != NULL);
    asReference->setValue(true);
    expectWrittenGeometry(toUSD, "reference.usda");
}

TEST_P(USDWriteGeometryTest, GeometryUnderAnXformPrimIsWrittenIntoTheFile)
{
    const NodePtr toUSD = gridToUSD();
    const NodePtr xform = toUSD ? after(toUSD, PLUGINID_NATRON_USDXFORMPRIM) : NodePtr();
    ASSERT_TRUE(bool(xform));
    setString(xform, kSceneParamPrimPath, "/geo");
    KnobDouble* translate = knob<KnobDouble>(xform, kSceneParamTranslate);
    ASSERT_TRUE(translate != NULL);
    translate->setValue(1., ViewSpec::all(), 0);
    translate->setValue(2., ViewSpec::all(), 1);
    translate->setValue(3., ViewSpec::all(), 2);
    expectWrittenGeometry(xform, "xform.usda");

    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path("xform.usda").toStdString());
    ASSERT_TRUE(static_cast<bool>(stage));
    const PXR_NS::UsdGeomXformable geo(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo")));
    ASSERT_TRUE(static_cast<bool>(geo));
    const PXR_NS::GfVec3d t = geo.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(1.)).ExtractTranslation();
    EXPECT_NEAR(1., t[0], 1e-6);
    EXPECT_NEAR(2., t[1], 1e-6);
    EXPECT_NEAR(3., t[2], 1e-6);
}

TEST_P(USDWriteGeometryTest, GeometryInASavePathRegionGoesToTheRegionsFile)
{
    const NodePtr toUSD = gridToUSD();
    const NodePtr configure = toUSD ? after(toUSD, PLUGINID_NATRON_USDCONFIGURELAYER) : NodePtr();
    ASSERT_TRUE(bool(configure));
    setChoice(configure, kUSDConfigureLayerParamAppliesTo, "preceding");
    setString(configure, kUSDConfigureLayerParamSavePath, "geo.usda");
    const std::map<std::string, MeshData> expected = liveMeshes(configure);
    ASSERT_FALSE(expected.empty());
    const QString output = path("shot.usda");
    ASSERT_TRUE(write(configure, output));
    dropNodes();

    EXPECT_TRUE(filesNamingSessionLayers().isEmpty()) << filesNamingSessionLayers().join(QString::fromUtf8(", ")).toStdString();
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(output.toStdString());
    ASSERT_TRUE(static_cast<bool>(stage));
    expectSameMeshes(expected, meshesOf(stage));
    if (GetParam() == (int)USDWrite::eExportModeLayered) {
        const PXR_NS::UsdStageRefPtr region = PXR_NS::UsdStage::Open(path("geo.usda").toStdString());
        ASSERT_TRUE(static_cast<bool>(region));
        expectSameMeshes(expected, meshesOf(region));
    } else {
        EXPECT_FALSE(QFileInfo::exists(path("geo.usda")));
    }
}

TEST_P(USDWriteGeometryTest, AnimatedGeometryKeepsEveryFrameOfTheRange)
{
    KnobInt* range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
    ASSERT_TRUE(range != NULL);
    range->setValue(1, ViewSpec::all(), 0);
    range->setValue(3, ViewSpec::all(), 1);
    const NodePtr toUSD = gridToUSD();
    ASSERT_TRUE(bool(toUSD));
    const NodePtr source = _nodes.front();
    KnobDouble* size = knob<KnobDouble>(source, kGeoPrimitiveParamGridSize);
    ASSERT_TRUE(size != NULL);
    size->setValueAtTime(1., 1., ViewSpec::all(), 0);
    size->setValueAtTime(3., 3., ViewSpec::all(), 0);
    setChoice(toUSD, kGeoToUSDParamLayerStyle, "copy");
    setChoice(toUSD, kGeoToUSDParamAuthorTimeSamples, "ifNotExcluded");

    std::map<std::string, MeshData> expected[3];
    for (int frame = 1; frame <= 3; ++frame) {
        expected[frame - 1] = liveMeshes(toUSD, frame);
        ASSERT_FALSE(expected[frame - 1].empty()) << frame;
    }
    EXPECT_FALSE(expected[0].begin()->second.points == expected[2].begin()->second.points);
    const QString output = path("animated.usda");
    ASSERT_TRUE(write(toUSD, output, 1, 3));
    dropNodes();

    EXPECT_TRUE(filesNamingSessionLayers().isEmpty()) << filesNamingSessionLayers().join(QString::fromUtf8(", ")).toStdString();
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(output.toStdString());
    ASSERT_TRUE(static_cast<bool>(stage));
    for (int frame = 1; frame <= 3; ++frame) {
        expectSameMeshes(expected[frame - 1], meshesOf(stage, frame));
    }
}

INSTANTIATE_TEST_CASE_P(ExportModes,
                        USDWriteGeometryTest,
                        ::testing::Values((int)USDWrite::eExportModeLayered,
                                          (int)USDWrite::eExportModeFlattenLayers));

class USDWriteSessionLayerCheckTest
    : public BaseTest {
};

// An output layer whose reference names an anonymous layer the session no longer holds, which
// the export can neither copy nor write a sidecar for.
TEST_F(USDWriteSessionLayerCheckTest, AnArcToASessionLayerFailsTheWriteAndKeepsTheOldFile)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString output = QDir::cleanPath(tmp.path() + QString::fromUtf8("/shot.usda"));
    const QByteArray old("#usda 1.0\n\ndef \"Old\"\n{\n}\n");
    {
        QFile f(output);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(old);
    }

    std::string gone;
    {
        const PXR_NS::SdfLayerRefPtr session = PXR_NS::SdfLayer::CreateAnonymous("gone");
        gone = session->GetIdentifier();
    }
    ASSERT_FALSE(static_cast<bool>(PXR_NS::SdfLayer::Find(gone)));
    const PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("holder");
    const PXR_NS::SdfPrimSpecHandle holder = PXR_NS::SdfCreatePrimInLayer(layer, PXR_NS::SdfPath("/Holder"));
    ASSERT_TRUE(static_cast<bool>(holder));
    holder->SetSpecifier(PXR_NS::SdfSpecifierDef);
    holder->GetReferenceList().Add(PXR_NS::SdfReference(gone, PXR_NS::SdfPath("/Thing")));
    const ScenePayload scene = SceneOps::appendLayer(ScenePayload(), layer, 0x5e55107ULL);

    ExportSettings settings;
    settings.outputPath = output;
    settings.exportMode = USDWrite::eExportModeLayered;
    UsdExport::ExportReport report;
    EXPECT_FALSE(UsdExport::writeScene(scene, settings, &report));
    EXPECT_TRUE(report.error.contains(QString::fromStdString(gone))) << report.error.toStdString();
    EXPECT_TRUE(report.error.contains(QString::fromUtf8("/Holder"))) << report.error.toStdString();

    QFile f(output);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(old, f.readAll());
}
