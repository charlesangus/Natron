// ***** BEGIN LICENSE BLOCK *****
// This file is part of Natron <https://natrongithub.github.io/>,
// (C) 2018-2023 The Natron developers
// (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
//
// Natron is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 3 of the License, or
// (at your option) any later version.
//
// Natron is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-3.0.html>

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "Global/Macros.h"

#include <climits>
#include <cmath>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoDelete.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoScatter.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Geometry/USDToGeo.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDGeoModify.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Plugin.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

// /World is translated by (0, 0, 2) and holds the quads /World/a, bound to /Looks/M, and
// /World/b, three units along X.
const char* const kScene = "#usda 1.0\n"
                           "\n"
                           "def Xform \"World\"\n"
                           "{\n"
                           "    double3 xformOp:translate = (0, 0, 2)\n"
                           "    uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                           "\n"
                           "    def Mesh \"a\" (\n"
                           "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                           "    )\n"
                           "    {\n"
                           "        rel material:binding = </Looks/M>\n"
                           "        int[] faceVertexCounts = [4]\n"
                           "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                           "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                           "    }\n"
                           "\n"
                           "    def Mesh \"b\"\n"
                           "    {\n"
                           "        int[] faceVertexCounts = [4]\n"
                           "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                           "        point3f[] points = [(3, 0, 0), (4, 0, 0), (4, 1, 0), (3, 1, 0)]\n"
                           "    }\n"
                           "}\n"
                           "\n"
                           "def Scope \"Looks\"\n"
                           "{\n"
                           "    def Material \"M\"\n"
                           "    {\n"
                           "    }\n"
                           "}\n";

// The instance /World/inst, translated by (0, 0, 2), of a prototype holding the quad m,
// translated by (0, 1, 0).
const char* const kInstancedScene = "#usda 1.0\n"
                                    "\n"
                                    "class Xform \"Proto\"\n"
                                    "{\n"
                                    "    def Mesh \"m\"\n"
                                    "    {\n"
                                    "        double3 xformOp:translate = (0, 1, 0)\n"
                                    "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                    "        int[] faceVertexCounts = [4]\n"
                                    "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                    "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                    "    }\n"
                                    "}\n"
                                    "\n"
                                    "def Xform \"World\"\n"
                                    "{\n"
                                    "    def Xform \"inst\" (\n"
                                    "        instanceable = true\n"
                                    "        references = </Proto>\n"
                                    "    )\n"
                                    "    {\n"
                                    "        double3 xformOp:translate = (0, 0, 2)\n"
                                    "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                    "    }\n"
                                    "}\n";

// The instance /World/inst, translated by (0, 0, 2), of a prototype holding the instance inner,
// translated by (0, 0, 1), of a prototype holding the quad m.
const char* const kNestedInstancedScene = "#usda 1.0\n"
                                          "\n"
                                          "class Xform \"InnerProto\"\n"
                                          "{\n"
                                          "    def Mesh \"m\"\n"
                                          "    {\n"
                                          "        int[] faceVertexCounts = [4]\n"
                                          "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                          "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                          "    }\n"
                                          "}\n"
                                          "\n"
                                          "class Xform \"Proto\"\n"
                                          "{\n"
                                          "    def Xform \"inner\" (\n"
                                          "        instanceable = true\n"
                                          "        references = </InnerProto>\n"
                                          "    )\n"
                                          "    {\n"
                                          "        double3 xformOp:translate = (0, 0, 1)\n"
                                          "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                          "    }\n"
                                          "}\n"
                                          "\n"
                                          "def Xform \"World\"\n"
                                          "{\n"
                                          "    def Xform \"inst\" (\n"
                                          "        instanceable = true\n"
                                          "        references = </Proto>\n"
                                          "    )\n"
                                          "    {\n"
                                          "        double3 xformOp:translate = (0, 0, 2)\n"
                                          "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                          "    }\n"
                                          "}\n";

// The instance /World/inst, translated by (0, 0, 2), of a prototype holding the quads m and n.
const char* const kTwoProxyInstancedScene = "#usda 1.0\n"
                                            "\n"
                                            "class Xform \"Proto\"\n"
                                            "{\n"
                                            "    def Mesh \"m\"\n"
                                            "    {\n"
                                            "        int[] faceVertexCounts = [4]\n"
                                            "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                            "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                            "    }\n"
                                            "\n"
                                            "    def Mesh \"n\"\n"
                                            "    {\n"
                                            "        int[] faceVertexCounts = [4]\n"
                                            "        int[] faceVertexIndices = [0, 1, 2, 3]\n"
                                            "        point3f[] points = [(3, 0, 0), (4, 0, 0), (4, 1, 0), (3, 1, 0)]\n"
                                            "    }\n"
                                            "}\n"
                                            "\n"
                                            "def Xform \"World\"\n"
                                            "{\n"
                                            "    def Xform \"inst\" (\n"
                                            "        instanceable = true\n"
                                            "        references = </Proto>\n"
                                            "    )\n"
                                            "    {\n"
                                            "        double3 xformOp:translate = (0, 0, 2)\n"
                                            "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
                                            "    }\n"
                                            "}\n";

// /World holds the meshes a and b, two quads each, with the constant primvar foo holding 1 on a
// and 2 on b.
const char* const kConstantPrimvarScene = "#usda 1.0\n"
                                          "\n"
                                          "def Xform \"World\"\n"
                                          "{\n"
                                          "    def Mesh \"a\"\n"
                                          "    {\n"
                                          "        int[] faceVertexCounts = [4, 4]\n"
                                          "        int[] faceVertexIndices = [0, 1, 2, 3, 1, 4, 5, 2]\n"
                                          "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0), (2, 0, 0), (2, 1, 0)]\n"
                                          "        float[] primvars:foo = [1] (\n"
                                          "            interpolation = \"constant\"\n"
                                          "        )\n"
                                          "    }\n"
                                          "\n"
                                          "    def Mesh \"b\"\n"
                                          "    {\n"
                                          "        int[] faceVertexCounts = [4, 4]\n"
                                          "        int[] faceVertexIndices = [0, 1, 2, 3, 1, 4, 5, 2]\n"
                                          "        point3f[] points = [(4, 0, 0), (5, 0, 0), (5, 1, 0), (4, 1, 0), (6, 0, 0), (6, 1, 0)]\n"
                                          "        float[] primvars:foo = [2] (\n"
                                          "            interpolation = \"constant\"\n"
                                          "        )\n"
                                          "    }\n"
                                          "}\n";

// The points of @p path in world space, empty when it is no point-based prim.
std::vector<PXR_NS::GfVec3d>
worldPoints(const PXR_NS::UsdStageRefPtr& stage,
            const char* path)
{
    std::vector<PXR_NS::GfVec3d> out;
    const PXR_NS::UsdGeomPointBased prim(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));
    if (!prim) {
        return out;
    }
    PXR_NS::VtVec3fArray points;
    prim.GetPointsAttr().Get(&points);
    PXR_NS::UsdGeomXformCache cache;
    const PXR_NS::GfMatrix4d world = cache.GetLocalToWorldTransform(prim.GetPrim());
    for (const PXR_NS::GfVec3f& p : points) {
        out.push_back(world.Transform(PXR_NS::GfVec3d(p)));
    }

    return out;
}

void
expectSamePoints(const std::vector<PXR_NS::GfVec3d>& expected,
                 const std::vector<PXR_NS::GfVec3d>& actual,
                 const PXR_NS::GfVec3d& offset)
{
    ASSERT_EQ(expected.size(), actual.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(expected[i][c] + offset[c], actual[i][c], 1e-5) << "point " << i << " component " << c;
        }
    }
}

PXR_NS::GfVec3d
worldTranslate(const PXR_NS::UsdStageRefPtr& stage)
{
    PXR_NS::GfVec3d translate(0.);
    stage->GetPrimAtPath(PXR_NS::SdfPath("/World")).GetAttribute(PXR_NS::TfToken("xformOp:translate")).Get(&translate);

    return translate;
}

PXR_NS::GfVec3d
worldTranslation(const PXR_NS::UsdStageRefPtr& stage,
                 const char* path)
{
    PXR_NS::UsdGeomXformCache cache;

    return cache.GetLocalToWorldTransform(stage->GetPrimAtPath(PXR_NS::SdfPath(path))).ExtractTranslation();
}

PXR_NS::VtVec3fArray
localPoints(const PXR_NS::UsdStageRefPtr& stage,
            const char* path)
{
    PXR_NS::VtVec3fArray points;
    PXR_NS::UsdGeomPointBased(stage->GetPrimAtPath(PXR_NS::SdfPath(path))).GetPointsAttr().Get(&points);

    return points;
}

void
expectNear(const PXR_NS::GfVec3d& expected,
           const PXR_NS::GfVec3d& actual)
{
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(expected[c], actual[c], 1e-5) << "component " << c;
    }
}

std::string
boundMaterial(const PXR_NS::UsdStageRefPtr& stage,
              const char* path)
{
    const PXR_NS::UsdShadeMaterialBindingAPI binding(stage->GetPrimAtPath(PXR_NS::SdfPath(path)));

    return binding.GetDirectBinding().GetMaterialPath().GetString();
}

bool
isActive(const PXR_NS::UsdStageRefPtr& stage,
         const char* path)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));

    return prim && prim.IsActive();
}

class USDGeoModifyTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        _leases.clear();
        for (NodePtr& node : _nodes) {
            if (node) {
                node->destroyNode(false, false);
            }
        }
        _nodes.clear();
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node)) << pluginID;
        if (node) {
            _nodes.push_back(node);
        }

        return node;
    }

    template <typename K>
    static K* knob(const NodePtr& node,
                   const char* name)
    {
        K* k = dynamic_cast<K*>(node->getKnobByName(name).get());

        EXPECT_TRUE(k != NULL) << name;

        return k;
    }

    NodePtr reader(const char* scene)
    {
        const std::string path = _dir.path().toStdString() + "/modify.usda";
        {
            QFile f(QString::fromStdString(path));
            EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(scene);
        }
        const NodePtr node = make(PLUGINID_NATRON_USDREAD);
        if (node) {
            KnobFile* file = knob<KnobFile>(node, kUSDReadParamFile);
            if (file) {
                file->setValue(path);
            }
        }

        return node;
    }

    // A USDGeoModify on @p scene editing the prims @p pattern selects.
    void build(const char* scene = kScene,
               const char* pattern = "/World/*")
    {
        _reader = reader(scene);
        _modify = make(PLUGINID_NATRON_USDGEOMODIFY);
        ASSERT_TRUE(_reader != nullptr);
        ASSERT_TRUE(_modify != nullptr);
        KnobString* primitives = knob<KnobString>(_modify, kUSDGeoModifyParamPrimitives);
        ASSERT_TRUE(primitives != NULL);
        primitives->setValue(std::string(pattern));
        connectNodes(_reader, _modify, 0, true);
    }

    NodeCollectionPtr inside() const
    {
        return std::dynamic_pointer_cast<NodeCollection>(_modify->getEffectInstance());
    }

    NodePtr inner(const char* name) const
    {
        const NodeCollectionPtr collection = inside();

        return collection ? collection->getNodeByName(name) : NodePtr();
    }

    NodePtr createInside(const char* pluginID)
    {
        const NodeCollectionPtr collection = inside();
        if (!collection) {
            return NodePtr();
        }
        CreateNodeArgs args(pluginID, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        NodePtr node = getApp()->createNode(args);
        EXPECT_TRUE(bool(node)) << pluginID;

        return node;
    }

    // Puts @p node between the Input and Output nodes inside.
    void insertInside(const NodePtr& node)
    {
        const NodePtr input = inner(kUSDGeoModifyInputNodeName);
        const NodePtr output = inner(kUSDGeoModifyOutputNodeName);
        ASSERT_TRUE(input != nullptr);
        ASSERT_TRUE(output != nullptr);
        ASSERT_TRUE(node != nullptr);
        ASSERT_TRUE(node->connectInput(input, 0));
        output->disconnectInput(kGeoToUSDInputGeometry);
        ASSERT_TRUE(output->connectInput(node, kGeoToUSDInputGeometry));
    }

    PXR_NS::UsdStageRefPtr stageOf(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return stageOfPayload(payload);
    }

    PXR_NS::UsdStageRefPtr stageOfPayload(const ScenePayload& payload)
    {
        std::string error;
        _leases.push_back(SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error));
        EXPECT_TRUE(_leases.back().isValid()) << error;

        return _leases.back().getStage();
    }

    GeoDetailConstPtr geometryOf(const NodePtr& node)
    {
        GeoDetailConstPtr detail;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(1., ViewIdx(0)), &detail, &error))
            << error;

        return detail;
    }

    // What a viewer shows viewing @p node inside the group: true when it found the group and the
    // stage to show the geometry over.
    bool viewerContextOf(const NodePtr& node,
                         GeoDetailConstPtr* detail,
                         GeoViewerContext* context)
    {
        *detail = geometryOf(node);
        const std::shared_ptr<USDGeoModify> host = USDGeoModify::enclosing(node);
        EXPECT_TRUE(host.get() == dynamic_cast<USDGeoModify*>(_modify->getEffectInstance().get()));
        if (!host) {
            return false;
        }
        std::string error;
        RenderCancellation cancel([]() { return false; });
        const EffectInstance::RenderRoIRetCode code = host->evaluateViewerContext(*detail, 1., ViewIdx(0), SceneEvaluationContext(), cancel, context, &error);
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, code) << error;

        return (code == EffectInstance::eRenderRoIRetCodeOk) && bool(context->options);
    }

    QString message(int* type) const
    {
        QString text;
        _modify->getPersistentMessage(&text, type, false);

        return text;
    }

    NodePtr _reader;
    NodePtr _modify;

private:
    QTemporaryDir _dir;
    std::vector<NodePtr> _nodes;
    std::vector<SceneQueryPool::Lease> _leases;
};

TEST_F(USDGeoModifyTest, TheFixedGraphIsBuiltAndTheControlsAreLinkedToIt)
{
    build();
    const NodePtr input = inner(kUSDGeoModifyInputNodeName);
    const NodePtr output = inner(kUSDGeoModifyOutputNodeName);
    ASSERT_TRUE(input != nullptr);
    ASSERT_TRUE(output != nullptr);
    EXPECT_EQ(PLUGINID_NATRON_USDTOGEO, input->getPluginID());
    EXPECT_EQ(PLUGINID_NATRON_GEOTOUSD, output->getPluginID());
    EXPECT_EQ(std::string("/World/*"), knob<KnobString>(input, kUSDToGeoParamPrimPattern)->getValue());
    EXPECT_EQ(1, knob<KnobChoice>(output, kGeoToUSDParamOtherPrimitives)->getValue());
    EXPECT_TRUE(knob<KnobBool>(output, kGeoToUSDParamAdjustTransformsForInputHierarchy)->getValue());
    EXPECT_TRUE(knob<KnobBool>(output, kGeoToUSDParamEditInPlace)->getValue());
    EXPECT_TRUE(knob<KnobBool>(input, kUSDToGeoParamApplyInverseUsdTransform)->getValue());
    EXPECT_FALSE(output->getKnobByName(kGeoToUSDParamOtherPrimitives)->isEnabled(0));
    EXPECT_FALSE(output->getKnobByName(kGeoToUSDParamAdjustTransformsForInputHierarchy)->isEnabled(0));
    EXPECT_FALSE(output->getKnobByName(kGeoToUSDParamLoadAsReference)->isEnabled(0));

    knob<KnobBool>(_modify, kUSDGeoModifyParamDeactivateRemovedPrimitives)->setValue(false);
    EXPECT_FALSE(knob<KnobBool>(output, kGeoToUSDParamDeactivateRemovedPrimitives)->getValue());
    EXPECT_EQ((int)eUSDToGeoPromoteConstantsPrimitiveIfDifferent, knob<KnobChoice>(_modify, kUSDGeoModifyParamPromoteConstants)->getValue());
    knob<KnobChoice>(_modify, kUSDGeoModifyParamPromoteConstants)->setValue((int)eUSDToGeoPromoteConstantsPoint);
    EXPECT_EQ((int)eUSDToGeoPromoteConstantsPoint, knob<KnobChoice>(input, kUSDToGeoParamPromoteConstants)->getValue());
    knob<KnobDouble>(_modify, kUSDGeoModifyParamImportFrame)->setValue(7.);
    EXPECT_EQ(7., knob<KnobDouble>(input, kUSDToGeoParamImportFrame)->getValue());
    EXPECT_EQ("/" + _modify->getScriptName_mt_safe(), knob<KnobString>(output, kGeoToUSDParamPathPrefix)->getValue());
}

TEST_F(USDGeoModifyTest, WithNothingInsideTheSceneIsUnchanged)
{
    build();
    const PXR_NS::UsdStageRefPtr input = stageOf(_reader);
    const PXR_NS::UsdStageRefPtr output = stageOf(_modify);
    ASSERT_TRUE(input && output);
    for (const char* path : { "/World/a", "/World/b" }) {
        SCOPED_TRACE(path);
        expectSamePoints(worldPoints(input, path), worldPoints(output, path), PXR_NS::GfVec3d(0.));
        EXPECT_TRUE(isActive(output, path));
    }
    EXPECT_EQ(worldTranslate(input), worldTranslate(output));
    EXPECT_EQ("/Looks/M", boundMaterial(output, "/World/a"));
}

TEST_F(USDGeoModifyTest, UnpackedTheRoundTripKeepsThePoints)
{
    build();
    knob<KnobBool>(_modify, kUSDGeoModifyParamUnpackToPolygons)->setValue(true);
    const PXR_NS::UsdStageRefPtr input = stageOf(_reader);
    const PXR_NS::UsdStageRefPtr output = stageOf(_modify);
    ASSERT_TRUE(input && output);
    for (const char* path : { "/World/a", "/World/b" }) {
        SCOPED_TRACE(path);
        expectSamePoints(worldPoints(input, path), worldPoints(output, path), PXR_NS::GfVec3d(0.));
    }
}

TEST_F(USDGeoModifyTest, ATransformInsideMovesThePointsAndKeepsTheParentAndBinding)
{
    build();
    knob<KnobBool>(_modify, kUSDGeoModifyParamUnpackToPolygons)->setValue(true);
    const NodePtr transform = createInside(PLUGINID_NATRON_GEOTRANSFORM);
    insertInside(transform);
    KnobDouble* translate = knob<KnobDouble>(transform, kGeoTransformParamTranslate);
    ASSERT_TRUE(translate != NULL);
    translate->setValue(1., ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr input = stageOf(_reader);
    const PXR_NS::UsdStageRefPtr output = stageOf(_modify);
    ASSERT_TRUE(input && output);
    expectSamePoints(worldPoints(input, "/World/a"), worldPoints(output, "/World/a"), PXR_NS::GfVec3d(1., 0., 0.));
    EXPECT_EQ(PXR_NS::GfVec3d(0., 0., 2.), worldTranslate(output));
    EXPECT_EQ("/Looks/M", boundMaterial(output, "/World/a"));
    EXPECT_EQ(PXR_NS::TfToken("Mesh"), output->GetPrimAtPath(PXR_NS::SdfPath("/World/a")).GetTypeName());
}

TEST_F(USDGeoModifyTest, DeletedGeometryDeactivatesItsPrimUnlessTurnedOff)
{
    build();
    const NodePtr remove = createInside(PLUGINID_NATRON_GEODELETE);
    insertInside(remove);
    knob<KnobString>(remove, kGeoDeleteParamGroup)->setValue(std::string("1"));
    knob<KnobChoice>(remove, kGeoDeleteParamGroupType)->setValueFromID("primitives", 0);

    PXR_NS::UsdStageRefPtr output = stageOf(_modify);
    ASSERT_TRUE(output);
    EXPECT_TRUE(isActive(output, "/World/a"));
    EXPECT_FALSE(isActive(output, "/World/b"));
    int type = 0;
    EXPECT_TRUE(message(&type).contains(QString::fromUtf8("/World/b"))) << message(&type).toStdString();

    knob<KnobBool>(_modify, kUSDGeoModifyParamDeactivateRemovedPrimitives)->setValue(false);
    output = stageOf(_modify);
    ASSERT_TRUE(output);
    EXPECT_TRUE(isActive(output, "/World/a"));
    EXPECT_TRUE(isActive(output, "/World/b"));
}

TEST_F(USDGeoModifyTest, DeletingEverythingWithTheToggleOffLeavesTheSceneAsItIs)
{
    build();
    knob<KnobBool>(_modify, kUSDGeoModifyParamDeactivateRemovedPrimitives)->setValue(false);
    const NodePtr remove = createInside(PLUGINID_NATRON_GEODELETE);
    insertInside(remove);
    knob<KnobString>(remove, kGeoDeleteParamGroup)->setValue(std::string("*"));
    knob<KnobChoice>(remove, kGeoDeleteParamGroupType)->setValueFromID("primitives", 0);

    const PXR_NS::UsdStageRefPtr input = stageOf(_reader);
    const PXR_NS::UsdStageRefPtr output = stageOf(_modify);
    ASSERT_TRUE(input && output);
    for (const char* path : { "/World/a", "/World/b" }) {
        SCOPED_TRACE(path);
        EXPECT_TRUE(isActive(output, path));
        expectSamePoints(worldPoints(input, path), worldPoints(output, path), PXR_NS::GfVec3d(0.));
    }
}

TEST_F(USDGeoModifyTest, ScatteredPointsLandBesideTheirSourcePrim)
{
    build();
    knob<KnobBool>(_modify, kUSDGeoModifyParamUnpackToPolygons)->setValue(true);
    const NodePtr scatter = createInside(PLUGINID_NATRON_GEOSCATTER);
    insertInside(scatter);
    KnobInt* count = knob<KnobInt>(scatter, kGeoScatterParamCount);
    ASSERT_TRUE(count != NULL);
    count->setValue(200);

    const PXR_NS::UsdStageRefPtr output = stageOf(_modify);
    ASSERT_TRUE(output);
    const PXR_NS::UsdPrim points = output->GetPrimAtPath(PXR_NS::SdfPath("/World/points_0"));
    ASSERT_TRUE(points.IsValid());
    EXPECT_EQ(PXR_NS::TfToken("Points"), points.GetTypeName());
    EXPECT_EQ(PXR_NS::SdfPath("/World"), points.GetParent().GetPath());
    EXPECT_FALSE(isActive(output, "/World/a"));
}

TEST_F(USDGeoModifyTest, GeometryWithNoSourceGoesUnderThePathPrefix)
{
    build();
    const NodePtr grid = createInside(PLUGINID_NATRON_GEOPRIMITIVE);
    const NodePtr output = inner(kUSDGeoModifyOutputNodeName);
    ASSERT_TRUE(grid != nullptr);
    ASSERT_TRUE(output != nullptr);
    knob<KnobChoice>(grid, kGeoPrimitiveParamType)->setValueFromID("grid", 0);
    output->disconnectInput(kGeoToUSDInputGeometry);
    ASSERT_TRUE(output->connectInput(grid, kGeoToUSDInputGeometry));

    const PXR_NS::UsdStageRefPtr stage = stageOf(_modify);
    ASSERT_TRUE(stage);
    const std::string prefix = "/" + _modify->getScriptName_mt_safe();
    const PXR_NS::UsdPrim mesh = stage->GetPrimAtPath(PXR_NS::SdfPath(prefix + "/mesh_0"));
    ASSERT_TRUE(mesh.IsValid());
    EXPECT_EQ(PXR_NS::TfToken("Mesh"), mesh.GetTypeName());
    EXPECT_FALSE(isActive(stage, "/World/a"));
    EXPECT_FALSE(isActive(stage, "/World/b"));
}

TEST_F(USDGeoModifyTest, APatternMatchingNothingLeavesTheSceneAndSaysSo)
{
    build();
    knob<KnobString>(_modify, kUSDGeoModifyParamPrimitives)->setValue(std::string("/Nothing"));

    const PXR_NS::UsdStageRefPtr input = stageOf(_reader);
    const PXR_NS::UsdStageRefPtr output = stageOf(_modify);
    ASSERT_TRUE(input && output);
    expectSamePoints(worldPoints(input, "/World/a"), worldPoints(output, "/World/a"), PXR_NS::GfVec3d(0.));
    int type = 0;
    const QString text = message(&type);
    EXPECT_EQ((int)eMessageTypeWarning, type) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromUtf8("No prims matched"))) << text.toStdString();
}

TEST_F(USDGeoModifyTest, AViewerInsideShowsTheEditInPlaceOfThePrimsItCameFrom)
{
    build();
    knob<KnobBool>(_modify, kUSDGeoModifyParamUnpackToPolygons)->setValue(true);
    const NodePtr transform = createInside(PLUGINID_NATRON_GEOTRANSFORM);
    insertInside(transform);
    knob<KnobDouble>(transform, kGeoTransformParamTranslate)->setValue(1., ViewSpec::all(), 0);

    GeoDetailConstPtr detail;
    GeoViewerContext context;
    ASSERT_TRUE(viewerContextOf(transform, &detail, &context));
    EXPECT_TRUE(context.options->editInPlace);
    EXPECT_EQ(eGeoUsdOtherOverlay, context.options->otherPrimitives);
    EXPECT_TRUE(context.options->adjustTransformsForInputHierarchy);
    EXPECT_TRUE(context.deactivated.empty());

    GeoViewerLayer viewer("test");
    ScenePayload payload;
    std::string error;
    ASSERT_TRUE(viewer.serveFrame(detail, 1, false, &payload, &error, NodeWPtr(), 0, &context)) << error;
    viewer.showFrame(1);
    EXPECT_TRUE(GeoViewerLayer::composesOverScene(viewer.getIdentifier()));

    const PXR_NS::UsdStageRefPtr input = stageOf(_reader);
    const PXR_NS::UsdStageRefPtr shown = stageOfPayload(payload);
    ASSERT_TRUE(input && shown);
    expectSamePoints(worldPoints(input, "/World/a"), worldPoints(shown, "/World/a"), PXR_NS::GfVec3d(1., 0., 0.));
    expectSamePoints(worldPoints(input, "/World/b"), worldPoints(shown, "/World/b"), PXR_NS::GfVec3d(1., 0., 0.));
    EXPECT_EQ(PXR_NS::GfVec3d(0., 0., 2.), worldTranslate(shown));
    EXPECT_TRUE(shown->GetPrimAtPath(PXR_NS::SdfPath("/Looks/M")).IsValid());
    std::vector<std::string> meshes;
    for (const PXR_NS::UsdPrim& prim : shown->Traverse()) {
        if (prim.GetTypeName() == PXR_NS::TfToken("Mesh")) {
            meshes.push_back(prim.GetPath().GetString());
        }
    }
    EXPECT_EQ((std::vector<std::string> { "/World/a", "/World/b" }), meshes);
}

TEST_F(USDGeoModifyTest, AViewerInsideShowsDeletedPrimsInactive)
{
    build();
    const NodePtr remove = createInside(PLUGINID_NATRON_GEODELETE);
    insertInside(remove);
    knob<KnobString>(remove, kGeoDeleteParamGroup)->setValue(std::string("1"));
    knob<KnobChoice>(remove, kGeoDeleteParamGroupType)->setValueFromID("primitives", 0);

    GeoDetailConstPtr detail;
    GeoViewerContext context;
    ASSERT_TRUE(viewerContextOf(remove, &detail, &context));
    EXPECT_EQ((std::vector<std::string> { "/World/b" }), context.deactivated);

    GeoViewerLayer viewer("test");
    ScenePayload payload;
    std::string error;
    ASSERT_TRUE(viewer.serveFrame(detail, 1, false, &payload, &error, NodeWPtr(), 0, &context)) << error;
    const PXR_NS::UsdStageRefPtr shown = stageOfPayload(payload);
    ASSERT_TRUE(shown);
    EXPECT_TRUE(isActive(shown, "/World/a"));
    EXPECT_FALSE(isActive(shown, "/World/b"));

    knob<KnobBool>(_modify, kUSDGeoModifyParamDeactivateRemovedPrimitives)->setValue(false);
    GeoViewerContext kept;
    ASSERT_TRUE(viewerContextOf(remove, &detail, &kept));
    EXPECT_TRUE(kept.deactivated.empty());
    EXPECT_EQ(context.optionsKey, kept.optionsKey);
}

TEST_F(USDGeoModifyTest, AViewerShowsTheGeometryAloneWithoutAContext)
{
    build();
    const NodePtr input = inner(kUSDGeoModifyInputNodeName);
    ASSERT_TRUE(input != nullptr);
    GeoDetailConstPtr detail;
    GeoViewerContext context;
    ASSERT_TRUE(viewerContextOf(input, &detail, &context));

    GeoViewerLayer viewer("test");
    ScenePayload payload;
    std::string error;
    ASSERT_TRUE(viewer.serveFrame(detail, 1, false, &payload, &error, NodeWPtr(), 0, &context)) << error;
    const std::string overScene = viewer.getIdentifier();
    EXPECT_TRUE(GeoViewerLayer::composesOverScene(overScene));

    ASSERT_TRUE(viewer.serveFrame(detail, 1, false, &payload, &error)) << error;
    EXPECT_NE(overScene, viewer.getIdentifier());
    EXPECT_FALSE(GeoViewerLayer::composesOverScene(viewer.getIdentifier()));
    EXPECT_EQ(std::vector<std::string> { viewer.getIdentifier() }, GeoViewerLayer::findLayers(payload));
    EXPECT_TRUE(viewer.showFrame(1));

    EXPECT_TRUE(USDGeoModify::enclosing(_reader) == nullptr);
}

TEST_F(USDGeoModifyTest, AViewerContextStopsAtEveryCheckOnceTheRenderIsAborted)
{
    build();
    const NodePtr transform = createInside(PLUGINID_NATRON_GEOTRANSFORM);
    insertInside(transform);
    const GeoDetailConstPtr detail = geometryOf(transform);
    const std::shared_ptr<USDGeoModify> host = USDGeoModify::enclosing(transform);
    ASSERT_TRUE(host.get() != nullptr);

    // Counts the checks a whole evaluation makes, then aborts at each of them in turn: every
    // check, those inside the Output's gather included, must stop the evaluation there.
    int asked = 0;
    int abortAt = INT_MAX;
    const auto evaluate = [&](GeoViewerContext* context, std::string* error) {
        asked = 0;
        RenderCancellation cancel([&asked, &abortAt]() { return ++asked >= abortAt; });

        return host->evaluateViewerContext(detail, 1., ViewIdx(0), SceneEvaluationContext(), cancel, context, error);
    };
    GeoViewerContext whole;
    std::string error;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(&whole, &error)) << error;
    const int checks = asked;
    EXPECT_GE(checks, 4);
    for (abortAt = 1; abortAt <= checks; ++abortAt) {
        GeoViewerContext context;
        error.clear();
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeAborted, evaluate(&context, &error)) << "aborted at check " << abortAt;
        EXPECT_EQ(abortAt, asked);
        EXPECT_TRUE(context.options.get() == nullptr);
    }
}

TEST_F(USDGeoModifyTest, AViewerKeepsServingTheContextLayersAnOlderPayloadStillHolds)
{
    build();
    const NodePtr transform = createInside(PLUGINID_NATRON_GEOTRANSFORM);
    insertInside(transform);
    GeoDetailConstPtr detail;
    GeoViewerContext context;
    ASSERT_TRUE(viewerContextOf(transform, &detail, &context));

    GeoViewerLayer viewer("test");
    std::string error;
    std::vector<ScenePayload> payloads;
    std::vector<std::string> identifiers;
    for (const char* key : { "a", "b", "c" }) {
        GeoViewerContext keyed = context;
        keyed.optionsKey = key;
        ScenePayload payload;
        ASSERT_TRUE(viewer.serveFrame(detail, 1, false, &payload, &error, NodeWPtr(), 0, &keyed)) << error;
        payloads.push_back(payload);
        identifiers.push_back(viewer.getIdentifier());
    }
    EXPECT_NE(identifiers[0], identifiers[1]);
    EXPECT_NE(identifiers[1], identifiers[2]);
    for (std::size_t i = 0; i < payloads.size(); ++i) {
        EXPECT_TRUE(GeoViewerLayer::composesOverScene(identifiers[i])) << identifiers[i];
        bool edited = false;
        error.clear();
        EXPECT_TRUE(GeoViewerLayer::refreshLayers(payloads[i], &edited, &error)) << identifiers[i] << ": " << error;
    }

    // Once nothing holds a layer of other options, the next evaluation lets go of it.
    payloads.erase(payloads.begin());
    GeoViewerContext keyed = context;
    keyed.optionsKey = "d";
    ScenePayload payload;
    ASSERT_TRUE(viewer.serveFrame(detail, 1, false, &payload, &error, NodeWPtr(), 0, &keyed)) << error;
    EXPECT_FALSE(GeoViewerLayer::composesOverScene(identifiers[0]));
    EXPECT_TRUE(GeoViewerLayer::composesOverScene(identifiers[1]));
    EXPECT_TRUE(GeoViewerLayer::composesOverScene(identifiers[2]));
}

TEST_F(USDGeoModifyTest, AViewerShowsTheContextOfTheFrameItShowsDuringPlayback)
{
    build();
    const NodePtr remove = createInside(PLUGINID_NATRON_GEODELETE);
    insertInside(remove);
    knob<KnobString>(remove, kGeoDeleteParamGroup)->setValue(std::string("1"));
    knob<KnobChoice>(remove, kGeoDeleteParamGroupType)->setValueFromID("primitives", 0);
    GeoDetailConstPtr detail;
    GeoViewerContext context;
    ASSERT_TRUE(viewerContextOf(remove, &detail, &context));
    ASSERT_FALSE(context.deactivated.empty());
    GeoViewerContext kept = context;
    kept.deactivated.clear();

    // Playback evaluates frame 2 before the timeline shows frame 1.
    GeoViewerLayer viewer("test");
    std::string error;
    ScenePayload first;
    ASSERT_TRUE(viewer.serveFrame(detail, 1, false, &first, &error, NodeWPtr(), 0, &context)) << error;
    ScenePayload second;
    ASSERT_TRUE(viewer.serveFrame(detail, 2, true, &second, &error, NodeWPtr(), 0, &kept)) << error;
    ASSERT_NE(first.getStackHash(), second.getStackHash());

    ScenePayload shown;
    viewer.showFrame(1, &shown);
    EXPECT_EQ(first.getStackHash(), shown.getStackHash());
    EXPECT_FALSE(isActive(stageOfPayload(shown), "/World/b"));
    EXPECT_TRUE(viewer.showFrame(2, &shown));
    EXPECT_EQ(second.getStackHash(), shown.getStackHash());
    EXPECT_TRUE(isActive(stageOfPayload(shown), "/World/b"));

    ScenePayload alone;
    ASSERT_TRUE(viewer.serveFrame(detail, 3, false, &alone, &error)) << error;
    ScenePayload untouched;
    EXPECT_TRUE(viewer.showFrame(3, &untouched));
    EXPECT_TRUE(untouched.isEmpty());
}

TEST_F(USDGeoModifyTest, TheNodeIsCreatedFromASelectionThroughItsPrimitivesKnob)
{
    const Plugin* plugin = appPTR->getPluginBinary(QString::fromUtf8(PLUGINID_NATRON_USDGEOMODIFY), -1, -1, false);
    ASSERT_TRUE(plugin != NULL);
    EXPECT_EQ(std::string(kUSDGeoModifyParamPrimitives), plugin->getPrimPathKnob());
    EXPECT_TRUE(plugin->getPrimPathKnobTakesPattern());
}

TEST_F(USDGeoModifyTest, PackedATransformInsideMovesThePrimAndKeepsTheParentAndBinding)
{
    build();
    const NodePtr transform = createInside(PLUGINID_NATRON_GEOTRANSFORM);
    insertInside(transform);
    knob<KnobDouble>(transform, kGeoTransformParamTranslate)->setValue(1., ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr input = stageOf(_reader);
    const PXR_NS::UsdStageRefPtr output = stageOf(_modify);
    ASSERT_TRUE(input && output);
    for (const char* path : { "/World/a", "/World/b" }) {
        SCOPED_TRACE(path);
        expectSamePoints(worldPoints(input, path), worldPoints(output, path), PXR_NS::GfVec3d(1., 0., 0.));
        // Packed, the prim's transform moves and its points stay as they were.
        EXPECT_EQ(localPoints(input, path), localPoints(output, path));
        EXPECT_TRUE(isActive(output, path));
    }
    EXPECT_EQ(PXR_NS::GfVec3d(0., 0., 2.), worldTranslate(output));
    EXPECT_EQ("/Looks/M", boundMaterial(output, "/World/a"));
}

TEST_F(USDGeoModifyTest, RenamingTheNodeMovesThePathPrefixInside)
{
    build();
    const NodePtr grid = createInside(PLUGINID_NATRON_GEOPRIMITIVE);
    const NodePtr output = inner(kUSDGeoModifyOutputNodeName);
    ASSERT_TRUE(grid != nullptr);
    ASSERT_TRUE(output != nullptr);
    knob<KnobChoice>(grid, kGeoPrimitiveParamType)->setValueFromID("grid", 0);
    output->disconnectInput(kGeoToUSDInputGeometry);
    ASSERT_TRUE(output->connectInput(grid, kGeoToUSDInputGeometry));

    _modify->setScriptName("Edited");
    EXPECT_EQ(std::string("/Edited"), knob<KnobString>(_modify, kUSDGeoModifyParamPathPrefix)->getValue());
    EXPECT_EQ(std::string("/Edited"), knob<KnobString>(output, kGeoToUSDParamPathPrefix)->getValue());
    const PXR_NS::UsdStageRefPtr stage = stageOf(_modify);
    ASSERT_TRUE(stage);
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Edited/mesh_0")).IsValid());
}

TEST_F(USDGeoModifyTest, ChangingPrimitivesWithTheInputDisconnectedInsideChangesWhatIsReplaced)
{
    build(kScene, "/World/a");
    const NodePtr grid = createInside(PLUGINID_NATRON_GEOPRIMITIVE);
    const NodePtr output = inner(kUSDGeoModifyOutputNodeName);
    ASSERT_TRUE(grid != nullptr);
    ASSERT_TRUE(output != nullptr);
    knob<KnobChoice>(grid, kGeoPrimitiveParamType)->setValueFromID("grid", 0);
    output->disconnectInput(kGeoToUSDInputGeometry);
    ASSERT_TRUE(output->connectInput(grid, kGeoToUSDInputGeometry));

    PXR_NS::UsdStageRefPtr stage = stageOf(_modify);
    ASSERT_TRUE(stage);
    EXPECT_FALSE(isActive(stage, "/World/a"));
    EXPECT_TRUE(isActive(stage, "/World/b"));

    knob<KnobString>(_modify, kUSDGeoModifyParamPrimitives)->setValue(std::string("/World/b"));
    stage = stageOf(_modify);
    ASSERT_TRUE(stage);
    EXPECT_TRUE(isActive(stage, "/World/a"));
    EXPECT_FALSE(isActive(stage, "/World/b"));
}

TEST_F(USDGeoModifyTest, PackedMovingAnInstanceProxyMovesItsInstance)
{
    build(kInstancedScene, "/World/inst/m");
    const NodePtr transform = createInside(PLUGINID_NATRON_GEOTRANSFORM);
    insertInside(transform);
    knob<KnobDouble>(transform, kGeoTransformParamTranslate)->setValue(1., ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr input = stageOf(_reader);
    const PXR_NS::UsdStageRefPtr output = stageOf(_modify);
    ASSERT_TRUE(input && output);
    expectSamePoints(worldPoints(input, "/World/inst/m"), worldPoints(output, "/World/inst/m"), PXR_NS::GfVec3d(1., 0., 0.));
    expectNear(PXR_NS::GfVec3d(1., 0., 2.), worldTranslation(output, "/World/inst"));
    EXPECT_TRUE(output->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")).IsInstance());
    EXPECT_TRUE(isActive(output, "/World/inst/m"));
    int type = 0;
    const QString text = message(&type);
    EXPECT_FALSE(text.contains(QString::fromUtf8("Instance proxies"))) << text.toStdString();
}

TEST_F(USDGeoModifyTest, EditingThePointsOfAnInstanceProxyWarnsAndLeavesItsInstance)
{
    build(kInstancedScene, "/World/inst/m");
    knob<KnobBool>(_modify, kUSDGeoModifyParamUnpackToPolygons)->setValue(true);
    const NodePtr transform = createInside(PLUGINID_NATRON_GEOTRANSFORM);
    insertInside(transform);
    knob<KnobDouble>(transform, kGeoTransformParamTranslate)->setValue(1., ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr input = stageOf(_reader);
    const PXR_NS::UsdStageRefPtr output = stageOf(_modify);
    ASSERT_TRUE(input && output);
    expectSamePoints(worldPoints(input, "/World/inst/m"), worldPoints(output, "/World/inst/m"), PXR_NS::GfVec3d(0.));
    expectNear(PXR_NS::GfVec3d(0., 0., 2.), worldTranslation(output, "/World/inst"));
    EXPECT_TRUE(isActive(output, "/World/inst/m"));
    int type = 0;
    const QString text = message(&type);
    EXPECT_EQ((int)eMessageTypeWarning, type) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromUtf8("Instance proxies can't be overridden"))) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromUtf8("/World/inst/m"))) << text.toStdString();
}

TEST_F(USDGeoModifyTest, PackedMovingAProxyOfANestedInstanceMovesTheOutermostInstance)
{
    build(kNestedInstancedScene, "/World/inst/inner/m");
    const NodePtr transform = createInside(PLUGINID_NATRON_GEOTRANSFORM);
    insertInside(transform);
    knob<KnobDouble>(transform, kGeoTransformParamTranslate)->setValue(1., ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr input = stageOf(_reader);
    const PXR_NS::UsdStageRefPtr output = stageOf(_modify);
    ASSERT_TRUE(input && output);
    expectSamePoints(worldPoints(input, "/World/inst/inner/m"), worldPoints(output, "/World/inst/inner/m"), PXR_NS::GfVec3d(1., 0., 0.));
    expectNear(PXR_NS::GfVec3d(1., 0., 2.), worldTranslation(output, "/World/inst"));
    EXPECT_TRUE(output->GetPrimAtPath(PXR_NS::SdfPath("/World/inst")).IsInstance());
    EXPECT_TRUE(isActive(output, "/World/inst/inner/m"));
    int type = 0;
    const QString text = message(&type);
    EXPECT_FALSE(text.contains(QString::fromUtf8("Instance proxies"))) << text.toStdString();
}

TEST_F(USDGeoModifyTest, PackedMovingOnlySomeProxiesOfAnInstanceWarnsAndLeavesItsInstance)
{
    build(kTwoProxyInstancedScene, "/World/inst/*");
    const NodePtr transform = createInside(PLUGINID_NATRON_GEOTRANSFORM);
    insertInside(transform);
    knob<KnobString>(transform, kGeoTransformParamGroup)->setValue(std::string("0"));
    knob<KnobChoice>(transform, kGeoTransformParamGroupType)->setValueFromID("primitives", 0);
    knob<KnobDouble>(transform, kGeoTransformParamTranslate)->setValue(1., ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr input = stageOf(_reader);
    const PXR_NS::UsdStageRefPtr output = stageOf(_modify);
    ASSERT_TRUE(input && output);
    expectNear(PXR_NS::GfVec3d(0., 0., 2.), worldTranslation(output, "/World/inst"));
    for (const char* path : { "/World/inst/m", "/World/inst/n" }) {
        expectSamePoints(worldPoints(input, path), worldPoints(output, path), PXR_NS::GfVec3d(0.));
        EXPECT_TRUE(isActive(output, path));
    }
    int type = 0;
    const QString text = message(&type);
    EXPECT_EQ((int)eMessageTypeWarning, type) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromUtf8("Instance proxies can't be overridden"))) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromUtf8("/World/inst/m"))) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromUtf8("/World/inst/n"))) << text.toStdString();
}

TEST_F(USDGeoModifyTest, EditingInPlaceAConstantPrimvarStaysConstantWithEachPrimsValue)
{
    build(kConstantPrimvarScene, "/World/*");
    knob<KnobBool>(_modify, kUSDGeoModifyParamUnpackToPolygons)->setValue(true);
    const NodePtr transform = createInside(PLUGINID_NATRON_GEOTRANSFORM);
    insertInside(transform);
    knob<KnobDouble>(transform, kGeoTransformParamTranslate)->setValue(1., ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr input = stageOf(_reader);
    const PXR_NS::UsdStageRefPtr output = stageOf(_modify);
    ASSERT_TRUE(input && output);
    const struct
    {
        const char* path;
        float value;
    } prims[] = { { "/World/a", 1.f }, { "/World/b", 2.f } };
    for (const auto& prim : prims) {
        expectSamePoints(worldPoints(input, prim.path), worldPoints(output, prim.path), PXR_NS::GfVec3d(1., 0., 0.));
        const PXR_NS::UsdGeomPrimvar foo = PXR_NS::UsdGeomPrimvarsAPI(output->GetPrimAtPath(PXR_NS::SdfPath(prim.path))).GetPrimvar(PXR_NS::TfToken("foo"));
        ASSERT_TRUE(foo.IsDefined()) << prim.path;
        EXPECT_EQ(PXR_NS::UsdGeomTokens->constant, foo.GetInterpolation()) << prim.path;
        PXR_NS::VtFloatArray values;
        foo.Get(&values);
        ASSERT_EQ(std::size_t(1), values.size()) << prim.path;
        EXPECT_EQ(prim.value, values[0]) << prim.path;
    }
}

} // anonymous namespace
