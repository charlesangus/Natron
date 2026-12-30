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

#include <atomic>
#include <cstdio>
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

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoFileFormat.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoFile.h"
#include "Engine/Nodes/Geometry/GeoNormals.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Geometry/USDToGeo.h"
#include "Engine/Nodes/IO/ReadTimeDomain.h"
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

struct MeshData {
    PXR_NS::VtVec3fArray points;
    PXR_NS::VtVec3fArray normals;
    PXR_NS::VtVec2fArray st;
};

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
        // USD cannot remove a prim on some frames: geometry absent there is hidden instead.
        if (mesh.ComputeVisibility(at) == PXR_NS::UsdGeomTokens->invisible) {
            continue;
        }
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
    // GeoToUSD's root is /geo: an Xform prim of the same path would graft it inside itself.
    setString(xform, kSceneParamPrimPath, "/rig");
    KnobDouble* translate = knob<KnobDouble>(xform, kSceneParamTranslate);
    ASSERT_TRUE(translate != NULL);
    translate->setValue(1., ViewSpec::all(), 0);
    translate->setValue(2., ViewSpec::all(), 1);
    translate->setValue(3., ViewSpec::all(), 2);
    expectWrittenGeometry(xform, "xform.usda");

    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(path("xform.usda").toStdString());
    ASSERT_TRUE(static_cast<bool>(stage));
    ASSERT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/rig/geo")).IsValid());
    const PXR_NS::UsdGeomXformable rig(stage->GetPrimAtPath(PXR_NS::SdfPath("/rig")));
    ASSERT_TRUE(static_cast<bool>(rig));
    const PXR_NS::GfVec3d t = rig.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(1.)).ExtractTranslation();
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

INSTANTIATE_TEST_CASE_P(ExportModes,
                        USDWriteGeometryTest,
                        ::testing::Values((int)USDWrite::eExportModeLayered,
                                          (int)USDWrite::eExportModeFlattenLayers));

// The animated geometry tests also run Flattened, which composes the scene before writing it.
class USDWriteAnimatedGeometryTest
    : public USDWriteGeometryTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        GeoToUSD::setFrameGatheredHookForTests(std::function<void(double)>());
        USDWriteGeometryTest::TearDown();
    }

    NodePtr animatedGridToUSD(int projectLast = 3,
                              int first = 1,
                              int last = 3)
    {
        KnobInt* range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        EXPECT_TRUE(range != NULL);
        if (!range) {
            return NodePtr();
        }
        range->setValue(1, ViewSpec::all(), 0);
        range->setValue(projectLast, ViewSpec::all(), 1);
        const NodePtr toUSD = gridToUSD();
        if (!toUSD) {
            return NodePtr();
        }
        KnobDouble* size = knob<KnobDouble>(_nodes.front(), kGeoPrimitiveParamGridSize);
        if (!size) {
            return NodePtr();
        }
        size->setValueAtTime((double)first, 1., ViewSpec::all(), 0);
        size->setValueAtTime((double)last, (double)last, ViewSpec::all(), 0);

        return toUSD;
    }

    // A GeoFile reading one polygon of the given number of points at each listed frame of
    // [1, 3], into a GeoToUSD; every other frame reads empty geometry.
    NodePtr sequenceToUSD(const std::map<int, int>& pointCounts)
    {
        KnobInt* range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());
        EXPECT_TRUE(range != NULL);
        if (!range) {
            return NodePtr();
        }
        range->setValue(1, ViewSpec::all(), 0);
        range->setValue(3, ViewSpec::all(), 1);
        for (const std::pair<const int, int>& frame : pointCounts) {
            GeoDetailBuilder builder;
            const GeoOffset first = builder.appendPoints(GeoIndex(frame.second));
            std::vector<GeoOffset> polygon;
            for (int i = 0; i < frame.second; ++i) {
                builder.setPointPosition(first + GeoOffset(i), double(i), double(i * i), 0.);
                polygon.push_back(first + GeoOffset(i));
            }
            builder.appendPrimitive(eGeoPrimitivePolygon, polygon);
            char name[32];
            std::snprintf(name, sizeof(name), "seq.%04d.ngeo", frame.first);
            geoFileWrite(builder.finish(), path(name).toStdString());
        }
        const NodePtr reader = make(PLUGINID_NATRON_GEOFILE);
        if (!reader) {
            return NodePtr();
        }
        KnobFile* file = knob<KnobFile>(reader, kGeoFileParamFile);
        KnobChoice* missing = knob<KnobChoice>(reader, "onMissingFrame");
        KnobChoice* before = knob<KnobChoice>(reader, "beforeFirstFrame");
        KnobChoice* afterLast = knob<KnobChoice>(reader, "afterLastFrame");
        if (!(file && missing && before && afterLast)) {
            return NodePtr();
        }
        file->setValue(path("seq.####.ngeo").toStdString());
        missing->setValue((int)ReadTimeDomain::eMissingBlack);
        before->setValue((int)ReadTimeDomain::eBeforeAfterBlack);
        afterLast->setValue((int)ReadTimeDomain::eBeforeAfterBlack);

        return after(reader, PLUGINID_NATRON_GEOTOUSD);
    }

    typedef std::map<int, std::map<std::string, MeshData>> FrameMeshes;

    void expectFramesWritten(const NodePtr& node,
                             const char* name,
                             const FrameMeshes& expected)
    {
        const QString file = path(name);
        ASSERT_TRUE(write(node, file, 1, 3));
        dropNodes();

        EXPECT_TRUE(filesNamingSessionLayers().isEmpty()) << filesNamingSessionLayers().join(QString::fromUtf8(", ")).toStdString();
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(file.toStdString());
        ASSERT_TRUE(static_cast<bool>(stage)) << file.toStdString();
        for (const std::pair<const int, std::map<std::string, MeshData>>& frame : expected) {
            SCOPED_TRACE(frame.first);
            expectSameMeshes(frame.second, meshesOf(stage, frame.first));
        }
    }

    static FrameMeshes liveFrames(const NodePtr& node,
                                  int first,
                                  int last)
    {
        FrameMeshes meshes;
        for (int frame = first; frame <= last; ++frame) {
            meshes[frame] = liveMeshes(node, frame);
            EXPECT_FALSE(meshes[frame].empty()) << frame;
        }

        return meshes;
    }

    void expectEveryFrameWritten(const NodePtr& node,
                                 const char* name,
                                 int first,
                                 int last)
    {
        expectWritten(node, name, first, last, liveFrames(node, first, last));
    }

    void expectWritten(const NodePtr& node,
                       const char* name,
                       int first,
                       int last,
                       const FrameMeshes& expectedFrames)
    {
        ASSERT_EQ((std::size_t)1, expectedFrames.count(first));
        ASSERT_EQ((std::size_t)1, expectedFrames.count(last));
        FrameMeshes expected = expectedFrames;
        ASSERT_FALSE(expected[first].empty());
        ASSERT_FALSE(expected[last].empty());
        EXPECT_FALSE(expected[first].begin()->second.points == expected[last].begin()->second.points);
        const QString file = path(name);
        ASSERT_TRUE(write(node, file, first, last));
        dropNodes();

        EXPECT_TRUE(filesNamingSessionLayers().isEmpty()) << filesNamingSessionLayers().join(QString::fromUtf8(", ")).toStdString();
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(file.toStdString());
        ASSERT_TRUE(static_cast<bool>(stage)) << file.toStdString();
        for (int frame = first; frame <= last; ++frame) {
            SCOPED_TRACE(frame);
            expectSameMeshes(expected[frame], meshesOf(stage, frame));
        }
    }

    static ScenePayload sceneOf(const NodePtr& node,
                                double frame = 1.)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(frame, ViewIdx(0)), &payload, &error))
            << error;

        return payload;
    }

    static std::string sublayeredGeometryLayer(const ScenePayload& scene)
    {
        for (const SceneLayerEntry& entry : SceneOps::getLayers(scene)) {
            if (!entry.layer) {
                continue;
            }
            for (const std::string& sublayer : entry.layer->GetSubLayerPaths()) {
                if (GeoLayers::isLayerIdentifier(sublayer)) {
                    return sublayer;
                }
            }
        }

        return std::string();
    }

    ExportSettings exportSettings(const QString& file,
                                  int first,
                                  int last) const
    {
        ExportSettings settings;
        settings.outputPath = file;
        settings.exportMode = (USDWrite::ExportModeEnum)GetParam();
        settings.firstFrame = first;
        settings.lastFrame = last;
        settings.view = ViewIdx(0);

        return settings;
    }
};

TEST_P(USDWriteAnimatedGeometryTest, AnimatedSublayeredGeometryKeepsEveryFrameOfTheRange)
{
    const NodePtr toUSD = animatedGridToUSD();
    ASSERT_TRUE(bool(toUSD));
    expectEveryFrameWritten(toUSD, "sublayer.usda", 1, 3);
}

TEST_P(USDWriteAnimatedGeometryTest, AnimatedCopiedGeometryKeepsEveryFrameOfTheRange)
{
    const NodePtr toUSD = animatedGridToUSD();
    ASSERT_TRUE(bool(toUSD));
    setChoice(toUSD, kGeoToUSDParamLayerStyle, "copy");
    expectEveryFrameWritten(toUSD, "copy.usda", 1, 3);
}

TEST_P(USDWriteAnimatedGeometryTest, AnimatedGeometryLoadedAsAReferenceKeepsEveryFrameOfTheRange)
{
    const NodePtr toUSD = animatedGridToUSD();
    ASSERT_TRUE(bool(toUSD));
    KnobBool* asReference = knob<KnobBool>(toUSD, kGeoToUSDParamLoadAsReference);
    ASSERT_TRUE(asReference != NULL);
    asReference->setValue(true);
    expectEveryFrameWritten(toUSD, "reference.usda", 1, 3);
}

TEST_P(USDWriteAnimatedGeometryTest, AManualRangePastTheProjectEndKeepsItsLastFrame)
{
    for (const char* style : { "sublayer", "copy" }) {
        SCOPED_TRACE(style);
        const NodePtr toUSD = animatedGridToUSD(3, 1, 4);
        ASSERT_TRUE(bool(toUSD));
        // A copy holds the project range only, so the live scene shows each frame past its end as
        // the last one; a sublayer serves every frame as it is.
        setChoice(toUSD, kGeoToUSDParamLayerStyle, "sublayer");
        const FrameMeshes expected = liveFrames(toUSD, 2, 4);
        setChoice(toUSD, kGeoToUSDParamLayerStyle, style);
        expectWritten(toUSD, (std::string("manual-") + style + ".usda").c_str(), 2, 4, expected);
    }
}

TEST_P(USDWriteAnimatedGeometryTest, ServingMoreFramesThanAreKeptBeforeTheWriteStillWritesEveryFrame)
{
    const NodePtr toUSD = animatedGridToUSD(12, 1, 12);
    ASSERT_TRUE(bool(toUSD));
    const FrameMeshes expected = liveFrames(toUSD, 1, 3);
    const ScenePayload scene = sceneOf(toUSD);
    const std::string geometryLayer = sublayeredGeometryLayer(scene);
    ASSERT_FALSE(geometryLayer.empty());
    // As scrubbing does between the writer's evaluation and its sampling: more frames are served
    // than the node keeps layers for, so the layer the scene holds loses its provider.
    for (int frame = 4; frame <= 12; ++frame) {
        (void)sceneOf(toUSD, frame);
    }

    const QString file = path("scrubbed.usda");
    ExportSettings settings = exportSettings(file, 1, 3);
    UsdExport::ExportReport report;
    ASSERT_TRUE(UsdExport::sampleSessionLayers(scene, &settings, &report)) << report.error.toStdString();
    EXPECT_EQ((std::size_t)1, settings.sessionLayerSamples.count(geometryLayer));
    ASSERT_TRUE(UsdExport::writeScene(scene, settings, &report)) << report.error.toStdString();
    dropNodes();

    EXPECT_TRUE(filesNamingSessionLayers().isEmpty()) << filesNamingSessionLayers().join(QString::fromUtf8(", ")).toStdString();
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(file.toStdString());
    ASSERT_TRUE(static_cast<bool>(stage));
    for (int frame = 1; frame <= 3; ++frame) {
        SCOPED_TRACE(frame);
        const FrameMeshes::const_iterator at = expected.find(frame);
        ASSERT_TRUE(at != expected.end());
        expectSameMeshes(at->second, meshesOf(stage, frame));
    }
}

TEST_P(USDWriteAnimatedGeometryTest, AGeometryLayerNoNodeSamplesAnyMoreFailsTheWriteAndKeepsTheOldFile)
{
    const QString file = path("unsampled.usda");
    const QByteArray old("#usda 1.0\n\ndef \"Old\"\n{\n}\n");
    {
        QFile f(file);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(old);
    }
    // A layer of one frame of geometry varying with time, whose owner has no sampler.
    const std::string geometryLayer = GeoLayers::identifier(GeoLayers::sampledKey("usdwritetestgone", "f1"));
    GeoLayers::removeSamplers("usdwritetestgone");
    const PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("holder");
    layer->InsertSubLayerPath(geometryLayer);
    const ScenePayload scene = SceneOps::appendLayer(ScenePayload(), layer, 0x90e5a3fULL);

    ExportSettings settings = exportSettings(file, 1, 3);
    UsdExport::ExportReport report;
    EXPECT_FALSE(UsdExport::sampleSessionLayers(scene, &settings, &report));
    EXPECT_FALSE(report.cancelled);
    EXPECT_TRUE(report.error.contains(QString::fromStdString(geometryLayer))) << report.error.toStdString();
    EXPECT_TRUE(report.error.contains(QString::fromUtf8("no node serves it any more"))) << report.error.toStdString();
    EXPECT_TRUE(settings.sessionLayerSamples.empty());

    QFile f(file);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(old, f.readAll());
}

TEST_P(USDWriteAnimatedGeometryTest, GeometryMissingOnAFrameIsHiddenOnThatFrameOnly)
{
    for (const char* style : { "sublayer", "copy" }) {
        SCOPED_TRACE(style);
        const NodePtr toUSD = sequenceToUSD({ { 1, 3 }, { 3, 5 } });
        ASSERT_TRUE(bool(toUSD));
        setChoice(toUSD, kGeoToUSDParamLayerStyle, style);
        FrameMeshes expected;
        expected[1] = liveMeshes(toUSD, 1);
        expected[2] = std::map<std::string, MeshData>();
        expected[3] = liveMeshes(toUSD, 3);
        ASSERT_FALSE(expected[1].empty());
        ASSERT_FALSE(expected[3].empty());
        EXPECT_FALSE(expected[1].begin()->second.points == expected[3].begin()->second.points);
        EXPECT_TRUE(liveMeshes(toUSD, 2).empty());
        expectFramesWritten(toUSD, (std::string("gap-") + style + ".usda").c_str(), expected);
    }
}

TEST_P(USDWriteAnimatedGeometryTest, CopiedGeometryAppearingLaterIsHiddenBeforeIt)
{
    const NodePtr toUSD = sequenceToUSD({ { 2, 3 }, { 3, 5 } });
    ASSERT_TRUE(bool(toUSD));
    setChoice(toUSD, kGeoToUSDParamLayerStyle, "copy");
    FrameMeshes expected;
    expected[1] = std::map<std::string, MeshData>();
    expected[2] = liveMeshes(toUSD, 2);
    expected[3] = liveMeshes(toUSD, 3);
    ASSERT_FALSE(expected[2].empty());
    ASSERT_FALSE(expected[3].empty());
    EXPECT_TRUE(liveMeshes(toUSD, 1).empty());
    expectFramesWritten(toUSD, "later.usda", expected);
}

TEST_P(USDWriteAnimatedGeometryTest, StaticSublayeredGeometryWritesDefaultsAndNoTimeSamples)
{
    const NodePtr toUSD = gridToUSD();
    ASSERT_TRUE(bool(toUSD));
    const std::map<std::string, MeshData> expected = liveMeshes(toUSD);
    ASSERT_FALSE(expected.empty());
    const QString file = path("static.usda");
    ASSERT_TRUE(write(toUSD, file, 1, 3));
    dropNodes();

    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(file.toStdString());
    ASSERT_TRUE(static_cast<bool>(stage));
    expectSameMeshes(expected, meshesOf(stage, 2.));
    for (const std::pair<const std::string, MeshData>& mesh : expected) {
        const PXR_NS::UsdGeomMesh written(stage->GetPrimAtPath(PXR_NS::SdfPath(mesh.first)));
        ASSERT_TRUE(static_cast<bool>(written)) << mesh.first;
        EXPECT_EQ((std::size_t)0, written.GetPointsAttr().GetNumTimeSamples()) << mesh.first;
        PXR_NS::VtVec3fArray points;
        EXPECT_TRUE(written.GetPointsAttr().Get(&points, PXR_NS::UsdTimeCode::Default())) << mesh.first;
        EXPECT_TRUE(points == mesh.second.points) << mesh.first;
    }
}

TEST_P(USDWriteAnimatedGeometryTest, AnAnimatedLayerSublayeredAndReferencedHasSamplesInBoth)
{
    const NodePtr toUSD = animatedGridToUSD();
    ASSERT_TRUE(bool(toUSD));
    std::map<int, std::map<std::string, MeshData>> expected;
    for (int frame = 1; frame <= 3; ++frame) {
        expected[frame] = liveMeshes(toUSD, frame);
        ASSERT_FALSE(expected[frame].empty()) << frame;
    }
    const ScenePayload geometry = sceneOf(toUSD);
    const std::string geometryLayer = sublayeredGeometryLayer(geometry);
    ASSERT_FALSE(geometryLayer.empty());
    const PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("holder");
    const PXR_NS::SdfPrimSpecHandle holder = PXR_NS::SdfCreatePrimInLayer(layer, PXR_NS::SdfPath("/Ref"));
    ASSERT_TRUE(static_cast<bool>(holder));
    holder->SetSpecifier(PXR_NS::SdfSpecifierDef);
    holder->GetReferenceList().Add(PXR_NS::SdfReference(geometryLayer, PXR_NS::SdfPath("/geo")));
    const ScenePayload scene = SceneOps::appendLayer(geometry, layer, 0x5e5f00dULL);

    const QString file = path("twice.usda");
    ExportSettings settings = exportSettings(file, 1, 3);
    UsdExport::ExportReport report;
    ASSERT_TRUE(UsdExport::sampleSessionLayers(scene, &settings, &report)) << report.error.toStdString();
    EXPECT_EQ((std::size_t)1, settings.sessionLayerSamples.count(geometryLayer));
    ASSERT_TRUE(UsdExport::writeScene(scene, settings, &report)) << report.error.toStdString();
    dropNodes();

    EXPECT_TRUE(filesNamingSessionLayers().isEmpty()) << filesNamingSessionLayers().join(QString::fromUtf8(", ")).toStdString();
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(file.toStdString());
    ASSERT_TRUE(static_cast<bool>(stage));
    for (int frame = 1; frame <= 3; ++frame) {
        SCOPED_TRACE(frame);
        const std::map<std::string, MeshData> written = meshesOf(stage, frame);
        for (const std::pair<const std::string, MeshData>& mesh : expected[frame]) {
            ASSERT_EQ(std::string("/geo"), mesh.first.substr(0, 4)) << mesh.first;
            const std::string referenced = "/Ref" + mesh.first.substr(4);
            for (const std::string& at : { mesh.first, referenced }) {
                const std::map<std::string, MeshData>::const_iterator found = written.find(at);
                ASSERT_TRUE(found != written.end()) << at;
                EXPECT_TRUE(found->second.points == mesh.second.points) << at;
            }
        }
    }
}

TEST_P(USDWriteAnimatedGeometryTest, AnAbortWhileSamplingKeepsTheOldFile)
{
    const QString file = path("aborted.usda");
    const QByteArray old("#usda 1.0\n\ndef \"Old\"\n{\n}\n");
    {
        QFile f(file);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(old);
    }
    const NodePtr toUSD = animatedGridToUSD();
    ASSERT_TRUE(bool(toUSD));
    const ScenePayload scene = sceneOf(toUSD);
    ASSERT_FALSE(sublayeredGeometryLayer(scene).empty());

    std::atomic<bool> aborted(false);
    GeoToUSD::setFrameGatheredHookForTests([&aborted](double /*frame*/) {
        aborted = true;
    });
    ExportSettings settings = exportSettings(file, 1, 3);
    UsdExport::ExportReport report;
    EXPECT_FALSE(UsdExport::sampleSessionLayers(scene, &settings, &report, [&aborted]() {
        return aborted.load();
    }));
    GeoToUSD::setFrameGatheredHookForTests(std::function<void(double)>());
    EXPECT_TRUE(aborted.load());
    EXPECT_TRUE(report.cancelled);
    EXPECT_TRUE(report.error.isEmpty()) << report.error.toStdString();
    EXPECT_TRUE(settings.sessionLayerSamples.empty());

    QFile f(file);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(old, f.readAll());
}

INSTANTIATE_TEST_CASE_P(ExportModes,
                        USDWriteAnimatedGeometryTest,
                        ::testing::Values((int)USDWrite::eExportModeLayered,
                                          (int)USDWrite::eExportModeFlattenLayers,
                                          (int)USDWrite::eExportModeFlattened));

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
