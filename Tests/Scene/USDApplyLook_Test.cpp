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
#include <thread>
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
#include "Engine/Nodes/Scene/SceneLook.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDApplyLook.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDBakeLook.h"
#include "Engine/Nodes/Scene/USDLayerBreak.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// The chair asset the look is baked from, at /chair.
const char* const kAsset = "#usda 1.0\n"
                           "def Xform \"chair\"\n{\n"
                           "    def Mesh \"seat\"\n    {\n    }\n"
                           "    def Mesh \"legs\"\n    {\n    }\n"
                           "}\n"
                           "def Scope \"materials\"\n{\n"
                           "    def Material \"Cloth\"\n    {\n    }\n"
                           "    def Material \"Wood\"\n    {\n    }\n}\n";

const char* const kChair = "        def Xform \"%1\"\n        {\n"
                           "            def Mesh \"seat\"\n            {\n            }\n"
                           "            def Mesh \"legs\"\n            {\n            }\n"
                           "        }\n";

// A shot with /shotMaterials/Red and the given prims under /set/chairs.
std::string
shotUsda(const QString& chairs,
         const QString& more = QString())
{
    return QString::fromUtf8("#usda 1.0\n"
                             "def Scope \"shotMaterials\"\n{\n"
                             "    def Material \"Red\"\n    {\n    }\n}\n"
                             "%1"
                             "def Xform \"set\"\n{\n"
                             "    def Xform \"chairs\"\n    {\n"
                             "%2"
                             "    }\n}\n")
        .arg(more)
        .arg(chairs)
        .toStdString();
}

QString
chair(const char* name)
{
    return QString::fromUtf8(kChair).arg(QString::fromUtf8(name));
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

void
setMode(const NodePtr& node,
        USDApplyLook::ModeEnum mode)
{
    KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDApplyLookParamMode).get());

    ASSERT_TRUE(knob != NULL);
    knob->setValue((int)mode);
}

void
setMatchBy(const NodePtr& node,
           LookMatchEnum matchBy)
{
    KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDApplyLookParamMatchBy).get());

    ASSERT_TRUE(knob != NULL);
    knob->setValue((int)matchBy);
}

// A stool under /set/chairs whose seat sits inside legs, and inside each of the more Xforms too.
QString
stool(const char* name,
      const std::vector<const char*>& more = std::vector<const char*>())
{
    const QString seat = QString::fromUtf8("                def Mesh \"seat\"\n                {\n                }\n");
    QString body = QString::fromUtf8("            def Xform \"legs\"\n            {\n") + seat + QString::fromUtf8("            }\n");
    for (const char* parent : more) {
        body += QString::fromUtf8("            def Xform \"%1\"\n            {\n").arg(QString::fromUtf8(parent)) + seat + QString::fromUtf8("            }\n");
    }

    return QString::fromUtf8("        def Xform \"%1\"\n        {\n").arg(QString::fromUtf8(name)) + body + QString::fromUtf8("        }\n");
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

// path, a material of the look at /chair, as the look applied at target binds it.
std::string
movedTo(const std::string& path,
        const char* target)
{
    return PXR_NS::SdfPath(path).ReplacePrefix(PXR_NS::SdfPath("/chair"), PXR_NS::SdfPath(target)).GetString();
}
} // anonymous namespace

class USDApplyLookTest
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

    static QString message(const NodePtr& node)
    {
        QString text;
        int type = 0;

        if (node->hasPersistentMessage()) {
            node->getPersistentMessage(&text, &type, false);
        }

        return text;
    }

    NodePtr after(const char* pluginID,
                  const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(pluginID));

        EXPECT_TRUE(bool(node));
        if (node && input) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
    }

    NodePtr read(const char* name,
                 const std::string& content)
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8(name));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(content.c_str());
        file.close();

        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(reader));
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

        EXPECT_TRUE(bool(node));
        if (node) {
            setString(node, kUSDAssignMaterialParamPrimPattern, pattern);
            setString(node, kUSDAssignMaterialParamMaterialPath, materialPath);
        }

        return node;
    }

    // Asset -> assigns -> LayerBreak -> USDBakeLook of /chair: a look with the default prim chair.
    NodePtr bakedLook()
    {
        NodePtr seat = assign(read("asset.usda", kAsset), "/chair/seat", "/materials/Cloth");
        NodePtr legs = assign(seat, "/chair/legs", "/materials/Wood");
        NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, after(PLUGINID_NATRON_USDLAYERBREAK, legs));

        EXPECT_TRUE(bool(bake));
        if (bake) {
            setString(bake, kUSDBakeLookParamRootPrim, "/chair");
            PXR_NS::UsdStageRefPtr baked = SceneOps::compose(evaluate(bake));
            EXPECT_TRUE(bool(baked));
            if (baked) {
                _seatMaterial = boundMaterial(baked, "/chair/seat");
                _legsMaterial = boundMaterial(baked, "/chair/legs");
            }
            EXPECT_EQ(0u, _seatMaterial.rfind("/chair/", 0)) << _seatMaterial;
            EXPECT_EQ(0u, _legsMaterial.rfind("/chair/", 0)) << _legsMaterial;
        }

        return bake;
    }

    NodePtr apply(const NodePtr& scene,
                  const NodePtr& look,
                  const char* pattern)
    {
        NodePtr node = after(PLUGINID_NATRON_USDAPPLYLOOK, scene);

        EXPECT_TRUE(bool(node));
        if (node) {
            if (look) {
                EXPECT_TRUE(node->connectInput(look, kUSDApplyLookInputLook));
            }
            setString(node, kUSDApplyLookParamPrimPattern, pattern);
        }

        return node;
    }

    void writeTo(const NodePtr& input,
                 const QString& path)
    {
        NodePtr writer = createNode(QString::fromUtf8(PLUGINID_NATRON_USDWRITE));
        ASSERT_TRUE(bool(writer));
        EXPECT_TRUE(writer->connectInput(input, 0));
        KnobOutputFile* file = dynamic_cast<KnobOutputFile*>(writer->getKnobByName(kUSDWriteParamFile).get());
        KnobChoice* exportMode = dynamic_cast<KnobChoice*>(writer->getKnobByName(kUSDWriteParamExportMode).get());
        KnobChoice* frameRange = dynamic_cast<KnobChoice*>(writer->getKnobByName(kUSDWriteParamFrameRange).get());
        KnobInt* first = dynamic_cast<KnobInt*>(writer->getKnobByName(kUSDWriteParamFirstFrame).get());
        KnobInt* last = dynamic_cast<KnobInt*>(writer->getKnobByName(kUSDWriteParamLastFrame).get());
        ASSERT_TRUE(file && exportMode && frameRange && first && last);
        file->setValue(path.toStdString());
        exportMode->setValue((int)USDWrite::eExportModeLayered);
        frameRange->setValue((int)USDWrite::eFrameRangeManual);
        first->setValue(1);
        last->setValue(1);
        USDWrite* effect = dynamic_cast<USDWrite*>(writer->getEffectInstance().get());
        ASSERT_TRUE(effect != NULL);
        StatusEnum status = eStatusFailed;
        std::thread renderThread([&]() { status = effect->writeFrameRange(1, 1, ViewIdx(0)); });
        renderThread.join();
        EXPECT_EQ(eStatusOK, status) << message(writer).toStdString();
        EXPECT_TRUE(QFile::exists(path)) << path.toStdString();
    }

    QTemporaryDir _dir;
    std::string _seatMaterial;
    std::string _legsMaterial;
};

// A look baked at /chair, applied where the chair sits in the shot: every binding resolves to the
// look's material moved along with it.
TEST_F(USDApplyLookTest, ApplyRemapsToNewPathAndEveryBindingResolves)
{
    NodePtr shot = read("shot.usda", shotUsda(chair("chair_01")));
    NodePtr node = apply(shot, bakedLook(), "/set/chairs/chair_01");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(movedTo(_seatMaterial, "/set/chairs/chair_01"), boundMaterial(stage, "/set/chairs/chair_01/seat"));
    EXPECT_EQ(movedTo(_legsMaterial, "/set/chairs/chair_01"), boundMaterial(stage, "/set/chairs/chair_01/legs"));
    EXPECT_TRUE(bool(stage->GetPrimAtPath(PXR_NS::SdfPath(movedTo(_seatMaterial, "/set/chairs/chair_01")))));
    EXPECT_TRUE(message(node).isEmpty()) << message(node).toStdString();
}

// Every match gets its own copy, binding its own materials.
TEST_F(USDApplyLookTest, ApplyToManyMatches)
{
    NodePtr shot = read("shot.usda", shotUsda(chair("chair_01") + chair("chair_02") + chair("chair_03")));
    NodePtr node = apply(shot, bakedLook(), "/set/chairs/*");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    const char* const targets[] = { "/set/chairs/chair_01", "/set/chairs/chair_02", "/set/chairs/chair_03" };
    for (const char* target : targets) {
        const std::string seat = std::string(target) + "/seat";
        const std::string legs = std::string(target) + "/legs";
        EXPECT_EQ(movedTo(_seatMaterial, target), boundMaterial(stage, seat.c_str())) << target;
        EXPECT_EQ(movedTo(_legsMaterial, target), boundMaterial(stage, legs.c_str())) << target;
    }
    EXPECT_TRUE(message(node).isEmpty()) << message(node).toStdString();
}

// An assign after the node is stronger than the look.
TEST_F(USDApplyLookTest, LaterAssignOverridesLook)
{
    NodePtr shot = read("shot.usda", shotUsda(chair("chair_01") + chair("chair_02")));
    NodePtr node = apply(shot, bakedLook(), "/set/chairs/*");
    NodePtr later = assign(node, "/set/chairs/chair_01/seat", "/shotMaterials/Red");
    ASSERT_TRUE(node && later);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(later));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/shotMaterials/Red", boundMaterial(stage, "/set/chairs/chair_01/seat"));
    EXPECT_EQ(movedTo(_legsMaterial, "/set/chairs/chair_01"), boundMaterial(stage, "/set/chairs/chair_01/legs"));
    EXPECT_EQ(movedTo(_seatMaterial, "/set/chairs/chair_02"), boundMaterial(stage, "/set/chairs/chair_02/seat"));
}

// A binding the shot arrived with loses to the look without a warning; an upstream binding the
// look cannot beat is named.
TEST_F(USDApplyLookTest, UpstreamLocalBindingWarns)
{
    const QString bound = QString::fromUtf8("        def Xform \"chair_01\"\n        {\n"
                                            "            def Mesh \"seat\" (\n"
                                            "                prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
                                            "            )\n            {\n"
                                            "                rel material:binding = </shotMaterials/Red>\n"
                                            "            }\n"
                                            "            def Mesh \"legs\"\n            {\n            }\n"
                                            "        }\n");
    NodePtr look = bakedLook();
    NodePtr node = apply(read("local.usda", shotUsda(bound)), look, "/set/chairs/chair_01");
    ASSERT_TRUE(bool(node));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(movedTo(_seatMaterial, "/set/chairs/chair_01"), boundMaterial(stage, "/set/chairs/chair_01/seat"));
    EXPECT_FALSE(message(node).contains(QString::fromUtf8("stronger opinion"))) << message(node).toStdString();

    NodePtr wide = assign(read("shot.usda", shotUsda(chair("chair_01"))), "/set/chairs", "/shotMaterials/Red");
    NodePtr beaten = apply(wide, look, "/set/chairs/chair_01");
    ASSERT_TRUE(wide && beaten);
    stage = SceneOps::compose(evaluate(beaten));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/shotMaterials/Red", boundMaterial(stage, "/set/chairs/chair_01/seat"));
    EXPECT_TRUE(message(beaten).contains(QString::fromUtf8("stronger opinion"))) << message(beaten).toStdString();
    EXPECT_TRUE(message(beaten).contains(QString::fromUtf8("/set/chairs/chair_01/"))) << message(beaten).toStdString();
}

// A chair without legs: the look's legs binding binds nothing, and the warning names the prim.
TEST_F(USDApplyLookTest, MissingPrimsWarn)
{
    const QString seatOnly = QString::fromUtf8("        def Xform \"chair_01\"\n        {\n"
                                               "            def Mesh \"seat\"\n            {\n            }\n"
                                               "        }\n");
    NodePtr node = apply(read("shot.usda", shotUsda(seatOnly)), bakedLook(), "/set/chairs/chair_01");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(movedTo(_seatMaterial, "/set/chairs/chair_01"), boundMaterial(stage, "/set/chairs/chair_01/seat"));
    EXPECT_TRUE(message(node).contains(QString::fromUtf8("/set/chairs/chair_01/legs"))) << message(node).toStdString();

    NodePtr whole = apply(read("whole.usda", shotUsda(chair("chair_01"))), node->getInput(kUSDApplyLookInputLook), "/set/chairs/chair_01");
    ASSERT_TRUE(bool(whole));
    (void)evaluate(whole);
    EXPECT_TRUE(message(whole).isEmpty()) << message(whole).toStdString();
}

// An instanceable chair ignores the look's bindings below it, so the node warns.
TEST_F(USDApplyLookTest, InstanceableTargetWarns)
{
    const QString proto = QString::fromUtf8("def Xform \"proto\"\n{\n"
                                            "    def Mesh \"seat\"\n    {\n    }\n"
                                            "    def Mesh \"legs\"\n    {\n    }\n}\n");
    const QString instance = QString::fromUtf8("        def Xform \"chair_01\" (\n"
                                               "            instanceable = true\n"
                                               "            prepend references = </proto>\n"
                                               "        )\n        {\n        }\n");
    NodePtr node = apply(read("shot.usda", shotUsda(instance, proto)), bakedLook(), "/set/chairs/chair_01");
    ASSERT_TRUE(bool(node));

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/set/chairs/chair_01")).IsInstance());
    EXPECT_TRUE(message(node).contains(QString::fromUtf8("instance"), Qt::CaseInsensitive)) << message(node).toStdString();
    EXPECT_TRUE(message(node).contains(QString::fromUtf8("/set/chairs/chair_01"))) << message(node).toStdString();
}

// Sublayer mode stacks the look file unchanged: it binds a scene with the look's own paths and
// leaves a moved chair unbound, with a warning.
TEST_F(USDApplyLookTest, SublayerNeedsMatchingPaths)
{
    const QString lookPath = _dir.filePath(QString::fromUtf8("out/look.usda"));
    writeTo(bakedLook(), lookPath);
    ASSERT_TRUE(QFile::exists(lookPath));

    const auto fromFile = [&](const NodePtr& scene) {
        NodePtr node = apply(scene, NodePtr(), "");
        if (node) {
            setMode(node, USDApplyLook::eModeSublayer);
            KnobFile* file = dynamic_cast<KnobFile*>(node->getKnobByName(kUSDApplyLookParamFile).get());
            EXPECT_TRUE(file != NULL);
            if (file) {
                file->setValue(lookPath.toStdString());
            }
        }

        return node;
    };

    NodePtr matching = fromFile(read("same.usda", kAsset));
    ASSERT_TRUE(bool(matching));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(matching));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(_seatMaterial, boundMaterial(stage, "/chair/seat"));
    EXPECT_EQ(_legsMaterial, boundMaterial(stage, "/chair/legs"));
    EXPECT_TRUE(message(matching).isEmpty()) << message(matching).toStdString();

    NodePtr moved = fromFile(read("shot.usda", shotUsda(chair("chair_01"))));
    ASSERT_TRUE(bool(moved));
    stage = SceneOps::compose(evaluate(moved));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(std::string(), boundMaterial(stage, "/set/chairs/chair_01/seat"));
    EXPECT_FALSE(message(moved).isEmpty());
    EXPECT_TRUE(message(moved).contains(QString::fromUtf8("/chair"))) << message(moved).toStdString();
}

// Reference mode puts the arc on the instance root, so an instanceable chair gets the look, its
// bindings resolve inside the instance, and the node raises no instance warning.
TEST_F(USDApplyLookTest, ReferenceModeOnInstanceableRoot)
{
    const QString proto = QString::fromUtf8("def Xform \"proto\"\n{\n"
                                            "    def Mesh \"seat\"\n    {\n    }\n"
                                            "    def Mesh \"legs\"\n    {\n    }\n}\n");
    const QString instance = QString::fromUtf8("        def Xform \"chair_01\" (\n"
                                               "            instanceable = true\n"
                                               "            prepend references = </proto>\n"
                                               "        )\n        {\n        }\n");
    NodePtr node = apply(read("shot.usda", shotUsda(instance, proto)), bakedLook(), "/set/chairs/chair_01");
    ASSERT_TRUE(bool(node));
    setMode(node, USDApplyLook::eModeReference);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/set/chairs/chair_01")).IsInstance());
    EXPECT_EQ(movedTo(_seatMaterial, "/set/chairs/chair_01"), boundMaterial(stage, "/set/chairs/chair_01/seat"));
    EXPECT_EQ(movedTo(_legsMaterial, "/set/chairs/chair_01"), boundMaterial(stage, "/set/chairs/chair_01/legs"));
    EXPECT_TRUE(message(node).isEmpty()) << message(node).toStdString();
}

// A look whose materials were kept at their own paths holds some outside the source root, which a
// reference would drop: the node errors and names them.
TEST_F(USDApplyLookTest, ReferenceModeRejectsOutOfRootMaterials)
{
    NodePtr seat = assign(read("asset.usda", kAsset), "/chair/seat", "/materials/Cloth");
    NodePtr legs = assign(seat, "/chair/legs", "/materials/Wood");
    NodePtr bake = after(PLUGINID_NATRON_USDBAKELOOK, after(PLUGINID_NATRON_USDLAYERBREAK, legs));
    ASSERT_TRUE(bool(bake));
    setString(bake, kUSDBakeLookParamRootPrim, "/chair");
    KnobChoice* location = dynamic_cast<KnobChoice*>(bake->getKnobByName(kUSDBakeLookParamMaterialsLocation).get());
    ASSERT_TRUE(location != NULL);
    location->setValue((int)USDBakeLook::eMaterialsLocationKeepPaths);

    NodePtr node = apply(read("shot.usda", shotUsda(chair("chair_01"))), bake, "/set/chairs/chair_01");
    ASSERT_TRUE(bool(node));
    setMode(node, USDApplyLook::eModeReference);

    ScenePayload payload;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk,
              node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
    EXPECT_NE(std::string::npos, error.find("/materials/Cloth")) << error;
    EXPECT_NE(std::string::npos, error.find("/materials/Wood")) << error;
    EXPECT_TRUE(message(node).contains(QString::fromUtf8("/materials/Cloth"))) << message(node).toStdString();
}

// A reference is weaker than the prim's own opinions: the shot's property order on chair_01 puts
// its own collection binding of the seat ahead of the look's, so the local binding wins and the
// warning lists it, while the legs, which the shot does not bind, come from the look. A direct
// binding on the seat would not do: the look's collection bindings on chair_01 are stronger than
// descendants whatever arc brings them.
TEST_F(USDApplyLookTest, ReferenceWeakerThanLocal)
{
    const QString bound = QString::fromUtf8("        def Xform \"chair_01\" (\n"
                                            "            prepend apiSchemas = [\"MaterialBindingAPI\", \"CollectionAPI:local\"]\n"
                                            "        )\n        {\n"
                                            "            rel collection:local:includes = </set/chairs/chair_01/seat>\n"
                                            "            rel material:binding:collection:local = [</set/chairs/chair_01.collection:local>, </shotMaterials/Red>]\n"
                                            "            reorder properties = [\"material:binding:collection:local\"]\n"
                                            "            def Mesh \"seat\"\n            {\n            }\n"
                                            "            def Mesh \"legs\"\n            {\n            }\n"
                                            "        }\n");
    NodePtr node = apply(read("local.usda", shotUsda(bound)), bakedLook(), "/set/chairs/chair_01");
    ASSERT_TRUE(bool(node));
    setMode(node, USDApplyLook::eModeReference);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ("/shotMaterials/Red", boundMaterial(stage, "/set/chairs/chair_01/seat"));
    EXPECT_EQ(movedTo(_legsMaterial, "/set/chairs/chair_01"), boundMaterial(stage, "/set/chairs/chair_01/legs"));
    EXPECT_TRUE(message(node).contains(QString::fromUtf8("stronger opinion"))) << message(node).toStdString();
    EXPECT_TRUE(message(node).contains(QString::fromUtf8("/set/chairs/chair_01/seat"))) << message(node).toStdString();
}

// A collection binding naming a collection on an ancestor of the source root: a reference drops
// it, so Reference mode errors; Layer mode does not copy it, so it warns.
TEST_F(USDApplyLookTest, CollectionsOutsideTheSourceRoot)
{
    ASSERT_TRUE(_dir.isValid());
    const QString lookPath = _dir.filePath(QString::fromUtf8("ancestor-look.usda"));
    {
        QFile look(lookPath);
        ASSERT_TRUE(look.open(QIODevice::WriteOnly | QIODevice::Truncate));
        look.write("#usda 1.0\n"
                   "over \"group\" (\n    prepend apiSchemas = [\"CollectionAPI:chairs\"]\n)\n{\n"
                   "    rel collection:chairs:includes = </group/chair/seat>\n"
                   "    over \"chair\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                   "        rel material:binding:collection:chairs = [</group.collection:chairs>, </group/chair/mtl/wood>]\n"
                   "        def Scope \"mtl\"\n        {\n            def Material \"wood\"\n            {\n            }\n        }\n"
                   "    }\n}\n");
    }
    const auto fromFile = [&](USDApplyLook::ModeEnum mode) {
        NodePtr node = apply(read("shot.usda", shotUsda(chair("chair_01"))), NodePtr(), "/set/chairs/chair_01");
        if (node) {
            setMode(node, mode);
            setString(node, kUSDApplyLookParamSourceRoot, "/group/chair");
            KnobFile* file = dynamic_cast<KnobFile*>(node->getKnobByName(kUSDApplyLookParamFile).get());
            EXPECT_TRUE(file != NULL);
            if (file) {
                file->setValue(lookPath.toStdString());
            }
        }

        return node;
    };

    NodePtr referenced = fromFile(USDApplyLook::eModeReference);
    ASSERT_TRUE(bool(referenced));
    ScenePayload payload;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk,
              referenced->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
    EXPECT_NE(std::string::npos, error.find("/group.collection:chairs")) << error;

    NodePtr layered = fromFile(USDApplyLook::eModeLayer);
    ASSERT_TRUE(bool(layered));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(layered));
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(message(layered).contains(QString::fromUtf8("/group.collection:chairs"))) << message(layered).toStdString();
}

// By name the chair's look binds a stool whose seat sits inside its legs.
TEST_F(USDApplyLookTest, NameModeBindsAnotherShape)
{
    NodePtr shot = read("shot.usda", shotUsda(stool("stool_01")));
    NodePtr node = apply(shot, bakedLook(), "/set/chairs/stool_01");
    ASSERT_TRUE(bool(node));
    setMatchBy(node, eLookMatchName);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(movedTo(_seatMaterial, "/set/chairs/stool_01"), boundMaterial(stage, "/set/chairs/stool_01/legs/seat"));
    EXPECT_EQ(movedTo(_legsMaterial, "/set/chairs/stool_01"), boundMaterial(stage, "/set/chairs/stool_01/legs"));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/set/chairs/stool_01/seat")).IsValid());
    EXPECT_TRUE(message(node).isEmpty()) << message(node).toStdString();
}

// By path the same look misses the stool's seat, and the warning says where it looked and how.
TEST_F(USDApplyLookTest, PathModeMissNamesPatternAndMatchMode)
{
    NodePtr shot = read("shot.usda", shotUsda(stool("stool_01")));
    NodePtr node = apply(shot, bakedLook(), "/set/chairs/stool_01");
    ASSERT_TRUE(bool(node));

    evaluate(node);
    const QString text = message(node);
    EXPECT_TRUE(text.contains(QString::fromUtf8("/set/chairs/stool_01/seat"))) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromUtf8("by path"))) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromUtf8("Prim Pattern /set/chairs/stool_01"))) << text.toStdString();
}

TEST_F(USDApplyLookTest, NameModeAmbiguityWarnsAndBindsAll)
{
    std::vector<const char*> more;
    more.push_back("back");
    NodePtr shot = read("shot.usda", shotUsda(stool("stool_01", more)));
    NodePtr node = apply(shot, bakedLook(), "/set/chairs/stool_01");
    ASSERT_TRUE(bool(node));
    setMatchBy(node, eLookMatchName);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(movedTo(_seatMaterial, "/set/chairs/stool_01"), boundMaterial(stage, "/set/chairs/stool_01/legs/seat"));
    EXPECT_EQ(movedTo(_seatMaterial, "/set/chairs/stool_01"), boundMaterial(stage, "/set/chairs/stool_01/back/seat"));
    const QString text = message(node);
    EXPECT_TRUE(text.contains(QString::fromUtf8("/set/chairs/stool_01/legs/seat"))) << text.toStdString();
    EXPECT_TRUE(text.contains(QString::fromUtf8("/set/chairs/stool_01/back/seat"))) << text.toStdString();
}

TEST_F(USDApplyLookTest, NameModeUnmatchedBindingWarns)
{
    NodePtr shot = read("shot.usda", shotUsda(QString::fromUtf8("        def Xform \"stool_01\"\n        {\n"
                                                                "            def Mesh \"seat\"\n            {\n            }\n"
                                                                "        }\n")));
    NodePtr node = apply(shot, bakedLook(), "/set/chairs/stool_01");
    ASSERT_TRUE(bool(node));
    setMatchBy(node, eLookMatchName);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(movedTo(_seatMaterial, "/set/chairs/stool_01"), boundMaterial(stage, "/set/chairs/stool_01/seat"));
    const QString text = message(node);
    EXPECT_TRUE(text.contains(QString::fromUtf8("/chair/legs"))) << text.toStdString();
}

// Each match gets its own materials, wherever its prims sit.
TEST_F(USDApplyLookTest, NameModeAppliesToEveryMatch)
{
    NodePtr shot = read("shot.usda", shotUsda(stool("stool_01") + chair("chair_01")));
    NodePtr node = apply(shot, bakedLook(), "/set/chairs/*");
    ASSERT_TRUE(bool(node));
    setMatchBy(node, eLookMatchName);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(evaluate(node));
    ASSERT_TRUE(bool(stage));
    EXPECT_EQ(movedTo(_seatMaterial, "/set/chairs/stool_01"), boundMaterial(stage, "/set/chairs/stool_01/legs/seat"));
    EXPECT_EQ(movedTo(_seatMaterial, "/set/chairs/chair_01"), boundMaterial(stage, "/set/chairs/chair_01/seat"));
    EXPECT_EQ(movedTo(_legsMaterial, "/set/chairs/chair_01"), boundMaterial(stage, "/set/chairs/chair_01/legs"));
}
