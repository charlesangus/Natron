// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <array>
#include <cstddef>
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
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Geometry/USDToGeo.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// Two chairs in a rotated set, each a translated and rotated Xform holding a non-uniformly scaled
// seat, which holds a translated unit quad. The first chair's seat scale is animated.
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
        metersPerUnit->setValue(0.01);
        _scenePath = _dir.path().toStdString() + "/set.usda";
        QFile f(QString::fromStdString(_scenePath));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(kSetScene);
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

        if (const PXR_NS::SdfLayerRefPtr geo = geometryLayer(result)) {
            for (const char* mesh : { "/set/chair/seat/mesh", "/set/chair2/seat/mesh" }) {
                if (const PXR_NS::SdfPrimSpecHandle spec = geo->GetPrimAtPath(PXR_NS::SdfPath(mesh))) {
                    EXPECT_FALSE(spec->GetAttributes().get(PXR_NS::UsdGeomTokens->points)) << mesh << " frame " << time;
                    EXPECT_FALSE(spec->GetAttributes().get(PXR_NS::UsdGeomTokens->extent)) << mesh << " frame " << time;
                }
            }
        }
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
