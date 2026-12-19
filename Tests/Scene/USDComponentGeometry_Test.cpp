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

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoGroup.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDComponentGeometry.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#include <pxr/usd/usdGeom/subset.h>

NATRON_NAMESPACE_USING

namespace {
const char* const kRender = "#usda 1.0\n"
                            "def Xform \"chair\" (\n    kind = \"assembly\"\n)\n{\n"
                            "    def Xform \"seat\" (\n        kind = \"component\"\n    )\n    {\n"
                            "        def Mesh \"cushion\"\n        {\n        }\n"
                            "    }\n}\n";
// /chair/hero holds kPayloadSource through a payload; /chair/base is outside it.
const char* const kPayloadShot = "#usda 1.0\n"
                                 "def Xform \"chair\"\n{\n"
                                 "    def Xform \"hero\" (\n        prepend payload = @./source.usda@</src>\n    )\n    {\n    }\n"
                                 "    def Mesh \"base\"\n    {\n    }\n}\n";
const char* const kPayloadSource = "#usda 1.0\n"
                                   "def Xform \"src\"\n{\n"
                                   "    def Mesh \"seat\"\n    {\n    }\n}\n";
const char* const kProxy = "#usda 1.0\n"
                           "def Xform \"chairProxy\"\n{\n"
                           "    def Mesh \"box\"\n    {\n    }\n}\n";
const char* const kSimProxy = "#usda 1.0\n"
                              "def Xform \"chairSim\"\n{\n"
                              "    def Mesh \"hull\"\n    {\n    }\n}\n";

std::vector<PXR_NS::SdfPath>
meshPathsUnder(const PXR_NS::UsdStageRefPtr& stage,
               const char* root)
{
    std::vector<PXR_NS::SdfPath> paths;
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(root));

    if (prim) {
        for (const PXR_NS::UsdPrim& descendant : PXR_NS::UsdPrimRange(prim)) {
            if (descendant.IsA<PXR_NS::UsdGeomMesh>()) {
                paths.push_back(descendant.GetPath());
            }
        }
    }

    return paths;
}

PXR_NS::TfToken
kindOf(const PXR_NS::UsdStageRefPtr& stage,
       const char* path)
{
    PXR_NS::TfToken kind;

    PXR_NS::UsdModelAPI(stage->GetPrimAtPath(PXR_NS::SdfPath(path))).GetKind(&kind);

    return kind;
}

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}
} // anonymous namespace

class USDComponentGeometryTest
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

    // The layer the node emitted for an evaluation in context.
    static PXR_NS::SdfLayerRefPtr evaluateLayer(const NodePtr& node,
                                                const SceneEvaluationContext& context)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0), context), &payload, &error))
            << error;
        const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);

        return layers.empty() ? PXR_NS::SdfLayerRefPtr() : layers.back().layer;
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

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node));

        return node;
    }

    NodePtr reading(const char* name,
                    const char* text)
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8(name));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(text);
        file.close();

        NodePtr reader = make(PLUGINID_NATRON_USDREAD);
        KnobFile* knob = reader ? dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get()) : NULL;
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(path.toStdString());
        }

        return reader;
    }

    // A grid, optionally grouped, into a GeoToUSD, into the component node's Render input.
    NodePtr gridComponent(bool grouped)
    {
        NodePtr grid = make(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr toUSD = make(PLUGINID_NATRON_GEOTOUSD);
        NodePtr component = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);

        EXPECT_TRUE(grid && toUSD && component);
        if (!(grid && toUSD && component)) {
            return NodePtr();
        }
        KnobChoice* type = dynamic_cast<KnobChoice*>(grid->getKnobByName(kGeoPrimitiveParamType).get());
        EXPECT_TRUE(type != NULL);
        if (type) {
            type->setValueFromID("grid", 0);
        }
        NodePtr source = grid;
        if (grouped) {
            NodePtr group = make(PLUGINID_NATRON_GEOGROUP);
            EXPECT_TRUE(bool(group));
            if (group) {
                setString(group, kGeoGroupParamGroupName, "sel");
                KnobChoice* groupType = dynamic_cast<KnobChoice*>(group->getKnobByName(kGeoGroupParamGroupType).get());
                KnobBool* usePattern = dynamic_cast<KnobBool*>(group->getKnobByName(kGeoGroupParamUsePattern).get());
                EXPECT_TRUE(groupType && usePattern);
                if (groupType && usePattern) {
                    groupType->setValueFromID("primitives", 0);
                    usePattern->setValue(true);
                }
                setString(group, kGeoGroupParamPattern, "0");
                connectNodes(grid, group, 0, true);
                source = group;
            }
        }
        connectNodes(source, toUSD, kGeoToUSDInputGeometry, true);
        connectNodes(toUSD, component, kUSDComponentGeometryInputRender, true);

        return component;
    }

    QTemporaryDir _dir;
};

TEST_F(USDComponentGeometryTest, GeoToUSDGridLandsUnderAssetGeo)
{
    NodePtr component = gridComponent(false);
    ASSERT_TRUE(bool(component));

    const ScenePayload payload = evaluate(component);
    SceneQueryPool::Lease lease;
    std::string error;
    lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;

    EXPECT_EQ("Xform", stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET")).GetTypeName().GetString());
    EXPECT_EQ("Scope", stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo")).GetTypeName().GetString());
    EXPECT_EQ(1u, meshPathsUnder(stage, "/ASSET/geo").size());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/geo")).IsValid());

    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);
    ASSERT_EQ(1u, layers.size());
    EXPECT_EQ((int)SceneComponentPart::eComponentPartGeometry, (int)layers[0].componentPart.part);
    EXPECT_EQ(component->getScriptName_mt_safe(), layers[0].componentPart.variantName);
}

TEST_F(USDComponentGeometryTest, ProxyInputSplitsPurposes)
{
    NodePtr render = reading("render.usda", kRender);
    NodePtr proxy = reading("proxy.usda", kProxy);
    NodePtr simProxy = reading("simproxy.usda", kSimProxy);
    NodePtr component = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);
    ASSERT_TRUE(render && proxy && simProxy && component);
    EXPECT_TRUE(component->connectInput(render, kUSDComponentGeometryInputRender));
    EXPECT_TRUE(component->connectInput(proxy, kUSDComponentGeometryInputProxy));
    EXPECT_TRUE(component->connectInput(simProxy, kUSDComponentGeometryInputSimProxy));

    const ScenePayload payload = evaluate(component);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;

    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo/render/chair/seat/cushion")).IsValid());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo/proxy/chairProxy/box")).IsValid());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo/simproxy/chairSim/hull")).IsValid());
    EXPECT_EQ(PXR_NS::UsdGeomTokens->render, PXR_NS::UsdGeomImageable(stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo/render/chair/seat/cushion"))).ComputePurpose());
    EXPECT_EQ(PXR_NS::UsdGeomTokens->proxy, PXR_NS::UsdGeomImageable(stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo/proxy/chairProxy/box"))).ComputePurpose());
    EXPECT_EQ(PXR_NS::UsdGeomTokens->guide, PXR_NS::UsdGeomImageable(stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo/simproxy/chairSim/hull"))).ComputePurpose());
}

TEST_F(USDComponentGeometryTest, GroupsBecomeSubsetsUnderAsset)
{
    NodePtr component = gridComponent(true);
    ASSERT_TRUE(bool(component));

    const ScenePayload payload = evaluate(component);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;

    const std::vector<PXR_NS::SdfPath> meshes = meshPathsUnder(stage, "/ASSET/geo");
    ASSERT_EQ(1u, meshes.size());
    const PXR_NS::UsdGeomSubset subset(stage->GetPrimAtPath(meshes[0].AppendChild(PXR_NS::TfToken("sel"))));
    ASSERT_TRUE(static_cast<bool>(subset));
    PXR_NS::VtIntArray indices;
    EXPECT_TRUE(subset.GetIndicesAttr().Get(&indices));
    EXPECT_EQ(1u, indices.size());
}

TEST_F(USDComponentGeometryTest, KindsBelowRootCleared)
{
    NodePtr render = reading("render.usda", kRender);
    NodePtr component = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);
    ASSERT_TRUE(render && component);
    EXPECT_TRUE(component->connectInput(render, kUSDComponentGeometryInputRender));

    {
        const ScenePayload payload = evaluate(component);
        std::string error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        ASSERT_TRUE(bool(stage)) << error;

        EXPECT_TRUE(kindOf(stage, "/ASSET/geo/chair").IsEmpty());
        EXPECT_TRUE(kindOf(stage, "/ASSET/geo/chair/seat").IsEmpty());
        EXPECT_TRUE(message(component).contains(QString::fromUtf8("kind"))) << message(component).toStdString();
    }

    KnobBool* enforce = dynamic_cast<KnobBool*>(component->getKnobByName(kUSDComponentGeometryParamEnforceKindHierarchy).get());
    ASSERT_TRUE(enforce != NULL);
    enforce->setValue(false);
    const ScenePayload payload = evaluate(component);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    EXPECT_EQ(PXR_NS::KindTokens->assembly, kindOf(stage, "/ASSET/geo/chair"));
    EXPECT_EQ(PXR_NS::KindTokens->component, kindOf(stage, "/ASSET/geo/chair/seat"));
}

// A viewer that leaves a payload unloaded copies a partial geometry and names the payload; an
// evaluation that loads everything copies the whole. Neither reuses the other's layer, and the
// complete one leaves the viewer's warning in place unless it is a viewer evaluation.
TEST_F(USDComponentGeometryTest, GeometryKeysItsLayerOnTheLoadSet)
{
    reading("source.usda", kPayloadSource);
    NodePtr render = reading("shot.usda", kPayloadShot);
    NodePtr component = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);
    ASSERT_TRUE(render && component);
    EXPECT_TRUE(component->connectInput(render, kUSDComponentGeometryInputRender));
    const SceneEvaluationContext viewer(SceneEvaluationContext::makeId(), std::make_shared<const SceneLoadSet>(SceneLoadSet::none()));
    const PXR_NS::SdfPath seat("/ASSET/geo/chair/hero/seat");

    const PXR_NS::SdfLayerRefPtr partial = evaluateLayer(component, viewer);
    ASSERT_TRUE(bool(partial));
    EXPECT_TRUE(bool(partial->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo/chair/base"))));
    EXPECT_FALSE(bool(partial->GetPrimAtPath(seat)));
    EXPECT_TRUE(message(component).contains(QString::fromUtf8("/chair/hero"))) << message(component).toStdString();

    const PXR_NS::SdfLayerRefPtr complete = evaluateLayer(component, SceneEvaluationContext());
    ASSERT_TRUE(bool(complete));
    EXPECT_NE(get_pointer(partial), get_pointer(complete));
    EXPECT_TRUE(bool(complete->GetPrimAtPath(seat)));
    EXPECT_TRUE(message(component).contains(QString::fromUtf8("/chair/hero"))) << message(component).toStdString();

    const PXR_NS::SdfLayerRefPtr again = evaluateLayer(component, viewer);
    ASSERT_TRUE(bool(again));
    EXPECT_NE(get_pointer(complete), get_pointer(again));
    EXPECT_FALSE(bool(again->GetPrimAtPath(seat)));
    EXPECT_TRUE(message(component).contains(QString::fromUtf8("/chair/hero"))) << message(component).toStdString();

    const SceneEvaluationContext loaded(SceneEvaluationContext::makeId(), SceneLoadSet::everything());
    const PXR_NS::SdfLayerRefPtr full = evaluateLayer(component, loaded);
    ASSERT_TRUE(bool(full));
    EXPECT_TRUE(bool(full->GetPrimAtPath(seat)));
    EXPECT_FALSE(message(component).contains(QString::fromUtf8("/chair/hero"))) << message(component).toStdString();
}
