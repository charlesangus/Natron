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

#include <pxr/usd/usd/collectionAPI.h>
#include <pxr/usd/usdLux/lightFilter.h>

#include "Global/Macros.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDLightFilter.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

class USDLightFilterTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    static PXR_NS::UsdStageRefPtr compose(const NodePtr& node)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        if (!stage) {
            ADD_FAILURE() << "no stage";
        }

        return stage;
    }

    static std::string messageOf(const NodePtr& node)
    {
        if (!node->hasPersistentMessage()) {
            return std::string();
        }
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);
        EXPECT_EQ((int)eMessageTypeWarning, type);

        return message.toStdString();
    }
};

namespace {
const char kFilterOnly[] = "Renderers that ignore light filters: Storm, Natron Utility, Cycles. The filters are authored all the same.";
const char kFilterAndLinks[] = "Renderers that ignore light filters and filter links: Storm, Natron Utility, Cycles. The filters and links are authored all the same.";
} // anonymous namespace

TEST_F(USDLightFilterTest, AuthorsALightFilterPrimAtTheDefaultPath)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
    ASSERT_TRUE(bool(node));
    EXPECT_TRUE(node->getEffectInstance()->producesSceneData());
    EXPECT_EQ(0, node->getNInputs());

    KnobString* primPath = dynamic_cast<KnobString*>(node->getKnobByName(kSceneParamPrimPath).get());
    ASSERT_TRUE(primPath != NULL);
    EXPECT_EQ("/" + node->getScriptName_mt_safe(), primPath->getValue());
    EXPECT_EQ(0u, primPath->getValue().find("/USDLightFilter"));

    KnobChoice* type = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDLightFilterParamType).get());
    ASSERT_TRUE(type != NULL);
    EXPECT_EQ(std::string(kUSDLightFilterTypeLightFilterID), type->getActiveEntry().id);
    EXPECT_EQ(std::string("Light Filter"), type->getActiveEntry().label);

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(primPath->getValue()));
    ASSERT_TRUE(bool(prim));
    EXPECT_TRUE(prim.IsA<PXR_NS::UsdLuxLightFilter>());
    EXPECT_EQ(std::string(kFilterOnly), messageOf(node));
}

TEST_F(USDLightFilterTest, TheTransformLandsOnThePrimsXformOps)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
    ASSERT_TRUE(bool(node));
    KnobDouble* translate = dynamic_cast<KnobDouble*>(node->getKnobByName(kSceneParamTranslate).get());
    ASSERT_TRUE(translate != NULL);
    translate->setValue(1., ViewSpec::all(), 0);
    translate->setValue(2., ViewSpec::all(), 1);
    translate->setValue(3., ViewSpec::all(), 2);

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdGeomXformable xformable(stage->GetPrimAtPath(PXR_NS::SdfPath("/" + node->getScriptName_mt_safe())));
    ASSERT_TRUE(bool(xformable));

    bool resetsXformStack = false;
    const std::vector<PXR_NS::UsdGeomXformOp> ops = xformable.GetOrderedXformOps(&resetsXformStack);
    ASSERT_FALSE(ops.empty());

    const PXR_NS::GfVec3d origin = xformable.ComputeLocalToWorldTransform(PXR_NS::UsdTimeCode(1.)).ExtractTranslation();
    EXPECT_DOUBLE_EQ(1., origin[0]);
    EXPECT_DOUBLE_EQ(2., origin[1]);
    EXPECT_DOUBLE_EQ(3., origin[2]);
}

TEST_F(USDLightFilterTest, RenamingTheNodeMovesTheDefaultPrimPathUntilItIsEdited)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
    ASSERT_TRUE(bool(node));
    KnobString* primPath = dynamic_cast<KnobString*>(node->getKnobByName(kSceneParamPrimPath).get());
    ASSERT_TRUE(primPath != NULL);

    node->setScriptName("Gobo");
    EXPECT_EQ(std::string("/Gobo"), primPath->getValue());
    EXPECT_EQ(std::string("/Gobo"), primPath->getDefaultValue(0));
    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Gobo")).IsA<PXR_NS::UsdLuxLightFilter>());

    primPath->setValue(std::string("/Rig/Filter"));
    node->setScriptName("Gobo2");
    EXPECT_EQ(std::string("/Rig/Filter"), primPath->getValue());
    EXPECT_EQ(std::string("/Gobo2"), primPath->getDefaultValue(0));
}

namespace {
PXR_NS::SdfPathVector
linkTargets(const PXR_NS::UsdPrim& prim,
            const char* name)
{
    PXR_NS::SdfPathVector targets;
    prim.GetRelationship(PXR_NS::TfToken(name)).GetTargets(&targets);

    return targets;
}

KnobString*
stringKnob(const NodePtr& node,
           const char* name)
{
    return dynamic_cast<KnobString*>(node->getKnobByName(name).get());
}
} // anonymous namespace

TEST_F(USDLightFilterTest, BlankIncludesAndExcludesAuthorNothing)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
    ASSERT_TRUE(bool(node));
    ASSERT_TRUE(stringKnob(node, kUSDLightFilterParamIncludes) != NULL);
    ASSERT_TRUE(stringKnob(node, kUSDLightFilterParamExcludes) != NULL);

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/" + node->getScriptName_mt_safe()));
    ASSERT_TRUE(bool(prim));
    EXPECT_TRUE(linkTargets(prim, "collection:filterLink:includes").empty());
    EXPECT_TRUE(linkTargets(prim, "collection:filterLink:excludes").empty());
    bool includeRoot = false;
    EXPECT_TRUE(PXR_NS::UsdLuxLightFilter(prim).GetFilterLinkCollectionAPI().GetIncludeRootAttr().Get(&includeRoot));
    EXPECT_TRUE(includeRoot);
    EXPECT_EQ(std::string(kFilterOnly), messageOf(node));
}

TEST_F(USDLightFilterTest, PlainIncludePathsAreAuthoredAsGiven)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
    ASSERT_TRUE(bool(node));
    stringKnob(node, kUSDLightFilterParamIncludes)->setValue(std::string("/World/GeoA /World/GeoB"));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/" + node->getScriptName_mt_safe()));
    ASSERT_TRUE(bool(prim));
    const PXR_NS::SdfPathVector includes = linkTargets(prim, "collection:filterLink:includes");
    ASSERT_EQ((std::size_t)2, includes.size());
    EXPECT_EQ(PXR_NS::SdfPath("/World/GeoA"), includes[0]);
    EXPECT_EQ(PXR_NS::SdfPath("/World/GeoB"), includes[1]);
    EXPECT_TRUE(linkTargets(prim, "collection:filterLink:excludes").empty());
    EXPECT_EQ(std::string(kFilterAndLinks), messageOf(node));
}

TEST_F(USDLightFilterTest, PlainExcludeWithBlankIncludesLeavesTheIncludeRoot)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
    ASSERT_TRUE(bool(node));
    stringKnob(node, kUSDLightFilterParamExcludes)->setValue(std::string("/World/Hero"));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/" + node->getScriptName_mt_safe()));
    ASSERT_TRUE(bool(prim));
    const PXR_NS::SdfPathVector excludes = linkTargets(prim, "collection:filterLink:excludes");
    ASSERT_EQ((std::size_t)1, excludes.size());
    EXPECT_EQ(PXR_NS::SdfPath("/World/Hero"), excludes[0]);
    EXPECT_TRUE(linkTargets(prim, "collection:filterLink:includes").empty());
    bool includeRoot = false;
    EXPECT_TRUE(PXR_NS::UsdLuxLightFilter(prim).GetFilterLinkCollectionAPI().GetIncludeRootAttr().Get(&includeRoot));
    EXPECT_TRUE(includeRoot);
}

TEST_F(USDLightFilterTest, APatternMatchesOnlyTheNodesOwnStage)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
    ASSERT_TRUE(bool(node));
    const std::string path = "/" + node->getScriptName_mt_safe();
    KnobString* includes = stringKnob(node, kUSDLightFilterParamIncludes);

    includes->setValue(std::string("/*"));
    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
    ASSERT_TRUE(bool(prim));
    const PXR_NS::SdfPathVector includeTargets = linkTargets(prim, "collection:filterLink:includes");
    ASSERT_EQ((std::size_t)1, includeTargets.size());
    EXPECT_EQ(PXR_NS::SdfPath(path), includeTargets[0]);
    EXPECT_EQ(std::string(kFilterAndLinks), messageOf(node));

    includes->setValue(std::string("/Nothing/*"));
    stage = compose(node);
    ASSERT_TRUE(bool(stage));
    prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
    ASSERT_TRUE(bool(prim));
    EXPECT_TRUE(linkTargets(prim, "collection:filterLink:includes").empty());
    const std::string message = messageOf(node);
    EXPECT_NE(std::string::npos, message.find("Includes matches no prim on this node's stage")) << message;
    EXPECT_NE(std::string::npos, message.find(kFilterAndLinks)) << message;
}

TEST_F(USDLightFilterTest, TheWarningNamesTheRenderersThatIgnoreFiltersAndNotMoonRay)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
    ASSERT_TRUE(bool(node));

    ASSERT_TRUE(bool(compose(node)));
    const std::string message = messageOf(node);
    EXPECT_EQ(std::string(kFilterOnly), message);
    EXPECT_NE(std::string::npos, message.find("Storm"));
    EXPECT_NE(std::string::npos, message.find("Natron Utility"));
    EXPECT_NE(std::string::npos, message.find("Cycles"));
    EXPECT_EQ(std::string::npos, message.find("MoonRay"));
}

TEST_F(USDLightFilterTest, ExcludesAloneAddTheFilterLinkRenderers)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
    ASSERT_TRUE(bool(node));
    stringKnob(node, kUSDLightFilterParamExcludes)->setValue(std::string("/World/Hero"));

    ASSERT_TRUE(bool(compose(node)));
    EXPECT_EQ(std::string(kFilterAndLinks), messageOf(node));
}
