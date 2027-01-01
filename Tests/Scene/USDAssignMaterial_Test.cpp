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
#include "Engine/SceneLoadSet.h"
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
    U64 borrows = 0;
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
        work.borrows = effect->getStageBorrowCount();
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

    static PXR_NS::UsdStageRefPtr compose(const NodePtr& node,
                                          const SceneEvaluationContext& context)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), context), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }

    // Writes text to name in the directory asset() writes to.
    void writeFile(const char* name,
                   const char* text)
    {
        EXPECT_TRUE(_dir.isValid());
        QFile file(_dir.filePath(QString::fromUtf8(name)));
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(text);
        file.close();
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

    // A USDAssignMaterial in Replace mode on scene, pointing the bindings to the materials pattern
    // matches at materialPath, or at the material input's when given.
    NodePtr replace(const NodePtr& scene,
                    const char* pattern,
                    const char* materialPath,
                    const NodePtr& materialInput = NodePtr())
    {
        NodePtr node = assign(scene, "", materialPath, materialInput);

        if (!node) {
            return node;
        }
        KnobChoice* mode = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDAssignMaterialParamMode).get());
        EXPECT_TRUE(mode != NULL);
        if (mode) {
            mode->setValue((int)USDAssignMaterial::eModeReplace);
        }
        setString(node, kUSDAssignMaterialParamReplaceMaterial, pattern);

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

TEST_F(USDAssignMaterialTest, ABlankPatternWithAMaterialWarnsBindsNothingAndClearsOnceSet)
{
    NodePtr reader = asset();
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "  ", "/materials/M");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("", boundMaterial(stage, "/Asset/geo/a"));
    EXPECT_EQ("", boundMaterial(stage, "/Asset/geo/b"));
    ASSERT_TRUE(node->hasPersistentMessage());
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("Prim Pattern is empty: the material is bound to nothing."))) << message.toStdString();

    setString(node, kUSDAssignMaterialParamPrimPattern, "/Asset/geo/*");
    stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/Asset/geo/a"));
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(USDAssignMaterialTest, ABlankPatternWithAConnectedMaterialInputWarns)
{
    NodePtr reader = asset();
    NodePtr shared = material("/Material1");
    ASSERT_TRUE(reader && shared);
    NodePtr node = assign(reader, "", "", shared);
    ASSERT_TRUE(bool(node));

    const ScenePayload output = evaluate(node);
    EXPECT_EQ(SceneOps::getLayers(evaluate(reader)).size(), SceneOps::getLayers(output).size());
    ASSERT_TRUE(node->hasPersistentMessage());
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("Prim Pattern is empty"))) << message.toStdString();
}

TEST_F(USDAssignMaterialTest, ABlankPatternWithABlankMaterialStaysSilent)
{
    NodePtr reader = asset();
    ASSERT_TRUE(bool(reader));
    NodePtr node = assign(reader, "", "");
    ASSERT_TRUE(bool(node));

    const ScenePayload output = evaluate(node);
    EXPECT_EQ(SceneOps::getLayers(evaluate(reader)).size(), SceneOps::getLayers(output).size());
    EXPECT_FALSE(node->hasPersistentMessage());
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
    const PXR_NS::UsdAttribute familyType = stage->GetPrimAtPath(PXR_NS::SdfPath("/geo/mesh")).GetAttribute(PXR_NS::TfToken("subsetFamily:materialBind:familyType"));
    EXPECT_FALSE(familyType && familyType.HasAuthoredValue());
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/geo/mesh/all"));
    EXPECT_EQ("/materials/M", boundMaterial(stage, "/geo/mesh/first"));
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

namespace {
// Bindings to /Looks/Old and /Looks/Old2 of every kind: direct and collection, all-purpose, full
// and preview, both strengths, on meshes and GeomSubsets, on a parent, on a point instancer's
// prototype and inside a native instance; /World/d is bound to a third material and /World/e
// already to /Looks/New.
const char* const kReplaceScene = "#usda 1.0\n"
                                  "def Xform \"World\" (\n"
                                  "    prepend apiSchemas = [\"MaterialBindingAPI\", \"CollectionAPI:sel\", \"CollectionAPI:subs\"]\n"
                                  ")\n{\n"
                                  "    uniform token collection:sel:expansionRule = \"expandPrims\"\n"
                                  "    rel collection:sel:includes = </World/b>\n"
                                  "    uniform token collection:subs:expansionRule = \"expandPrims\"\n"
                                  "    rel collection:subs:includes = </World/c/faces>\n"
                                  "    rel material:binding:collection:sel = [</World.collection:sel>, </Looks/Old>] (\n"
                                  "        bindMaterialAs = \"strongerThanDescendants\"\n    )\n"
                                  "    rel material:binding:collection:full:subs = [</Looks/Old2>, </World.collection:subs>] (\n"
                                  "        bindMaterialAs = \"weakerThanDescendants\"\n    )\n"
                                  "    def Mesh \"a\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                  "        rel material:binding = </Looks/Old> (\n"
                                  "            bindMaterialAs = \"strongerThanDescendants\"\n        )\n"
                                  "        rel material:binding:preview = </Looks/Old2> (\n"
                                  "            bindMaterialAs = \"weakerThanDescendants\"\n        )\n"
                                  "        def GeomSubset \"sub\" (\n            prepend apiSchemas = [\"MaterialBindingAPI\"]\n        )\n        {\n"
                                  "            uniform token elementType = \"face\"\n"
                                  "            uniform token familyName = \"materialBind\"\n"
                                  "            int[] indices = [0]\n"
                                  "            rel material:binding:full = </Looks/Old2>\n"
                                  "        }\n    }\n"
                                  "    def Mesh \"b\"\n    {\n    }\n"
                                  "    def Mesh \"c\"\n    {\n"
                                  "        def GeomSubset \"faces\"\n        {\n"
                                  "            uniform token elementType = \"face\"\n"
                                  "            uniform token familyName = \"materialBind\"\n"
                                  "            int[] indices = [0]\n"
                                  "        }\n    }\n"
                                  "    def Mesh \"d\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                  "        rel material:binding = </Looks/Other>\n    }\n"
                                  "    def Mesh \"e\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                  "        rel material:binding = </Looks/New>\n    }\n"
                                  "    def Xform \"parent\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                  "        rel material:binding = </Looks/Old>\n"
                                  "        def Mesh \"kid\"\n        {\n        }\n    }\n"
                                  "    def PointInstancer \"pi\"\n    {\n"
                                  "        rel prototypes = </World/pi/protos/p>\n"
                                  "        def Scope \"protos\"\n        {\n"
                                  "            def Mesh \"p\" (\n                prepend apiSchemas = [\"MaterialBindingAPI\"]\n            )\n            {\n"
                                  "                rel material:binding = </Looks/Old>\n            }\n        }\n    }\n"
                                  "    def Xform \"inst\" (\n        instanceable = true\n        prepend references = </Proto>\n    )\n    {\n    }\n"
                                  "}\n"
                                  "class Xform \"Proto\"\n{\n"
                                  "    def Mesh \"m\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                  "        rel material:binding = </Looks/Old>\n    }\n}\n"
                                  "def Scope \"Looks\"\n{\n"
                                  "    def Material \"Old\"\n    {\n    }\n"
                                  "    def Material \"Old2\"\n    {\n    }\n"
                                  "    def Material \"New\"\n    {\n    }\n"
                                  "    def Material \"Other\"\n    {\n    }\n}\n";

// A binding and its strength on a parent over a child bound to another material, and a
// collection binding over a GeomSubset, for a stronger layer to retarget.
const char* const kReplaceBase = "#usda 1.0\n"
                                 "def Xform \"W\" (\n"
                                 "    prepend apiSchemas = [\"MaterialBindingAPI\", \"CollectionAPI:sel\"]\n"
                                 ")\n{\n"
                                 "    uniform token collection:sel:expansionRule = \"expandPrims\"\n"
                                 "    rel collection:sel:includes = </W/n/faces>\n"
                                 "    rel material:binding = </Looks/Old> (\n"
                                 "        bindMaterialAs = \"strongerThanDescendants\"\n    )\n"
                                 "    rel material:binding:collection:sel = [</W.collection:sel>, </Looks/Old>] (\n"
                                 "        bindMaterialAs = \"strongerThanDescendants\"\n    )\n"
                                 "    def Mesh \"m\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                 "        rel material:binding = </Looks/Other>\n    }\n"
                                 "    def Mesh \"n\"\n    {\n"
                                 "        def GeomSubset \"faces\" (\n            prepend apiSchemas = [\"MaterialBindingAPI\"]\n        )\n        {\n"
                                 "            uniform token elementType = \"face\"\n"
                                 "            uniform token familyName = \"materialBind\"\n"
                                 "            int[] indices = [0]\n"
                                 "            rel material:binding = </Looks/Other>\n"
                                 "        }\n    }\n"
                                 "}\n"
                                 "def Scope \"Looks\"\n{\n"
                                 "    def Material \"Old\"\n    {\n    }\n"
                                 "    def Material \"New\"\n    {\n    }\n"
                                 "    def Material \"Other\"\n    {\n    }\n}\n";

PXR_NS::UsdStageRefPtr
openReplaceStage(const char* text)
{
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();

    EXPECT_TRUE(stage->GetRootLayer()->ImportFromString(text));

    return stage;
}

std::string
boundFor(const PXR_NS::UsdStageRefPtr& stage,
         const std::string& path,
         const PXR_NS::TfToken& purpose)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));

    EXPECT_TRUE(bool(prim)) << path;
    if (!prim) {
        return std::string();
    }
    const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(purpose);

    return material ? material.GetPath().GetString() : std::string();
}

std::vector<std::string>
relationshipPaths(const std::vector<SceneNodeAuthoring::SceneMaterialBindingRef>& refs)
{
    std::vector<std::string> paths;

    for (const SceneNodeAuthoring::SceneMaterialBindingRef& ref : refs) {
        paths.push_back(ref.relationship.GetPath().GetString());
    }
    std::sort(paths.begin(), paths.end());

    return paths;
}

PXR_NS::SdfPathVector
targetsOf(const PXR_NS::UsdStageRefPtr& stage,
          const std::string& relPath)
{
    PXR_NS::SdfPathVector targets;
    const PXR_NS::UsdRelationship rel = stage->GetRelationshipAtPath(PXR_NS::SdfPath(relPath));

    EXPECT_TRUE(bool(rel)) << relPath;
    if (rel) {
        rel.GetTargets(&targets);
    }

    return targets;
}
} // anonymous namespace

TEST(USDAssignMaterialReplaceTest, EveryBindingOnTheOldMaterialsIsRetargetedAndTheRestIsLeftAlone)
{
    PXR_NS::UsdStageRefPtr stage = openReplaceStage(kReplaceScene);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::SdfPath newMaterial("/Looks/New");
    const PXR_NS::SdfPathSet oldMaterials = { PXR_NS::SdfPath("/Looks/Old"), PXR_NS::SdfPath("/Looks/Old2"), newMaterial };
    const PXR_NS::TfToken& all = PXR_NS::UsdShadeTokens->allPurpose;
    const PXR_NS::TfToken& full = PXR_NS::UsdShadeTokens->full;
    const PXR_NS::TfToken& preview = PXR_NS::UsdShadeTokens->preview;

    struct Expected {
        const char* path;
        PXR_NS::TfToken purpose;
        const char* before;
    };
    const std::vector<Expected> retargeted = {
        { "/World/a", all, "/Looks/Old" },
        { "/World/a", preview, "/Looks/Old2" },
        { "/World/a/sub", full, "/Looks/Old2" },
        { "/World/b", all, "/Looks/Old" },
        { "/World/c/faces", full, "/Looks/Old2" },
        { "/World/parent/kid", all, "/Looks/Old" },
        { "/World/pi/protos/p", all, "/Looks/Old" },
    };
    for (const Expected& expected : retargeted) {
        EXPECT_EQ(std::string(expected.before), boundFor(stage, expected.path, expected.purpose)) << expected.path << " " << expected.purpose;
    }

    SceneNodeAuthoring::SceneMaterialBindings found;
    SceneNodeAuthoring::findMaterialBindings(stage, oldMaterials, newMaterial, &found);

    const std::vector<std::string> expectedRels = {
        "/World.material:binding:collection:full:subs",
        "/World.material:binding:collection:sel",
        "/World/a.material:binding",
        "/World/a.material:binding:preview",
        "/World/a/sub.material:binding:full",
        "/World/parent.material:binding",
        "/World/pi/protos/p.material:binding",
    };
    EXPECT_EQ(expectedRels, relationshipPaths(found.bindings));
    for (const SceneNodeAuthoring::SceneMaterialBindingRef& ref : found.bindings) {
        EXPECT_TRUE(ref.instancePath.IsEmpty()) << ref.relationship.GetPath();
        EXPECT_TRUE(oldMaterials.count(ref.materialPath) != 0 && ref.materialPath != newMaterial) << ref.relationship.GetPath();
        if (ref.relationship.GetName() == PXR_NS::TfToken("material:binding:collection:full:subs")) {
            EXPECT_EQ(PXR_NS::SdfPath("/World.collection:subs"), ref.collectionPath);
            EXPECT_EQ(full, ref.purpose);
        }
        if (ref.relationship.GetName() == PXR_NS::TfToken("material:binding:preview")) {
            EXPECT_TRUE(ref.collectionPath.IsEmpty());
            EXPECT_EQ(preview, ref.purpose);
        }
    }
    ASSERT_EQ(1u, found.instanceBindings.size());
    EXPECT_EQ(PXR_NS::SdfPath("/World/inst/m.material:binding"), found.instanceBindings[0].relationship.GetPath());
    EXPECT_EQ(PXR_NS::SdfPath("/World/inst"), found.instanceBindings[0].instancePath);
    EXPECT_EQ(PXR_NS::SdfPath("/Looks/Old"), found.instanceBindings[0].materialPath);

    std::vector<PXR_NS::TfToken> strengths;
    for (const SceneNodeAuthoring::SceneMaterialBindingRef& ref : found.bindings) {
        strengths.push_back(PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(ref.relationship));
    }
    const PXR_NS::SdfPathVector selIncludes = targetsOf(stage, "/World.collection:sel:includes");
    const PXR_NS::SdfPathVector subsIncludes = targetsOf(stage, "/World.collection:subs:includes");

    std::string error;
    EXPECT_TRUE(SceneNodeAuthoring::retargetMaterialBindings(found.bindings, newMaterial, &error)) << error;

    for (const Expected& expected : retargeted) {
        EXPECT_EQ(std::string("/Looks/New"), boundFor(stage, expected.path, expected.purpose)) << expected.path << " " << expected.purpose;
    }
    for (std::size_t i = 0; i < found.bindings.size(); ++i) {
        EXPECT_EQ(strengths[i], PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(found.bindings[i].relationship)) << found.bindings[i].relationship.GetPath();
    }
    EXPECT_EQ(PXR_NS::UsdShadeTokens->strongerThanDescendants, PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(stage->GetRelationshipAtPath(PXR_NS::SdfPath("/World.material:binding:collection:sel"))));
    EXPECT_EQ(PXR_NS::UsdShadeTokens->weakerThanDescendants, PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(stage->GetRelationshipAtPath(PXR_NS::SdfPath("/World.material:binding:collection:full:subs"))));

    EXPECT_EQ((PXR_NS::SdfPathVector { PXR_NS::SdfPath("/World.collection:sel"), newMaterial }), targetsOf(stage, "/World.material:binding:collection:sel"));
    EXPECT_EQ((PXR_NS::SdfPathVector { newMaterial, PXR_NS::SdfPath("/World.collection:subs") }), targetsOf(stage, "/World.material:binding:collection:full:subs"));
    EXPECT_EQ(selIncludes, targetsOf(stage, "/World.collection:sel:includes"));
    EXPECT_EQ(subsIncludes, targetsOf(stage, "/World.collection:subs:includes"));

    EXPECT_EQ(std::string("/Looks/Other"), boundFor(stage, "/World/d", all));
    EXPECT_EQ((PXR_NS::SdfPathVector { PXR_NS::SdfPath("/Looks/Other") }), targetsOf(stage, "/World/d.material:binding"));
    EXPECT_EQ(std::string("/Looks/New"), boundFor(stage, "/World/e", all));
    EXPECT_FALSE(stage->GetRelationshipAtPath(PXR_NS::SdfPath("/World/parent/kid.material:binding")).IsValid());

    EXPECT_EQ(std::string("/Looks/Old"), boundFor(stage, "/World/inst/m", all));
    EXPECT_FALSE(SceneNodeAuthoring::retargetMaterialBindings(found.instanceBindings, newMaterial, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(std::string("/Looks/Old"), boundFor(stage, "/World/inst/m", all));

    SceneNodeAuthoring::SceneMaterialBindings again;
    SceneNodeAuthoring::findMaterialBindings(stage, oldMaterials, newMaterial, &again);
    EXPECT_TRUE(again.bindings.empty());
    EXPECT_EQ(1u, again.instanceBindings.size());
}

TEST(USDAssignMaterialReplaceTest, AStrongerLayerRetargetsWithoutRestatingTheStrength)
{
    for (int useSession = 0; useSession < 2; ++useSession) {
        PXR_NS::SdfLayerRefPtr base = PXR_NS::SdfLayer::CreateAnonymous(".usda");
        ASSERT_TRUE(base->ImportFromString(kReplaceBase));
        PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::CreateInMemory();
        ASSERT_TRUE(bool(stage));
        stage->GetRootLayer()->InsertSubLayerPath(base->GetIdentifier());
        const PXR_NS::SdfLayerHandle editLayer = useSession ? stage->GetSessionLayer() : stage->GetRootLayer();
        ASSERT_TRUE(bool(editLayer));
        stage->SetEditTarget(PXR_NS::UsdEditTarget(editLayer));
        const PXR_NS::SdfPath newMaterial("/Looks/New");
        const PXR_NS::TfToken& all = PXR_NS::UsdShadeTokens->allPurpose;

        EXPECT_EQ(std::string("/Looks/Old"), boundFor(stage, "/W/m", all));
        EXPECT_EQ(std::string("/Looks/Old"), boundFor(stage, "/W/n/faces", all));

        SceneNodeAuthoring::SceneMaterialBindings found;
        SceneNodeAuthoring::findMaterialBindings(stage, { PXR_NS::SdfPath("/Looks/Old") }, newMaterial, &found);
        EXPECT_EQ((std::vector<std::string> { "/W.material:binding", "/W.material:binding:collection:sel" }), relationshipPaths(found.bindings));
        std::string error;
        EXPECT_TRUE(SceneNodeAuthoring::retargetMaterialBindings(found.bindings, newMaterial, &error)) << error;

        // The children's own bindings lose only if the parents' strength still composes.
        EXPECT_EQ(std::string("/Looks/New"), boundFor(stage, "/W/m", all)) << useSession;
        EXPECT_EQ(std::string("/Looks/New"), boundFor(stage, "/W/n/faces", all)) << useSession;

        for (const char* relPath : { "/W.material:binding", "/W.material:binding:collection:sel" }) {
            const PXR_NS::SdfPath path(relPath);
            const PXR_NS::SdfRelationshipSpecHandle spec = editLayer->GetRelationshipAtPath(path);
            ASSERT_TRUE(bool(spec)) << relPath;
            EXPECT_TRUE(spec->GetTargetPathList().IsExplicit()) << relPath;
            EXPECT_FALSE(spec->HasInfo(PXR_NS::UsdShadeTokens->bindMaterialAs)) << relPath;
            const PXR_NS::SdfRelationshipSpecHandle baseSpec = base->GetRelationshipAtPath(path);
            ASSERT_TRUE(bool(baseSpec)) << relPath;
            EXPECT_TRUE(baseSpec->HasInfo(PXR_NS::UsdShadeTokens->bindMaterialAs)) << relPath;
            EXPECT_TRUE(baseSpec->GetTargetPathList().ContainsItemEdit(PXR_NS::SdfPath("/Looks/Old"))) << relPath;
            EXPECT_FALSE(baseSpec->GetTargetPathList().ContainsItemEdit(newMaterial)) << relPath;
            EXPECT_EQ(PXR_NS::UsdShadeTokens->strongerThanDescendants, PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(stage->GetRelationshipAtPath(path))) << relPath;
        }
        EXPECT_EQ((PXR_NS::SdfPathVector { PXR_NS::SdfPath("/W.collection:sel"), newMaterial }), targetsOf(stage, "/W.material:binding:collection:sel"));
    }
}

namespace {
// A parent bound to /Looks/Old over a child that inherits it and one bound to /Looks/Other, a
// mesh bound to /Looks/Old, one to /Looks/New and one to Old's shader, a point instancer's
// prototype and a native instance of a class whose mesh is bound to /Looks/Old.
const char* const kReplaceNodes = "#usda 1.0\n"
                                  "def Xform \"World\"\n{\n"
                                  "    def Xform \"parent\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                  "        rel material:binding = </Looks/Old>\n"
                                  "        def Mesh \"kid\"\n        {\n        }\n"
                                  "        def Mesh \"own\" (\n            prepend apiSchemas = [\"MaterialBindingAPI\"]\n        )\n        {\n"
                                  "            rel material:binding = </Looks/Other>\n        }\n    }\n"
                                  "    def Mesh \"a\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                  "        rel material:binding = </Looks/Old>\n    }\n"
                                  "    def Mesh \"onNew\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                  "        rel material:binding = </Looks/New>\n    }\n"
                                  "    def Mesh \"onShader\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                  "        rel material:binding = </Looks/Old/Surface>\n    }\n"
                                  "    def Mesh \"plain\"\n    {\n    }\n"
                                  "    def PointInstancer \"pi\"\n    {\n"
                                  "        rel prototypes = </World/pi/protos/p>\n"
                                  "        def Scope \"protos\"\n        {\n"
                                  "            def Mesh \"p\" (\n                prepend apiSchemas = [\"MaterialBindingAPI\"]\n            )\n            {\n"
                                  "                rel material:binding = </Looks/Old>\n            }\n        }\n    }\n"
                                  "    def Xform \"inst\" (\n        instanceable = true\n        prepend references = </Proto>\n    )\n    {\n    }\n"
                                  "}\n"
                                  "class Xform \"Proto\"\n{\n"
                                  "    def Mesh \"m\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                  "        rel material:binding = </Looks/Old>\n    }\n}\n"
                                  "def Scope \"Looks\"\n{\n"
                                  "    def Material \"Old\"\n    {\n"
                                  "        def Shader \"Surface\"\n        {\n        }\n    }\n"
                                  "    def Material \"Mid\"\n    {\n    }\n"
                                  "    def Material \"New\"\n    {\n    }\n"
                                  "    def Material \"Other\"\n    {\n    }\n"
                                  "    def Material \"Unused\"\n    {\n    }\n}\n";

PXR_NS::SdfPathVector
targetsAt(const PXR_NS::UsdStageRefPtr& stage,
          const std::string& relPath)
{
    PXR_NS::SdfPathVector targets;
    const PXR_NS::UsdRelationship rel = stage->GetRelationshipAtPath(PXR_NS::SdfPath(relPath));

    EXPECT_TRUE(bool(rel)) << relPath;
    if (rel) {
        rel.GetTargets(&targets);
    }

    return targets;
}

// How many layers hold an opinion on the relationship at relPath.
std::size_t
countOpinions(const PXR_NS::UsdStageRefPtr& stage,
              const std::string& relPath)
{
    const PXR_NS::UsdRelationship rel = stage->GetRelationshipAtPath(PXR_NS::SdfPath(relPath));

    EXPECT_TRUE(bool(rel)) << relPath;

    return rel ? rel.GetPropertyStack().size() : 0;
}
} // anonymous namespace

TEST_F(USDAssignMaterialTest, ModeShowsThePatternItUses)
{
    NodePtr node = assign(asset(), "", "/materials/M");
    ASSERT_TRUE(bool(node));
    KnobChoice* mode = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDAssignMaterialParamMode).get());
    ASSERT_TRUE(mode != NULL);
    EXPECT_EQ((int)USDAssignMaterial::eModeAssign, mode->getValue());
    const KnobIPtr primPattern = node->getKnobByName(kUSDAssignMaterialParamPrimPattern);
    const KnobIPtr replaceMaterial = node->getKnobByName(kUSDAssignMaterialParamReplaceMaterial);
    const KnobIPtr purpose = node->getKnobByName(kUSDAssignMaterialParamPurpose);
    const KnobIPtr strength = node->getKnobByName(kUSDAssignMaterialParamStrength);
    ASSERT_TRUE(primPattern && replaceMaterial && purpose && strength);
    EXPECT_EQ(std::string("Mode"), mode->getLabel());
    EXPECT_EQ(std::string("Replace Material"), replaceMaterial->getLabel());
    EXPECT_FALSE(primPattern->getIsSecret());
    EXPECT_TRUE(replaceMaterial->getIsSecret());

    mode->setValue((int)USDAssignMaterial::eModeReplace);
    EXPECT_TRUE(primPattern->getIsSecret());
    EXPECT_TRUE(purpose->getIsSecret());
    EXPECT_TRUE(strength->getIsSecret());
    EXPECT_FALSE(replaceMaterial->getIsSecret());

    mode->setValue((int)USDAssignMaterial::eModeAssign);
    EXPECT_FALSE(primPattern->getIsSecret());
    EXPECT_FALSE(purpose->getIsSecret());
    EXPECT_FALSE(strength->getIsSecret());
    EXPECT_TRUE(replaceMaterial->getIsSecret());
}

TEST_F(USDAssignMaterialTest, ReplaceRebindsEverythingOnTheOldMaterialAndKeepsInstancesWithAWarning)
{
    NodePtr reader = asset(kReplaceNodes);
    ASSERT_TRUE(bool(reader));
    NodePtr node = replace(reader, "/Looks/Old", "/Looks/New");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/Looks/New", boundMaterial(stage, "/World/a"));
    // The parent's binding is retargeted, and the child inheriting it follows.
    EXPECT_EQ((PXR_NS::SdfPathVector { PXR_NS::SdfPath("/Looks/New") }), targetsAt(stage, "/World/parent.material:binding"));
    EXPECT_EQ("/Looks/New", boundMaterial(stage, "/World/parent/kid"));
    EXPECT_FALSE(stage->GetRelationshipAtPath(PXR_NS::SdfPath("/World/parent/kid.material:binding")).IsValid());
    EXPECT_EQ("/Looks/Other", boundMaterial(stage, "/World/parent/own"));
    EXPECT_EQ("/Looks/New", boundMaterial(stage, "/World/pi/protos/p"));
    EXPECT_EQ("/Looks/New", boundMaterial(stage, "/World/onNew"));
    EXPECT_EQ(std::string(), boundMaterial(stage, "/World/plain"));

    EXPECT_EQ("/Looks/Old", boundMaterial(stage, "/World/inst/m"));
    const PXR_NS::UsdPrim inst = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/inst"));
    ASSERT_TRUE(bool(inst));
    EXPECT_TRUE(inst.IsInstance());
    const PXR_NS::UsdRelationship instBinding = PXR_NS::UsdShadeMaterialBindingAPI(inst).GetDirectBindingRel();
    EXPECT_FALSE(instBinding && instBinding.HasAuthoredTargets());
    EXPECT_TRUE(PXR_NS::UsdShadeMaterialBindingAPI(inst).GetCollectionBindingRels(PXR_NS::UsdShadeTokens->allPurpose).empty());

    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/World/inst"))) << message.toStdString();
    EXPECT_TRUE(message.contains(QString::fromUtf8("native instances"))) << message.toStdString();
}

TEST_F(USDAssignMaterialTest, ReplaceWarnsOfAnOldMaterialNotInTheSceneOrBoundToNothing)
{
    NodePtr reader = asset(kReplaceNodes);
    ASSERT_TRUE(bool(reader));

    for (const char* pattern : { "/Looks/Missing", "/Looks/Unused" }) {
        NodePtr node = replace(reader, pattern, "/Looks/New");
        ASSERT_TRUE(bool(node));
        const ScenePayload output = evaluate(node);
        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(output);
        ASSERT_TRUE(bool(stage));
        EXPECT_EQ(SceneOps::getLayers(evaluate(reader)).size(), SceneOps::getLayers(output).size()) << pattern;
        EXPECT_EQ("/Looks/Old", boundMaterial(stage, "/World/a"));
        int type = 0;
        const QString message = getMessage(node, &type);
        EXPECT_EQ((int)eMessageTypeWarning, type) << pattern;
        EXPECT_TRUE(message.contains(QString::fromUtf8(pattern))) << message.toStdString();
    }
}

TEST_F(USDAssignMaterialTest, ReplaceWithNoNewMaterialWarnsAndPassesThrough)
{
    NodePtr reader = asset(kReplaceNodes);
    ASSERT_TRUE(bool(reader));
    NodePtr node = replace(reader, "/Looks/Old", "");
    ASSERT_TRUE(bool(node));

    const ScenePayload output = evaluate(node);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(output);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(SceneOps::getLayers(evaluate(reader)).size(), SceneOps::getLayers(output).size());
    EXPECT_EQ("/Looks/Old", boundMaterial(stage, "/World/a"));
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("There is no material to bind"))) << message.toStdString();
}

TEST_F(USDAssignMaterialTest, ReplaceModeWithABlankPrimPatternGetsNoEmptyPatternWarning)
{
    NodePtr reader = asset(kReplaceNodes);
    ASSERT_TRUE(bool(reader));
    NodePtr node = replace(reader, "/Looks/Old", "/Looks/New");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDAssignMaterialParamPrimPattern, "");

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/Looks/New", boundMaterial(stage, "/World/a"));
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_FALSE(message.contains(QString::fromUtf8("Prim Pattern is empty"))) << message.toStdString();
}

TEST_F(USDAssignMaterialTest, ReplaceLeavesTheNewMaterialsOwnBindingsAlone)
{
    NodePtr reader = asset(kReplaceNodes);
    ASSERT_TRUE(bool(reader));
    PXR_NS::UsdStageRefPtr input = compose(reader);
    ASSERT_TRUE(bool(input));
    const std::size_t onNewOpinions = countOpinions(input, "/World/onNew.material:binding");
    const std::size_t aOpinions = countOpinions(input, "/World/a.material:binding");
    NodePtr node = replace(reader, "/Looks/Old /Looks/New", "/Looks/New");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/Looks/New", boundMaterial(stage, "/World/a"));
    EXPECT_EQ("/Looks/New", boundMaterial(stage, "/World/onNew"));
    EXPECT_EQ(onNewOpinions, countOpinions(stage, "/World/onNew.material:binding"));
    EXPECT_EQ(aOpinions + 1, countOpinions(stage, "/World/a.material:binding"));
    int type = 0;
    const QString message = getMessage(node, &type);
    EXPECT_FALSE(message.contains(QString::fromUtf8("/Looks/New"))) << message.toStdString();

    NodePtr onlyNew = replace(reader, "/Looks/New", "/Looks/New");
    ASSERT_TRUE(bool(onlyNew));
    stage = compose(onlyNew);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(onNewOpinions, countOpinions(stage, "/World/onNew.material:binding"));
    EXPECT_EQ("/Looks/Old", boundMaterial(stage, "/World/a"));
    const QString onlyNewMessage = getMessage(onlyNew, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(onlyNewMessage.contains(QString::fromUtf8("nothing is replaced"))) << onlyNewMessage.toStdString();
}

TEST_F(USDAssignMaterialTest, ReplaceMatchesOnlyMaterialPrims)
{
    NodePtr reader = asset(kReplaceNodes);
    ASSERT_TRUE(bool(reader));

    NodePtr none = replace(reader, "/Looks /Looks/Old/Surface", "/Looks/New");
    ASSERT_TRUE(bool(none));
    PXR_NS::UsdStageRefPtr stage = compose(none);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/Looks/Old", boundMaterial(stage, "/World/a"));
    EXPECT_EQ((PXR_NS::SdfPathVector { PXR_NS::SdfPath("/Looks/Old/Surface") }), targetsAt(stage, "/World/onShader.material:binding"));
    int type = 0;
    getMessage(none, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);

    NodePtr node = replace(reader, "/Looks/Old /Looks/Old/Surface", "/Looks/New");
    ASSERT_TRUE(bool(node));
    stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/Looks/New", boundMaterial(stage, "/World/a"));
    EXPECT_EQ((PXR_NS::SdfPathVector { PXR_NS::SdfPath("/Looks/Old/Surface") }), targetsAt(stage, "/World/onShader.material:binding"));
    PXR_NS::UsdStageRefPtr input = compose(reader);
    ASSERT_TRUE(bool(input));
    EXPECT_EQ(countOpinions(input, "/World/onShader.material:binding"), countOpinions(stage, "/World/onShader.material:binding"));
}

TEST_F(USDAssignMaterialTest, TwoChainedReplacesEndOnTheLastMaterial)
{
    NodePtr reader = asset(kReplaceNodes);
    ASSERT_TRUE(bool(reader));
    NodePtr first = replace(reader, "/Looks/Old", "/Looks/Mid");
    ASSERT_TRUE(bool(first));
    NodePtr second = replace(first, "/Looks/Mid", "/Looks/New");
    ASSERT_TRUE(bool(second));

    PXR_NS::UsdStageRefPtr stage = compose(first);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/Looks/Mid", boundMaterial(stage, "/World/a"));

    stage = compose(second);
    ASSERT_TRUE(bool(stage));
    for (const char* path : { "/World/a", "/World/parent/kid", "/World/pi/protos/p" }) {
        EXPECT_EQ("/Looks/New", boundMaterial(stage, path)) << path;
    }
    EXPECT_EQ("/Looks/Other", boundMaterial(stage, "/World/parent/own"));
}

TEST_F(USDAssignMaterialTest, ReplaceWalksAgainOnAnUpstreamRebindButNotATransformEdit)
{
    NodePtr reader = asset(kReplaceNodes);
    NodePtr shared = material("/Material1");
    ASSERT_TRUE(reader && shared);
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
    ASSERT_TRUE(bool(transform));
    setString(transform, kUSDEditTransformParamPrimPattern, "/World/a");
    setTranslateX(transform, 1.);
    ASSERT_TRUE(transform->connectInput(reader, 0));
    NodePtr upstream = assign(transform, "", "/Looks/Old");
    ASSERT_TRUE(bool(upstream));
    NodePtr node = replace(upstream, "/Looks/Old", "", shared);
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/World/a"));
    EXPECT_EQ("/Looks/New", boundMaterial(stage, "/World/onNew"));
    const AssignWork before = getWork(node);
    EXPECT_GE(before.walks, 1u);

    setTranslateX(transform, 2.);
    stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const AssignWork moved = getWork(node);
    EXPECT_EQ(before.walks, moved.walks);
    EXPECT_EQ(before.borrows, moved.borrows);
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/World/a"));
    const PXR_NS::GfMatrix4d matrix = PXR_NS::UsdGeomXformable(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/a"))).ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode::Default());
    EXPECT_DOUBLE_EQ(2., matrix.ExtractTranslation()[0]);

    setString(upstream, kUSDAssignMaterialParamPrimPattern, "/World/onNew");
    stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const AssignWork rebound = getWork(node);
    EXPECT_GT(rebound.walks, moved.walks);
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/World/onNew"));
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/World/a"));
}

TEST_F(USDAssignMaterialTest, ReplaceFromMaterialPathBorrowsTheSceneOnATransformEdit)
{
    NodePtr reader = asset(kReplaceNodes);
    ASSERT_TRUE(bool(reader));
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_USDEDITTRANSFORM));
    ASSERT_TRUE(bool(transform));
    setString(transform, kUSDEditTransformParamPrimPattern, "/World/a");
    setTranslateX(transform, 1.);
    ASSERT_TRUE(transform->connectInput(reader, 0));
    NodePtr node = replace(transform, "/Looks/Old", "/Looks/New");
    ASSERT_TRUE(bool(node));

    ASSERT_TRUE(bool(compose(node)));
    const AssignWork before = getWork(node);

    setTranslateX(transform, 2.);
    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const AssignWork moved = getWork(node);
    EXPECT_EQ(before.walks, moved.walks);
    EXPECT_GT(moved.borrows, before.borrows);
    EXPECT_EQ("/Looks/New", boundMaterial(stage, "/World/a"));
}

TEST_F(USDAssignMaterialTest, ReplaceWalksAgainWhenACompetingCollectionChangesMembers)
{
    NodePtr reader = asset(kReplaceNodes);
    NodePtr shared = material("/Material1");
    ASSERT_TRUE(reader && shared);
    NodePtr upstream = assign(reader, "/World/a", "/Looks/Other");
    ASSERT_TRUE(bool(upstream));
    NodePtr node = replace(upstream, "/Looks/Old", "", shared);
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/Looks/Other", boundMaterial(stage, "/World/a"));
    const AssignWork before = getWork(node);
    EXPECT_GE(before.walks, 1u);

    setString(upstream, kUSDAssignMaterialParamPrimPattern, "/World/plain");
    stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const AssignWork moved = getWork(node);
    EXPECT_GT(moved.walks, before.walks);
    EXPECT_EQ("/materials/Material1", boundMaterial(stage, "/World/a"));
    EXPECT_EQ("/Looks/Other", boundMaterial(stage, "/World/plain"));
}

namespace {
// A mesh bound to /Looks/Old beside a payload whose mesh the root layer binds to /Looks/Old2.
const char* const kReplacePayload = "#usda 1.0\n"
                                    "def Xform \"World\"\n{\n"
                                    "    def Mesh \"a\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                                    "        rel material:binding = </Looks/Old>\n    }\n"
                                    "    def Xform \"building\" (\n        prepend payload = @./building.usda@\n    )\n    {\n"
                                    "        over \"m\" (\n            prepend apiSchemas = [\"MaterialBindingAPI\"]\n        )\n        {\n"
                                    "            rel material:binding = </Looks/Old2>\n        }\n    }\n"
                                    "}\n"
                                    "def Scope \"Looks\"\n{\n"
                                    "    def Material \"Old\"\n    {\n    }\n"
                                    "    def Material \"Old2\"\n    {\n    }\n"
                                    "    def Material \"New\"\n    {\n    }\n}\n";

const char* const kReplacePayloadBuilding = "#usda 1.0\n"
                                            "(\n    defaultPrim = \"Building\"\n)\n"
                                            "def Xform \"Building\"\n{\n"
                                            "    def Mesh \"m\"\n    {\n    }\n}\n";
} // anonymous namespace

TEST_F(USDAssignMaterialTest, ReplaceLeavesTheBindingsOfAnUnloadedPayload)
{
    writeFile("building.usda", kReplacePayloadBuilding);
    NodePtr reader = asset(kReplacePayload);
    ASSERT_TRUE(bool(reader));
    NodePtr node = replace(reader, "/Looks/Old /Looks/Old2", "/Looks/New");
    ASSERT_TRUE(bool(node));

    const SceneEvaluationContext unloaded(SceneEvaluationContext::makeId(), std::make_shared<const SceneLoadSet>(SceneLoadSet::none()));
    PXR_NS::UsdStageRefPtr stage = compose(node, unloaded);
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/Looks/New", boundMaterial(stage, "/World/a"));
    EXPECT_EQ("/Looks/Old2", boundMaterial(stage, "/World/building/m"));
    int type = 0;
    QString message = getMessage(node, &type);
    EXPECT_TRUE(message.contains(QString::fromUtf8("/Looks/Old2"))) << message.toStdString();
    const AssignWork before = getWork(node);
    EXPECT_GE(before.walks, 1u);

    const SceneEvaluationContext loaded(SceneEvaluationContext::makeId(), SceneLoadSet::everything());
    stage = compose(node, loaded);
    ASSERT_TRUE(bool(stage));
    const AssignWork after = getWork(node);
    EXPECT_GT(after.walks, before.walks);
    EXPECT_EQ("/Looks/New", boundMaterial(stage, "/World/a"));
    EXPECT_EQ("/Looks/New", boundMaterial(stage, "/World/building/m"));
    message = getMessage(node, &type);
    EXPECT_FALSE(message.contains(QString::fromUtf8("/Looks/Old2"))) << message.toStdString();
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
