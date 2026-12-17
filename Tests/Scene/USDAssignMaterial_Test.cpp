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

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <memory>
#include <string>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/GeoDetail.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDCard.h"
#include "Engine/Nodes/Scene/USDEditTransform.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDPreviewSurface.h"
#include "Engine/Nodes/Scene/USDPrune.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Nodes/Scene/USDScopePrim.h"
#include "Engine/Nodes/Scene/USDXformPrim.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// /Asset/geo/{a,b}, and the materials M and N in the default Materials Scope.
const char* const kAsset = "#usda 1.0\n"
                           "def Xform \"Asset\"\n{\n"
                           "    def Xform \"geo\"\n    {\n"
                           "        def Mesh \"a\"\n        {\n        }\n"
                           "        def Mesh \"b\"\n        {\n        }\n"
                           "    }\n}\n"
                           "def Scope \"materials\"\n{\n"
                           "    def Material \"M\"\n    {\n    }\n"
                           "    def Material \"N\"\n    {\n    }\n}\n";

// Native instances of /Proto, one of them with a direct binding of its own, and a plain mesh.
const char* const kInstanced = "#usda 1.0\n"
                               "def Xform \"World\"\n{\n"
                               "    def Xform \"inst1\" (\n        instanceable = true\n        prepend references = </Proto>\n    )\n    {\n    }\n"
                               "    def Xform \"inst2\" (\n        instanceable = true\n        prepend references = </Proto>\n    )\n    {\n    }\n"
                               "    def Xform \"bound\" (\n        instanceable = true\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                               "        prepend references = </Proto>\n    )\n    {\n        rel material:binding = </materials/N>\n    }\n"
                               "    def Xform \"plain\"\n    {\n        def Mesh \"m\"\n        {\n        }\n    }\n}\n"
                               "def Xform \"Proto\"\n{\n"
                               "    def Mesh \"a\"\n    {\n    }\n"
                               "    def Mesh \"b\"\n    {\n    }\n}\n"
                               "def Scope \"materials\"\n{\n"
                               "    def Material \"M\"\n    {\n    }\n"
                               "    def Material \"N\"\n    {\n    }\n}\n";

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

std::string
boundMaterial(const PXR_NS::UsdStageRefPtr& stage,
              const std::string& path)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));

    EXPECT_TRUE(bool(prim)) << path;
    if (!prim) {
        return std::string();
    }
    const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial();

    return material ? material.GetPath().GetString() : std::string();
}

std::vector<std::string>
childNames(const PXR_NS::UsdStageRefPtr& stage,
           const std::string& path)
{
    std::vector<std::string> names;

    for (const PXR_NS::UsdPrim& child : stage->GetPrimAtPath(PXR_NS::SdfPath(path)).GetChildren()) {
        names.push_back(child.GetName().GetString());
    }

    return names;
}

void
setTranslateX(const NodePtr& node,
              double x)
{
    KnobDouble* knob = dynamic_cast<KnobDouble*>(node->getKnobByName(kSceneParamTranslate).get());

    ASSERT_TRUE(knob != NULL);
    knob->setValue(x, ViewSpec::all(), 0);
}

// What an assign has looked up on a stage so far.
struct AssignWork {
    U64 queries = 0;
    U64 walks = 0;
    U64 searches = 0;
};

AssignWork
getWork(const NodePtr& node)
{
    AssignWork work;
    std::shared_ptr<USDAssignMaterial> effect = std::dynamic_pointer_cast<USDAssignMaterial>(node->getEffectInstance());

    EXPECT_TRUE(effect != NULL);
    if (effect) {
        work.queries = effect->getPatternQueryCount();
        work.walks = effect->getMatchWalkCount();
        work.searches = effect->getMaterialSearchCount();
    }

    return work;
}

QString
getMessage(const NodePtr& node,
           int* type)
{
    QString message;

    node->getPersistentMessage(&message, type, false);

    return message;
}

const char* const kGroupedCamera = "/World/Cam";
const int kGroupedSize = 32;

// Two quads side by side facing the camera, as GeoToUSD writes them to /geo/mesh: the left one in
// the primitive group sides and the right one in top, each a face subset. The mesh is bound to
// /World/Looks/Green, and /World/Looks/Red waits to be assigned; both only emit, so no light is needed.
std::string
groupedMeshScene()
{
    GeoDetailBuilder b;
    const GeoOffset first = b.appendPoints(6);
    const double xs[3] = { -2., 0., 2. };
    for (int i = 0; i < 3; ++i) {
        b.setPointPosition(first + i, xs[i], -1., 0.);
        b.setPointPosition(first + 3 + i, xs[i], 1., 0.);
    }
    const GeoOffset left[4] = { first, first + 1, first + 4, first + 3 };
    const GeoOffset right[4] = { first + 1, first + 2, first + 5, first + 4 };
    const GeoOffset leftPrim = b.appendPrimitive(eGeoPrimitivePolygon, left);
    const GeoOffset rightPrim = b.appendPrimitive(eGeoPrimitivePolygon, right);
    GeoAttributeDesc pathDesc;
    pathDesc.name = "path";
    pathDesc.storage = eGeoStorageString;
    GeoAttribute& path = b.addAttribute(eGeoAttribClassPrimitive, pathDesc);
    path.setString(std::size_t(leftPrim), "/geo/mesh");
    path.setString(std::size_t(rightPrim), "/geo/mesh");
    b.addGroup(eGeoAttribClassPrimitive, "sides").add(leftPrim);
    b.addGroup(eGeoAttribClassPrimitive, "top").add(rightPrim);

    GeoUsdConvertOptions options;
    options.mode = eGeoUsdModeCreatePrims;
    const GeoUsdConvert convert(std::make_shared<const GeoDetail>(b.finish()), options);
    PXR_NS::SdfLayerRefPtr layer = PXR_NS::SdfLayer::CreateAnonymous("grouped.usda");
    std::string error;
    EXPECT_TRUE(convert.author(layer, PXR_NS::UsdTimeCode::Default(), &error)) << error;
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer);
    const PXR_NS::UsdPrim mesh = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/mesh")) : PXR_NS::UsdPrim();
    EXPECT_TRUE(mesh.IsA<PXR_NS::UsdGeomMesh>());
    if (mesh) {
        PXR_NS::UsdGeomMesh(mesh).CreateDoubleSidedAttr().Set(true);
        std::string bindError;
        EXPECT_TRUE(SceneNodeAuthoring::authorMaterialBinding(mesh, "/World/Looks/Green", &bindError)) << bindError;
    }
    std::string text;
    layer->ExportToString(&text);
    text += "def Xform \"World\"\n{\n"
            "    def Scope \"Looks\"\n    {\n";
    for (const char* look : { "Red", "Green" }) {
        const std::string name(look);
        const std::string colour = (name == "Red") ? "(1, 0, 0)" : "(0, 1, 0)";
        text += "        def Material \"" + name + "\"\n        {\n";
        text += "            token outputs:surface.connect = </World/Looks/" + name + "/Surface.outputs:surface>\n";
        text += "            def Shader \"Surface\"\n            {\n"
                "                uniform token info:id = \"UsdPreviewSurface\"\n"
                "                color3f inputs:diffuseColor = (0, 0, 0)\n";
        text += "                color3f inputs:emissiveColor = " + colour + "\n";
        text += "                token outputs:surface\n"
                "            }\n        }\n";
    }
    text += "    }\n"
            "    def Camera \"Cam\"\n    {\n"
            "        float focalLength = 35\n"
            "        float horizontalAperture = 20.955\n"
            "        float verticalAperture = 20.955\n"
            "        double3 xformOp:translate = (0, 0, 5)\n"
            "        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n"
            "    }\n}\n";

    return text;
}

// A mesh whose one face subset is in the family shapes, a partition of its faces.
const char* const kPartitioned = "#usda 1.0\n"
                                 "def Xform \"geo\"\n{\n"
                                 "    def Mesh \"mesh\"\n    {\n"
                                 "        int[] faceVertexCounts = [3]\n"
                                 "        int[] faceVertexIndices = [0, 1, 2]\n"
                                 "        point3f[] points = [(0, 0, 0), (1, 0, 0), (0, 1, 0)]\n"
                                 "        uniform token subsetFamily:shapes:familyType = \"partition\"\n"
                                 "        def GeomSubset \"tri\"\n        {\n"
                                 "            uniform token elementType = \"face\"\n"
                                 "            uniform token familyName = \"shapes\"\n"
                                 "            int[] indices = [0]\n"
                                 "        }\n    }\n}\n"
                                 "def Scope \"materials\"\n{\n"
                                 "    def Material \"M\"\n    {\n    }\n}\n";

const char* const kOverlapping = "#usda 1.0\n"
                                 "def Xform \"geo\"\n{\n"
                                 "    def Mesh \"mesh\"\n    {\n"
                                 "        int[] faceVertexCounts = [3, 3]\n"
                                 "        int[] faceVertexIndices = [0, 1, 2, 0, 2, 3]\n"
                                 "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                 "        def GeomSubset \"all\"\n        {\n"
                                 "            uniform token elementType = \"face\"\n"
                                 "            int[] indices = [0, 1]\n"
                                 "        }\n"
                                 "        def GeomSubset \"first\"\n        {\n"
                                 "            uniform token elementType = \"face\"\n"
                                 "            int[] indices = [0]\n"
                                 "        }\n"
                                 "        def GeomSubset \"corner\"\n        {\n"
                                 "            uniform token elementType = \"point\"\n"
                                 "            int[] indices = [0]\n"
                                 "        }\n    }\n}\n"
                                 "def Scope \"materials\"\n{\n"
                                 "    def Material \"M\"\n    {\n    }\n}\n";

const char* const kUnrestricted = "#usda 1.0\n"
                                  "def Xform \"geo\"\n{\n"
                                  "    def Mesh \"mesh\"\n    {\n"
                                  "        int[] faceVertexCounts = [3]\n"
                                  "        int[] faceVertexIndices = [0, 1, 2]\n"
                                  "        point3f[] points = [(0, 0, 0), (1, 0, 0), (0, 1, 0)]\n"
                                  "        uniform token subsetFamily:materialBind:familyType = \"unrestricted\"\n"
                                  "        def GeomSubset \"tri\"\n        {\n"
                                  "            uniform token elementType = \"face\"\n"
                                  "            int[] indices = [0]\n"
                                  "        }\n    }\n}\n"
                                  "def Scope \"materials\"\n{\n"
                                  "    def Material \"M\"\n    {\n    }\n}\n";

PXR_NS::TfToken
familyName(const PXR_NS::UsdStageRefPtr& stage,
           const char* path)
{
    PXR_NS::TfToken family;
    PXR_NS::UsdGeomSubset(stage->GetPrimAtPath(PXR_NS::SdfPath(path))).GetFamilyNameAttr().Get(&family);

    return family;
}

// The dev image's /usr/local glvnd lists only NVIDIA; the system directory holds Mesa. Set before
// the first EGL use, as the render thread's context is made once.
void
pointEGLAtMesa()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS") && (::access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (::access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        ::setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
}

// The bundled gtest has no GTEST_SKIP, so the test returns early on false; NATRON_TEST_REQUIRE_GL=1
// turns that skip into a failure.
bool
glOrSkip()
{
    pointEGLAtMesa();
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return true;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";
    } else {
        std::printf("[  SKIPPED ] %s\n", error.c_str());
    }

    return false;
}

::testing::AssertionResult
isColour(const std::vector<float>& rgba,
         int column,
         int channel)
{
    const std::size_t i = ((std::size_t)(kGroupedSize / 2) * (std::size_t)kGroupedSize + (std::size_t)column) * 4;
    const float c[3] = { rgba[i], rgba[i + 1], rgba[i + 2] };
    const float other = std::max(c[(channel + 1) % 3], c[(channel + 2) % 3]);
    if ((c[channel] > 0.2f) && (c[channel] > 3.f * other)) {
        return ::testing::AssertionSuccess();
    }

    return ::testing::AssertionFailure() << "column " << column << " is (" << c[0] << ", " << c[1] << ", " << c[2] << ")";
}
} // anonymous namespace

class USDAssignMaterialTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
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

    static PXR_NS::UsdStageRefPtr compose(const NodePtr& node)
    {
        return SceneOps::compose(evaluate(node));
    }

    void setProjectMaterialsScope(const std::string& path)
    {
        KnobString* knob = dynamic_cast<KnobString*>(getApp()->getProject()->getKnobByName("materialsScope").get());

        ASSERT_TRUE(knob != NULL);
        knob->setValue(path);
    }

    // A USDRead of kAsset, or of text when given.
    NodePtr asset(const char* text = kAsset)
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8("asset.usda"));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(text);
        file.close();

        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(reader));
        if (!reader) {
            return reader;
        }
        KnobFile* knob = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(path.toStdString());
        }

        return reader;
    }

    // A USDPreviewSurface defining its material at path.
    NodePtr material(const char* path)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));

        EXPECT_TRUE(bool(node));
        if (node) {
            setString(node, kSceneParamPrimPath, path);
        }

        return node;
    }

    // A USDAssignMaterial on scene binding materialPath, or the material input when given.
    NodePtr assign(const NodePtr& scene,
                   const char* pattern,
                   const char* materialPath,
                   const NodePtr& materialInput = NodePtr())
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));

        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        setString(node, kUSDAssignMaterialParamPrimPattern, pattern);
        setString(node, kUSDAssignMaterialParamMaterialPath, materialPath);
        if (scene) {
            EXPECT_TRUE(node->connectInput(scene, kUSDAssignMaterialInputScene));
        }
        if (materialInput) {
            EXPECT_TRUE(node->connectInput(materialInput, kUSDAssignMaterialInputMaterial));
        }

        return node;
    }

    // A reparenting node of pluginID at path, with input's roots grafted under it.
    NodePtr reparent(const char* pluginID,
                     const char* path,
                     const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        setString(node, kSceneParamPrimPath, path);
        EXPECT_TRUE(node->connectInput(input, 0));

        return node;
    }

    NodePtr createGroup(const char* name)
    {
        CreateNodeArgs args(PLUGINID_NATRON_GROUP, getApp()->getProject());
        args.setProperty<bool>(kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes, true);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        NodePtr group = getApp()->createNode(args);

        EXPECT_TRUE(bool(group));
        if (group) {
            group->setScriptName(name);
        }

        return group;
    }

    NodePtr createInside(const NodePtr& group,
                         const char* pluginID)
    {
        NodeCollectionPtr collection = std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance());
        if (!collection) {
            return NodePtr();
        }
        CreateNodeArgs args(pluginID, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);

        return getApp()->createNode(args);
    }

    QTemporaryDir _dir;
};

TEST_F(USDAssignMaterialTest, ItBindsAMaterialInTheSceneAndTheBindingFollowsAReparent)
{
    NodePtr reader = asset();
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/Asset/geo/*", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/Asset/geo/a"));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/Asset/geo/b"));
    EXPECT_EQ("", boundMaterial(stage, "/Asset"));
    EXPECT_FALSE(node->hasPersistentMessage());
    // One collection and one binding for the root's two matches.
    const std::vector<PXR_NS::TfToken> bindings = SceneNodeAuthoring::getCollectionBindingNames(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset")));
    ASSERT_EQ(1u, bindings.size());
    EXPECT_EQ("material:binding:collection:" + USDAssignMaterial::getBindingName(node->getFullyQualifiedName()), bindings[0].GetString());

    NodePtr moved = reparent(PLUGINID_NATRON_USDXFORMPRIM, "/T1", node);
    ASSERT_TRUE(bool(moved));
    stage = compose(moved);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset")).IsValid());
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/T1/Asset/geo/a"));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/T1/Asset/geo/b"));
}

TEST_F(USDAssignMaterialTest, TheLaterOfTwoAssignsWins)
{
    NodePtr reader = asset();
    ASSERT_TRUE(bool(reader));
    NodePtr wide = assign(reader, "/Asset/geo", "/materials/M");
    NodePtr narrow = assign(wide, "/Asset/geo/a", "/materials/N");
    ASSERT_TRUE(wide && narrow);
    PXR_NS::UsdStageRefPtr stage = compose(narrow);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/N", boundMaterial(stage, "/Asset/geo/a"));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/Asset/geo/b"));

    NodePtr narrowFirst = assign(reader, "/Asset/geo/a", "/materials/N");
    NodePtr wideLast = assign(narrowFirst, "/Asset/geo", "/materials/M");
    ASSERT_TRUE(narrowFirst && wideLast);
    stage = compose(wideLast);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/Asset/geo/a"));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/Asset/geo/b"));
}

TEST_F(USDAssignMaterialTest, ItOverridesACardsOwnMaterial)
{
    NodePtr reader = asset();
    NodePtr own = material("/Own");
    NodePtr card = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCARD));
    ASSERT_TRUE(reader && own && card);
    setString(card, kSceneParamPrimPath, "/Card");
    ASSERT_TRUE(card->connectInput(own, 0));
    NodePtr merged = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
    ASSERT_TRUE(bool(merged));
    ASSERT_TRUE(merged->connectInput(reader, 0));
    ASSERT_TRUE(merged->connectInput(card, 1));

    PXR_NS::UsdStageRefPtr stage = compose(merged);
    ASSERT_TRUE(bool(stage));
    ASSERT_EQ("/Card/Own", boundMaterial(stage, "/Card"));

    NodePtr node = assign(merged, "/Card", "/materials/M");
    ASSERT_TRUE(bool(node));
    stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/Card"));
}

TEST_F(USDAssignMaterialTest, APatternMatchingNothingWarnsAndPassesThrough)
{
    NodePtr reader = asset();
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/Nothing", "/materials/M");
    ASSERT_TRUE(bool(node));

    const ScenePayload upstream = evaluate(reader);
    const ScenePayload output = evaluate(node);
    EXPECT_EQ(SceneOps::getLayers(upstream).size(), SceneOps::getLayers(output).size());
    ASSERT_TRUE(node->hasPersistentMessage());
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/Nothing"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("matches no prim"))) << message.toStdString();
}

TEST_F(USDAssignMaterialTest, MatchesInsideTheMaterialsScopeAreSkippedWithAWarning)
{
    NodePtr reader = asset();
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/materials/N /Asset/geo/a", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/Asset/geo/a"));
    EXPECT_TRUE(SceneNodeAuthoring::getCollectionBindingNames(stage->GetPrimAtPath(PXR_NS::SdfPath("/materials"))).empty());
    ASSERT_TRUE(node->hasPersistentMessage());
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/materials/N"))) << message.toStdString();
}

TEST_F(USDAssignMaterialTest, AnUnresolvedMaterialPathStillAuthorsTheBindingWithAWarning)
{
    NodePtr reader = asset();
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/Asset/geo/a", "/materials/Missing");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim root = stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset"));
    const std::vector<PXR_NS::TfToken> bindings = SceneNodeAuthoring::getCollectionBindingNames(root);
    ASSERT_EQ(1u, bindings.size());
    PXR_NS::SdfPathVector targets;
    EXPECT_TRUE(root.GetRelationship(bindings[0]).GetTargets(&targets));
    ASSERT_EQ(2u, targets.size());
    EXPECT_EQ(PXR_NS::SdfPath("/materials/Missing"), targets[1]);
    EXPECT_EQ("", boundMaterial(stage, "/Asset/geo/a"));
    ASSERT_TRUE(node->hasPersistentMessage());
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/materials/Missing"))) << message.toStdString();
}

TEST_F(USDAssignMaterialTest, TheMaterialInputLandsInTheMaterialsScope)
{
    NodePtr reader = asset();
    NodePtr shared = material("/Material1");
    ASSERT_TRUE(reader && shared);
    NodePtr node = assign(reader, "/Asset/geo/*", "", shared);
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/materials/Material1")).IsA<PXR_NS::UsdShadeMaterial>());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Material1")).IsValid());
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/Asset/geo/a"));
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/Asset/geo/b"));
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(USDAssignMaterialTest, TwoAssignsSharingOneMaterialNodeHoldOneMaterial)
{
    NodePtr reader = asset();
    NodePtr shared = material("/Material1");
    ASSERT_TRUE(reader && shared);
    NodePtr first = assign(reader, "/Asset/geo/a", "", shared);
    NodePtr second = assign(first, "/Asset/geo/b", "", shared);
    ASSERT_TRUE(first && second);

    PXR_NS::UsdStageRefPtr stage = compose(second);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::vector<std::string>({ "M", "N", "Material1" }), childNames(stage, "/materials"));
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/Asset/geo/a"));
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/Asset/geo/b"));
}

TEST_F(USDAssignMaterialTest, AMaterialAlreadyInTheScopeDoesNotNest)
{
    NodePtr reader = asset();
    NodePtr shared = material("/Material1");
    ASSERT_TRUE(reader && shared);
    NodePtr scope = reparent(PLUGINID_NATRON_USDSCOPEPRIM, "/materials", shared);
    ASSERT_TRUE(bool(scope));
    NodePtr node = assign(reader, "/Asset/geo/a", "", scope);
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/materials/materials")).IsValid());
    // The passed-through scope arrives by reference, so its children compose ahead of the input's.
    std::vector<std::string> names = childNames(stage, "/materials");
    std::sort(names.begin(), names.end());
    EXPECT_EQ(std::vector<std::string>({ "M", "Material1", "N" }), names);
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/Asset/geo/a"));
}

TEST_F(USDAssignMaterialTest, TheMaterialInputWithNoMaterialsScopeIsAnError)
{
    setProjectMaterialsScope("");
    NodePtr reader = asset();
    NodePtr shared = material("/Material1");
    ASSERT_TRUE(reader && shared);
    NodePtr node = assign(reader, "/Asset/geo/a", "", shared);
    ASSERT_TRUE(bool(node));

    ScenePayload payload;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk,
              node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
    EXPECT_FALSE(error.empty());
    ASSERT_TRUE(node->hasPersistentMessage());
    int type = 0;
    getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeError, type);
}

TEST_F(USDAssignMaterialTest, MaterialPathIsGreyedWhileTheMaterialInputIsConnected)
{
    NodePtr reader = asset();
    NodePtr shared = material("/Material1");
    ASSERT_TRUE(reader && shared);
    NodePtr node = assign(reader, "/Asset/geo/a", "/materials/M");
    ASSERT_TRUE(bool(node));
    KnobIPtr materialPath = node->getKnobByName(kUSDAssignMaterialParamMaterialPath);
    ASSERT_TRUE(bool(materialPath));

    EXPECT_TRUE(materialPath->isEnabled(0));
    ASSERT_TRUE(node->connectInput(shared, kUSDAssignMaterialInputMaterial));
    EXPECT_FALSE(materialPath->isEnabled(0));
    node->disconnectInput(kUSDAssignMaterialInputMaterial);
    EXPECT_TRUE(materialPath->isEnabled(0));
}

TEST_F(USDAssignMaterialTest, NodesWhoseNamesCollideAsIdentifiersKeepTheirOwnBindings)
{
    NodePtr reader = asset();
    NodePtr group = createGroup("Group");
    ASSERT_TRUE(reader && group);
    NodePtr groupInput = createInside(group, PLUGINID_NATRON_INPUT);
    NodePtr inner = createInside(group, PLUGINID_NATRON_USDASSIGNMATERIAL);
    NodePtr groupOutput = createInside(group, PLUGINID_NATRON_OUTPUT);
    ASSERT_TRUE(groupInput && inner && groupOutput);
    inner->setScriptName("Assign");
    setString(inner, kUSDAssignMaterialParamPrimPattern, "/Asset/geo/a");
    setString(inner, kUSDAssignMaterialParamMaterialPath, "/materials/M");
    ASSERT_TRUE(inner->connectInput(groupInput, kUSDAssignMaterialInputScene));
    ASSERT_TRUE(groupOutput->connectInput(inner, 0));
    ASSERT_TRUE(group->connectInput(reader, 0));

    NodePtr outer = assign(group, "/Asset/geo/b", "/materials/N");
    ASSERT_TRUE(bool(outer));
    outer->setScriptName("Group_Assign");
    ASSERT_EQ("Group.Assign", inner->getFullyQualifiedName());
    ASSERT_EQ("Group_Assign", outer->getFullyQualifiedName());
    EXPECT_NE(USDAssignMaterial::getBindingName(inner->getFullyQualifiedName()),
              USDAssignMaterial::getBindingName(outer->getFullyQualifiedName()));

    PXR_NS::UsdStageRefPtr stage = compose(outer);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/Asset/geo/a"));
    EXPECT_EQ("/materials/N", boundMaterial(stage, "/Asset/geo/b"));
    EXPECT_EQ(2u, SceneNodeAuthoring::getCollectionBindingNames(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset"))).size());
}

TEST_F(USDAssignMaterialTest, AnEmptySceneStillValidatesThePatternAndWarnsOfNoMatch)
{
    NodePtr invalid = assign(NodePtr(), "relative", "/materials/M");
    ASSERT_TRUE(bool(invalid));
    ScenePayload payload;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk,
              invalid->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
    EXPECT_FALSE(error.empty());

    NodePtr unmatched = assign(NodePtr(), "/Nothing", "/materials/M");
    ASSERT_TRUE(bool(unmatched));
    EXPECT_TRUE(evaluate(unmatched).isEmpty());
    ASSERT_TRUE(unmatched->hasPersistentMessage());
    int type = 0;
    const QString message = getMessage(unmatched, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("matches no prim"))) << message.toStdString();
}

namespace {
std::vector<PXR_NS::SdfPath>
directBindingTargets(const PXR_NS::UsdStageRefPtr& stage,
                     const char* path)
{
    std::vector<PXR_NS::SdfPath> targets;
    const PXR_NS::UsdRelationship rel = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath(path))).GetDirectBindingRel();

    if (rel) {
        rel.GetTargets(&targets);
    }

    return targets;
}
} // anonymous namespace

TEST_F(USDAssignMaterialTest, AMatchUnderANativeInstanceBindsTheInstanceRootDirectly)
{
    NodePtr reader = asset(kInstanced);
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/World/inst1/a", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const std::vector<PXR_NS::SdfPath> targets = directBindingTargets(stage, "/World/inst1");
    ASSERT_EQ(1u, targets.size());
    EXPECT_EQ("/materials/M", targets[0].GetString());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst1/a")).IsInstanceProxy());
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/World/inst1/a"));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/World/inst1/b"));
    EXPECT_EQ("", boundMaterial(stage, "/World/inst2/a"));
    EXPECT_TRUE(SceneNodeAuthoring::getCollectionBindingNames(stage->GetPrimAtPath(PXR_NS::SdfPath("/World"))).empty());
    // The match is below the instance root, so the whole instance takes the material.
    ASSERT_TRUE(node->hasPersistentMessage());
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/inst1"))) << message.toStdString();
    EXPECT_FALSE(message.contains(QString::fromUtf8("/World/inst1/a"))) << message.toStdString();
}

namespace {
// /World/A instances /Outer, which holds the mesh N and B, itself an instance of /Inner holding the
// mesh M.
const char* const kNested = "#usda 1.0\n"
                            "def Xform \"World\"\n{\n"
                            "    def Xform \"A\" (\n        instanceable = true\n        prepend references = </Outer>\n    )\n    {\n    }\n}\n"
                            "def Xform \"Outer\"\n{\n"
                            "    def Xform \"B\" (\n        instanceable = true\n        prepend references = </Inner>\n    )\n    {\n    }\n"
                            "    def Mesh \"N\"\n    {\n    }\n}\n"
                            "def Xform \"Inner\"\n{\n"
                            "    def Mesh \"M\"\n    {\n    }\n}\n"
                            "def Scope \"materials\"\n{\n"
                            "    def Material \"M\"\n    {\n    }\n}\n";

// count instances /World/i<n> of /Proto, which holds the meshes a and b.
std::string
manyInstances(int count)
{
    std::string text = "#usda 1.0\ndef Xform \"World\"\n{\n";

    for (int i = 0; i < count; ++i) {
        text += "    def Xform \"i" + std::to_string(i) + "\" (\n        instanceable = true\n        prepend references = </Proto>\n    )\n    {\n    }\n";
    }
    text += "}\n"
            "def Xform \"Proto\"\n{\n"
            "    def Mesh \"a\"\n    {\n    }\n"
            "    def Mesh \"b\"\n    {\n    }\n}\n"
            "def Scope \"materials\"\n{\n"
            "    def Material \"M\"\n    {\n    }\n}\n";

    return text;
}
} // anonymous namespace

// A nested instance is an instance proxy, which takes no opinion, so the outermost instance is bound.
TEST_F(USDAssignMaterialTest, AMatchInsideANestedInstanceBindsTheOutermostInstanceRoot)
{
    NodePtr reader = asset(kNested);
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/World/A/B/M", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    ASSERT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A/B")).IsInstanceProxy());
    const std::vector<PXR_NS::SdfPath> targets = directBindingTargets(stage, "/World/A");
    ASSERT_EQ(1u, targets.size());
    EXPECT_EQ("/materials/M", targets[0].GetString());
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/World/A/B/M"));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/World/A/N"));
    ASSERT_TRUE(node->hasPersistentMessage());
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/A"))) << message.toStdString();
    EXPECT_FALSE(message.contains(QString::fromUtf8("/World/A/B"))) << message.toStdString();
}

TEST_F(USDAssignMaterialTest, MatchesCoveringANestedInstanceBindItWithoutAWarning)
{
    NodePtr reader = asset(kNested);
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/World/A/B /World/A/N", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(1u, directBindingTargets(stage, "/World/A").size());
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/World/A/B/M"));
    int type = 0;
    EXPECT_FALSE(node->hasPersistentMessage()) << getMessage(node, &type).toStdString();
}

TEST_F(USDAssignMaterialTest, AnInstanceWarningNamesOnlyAFewInstanceRoots)
{
    const std::string text = manyInstances(5);
    NodePtr reader = asset(text.c_str());
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/World/*/a", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    for (int i = 0; i < 5; ++i) {
        const std::string root = "/World/i" + std::to_string(i);
        EXPECT_EQ(1u, directBindingTargets(stage, root.c_str()).size()) << root;
        EXPECT_EQ("/materials/M", boundMaterial(stage, root + "/b"));
    }
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("and 2 more"))) << message.toStdString();
    EXPECT_FALSE(message.contains(QString::fromUtf8("/World/i0/a"))) << message.toStdString();
    EXPECT_EQ(3, message.count(QString::fromUtf8("/World/i"))) << message.toStdString();
}

TEST_F(USDAssignMaterialTest, MatchedInstanceRootsAreBoundOnceEachWithoutAWarning)
{
    NodePtr reader = asset(kInstanced);
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/World/inst*  /World/inst1/a /World/inst1/b", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(1u, directBindingTargets(stage, "/World/inst1").size());
    EXPECT_EQ(1u, directBindingTargets(stage, "/World/inst2").size());
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/World/inst1/b"));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/World/inst2/a"));
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(USDAssignMaterialTest, AnAncestorMatchBindsTheInstancesBelowIt)
{
    NodePtr reader = asset(kInstanced);
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/World/plain /World/inst2", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/World/plain/m"));
    EXPECT_TRUE(directBindingTargets(stage, "/World/plain").empty());
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/World/inst2/a"));
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(USDAssignMaterialTest, ANonInstancedMatchKeepsItsCollectionBindingOnly)
{
    NodePtr reader = asset(kInstanced);
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/World/plain/m", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/World/plain/m"));
    EXPECT_EQ(1u, SceneNodeAuthoring::getCollectionBindingNames(stage->GetPrimAtPath(PXR_NS::SdfPath("/World"))).size());
    EXPECT_TRUE(directBindingTargets(stage, "/World/inst1").empty());
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(USDAssignMaterialTest, AnInstanceRootBoundUpstreamKeepsItsBindingAndWarns)
{
    NodePtr reader = asset(kInstanced);
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/World/bound", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/N", boundMaterial(stage, "/World/bound/a"));
    ASSERT_TRUE(node->hasPersistentMessage());
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/bound"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("already have a direct material binding"))) << message.toStdString();
}

TEST_F(USDAssignMaterialTest, ATransformEditUpstreamKeepsTheMatchesAndTheMaterial)
{
    NodePtr reader = asset();
    NodePtr shared = material("/Material1");
    ASSERT_TRUE(reader && shared);
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
    ASSERT_TRUE(bool(transform));
    setString(transform, kUSDEditTransformParamPrimPattern, "/Asset/geo/a");
    setTranslateX(transform, 1.);
    ASSERT_TRUE(transform->connectInput(reader, 0));
    NodePtr node = assign(transform, "/Asset/geo/*", "", shared);
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/Asset/geo/a"));
    const AssignWork before = getWork(node);
    EXPECT_GE(before.queries, 1u);
    EXPECT_GE(before.walks, 1u);
    EXPECT_GE(before.searches, 1u);

    setTranslateX(transform, 2.);
    stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const AssignWork after = getWork(node);
    EXPECT_EQ(before.queries, after.queries);
    EXPECT_EQ(before.walks, after.walks);
    EXPECT_EQ(before.searches, after.searches);
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/Asset/geo/a"));
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/Asset/geo/b"));
    const PXR_NS::GfMatrix4d moved = PXR_NS::UsdGeomXformable(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset/geo/a"))).ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode::Default());
    EXPECT_DOUBLE_EQ(2., moved.ExtractTranslation()[0]);
}

TEST_F(USDAssignMaterialTest, ADeactivatedPrimUpstreamMatchesAgain)
{
    NodePtr reader = asset();
    NodePtr shared = material("/Material1");
    ASSERT_TRUE(reader && shared);
    NodePtr prune = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPRUNE));
    ASSERT_TRUE(bool(prune));
    ASSERT_TRUE(prune->connectInput(reader, 0));
    NodePtr node = assign(prune, "/Asset/geo/*", "", shared);
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/Asset/geo/b"));
    const AssignWork before = getWork(node);

    setString(prune, kUSDPruneParamPrimPattern, "/Asset/geo/b");
    stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const AssignWork after = getWork(node);
    EXPECT_GT(after.queries, before.queries);
    EXPECT_GT(after.walks, before.walks);
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/Asset/geo/a"));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Asset/geo/b")).IsActive());
}

TEST_F(USDAssignMaterialTest, ARenamedRootUpstreamMatchesAgain)
{
    NodePtr reader = asset();
    NodePtr shared = material("/Material1");
    ASSERT_TRUE(reader && shared);
    NodePtr moved = reparent(PLUGINID_NATRON_USDXFORMPRIM, "/T1", reader);
    ASSERT_TRUE(bool(moved));
    NodePtr node = assign(moved, "//geo/a", "", shared);
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/T1/Asset/geo/a"));
    const AssignWork before = getWork(node);

    setString(moved, kSceneParamPrimPath, "/T2");
    stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const AssignWork after = getWork(node);
    EXPECT_GT(after.queries, before.queries);
    EXPECT_GT(after.walks, before.walks);
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/T2/Asset/geo/a"));
}

TEST_F(USDAssignMaterialTest, ABindingAddedUpstreamWalksTheMatchesAgain)
{
    NodePtr reader = asset();
    NodePtr shared = material("/Material1");
    ASSERT_TRUE(reader && shared);
    NodePtr upstream = assign(reader, "", "/materials/N");
    ASSERT_TRUE(bool(upstream));
    NodePtr node = assign(upstream, "/Asset/geo/a", "", shared);
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/Asset/geo/a"));
    const AssignWork before = getWork(node);

    setString(upstream, kUSDAssignMaterialParamPrimPattern, "/Asset/geo/b");
    stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const AssignWork after = getWork(node);
    EXPECT_GT(after.walks, before.walks);
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/Asset/geo/a"));
    EXPECT_EQ("/materials/N", boundMaterial(stage, "/Asset/geo/b"));
}

TEST_F(USDAssignMaterialTest, AnotherMaterialOnTheMaterialInputIsSearchedAgain)
{
    NodePtr reader = asset();
    NodePtr shared = material("/Material1");
    ASSERT_TRUE(reader && shared);
    NodePtr node = assign(reader, "/Asset/geo/*", "", shared);
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/Asset/geo/a"));
    const AssignWork before = getWork(node);

    setString(shared, kSceneParamPrimPath, "/Material2");
    stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const AssignWork after = getWork(node);
    EXPECT_GT(after.searches, before.searches);
    EXPECT_EQ("/materials/Material2", boundMaterial(stage, "/Asset/geo/a"));
}

TEST_F(USDAssignMaterialTest, ItBindsAGroupSubsetAndPutsItInTheMaterialBindFamily)
{
    const std::string scene = groupedMeshScene();
    NodePtr reader = asset(scene.c_str());
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/geo/mesh/top", "/World/Looks/Red");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/World/Looks/Red", boundMaterial(stage, "/geo/mesh/top"));
    EXPECT_EQ("/World/Looks/Green", boundMaterial(stage, "/geo/mesh/sides"));
    EXPECT_EQ("/World/Looks/Green", boundMaterial(stage, "/geo/mesh"));
    EXPECT_EQ(PXR_NS::TfToken("materialBind"), familyName(stage, "/geo/mesh/top"));
    EXPECT_TRUE(familyName(stage, "/geo/mesh/sides").IsEmpty());
    PXR_NS::UsdShadeMaterialBindingAPI mesh(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/mesh")));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->nonOverlapping, mesh.GetMaterialBindSubsetsFamilyType());
    const std::vector<PXR_NS::UsdGeomSubset> bound = mesh.GetMaterialBindSubsets();
    ASSERT_EQ(1u, bound.size());
    EXPECT_EQ(PXR_NS::SdfPath("/geo/mesh/top"), bound[0].GetPath());
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(USDAssignMaterialTest, AMeshAndItsSubsetMatchedTogetherAreBothBound)
{
    const std::string scene = groupedMeshScene();
    NodePtr reader = asset(scene.c_str());
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/geo/mesh /geo/mesh/top", "/World/Looks/Red");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/World/Looks/Red", boundMaterial(stage, "/geo/mesh"));
    EXPECT_EQ("/World/Looks/Red", boundMaterial(stage, "/geo/mesh/top"));
    EXPECT_EQ(PXR_NS::TfToken("materialBind"), familyName(stage, "/geo/mesh/top"));
}

TEST_F(USDAssignMaterialTest, ASubsetInAnotherFamilyMovesToMaterialBindWithAWarning)
{
    NodePtr reader = asset(kPartitioned);
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/geo/mesh/tri", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/geo/mesh/tri"));
    EXPECT_EQ(PXR_NS::TfToken("materialBind"), familyName(stage, "/geo/mesh/tri"));
    ASSERT_TRUE(node->hasPersistentMessage());
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("shapes"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("/geo/mesh/tri"))) << message.toStdString();
}

TEST_F(USDAssignMaterialTest, OverlappingSubsetsWarnAndLeaveTheFamilyTypeUnset)
{
    NodePtr reader = asset(kOverlapping);
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/geo/mesh/*", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::TfToken("materialBind"), familyName(stage, "/geo/mesh/all"));
    EXPECT_EQ(PXR_NS::TfToken("materialBind"), familyName(stage, "/geo/mesh/first"));
    EXPECT_TRUE(familyName(stage, "/geo/mesh/corner").IsEmpty());
    PXR_NS::UsdShadeMaterialBindingAPI mesh(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/mesh")));
    EXPECT_FALSE(mesh.GetMaterialBindSubsetsFamilyType() == PXR_NS::UsdGeomTokens->unrestricted);
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/mesh")).GetAttribute(PXR_NS::TfToken("subsetFamily:materialBind:familyType")).HasAuthoredValue());
    EXPECT_TRUE(bool(PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/mesh/all"))).GetDirectBinding().GetMaterial()));
    EXPECT_TRUE(bool(PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/mesh/first"))).GetDirectBinding().GetMaterial()));
    ASSERT_TRUE(node->hasPersistentMessage());
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/geo/mesh/all"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("/geo/mesh/first"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("/geo/mesh/corner"))) << message.toStdString();
}

TEST_F(USDAssignMaterialTest, AnAuthoredFamilyTypeIsKept)
{
    NodePtr reader = asset(kUnrestricted);
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/geo/mesh/tri", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(PXR_NS::TfToken("materialBind"), familyName(stage, "/geo/mesh/tri"));
    PXR_NS::UsdShadeMaterialBindingAPI mesh(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/mesh")));
    EXPECT_EQ(PXR_NS::UsdGeomTokens->unrestricted, mesh.GetMaterialBindSubsetsFamilyType());
}

class USDAssignMaterialStormTest
    : public USDAssignMaterialTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        HydraRender::releaseAllCpuEngines();
        USDAssignMaterialTest::TearDown();
    }
};

TEST_F(USDAssignMaterialStormTest, StormDrawsTheSubsetsMaterialOnItsFaces)
{
    if (!glOrSkip()) {
        return;
    }
    const std::string scene = groupedMeshScene();
    NodePtr reader = asset(scene.c_str());
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "/geo/mesh/top", "/World/Looks/Red");
    ASSERT_TRUE(bool(node));
    NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
    NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(bool(settings));
    ASSERT_TRUE(bool(render));
    KnobChoice* renderer = dynamic_cast<KnobChoice*>(render->getKnobByName(kUSDRenderParamRenderer).get());
    ASSERT_TRUE(renderer != NULL);
    const std::vector<ChoiceOption> entries = renderer->getEntries_mt_safe();
    bool selected = false;
    for (std::size_t i = 0; i < entries.size() && !selected; ++i) {
        if (entries[i].id == kRenderDelegateStormId) {
            renderer->setValue((int)i);
            selected = true;
        }
    }
    ASSERT_TRUE(selected) << "the Renderer menu has no " << kRenderDelegateStormId;
    connectNodes(node, settings, 0, true);
    connectNodes(settings, render, 0, true);
    ASSERT_TRUE(RenderSettingsTestUtils::configure(settings, kGroupedCamera, kGroupedSize, kGroupedSize));

    std::list<ImageLayerDesc> layers;
    layers.push_back(ImageLayerDesc::getRGBAComponents());
    std::vector<RenderedPlane> planes;
    std::string error;
    ASSERT_TRUE(renderNodePlanesDirect(render, 1., ViewIdx(0), 0, RectI(0, 0, kGroupedSize, kGroupedSize), layers, &planes, &error)) << error;
    ASSERT_EQ(1u, planes.size());
    ASSERT_EQ((std::size_t)kGroupedSize * (std::size_t)kGroupedSize * 4, planes[0].pixels.size());
    // The camera sees x from -1.5 to 1.5 at the quads: the left half of the frame is sides, the right half top.
    EXPECT_TRUE(isColour(planes[0].pixels, kGroupedSize / 4, 1));
    EXPECT_TRUE(isColour(planes[0].pixels, (3 * kGroupedSize) / 4, 0));
}
