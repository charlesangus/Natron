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

#include <pxr/usd/usdGeom/cube.h>

#include "Global/Macros.h"

#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDInline.h"
#include "Engine/Nodes/Scene/USDInlineParse.h"
#include "Engine/Nodes/Scene/USDSetAttribute.h"
#include "Engine/Nodes/Scene/USDSphere.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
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

std::string
getMessage(const NodePtr& node)
{
    QString message;
    int type = -1;

    if (!node->hasPersistentMessage()) {
        return std::string();
    }
    node->getPersistentMessage(&message, &type, false);

    return message.toStdString();
}

bool
writeFile(const QString& path,
          const std::string& text)
{
    QFile file(path);

    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }

    return file.write(text.data(), (qint64)text.size()) == (qint64)text.size();
}

const char* const kBadThirdLine = "#usda 1.0\n"
                                  "def Xform \"A\" {\n"
                                  "    this is not usda\n"
                                  "}\n";

const char* const kAssetFile = "#usda 1.0\n"
                               "(\n"
                               "    defaultPrim = \"Asset\"\n"
                               ")\n"
                               "def Xform \"Asset\" {\n"
                               "    def Xform \"Child\" {\n"
                               "    }\n"
                               "}\n";
} // anonymous namespace

class USDInlineTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static EffectInstance::RenderRoIRetCode evaluate(const NodePtr& node,
                                                     ScenePayload* payload)
    {
        std::string error;

        return node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), payload, &error);
    }

    NodePtr createSphere()
    {
        NodePtr sphere = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSPHERE));

        EXPECT_TRUE(bool(sphere));

        return sphere;
    }

    // A USDInline holding text, over upstream when there is one.
    NodePtr createInline(const NodePtr& upstream,
                         const std::string& text)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDINLINE));

        EXPECT_TRUE(bool(node));
        if (!node) {
            return NodePtr();
        }
        if (upstream) {
            EXPECT_TRUE(node->connectInput(upstream, 0));
        }
        setText(node, text);

        return node;
    }

    static void setText(const NodePtr& node,
                        const std::string& text)
    {
        KnobStringPtr source = getKnob<KnobString>(node, kUSDInlineParamUSDSource);

        ASSERT_TRUE(bool(source));
        source->setValue(text);
    }

    void setProjectDirectory(const std::string& directory)
    {
        KnobPathPtr variables = getApp()->getProject()->getEnvVarKnob();

        ASSERT_TRUE(bool(variables));
        std::list<std::vector<std::string>> table;
        variables->getTable(&table);
        bool found = false;
        for (std::vector<std::string>& row : table) {
            if ((row.size() == 2) && (row[0] == NATRON_PROJECT_ENV_VAR_NAME)) {
                row[1] = directory;
                found = true;
            }
        }
        if (!found) {
            table.push_back(std::vector<std::string> { NATRON_PROJECT_ENV_VAR_NAME, directory });
        }
        variables->setTable(table);
    }

    static PXR_NS::SdfPath pathOf(const NodePtr& node)
    {
        return PXR_NS::SdfPath("/" + node->getScriptName());
    }

    // "over" text on the sphere's prim, with body inside it.
    static std::string overSphere(const NodePtr& sphere,
                                  const std::string& body)
    {
        return "#usda 1.0\nover \"" + sphere->getScriptName() + "\" {\n" + body + "\n}\n";
    }

    static bool getDoubleSided(const ScenePayload& payload,
                               const PXR_NS::SdfPath& path,
                               bool* value)
    {
        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        const PXR_NS::UsdGeomGprim gprim(stage ? stage->GetPrimAtPath(path) : PXR_NS::UsdPrim());

        return gprim && gprim.GetDoubleSidedAttr().Get(value);
    }
};

// importUsdText

TEST_F(USDInlineTest, ParseReplacesTheLayerContent)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("parse");
    ASSERT_TRUE(bool(layer));
    PXR_NS::SdfCreatePrimInLayer(layer, PXR_NS::SdfPath("/Old"));

    std::vector<std::string> warnings;
    std::string error;
    int line = -1;
    EXPECT_TRUE(USDInlineParse::importUsdText(layer, "#usda 1.0\ndef Xform \"A\" {\n    double x = 2\n}\n", &warnings, &error, &line));
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_EQ(0, line);
    EXPECT_FALSE(bool(layer->GetPrimAtPath(PXR_NS::SdfPath("/Old"))));
    PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(PXR_NS::SdfPath("/A"));
    ASSERT_TRUE(bool(spec));
    EXPECT_EQ(PXR_NS::SdfSpecifierDef, spec->GetSpecifier());
    EXPECT_EQ(PXR_NS::TfToken("Xform"), spec->GetTypeName());
}

TEST_F(USDInlineTest, ParseErrorNamesTheLineAndLeavesTheLayer)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("parse");
    ASSERT_TRUE(bool(layer));
    PXR_NS::SdfCreatePrimInLayer(layer, PXR_NS::SdfPath("/Old"));

    std::string error;
    int line = -1;
    EXPECT_FALSE(USDInlineParse::importUsdText(layer, kBadThirdLine, nullptr, &error, &line));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(3, line) << error;
    EXPECT_EQ(3, USDInlineParse::findLineNumber(error.substr(0, error.find('\n')))) << error;
    EXPECT_TRUE(bool(layer->GetPrimAtPath(PXR_NS::SdfPath("/Old"))));
}

TEST_F(USDInlineTest, ParseOfAUsdcHeaderFails)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("parse");
    ASSERT_TRUE(bool(layer));

    std::string error;
    EXPECT_FALSE(USDInlineParse::importUsdText(layer, "#usdc 1.0\ndef Xform \"A\" {\n}\n", nullptr, &error, nullptr));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(bool(layer->GetPrimAtPath(PXR_NS::SdfPath("/A"))));
}

TEST_F(USDInlineTest, ParseOfTheHeaderAloneGivesAnEmptyLayer)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("parse");
    ASSERT_TRUE(bool(layer));
    PXR_NS::SdfCreatePrimInLayer(layer, PXR_NS::SdfPath("/Old"));

    std::string error;
    EXPECT_TRUE(USDInlineParse::importUsdText(layer, "#usda 1.0\n", nullptr, &error, nullptr)) << error;
    EXPECT_TRUE(error.empty()) << error;
    EXPECT_TRUE(layer->GetRootPrims().empty());
}

TEST_F(USDInlineTest, ParseOfADuplicatePrimFailsOnItsLine)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("parse");
    ASSERT_TRUE(bool(layer));

    std::string error;
    int line = -1;
    EXPECT_FALSE(USDInlineParse::importUsdText(layer, "#usda 1.0\ndef Xform \"A\" {\n}\ndef Xform \"A\" {\n}\n", nullptr, &error, &line));
    EXPECT_EQ(4, line) << error;
    const std::string message = USDInlineParse::withoutLocation(error.substr(0, error.find('\n')));
    EXPECT_NE(std::string::npos, message.find("Duplicate prim")) << error;
    ASSERT_FALSE(message.empty());
    EXPECT_NE(':', message[0]) << error;
}

TEST_F(USDInlineTest, ParseOfBlankTextEmptiesTheLayer)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("parse");
    ASSERT_TRUE(bool(layer));
    PXR_NS::SdfCreatePrimInLayer(layer, PXR_NS::SdfPath("/Old"));

    std::string error;
    EXPECT_TRUE(USDInlineParse::importUsdText(layer, " \n\t\n", nullptr, &error, nullptr)) << error;
    EXPECT_TRUE(layer->GetRootPrims().empty());
}

TEST_F(USDInlineTest, ParseKeepsTheTextsLayerMetadata)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("parse");
    ASSERT_TRUE(bool(layer));

    std::string error;
    ASSERT_TRUE(USDInlineParse::importUsdText(layer, "#usda 1.0\n(\n    metersPerUnit = 1\n    upAxis = \"Z\"\n)\n", nullptr, &error, nullptr)) << error;
    PXR_NS::VtValue meters;
    ASSERT_TRUE(layer->HasField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdGeomTokens->metersPerUnit, &meters));
    ASSERT_TRUE(meters.IsHolding<double>());
    EXPECT_EQ(1., meters.UncheckedGet<double>());
    PXR_NS::VtValue upAxis;
    ASSERT_TRUE(layer->HasField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdGeomTokens->upAxis, &upAxis));
    ASSERT_TRUE(upAxis.IsHolding<PXR_NS::TfToken>());
    EXPECT_EQ(PXR_NS::UsdGeomTokens->z, upAxis.UncheckedGet<PXR_NS::TfToken>());
}

TEST_F(USDInlineTest, FindLineNumberToleratesMessagesWithoutOne)
{
    EXPECT_EQ(7, USDInlineParse::findLineNumber("syntax error at 'x' in <string> on line 7"));
    EXPECT_EQ(12, USDInlineParse::findLineNumber("Line 12, column 3: unexpected token"));
    EXPECT_EQ(4, USDInlineParse::findLineNumber("<string>:4:9: parse error"));
    EXPECT_EQ(3, USDInlineParse::findLineNumber(":3:5: Expected } at x"));
    EXPECT_EQ(3, USDInlineParse::findLineNumber("anon:0x1234:inline.usda:3:5: Expected } at x"));
    EXPECT_EQ(0, USDInlineParse::findLineNumber("Failed at 10:30:45: timeout"));
    EXPECT_EQ(0, USDInlineParse::findLineNumber("Failed to parse the text"));
    EXPECT_EQ(0, USDInlineParse::findLineNumber(""));
    EXPECT_EQ(0, USDInlineParse::findLineNumber("line 123456789012345"));
}

TEST_F(USDInlineTest, WithoutLocationDropsOnlyALeadingLocation)
{
    EXPECT_EQ(std::string("Expected } at x"), USDInlineParse::withoutLocation(":3:5: Expected } at x"));
    EXPECT_EQ(std::string("Expected } at x"), USDInlineParse::withoutLocation("anon:0x1234:inline.usda:3:5: Expected } at x"));
    EXPECT_EQ(std::string("Failed at 10:30:45: timeout"), USDInlineParse::withoutLocation("Failed at 10:30:45: timeout"));
    EXPECT_EQ(std::string("syntax error on line 7"), USDInlineParse::withoutLocation("syntax error on line 7"));
}

TEST_F(USDInlineTest, AnchorMakesOnlyRelativeAssetPathsAbsolute)
{
    PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("anchor");
    ASSERT_TRUE(bool(layer));
    layer->SetSubLayerPaths({ "sub.usda", "/absolute/sub.usda", "scheme:sub.usda", "`\"{NAME}.usda\"`" });
    PXR_NS::SdfPrimSpecHandle spec = PXR_NS::SdfCreatePrimInLayer(layer, PXR_NS::SdfPath("/Ref"));
    ASSERT_TRUE(bool(spec));
    spec->GetReferenceList().Prepend(PXR_NS::SdfReference("./assets/../ref.usda"));

    USDInlineParse::anchorAssetPaths(layer, "/project/dir");

    const std::vector<std::string> sublayers = layer->GetSubLayerPaths();
    ASSERT_EQ(4u, sublayers.size());
    EXPECT_EQ(std::string("/project/dir/sub.usda"), sublayers[0]);
    EXPECT_EQ(std::string("/absolute/sub.usda"), sublayers[1]);
    EXPECT_EQ(std::string("scheme:sub.usda"), sublayers[2]);
    EXPECT_EQ(std::string("`\"{NAME}.usda\"`"), sublayers[3]);
    const PXR_NS::SdfReferenceVector references = layer->GetPrimAtPath(PXR_NS::SdfPath("/Ref"))->GetReferenceList().GetPrependedItems();
    ASSERT_EQ(1u, references.size());
    EXPECT_EQ(std::string("/project/dir/ref.usda"), references.front().GetAssetPath());
    EXPECT_EQ(std::string("/project/dir/a.usda"), SceneNodeAuthoring::anchorAssetPath("a.usda", "/project/dir"));
    EXPECT_EQ(std::string(), SceneNodeAuthoring::anchorAssetPath("", "/project/dir"));
}

// The node

TEST_F(USDInlineTest, TheSourceKnobIsLabelledByItsName)
{
    NodePtr node = createInline(NodePtr(), "#usda 1.0\n");
    ASSERT_TRUE(bool(node));
    KnobStringPtr source = getKnob<KnobString>(node, kUSDInlineParamUSDSource);
    ASSERT_TRUE(bool(source));
    EXPECT_EQ(std::string("USD Source"), source->getLabel());
    EXPECT_TRUE(source->isMultiLine());
}

TEST_F(USDInlineTest, AnOverComposesOverTheInputAndKeepsItsOtherAttributes)
{
    NodePtr sphere = createSphere();
    ASSERT_TRUE(bool(sphere));
    ScenePayload upstream;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(sphere, &upstream));
    PXR_NS::UsdStageRefPtr upstreamStage = SceneOps::compose(upstream);
    ASSERT_TRUE(bool(upstreamStage));
    PXR_NS::VtVec3fArray upstreamPoints;
    ASSERT_TRUE(PXR_NS::UsdGeomMesh(upstreamStage->GetPrimAtPath(pathOf(sphere))).GetPointsAttr().Get(&upstreamPoints, PXR_NS::UsdTimeCode(1.)));

    NodePtr node = createInline(sphere, overSphere(sphere, "    uniform bool doubleSided = 1\n    double natron:inlineValue = 5"));
    ASSERT_TRUE(bool(node));
    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage()) << getMessage(node);

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(pathOf(sphere));
    ASSERT_TRUE(prim.IsValid());
    double value = 0.;
    EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("natron:inlineValue")).Get(&value));
    EXPECT_EQ(5., value);
    bool doubleSided = false;
    EXPECT_TRUE(PXR_NS::UsdGeomGprim(prim).GetDoubleSidedAttr().Get(&doubleSided));
    EXPECT_TRUE(doubleSided);
    PXR_NS::VtVec3fArray points;
    ASSERT_TRUE(PXR_NS::UsdGeomMesh(prim).GetPointsAttr().Get(&points, PXR_NS::UsdTimeCode(1.)));
    EXPECT_EQ(upstreamPoints, points);
}

TEST_F(USDInlineTest, TextDefiningAPrimAddsIt)
{
    NodePtr sphere = createSphere();
    ASSERT_TRUE(bool(sphere));
    NodePtr node = createInline(sphere, "#usda 1.0\ndef Xform \"Added\" {\n    def Cube \"Box\" {\n    }\n}\n");
    ASSERT_TRUE(bool(node));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(bool(PXR_NS::UsdGeomCube(stage->GetPrimAtPath(PXR_NS::SdfPath("/Added/Box")))));
    EXPECT_TRUE(stage->GetPrimAtPath(pathOf(sphere)).IsValid());
}

TEST_F(USDInlineTest, ASyntaxErrorFailsTheNodeWithTheLine)
{
    NodePtr sphere = createSphere();
    ASSERT_TRUE(bool(sphere));
    NodePtr node = createInline(sphere, kBadThirdLine);
    ASSERT_TRUE(bool(node));

    ScenePayload payload;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(bool(getTopLayer(payload)));
    const std::string message = getMessage(node);
    EXPECT_EQ(0u, message.find("line 3: ")) << message;
    const std::string firstLine = message.substr(0, message.find('\n'));
    EXPECT_EQ(std::string::npos, firstLine.find(":3:", 8)) << message;

    // Fixing the text clears the error.
    setText(node, overSphere(sphere, "    uniform bool doubleSided = 1"));
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage()) << getMessage(node);
}

TEST_F(USDInlineTest, TheTextsLayerMetadataIsKeptAndTheRestComesFromTheInput)
{
    NodePtr sphere = createSphere();
    ASSERT_TRUE(bool(sphere));
    NodePtr node = createInline(sphere, "#usda 1.0\n(\n    metersPerUnit = 1\n)\n");
    ASSERT_TRUE(bool(node));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_EQ(1., payload.getMetadata().metersPerUnit);
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    EXPECT_EQ(1., layer->GetField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdGeomTokens->metersPerUnit).Get<double>());
    EXPECT_TRUE(layer->HasTimeCodesPerSecond());
    EXPECT_EQ(payload.getMetadata().timeCodesPerSecond, layer->GetTimeCodesPerSecond());
    EXPECT_TRUE(layer->HasField(PXR_NS::SdfPath::AbsoluteRootPath(), PXR_NS::UsdGeomTokens->upAxis));
}

TEST_F(USDInlineTest, BlankTextPassesTheInputThrough)
{
    NodePtr sphere = createSphere();
    ASSERT_TRUE(bool(sphere));
    ScenePayload upstream;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(sphere, &upstream));
    NodePtr node = createInline(sphere, "  \n");
    ASSERT_TRUE(bool(node));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_EQ(getTopLayer(upstream), getTopLayer(payload));
    EXPECT_FALSE(node->hasPersistentMessage()) << getMessage(node);
}

TEST_F(USDInlineTest, TheDefaultTextLeavesTheInputUnchanged)
{
    NodePtr sphere = createSphere();
    ASSERT_TRUE(bool(sphere));
    ScenePayload upstream;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(sphere, &upstream));
    NodePtr node = createInline(sphere, "#usda 1.0\n\n");
    ASSERT_TRUE(bool(node));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage()) << getMessage(node);
    PXR_NS::UsdStageRefPtr upstreamStage = SceneOps::compose(upstream);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(upstreamStage));
    ASSERT_TRUE(bool(stage));

    std::vector<std::string> upstreamPrims;
    for (const PXR_NS::UsdPrim& prim : upstreamStage->Traverse()) {
        upstreamPrims.push_back(prim.GetPath().GetString());
    }
    std::vector<std::string> prims;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        prims.push_back(prim.GetPath().GetString());
        const PXR_NS::UsdPrim before = upstreamStage->GetPrimAtPath(prim.GetPath());
        ASSERT_TRUE(before.IsValid()) << prim.GetPath().GetString();
        EXPECT_EQ(before.GetTypeName(), prim.GetTypeName()) << prim.GetPath().GetString();
        const std::vector<PXR_NS::UsdAttribute> attributes = prim.GetAttributes();
        EXPECT_EQ(before.GetAttributes().size(), attributes.size()) << prim.GetPath().GetString();
        for (const PXR_NS::UsdAttribute& attribute : attributes) {
            const PXR_NS::UsdAttribute original = before.GetAttribute(attribute.GetName());
            ASSERT_TRUE(original.IsValid()) << attribute.GetPath().GetString();
            PXR_NS::VtValue value;
            PXR_NS::VtValue originalValue;
            EXPECT_EQ(original.Get(&originalValue, PXR_NS::UsdTimeCode(1.)), attribute.Get(&value, PXR_NS::UsdTimeCode(1.))) << attribute.GetPath().GetString();
            EXPECT_EQ(originalValue, value) << attribute.GetPath().GetString();
        }
    }
    EXPECT_EQ(upstreamPrims, prims);
}

TEST_F(USDInlineTest, TheSameTextReusesItsLayer)
{
    NodePtr sphere = createSphere();
    ASSERT_TRUE(bool(sphere));
    NodePtr node = createInline(sphere, overSphere(sphere, "    uniform bool doubleSided = 1"));
    ASSERT_TRUE(bool(node));

    ScenePayload first;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &first));
    ScenePayload second;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &second));
    ASSERT_TRUE(bool(getTopLayer(first)));
    EXPECT_EQ(getTopLayer(first), getTopLayer(second));

    setText(node, overSphere(sphere, "    uniform bool doubleSided = 0"));
    ScenePayload edited;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &edited));
    EXPECT_NE(getTopLayer(first), getTopLayer(edited));
    bool doubleSided = true;
    ASSERT_TRUE(getDoubleSided(edited, pathOf(sphere), &doubleSided));
    EXPECT_FALSE(doubleSided);
}

// Strength and composition

TEST_F(USDInlineTest, TheTextLayerIsTheStrongestAtTheNode)
{
    NodePtr first = createInline(NodePtr(), "#usda 1.0\ndef Xform \"A\" {\n    double natron:value = 1\n    double natron:kept = 3\n}\n");
    ASSERT_TRUE(bool(first));
    NodePtr second = createInline(first, "#usda 1.0\nover \"A\" {\n    double natron:value = 2\n}\n");
    ASSERT_TRUE(bool(second));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(second, &payload));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    EXPECT_TRUE(bool(layer->GetPrimAtPath(PXR_NS::SdfPath("/A"))));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/A"));
    double value = 0.;
    EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("natron:value")).Get(&value));
    EXPECT_EQ(2., value);
    EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("natron:kept")).Get(&value));
    EXPECT_EQ(3., value);
}

TEST_F(USDInlineTest, ADefOfAPrimTheInputDefinesComposesByStrength)
{
    NodePtr first = createInline(NodePtr(), "#usda 1.0\ndef Xform \"A\" {\n    double natron:value = 1\n    double natron:kept = 3\n}\n");
    ASSERT_TRUE(bool(first));
    NodePtr second = createInline(first, "#usda 1.0\ndef Xform \"A\" {\n    double natron:value = 2\n}\n");
    ASSERT_TRUE(bool(second));

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(second, &payload));
    EXPECT_FALSE(second->hasPersistentMessage()) << getMessage(second);
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/A"));
    ASSERT_TRUE(prim.IsValid());
    double value = 0.;
    EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("natron:value")).Get(&value));
    EXPECT_EQ(2., value);
    EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("natron:kept")).Get(&value));
    EXPECT_EQ(3., value);
}

TEST_F(USDInlineTest, ANodeDownstreamOverridesTheText)
{
    NodePtr sphere = createSphere();
    ASSERT_TRUE(bool(sphere));
    NodePtr node = createInline(sphere, overSphere(sphere, "    uniform bool doubleSided = 1"));
    ASSERT_TRUE(bool(node));
    NodePtr setter = createNode(QString::fromUtf8(PLUGINID_NATRON_USDSETATTRIBUTE));
    ASSERT_TRUE(bool(setter));
    EXPECT_TRUE(setter->connectInput(node, 0));
    getKnob<KnobString>(setter, kUSDSetAttributeParamPrimPattern)->setValue(pathOf(sphere).GetString());
    getKnob<KnobString>(setter, kUSDSetAttributeParamAttributeName)->setValue(std::string("doubleSided"));
    getKnob<KnobChoice>(setter, kUSDSetAttributeParamValueType)->setValueFromID("bool", 0);
    KnobBoolPtr value = getKnob<KnobBool>(setter, kUSDSetAttributeParamValue);
    ASSERT_TRUE(bool(value));
    value->setValue(false);

    ScenePayload atInline;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &atInline));
    bool doubleSided = false;
    ASSERT_TRUE(getDoubleSided(atInline, pathOf(sphere), &doubleSided));
    EXPECT_TRUE(doubleSided);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(setter, &payload));
    ASSERT_TRUE(getDoubleSided(payload, pathOf(sphere), &doubleSided));
    EXPECT_FALSE(doubleSided);
}

TEST_F(USDInlineTest, RelativePathsResolveAgainstTheProjectDirectory)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeFile(dir.filePath(QString::fromUtf8("sub.usda")), "#usda 1.0\ndef Xform \"FromSub\" {\n}\n"));
    ASSERT_TRUE(QDir(dir.path()).mkpath(QString::fromUtf8("assets")));
    ASSERT_TRUE(writeFile(dir.filePath(QString::fromUtf8("assets/ref.usda")), kAssetFile));
    setProjectDirectory(dir.path().toStdString());

    NodePtr node = createInline(NodePtr(),
                                "#usda 1.0\n"
                                "(\n"
                                "    subLayers = [@./sub.usda@]\n"
                                ")\n"
                                "def Xform \"Ref\" (\n"
                                "    references = @assets/ref.usda@\n"
                                ")\n"
                                "{\n"
                                "}\n");
    ASSERT_TRUE(bool(node));
    USDInline* effect = dynamic_cast<USDInline*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    EXPECT_EQ(QDir::cleanPath(dir.path()).toStdString(), effect->getAnchorDirectory());

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::SdfLayerRefPtr layer = getTopLayer(payload);
    ASSERT_TRUE(bool(layer));
    const std::vector<std::string> sublayers = layer->GetSubLayerPaths();
    ASSERT_EQ(1u, sublayers.size());
    EXPECT_EQ(QDir::cleanPath(dir.filePath(QString::fromUtf8("sub.usda"))).toStdString(), sublayers.front());

    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/FromSub")).IsValid());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Ref/Child")).IsValid());
}

TEST_F(USDInlineTest, APayloadInTheTextIsUnloadedUntilLoaded)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(writeFile(dir.filePath(QString::fromUtf8("lazy.usda")), kAssetFile));
    setProjectDirectory(dir.path().toStdString());

    NodePtr node = createInline(NodePtr(),
                                "#usda 1.0\n"
                                "def Xform \"Lazy\" (\n"
                                "    payload = @lazy.usda@\n"
                                ")\n"
                                "{\n"
                                "}\n");
    ASSERT_TRUE(bool(node));
    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));

    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("inline-test-root");
    ASSERT_TRUE(bool(root));
    root->SetSubLayerPaths(SceneOps::getSubLayerPaths(payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::openStage(root, PXR_NS::UsdStage::LoadNone);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::SdfPath lazy("/Lazy");
    ASSERT_TRUE(stage->GetPrimAtPath(lazy).IsValid());
    EXPECT_TRUE(stage->GetPrimAtPath(lazy).HasAuthoredPayloads());
    EXPECT_FALSE(stage->GetPrimAtPath(lazy).IsLoaded());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Lazy/Child")).IsValid());

    stage->Load(lazy);
    EXPECT_TRUE(stage->GetPrimAtPath(lazy).IsLoaded());
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Lazy/Child")).IsValid());
}
