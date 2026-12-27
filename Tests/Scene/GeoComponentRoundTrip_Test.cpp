// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoDelete.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoSceneIndex.h"
#include "Engine/Nodes/Geometry/GeoSdfFileFormat.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Geometry/GeoWrangle.h"
#include "Engine/Nodes/Geometry/USDToGeo.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/xformSchema.h>

NATRON_NAMESPACE_USING

namespace {
// Two chairs in a rotated set, each a translated and rotated Xform holding a non-uniformly scaled
// seat, which holds a translated unit quad. The first chair's seat scale is animated. A stool
// is built like a chair, its quad carrying a vector primvar, and a crate holds an empty mesh.
const char* const kSetScene = "#usda 1.0\n"
                              "(\n"
                              "    metersPerUnit = 0.01\n"
                              "    upAxis = \"Y\"\n"
                              ")\n"
                              "\n"
                              "def Xform \"set\"\n"
                              "{\n"
                              "    double3 xformOp:translate = (0, 0, 5)\n"
                              "    float xformOp:rotateY = 30\n"
                              "    uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateY\"]\n"
                              "\n"
                              "    def Xform \"chair\"\n"
                              "    {\n"
                              "        double3 xformOp:translate = (10, 0, 0)\n"
                              "        float xformOp:rotateZ = 90\n"
                              "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateZ\"]\n"
                              "\n"
                              "        def Xform \"seat\"\n"
                              "        {\n"
                              "            float3 xformOp:scale.timeSamples = {\n"
                              "                1: (2, 3, 1),\n"
                              "                10: (4, 3, 1),\n"
                              "            }\n"
                              "            uniform token[] xformOpOrder = [\"xformOp:scale\"]\n"
                              "\n"
                              "            def Mesh \"mesh\"\n"
                              "            {\n"
                              "                double3 xformOp:translate = (1, 0, 0)\n"
                              "                uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                              "                int[] faceVertexCounts = [4]\n"
                              "                int[] faceVertexIndices = [0, 1, 2, 3]\n"
                              "                point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                              "            }\n"
                              "        }\n"
                              "    }\n"
                              "\n"
                              "    def Xform \"chair2\"\n"
                              "    {\n"
                              "        double3 xformOp:translate = (-10, 0, 0)\n"
                              "        float xformOp:rotateZ = 90\n"
                              "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateZ\"]\n"
                              "\n"
                              "        def Xform \"seat\"\n"
                              "        {\n"
                              "            float3 xformOp:scale = (2, 3, 1)\n"
                              "            uniform token[] xformOpOrder = [\"xformOp:scale\"]\n"
                              "\n"
                              "            def Mesh \"mesh\"\n"
                              "            {\n"
                              "                double3 xformOp:translate = (1, 0, 0)\n"
                              "                uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                              "                int[] faceVertexCounts = [4]\n"
                              "                int[] faceVertexIndices = [0, 1, 2, 3]\n"
                              "                point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                              "            }\n"
                              "        }\n"
                              "    }\n"
                              "\n"
                              "    def Xform \"stool\"\n"
                              "    {\n"
                              "        double3 xformOp:translate = (0, 10, 0)\n"
                              "        float xformOp:rotateZ = 30\n"
                              "        uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateZ\"]\n"
                              "\n"
                              "        def Xform \"seat\"\n"
                              "        {\n"
                              "            float3 xformOp:scale = (2, 3, 7)\n"
                              "            float xformOp:rotateX = 17\n"
                              "            uniform token[] xformOpOrder = [\"xformOp:scale\", \"xformOp:rotateX\"]\n"
                              "\n"
                              "            def Mesh \"mesh\"\n"
                              "            {\n"
                              "                double3 xformOp:translate = (1, 0, 0)\n"
                              "                uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                              "                int[] faceVertexCounts = [4]\n"
                              "                int[] faceVertexIndices = [0, 1, 2, 3]\n"
                              "                point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                              "                vector3f[] primvars:drift = [(0.1, 0.7, 0.3), (-0.37, 0.11, 0.9), (0.33, -0.21, 0.07), (1.3, 0.77, -0.61)] (\n"
                              "                    interpolation = \"vertex\"\n"
                              "                )\n"
                              "            }\n"
                              "        }\n"
                              "    }\n"
                              "\n"
                              "    def Xform \"crate\"\n"
                              "    {\n"
                              "        double3 xformOp:translate = (0, -10, 0)\n"
                              "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                              "\n"
                              "        def Mesh \"mesh\"\n"
                              "        {\n"
                              "            int[] faceVertexCounts = []\n"
                              "            int[] faceVertexIndices = []\n"
                              "            point3f[] points = []\n"
                              "        }\n"
                              "    }\n"
                              "}\n";

// A Z-up set in centimetres, read into a Y-up project in metres with both corrections on.
const char* const kZUpScene = "#usda 1.0\n"
                              "(\n"
                              "    metersPerUnit = 0.01\n"
                              "    upAxis = \"Z\"\n"
                              ")\n"
                              "\n"
                              "def Xform \"Kitchen_set\"\n"
                              "{\n"
                              "    def Xform \"props\"\n"
                              "    {\n"
                              "        def Xform \"chair\"\n"
                              "        {\n"
                              "            double3 xformOp:translate = (100, 200, 0)\n"
                              "            float xformOp:rotateZ = 30\n"
                              "            uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateZ\"]\n"
                              "\n"
                              "            def Mesh \"mesh\"\n"
                              "            {\n"
                              "                double3 xformOp:translate.timeSamples = {\n"
                              "                    1: (0, 0, 10),\n"
                              "                    10: (0, 0, 20),\n"
                              "                }\n"
                              "                uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                              "                int[] faceVertexCounts = [4]\n"
                              "                int[] faceVertexIndices = [0, 1, 2, 3]\n"
                              "                point3f[] points = [(0, 0, 0), (10, 0, 0), (10, 0, 50), (0, 0, 50)]\n"
                              "            }\n"
                              "        }\n"
                              "\n"
                              "        def Xform \"chair2\"\n"
                              "        {\n"
                              "            double3 xformOp:translate = (300, 0, 0)\n"
                              "            uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                              "\n"
                              "            def Mesh \"mesh\"\n"
                              "            {\n"
                              "                double3 xformOp:translate = (0, 0, 10)\n"
                              "                uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                              "                int[] faceVertexCounts = [4]\n"
                              "                int[] faceVertexIndices = [0, 1, 2, 3]\n"
                              "                point3f[] points = [(0, 0, 0), (10, 0, 0), (10, 0, 50), (0, 0, 50)]\n"
                              "            }\n"
                              "        }\n"
                              "    }\n"
                              "}\n";

const std::array<std::array<double, 3>, 4> kQuad = { { { 0., 0., 0. }, { 1., 0., 0. }, { 1., 1., 0. }, { 0., 1., 0. } } };

PXR_NS::GfMatrix4d
matrixAt(const GeoDetail& detail,
         const char* name,
         GeoOffset primitive)
{
    GeoMatrix4 m = geoMatrixIdentity();
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPrimitive, name);
    EXPECT_TRUE(attribute != nullptr) << name;
    if (attribute) {
        EXPECT_EQ(attribute->tupleSize(), 16) << name;
        attribute->getTuple<double>(std::size_t(primitive), std::span<double>(m.data(), m.size()));
    }

    return geoUsdMatrix(m);
}

std::string
stringAt(const GeoDetail& detail,
         const char* name,
         GeoOffset primitive)
{
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPrimitive, name);
    EXPECT_TRUE(attribute != nullptr) << name;

    return attribute ? std::string(attribute->getString(std::size_t(primitive))) : std::string();
}

void
expectMatrixNear(const PXR_NS::GfMatrix4d& expected,
                 const PXR_NS::GfMatrix4d& got,
                 double tolerance)
{
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            EXPECT_NEAR(expected[r][c], got[r][c], tolerance) << "row " << r << " column " << c;
        }
    }
}

void
expectNear(const PXR_NS::GfVec3d& expected,
           const std::array<double, 3>& got)
{
    for (int i = 0; i < 3; ++i) {
        EXPECT_NEAR(expected[i], got[i], 1e-6) << "component " << i;
    }
}

PXR_NS::GfVec3d
transformed(const std::array<double, 3>& p,
            const PXR_NS::GfMatrix4d& m)
{
    return m.Transform(PXR_NS::GfVec3d(p[0], p[1], p[2]));
}

std::vector<PXR_NS::GfVec3d>
worldPoints(const PXR_NS::UsdStageRefPtr& stage,
            const char* path,
            double time)
{
    std::vector<PXR_NS::GfVec3d> out;
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
    PXR_NS::VtVec3fArray points;
    EXPECT_TRUE(PXR_NS::UsdGeomPointBased(prim).GetPointsAttr().Get(&points, PXR_NS::UsdTimeCode(time))) << path;
    const PXR_NS::GfMatrix4d world = PXR_NS::UsdGeomXformable(prim).ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(time));
    for (const PXR_NS::GfVec3f& point : points) {
        out.push_back(world.Transform(PXR_NS::GfVec3d(point)));
    }

    return out;
}

void
expectPointsNear(const std::vector<PXR_NS::GfVec3d>& expected,
                 const std::vector<PXR_NS::GfVec3d>& got,
                 double tolerance)
{
    ASSERT_EQ(expected.size(), got.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(expected[i][c], got[i][c], tolerance) << "point " << i << " component " << c;
        }
    }
}

// Each point of one set lies within @p tolerance of a point of the other: a written mesh need not
// keep the order of the points it was built from.
void
expectSamePointSet(const std::vector<PXR_NS::GfVec3d>& expected,
                   const std::vector<PXR_NS::GfVec3d>& got,
                   double tolerance)
{
    ASSERT_FALSE(expected.empty());
    ASSERT_FALSE(got.empty());
    const auto nearest = [](const PXR_NS::GfVec3d& p, const std::vector<PXR_NS::GfVec3d>& in) {
        double best = -1.;
        for (const PXR_NS::GfVec3d& q : in) {
            const double d = (p - q).GetLength();
            if ((best < 0.) || (d < best)) {
                best = d;
            }
        }

        return best;
    };
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_LT(nearest(expected[i], got), tolerance) << "expected point " << i;
    }
    for (std::size_t i = 0; i < got.size(); ++i) {
        EXPECT_LT(nearest(got[i], expected), tolerance) << "written point " << i;
    }
}

// The flattened stage from its first prim on: the layer header names the files it came from.
std::string
flattenedPrims(const PXR_NS::UsdStageRefPtr& stage)
{
    std::string text;
    EXPECT_TRUE(stage->Flatten()->ExportToString(&text));
    const std::size_t first = text.find("\ndef ");

    return first == std::string::npos ? text : text.substr(first);
}

PXR_NS::SdfLayerRefPtr
geometryLayer(const ScenePayload& payload)
{
    const std::shared_ptr<const ScenePayloadImpl>& imp = payload.getImpl();
    if (!imp || !imp->top.dependencies || imp->top.dependencies->layers.empty()) {
        return PXR_NS::SdfLayerRefPtr();
    }

    return imp->top.dependencies->layers.front();
}
} // anonymous namespace

class GeoComponentRoundTripTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        KnobDouble* metersPerUnit = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("metersPerUnit").get());
        ASSERT_TRUE(metersPerUnit != NULL);
        metersPerUnit->setValue(projectMetersPerUnit());
        _scenePath = _dir.path().toStdString() + "/set.usda";
        QFile f(QString::fromStdString(_scenePath));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(sceneText());
        f.close();
        _stage = PXR_NS::UsdStage::Open(_scenePath);
        ASSERT_TRUE(static_cast<bool>(_stage));
    }

    virtual void TearDown() OVERRIDE
    {
        for (NodePtr& node : _nodes) {
            if (node) {
                node->destroyNode(false, false);
            }
        }
        _nodes.clear();
        _stage = PXR_NS::UsdStageRefPtr();
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    virtual const char* sceneText() const
    {
        return kSetScene;
    }

    virtual double projectMetersPerUnit() const
    {
        return 0.01;
    }

    // USDRead(the set) -> USDToGeo(pattern, Gprims traversal, unpacked, Component space).
    NodePtr chain(const std::string& pattern,
                  NodePtr* readerOut = nullptr)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr toGeo = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTOGEO));

        EXPECT_TRUE(reader && toGeo);
        if (!reader || !toGeo) {
            return NodePtr();
        }
        _nodes.push_back(toGeo);
        _nodes.push_back(reader);
        KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        EXPECT_TRUE(file != NULL);
        if (file) {
            file->setValue(_scenePath);
        }
        if (KnobString* k = knob<KnobString>(toGeo, kUSDToGeoParamPrimPattern)) {
            k->setValue(pattern);
        }
        setChoice(toGeo, kUSDToGeoParamTraversal, (int)eUSDToGeoTraversalGprims);
        setBool(toGeo, kUSDToGeoParamUnpack, true);
        setChoice(toGeo, kUSDToGeoParamSpace, (int)eUSDToGeoSpaceComponent);
        connectNodes(reader, toGeo, 0, true);
        if (readerOut) {
            *readerOut = reader;
        }

        return toGeo;
    }

    // A node downstream of the others, destroyed before them.
    NodePtr add(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(node != nullptr) << pluginID;
        if (node) {
            _nodes.insert(_nodes.begin(), node);
        }

        return node;
    }

    // GeoTransform(geometry) translated by @p offset.
    NodePtr translated(const NodePtr& geometry,
                       const PXR_NS::GfVec3d& offset)
    {
        NodePtr transform = add(PLUGINID_NATRON_GEOTRANSFORM);
        if (!transform) {
            return NodePtr();
        }
        if (KnobDouble* translate = knob<KnobDouble>(transform, kGeoTransformParamTranslate)) {
            for (int c = 0; c < 3; ++c) {
                translate->setValue(offset[c], ViewSpec::all(), c);
            }
        }
        connectNodes(geometry, transform, 0, true);

        return transform;
    }

    // GeoToUSD(geometry) over the scene, in its default Edit Source Prims mode.
    NodePtr toUsd(const NodePtr& geometry,
                  const NodePtr& scene)
    {
        NodePtr node = add(PLUGINID_NATRON_GEOTOUSD);
        if (!node) {
            return NodePtr();
        }
        connectNodes(geometry, node, kGeoToUSDInputGeometry, true);
        connectNodes(scene, node, kGeoToUSDInputScene, true);

        return node;
    }

    // GeoToUSD(geometry) with no Scene input, in its default Edit Source Prims mode.
    NodePtr toUsdAlone(const NodePtr& geometry)
    {
        NodePtr node = add(PLUGINID_NATRON_GEOTOUSD);
        if (!node) {
            return NodePtr();
        }
        connectNodes(geometry, node, kGeoToUSDInputGeometry, true);

        return node;
    }

    // The set's file with @p layer sublayered over it.
    PXR_NS::UsdStageRefPtr composedOverScene(const PXR_NS::SdfLayerRefPtr& layer) const
    {
        const PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("composed.usda");
        root->InsertSubLayerPath(layer->GetIdentifier());
        root->InsertSubLayerPath(_scenePath);

        return PXR_NS::UsdStage::Open(root);
    }

    // GeoWrangle(geometry) running @p snippet over primitives.
    NodePtr wrangled(const NodePtr& geometry,
                     const std::string& snippet)
    {
        NodePtr wrangle = add(PLUGINID_NATRON_GEOWRANGLE);
        if (!wrangle) {
            return NodePtr();
        }
        if (KnobString* k = knob<KnobString>(wrangle, kGeoWrangleParamSnippet)) {
            k->setValue(snippet);
        }
        setChoice(wrangle, kGeoWrangleParamRunOver, 1);
        connectNodes(geometry, wrangle, 0, true);

        return wrangle;
    }

    // GeoMerge(first, second).
    NodePtr merged(const NodePtr& first,
                   const NodePtr& second)
    {
        NodePtr merge = add(PLUGINID_NATRON_GEOMERGE);
        if (!merge) {
            return NodePtr();
        }
        connectNodes(first, merge, 0, true);
        connectNodes(second, merge, 1, true);

        return merge;
    }

    static ScenePayload evaluateScene(const NodePtr& node,
                                      double time = 1.)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(time, ViewIdx(0)), &payload, &error))
            << error;

        return payload;
    }

    static PXR_NS::UsdStageRefPtr stageOf(const ScenePayload& payload,
                                          SceneQueryPool::Lease* lease)
    {
        std::string error;
        *lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        EXPECT_TRUE(lease->isValid()) << error;

        return lease->getStage();
    }

    template <typename K>
    static K* knob(const NodePtr& node,
                   const char* name)
    {
        K* k = dynamic_cast<K*>(node->getKnobByName(name).get());

        EXPECT_TRUE(k != NULL) << name;

        return k;
    }

    static void setBool(const NodePtr& node,
                        const char* name,
                        bool value)
    {
        if (KnobBool* k = knob<KnobBool>(node, name)) {
            k->setValue(value);
        }
    }

    static void setChoice(const NodePtr& node,
                          const char* name,
                          int value)
    {
        if (KnobChoice* k = knob<KnobChoice>(node, name)) {
            k->setValue(value);
        }
    }

    static GeoDetailConstPtr evaluate(const NodePtr& node,
                                      double time = 1.)
    {
        GeoDetailConstPtr detail;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, ViewIdx(0)), &detail, &error)) << error;

        return detail;
    }

    PXR_NS::GfMatrix4d worldOf(const char* path,
                               double time = 1.) const
    {
        return PXR_NS::UsdGeomXformable(_stage->GetPrimAtPath(PXR_NS::SdfPath(path))).ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(time));
    }

    std::array<double, 3> pointAt(const GeoDetail& detail,
                                  GeoIndex index) const
    {
        return detail.pointPosition(detail.pointMap().offsetFromIndex(index));
    }

    PXR_NS::UsdStageRefPtr _stage;

private:
    QTemporaryDir _dir;
    std::string _scenePath;
    std::vector<NodePtr> _nodes;
};

TEST_F(GeoComponentRoundTripTest, ComponentSpaceRemovesTheRootsTransformAndBakesTheOnesBeneathIt)
{
    const NodePtr toGeo = chain("/set/chair");
    ASSERT_TRUE(toGeo != nullptr);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(detail->primitiveCount(), GeoIndex(1));
    ASSERT_EQ(detail->pointCount(), GeoIndex(4));

    const PXR_NS::GfMatrix4d meshLocal = PXR_NS::GfMatrix4d(1.).SetTranslate(PXR_NS::GfVec3d(1., 0., 0.));
    const PXR_NS::GfMatrix4d seatLocal = PXR_NS::GfMatrix4d(1.).SetScale(PXR_NS::GfVec3d(2., 3., 1.));
    const PXR_NS::GfMatrix4d primToRoot = meshLocal * seatLocal;
    for (GeoIndex i = 0; i < 4; ++i) {
        expectNear(transformed(kQuad[i], primToRoot), pointAt(*detail, i));
    }
    expectNear(PXR_NS::GfVec3d(4., 3., 0.), pointAt(*detail, 2));

    EXPECT_EQ(stringAt(*detail, kGeoUsdSourcePathAttr, 0), "/set/chair/seat/mesh");
    EXPECT_EQ(stringAt(*detail, kGeoUsdRootPathAttr, 0), "/set/chair");
    expectMatrixNear(primToRoot, matrixAt(*detail, kGeoUsdXformAttr, 0), 1e-12);
    expectMatrixNear(worldOf("/set/chair"), matrixAt(*detail, kGeoUsdRootXformAttr, 0), 1e-12);
}

TEST_F(GeoComponentRoundTripTest, XformTimesRootXformIsThePrimsWorldTransformInEverySpace)
{
    const NodePtr toGeo = chain("/set/chair");
    ASSERT_TRUE(toGeo != nullptr);
    const PXR_NS::GfMatrix4d world = worldOf("/set/chair/seat/mesh");
    for (const USDToGeoSpaceEnum space : { eUSDToGeoSpaceComponent, eUSDToGeoSpaceWorld, eUSDToGeoSpaceLocal }) {
        setChoice(toGeo, kUSDToGeoParamSpace, (int)space);
        const GeoDetailConstPtr detail = evaluate(toGeo);
        ASSERT_TRUE(detail != nullptr);
        ASSERT_EQ(detail->primitiveCount(), GeoIndex(1));
        const PXR_NS::GfMatrix4d xform = matrixAt(*detail, kGeoUsdXformAttr, 0);
        const PXR_NS::GfMatrix4d rootXform = matrixAt(*detail, kGeoUsdRootXformAttr, 0);
        expectMatrixNear(world, xform * rootXform, 1e-12);
        for (GeoIndex i = 0; i < 4; ++i) {
            expectNear(transformed(kQuad[i], xform), pointAt(*detail, i));
        }
        if (space == eUSDToGeoSpaceWorld) {
            EXPECT_EQ(rootXform, PXR_NS::GfMatrix4d(1.));
        }
        if (space == eUSDToGeoSpaceLocal) {
            EXPECT_EQ(xform, PXR_NS::GfMatrix4d(1.));
        }
    }
}

TEST_F(GeoComponentRoundTripTest, SeveralRootsShareTheFrameOfTheirCommonAncestorAndKeepTheirOffset)
{
    const NodePtr toGeo = chain("/set/chair /set/chair2");
    ASSERT_TRUE(toGeo != nullptr);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(detail->primitiveCount(), GeoIndex(2));
    ASSERT_EQ(detail->pointCount(), GeoIndex(8));

    const PXR_NS::GfMatrix4d setWorld = worldOf("/set");
    const char* const meshes[] = { "/set/chair/seat/mesh", "/set/chair2/seat/mesh" };
    const char* const roots[] = { "/set/chair", "/set/chair2" };
    for (GeoOffset primitive = 0; primitive < 2; ++primitive) {
        EXPECT_EQ(stringAt(*detail, kGeoUsdSourcePathAttr, primitive), meshes[primitive]);
        EXPECT_EQ(stringAt(*detail, kGeoUsdRootPathAttr, primitive), roots[primitive]);
        expectMatrixNear(setWorld, matrixAt(*detail, kGeoUsdRootXformAttr, primitive), 1e-12);
        const PXR_NS::GfMatrix4d xform = worldOf(meshes[primitive]) * setWorld.GetInverse();
        expectMatrixNear(xform, matrixAt(*detail, kGeoUsdXformAttr, primitive), 1e-12);
        for (GeoIndex i = 0; i < 4; ++i) {
            expectNear(transformed(kQuad[i], xform), pointAt(*detail, GeoIndex(primitive) * 4 + i));
        }
    }
    for (GeoIndex i = 0; i < 4; ++i) {
        const std::array<double, 3> a = pointAt(*detail, i);
        const std::array<double, 3> b = pointAt(*detail, i + 4);
        expectNear(PXR_NS::GfVec3d(20., 0., 0.), { a[0] - b[0], a[1] - b[1], a[2] - b[2] });
    }
}

TEST_F(GeoComponentRoundTripTest, AMatchedPrimInsideAnotherIsReadUnderTheOuterRoot)
{
    const NodePtr toGeo = chain("/set/chair /set/chair/seat/mesh");
    ASSERT_TRUE(toGeo != nullptr);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(detail->primitiveCount(), GeoIndex(1));
    EXPECT_EQ(stringAt(*detail, kGeoUsdRootPathAttr, 0), "/set/chair");
    expectMatrixNear(worldOf("/set/chair"), matrixAt(*detail, kGeoUsdRootXformAttr, 0), 1e-12);
    expectNear(PXR_NS::GfVec3d(4., 3., 0.), pointAt(*detail, 2));
}

TEST_F(GeoComponentRoundTripTest, PackedReadsAreExpressedInTheSameFrame)
{
    const NodePtr toGeo = chain("/set/chair /set/chair2");
    ASSERT_TRUE(toGeo != nullptr);
    setBool(toGeo, kUSDToGeoParamUnpack, false);
    setChoice(toGeo, kUSDToGeoParamPivotLocation, (int)eUSDToGeoPivotLocationOrigin);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(detail->primitiveCount(), GeoIndex(2));

    const PXR_NS::GfMatrix4d setWorld = worldOf("/set");
    const char* const meshes[] = { "/set/chair/seat/mesh", "/set/chair2/seat/mesh" };
    const char* const roots[] = { "/set/chair", "/set/chair2" };
    for (GeoOffset primitive = 0; primitive < 2; ++primitive) {
        EXPECT_EQ(stringAt(*detail, kGeoUsdSourcePathAttr, primitive), meshes[primitive]);
        EXPECT_EQ(stringAt(*detail, kGeoUsdRootPathAttr, primitive), roots[primitive]);
        const PXR_NS::GfMatrix4d xform = worldOf(meshes[primitive]) * setWorld.GetInverse();
        expectMatrixNear(xform, matrixAt(*detail, kGeoUsdXformAttr, primitive), 1e-12);
        expectMatrixNear(setWorld, matrixAt(*detail, kGeoUsdRootXformAttr, primitive), 1e-12);
        const GeoOffset pivot = detail->topology().vertexPoint(detail->topology().primitiveVertices(primitive).start);
        expectNear(xform.ExtractTranslation(), detail->pointPosition(pivot));
    }
}

TEST_F(GeoComponentRoundTripTest, AnAnimatedTransformBeneathTheRootMakesTheGeometryVary)
{
    const NodePtr toGeo = chain("/set/chair");
    ASSERT_TRUE(toGeo != nullptr);
    const GeoDetailConstPtr first = evaluate(toGeo, 1.);
    const GeoDetailConstPtr last = evaluate(toGeo, 10.);
    ASSERT_TRUE(first && last);
    EXPECT_TRUE(toGeo->getEffectInstance()->isFrameVaryingOrAnimated_Recursive());
    expectNear(PXR_NS::GfVec3d(4., 3., 0.), pointAt(*first, 2));
    expectNear(PXR_NS::GfVec3d(8., 3., 0.), pointAt(*last, 2));
    expectMatrixNear(worldOf("/set/chair/seat/mesh", 10.), matrixAt(*last, kGeoUsdXformAttr, 0) * matrixAt(*last, kGeoUsdRootXformAttr, 0), 1e-12);
}

TEST_F(GeoComponentRoundTripTest, LiftingTheSeatInComponentSpaceLiftsItInTheRootsFrame)
{
    NodePtr reader;
    const NodePtr toGeo = chain("/set/chair", &reader);
    ASSERT_TRUE(toGeo != nullptr);
    const NodePtr lifted = translated(toGeo, PXR_NS::GfVec3d(0., 1., 0.));
    ASSERT_TRUE(lifted != nullptr);
    const NodePtr toUSD = toUsd(lifted, reader);
    ASSERT_TRUE(toUSD != nullptr);

    const ScenePayload source = evaluateScene(reader);
    const ScenePayload result = evaluateScene(toUSD);
    SceneQueryPool::Lease sourceLease;
    SceneQueryPool::Lease resultLease;
    const PXR_NS::UsdStageRefPtr before = stageOf(source, &sourceLease);
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
    ASSERT_TRUE(before && after);

    const PXR_NS::GfMatrix4d primToRoot = PXR_NS::GfMatrix4d(1.).SetTranslate(PXR_NS::GfVec3d(1., 0., 0.)) * PXR_NS::GfMatrix4d(1.).SetScale(PXR_NS::GfVec3d(2., 3., 1.));
    const PXR_NS::GfMatrix4d rootWorld = worldOf("/set/chair");
    std::vector<PXR_NS::GfVec3d> expected;
    for (const std::array<double, 3>& corner : kQuad) {
        expected.push_back(rootWorld.Transform(transformed(corner, primToRoot) + PXR_NS::GfVec3d(0., 1., 0.)));
    }
    expectPointsNear(expected, worldPoints(after, "/set/chair/seat/mesh", 1.), 1e-4);

    for (const char* path : { "/set/chair", "/set/chair/seat", "/set/chair/seat/mesh" }) {
        bool resets = false;
        std::vector<PXR_NS::UsdGeomXformOp> beforeOps = PXR_NS::UsdGeomXformable(before->GetPrimAtPath(PXR_NS::SdfPath(path))).GetOrderedXformOps(&resets);
        std::vector<PXR_NS::UsdGeomXformOp> afterOps = PXR_NS::UsdGeomXformable(after->GetPrimAtPath(PXR_NS::SdfPath(path))).GetOrderedXformOps(&resets);
        ASSERT_EQ(beforeOps.size(), afterOps.size()) << path;
        for (std::size_t i = 0; i < beforeOps.size(); ++i) {
            EXPECT_EQ(beforeOps[i].GetOpName(), afterOps[i].GetOpName()) << path;
            expectMatrixNear(beforeOps[i].GetOpTransform(PXR_NS::UsdTimeCode(1.)), afterOps[i].GetOpTransform(PXR_NS::UsdTimeCode(1.)), 1e-9);
        }
    }

    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(geo);
    const PXR_NS::SdfPrimSpecHandle spec = geo->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat/mesh"));
    ASSERT_TRUE(spec);
    EXPECT_EQ(PXR_NS::SdfSpecifierOver, spec->GetSpecifier());
    EXPECT_TRUE(spec->GetAttributes().get(PXR_NS::UsdGeomTokens->points));
    EXPECT_FALSE(spec->GetAttributes().get(PXR_NS::UsdGeomTokens->faceVertexCounts));
}

TEST_F(GeoComponentRoundTripTest, TwoMergedReadsGoBackToTheirOwnPrims)
{
    NodePtr reader;
    const NodePtr first = chain("/set/chair", &reader);
    const NodePtr second = chain("/set/chair2");
    ASSERT_TRUE(first && second);
    const NodePtr merge = add(PLUGINID_NATRON_GEOMERGE);
    ASSERT_TRUE(merge != nullptr);
    connectNodes(first, merge, 0, true);
    connectNodes(second, merge, 1, true);
    const NodePtr lifted = translated(merge, PXR_NS::GfVec3d(0., 1., 0.));
    ASSERT_TRUE(lifted != nullptr);
    const NodePtr toUSD = toUsd(lifted, reader);
    ASSERT_TRUE(toUSD != nullptr);

    const ScenePayload result = evaluateScene(toUSD);
    SceneQueryPool::Lease resultLease;
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
    ASSERT_TRUE(after);

    const char* const meshes[] = { "/set/chair/seat/mesh", "/set/chair2/seat/mesh" };
    const char* const roots[] = { "/set/chair", "/set/chair2" };
    for (int i = 0; i < 2; ++i) {
        const PXR_NS::GfMatrix4d rootWorld = worldOf(roots[i]);
        const PXR_NS::GfMatrix4d primToRoot = worldOf(meshes[i]) * rootWorld.GetInverse();
        std::vector<PXR_NS::GfVec3d> expected;
        for (const std::array<double, 3>& corner : kQuad) {
            expected.push_back(rootWorld.Transform(transformed(corner, primToRoot) + PXR_NS::GfVec3d(0., 1., 0.)));
        }
        expectPointsNear(expected, worldPoints(after, meshes[i], 1.), 1e-4);
    }
    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(geo);
    for (const char* mesh : meshes) {
        const PXR_NS::SdfPrimSpecHandle spec = geo->GetPrimAtPath(PXR_NS::SdfPath(mesh));
        ASSERT_TRUE(spec) << mesh;
        EXPECT_EQ(PXR_NS::SdfSpecifierOver, spec->GetSpecifier()) << mesh;
    }
}

TEST_F(GeoComponentRoundTripTest, AnUneditedRoundTripFlattensToTheInputAtEveryFrame)
{
    NodePtr reader;
    const NodePtr first = chain("/set/chair", &reader);
    const NodePtr second = chain("/set/chair2");
    ASSERT_TRUE(first && second);
    const NodePtr merge = add(PLUGINID_NATRON_GEOMERGE);
    ASSERT_TRUE(merge != nullptr);
    connectNodes(first, merge, 0, true);
    connectNodes(second, merge, 1, true);
    const NodePtr toUSD = toUsd(merge, reader);
    ASSERT_TRUE(toUSD != nullptr);

    for (const double time : { 1., 10. }) {
        const ScenePayload source = evaluateScene(reader, time);
        const ScenePayload result = evaluateScene(toUSD, time);
        SceneQueryPool::Lease sourceLease;
        SceneQueryPool::Lease resultLease;
        const PXR_NS::UsdStageRefPtr before = stageOf(source, &sourceLease);
        const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
        ASSERT_TRUE(before && after);
        EXPECT_EQ(flattenedPrims(before), flattenedPrims(after)) << "frame " << time;

        const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
        ASSERT_TRUE(bool(geo)) << "frame " << time;
        for (const char* mesh : { "/set/chair/seat/mesh", "/set/chair2/seat/mesh" }) {
            if (const PXR_NS::SdfPrimSpecHandle spec = geo->GetPrimAtPath(PXR_NS::SdfPath(mesh))) {
                EXPECT_FALSE(spec->GetAttributes().get(PXR_NS::UsdGeomTokens->points)) << mesh << " frame " << time;
                EXPECT_FALSE(spec->GetAttributes().get(PXR_NS::UsdGeomTokens->extent)) << mesh << " frame " << time;
            }
        }
    }
}

TEST_F(GeoComponentRoundTripTest, AnUneditedVectorPrimvarUnderATransformedRootIsNotWritten)
{
    NodePtr reader;
    const NodePtr toGeo = chain("/set/stool", &reader);
    ASSERT_TRUE(toGeo != nullptr);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    const GeoAttribute* drift = detail->findAttribute(eGeoAttribClassPoint, "drift");
    ASSERT_TRUE(drift != nullptr);
    EXPECT_EQ(eGeoTypeInfoVector, drift->typeInfo());
    const NodePtr toUSD = toUsd(toGeo, reader);
    ASSERT_TRUE(toUSD != nullptr);

    const ScenePayload source = evaluateScene(reader);
    const ScenePayload result = evaluateScene(toUSD);
    SceneQueryPool::Lease sourceLease;
    SceneQueryPool::Lease resultLease;
    const PXR_NS::UsdStageRefPtr before = stageOf(source, &sourceLease);
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
    ASSERT_TRUE(before && after);
    EXPECT_EQ(flattenedPrims(before), flattenedPrims(after));

    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(bool(geo));
    if (const PXR_NS::SdfPrimSpecHandle spec = geo->GetPrimAtPath(PXR_NS::SdfPath("/set/stool/seat/mesh"))) {
        EXPECT_FALSE(spec->GetAttributes().get(PXR_NS::TfToken("primvars:drift")));
        EXPECT_FALSE(spec->GetAttributes().get(PXR_NS::UsdGeomTokens->points));
    }
}

TEST_F(GeoComponentRoundTripTest, AnEmptyMeshSurvivesAnUneditedRoundTripActive)
{
    NodePtr reader;
    const NodePtr toGeo = chain("/set/chair /set/crate", &reader);
    ASSERT_TRUE(toGeo != nullptr);
    const NodePtr toUSD = toUsd(toGeo, reader);
    ASSERT_TRUE(toUSD != nullptr);

    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    const GeoAttribute* listed = detail->findAttribute(eGeoAttribClassDetail, kGeoUsdReadPrimsAttr);
    ASSERT_TRUE(listed != nullptr);
    std::vector<std::string> paths;
    listed->getStringArray(0, paths);
    const std::vector<std::string> expected = { "/set/chair/seat/mesh" };
    EXPECT_EQ(expected, paths);

    const ScenePayload result = evaluateScene(toUSD);
    SceneQueryPool::Lease resultLease;
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
    ASSERT_TRUE(after);
    for (const char* path : { "/set/crate/mesh", "/set/crate", "/set/chair/seat/mesh" }) {
        const PXR_NS::UsdPrim prim = after->GetPrimAtPath(PXR_NS::SdfPath(path));
        ASSERT_TRUE(prim.IsValid()) << path;
        EXPECT_TRUE(prim.IsActive()) << path;
    }
}

TEST_F(GeoComponentRoundTripTest, ASmallEditIsWritten)
{
    NodePtr reader;
    const NodePtr toGeo = chain("/set/chair", &reader);
    ASSERT_TRUE(toGeo != nullptr);
    const NodePtr nudged = translated(toGeo, PXR_NS::GfVec3d(0., 1e-3, 0.));
    ASSERT_TRUE(nudged != nullptr);
    const NodePtr toUSD = toUsd(nudged, reader);
    ASSERT_TRUE(toUSD != nullptr);

    const ScenePayload source = evaluateScene(reader);
    const ScenePayload result = evaluateScene(toUSD);
    SceneQueryPool::Lease sourceLease;
    SceneQueryPool::Lease resultLease;
    const PXR_NS::UsdStageRefPtr before = stageOf(source, &sourceLease);
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
    ASSERT_TRUE(before && after);
    EXPECT_NE(flattenedPrims(before), flattenedPrims(after));

    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(geo);
    const PXR_NS::SdfPrimSpecHandle spec = geo->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat/mesh"));
    ASSERT_TRUE(spec);
    EXPECT_TRUE(spec->GetAttributes().get(PXR_NS::UsdGeomTokens->points));
    EXPECT_TRUE(spec->GetAttributes().get(PXR_NS::UsdGeomTokens->extent));

    const PXR_NS::GfMatrix4d rootWorld = worldOf("/set/chair");
    const PXR_NS::GfMatrix4d primToRoot = worldOf("/set/chair/seat/mesh") * rootWorld.GetInverse();
    std::vector<PXR_NS::GfVec3d> expected;
    for (const std::array<double, 3>& corner : kQuad) {
        expected.push_back(rootWorld.Transform(transformed(corner, primToRoot) + PXR_NS::GfVec3d(0., 1e-3, 0.)));
    }
    expectPointsNear(expected, worldPoints(after, "/set/chair/seat/mesh", 1.), 1e-5);
}

TEST_F(GeoComponentRoundTripTest, AMergedSphereLandsUnderTheRootInItsFrame)
{
    NodePtr reader;
    const NodePtr toGeo = chain("/set/chair", &reader);
    ASSERT_TRUE(toGeo != nullptr);
    const NodePtr shape = add(PLUGINID_NATRON_GEOPRIMITIVE);
    ASSERT_TRUE(shape != nullptr);
    if (KnobChoice* type = knob<KnobChoice>(shape, kGeoPrimitiveParamType)) {
        type->setValueFromID("sphere", 0);
    }
    const NodePtr sphere = wrangled(shape, "s@path = \"sphere\";");
    ASSERT_TRUE(sphere != nullptr);
    const NodePtr merge = merged(toGeo, sphere);
    ASSERT_TRUE(merge != nullptr);
    const NodePtr toUSD = toUsd(merge, reader);
    ASSERT_TRUE(toUSD != nullptr);

    const GeoDetailConstPtr sphereDetail = evaluate(sphere);
    ASSERT_TRUE(sphereDetail != nullptr);
    const PXR_NS::GfMatrix4d rootWorld = worldOf("/set/chair");
    std::vector<PXR_NS::GfVec3d> expected;
    for (GeoIndex i = 0; i < sphereDetail->pointCount(); ++i) {
        expected.push_back(transformed(pointAt(*sphereDetail, i), rootWorld));
    }

    const ScenePayload result = evaluateScene(toUSD);
    SceneQueryPool::Lease resultLease;
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
    ASSERT_TRUE(after);
    const PXR_NS::UsdPrim written = after->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/sphere"));
    ASSERT_TRUE(written.IsValid());
    EXPECT_TRUE(written.IsA<PXR_NS::UsdGeomMesh>());
    expectSamePointSet(expected, worldPoints(after, "/set/chair/sphere", 1.), 1e-4);
    expectPointsNear(worldPoints(_stage, "/set/chair/seat/mesh", 1.), worldPoints(after, "/set/chair/seat/mesh", 1.), 1e-4);
}

TEST_F(GeoComponentRoundTripTest, RenamingThePathDefinesTheGeometryAtTheNewPath)
{
    NodePtr reader;
    const NodePtr toGeo = chain("/set/chair", &reader);
    ASSERT_TRUE(toGeo != nullptr);
    const NodePtr renamed = wrangled(toGeo, "s@path = \"/set/chair/seat2\";");
    ASSERT_TRUE(renamed != nullptr);
    const NodePtr toUSD = toUsd(renamed, reader);
    ASSERT_TRUE(toUSD != nullptr);
    setBool(toUSD, kGeoToUSDParamDeactivateRemovedPrimitives, false);

    {
        const ScenePayload result = evaluateScene(toUSD);
        SceneQueryPool::Lease resultLease;
        const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
        ASSERT_TRUE(after);
        const PXR_NS::UsdPrim copy = after->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat2"));
        ASSERT_TRUE(copy.IsValid());
        EXPECT_TRUE(copy.IsA<PXR_NS::UsdGeomMesh>());
        expectPointsNear(worldPoints(_stage, "/set/chair/seat/mesh", 1.), worldPoints(after, "/set/chair/seat2", 1.), 1e-4);
        EXPECT_TRUE(after->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat/mesh")).IsActive());

        const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
        ASSERT_TRUE(geo);
        const PXR_NS::SdfPrimSpecHandle spec = geo->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat2"));
        ASSERT_TRUE(spec);
        EXPECT_EQ(PXR_NS::SdfSpecifierDef, spec->GetSpecifier());
    }

    // Moving all of a prim's geometry away removes it from the prim.
    setBool(toUSD, kGeoToUSDParamDeactivateRemovedPrimitives, true);
    const ScenePayload result = evaluateScene(toUSD);
    SceneQueryPool::Lease resultLease;
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
    ASSERT_TRUE(after);
    EXPECT_TRUE(after->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat2")).IsActive());
    EXPECT_FALSE(after->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat/mesh")).IsActive());
    EXPECT_TRUE(after->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat")).IsActive());
}

TEST_F(GeoComponentRoundTripTest, AnUneditedPackedReadAuthorsNoTransform)
{
    NodePtr reader;
    const NodePtr toGeo = chain("/set/chair", &reader);
    ASSERT_TRUE(toGeo != nullptr);
    setBool(toGeo, kUSDToGeoParamUnpack, false);
    setChoice(toGeo, kUSDToGeoParamPivotLocation, (int)eUSDToGeoPivotLocationOrigin);
    const NodePtr toUSD = toUsd(toGeo, reader);
    ASSERT_TRUE(toUSD != nullptr);

    const ScenePayload result = evaluateScene(toUSD);
    SceneQueryPool::Lease resultLease;
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
    ASSERT_TRUE(after);
    expectMatrixNear(worldOf("/set/chair/seat/mesh"), PXR_NS::UsdGeomXformable(after->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat/mesh"))).ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(1.)), 1e-9);

    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(bool(geo));
    if (const PXR_NS::SdfPrimSpecHandle spec = geo->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat/mesh"))) {
        for (const PXR_NS::SdfAttributeSpecHandle& attribute : spec->GetAttributes()) {
            EXPECT_TRUE(attribute->GetName().rfind("xformOp", 0) != 0) << attribute->GetName();
        }
    }
}

TEST_F(GeoComponentRoundTripTest, BlastingTheSeatDeactivatesOnlyItsMesh)
{
    NodePtr reader;
    const NodePtr first = chain("/set/chair", &reader);
    const NodePtr second = chain("/set/chair2");
    ASSERT_TRUE(first && second);
    const NodePtr merge = merged(first, second);
    ASSERT_TRUE(merge != nullptr);
    const NodePtr blast = add(PLUGINID_NATRON_GEODELETE);
    ASSERT_TRUE(blast != nullptr);
    if (KnobString* group = knob<KnobString>(blast, kGeoDeleteParamGroup)) {
        group->setValue("0");
    }
    setChoice(blast, kGeoDeleteParamGroupType, 1);
    connectNodes(merge, blast, 0, true);
    const NodePtr toUSD = toUsd(blast, reader);
    ASSERT_TRUE(toUSD != nullptr);

    const char* const kept[] = { "/set", "/set/chair", "/set/chair/seat", "/set/chair2", "/set/chair2/seat", "/set/chair2/seat/mesh" };
    {
        const ScenePayload result = evaluateScene(toUSD);
        SceneQueryPool::Lease resultLease;
        const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
        ASSERT_TRUE(after);
        const PXR_NS::UsdPrim mesh = after->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat/mesh"));
        ASSERT_TRUE(mesh.IsValid());
        EXPECT_FALSE(mesh.IsActive());
        for (const char* path : kept) {
            EXPECT_TRUE(after->GetPrimAtPath(PXR_NS::SdfPath(path)).IsActive()) << path;
        }
    }

    setBool(toUSD, kGeoToUSDParamDeactivateRemovedPrimitives, false);
    const ScenePayload result = evaluateScene(toUSD);
    SceneQueryPool::Lease resultLease;
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
    ASSERT_TRUE(after);
    EXPECT_TRUE(after->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat/mesh")).IsActive());
    for (const char* path : kept) {
        EXPECT_TRUE(after->GetPrimAtPath(PXR_NS::SdfPath(path)).IsActive()) << path;
    }
}

TEST_F(GeoComponentRoundTripTest, MergingTwoReadsUnionsTheirReadPrims)
{
    const NodePtr first = chain("/set/chair");
    const NodePtr second = chain("/set/chair2");
    ASSERT_TRUE(first && second);
    const NodePtr merge = merged(first, second);
    ASSERT_TRUE(merge != nullptr);

    const GeoDetailConstPtr detail = evaluate(merge);
    ASSERT_TRUE(detail != nullptr);
    const GeoAttribute* listed = detail->findAttribute(eGeoAttribClassDetail, kGeoUsdReadPrimsAttr);
    ASSERT_TRUE(listed != nullptr);
    EXPECT_TRUE(listed->isArray());
    std::vector<std::string> paths;
    listed->getStringArray(0, paths);
    const std::vector<std::string> expected = { "/set/chair/seat/mesh", "/set/chair2/seat/mesh" };
    EXPECT_EQ(expected, paths);
}

TEST_F(GeoComponentRoundTripTest, CreatePrimsWithoutASceneDefinesTheSourcesInPlace)
{
    const NodePtr toGeo = chain("/set/chair");
    ASSERT_TRUE(toGeo != nullptr);
    const NodePtr toUSD = add(PLUGINID_NATRON_GEOTOUSD);
    ASSERT_TRUE(toUSD != nullptr);
    connectNodes(toGeo, toUSD, kGeoToUSDInputGeometry, true);
    setChoice(toUSD, kGeoToUSDParamMode, 1);

    const ScenePayload result = evaluateScene(toUSD);
    SceneQueryPool::Lease resultLease;
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
    ASSERT_TRUE(after);
    const PXR_NS::UsdPrim mesh = after->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat/mesh"));
    ASSERT_TRUE(mesh.IsValid());
    EXPECT_TRUE(mesh.IsA<PXR_NS::UsdGeomMesh>());
    expectPointsNear(worldPoints(_stage, "/set/chair/seat/mesh", 1.), worldPoints(after, "/set/chair/seat/mesh", 1.), 1e-5);

    bool resets = false;
    const std::vector<PXR_NS::UsdGeomXformOp> ops = PXR_NS::UsdGeomXformable(mesh).GetOrderedXformOps(&resets);
    ASSERT_EQ(std::size_t(1), ops.size());
    EXPECT_EQ(PXR_NS::UsdGeomXformOp::TypeTransform, ops.front().GetOpType());
    for (const char* path : { "/set", "/set/chair", "/set/chair/seat" }) {
        const PXR_NS::UsdPrim ancestor = after->GetPrimAtPath(PXR_NS::SdfPath(path));
        ASSERT_TRUE(ancestor.IsValid()) << path;
        EXPECT_TRUE(ancestor.IsA<PXR_NS::UsdGeomXform>()) << path;
    }
}

namespace {
// Every prim spec in @p layer.
std::vector<PXR_NS::SdfPath>
primSpecPaths(const PXR_NS::SdfLayerRefPtr& layer)
{
    std::vector<PXR_NS::SdfPath> paths;
    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&paths](const PXR_NS::SdfPath& path) {
        if (path.IsPrimPath() && !path.IsAbsoluteRootPath()) {
            paths.push_back(path);
        }
    });

    return paths;
}

bool
authorsXformOps(const PXR_NS::SdfPrimSpecHandle& spec)
{
    for (const PXR_NS::SdfAttributeSpecHandle& attribute : spec->GetAttributes()) {
        if (attribute->GetName().rfind("xformOp", 0) == 0) {
            return true;
        }
    }

    return false;
}

const char* const kNewMesh = "/set/chair/new";
} // anonymous namespace

TEST_F(GeoComponentRoundTripTest, EditSourcePrimsWithoutASceneWritesOnlyOvers)
{
    const NodePtr toGeo = chain("/set/chair");
    ASSERT_TRUE(toGeo != nullptr);
    const NodePtr lifted = translated(toGeo, PXR_NS::GfVec3d(0., 1., 0.));
    ASSERT_TRUE(lifted != nullptr);
    const NodePtr toUSD = toUsdAlone(lifted);
    ASSERT_TRUE(toUSD != nullptr);

    const ScenePayload result = evaluateScene(toUSD);
    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(bool(geo));
    const std::vector<PXR_NS::SdfPath> written = primSpecPaths(geo);
    for (const char* path : { "/set", "/set/chair", "/set/chair/seat", "/set/chair/seat/mesh" }) {
        EXPECT_TRUE(std::find(written.begin(), written.end(), PXR_NS::SdfPath(path)) != written.end()) << path;
    }
    for (const PXR_NS::SdfPath& path : written) {
        const PXR_NS::SdfPrimSpecHandle spec = geo->GetPrimAtPath(path);
        ASSERT_TRUE(bool(spec)) << path;
        EXPECT_EQ(PXR_NS::SdfSpecifierOver, spec->GetSpecifier()) << path;
        EXPECT_TRUE(spec->GetTypeName().IsEmpty()) << path;
        EXPECT_FALSE(authorsXformOps(spec)) << path;
    }
    const PXR_NS::SdfPrimSpecHandle mesh = geo->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat/mesh"));
    ASSERT_TRUE(bool(mesh));
    EXPECT_TRUE(mesh->GetAttributes().get(PXR_NS::UsdGeomTokens->points));
}

// GeoToUSD with no Scene input, given the chair lifted in its component space and merged with a
// sphere on an absolute path under the chair.
class GeoComponentNewGeometryTest
    : public GeoComponentRoundTripTest {
protected:
    NodePtr editedChairWithNewMesh(GeoDetailConstPtr* sphereDetail)
    {
        const NodePtr toGeo = chain("/set/chair");
        EXPECT_TRUE(toGeo != nullptr);
        const NodePtr lifted = toGeo ? translated(toGeo, PXR_NS::GfVec3d(0., 1., 0.)) : NodePtr();
        const NodePtr shape = add(PLUGINID_NATRON_GEOPRIMITIVE);
        if (!lifted || !shape) {
            return NodePtr();
        }
        if (KnobChoice* type = knob<KnobChoice>(shape, kGeoPrimitiveParamType)) {
            type->setValueFromID("sphere", 0);
        }
        const NodePtr sphere = wrangled(shape, std::string("s@path = \"") + kNewMesh + "\";");
        const NodePtr merge = sphere ? merged(lifted, sphere) : NodePtr();
        if (!merge) {
            return NodePtr();
        }
        *sphereDetail = evaluate(sphere);

        return toUsdAlone(merge);
    }
};

TEST_F(GeoComponentNewGeometryTest, NewGeometryUnderTheComponentIsWrittenAsIs)
{
    GeoDetailConstPtr sphereDetail;
    const NodePtr toUSD = editedChairWithNewMesh(&sphereDetail);
    ASSERT_TRUE(toUSD != nullptr);
    ASSERT_TRUE(sphereDetail != nullptr);
    std::vector<PXR_NS::GfVec3d> asIs;
    for (GeoIndex i = 0; i < sphereDetail->pointCount(); ++i) {
        const std::array<double, 3> p = pointAt(*sphereDetail, i);
        asIs.push_back(PXR_NS::GfVec3d(p[0], p[1], p[2]));
    }

    const ScenePayload result = evaluateScene(toUSD);
    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(bool(geo));
    const PXR_NS::SdfPrimSpecHandle spec = geo->GetPrimAtPath(PXR_NS::SdfPath(kNewMesh));
    ASSERT_TRUE(bool(spec));
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, spec->GetSpecifier());
    EXPECT_EQ(PXR_NS::TfToken("Mesh"), spec->GetTypeName());
    EXPECT_FALSE(authorsXformOps(spec));
    EXPECT_TRUE(spec->GetAttributes().get(PXR_NS::UsdGeomTokens->points));
    const PXR_NS::UsdStageRefPtr alone = PXR_NS::UsdStage::Open(geo);
    ASSERT_TRUE(alone);
    PXR_NS::VtVec3fArray stored;
    ASSERT_TRUE(PXR_NS::UsdGeomPointBased(alone->GetPrimAtPath(PXR_NS::SdfPath(kNewMesh))).GetPointsAttr().Get(&stored, PXR_NS::UsdTimeCode(1.)));
    std::vector<PXR_NS::GfVec3d> local;
    for (const PXR_NS::GfVec3f& p : stored) {
        local.push_back(PXR_NS::GfVec3d(p));
    }
    expectSamePointSet(asIs, local, 1e-5);

    for (const char* path : { "/set", "/set/chair" }) {
        const PXR_NS::SdfPrimSpecHandle ancestor = geo->GetPrimAtPath(PXR_NS::SdfPath(path));
        ASSERT_TRUE(bool(ancestor)) << path;
        EXPECT_EQ(PXR_NS::SdfSpecifierOver, ancestor->GetSpecifier()) << path;
        EXPECT_TRUE(ancestor->GetTypeName().IsEmpty()) << path;
        EXPECT_FALSE(authorsXformOps(ancestor)) << path;
    }
}

TEST_F(GeoComponentNewGeometryTest, TheLayerOverTheSceneHoldsTheEditAndTheNewGeometry)
{
    GeoDetailConstPtr sphereDetail;
    const NodePtr toUSD = editedChairWithNewMesh(&sphereDetail);
    ASSERT_TRUE(toUSD != nullptr);
    ASSERT_TRUE(sphereDetail != nullptr);

    const ScenePayload result = evaluateScene(toUSD);
    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(bool(geo));
    const PXR_NS::UsdStageRefPtr composed = composedOverScene(geo);
    ASSERT_TRUE(composed);

    const PXR_NS::GfMatrix4d rootWorld = worldOf("/set/chair");
    const PXR_NS::GfMatrix4d primToRoot = worldOf("/set/chair/seat/mesh") * rootWorld.GetInverse();
    std::vector<PXR_NS::GfVec3d> chair;
    for (const std::array<double, 3>& corner : kQuad) {
        chair.push_back(rootWorld.Transform(transformed(corner, primToRoot) + PXR_NS::GfVec3d(0., 1., 0.)));
    }
    const PXR_NS::UsdPrim mesh = composed->GetPrimAtPath(PXR_NS::SdfPath("/set/chair/seat/mesh"));
    ASSERT_TRUE(mesh.IsValid());
    EXPECT_TRUE(mesh.IsA<PXR_NS::UsdGeomMesh>());
    expectPointsNear(chair, worldPoints(composed, "/set/chair/seat/mesh", 1.), 1e-4);
    for (const char* path : { "/set", "/set/chair", "/set/chair/seat" }) {
        expectMatrixNear(worldOf(path), PXR_NS::UsdGeomXformable(composed->GetPrimAtPath(PXR_NS::SdfPath(path))).ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(1.)), 1e-9);
    }

    std::vector<PXR_NS::GfVec3d> sphere;
    for (GeoIndex i = 0; i < sphereDetail->pointCount(); ++i) {
        sphere.push_back(transformed(pointAt(*sphereDetail, i), rootWorld));
    }
    const PXR_NS::UsdPrim added = composed->GetPrimAtPath(PXR_NS::SdfPath(kNewMesh));
    ASSERT_TRUE(added.IsValid());
    EXPECT_TRUE(added.IsA<PXR_NS::UsdGeomMesh>());
    expectSamePointSet(sphere, worldPoints(composed, kNewMesh, 1.), 1e-4);
}

class GeoComponentMetricsTest
    : public GeoComponentRoundTripTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        GeoComponentRoundTripTest::SetUp();
        KnobChoice* upAxis = dynamic_cast<KnobChoice*>(getApp()->getProject()->getKnobByName("upAxis").get());
        ASSERT_TRUE(upAxis != NULL);
        upAxis->setValue(0);
    }

    virtual const char* sceneText() const OVERRIDE
    {
        return kZUpScene;
    }

    virtual double projectMetersPerUnit() const OVERRIDE
    {
        return 1.;
    }

    // chain() with the reader matching the project's up axis and units.
    NodePtr correctedChain(const std::string& pattern,
                           NodePtr* readerOut)
    {
        const NodePtr toGeo = chain(pattern, readerOut);
        if (toGeo && *readerOut) {
            setBool(*readerOut, kUSDReadParamMatchUpAxis, true);
            setBool(*readerOut, kUSDReadParamMatchUnits, true);
        }

        return toGeo;
    }

    // What the reader's corrections amount to: centimetres to metres, then Z up to Y up.
    static PXR_NS::GfMatrix4d correction()
    {
        return PXR_NS::GfMatrix4d(1.).SetScale(0.01) * PXR_NS::GfMatrix4d(1.).SetRotate(PXR_NS::GfRotation(PXR_NS::GfVec3d::XAxis(), -90.));
    }

    static PXR_NS::GfMatrix4d worldIn(const PXR_NS::UsdStageRefPtr& stage,
                                      const char* path,
                                      double time = 1.)
    {
        return PXR_NS::UsdGeomXformable(stage->GetPrimAtPath(PXR_NS::SdfPath(path))).ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(time));
    }
};

namespace {
const char* const kChair = "/Kitchen_set/props/chair";
const char* const kChairMesh = "/Kitchen_set/props/chair/mesh";
const char* const kChair2Mesh = "/Kitchen_set/props/chair2/mesh";
// The chair's mesh at frame 1 in the chair's frame, in the file's Z-up centimetres.
const PXR_NS::GfVec3d kComponentPoints[4] = { PXR_NS::GfVec3d(0., 0., 10.), PXR_NS::GfVec3d(10., 0., 10.), PXR_NS::GfVec3d(10., 0., 60.), PXR_NS::GfVec3d(0., 0., 60.) };
} // anonymous namespace

TEST_F(GeoComponentMetricsTest, TheComponentIsInTheFilesUpAxisAndUnitsAtTheOrigin)
{
    NodePtr reader;
    const NodePtr toGeo = correctedChain(kChair, &reader);
    ASSERT_TRUE(toGeo && reader);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(detail->pointCount(), GeoIndex(4));
    for (GeoIndex i = 0; i < 4; ++i) {
        expectNear(kComponentPoints[i], pointAt(*detail, i));
    }

    const ScenePayload source = evaluateScene(reader);
    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr corrected = stageOf(source, &lease);
    ASSERT_TRUE(corrected);
    const PXR_NS::GfMatrix4d xform = matrixAt(*detail, kGeoUsdXformAttr, 0);
    const PXR_NS::GfMatrix4d rootXform = matrixAt(*detail, kGeoUsdRootXformAttr, 0);
    expectMatrixNear(worldIn(corrected, kChairMesh), xform * rootXform, 1e-9);
    expectMatrixNear(worldIn(corrected, kChair), rootXform, 1e-9);
    expectMatrixNear(worldOf(kChair) * correction(), rootXform, 1e-9);
    expectMatrixNear(worldOf(kChairMesh) * worldOf(kChair).GetInverse(), xform, 1e-9);
}

TEST_F(GeoComponentMetricsTest, SeveralRootsAtAnAnimatedFrameAreInFileSpace)
{
    NodePtr reader;
    const NodePtr toGeo = correctedChain("/Kitchen_set/props/chair /Kitchen_set/props/chair2", &reader);
    ASSERT_TRUE(toGeo && reader);
    const double time = 10.;
    const GeoDetailConstPtr detail = evaluate(toGeo, time);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(detail->primitiveCount(), GeoIndex(2));

    const ScenePayload source = evaluateScene(reader, time);
    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr corrected = stageOf(source, &lease);
    ASSERT_TRUE(corrected);
    const PXR_NS::GfMatrix4d rootXform = worldIn(corrected, "/Kitchen_set/props", time);
    std::vector<PXR_NS::GfVec3d> expected;
    std::vector<PXR_NS::GfVec3d> inFile;
    for (GeoOffset primitive = 0; primitive < 2; ++primitive) {
        const std::string mesh = stringAt(*detail, kGeoUsdSourcePathAttr, primitive);
        EXPECT_TRUE((mesh == kChairMesh) || (mesh == kChair2Mesh)) << mesh;
        expectMatrixNear(worldIn(corrected, mesh.c_str(), time), matrixAt(*detail, kGeoUsdXformAttr, primitive) * matrixAt(*detail, kGeoUsdRootXformAttr, primitive), 1e-9);
        expectMatrixNear(rootXform, matrixAt(*detail, kGeoUsdRootXformAttr, primitive), 1e-9);
        const std::vector<PXR_NS::GfVec3d> world = worldPoints(corrected, mesh.c_str(), time);
        expected.insert(expected.end(), world.begin(), world.end());
        const std::vector<PXR_NS::GfVec3d> file = worldPoints(_stage, mesh.c_str(), time);
        inFile.insert(inFile.end(), file.begin(), file.end());
    }
    std::vector<PXR_NS::GfVec3d> component;
    std::vector<PXR_NS::GfVec3d> placed;
    for (GeoIndex i = 0; i < detail->pointCount(); ++i) {
        const std::array<double, 3> p = pointAt(*detail, i);
        component.push_back(PXR_NS::GfVec3d(p[0], p[1], p[2]));
        placed.push_back(rootXform.Transform(PXR_NS::GfVec3d(p[0], p[1], p[2])));
    }
    expectSamePointSet(expected, placed, 1e-5);
    // /Kitchen_set and /Kitchen_set/props carry no transform, so the component is the file's own world.
    expectSamePointSet(inFile, component, 1e-4);
}

TEST_F(GeoComponentMetricsTest, APackedReadIsInFileSpace)
{
    NodePtr reader;
    const NodePtr toGeo = correctedChain(kChair, &reader);
    ASSERT_TRUE(toGeo && reader);
    setBool(toGeo, kUSDToGeoParamUnpack, false);
    setChoice(toGeo, kUSDToGeoParamPivotLocation, (int)eUSDToGeoPivotLocationOrigin);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    ASSERT_EQ(detail->primitiveCount(), GeoIndex(1));

    const ScenePayload source = evaluateScene(reader);
    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr corrected = stageOf(source, &lease);
    ASSERT_TRUE(corrected);
    const PXR_NS::GfMatrix4d xform = matrixAt(*detail, kGeoUsdXformAttr, 0);
    expectMatrixNear(worldIn(corrected, kChairMesh) * worldIn(corrected, kChair).GetInverse(), xform, 1e-9);
    expectMatrixNear(worldIn(corrected, kChair), matrixAt(*detail, kGeoUsdRootXformAttr, 0), 1e-9);
    const GeoOffset pivot = detail->topology().vertexPoint(detail->topology().primitiveVertices(0).start);
    expectNear(PXR_NS::GfVec3d(0., 0., 10.), detail->pointPosition(pivot));
}

TEST_F(GeoComponentMetricsTest, AnUneditedRoundTripWritesNothing)
{
    NodePtr reader;
    const NodePtr toGeo = correctedChain("/Kitchen_set/props/chair /Kitchen_set/props/chair2", &reader);
    ASSERT_TRUE(toGeo && reader);
    const NodePtr toUSD = toUsd(toGeo, reader);
    ASSERT_TRUE(toUSD != nullptr);

    for (const double time : { 1., 10. }) {
        const ScenePayload source = evaluateScene(reader, time);
        const ScenePayload result = evaluateScene(toUSD, time);
        SceneQueryPool::Lease sourceLease;
        SceneQueryPool::Lease resultLease;
        const PXR_NS::UsdStageRefPtr before = stageOf(source, &sourceLease);
        const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
        ASSERT_TRUE(before && after);
        EXPECT_EQ(flattenedPrims(before), flattenedPrims(after)) << "frame " << time;

        const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
        ASSERT_TRUE(bool(geo)) << "frame " << time;
        for (const char* mesh : { kChairMesh, kChair2Mesh }) {
            if (const PXR_NS::SdfPrimSpecHandle spec = geo->GetPrimAtPath(PXR_NS::SdfPath(mesh))) {
                EXPECT_FALSE(spec->GetAttributes().get(PXR_NS::UsdGeomTokens->points)) << mesh << " frame " << time;
                EXPECT_FALSE(spec->GetAttributes().get(PXR_NS::UsdGeomTokens->extent)) << mesh << " frame " << time;
            }
        }
    }
}

TEST_F(GeoComponentMetricsTest, AnEditGoesBackExactly)
{
    NodePtr reader;
    const NodePtr toGeo = correctedChain(kChair, &reader);
    ASSERT_TRUE(toGeo && reader);
    // 10 cm up the file's Z axis.
    const PXR_NS::GfVec3d lift(0., 0., 10.);
    const NodePtr lifted = translated(toGeo, lift);
    ASSERT_TRUE(lifted != nullptr);
    const NodePtr toUSD = toUsd(lifted, reader);
    ASSERT_TRUE(toUSD != nullptr);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);

    const ScenePayload source = evaluateScene(reader);
    const ScenePayload result = evaluateScene(toUSD);
    SceneQueryPool::Lease sourceLease;
    SceneQueryPool::Lease resultLease;
    const PXR_NS::UsdStageRefPtr before = stageOf(source, &sourceLease);
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &resultLease);
    ASSERT_TRUE(before && after);

    // The chair turns about the file's Z axis, the project's Y axis, so the lift is 0.1 m up Y.
    const PXR_NS::GfMatrix4d rootXform = matrixAt(*detail, kGeoUsdRootXformAttr, 0);
    const std::vector<PXR_NS::GfVec3d> sourceWorld = worldPoints(before, kChairMesh, 1.);
    std::vector<PXR_NS::GfVec3d> expected;
    std::vector<PXR_NS::GfVec3d> raised;
    for (std::size_t i = 0; i < 4; ++i) {
        expected.push_back(rootXform.Transform(kComponentPoints[i] + lift));
        raised.push_back(sourceWorld[i] + PXR_NS::GfVec3d(0., 0.1, 0.));
    }
    expectPointsNear(expected, raised, 1e-6);
    expectSamePointSet(expected, worldPoints(after, kChairMesh, 1.), 1e-5);

    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(geo);
    const PXR_NS::SdfPrimSpecHandle spec = geo->GetPrimAtPath(PXR_NS::SdfPath(kChairMesh));
    ASSERT_TRUE(spec);
    EXPECT_TRUE(spec->GetAttributes().get(PXR_NS::UsdGeomTokens->points));
    PXR_NS::VtVec3fArray written;
    ASSERT_TRUE(PXR_NS::UsdGeomPointBased(after->GetPrimAtPath(PXR_NS::SdfPath(kChairMesh))).GetPointsAttr().Get(&written, PXR_NS::UsdTimeCode(1.)));
    std::vector<PXR_NS::GfVec3d> local;
    for (const PXR_NS::GfVec3f& p : written) {
        local.push_back(PXR_NS::GfVec3d(p));
    }
    const std::vector<PXR_NS::GfVec3d> raisedLocal = { PXR_NS::GfVec3d(0., 0., 10.), PXR_NS::GfVec3d(10., 0., 10.), PXR_NS::GfVec3d(10., 0., 60.), PXR_NS::GfVec3d(0., 0., 60.) };
    expectSamePointSet(raisedLocal, local, 1e-3);
}

TEST_F(GeoComponentMetricsTest, TheViewerDrawsTheComponentWhereItIs)
{
    NodePtr reader;
    const NodePtr toGeo = correctedChain(kChair, &reader);
    ASSERT_TRUE(toGeo && reader);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);

    GeoViewerLayer viewer("component-metrics-test");
    viewer.serve(detail);
    const GeoDetailConstPtr served = viewer.readDetail();
    ASSERT_TRUE(served != nullptr);
    // Storm draws the served detail from a scene index over the viewer's default conversion.
    const GeoSceneIndexRefPtr index = GeoSceneIndex::New();
    index->update(std::make_shared<GeoUsdConvert>(served, GeoUsdConvertOptions()));

    std::vector<PXR_NS::GfVec3d> drawn;
    std::vector<PXR_NS::SdfPath> pending { PXR_NS::SdfPath::AbsoluteRootPath() };
    while (!pending.empty()) {
        const PXR_NS::SdfPath path = pending.back();
        pending.pop_back();
        for (const PXR_NS::SdfPath& child : index->GetChildPrimPaths(path)) {
            pending.push_back(child);
            const PXR_NS::HdSceneIndexPrim prim = index->GetPrim(child);
            if (prim.primType != PXR_NS::HdPrimTypeTokens->mesh) {
                continue;
            }
            const PXR_NS::HdPrimvarSchema primvar = PXR_NS::HdPrimvarsSchema::GetFromParent(prim.dataSource).GetPrimvar(PXR_NS::HdPrimvarsSchemaTokens->points);
            const PXR_NS::HdSampledDataSourceHandle value = primvar.GetPrimvarValue();
            ASSERT_TRUE(value != nullptr) << child.GetString();
            const PXR_NS::VtValue points = value->GetValue(0.f);
            ASSERT_TRUE(points.IsHolding<PXR_NS::VtVec3fArray>()) << child.GetString();
            // The scene index flattens every ancestor transform into the prim's own.
            const PXR_NS::HdXformSchema xform = PXR_NS::HdXformSchema::GetFromParent(prim.dataSource);
            const PXR_NS::HdMatrixDataSourceHandle matrix = xform.GetMatrix();
            ASSERT_TRUE(matrix != nullptr) << child.GetString();
            const PXR_NS::HdBoolDataSourceHandle reset = xform.GetResetXformStack();
            ASSERT_TRUE(reset != nullptr) << child.GetString();
            EXPECT_TRUE(reset->GetTypedValue(0.f)) << child.GetString();
            const PXR_NS::GfMatrix4d world = matrix->GetTypedValue(0.f);
            for (const PXR_NS::GfVec3f& point : points.UncheckedGet<PXR_NS::VtVec3fArray>()) {
                drawn.push_back(world.Transform(PXR_NS::GfVec3d(point)));
            }
        }
    }
    expectSamePointSet(std::vector<PXR_NS::GfVec3d>(std::begin(kComponentPoints), std::end(kComponentPoints)), drawn, 1e-6);
}

namespace {
// Meshes storing their normals and st at different interpolations, so that one read puts them on
// vertices: Uniform comes first, its two faces' corners the detail's first eight vertices. Face's
// own tint varies per corner, while the others inherit the set's constant one.
const char* const kMixedInterpolationScene = "#usda 1.0\n"
                                             "(\n"
                                             "    metersPerUnit = 0.01\n"
                                             "    upAxis = \"Y\"\n"
                                             ")\n"
                                             "\n"
                                             "def Xform \"set\"\n"
                                             "{\n"
                                             "    color3f[] primvars:tint = [(0.25, 0.5, 0.75)] (\n"
                                             "        interpolation = \"constant\"\n"
                                             "    )\n"
                                             "\n"
                                             "    def Mesh \"uniform\"\n"
                                             "    {\n"
                                             "        int[] faceVertexCounts = [4, 4]\n"
                                             "        int[] faceVertexIndices = [0, 1, 4, 3, 1, 2, 5, 4]\n"
                                             "        point3f[] points = [(0, 0, 0), (1, 0, 0), (2, 0, 0), (0, 1, 0), (1, 1, 0), (2, 1, 0)]\n"
                                             "        normal3f[] normals = [(0, 0, 1), (0, 1, 0)] (\n"
                                             "            interpolation = \"uniform\"\n"
                                             "        )\n"
                                             "        texCoord2f[] primvars:st = [(0, 0), (1, 0)] (\n"
                                             "            interpolation = \"uniform\"\n"
                                             "        )\n"
                                             "        custom float[] weight = [1, 1, 1, 1, 1, 1]\n"
                                             "    }\n"
                                             "\n"
                                             "    def Mesh \"face\"\n"
                                             "    {\n"
                                             "        int[] faceVertexCounts = [4]\n"
                                             "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                             "        point3f[] points = [(0, 2, 0), (1, 2, 0), (1, 3, 0), (0, 3, 0)]\n"
                                             "        normal3f[] normals = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (-1, 0, 0)] (\n"
                                             "            interpolation = \"faceVarying\"\n"
                                             "        )\n"
                                             "        texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1)] (\n"
                                             "            interpolation = \"faceVarying\"\n"
                                             "        )\n"
                                             "        color3f[] primvars:tint = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (1, 1, 0)] (\n"
                                             "            interpolation = \"faceVarying\"\n"
                                             "        )\n"
                                             "    }\n"
                                             "\n"
                                             "    def Mesh \"soft\"\n"
                                             "    {\n"
                                             "        int[] faceVertexCounts = [4]\n"
                                             "        int[] faceVertexIndices = [1, 2, 3, 0]\n"
                                             "        point3f[] points = [(0, 4, 0), (1, 4, 0), (1, 5, 0), (0, 5, 0)]\n"
                                             "        normal3f[] normals = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (0, 0, -1)] (\n"
                                             "            interpolation = \"vertex\"\n"
                                             "        )\n"
                                             "        texCoord2f[] primvars:st = [(0, 0), (0.25, 0), (0.5, 0), (0.75, 0)] (\n"
                                             "            interpolation = \"vertex\"\n"
                                             "        )\n"
                                             "    }\n"
                                             "}\n";

const char* const kMixedMeshes[] = { "/set/uniform", "/set/face", "/set/soft" };

// Whether @p layer authors the property @p name on the prim at @p path.
bool
authors(const PXR_NS::SdfLayerRefPtr& layer,
        const char* path,
        const PXR_NS::TfToken& name)
{
    const PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(PXR_NS::SdfPath(path));

    return spec && spec->GetAttributes().get(name);
}
} // anonymous namespace

class GeoMixedInterpolationRoundTripTest
    : public GeoComponentRoundTripTest {
protected:
    virtual const char* sceneText() const OVERRIDE
    {
        return kMixedInterpolationScene;
    }

    // The three meshes read together, then @p snippet run over their vertices, then written over the set.
    NodePtr editedOverTheSet(const std::string& snippet)
    {
        NodePtr reader;
        const NodePtr toGeo = chain("/set/uniform /set/face /set/soft", &reader);
        if (!toGeo) {
            return NodePtr();
        }
        NodePtr geometry = toGeo;
        if (!snippet.empty()) {
            geometry = wrangled(toGeo, snippet);
            if (!geometry) {
                return NodePtr();
            }
            setChoice(geometry, kGeoWrangleParamRunOver, 2);
        }

        return toUsd(geometry, reader);
    }

    // The normals the stage composes on @p path, and their interpolation.
    static PXR_NS::VtVec3fArray normalsOf(const PXR_NS::UsdStageRefPtr& stage,
                                          const char* path,
                                          PXR_NS::TfToken* interpolation)
    {
        const PXR_NS::UsdGeomMesh mesh(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
        PXR_NS::VtVec3fArray normals;
        EXPECT_TRUE(mesh.GetNormalsAttr().Get(&normals, PXR_NS::UsdTimeCode(1.))) << path;
        *interpolation = mesh.GetNormalsInterpolation();

        return normals;
    }
};

TEST_F(GeoMixedInterpolationRoundTripTest, TheReadPutsNormalsAndStOnVertices)
{
    const NodePtr toGeo = chain("/set/uniform /set/face /set/soft");
    ASSERT_TRUE(toGeo != nullptr);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    for (const char* name : { "N", "uv" }) {
        EXPECT_TRUE(detail->findAttribute(eGeoAttribClassVertex, name) != nullptr) << name;
        EXPECT_TRUE(detail->findAttribute(eGeoAttribClassPoint, name) == nullptr) << name;
        EXPECT_TRUE(detail->findAttribute(eGeoAttribClassPrimitive, name) == nullptr) << name;
    }
}

TEST_F(GeoMixedInterpolationRoundTripTest, AnUneditedRoundTripAuthorsNoNormalsOrSt)
{
    const NodePtr toUSD = editedOverTheSet(std::string());
    ASSERT_TRUE(toUSD != nullptr);
    const ScenePayload result = evaluateScene(toUSD);
    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(bool(geo));
    for (const char* mesh : kMixedMeshes) {
        EXPECT_FALSE(authors(geo, mesh, PXR_NS::UsdGeomTokens->normals)) << mesh;
        EXPECT_FALSE(authors(geo, mesh, PXR_NS::TfToken("primvars:st"))) << mesh;
        EXPECT_FALSE(authors(geo, mesh, PXR_NS::UsdGeomTokens->points)) << mesh;
    }
}

TEST_F(GeoMixedInterpolationRoundTripTest, EditingOneCornerWritesThatMeshsNormalsPerCorner)
{
    const NodePtr toUSD = editedOverTheSet("if (@vtxnum == 0) { v@N = {1, 0, 0}; }");
    ASSERT_TRUE(toUSD != nullptr);
    const ScenePayload result = evaluateScene(toUSD);
    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(bool(geo));
    EXPECT_TRUE(authors(geo, "/set/uniform", PXR_NS::UsdGeomTokens->normals));
    EXPECT_FALSE(authors(geo, "/set/face", PXR_NS::UsdGeomTokens->normals));
    EXPECT_FALSE(authors(geo, "/set/soft", PXR_NS::UsdGeomTokens->normals));
    for (const char* mesh : kMixedMeshes) {
        EXPECT_FALSE(authors(geo, mesh, PXR_NS::TfToken("primvars:st"))) << mesh;
    }

    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &lease);
    ASSERT_TRUE(after);
    PXR_NS::TfToken interpolation;
    const PXR_NS::VtVec3fArray normals = normalsOf(after, "/set/uniform", &interpolation);
    EXPECT_EQ(interpolation, PXR_NS::UsdGeomTokens->faceVarying);
    ASSERT_EQ(normals.size(), std::size_t(8));
    EXPECT_EQ(normals[0], PXR_NS::GfVec3f(1.f, 0.f, 0.f));
    for (std::size_t i = 1; i < 4; ++i) {
        EXPECT_EQ(normals[i], PXR_NS::GfVec3f(0.f, 0.f, 1.f)) << "corner " << i;
    }
    for (std::size_t i = 4; i < 8; ++i) {
        EXPECT_EQ(normals[i], PXR_NS::GfVec3f(0.f, 1.f, 0.f)) << "corner " << i;
    }
    const PXR_NS::VtVec3fArray face = normalsOf(after, "/set/face", &interpolation);
    EXPECT_EQ(interpolation, PXR_NS::UsdGeomTokens->faceVarying);
    EXPECT_EQ(face.size(), std::size_t(4));
    const PXR_NS::VtVec3fArray soft = normalsOf(after, "/set/soft", &interpolation);
    EXPECT_EQ(interpolation, PXR_NS::UsdGeomTokens->vertex);
    EXPECT_EQ(soft.size(), std::size_t(4));
}

TEST_F(GeoMixedInterpolationRoundTripTest, EditingAFaceEvenlyWritesNormalsPerFace)
{
    const NodePtr toUSD = editedOverTheSet("if (@vtxnum < 4) { v@N = {1, 0, 0}; }");
    ASSERT_TRUE(toUSD != nullptr);
    const ScenePayload result = evaluateScene(toUSD);
    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(bool(geo));
    EXPECT_TRUE(authors(geo, "/set/uniform", PXR_NS::UsdGeomTokens->normals));
    EXPECT_FALSE(authors(geo, "/set/face", PXR_NS::UsdGeomTokens->normals));
    EXPECT_FALSE(authors(geo, "/set/soft", PXR_NS::UsdGeomTokens->normals));

    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &lease);
    ASSERT_TRUE(after);
    PXR_NS::TfToken interpolation;
    const PXR_NS::VtVec3fArray normals = normalsOf(after, "/set/uniform", &interpolation);
    EXPECT_EQ(interpolation, PXR_NS::UsdGeomTokens->uniform);
    ASSERT_EQ(normals.size(), std::size_t(2));
    EXPECT_EQ(normals[0], PXR_NS::GfVec3f(1.f, 0.f, 0.f));
    EXPECT_EQ(normals[1], PXR_NS::GfVec3f(0.f, 1.f, 0.f));
}

TEST_F(GeoMixedInterpolationRoundTripTest, AnInheritedConstantSpreadOverVerticesIsNotAuthored)
{
    NodePtr reader;
    const NodePtr toGeo = chain("/set/uniform /set/face /set/soft", &reader);
    ASSERT_TRUE(toGeo != nullptr);
    setBool(toGeo, kUSDToGeoParamImportInheritedPrimvars, true);
    const GeoDetailConstPtr detail = evaluate(toGeo);
    ASSERT_TRUE(detail != nullptr);
    EXPECT_TRUE(detail->findAttribute(eGeoAttribClassVertex, "tint") != nullptr);
    EXPECT_TRUE(detail->findAttribute(eGeoAttribClassDetail, "tint") == nullptr);

    const NodePtr toUSD = toUsd(toGeo, reader);
    ASSERT_TRUE(toUSD != nullptr);
    const ScenePayload result = evaluateScene(toUSD);
    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(bool(geo));
    for (const char* mesh : kMixedMeshes) {
        EXPECT_FALSE(authors(geo, mesh, PXR_NS::TfToken("primvars:tint"))) << mesh;
    }
}

TEST_F(GeoMixedInterpolationRoundTripTest, APrimvarReadFromOneMeshIsNotAuthoredOnTheOthers)
{
    const NodePtr toUSD = editedOverTheSet(std::string());
    ASSERT_TRUE(toUSD != nullptr);
    const ScenePayload result = evaluateScene(toUSD);
    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(bool(geo));
    for (const char* mesh : kMixedMeshes) {
        EXPECT_FALSE(authors(geo, mesh, PXR_NS::TfToken("primvars:tint"))) << mesh;
    }
}

TEST_F(GeoMixedInterpolationRoundTripTest, APrimvarSetToItsDefaultEverywhereIsAuthored)
{
    const NodePtr toUSD = editedOverTheSet("v@tint = {0, 0, 0};");
    ASSERT_TRUE(toUSD != nullptr);
    const ScenePayload result = evaluateScene(toUSD);
    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(bool(geo));
    for (const char* mesh : kMixedMeshes) {
        EXPECT_TRUE(authors(geo, mesh, PXR_NS::TfToken("primvars:tint"))) << mesh;
    }
}

TEST_F(GeoMixedInterpolationRoundTripTest, ACustomAttributeSetToItsDefaultOnItsOwnPrimIsAuthored)
{
    NodePtr reader;
    const NodePtr toGeo = chain("/set/uniform /set/face /set/soft", &reader);
    ASSERT_TRUE(toGeo != nullptr);
    KnobString* importAttributes = knob<KnobString>(toGeo, kUSDToGeoParamImportAttributes);
    ASSERT_TRUE(importAttributes != NULL);
    importAttributes->setValue("weight");
    const NodePtr wrangle = wrangled(toGeo, "f@weight = 2; if (@ptnum < 6) { f@weight = 0; }");
    ASSERT_TRUE(wrangle != nullptr);
    setChoice(wrangle, kGeoWrangleParamRunOver, 0);
    const NodePtr toUSD = toUsd(wrangle, reader);
    ASSERT_TRUE(toUSD != nullptr);
    KnobString* customAttributes = knob<KnobString>(toUSD, kGeoToUSDParamCustomAttributes);
    ASSERT_TRUE(customAttributes != NULL);
    customAttributes->setValue("weight");

    const ScenePayload result = evaluateScene(toUSD);
    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(bool(geo));
    EXPECT_TRUE(authors(geo, "/set/uniform", PXR_NS::TfToken("weight")));

    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &lease);
    ASSERT_TRUE(after);
    const PXR_NS::UsdAttribute attribute = after->GetPrimAtPath(PXR_NS::SdfPath("/set/uniform")).GetAttribute(PXR_NS::TfToken("weight"));
    PXR_NS::VtFloatArray weight;
    ASSERT_TRUE(attribute.Get(&weight, PXR_NS::UsdTimeCode(1.)));
    ASSERT_EQ(weight.size(), std::size_t(6));
    for (std::size_t i = 0; i < weight.size(); ++i) {
        EXPECT_EQ(weight[i], 0.f) << "point " << i;
    }
}

namespace {
// The tint the mesh at @p path composes, its own or inherited.
PXR_NS::VtVec3fArray
tintOf(const PXR_NS::UsdStageRefPtr& stage,
       const char* path)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
    EXPECT_TRUE(prim.IsValid()) << path;
    PXR_NS::VtVec3fArray tint;
    if (prim) {
        const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(prim).FindPrimvarWithInheritance(PXR_NS::TfToken("tint"));
        EXPECT_TRUE(primvar.ComputeFlattened(&tint, PXR_NS::UsdTimeCode(1.))) << path;
    }

    return tint;
}

// The normal of every face corner of the mesh at @p path, whatever interpolation it is stored at.
std::vector<PXR_NS::GfVec3f>
cornerNormalsOf(const PXR_NS::UsdStageRefPtr& stage,
                const char* path)
{
    const PXR_NS::UsdGeomMesh mesh(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
    EXPECT_TRUE(bool(mesh)) << path;
    PXR_NS::VtIntArray counts;
    PXR_NS::VtIntArray indices;
    PXR_NS::VtVec3fArray normals;
    mesh.GetFaceVertexCountsAttr().Get(&counts, PXR_NS::UsdTimeCode(1.));
    mesh.GetFaceVertexIndicesAttr().Get(&indices, PXR_NS::UsdTimeCode(1.));
    EXPECT_TRUE(mesh.GetNormalsAttr().Get(&normals, PXR_NS::UsdTimeCode(1.))) << path;
    const PXR_NS::TfToken interpolation = mesh.GetNormalsInterpolation();
    std::vector<PXR_NS::GfVec3f> out;
    std::size_t corner = 0;
    for (std::size_t face = 0; face < counts.size(); ++face) {
        for (int j = 0; j < counts[face]; ++j, ++corner) {
            std::size_t at = corner;
            if (interpolation == PXR_NS::UsdGeomTokens->uniform) {
                at = face;
            } else if ((interpolation == PXR_NS::UsdGeomTokens->vertex) || (interpolation == PXR_NS::UsdGeomTokens->varying)) {
                at = corner < indices.size() ? std::size_t(indices[corner]) : normals.size();
            } else if (interpolation == PXR_NS::UsdGeomTokens->constant) {
                at = 0;
            }
            out.push_back(at < normals.size() ? normals[at] : PXR_NS::GfVec3f(0.f));
        }
    }

    return out;
}

void
expectCornerNormalsNear(const std::vector<PXR_NS::GfVec3f>& expected,
                        const std::vector<PXR_NS::GfVec3f>& actual,
                        const char* path)
{
    ASSERT_EQ(expected.size(), actual.size()) << path;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        EXPECT_GT(actual[i].GetLength(), 0.5f) << path << " corner " << i;
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(expected[i][c], actual[i][c], 1e-5) << path << " corner " << i << " component " << c;
        }
    }
}

const char* const kMergedMeshes[] = { "/set/face", "/set/uniform" };
} // anonymous namespace

TEST_F(GeoMixedInterpolationRoundTripTest, MergingFaceVaryingAndUniformNormalsGoesBackUnedited)
{
    NodePtr reader;
    const NodePtr face = chain("/set/face", &reader);
    const NodePtr uniform = chain("/set/uniform");
    ASSERT_TRUE(face && uniform);
    const NodePtr merge = merged(face, uniform);
    ASSERT_TRUE(merge != nullptr);
    const GeoDetailConstPtr detail = evaluate(merge);
    ASSERT_TRUE(detail != nullptr);
    EXPECT_TRUE(detail->findAttribute(eGeoAttribClassVertex, "N") != nullptr);
    EXPECT_TRUE(detail->findAttribute(eGeoAttribClassPrimitive, "N") == nullptr);

    const NodePtr toUSD = toUsd(merge, reader);
    ASSERT_TRUE(toUSD != nullptr);
    const ScenePayload result = evaluateScene(toUSD);
    const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result);
    ASSERT_TRUE(bool(geo));
    for (const char* mesh : kMergedMeshes) {
        EXPECT_FALSE(authors(geo, mesh, PXR_NS::UsdGeomTokens->normals)) << mesh;
        EXPECT_FALSE(authors(geo, mesh, PXR_NS::TfToken("primvars:st"))) << mesh;
        EXPECT_FALSE(authors(geo, mesh, PXR_NS::UsdGeomTokens->points)) << mesh;
        EXPECT_FALSE(authors(geo, mesh, PXR_NS::TfToken("primvars:tint"))) << mesh;
    }

    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &lease);
    ASSERT_TRUE(after);
    for (const char* mesh : kMergedMeshes) {
        expectCornerNormalsNear(cornerNormalsOf(_stage, mesh), cornerNormalsOf(after, mesh), mesh);
        EXPECT_EQ(tintOf(_stage, mesh), tintOf(after, mesh)) << mesh;
    }
}

TEST_F(GeoMixedInterpolationRoundTripTest, MergingFaceVaryingAndUniformNormalsCreatesPrimsWithTheirOwnNormals)
{
    const NodePtr face = chain("/set/face");
    const NodePtr uniform = chain("/set/uniform");
    ASSERT_TRUE(face && uniform);
    const NodePtr merge = merged(face, uniform);
    ASSERT_TRUE(merge != nullptr);
    const NodePtr toUSD = toUsdAlone(merge);
    ASSERT_TRUE(toUSD != nullptr);
    setChoice(toUSD, kGeoToUSDParamMode, 1);

    const ScenePayload result = evaluateScene(toUSD);
    SceneQueryPool::Lease lease;
    const PXR_NS::UsdStageRefPtr after = stageOf(result, &lease);
    ASSERT_TRUE(after);
    for (const char* mesh : kMergedMeshes) {
        const PXR_NS::UsdPrim prim = after->GetPrimAtPath(PXR_NS::SdfPath(mesh));
        ASSERT_TRUE(prim.IsValid()) << mesh;
        EXPECT_TRUE(prim.IsA<PXR_NS::UsdGeomMesh>()) << mesh;
        expectCornerNormalsNear(cornerNormalsOf(_stage, mesh), cornerNormalsOf(after, mesh), mesh);
    }
}
