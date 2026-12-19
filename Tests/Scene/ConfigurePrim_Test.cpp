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
#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerCustomData.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDConfigurePrim.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// C's ancestors A and B carry no kind; World is an assembly.
const char* const kScene = "#usda 1.0\n"
                           "def Xform \"World\" (\n    kind = \"assembly\"\n)\n{\n"
                           "    def Xform \"A\"\n    {\n"
                           "        def Xform \"B\"\n        {\n"
                           "            def Cube \"C\" (\n"
                           "                kind = \"component\"\n"
                           "                customData = {\n"
                           "                    dictionary a = {\n                        int c = 3\n                    }\n"
                           "                    string note = \"input\"\n"
                           "                }\n"
                           "                assetInfo = {\n"
                           "                    string name = \"inputName\"\n"
                           "                    string version = \"v0\"\n"
                           "                }\n"
                           "            )\n            {\n            }\n"
                           "            def Cube \"S\" (\n                kind = \"subcomponent\"\n            )\n            {\n            }\n"
                           "            def Cube \"N\"\n            {\n            }\n"
                           "        }\n"
                           "    }\n"
                           "    def Xform \"Plain\"\n    {\n    }\n"
                           "    over \"Untyped\"\n    {\n    }\n"
                           "    def \"Bare\"\n    {\n    }\n"
                           "}\n";

// Leaf reaches /World/A/Inst only through the reference on Inst.
const char* const kReferencingScene = "#usda 1.0\n"
                                      "def Xform \"Proto\"\n{\n"
                                      "    def Cube \"Leaf\"\n    {\n    }\n"
                                      "}\n"
                                      "def Xform \"World\"\n{\n"
                                      "    def Xform \"A\"\n    {\n"
                                      "        def Xform \"Inst\" (\n            references = </Proto>\n        )\n        {\n        }\n"
                                      "    }\n"
                                      "}\n";

PXR_NS::SdfLayerRefPtr
getTopLayer(const ScenePayload& payload)
{
    return payload.getImpl() ? payload.getImpl()->top.layer : PXR_NS::SdfLayerRefPtr();
}

template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
}

// Turns on the companion of the knob named name, so the node authors it.
void
author(const NodePtr& node,
       const std::string& name)
{
    KnobBoolPtr companion = getKnob<KnobBool>(node, name + "Authored");

    ASSERT_TRUE(companion != nullptr) << name;
    companion->setValue(true);
}

void
setChoice(const NodePtr& node,
          const std::string& name,
          const std::string& id)
{
    KnobChoicePtr knob = getKnob<KnobChoice>(node, name);

    ASSERT_TRUE(knob != nullptr) << name;
    knob->setValueFromID(id, 0);
    author(node, name);
}

void
setBool(const NodePtr& node,
        const std::string& name,
        bool value)
{
    KnobBoolPtr knob = getKnob<KnobBool>(node, name);

    ASSERT_TRUE(knob != nullptr) << name;
    knob->setValue(value);
    author(node, name);
}

void
setString(const NodePtr& node,
          const std::string& name,
          const std::string& value)
{
    KnobStringPtr knob = getKnob<KnobString>(node, name);

    ASSERT_TRUE(knob != nullptr) << name;
    knob->setValue(value);
    author(node, name);
}

void
setRows(const NodePtr& node,
        const std::string& name,
        const std::list<std::vector<std::string>>& rows)
{
    KnobLayerCustomDataPtr table = getKnob<KnobLayerCustomData>(node, name);

    ASSERT_TRUE(table != nullptr) << name;
    table->setTable(rows);
}

std::string
getMessage(const NodePtr& node)
{
    if (!node->hasPersistentMessage()) {
        return std::string();
    }
    QString message;
    int type = -1;
    node->getPersistentMessage(&message, &type, false);

    return message.toStdString();
}

// The metadata fields the node's layer holds on the prim at path, other than the specifier.
std::vector<std::string>
authoredFields(const ScenePayload& payload,
               const std::string& path)
{
    std::vector<std::string> fields;
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    PXR_NS::SdfPrimSpecHandle spec = layer ? layer->GetPrimAtPath(PXR_NS::SdfPath(path)) : PXR_NS::SdfPrimSpecHandle();

    if (spec) {
        for (const PXR_NS::TfToken& key : spec->ListInfoKeys()) {
            if ((key != PXR_NS::SdfFieldKeys->Specifier) && (key != PXR_NS::SdfFieldKeys->TypeName)) {
                fields.push_back(key.GetString());
            }
        }
    }
    std::sort(fields.begin(), fields.end());

    return fields;
}

std::string
composedKind(const PXR_NS::UsdStageRefPtr& stage,
             const std::string& path)
{
    PXR_NS::TfToken kind;
    const PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(path)) : PXR_NS::UsdPrim();

    if (prim) {
        PXR_NS::UsdModelAPI(prim).GetKind(&kind);
    }

    return kind.GetString();
}
} // anonymous namespace

class ConfigurePrimTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static EffectInstance::RenderRoIRetCode evaluate(const NodePtr& node,
                                                     ScenePayload* payload)
    {
        std::string error;

        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error);
    }

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ASSERT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8("configure.usda"));
        {
            QFile f(path);
            ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(kScene);
        }
        _reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        ASSERT_TRUE(_reader != nullptr);
        KnobFilePtr file = getKnob<KnobFile>(_reader, kUSDReadParamFile);
        ASSERT_TRUE(file != nullptr);
        file->setValue(path.toStdString());
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(_reader, &_input));
    }

    NodePtr createConfigure(const std::string& pattern)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCONFIGUREPRIM));
        EXPECT_TRUE(node != nullptr);
        if (!node) {
            return node;
        }
        KnobStringPtr knob = getKnob<KnobString>(node, kUSDConfigurePrimParamPrimPattern);
        EXPECT_TRUE(knob != nullptr);
        if (knob) {
            knob->setValue(pattern);
        }
        EXPECT_TRUE(node->connectInput(_reader, 0));

        return node;
    }

    // A node configuring pattern on the input after an over that makes /World/A/B inactive.
    NodePtr createAfterInactiveB(const std::string& pattern)
    {
        NodePtr deactivate = createConfigure("/World/A/B");
        if (!deactivate) {
            return deactivate;
        }
        setBool(deactivate, kUSDConfigurePrimParamActive, false);
        NodePtr node = createConfigure(pattern);
        if (node) {
            EXPECT_TRUE(node->replaceInput(deactivate, 0));
        }

        return node;
    }

    NodePtr createReader(const char* name,
                         const char* text)
    {
        const QString path = _dir.filePath(QString::fromUtf8(name));
        {
            QFile f(path);
            EXPECT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(text);
        }
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(reader != nullptr);
        if (reader) {
            KnobFilePtr file = getKnob<KnobFile>(reader, kUSDReadParamFile);
            EXPECT_TRUE(file != nullptr);
            if (file) {
                file->setValue(path.toStdString());
            }
        }

        return reader;
    }

    QTemporaryDir _dir;
    NodePtr _reader;
    ScenePayload _input;
};

TEST_F(ConfigurePrimTest, EachFieldAloneAuthorsOnlyItsMetadata)
{
    const std::string path = "/World/A/B/C";
    struct Case {
        const char* knob;
        const char* field;
    };
    const Case cases[] = {
        { kUSDConfigurePrimParamKind, "kind" },
        { kUSDConfigurePrimParamActive, "active" },
        { kUSDConfigurePrimParamInstanceable, "instanceable" },
        { kUSDConfigurePrimParamHidden, "hidden" },
        { kUSDConfigurePrimParamSpecifier, nullptr },
    };

    for (const Case& c : cases) {
        SCOPED_TRACE(c.knob);
        NodePtr node = createConfigure(path);
        ASSERT_TRUE(node != nullptr);
        const std::string knob = c.knob;
        if (knob == kUSDConfigurePrimParamKind) {
            setChoice(node, knob, "group");
        } else if (knob == kUSDConfigurePrimParamActive) {
            setBool(node, knob, false);
        } else if (knob == kUSDConfigurePrimParamSpecifier) {
            setChoice(node, knob, "class");
        } else {
            setBool(node, knob, true);
        }

        ScenePayload payload;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
        EXPECT_EQ(c.field ? std::vector<std::string>(1, c.field) : std::vector<std::string>(), authoredFields(payload, path));
        PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
        ASSERT_TRUE(layer != nullptr);
        PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(PXR_NS::SdfPath(path));
        ASSERT_TRUE(bool(spec));
        EXPECT_EQ(knob == kUSDConfigurePrimParamSpecifier ? PXR_NS::SdfSpecifierClass : PXR_NS::SdfSpecifierOver, spec->GetSpecifier());

        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        ASSERT_TRUE(stage != nullptr);
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
        ASSERT_TRUE(prim.IsValid());
        EXPECT_EQ(knob == kUSDConfigurePrimParamKind ? std::string("group") : std::string("component"), composedKind(stage, path));
        EXPECT_EQ(knob != kUSDConfigurePrimParamActive, prim.IsActive());
        EXPECT_EQ(knob == kUSDConfigurePrimParamInstanceable, prim.IsInstanceable());
        EXPECT_EQ(knob == kUSDConfigurePrimParamHidden, prim.IsHidden());
        EXPECT_EQ(knob == kUSDConfigurePrimParamSpecifier ? PXR_NS::SdfSpecifierClass : PXR_NS::SdfSpecifierDef, prim.GetSpecifier());
        EXPECT_EQ(3, prim.GetCustomDataByKey(PXR_NS::TfToken("a:c")).GetWithDefault<int>(-1));
    }
}

TEST_F(ConfigurePrimTest, NoToggleAuthorsNothing)
{
    NodePtr node = createConfigure("/World/A/B/C");
    ASSERT_TRUE(node != nullptr);
    // A value edited and then untoggled stays unauthored.
    setBool(node, kUSDConfigurePrimParamHidden, true);
    getKnob<KnobBool>(node, std::string(kUSDConfigurePrimParamHidden) + "Authored")->setValue(false);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_TRUE(payload.isSameStack(_input));
    EXPECT_EQ(std::string(), getMessage(node));
}

TEST_F(ConfigurePrimTest, APatternMatchingNothingWarnsAndPassesThrough)
{
    NodePtr node = createConfigure("/World/nothing*");
    ASSERT_TRUE(node != nullptr);
    setBool(node, kUSDConfigurePrimParamActive, false);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_TRUE(payload.isSameStack(_input));
    const std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("matches no prim")) << message;
}

TEST_F(ConfigurePrimTest, KindNoneBlocksAWeakerComponent)
{
    NodePtr node = createConfigure("/World/A/B/C");
    ASSERT_TRUE(node != nullptr);
    setChoice(node, kUSDConfigurePrimParamKind, "none");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_EQ(std::vector<std::string>(1, "kind"), authoredFields(payload, "/World/A/B/C"));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    EXPECT_EQ(std::string(), composedKind(stage, "/World/A/B/C"));
}

TEST_F(ConfigurePrimTest, ACustomDataRowOfEachTypeLandsAsItsValue)
{
    NodePtr node = createConfigure("/World/Plain");
    ASSERT_TRUE(node != nullptr);
    setRows(node, kUSDConfigurePrimParamCustomData, { { "s", "String", "hello world" },
                                                      { "sa", "String Array", "one \"two three\"" },
                                                      { "t", "Token", "tok" },
                                                      { "ta", "Token Array", "x y" },
                                                      { "f", "Float", "0.5" },
                                                      { "i", "Integer", "7" },
                                                      { "b", "Boolean", "true" } });

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_EQ(std::vector<std::string>(1, "customData"), authoredFields(payload, "/World/Plain"));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Plain"));
    ASSERT_TRUE(prim.IsValid());
    const auto value = [&prim](const char* key) { return prim.GetCustomDataByKey(PXR_NS::TfToken(key)); };

    EXPECT_EQ(std::string("hello world"), value("s").GetWithDefault<std::string>());
    PXR_NS::VtStringArray strings;
    strings.push_back("one");
    strings.push_back("two three");
    EXPECT_EQ(strings, value("sa").GetWithDefault<PXR_NS::VtStringArray>());
    EXPECT_EQ(PXR_NS::TfToken("tok"), value("t").GetWithDefault<PXR_NS::TfToken>());
    PXR_NS::VtTokenArray tokens;
    tokens.push_back(PXR_NS::TfToken("x"));
    tokens.push_back(PXR_NS::TfToken("y"));
    EXPECT_EQ(tokens, value("ta").GetWithDefault<PXR_NS::VtTokenArray>());
    EXPECT_EQ(0.5, value("f").GetWithDefault<double>(-1.));
    EXPECT_EQ(7, value("i").GetWithDefault<int>(-1));
    EXPECT_TRUE(value("b").GetWithDefault<bool>(false));
}

TEST_F(ConfigurePrimTest, NestedCustomDataComposesKeyWiseWithTheInput)
{
    NodePtr node = createConfigure("/World/A/B/C");
    ASSERT_TRUE(node != nullptr);
    setRows(node, kUSDConfigurePrimParamCustomData, { { "a:b", "Integer", "5" } });

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A/B/C"));
    ASSERT_TRUE(prim.IsValid());
    EXPECT_EQ(5, prim.GetCustomDataByKey(PXR_NS::TfToken("a:b")).GetWithDefault<int>(-1));
    EXPECT_EQ(3, prim.GetCustomDataByKey(PXR_NS::TfToken("a:c")).GetWithDefault<int>(-1));
    EXPECT_EQ(std::string("input"), prim.GetCustomDataByKey(PXR_NS::TfToken("note")).GetWithDefault<std::string>());
}

TEST_F(ConfigurePrimTest, ABadCustomDataRowIsAnErrorNamingTheRow)
{
    struct Case {
        const char* what;
        std::list<std::vector<std::string>> rows;
        const char* row;
    };
    const Case cases[] = {
        { "duplicate name", { { "x", "String", "a" }, { "x", "String", "b" } }, "row 2" },
        { "empty name", { { "x", "String", "a" }, { "", "String", "b" } }, "row 2" },
        { "integer holding text", { { "count", "Integer", "seven" } }, "row 1" },
        { "a key holding both a value and a dictionary", { { "a", "Integer", "1" }, { "a:b", "Integer", "2" } }, "row 2" },
    };

    for (const Case& c : cases) {
        SCOPED_TRACE(c.what);
        NodePtr node = createConfigure("/World/Plain");
        ASSERT_TRUE(node != nullptr);
        setRows(node, kUSDConfigurePrimParamCustomData, c.rows);

        ScenePayload payload;
        EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
        const std::string message = getMessage(node);
        EXPECT_NE(std::string::npos, message.find(std::string("Custom Data ") + c.row)) << message;
    }
}

TEST_F(ConfigurePrimTest, AssetInfoFieldsAndRowsLandInTheAssetInfo)
{
    NodePtr node = createConfigure("/World/A/B/C");
    ASSERT_TRUE(node != nullptr);
    KnobFilePtr identifier = getKnob<KnobFile>(node, kUSDConfigurePrimParamAssetIdentifier);
    ASSERT_TRUE(identifier != nullptr);
    identifier->setValue(std::string("/assets/chair/chair.usd"));
    author(node, kUSDConfigurePrimParamAssetIdentifier);
    setString(node, kUSDConfigurePrimParamAssetName, "chair");
    setString(node, kUSDConfigurePrimParamAssetDependencies, "/assets/chair/geo.usdc\n\n/assets/chair/mtl.usdc\n");
    setRows(node, kUSDConfigurePrimParamAssetInfo, { { "department", "String", "props" } });

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_EQ(std::vector<std::string>(1, "assetInfo"), authoredFields(payload, "/World/A/B/C"));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A/B/C"));
    ASSERT_TRUE(prim.IsValid());
    const PXR_NS::UsdModelAPI model(prim);

    PXR_NS::SdfAssetPath assetIdentifier;
    EXPECT_TRUE(model.GetAssetIdentifier(&assetIdentifier));
    EXPECT_EQ(std::string("/assets/chair/chair.usd"), assetIdentifier.GetAssetPath());
    std::string name;
    EXPECT_TRUE(model.GetAssetName(&name));
    EXPECT_EQ(std::string("chair"), name);
    PXR_NS::VtArray<PXR_NS::SdfAssetPath> dependencies;
    EXPECT_TRUE(model.GetPayloadAssetDependencies(&dependencies));
    std::vector<std::string> recorded;
    for (const PXR_NS::SdfAssetPath& dependency : dependencies) {
        recorded.push_back(dependency.GetAssetPath());
    }
    std::vector<std::string> expected;
    expected.push_back("/assets/chair/geo.usdc");
    expected.push_back("/assets/chair/mtl.usdc");
    EXPECT_EQ(expected, recorded);
    EXPECT_EQ(std::string("props"), prim.GetAssetInfoByKey(PXR_NS::TfToken("department")).GetWithDefault<std::string>());

    // Asset Version was left untouched: the input's version composes through.
    std::string version;
    EXPECT_TRUE(model.GetAssetVersion(&version));
    EXPECT_EQ(std::string("v0"), version);
}

TEST_F(ConfigurePrimTest, AnAssetInfoRowCannotSetAFieldsKey)
{
    NodePtr node = createConfigure("/World/A/B/C");
    ASSERT_TRUE(node != nullptr);
    setString(node, kUSDConfigurePrimParamAssetName, "chair");
    setRows(node, kUSDConfigurePrimParamAssetInfo, { { "department", "String", "props" }, { "name", "String", "table" } });

    ScenePayload payload;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("Asset Info row 2")) << message;

    // With Asset Name untouched the row is just another entry.
    getKnob<KnobBool>(node, std::string(kUSDConfigurePrimParamAssetName) + "Authored")->setValue(false);
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    std::string name;
    EXPECT_TRUE(PXR_NS::UsdModelAPI(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A/B/C"))).GetAssetName(&name));
    EXPECT_EQ(std::string("table"), name);
}

namespace {
// Fix Kind Hierarchy cases on World (assembly) / A / B (no kind) / {C component, S subcomponent, N no kind}.
struct FixKindCase {
    const char* what;
    const char* configured;
    const char* kind; // the Kind knob's choice when toggled, nullptr when untouched
    bool fix;
    std::vector<std::string> grouped; // ancestors the node gives the group kind
};

const FixKindCase kFixKindCases[] = {
    { "component gets model ancestors", "/World/A/B/C", nullptr, true, { "/World/A", "/World/A/B" } },
    { "authored component gets model ancestors", "/World/A/B/N", "component", true, { "/World/A", "/World/A/B" } },
    { "authored group gets model ancestors", "/World/A/B/N", "group", true, { "/World/A", "/World/A/B" } },
    { "subcomponent needs no model ancestors", "/World/A/B/S", nullptr, true, {} },
    { "no kind needs no model ancestors", "/World/A/B/N", nullptr, true, {} },
    { "kind none needs no model ancestors", "/World/A/B/C", "none", true, {} },
    { "toggle off authors no ancestors", "/World/A/B/C", "component", false, {} },
    { "configured ancestor keeps its kind", "/World/A + /World/A/B/C", "component", true, { "/World/A/B" } },
};
} // anonymous namespace

TEST_F(ConfigurePrimTest, FixKindHierarchyGroupsTheAncestorsOfModels)
{
    const char* const ancestors[] = { "/World", "/World/A", "/World/A/B" };

    for (const FixKindCase& c : kFixKindCases) {
        SCOPED_TRACE(c.what);
        NodePtr node = createConfigure(c.configured);
        ASSERT_TRUE(node != nullptr);
        if (c.kind) {
            setChoice(node, kUSDConfigurePrimParamKind, c.kind);
        }
        KnobBoolPtr fix = getKnob<KnobBool>(node, kUSDConfigurePrimParamFixKindHierarchy);
        ASSERT_TRUE(fix != nullptr);
        fix->setValue(c.fix);

        ScenePayload payload;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
        const bool passedThrough = payload.isSameStack(_input);
        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        ASSERT_TRUE(stage != nullptr);
        std::vector<std::string> grouped;
        for (const char* ancestor : ancestors) {
            if (std::string(c.configured).find(std::string(ancestor) + " ") == 0) {
                continue;
            }
            const std::vector<std::string> fields = passedThrough ? std::vector<std::string>() : authoredFields(payload, ancestor);
            if (std::find(fields.begin(), fields.end(), "kind") != fields.end()) {
                EXPECT_EQ(std::string("group"), composedKind(stage, ancestor)) << ancestor;
                grouped.push_back(ancestor);
            }
        }
        EXPECT_EQ(c.grouped, grouped);
        EXPECT_EQ(std::string("assembly"), composedKind(stage, "/World"));
    }
}

TEST_F(ConfigurePrimTest, AFixedHierarchyMakesTheComponentAModel)
{
    NodePtr node = createConfigure("/World/A/B/C");
    ASSERT_TRUE(node != nullptr);
    getKnob<KnobBool>(node, kUSDConfigurePrimParamFixKindHierarchy)->setValue(true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A/B/C")).IsModel());
    // Fix Kind Hierarchy alone writes nothing on the configured prim.
    EXPECT_EQ(std::vector<std::string>(), authoredFields(payload, "/World/A/B/C"));
}

TEST_F(ConfigurePrimTest, DefineOnATypedPrimWarns)
{
    NodePtr node = createConfigure("/World/Plain + /World/Bare");
    ASSERT_TRUE(node != nullptr);
    setChoice(node, kUSDConfigurePrimParamSpecifier, "def");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("Define does not change")) << message;
    EXPECT_NE(std::string::npos, message.find("/World/Plain")) << message;
    EXPECT_EQ(std::string::npos, message.find("/World/Bare")) << message;
}

TEST_F(ConfigurePrimTest, ClassWarnsThatThePrimsLeaveTheScene)
{
    NodePtr node = createConfigure("/World/Plain");
    ASSERT_TRUE(node != nullptr);
    setChoice(node, kUSDConfigurePrimParamSpecifier, "class");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("Class turns /World/Plain")) << message;
}

TEST_F(ConfigurePrimTest, WarningsComposeAndClear)
{
    NodePtr node = createConfigure("/World/Plain");
    ASSERT_TRUE(node != nullptr);
    setChoice(node, kUSDConfigurePrimParamSpecifier, "class");
    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    ASSERT_NE(std::string(), getMessage(node));

    // Several warnings show together.
    getKnob<KnobString>(node, kUSDConfigurePrimParamPrimPattern)->setValue(std::string("/World/Plain + %missing"));
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("Class turns")) << message;
    EXPECT_NE(std::string::npos, message.find("%missing")) << message;

    // A clean configuration clears the message.
    getKnob<KnobString>(node, kUSDConfigurePrimParamPrimPattern)->setValue(std::string("/World/Plain"));
    setChoice(node, kUSDConfigurePrimParamSpecifier, "over");
    setChoice(node, kUSDConfigurePrimParamKind, "group");
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_EQ(std::string(), getMessage(node));
    EXPECT_FALSE(node->hasPersistentMessage());
}

TEST_F(ConfigurePrimTest, TheLayerChangesWithAnAuthoredValue)
{
    NodePtr node = createConfigure("/World/A/B/C");
    ASSERT_TRUE(node != nullptr);
    setChoice(node, kUSDConfigurePrimParamKind, "group");
    ScenePayload first;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &first));
    ScenePayload again;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &again));
    EXPECT_EQ(first.getStackHash(), again.getStackHash());

    setChoice(node, kUSDConfigurePrimParamKind, "assembly");
    ScenePayload changed;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &changed));
    EXPECT_NE(first.getStackHash(), changed.getStackHash());
    EXPECT_EQ(std::string("assembly"), composedKind(SceneOps::compose(changed), "/World/A/B/C"));
}

TEST_F(ConfigurePrimTest, APlainPathReactivatesAnInactivePrim)
{
    NodePtr node = createAfterInactiveB("/World/A/B");
    ASSERT_TRUE(node != nullptr);
    setBool(node, kUSDConfigurePrimParamActive, true);

    ScenePayload input;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node->getInput(0), &input));
    PXR_NS::UsdStageRefPtr inputStage = SceneOps::compose(input);
    ASSERT_TRUE(inputStage != nullptr);
    const PXR_NS::UsdPrim inactive = inputStage->GetPrimAtPath(PXR_NS::SdfPath("/World/A/B"));
    ASSERT_TRUE(inactive.IsValid());
    EXPECT_FALSE(inactive.IsActive());

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A/B"));
    ASSERT_TRUE(prim.IsValid());
    EXPECT_TRUE(prim.IsActive());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A/B/C")).IsValid());
    EXPECT_EQ(std::string(), getMessage(node));
}

TEST_F(ConfigurePrimTest, AWildcardSkipsAnInactivePrim)
{
    NodePtr node = createAfterInactiveB("/World/A/*");
    ASSERT_TRUE(node != nullptr);
    setBool(node, kUSDConfigurePrimParamActive, true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("matches no prim")) << message;
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A/B"));
    ASSERT_TRUE(prim.IsValid());
    EXPECT_FALSE(prim.IsActive());
}

TEST_F(ConfigurePrimTest, APlainPathBelowAnInactiveAncestorWarns)
{
    NodePtr node = createAfterInactiveB("/World/A/B/C");
    ASSERT_TRUE(node != nullptr);
    setChoice(node, kUSDConfigurePrimParamKind, "group");
    setBool(node, kUSDConfigurePrimParamActive, true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("/World/A/B/C sit below an inactive ancestor")) << message;
    const std::vector<std::string> fields = authoredFields(payload, "/World/A/B/C");
    EXPECT_NE(fields.end(), std::find(fields.begin(), fields.end(), "kind"));
    EXPECT_NE(fields.end(), std::find(fields.begin(), fields.end(), "active"));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A/B/C")).IsValid());
}

TEST_F(ConfigurePrimTest, APlainPathBelowAnInactiveAncestorIsAuthoredAsWritten)
{
    NodePtr node = createAfterInactiveB("/World/A/B/Missing");
    ASSERT_TRUE(node != nullptr);
    setBool(node, kUSDConfigurePrimParamActive, true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const std::string message = getMessage(node);
    EXPECT_EQ(std::string::npos, message.find("matches no prim")) << message;
    EXPECT_NE(std::string::npos, message.find("/World/A/B/Missing sit below an inactive ancestor")) << message;
    const std::vector<std::string> fields = authoredFields(payload, "/World/A/B/Missing");
    EXPECT_NE(fields.end(), std::find(fields.begin(), fields.end(), "active"));
}

TEST_F(ConfigurePrimTest, ADescendantAReferenceBringsBelowAnInactiveAncestorIsAuthoredAndWarned)
{
    NodePtr reader = createReader("referencing.usda", kReferencingScene);
    ASSERT_TRUE(reader != nullptr);
    NodePtr deactivate = createConfigure("/World/A");
    ASSERT_TRUE(deactivate != nullptr);
    ASSERT_TRUE(deactivate->replaceInput(reader, 0));
    setBool(deactivate, kUSDConfigurePrimParamActive, false);
    NodePtr node = createConfigure("/World/A/Inst/Leaf");
    ASSERT_TRUE(node != nullptr);
    ASSERT_TRUE(node->replaceInput(deactivate, 0));
    setChoice(node, kUSDConfigurePrimParamKind, "component");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("/World/A/Inst/Leaf sit below an inactive ancestor")) << message;
    const std::vector<std::string> fields = authoredFields(payload, "/World/A/Inst/Leaf");
    EXPECT_NE(fields.end(), std::find(fields.begin(), fields.end(), "kind"));

    NodePtr reactivate = createConfigure("/World/A");
    ASSERT_TRUE(reactivate != nullptr);
    ASSERT_TRUE(reactivate->replaceInput(node, 0));
    setBool(reactivate, kUSDConfigurePrimParamActive, true);
    ScenePayload reactivated;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(reactivate, &reactivated));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(reactivated);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_EQ(std::string("Cube"), stage->GetPrimAtPath(PXR_NS::SdfPath("/World/A/Inst/Leaf")).GetTypeName().GetString());
    EXPECT_EQ(std::string("component"), composedKind(stage, "/World/A/Inst/Leaf"));
}

TEST_F(ConfigurePrimTest, FixKindHierarchySkipsAPrimBelowAnInactiveAncestorWithoutKind)
{
    NodePtr node = createAfterInactiveB("/World/A/B/C");
    ASSERT_TRUE(node != nullptr);
    getKnob<KnobBool>(node, kUSDConfigurePrimParamFixKindHierarchy)->setValue(true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("Fix Kind Hierarchy could not inspect /World/A/B/C")) << message;
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_EQ(std::string(), composedKind(stage, "/World/A"));
    EXPECT_EQ(std::string(), composedKind(stage, "/World/A/B"));

    // With a field to author the prim is configured, and still named.
    setBool(node, kUSDConfigurePrimParamActive, true);
    ScenePayload configured;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &configured));
    message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("Fix Kind Hierarchy could not inspect /World/A/B/C")) << message;
    EXPECT_NE(std::string::npos, message.find("/World/A/B/C sit below an inactive ancestor")) << message;
    EXPECT_EQ(std::vector<std::string>(), authoredFields(configured, "/World/A"));
}

TEST_F(ConfigurePrimTest, DefineBelowAnInactiveAncestorNamesThePrim)
{
    NodePtr node = createAfterInactiveB("/World/A/B/C");
    ASSERT_TRUE(node != nullptr);
    setChoice(node, kUSDConfigurePrimParamSpecifier, "def");

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    const std::string message = getMessage(node);
    EXPECT_NE(std::string::npos, message.find("Define cannot read the type of /World/A/B/C")) << message;
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(layer != nullptr);
    PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(PXR_NS::SdfPath("/World/A/B/C"));
    ASSERT_TRUE(bool(spec));
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, spec->GetSpecifier());
}

TEST_F(ConfigurePrimTest, FixKindHierarchyGroupsAboveAPrimBelowAnInactiveAncestor)
{
    NodePtr node = createAfterInactiveB("/World/A/B/C");
    ASSERT_TRUE(node != nullptr);
    setChoice(node, kUSDConfigurePrimParamKind, "component");
    getKnob<KnobBool>(node, kUSDConfigurePrimParamFixKindHierarchy)->setValue(true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_EQ(std::string("group"), composedKind(stage, "/World/A"));
    EXPECT_EQ(std::string("group"), composedKind(stage, "/World/A/B"));
    EXPECT_EQ(std::string("assembly"), composedKind(stage, "/World"));
    const std::string message = getMessage(node);
    EXPECT_EQ(std::string::npos, message.find("could not inspect")) << message;
}

namespace {

struct InControl {
    const char* control;
    const char* knob;
    bool hasToggle;
};

const InControl kInControls[] = {
    { "Prim Pattern", kUSDConfigurePrimParamPrimPattern, false },
    { "Kind", kUSDConfigurePrimParamKind, true },
    { "Fix Kind Hierarchy", kUSDConfigurePrimParamFixKindHierarchy, false },
    { "Active", kUSDConfigurePrimParamActive, true },
    { "Instanceable", kUSDConfigurePrimParamInstanceable, true },
    { "Hide Prim In Scene Graph", kUSDConfigurePrimParamHidden, true },
    { "Specifier", kUSDConfigurePrimParamSpecifier, true },
    { "Asset Identifier", kUSDConfigurePrimParamAssetIdentifier, true },
    { "Asset Name", kUSDConfigurePrimParamAssetName, true },
    { "Asset Version", kUSDConfigurePrimParamAssetVersion, true },
    { "Asset Dependencies", kUSDConfigurePrimParamAssetDependencies, true },
    { "Asset Info table", kUSDConfigurePrimParamAssetInfo, false },
    { "Custom Data table", kUSDConfigurePrimParamCustomData, false },
};

struct OutControl {
    const char* control;
    const char* knob;
};

const OutControl kOutControls[] = {
    { "Sampling Behavior", "samplingBehavior" },
    { "Start Frame", "startFrame" },
    { "End Frame", "endFrame" },
    { "Frame Increment", "frameIncrement" },
    { "Subframe Sampling", "subframeSampling" },
    { "Shutter", "shutter" },
    { "Samples", "samples" },
    { "Always Include Frame Sample", "alwaysIncludeFrameSample" },
    { "Purpose", "purpose" },
    { "Proxy Primitive", "proxyPrim" },
    { "Visibility", "visibility" },
    { "Set Extents", "setExtents" },
    { "Extent", "extent" },
    { "Apply Draw Mode", "applyDrawMode" },
    { "Draw Mode", "drawMode" },
    { "Draw Mode Color", "drawModeColor" },
    { "Card Geometry", "cardGeometry" },
    { "Card Texture X Positive", "cardTextureXPos" },
    { "Card Texture Y Positive", "cardTextureYPos" },
    { "Card Texture Z Positive", "cardTextureZPos" },
    { "Card Texture X Negative", "cardTextureXNeg" },
    { "Card Texture Y Negative", "cardTextureYNeg" },
    { "Card Texture Z Negative", "cardTextureZNeg" },
    { "Type", "primType" },
    { "Apply API Schemas", "apiSchemas" },
    { "Asset Thumbnail", "thumbnail" },
    { "Icon", "icon" },
    { "Catalog Parent Path", "catalogParentPath" },
    { "Allow LOPs to Edit This Primitive", "allowLopsEdit" },
    { "Allow Viewport Selection", "allowViewportSelection" },
};

} // namespace

TEST_F(ConfigurePrimTest, EveryInControlHasItsKnobAndToggle)
{
    NodePtr node = createConfigure("/World");
    ASSERT_TRUE(node != nullptr);
    for (const InControl& in : kInControls) {
        EXPECT_TRUE(node->getKnobByName(in.knob) != nullptr) << "In control without a knob: " << in.control << " (" << in.knob << ")";
        const std::string companion = std::string(in.knob) + "Authored";
        const bool found = node->getKnobByName(companion) != nullptr;
        EXPECT_EQ(in.hasToggle, found) << (in.hasToggle ? "In control without its toggle: " : "In control with an unexpected toggle: ")
                                       << in.control << " (" << companion << ")";
    }
}

TEST_F(ConfigurePrimTest, EveryOutControlHasNoKnob)
{
    NodePtr node = createConfigure("/World");
    ASSERT_TRUE(node != nullptr);
    for (const OutControl& out : kOutControls) {
        EXPECT_TRUE(node->getKnobByName(out.knob) == nullptr) << "Out control has a knob: " << out.control << " (" << out.knob << ")";
        EXPECT_TRUE(node->getKnobByName(std::string(out.knob) + "Authored") == nullptr) << "Out control has a toggle: " << out.control << " (" << out.knob << "Authored)";
    }
}
