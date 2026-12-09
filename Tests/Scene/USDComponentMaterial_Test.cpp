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

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoToUSD.h"
#include "Engine/Nodes/Scene/SceneLook.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDBakeLook.h"
#include "Engine/Nodes/Scene/USDComponentGeometry.h"
#include "Engine/Nodes/Scene/USDComponentGeometryVariants.h"
#include "Engine/Nodes/Scene/USDComponentMaterial.h"
#include "Engine/Nodes/Scene/USDLayerBreak.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// The look's source: /chair with a seat holding a GeomSubset, legs, and the materials outside it.
const char* const kChairSource = "#usda 1.0\n"
                                 "def Xform \"chair\"\n{\n"
                                 "    def Mesh \"seat\"\n    {\n"
                                 "        int[] faceVertexCounts = [3, 3]\n"
                                 "        int[] faceVertexIndices = [0, 1, 2, 0, 2, 3]\n"
                                 "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                 "        def GeomSubset \"top\"\n        {\n"
                                 "            uniform token elementType = \"face\"\n"
                                 "            uniform token familyName = \"materialBind\"\n"
                                 "            int[] indices = [0]\n"
                                 "        }\n"
                                 "    }\n"
                                 "    def Mesh \"legs\"\n    {\n    }\n"
                                 "}\n"
                                 "def Scope \"materials\"\n{\n"
                                 "    def Material \"Cloth\"\n    {\n    }\n"
                                 "    def Material \"Wood\"\n    {\n    }\n"
                                 "    def Material \"Metal\"\n    {\n    }\n"
                                 "}\n";

// Geometry holding its own material, for a look taken from the component itself.
const char* const kChairWithMaterial = "#usda 1.0\n"
                                       "def Xform \"chair\"\n{\n"
                                       "    def Mesh \"seat\"\n    {\n    }\n"
                                       "}\n"
                                       "def Scope \"mats\"\n{\n"
                                       "    def Material \"Cloth\"\n    {\n    }\n"
                                       "}\n";

const char* const kSeatWithTop = "        def Mesh \"seat\"\n        {\n"
                                 "            int[] faceVertexCounts = [3, 3]\n"
                                 "            int[] faceVertexIndices = [0, 1, 2, 0, 2, 3]\n"
                                 "            point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                 "            def GeomSubset \"top\"\n            {\n"
                                 "                uniform token elementType = \"face\"\n"
                                 "                uniform token familyName = \"materialBind\"\n"
                                 "                int[] indices = [0]\n"
                                 "            }\n"
                                 "        }\n";

// A root prim named root holding body, for the Render or Proxy input.
std::string
geometry(const char* root,
         const std::string& body)
{
    return std::string("#usda 1.0\ndef Xform \"") + root + "\"\n{\n" + body + "}\n";
}

std::string
chairGeometry(const char* root)
{
    return geometry(root, std::string(kSeatWithTop) + "    def Mesh \"legs\"\n    {\n    }\n");
}

const std::string kProxy = geometry("chairProxy", "    def Mesh \"box\"\n    {\n    }\n");

// The stool shape: the seat sits under legs rather than beside it.
const std::string kStool = geometry("stool",
                                    std::string("    def Xform \"legs\"\n    {\n") + kSeatWithTop + "    }\n");

void
setString(const NodePtr& node,
          const char* name,
          const std::string& value)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    ASSERT_TRUE(knob != NULL) << name;
    knob->setValue(value);
}

// A look made apart from any component: /chair/mesh_0, as GeoToUSD names a mesh, and a material.
const char* const kMeshLookSource = "#usda 1.0\n"
                                    "def Xform \"chair\"\n{\n"
                                    "    def Mesh \"mesh_0\"\n    {\n    }\n"
                                    "}\n"
                                    "def Scope \"materials\"\n{\n"
                                    "    def Material \"Cloth\"\n    {\n    }\n"
                                    "}\n";

void
setMatchBy(const NodePtr& node,
           LookMatchEnum matchBy)
{
    KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDComponentMaterialParamMatchBy).get());

    ASSERT_TRUE(knob != NULL);
    knob->setValue((int)matchBy);
}

std::string
boundMaterial(const PXR_NS::UsdStageRefPtr& stage,
              const char* path)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));

    EXPECT_TRUE(bool(prim)) << path;
    if (!prim) {
        return std::string();
    }
    const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial();

    return material ? material.GetPath().GetString() : std::string();
}
} // anonymous namespace

class USDComponentMaterialTest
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

    static QString message(const NodePtr& node,
                           int* type)
    {
        QString text;

        *type = 0;
        if (node->hasPersistentMessage()) {
            node->getPersistentMessage(&text, type, false);
        }

        return text;
    }

    NodePtr make(const char* pluginID)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node));

        return node;
    }

    NodePtr after(const char* pluginID,
                  const NodePtr& input)
    {
        NodePtr node = make(pluginID);

        if (node && input) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    NodePtr reading(const char* name,
                    const std::string& text)
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8(name));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(text.c_str());
        file.close();

        NodePtr reader = make(PLUGINID_NATRON_USDREAD);
        KnobFile* knob = reader ? dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get()) : NULL;
        EXPECT_TRUE(knob != NULL);
        if (knob) {
            knob->setValue(path.toStdString());
        }

        return reader;
    }

    NodePtr assign(const NodePtr& input,
                   const char* pattern,
                   const char* materialPath)
    {
        NodePtr node = after(PLUGINID_NATRON_USDASSIGNMATERIAL, input);

        if (node) {
            setString(node, kUSDAssignMaterialParamPrimPattern, pattern);
            setString(node, kUSDAssignMaterialParamMaterialPath, materialPath);
        }

        return node;
    }

    // The /chair source with seat bound to seatMaterial, legs to Wood and the seat's top subset to
    // Metal, baked by USDBakeLook at /chair.
    NodePtr chairLook(const char* seatMaterial)
    {
        NodePtr source = reading((std::string("source-") + seatMaterial + ".usda").c_str(), kChairSource);
        NodePtr seat = assign(source, "/chair/seat", (std::string("/materials/") + seatMaterial).c_str());
        NodePtr legs = assign(seat, "/chair/legs", "/materials/Wood");
        NodePtr top = assign(legs, "/chair/seat/top", "/materials/Metal");
        NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, after(PLUGINID_NATRON_USDLAYERBREAK, top));

        EXPECT_TRUE(bool(bake));
        if (bake) {
            setString(bake, kUSDBakeLookParamRootPrim, "/chair");
        }

        return bake;
    }

    // A USDComponentGeometry with render and proxy, when not empty, read into its inputs.
    NodePtr component(const std::string& render,
                      const std::string& proxy)
    {
        NodePtr node = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);

        EXPECT_TRUE(bool(node));
        if (!node) {
            return node;
        }
        EXPECT_TRUE(node->connectInput(reading("render.usda", render), kUSDComponentGeometryInputRender));
        if (!proxy.empty()) {
            EXPECT_TRUE(node->connectInput(reading("proxy.usda", proxy), kUSDComponentGeometryInputProxy));
        }

        return node;
    }

    // A USDComponentMaterial on scene applying look, as the variant variantName.
    NodePtr material(const NodePtr& scene,
                     const NodePtr& look,
                     const char* variantName)
    {
        NodePtr node = make(PLUGINID_NATRON_USDCOMPONENTMATERIAL);

        if (node) {
            EXPECT_TRUE(node->connectInput(scene, kUSDComponentMaterialInputScene));
            EXPECT_TRUE(node->connectInput(look, kUSDComponentMaterialInputLook));
            setString(node, kUSDComponentMaterialParamVariantName, variantName);
        }

        return node;
    }

    // A GeoPrimitive of type primitive converted to USD by a GeoToUSD under pathPrefix.
    NodePtr primitiveGeometry(const char* primitive,
                              const char* pathPrefix)
    {
        NodePtr source = make(PLUGINID_NATRON_GEOPRIMITIVE);
        NodePtr toUSD = after(PLUGINID_NATRON_GEOTOUSD, source);
        KnobChoice* type = source ? dynamic_cast<KnobChoice*>(source->getKnobByName(kGeoPrimitiveParamType).get()) : NULL;

        EXPECT_TRUE(type != NULL);
        if (!toUSD || !type) {
            return NodePtr();
        }
        type->setValueFromID(primitive, 0);
        setString(toUSD, kGeoToUSDParamPathPrefix, pathPrefix);

        return toUSD;
    }

    // A USDComponentGeometryVariants with the geometry variants box, a cube under boxPrefix, and
    // sphere, a sphere under spherePrefix, each on the Render input and, with proxy, on the Proxy
    // input too.
    NodePtr boxAndSphere(const char* boxPrefix,
                         const char* spherePrefix,
                         bool proxy)
    {
        NodePtr variants = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRYVARIANTS);
        const char* const names[] = { "box", "sphere" };
        const char* const primitives[] = { "cube", "sphere" };
        const char* const prefixes[] = { boxPrefix, spherePrefix };

        for (int i = 0; i < 2; ++i) {
            NodePtr geometry = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);
            NodePtr render = primitiveGeometry(primitives[i], prefixes[i]);
            if (!variants || !geometry || !render) {
                return NodePtr();
            }
            EXPECT_TRUE(geometry->connectInput(render, kUSDComponentGeometryInputRender));
            if (proxy) {
                EXPECT_TRUE(geometry->connectInput(primitiveGeometry(primitives[i], prefixes[i]), kUSDComponentGeometryInputProxy));
            }
            setString(geometry, kUSDComponentGeometryParamVariantName, names[i]);
            EXPECT_TRUE(variants->connectInput(geometry, i));
        }

        return variants;
    }

    // kMeshLookSource with /chair/mesh_0 bound to Cloth, baked by USDBakeLook at /chair.
    NodePtr meshLook()
    {
        NodePtr bound = assign(reading("mesh-look.usda", kMeshLookSource), "/chair/mesh_0", "/materials/Cloth");
        NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, after(PLUGINID_NATRON_USDLAYERBREAK, bound));

        EXPECT_TRUE(bool(bake));
        if (bake) {
            setString(bake, kUSDBakeLookParamRootPrim, "/chair");
        }

        return bake;
    }

    // payload composed with the variant geoVariant of the variant set geoSet on /ASSET selected.
    static PXR_NS::UsdStageRefPtr composeWith(const ScenePayload& payload,
                                              const char* geoVariant,
                                              const char* geoSet)
    {
        const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);

        EXPECT_TRUE(bool(stage));
        if (!stage) {
            return stage;
        }
        stage->SetEditTarget(stage->GetSessionLayer());
        PXR_NS::UsdVariantSet geo = stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET")).GetVariantSets().GetVariantSet(geoSet);
        EXPECT_TRUE(geo.SetVariantSelection(geoVariant)) << geoVariant;

        return stage;
    }

    // The material bound to path in payload composed with the geo variant geoVariant selected.
    static std::string boundWith(const ScenePayload& payload,
                                 const char* geoVariant,
                                 const char* path,
                                 const char* geoSet = "geo")
    {
        const PXR_NS::UsdStageRefPtr stage = composeWith(payload, geoVariant, geoSet);

        return stage ? boundMaterial(stage, path) : std::string();
    }

    // Whether payload composed with the geo variant geoVariant selected defines path.
    static bool definedWith(const ScenePayload& payload,
                            const char* geoVariant,
                            const char* path)
    {
        const PXR_NS::UsdStageRefPtr stage = composeWith(payload, geoVariant, "geo");
        const PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(path)) : PXR_NS::UsdPrim();

        return prim && prim.IsDefined();
    }

    // The geo variant selected on /ASSET in node's output.
    static std::string selectedGeoVariant(const NodePtr& node)
    {
        const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
        const PXR_NS::UsdPrim asset = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET")) : PXR_NS::UsdPrim();

        EXPECT_TRUE(bool(asset));

        return asset ? asset.GetVariantSets().GetVariantSet("geo").GetVariantSelection() : std::string();
    }

    // A USDComponentGeometryVariants with the geometry variants a and b, each the Render input of
    // a USDComponentGeometry read from aRender and bRender.
    NodePtr twoVariants(const std::string& aRender,
                        const std::string& bRender)
    {
        NodePtr variants = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRYVARIANTS);
        const char* const names[] = { "a", "b" };
        const char* const files[] = { "variant-a.usda", "variant-b.usda" };
        const std::string* const renders[] = { &aRender, &bRender };

        for (int i = 0; i < 2; ++i) {
            NodePtr geometry = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);
            if (!variants || !geometry) {
                return NodePtr();
            }
            EXPECT_TRUE(geometry->connectInput(reading(files[i], *renders[i]), kUSDComponentGeometryInputRender));
            setString(geometry, kUSDComponentGeometryParamVariantName, names[i]);
            EXPECT_TRUE(variants->connectInput(geometry, i));
        }

        return variants;
    }

    // The material node's own layer in payload, as text.
    static std::string materialLayerText(const ScenePayload& payload)
    {
        const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(SceneOps::stripContext(payload));
        std::string text;

        EXPECT_FALSE(layers.empty());
        if (!layers.empty() && layers.back().layer) {
            EXPECT_EQ((int)SceneComponentPart::eComponentPartMaterial, (int)layers.back().componentPart.part);
            layers.back().layer->ExportToString(&text);
        }

        return text;
    }

    QTemporaryDir _dir;
};

TEST_F(USDComponentMaterialTest, AssignChainBecomesMaterialVariant)
{
    NodePtr render = reading("render.usda", kChairWithMaterial);
    NodePtr geometry = make(PLUGINID_NATRON_USDCOMPONENTGEOMETRY);
    NodePtr assign = make(PLUGINID_NATRON_USDASSIGNMATERIAL);
    NodePtr material = make(PLUGINID_NATRON_USDCOMPONENTMATERIAL);
    ASSERT_TRUE(render && geometry && assign && material);
    EXPECT_TRUE(geometry->connectInput(render, kUSDComponentGeometryInputRender));
    EXPECT_TRUE(assign->connectInput(geometry, kUSDAssignMaterialInputScene));
    setString(assign, kUSDAssignMaterialParamPrimPattern, "/ASSET/geo/chair/seat");
    setString(assign, kUSDAssignMaterialParamMaterialPath, "/ASSET/geo/mats/Cloth");
    EXPECT_TRUE(material->connectInput(geometry, kUSDComponentMaterialInputScene));
    EXPECT_TRUE(material->connectInput(assign, kUSDComponentMaterialInputLook));
    setString(material, kUSDComponentMaterialParamVariantName, "cloth");

    const ScenePayload payload = evaluate(material);
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(payload);
    ASSERT_EQ((std::size_t)3, layers.size());

    EXPECT_EQ((int)SceneComponentPart::eComponentPartGeometry, (int)layers[0].componentPart.part);
    EXPECT_FALSE(layers[1].context);
    EXPECT_EQ((int)SceneComponentPart::eComponentPartMaterial, (int)layers[1].componentPart.part);
    EXPECT_EQ("mtl", layers[1].componentPart.variantSet);
    EXPECT_EQ("cloth", layers[1].componentPart.variantName);
    EXPECT_TRUE(layers[2].context);
    ASSERT_TRUE(bool(layers[1].layer));
    // USDAssignMaterial binds through a collection on the root prim, so the variant holds that
    // binding and the bound material rather than a spec on the seat.
    const PXR_NS::SdfPrimSpecHandle variant = layers[1].layer->GetPrimAtPath(PXR_NS::SdfPath("/ASSET{mtl=cloth}"));
    ASSERT_TRUE(bool(variant));
    bool variantBinds = false;
    for (const PXR_NS::SdfRelationshipSpecHandle& relationship : variant->GetRelationships()) {
        variantBinds = variantBinds || (relationship->GetName().rfind(PXR_NS::UsdShadeTokens->materialBinding.GetString(), 0) == 0);
    }
    EXPECT_TRUE(variantBinds);
    EXPECT_TRUE(bool(layers[1].layer->GetPrimAtPath(PXR_NS::SdfPath("/ASSET{mtl=cloth}mtl/Cloth"))));
    EXPECT_FALSE(bool(layers[1].layer->GetPrimAtPath(PXR_NS::SdfPath("/ASSET{mtl=cloth}geo/mats/Cloth"))));
    EXPECT_FALSE(bool(layers[1].layer->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/mtl/Cloth"))));

    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo/chair/seat")).IsValid());
    EXPECT_EQ("/ASSET/mtl/Cloth", boundMaterial(stage, "/ASSET/geo/chair/seat"));
}

TEST_F(USDComponentMaterialTest, BakedLookBindsRenderChairByPath)
{
    NodePtr node = material(component(chairGeometry("chair"), kProxy), chairLook("Cloth"), "cloth");
    ASSERT_TRUE(bool(node));

    const ScenePayload payload = evaluate(node);
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(SceneOps::stripContext(payload));
    ASSERT_FALSE(layers.empty());
    EXPECT_EQ((int)SceneComponentPart::eComponentPartMaterial, (int)layers.back().componentPart.part);
    EXPECT_EQ("cloth", layers.back().componentPart.variantName);

    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    EXPECT_EQ("cloth", stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET")).GetVariantSets().GetVariantSet("mtl").GetVariantSelection());
    EXPECT_EQ("/ASSET/mtl/Cloth", boundMaterial(stage, "/ASSET/geo/render/chair/seat"));
    EXPECT_EQ("/ASSET/mtl/Wood", boundMaterial(stage, "/ASSET/geo/render/chair/legs"));
    EXPECT_EQ("/ASSET/mtl/Metal", boundMaterial(stage, "/ASSET/geo/render/chair/seat/top"));
    EXPECT_EQ("", boundMaterial(stage, "/ASSET/geo/proxy/chairProxy/box"));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo/render/chair/mtl")).IsValid());

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_NE((int)eMessageTypeWarning, type) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, MaterialsLandOnceForEveryMatch)
{
    NodePtr node = material(component(chairGeometry("chair"), chairGeometry("chair")), chairLook("Cloth"), "cloth");
    ASSERT_TRUE(bool(node));

    const ScenePayload payload = evaluate(node);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    for (const char* purpose : { "render", "proxy" }) {
        const std::string chair = std::string("/ASSET/geo/") + purpose + "/chair";
        EXPECT_EQ("/ASSET/mtl/Cloth", boundMaterial(stage, (chair + "/seat").c_str())) << purpose;
        EXPECT_EQ("/ASSET/mtl/Metal", boundMaterial(stage, (chair + "/seat/top").c_str())) << purpose;
        EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath(chair + "/mtl")).IsValid()) << purpose;
    }
    std::size_t materials = 0;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        materials += prim.IsA<PXR_NS::UsdShadeMaterial>() ? 1 : 0;
    }
    EXPECT_EQ((std::size_t)3, materials);
}

TEST_F(USDComponentMaterialTest, NameModeBindsAnotherShape)
{
    NodePtr node = material(component(kStool, kProxy), chairLook("Cloth"), "cloth");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDComponentMaterialParamTargetPattern, "/ASSET/geo/render/stool");
    setMatchBy(node, eLookMatchName);

    const ScenePayload payload = evaluate(node);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    EXPECT_EQ("/ASSET/mtl/Cloth", boundMaterial(stage, "/ASSET/geo/render/stool/legs/seat"));
    EXPECT_EQ("/ASSET/mtl/Metal", boundMaterial(stage, "/ASSET/geo/render/stool/legs/seat/top"));
    EXPECT_EQ("/ASSET/mtl/Wood", boundMaterial(stage, "/ASSET/geo/render/stool/legs"));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo/render/stool/seat")).IsValid());

    // By path the same look finds none of the stool's prims.
    setMatchBy(node, eLookMatchPath);
    evaluate(node);
    int type = 0;
    const QString text = message(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8("/ASSET/geo/render/stool/seat"))) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, NameModeAmbiguityWarnsAndBindsAll)
{
    const std::string stools = geometry("stool",
                                        std::string("    def Xform \"legs\"\n    {\n") + kSeatWithTop + "    }\n" + "    def Xform \"back\"\n    {\n" + kSeatWithTop + "    }\n");
    NodePtr node = material(component(stools, std::string()), chairLook("Cloth"), "cloth");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDComponentMaterialParamTargetPattern, "/ASSET/geo/stool");
    setMatchBy(node, eLookMatchName);

    const ScenePayload payload = evaluate(node);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    EXPECT_EQ("/ASSET/mtl/Cloth", boundMaterial(stage, "/ASSET/geo/stool/legs/seat"));
    EXPECT_EQ("/ASSET/mtl/Cloth", boundMaterial(stage, "/ASSET/geo/stool/back/seat"));
    EXPECT_EQ("/ASSET/mtl/Metal", boundMaterial(stage, "/ASSET/geo/stool/back/seat/top"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8("/ASSET/geo/stool/legs/seat"))) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromUtf8("/ASSET/geo/stool/back/seat"))) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, NameModeUnmatchedBindingWarns)
{
    const std::string seatOnly = geometry("stool", kSeatWithTop);
    NodePtr node = material(component(seatOnly, std::string()), chairLook("Cloth"), "cloth");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDComponentMaterialParamTargetPattern, "/ASSET/geo/stool");
    setMatchBy(node, eLookMatchName);

    const ScenePayload payload = evaluate(node);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    EXPECT_EQ("/ASSET/mtl/Cloth", boundMaterial(stage, "/ASSET/geo/stool/seat"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8("/chair/legs"))) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, TargetPatternMatchingNothingWarns)
{
    NodePtr node = material(component(chairGeometry("chair"), std::string()), chairLook("Cloth"), "cloth");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDComponentMaterialParamTargetPattern, "/ASSET/geo//table");

    const ScenePayload payload = evaluate(node);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/mtl/Cloth")).IsValid());
    EXPECT_EQ("", boundMaterial(stage, "/ASSET/geo/chair/seat"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8("/ASSET/geo//table"))) << text.toStdString();
    EXPECT_FALSE(text.contains(QString::fromUtf8("/chair/seat"))) << text.toStdString();
    EXPECT_FALSE(text.contains(QString::fromUtf8("lands by"))) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, DefaultPatternKeepsTheOutermostMatch)
{
    const std::string nested = geometry("chair", std::string(kSeatWithTop) + "    def Xform \"chair\"\n    {\n    }\n");
    NodePtr node = material(component(nested, kProxy), chairLook("Cloth"), "cloth");
    ASSERT_TRUE(bool(node));

    const ScenePayload payload = evaluate(node);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    EXPECT_EQ("/ASSET/mtl/Cloth", boundMaterial(stage, "/ASSET/geo/render/chair/seat"));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/geo/render/chair/chair/seat")).IsValid());

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, MaterialsInsideTheRootLandInTheMaterialScope)
{
    const std::string source = "#usda 1.0\n"
                               "def Xform \"chair\"\n{\n"
        + std::string(kSeatWithTop)
        + "    def Mesh \"legs\"\n    {\n    }\n"
          "    def Scope \"Materials\"\n    {\n"
          "        def Material \"Cloth\"\n        {\n        }\n"
          "    }\n"
          "    def Xform \"trim\"\n    {\n"
          "        def Material \"Paint\"\n        {\n        }\n"
          "    }\n"
          "}\n"
          "def Scope \"materials\"\n{\n"
          "    def Material \"Cloth\"\n    {\n    }\n"
          "}\n";
    NodePtr seat = assign(reading("inside.usda", source), "/chair/seat", "/chair/Materials/Cloth");
    NodePtr legs = assign(seat, "/chair/legs", "/materials/Cloth");
    NodePtr top = assign(legs, "/chair/seat/top", "/chair/trim/Paint");
    NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, after(PLUGINID_NATRON_USDLAYERBREAK, top));
    ASSERT_TRUE(bool(bake));
    setString(bake, kUSDBakeLookParamRootPrim, "/chair");
    NodePtr node = material(component(chairGeometry("chair"), std::string()), bake, "cloth");
    ASSERT_TRUE(bool(node));

    const ScenePayload payload = evaluate(node);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    // The material moved into the look's own mtl scope keeps its name; the other Cloth is numbered.
    EXPECT_EQ("/ASSET/mtl/Cloth", boundMaterial(stage, "/ASSET/geo/chair/legs"));
    EXPECT_EQ("/ASSET/mtl/Cloth_1", boundMaterial(stage, "/ASSET/geo/chair/seat"));
    EXPECT_EQ("/ASSET/mtl/Paint", boundMaterial(stage, "/ASSET/geo/chair/seat/top"));
    for (const char* stray : { "/ASSET/Materials", "/ASSET/trim", "/ASSET/seat", "/ASSET/geo/chair/Materials", "/ASSET/geo/chair/trim" }) {
        EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath(stray)).IsValid()) << stray;
    }

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8("/ASSET/mtl/Cloth_1"))) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, NameModeSharedPrimTakesTheFirstLookPrim)
{
    const char* const source = "#usda 1.0\n"
                               "def Xform \"chair\"\n{\n"
                               "    def Mesh \"seat\"\n    {\n    }\n"
                               "    def Xform \"back\"\n    {\n"
                               "        def Mesh \"seat\"\n        {\n        }\n"
                               "    }\n"
                               "}\n"
                               "def Scope \"materials\"\n{\n"
                               "    def Material \"Cloth\"\n    {\n    }\n"
                               "    def Material \"Wood\"\n    {\n    }\n"
                               "}\n";
    NodePtr seat = assign(reading("shared.usda", source), "/chair/seat", "/materials/Cloth");
    NodePtr back = assign(seat, "/chair/back/seat", "/materials/Wood");
    NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, after(PLUGINID_NATRON_USDLAYERBREAK, back));
    ASSERT_TRUE(bool(bake));
    setString(bake, kUSDBakeLookParamRootPrim, "/chair");
    NodePtr node = material(component(geometry("stool", "    def Mesh \"seat\"\n    {\n    }\n"), std::string()), bake, "cloth");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDComponentMaterialParamTargetPattern, "/ASSET/geo/stool");
    setMatchBy(node, eLookMatchName);

    const ScenePayload payload = evaluate(node);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    // /chair/back/seat sorts before /chair/seat.
    EXPECT_EQ("/ASSET/mtl/Wood", boundMaterial(stage, "/ASSET/geo/stool/seat"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8("/ASSET/geo/stool/seat takes the bindings of /chair/back/seat, not those of /chair/seat"))) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, NameModeSubsetNeedsItsParentMatched)
{
    const std::string bench = std::string("    def Mesh \"bench\"\n    {\n"
                                          "        int[] faceVertexCounts = [3, 3]\n"
                                          "        int[] faceVertexIndices = [0, 1, 2, 0, 2, 3]\n"
                                          "        point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]\n"
                                          "        def GeomSubset \"top\"\n        {\n"
                                          "            uniform token elementType = \"face\"\n"
                                          "            uniform token familyName = \"materialBind\"\n"
                                          "            int[] indices = [0]\n"
                                          "        }\n"
                                          "    }\n");
    NodePtr node = material(component(geometry("stool", std::string(kSeatWithTop) + bench), std::string()), chairLook("Cloth"), "cloth");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDComponentMaterialParamTargetPattern, "/ASSET/geo/stool");
    setMatchBy(node, eLookMatchName);

    const ScenePayload payload = evaluate(node);
    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    EXPECT_EQ("/ASSET/mtl/Metal", boundMaterial(stage, "/ASSET/geo/stool/seat/top"));
    EXPECT_EQ("", boundMaterial(stage, "/ASSET/geo/stool/bench/top"));
    EXPECT_EQ("", boundMaterial(stage, "/ASSET/geo/stool/bench"));
}

TEST_F(USDComponentMaterialTest, MissingPrimsWarnWithTheTargets)
{
    NodePtr node = material(component(geometry("chair", "    def Mesh \"legs\"\n    {\n    }\n"), kProxy), chairLook("Cloth"), "cloth");
    ASSERT_TRUE(bool(node));

    evaluate(node);
    int type = 0;
    const QString text = message(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(text.contains(QString::fromUtf8("/ASSET/geo/render/chair/seat"))) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromUtf8("/ASSET/geo//chair"))) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, TwoNodesTwoVariants)
{
    NodePtr geometryNode = component(chairGeometry("chair"), kProxy);
    NodePtr cloth = material(geometryNode, chairLook("Cloth"), "cloth");
    ASSERT_TRUE(bool(cloth));
    NodePtr wood = material(cloth, chairLook("Wood"), "wood");
    ASSERT_TRUE(bool(wood));

    const ScenePayload payload = evaluate(wood);
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(SceneOps::stripContext(payload));
    ASSERT_GE(layers.size(), (std::size_t)3);
    EXPECT_EQ("cloth", layers[layers.size() - 2].componentPart.variantName);
    EXPECT_EQ("wood", layers[layers.size() - 1].componentPart.variantName);

    std::string error;
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    ASSERT_TRUE(bool(stage)) << error;
    const PXR_NS::UsdVariantSet variantSet = stage->GetPrimAtPath(PXR_NS::SdfPath("/ASSET")).GetVariantSets().GetVariantSet("mtl");
    EXPECT_EQ((std::size_t)2, variantSet.GetVariantNames().size());
    // The later node's selection is the stronger one.
    EXPECT_EQ("wood", variantSet.GetVariantSelection());
    EXPECT_EQ("/ASSET/mtl/Wood", boundMaterial(stage, "/ASSET/geo/render/chair/seat"));
}

TEST_F(USDComponentMaterialTest, LookFileFromBakeLookApplies)
{
    NodePtr bake = chairLook("Cloth");
    ASSERT_TRUE(bool(bake));
    const PXR_NS::UsdStageRefPtr baked = SceneOps::compose(evaluate(bake));
    ASSERT_TRUE(bool(baked));
    const std::string lookPath = _dir.filePath(QString::fromUtf8("cloth.usda")).toStdString();
    ASSERT_TRUE(baked->Export(lookPath));

    NodePtr node = make(PLUGINID_NATRON_USDCOMPONENTMATERIAL);
    ASSERT_TRUE(bool(node));
    EXPECT_TRUE(node->connectInput(component(chairGeometry("chair"), kProxy), kUSDComponentMaterialInputScene));
    KnobFile* file = dynamic_cast<KnobFile*>(node->getKnobByName(kUSDComponentMaterialParamFile).get());
    ASSERT_TRUE(file != NULL);
    file->setValue(lookPath);
    setString(node, kUSDComponentMaterialParamVariantName, "cloth");

    {
        const ScenePayload payload = evaluate(node);
        std::string error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        ASSERT_TRUE(bool(stage)) << error;
        EXPECT_EQ("/ASSET/mtl/Cloth", boundMaterial(stage, "/ASSET/geo/render/chair/seat"));
        EXPECT_EQ("/ASSET/mtl/Metal", boundMaterial(stage, "/ASSET/geo/render/chair/seat/top"));
    }

    // Without a variant name the look is authored plainly.
    setString(node, kUSDComponentMaterialParamVariantName, "");
    const std::vector<SceneLayerEntry> layers = SceneOps::getLayers(evaluate(node));
    ASSERT_GE(layers.size(), (std::size_t)2);
    const SceneLayerEntry& plain = layers.back();
    EXPECT_FALSE(plain.context);
    EXPECT_EQ((int)SceneComponentPart::eComponentPartMaterial, (int)plain.componentPart.part);
    EXPECT_TRUE(plain.componentPart.variantName.empty());
    ASSERT_TRUE(bool(plain.layer));
    EXPECT_TRUE(bool(plain.layer->GetPrimAtPath(PXR_NS::SdfPath("/ASSET/mtl/Cloth"))));
}

TEST_F(USDComponentMaterialTest, SharedLeafBindsEveryGeometryVariant)
{
    NodePtr node = material(boxAndSphere("/box/chair", "/sphere/chair", false), meshLook(), "cloth");
    ASSERT_TRUE(bool(node));

    const ScenePayload payload = evaluate(node);
    EXPECT_EQ("/ASSET/mtl/Cloth", boundWith(payload, "box", "/ASSET/geo/box/chair/mesh_0"));
    EXPECT_EQ("/ASSET/mtl/Cloth", boundWith(payload, "sphere", "/ASSET/geo/sphere/chair/mesh_0"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_NE((int)eMessageTypeWarning, type) << text.toStdString();
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, LeafInOneGeometryVariantBindsItWithoutWarning)
{
    NodePtr node = material(boxAndSphere("/box/chair", "/sphere/stool", false), meshLook(), "cloth");
    ASSERT_TRUE(bool(node));

    const ScenePayload payload = evaluate(node);
    EXPECT_EQ("/ASSET/mtl/Cloth", boundWith(payload, "box", "/ASSET/geo/box/chair/mesh_0"));
    EXPECT_EQ("", boundWith(payload, "sphere", "/ASSET/geo/sphere/stool/mesh_0"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_NE((int)eMessageTypeWarning, type) << text.toStdString();
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, PatternMatchingNoGeometryVariantWarnsOnce)
{
    NodePtr node = material(boxAndSphere("/box", "/sphere", false), meshLook(), "cloth");
    ASSERT_TRUE(bool(node));

    const ScenePayload payload = evaluate(node);
    EXPECT_EQ("", boundWith(payload, "box", "/ASSET/geo/box/mesh_0"));
    EXPECT_EQ("", boundWith(payload, "sphere", "/ASSET/geo/sphere/mesh_0"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_EQ(1, (int)text.count(QString::fromUtf8("/ASSET/geo//chair"))) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, RenderPatternBindsEveryGeometryVariant)
{
    NodePtr node = material(boxAndSphere("/box", "/sphere", true), meshLook(), "cloth");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDComponentMaterialParamTargetPattern, "/ASSET/geo/render/*");

    const ScenePayload payload = evaluate(node);
    EXPECT_EQ("/ASSET/mtl/Cloth", boundWith(payload, "box", "/ASSET/geo/render/box/mesh_0"));
    EXPECT_EQ("/ASSET/mtl/Cloth", boundWith(payload, "sphere", "/ASSET/geo/render/sphere/mesh_0"));
    EXPECT_EQ("", boundWith(payload, "box", "/ASSET/geo/proxy/box/mesh_0"));
    EXPECT_EQ("", boundWith(payload, "sphere", "/ASSET/geo/proxy/sphere/mesh_0"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_NE((int)eMessageTypeWarning, type) << text.toStdString();
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, NameModeBindsEveryGeometryVariant)
{
    NodePtr node = material(boxAndSphere("/box", "/sphere/deep", false), meshLook(), "cloth");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDComponentMaterialParamTargetPattern, "/ASSET/geo/*");
    setMatchBy(node, eLookMatchName);

    const ScenePayload payload = evaluate(node);
    EXPECT_EQ("/ASSET/mtl/Cloth", boundWith(payload, "box", "/ASSET/geo/box/mesh_0"));
    EXPECT_EQ("/ASSET/mtl/Cloth", boundWith(payload, "sphere", "/ASSET/geo/sphere/deep/mesh_0"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_NE((int)eMessageTypeWarning, type) << text.toStdString();
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, WorkingVariantLeavesTheLookUnchanged)
{
    NodePtr variants = boxAndSphere("/box/chair", "/sphere/chair", false);
    NodePtr node = material(variants, meshLook(), "cloth");
    ASSERT_TRUE(variants && node);
    KnobChoice* working = dynamic_cast<KnobChoice*>(variants->getKnobByName(kUSDComponentGeometryVariantsParamWorkingVariant).get());
    ASSERT_TRUE(working != NULL);
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption("box", "box", ""));
    options.push_back(ChoiceOption("sphere", "sphere", ""));
    working->populateChoices(options);

    working->setValue(0);
    ASSERT_EQ("box", selectedGeoVariant(variants));
    const std::string withBox = materialLayerText(evaluate(node));
    working->setValue(1);
    ASSERT_EQ("sphere", selectedGeoVariant(variants));
    const ScenePayload payload = evaluate(node);
    const std::string withSphere = materialLayerText(payload);

    EXPECT_FALSE(withBox.empty());
    EXPECT_EQ(withBox, withSphere);
    EXPECT_EQ("/ASSET/mtl/Cloth", boundWith(payload, "box", "/ASSET/geo/box/chair/mesh_0"));
    EXPECT_EQ("/ASSET/mtl/Cloth", boundWith(payload, "sphere", "/ASSET/geo/sphere/chair/mesh_0"));
}

TEST_F(USDComponentMaterialTest, RenamedGeometryVariantSetBindsEveryVariant)
{
    NodePtr variants = boxAndSphere("/box/chair", "/sphere/chair", false);
    ASSERT_TRUE(bool(variants));
    setString(variants, kUSDComponentGeometryVariantsParamVariantSet, "shape");
    NodePtr node = material(variants, meshLook(), "cloth");
    ASSERT_TRUE(bool(node));

    const ScenePayload payload = evaluate(node);
    EXPECT_EQ("/ASSET/mtl/Cloth", boundWith(payload, "box", "/ASSET/geo/box/chair/mesh_0", "shape"));
    EXPECT_EQ("/ASSET/mtl/Cloth", boundWith(payload, "sphere", "/ASSET/geo/sphere/chair/mesh_0", "shape"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_NE((int)eMessageTypeWarning, type) << text.toStdString();
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, LookDefiningGeometryDefinesNothingInTheOtherVariant)
{
    const std::string look = "#usda 1.0\n"
                             "def Xform \"chair\"\n{\n"
                             "    def Mesh \"mesh_0\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                             "        rel material:binding = </materials/Cloth>\n"
                             "    }\n"
                             "}\n"
                             "def Scope \"materials\"\n{\n"
                             "    def Material \"Cloth\"\n    {\n    }\n"
                             "}\n";
    NodePtr node = material(boxAndSphere("/box/chair", "/sphere/chair", false), reading("def-look.usda", look), "cloth");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDComponentMaterialParamSourceRoot, "/chair");

    const ScenePayload payload = evaluate(node);
    EXPECT_EQ("/ASSET/mtl/Cloth", boundWith(payload, "box", "/ASSET/geo/box/chair/mesh_0"));
    EXPECT_EQ("/ASSET/mtl/Cloth", boundWith(payload, "sphere", "/ASSET/geo/sphere/chair/mesh_0"));
    EXPECT_TRUE(definedWith(payload, "box", "/ASSET/mtl/Cloth"));
    EXPECT_FALSE(definedWith(payload, "box", "/ASSET/geo/sphere"));
    EXPECT_FALSE(definedWith(payload, "box", "/ASSET/geo/sphere/chair"));
    EXPECT_FALSE(definedWith(payload, "box", "/ASSET/geo/sphere/chair/mesh_0"));
    EXPECT_FALSE(definedWith(payload, "sphere", "/ASSET/geo/box/chair"));
    EXPECT_FALSE(definedWith(payload, "sphere", "/ASSET/geo/box/chair/mesh_0"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
}

TEST_F(USDComponentMaterialTest, NestedTargetsAcrossVariantsKeepTheOuterBindings)
{
    // The pattern matches /ASSET/geo/chair in a, where it is a mesh, and /ASSET/geo/chair/chair in
    // b, where /ASSET/geo/chair is an Xform: the targets of the two variants nest.
    const std::string a = "#usda 1.0\n"
                          "def Mesh \"chair\"\n{\n"
                          "    def Xform \"chair\"\n    {\n"
                          "        def Mesh \"leg\"\n        {\n        }\n"
                          "    }\n"
                          "}\n";
    const std::string b = "#usda 1.0\n"
                          "def Xform \"chair\"\n{\n"
                          "    def Mesh \"chair\"\n    {\n"
                          "        def Xform \"chair\"\n        {\n"
                          "            def Mesh \"leg\"\n            {\n            }\n"
                          "        }\n"
                          "    }\n"
                          "}\n";
    const std::string source = "#usda 1.0\n"
                               "def Xform \"chair\"\n{\n"
                               "    def Xform \"chair\"\n    {\n"
                               "        def Mesh \"leg\"\n        {\n        }\n"
                               "    }\n"
                               "}\n"
                               "def Scope \"materials\"\n{\n"
                               "    def Material \"Metal\"\n    {\n    }\n"
                               "}\n";
    NodePtr bound = assign(reading("nested-look.usda", source), "/chair/chair/leg", "/materials/Metal");
    NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, after(PLUGINID_NATRON_USDLAYERBREAK, bound));
    ASSERT_TRUE(bool(bake));
    setString(bake, kUSDBakeLookParamRootPrim, "/chair");
    NodePtr node = material(twoVariants(a, b), bake, "metal");
    ASSERT_TRUE(bool(node));
    setString(node, kUSDComponentMaterialParamTargetPattern, "/ASSET/geo//{isa:Mesh}");

    const ScenePayload payload = evaluate(node);
    EXPECT_EQ("/ASSET/mtl/Metal", boundWith(payload, "a", "/ASSET/geo/chair/chair/leg"));
    EXPECT_EQ("/ASSET/mtl/Metal", boundWith(payload, "b", "/ASSET/geo/chair/chair/chair/leg"));
    EXPECT_FALSE(definedWith(payload, "a", "/ASSET/geo/chair/chair/chair"));

    int type = 0;
    const QString text = message(node, &type);
    EXPECT_NE((int)eMessageTypeError, type) << text.toStdString();
}
