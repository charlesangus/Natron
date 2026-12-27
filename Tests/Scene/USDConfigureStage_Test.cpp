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

#include <list>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDConfigureStage.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
}

bool
writeText(const QString& path,
          const std::string& text)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }

    return file.write(text.c_str(), (qint64)text.size()) == (qint64)text.size();
}

bool
hasPrim(const PXR_NS::UsdStageRefPtr& stage,
        const char* path)
{
    return stage && stage->GetPrimAtPath(PXR_NS::SdfPath(path)).IsValid();
}

bool
isLoaded(const PXR_NS::UsdStageRefPtr& stage,
         const char* path)
{
    const PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(path)) : PXR_NS::UsdPrim();

    return prim.IsValid() && prim.IsLoaded();
}

std::string
selectionOf(const PXR_NS::UsdStageRefPtr& stage,
            const char* path,
            const char* set)
{
    const PXR_NS::UsdPrim prim = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(path)) : PXR_NS::UsdPrim();

    return prim ? prim.GetVariantSet(set).GetVariantSelection() : std::string("<no prim>");
}
} // anonymous namespace

class USDConfigureStageTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        ASSERT_TRUE(_dir.isValid());
        const QDir dir(_dir.path());
        for (const char* name : { "a.usda", "b.usda" }) {
            ASSERT_TRUE(writeText(dir.filePath(QString::fromUtf8(name)),
                                  "#usda 1.0\n(\n    defaultPrim = \"Geo\"\n)\ndef Xform \"Geo\"\n{\n    def Cube \"Cube\"\n    {\n    }\n}\n"));
        }
        ASSERT_TRUE(writeText(dir.filePath(QString::fromUtf8("extra.usda")), "#usda 1.0\nover \"World\"\n{\n    def Xform \"Extra\"\n    {\n    }\n}\n"));
        ASSERT_TRUE(writeText(dir.filePath(QString::fromUtf8("root.usda")),
                              "#usda 1.0\n(\n    defaultPrim = \"World\"\n    subLayers = [@./extra.usda@]\n)\n"
                              "def Xform \"World\"\n{\n"
                              "    def Xform \"A\" (\n        prepend payload = @./a.usda@\n        variantSets = \"look\"\n    )\n    {\n"
                              "        variantSet \"look\" = {\n            \"red\" {\n            }\n            \"blue\" {\n            }\n        }\n    }\n"
                              "    def Xform \"B\" (\n        prepend payload = @./b.usda@\n    )\n    {\n    }\n"
                              "}\n"));
        _extra = QDir::cleanPath(QFileInfo(dir.filePath(QString::fromUtf8("extra.usda"))).canonicalFilePath()).toStdString();
    }

    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    NodePtr reader()
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(bool(node));
        if (node) {
            getKnob<KnobFile>(node, kUSDReadParamFile)->setValue(QDir(_dir.path()).filePath(QString::fromUtf8("root.usda")).toStdString());
        }

        return node;
    }

    NodePtr configureAfter(const NodePtr& input)
    {
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCONFIGURESTAGE));
        EXPECT_TRUE(bool(node));
        if (node && input) {
            EXPECT_TRUE(node->connectInput(input, 0));
        }

        return node;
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

    static SceneLoadSetPtr configOf(const NodePtr& node)
    {
        return SceneOps::getStageConfig(evaluate(node));
    }

    static void setMode(const NodePtr& node,
                        const char* name,
                        USDConfigureStage::ModeEnum mode)
    {
        getKnob<KnobChoice>(node, name)->setValue((int)mode);
    }

    static void setText(const NodePtr& node,
                        const char* name,
                        const std::string& text)
    {
        getKnob<KnobString>(node, name)->setValue(text);
    }

    static void setRows(const NodePtr& node,
                        const char* name,
                        const std::list<std::vector<std::string>>& rows)
    {
        getKnob<KnobRowTable>(node, name)->setTable(rows);
    }

    QTemporaryDir _dir;
    std::string _extra;
};

TEST_F(USDConfigureStageTest, DontChangePassesTheInputConfigurationThrough)
{
    NodePtr read = reader();
    NodePtr plain = configureAfter(read);
    ASSERT_TRUE(bool(plain));
    EXPECT_FALSE(configOf(plain));
    EXPECT_TRUE(evaluate(plain).isSameStack(evaluate(read)));

    setMode(plain, kUSDConfigureStageParamPopulateMode, USDConfigureStage::eModeSet);
    setText(plain, kUSDConfigureStageParamPopulatePaths, "/World/A");
    NodePtr after = configureAfter(plain);
    const SceneLoadSetPtr passed = configOf(after);
    ASSERT_TRUE(bool(passed));
    EXPECT_EQ(*configOf(plain), *passed);
}

TEST_F(USDConfigureStageTest, PopulateModes)
{
    NodePtr first = configureAfter(reader());
    ASSERT_TRUE(bool(first));
    setMode(first, kUSDConfigureStageParamPopulateMode, USDConfigureStage::eModeSet);
    setText(first, kUSDConfigureStageParamPopulatePaths, "/World/A");
    const PXR_NS::UsdStageRefPtr setStage = SceneOps::compose(evaluate(first));
    EXPECT_TRUE(hasPrim(setStage, "/World/A"));
    EXPECT_FALSE(hasPrim(setStage, "/World/B"));

    NodePtr second = configureAfter(first);
    setMode(second, kUSDConfigureStageParamPopulateMode, USDConfigureStage::eModeAddAndRemove);
    setText(second, kUSDConfigureStageParamPopulatePaths, "/World/B");
    SceneLoadSetPtr config = configOf(second);
    ASSERT_TRUE(bool(config));
    EXPECT_EQ(std::vector<std::string>({ "/World/A", "/World/B" }), config->getPopulationPaths());

    setText(second, kUSDConfigureStageParamRemovePopulatePaths, "/World/A");
    config = configOf(second);
    ASSERT_TRUE(bool(config));
    EXPECT_EQ(std::vector<std::string>({ "/World/B" }), config->getPopulationPaths());

    // A path under a populated one cannot be taken out of it.
    setText(second, kUSDConfigureStageParamPopulatePaths, "/World");
    setText(second, kUSDConfigureStageParamRemovePopulatePaths, "/World/A");
    config = configOf(second);
    ASSERT_TRUE(bool(config));
    EXPECT_EQ(std::vector<std::string>({ "/World" }), config->getPopulationPaths());

    setMode(second, kUSDConfigureStageParamPopulateMode, USDConfigureStage::eModeClear);
    EXPECT_FALSE(configOf(second));

    setMode(second, kUSDConfigureStageParamPopulateMode, USDConfigureStage::eModeSet);
    setText(second, kUSDConfigureStageParamPopulatePaths, "");
    config = configOf(second);
    ASSERT_TRUE(bool(config));
    EXPECT_TRUE(config->hasPopulationMask());
    EXPECT_TRUE(config->getPopulationPaths().empty());
}

TEST_F(USDConfigureStageTest, AnInvalidPathIsAnError)
{
    NodePtr node = configureAfter(reader());
    ASSERT_TRUE(bool(node));
    setMode(node, kUSDConfigureStageParamPopulateMode, USDConfigureStage::eModeSet);
    setText(node, kUSDConfigureStageParamPopulatePaths, "World/A");
    ScenePayload payload;
    std::string error;
    EXPECT_NE(EffectInstance::eRenderRoIRetCodeOk,
              node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
}

TEST_F(USDConfigureStageTest, LoadModes)
{
    NodePtr first = configureAfter(reader());
    ASSERT_TRUE(bool(first));
    setMode(first, kUSDConfigureStageParamLoadMode, USDConfigureStage::eModeSet);
    setRows(first, kUSDConfigureStageParamLoadRules, { { "/World/A", "all" } });
    const PXR_NS::UsdStageRefPtr setStage = SceneOps::compose(evaluate(first));
    EXPECT_TRUE(isLoaded(setStage, "/World/A"));
    EXPECT_FALSE(isLoaded(setStage, "/World/B"));
    EXPECT_TRUE(hasPrim(setStage, "/World/B"));

    NodePtr second = configureAfter(first);
    setMode(second, kUSDConfigureStageParamLoadMode, USDConfigureStage::eModeAddAndRemove);
    setRows(second, kUSDConfigureStageParamLoadRules, { { "/World/B", "all" } });
    setText(second, kUSDConfigureStageParamRemoveLoadPaths, "/World/A");
    const PXR_NS::UsdStageRefPtr edited = SceneOps::compose(evaluate(second));
    EXPECT_FALSE(isLoaded(edited, "/World/A"));
    EXPECT_TRUE(isLoaded(edited, "/World/B"));

    setMode(second, kUSDConfigureStageParamLoadMode, USDConfigureStage::eModeClear);
    EXPECT_FALSE(configOf(second));
    const PXR_NS::UsdStageRefPtr all = SceneOps::compose(evaluate(second));
    EXPECT_TRUE(isLoaded(all, "/World/A"));
    EXPECT_TRUE(isLoaded(all, "/World/B"));
}

TEST_F(USDConfigureStageTest, MuteModes)
{
    NodePtr first = configureAfter(reader());
    ASSERT_TRUE(bool(first));
    setMode(first, kUSDConfigureStageParamMuteMode, USDConfigureStage::eModeSet);
    setText(first, kUSDConfigureStageParamMutePaths, _extra);
    EXPECT_FALSE(hasPrim(SceneOps::compose(evaluate(first)), "/World/Extra"));

    NodePtr second = configureAfter(first);
    setMode(second, kUSDConfigureStageParamMuteMode, USDConfigureStage::eModeAddAndRemove);
    setText(second, kUSDConfigureStageParamMutePaths, "/elsewhere/other.usda");
    SceneLoadSetPtr config = configOf(second);
    ASSERT_TRUE(bool(config));
    EXPECT_EQ(std::vector<std::string>({ "/elsewhere/other.usda", _extra }), config->getMutedLayers());

    setText(second, kUSDConfigureStageParamMutePaths, "");
    setText(second, kUSDConfigureStageParamUnmutePaths, _extra);
    EXPECT_FALSE(configOf(second));
    EXPECT_TRUE(hasPrim(SceneOps::compose(evaluate(second)), "/World/Extra"));

    setMode(second, kUSDConfigureStageParamMuteMode, USDConfigureStage::eModeClear);
    setText(second, kUSDConfigureStageParamUnmutePaths, "");
    EXPECT_FALSE(configOf(second));
}

TEST_F(USDConfigureStageTest, AFallbackReachesARenderBorrow)
{
    NodePtr node = configureAfter(reader());
    ASSERT_TRUE(bool(node));
    setRows(node, kUSDConfigureStageParamVariantFallbacks, { { "on", "look", "missing blue" } });
    const ScenePayload payload = evaluate(node);
    const SceneLoadSetPtr config = SceneOps::getStageConfig(payload);
    ASSERT_TRUE(bool(config));
    EXPECT_EQ(SceneLoadSet::VariantFallbacks({ { "look", { "missing", "blue" } } }), config->getVariantFallbacks());
    EXPECT_EQ("blue", selectionOf(SceneOps::compose(payload), "/World/A", "look"));
    {
        std::string error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ("blue", selectionOf(lease.getStage(), "/World/A", "look"));
    }
    // Authored on a layer of its own, which a layered write keeps.
    const PXR_NS::UsdStageRefPtr withoutConfig = SceneOps::compose(SceneOps::withStageConfig(payload, SceneLoadSetPtr()));
    EXPECT_EQ("blue", selectionOf(withoutConfig, "/World/A", "look"));

    setRows(node, kUSDConfigureStageParamVariantFallbacks, { { "off", "look", "blue" } });
    EXPECT_FALSE(configOf(node));
    EXPECT_EQ("", selectionOf(SceneOps::compose(evaluate(node)), "/World/A", "look"));
}

TEST_F(USDConfigureStageTest, ADownstreamNodeReplacesAndWithdrawsAnUpstreamFallback)
{
    NodePtr first = configureAfter(reader());
    ASSERT_TRUE(bool(first));
    setRows(first, kUSDConfigureStageParamVariantFallbacks, { { "on", "look", "red" } });
    NodePtr second = configureAfter(first);
    ASSERT_TRUE(bool(second));
    EXPECT_EQ("red", selectionOf(SceneOps::compose(evaluate(second)), "/World/A", "look"));

    setRows(second, kUSDConfigureStageParamVariantFallbacks, { { "on", "look", "blue" } });
    ScenePayload payload = evaluate(second);
    EXPECT_EQ("blue", selectionOf(SceneOps::compose(payload), "/World/A", "look"));
    EXPECT_EQ("blue", selectionOf(SceneOps::compose(SceneOps::withStageConfig(payload, SceneLoadSetPtr())), "/World/A", "look"));
    {
        std::string error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        ASSERT_TRUE(lease.isValid()) << error;
        EXPECT_EQ("blue", selectionOf(lease.getStage(), "/World/A", "look"));
    }

    setRows(second, kUSDConfigureStageParamVariantFallbacks, { { "on", "look", "" } });
    payload = evaluate(second);
    EXPECT_FALSE(SceneOps::getStageConfig(payload));
    EXPECT_EQ("", selectionOf(SceneOps::compose(payload), "/World/A", "look"));

    setRows(second, kUSDConfigureStageParamVariantFallbacks, { { "on", "look", "missing" } });
    EXPECT_EQ("", selectionOf(SceneOps::compose(evaluate(second)), "/World/A", "look"));

    setRows(second, kUSDConfigureStageParamVariantFallbacks, { { "off", "look", "blue" } });
    EXPECT_EQ("red", selectionOf(SceneOps::compose(evaluate(second)), "/World/A", "look"));
}

TEST_F(USDConfigureStageTest, ADisabledNodePassesThrough)
{
    NodePtr read = reader();
    NodePtr node = configureAfter(read);
    ASSERT_TRUE(bool(node));
    setMode(node, kUSDConfigureStageParamPopulateMode, USDConfigureStage::eModeSet);
    setText(node, kUSDConfigureStageParamPopulatePaths, "/World/A");
    EXPECT_TRUE(bool(configOf(node)));

    node->setNodeDisabled(true);
    EXPECT_FALSE(configOf(node));
    EXPECT_TRUE(hasPrim(SceneOps::compose(evaluate(node)), "/World/B"));
}

TEST_F(USDConfigureStageTest, SetFromLoadSetFillsTheSetModes)
{
    NodePtr node = configureAfter(reader());
    ASSERT_TRUE(bool(node));
    USDConfigureStage* effect = dynamic_cast<USDConfigureStage*>(node->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    SceneLoadSet::Masks masks;
    masks.populationMasked = true;
    masks.populationPaths = { "/World/A" };
    masks.mutedLayers = { _extra };
    masks.variantFallbacks["look"] = std::vector<std::string>({ "blue" });
    const SceneLoadSet viewer(SceneLoadSet::withPaths(std::make_shared<const SceneLoadSet>(SceneLoadSet::none()), { "/World/A" })->getEntries(), masks);

    effect->setFromLoadSet(viewer);
    const SceneLoadSetPtr config = configOf(node);
    ASSERT_TRUE(bool(config));
    const SceneLoadSetPtr expected = SceneLoadSet::withMasks(SceneLoadSet::minimal(viewer.getEntries()), masks);
    ASSERT_TRUE(bool(expected));
    EXPECT_EQ(*expected, *config);
    EXPECT_EQ((int)USDConfigureStage::eModeSet, getKnob<KnobChoice>(node, kUSDConfigureStageParamPopulateMode)->getValue());
    EXPECT_EQ((int)USDConfigureStage::eModeSet, getKnob<KnobChoice>(node, kUSDConfigureStageParamLoadMode)->getValue());
    EXPECT_EQ((int)USDConfigureStage::eModeSet, getKnob<KnobChoice>(node, kUSDConfigureStageParamMuteMode)->getValue());
}
