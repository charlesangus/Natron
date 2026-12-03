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
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Geometry/USDToGeo.h"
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
    NodePtr chain(const std::string& pattern)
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

        return toGeo;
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
