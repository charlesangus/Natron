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
#include <pxr/usd/usdShade/connectableAPI.h>
#include <pxr/usd/usdShade/shader.h>

#include "Global/Macros.h"

#include <map>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include "BaseTest.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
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
    const PXR_NS::UsdCollectionAPI collection = PXR_NS::UsdLuxLightFilter(prim).GetFilterLinkCollectionAPI();
    bool includeRoot = true;
    EXPECT_TRUE(collection.GetIncludeRootAttr().Get(&includeRoot));
    EXPECT_FALSE(includeRoot);
    const PXR_NS::UsdCollectionMembershipQuery membership = collection.ComputeMembershipQuery();
    EXPECT_TRUE(membership.IsPathIncluded(PXR_NS::SdfPath("/World/GeoA")));
    EXPECT_TRUE(membership.IsPathIncluded(PXR_NS::SdfPath("/World/GeoB/Mesh")));
    EXPECT_FALSE(membership.IsPathIncluded(PXR_NS::SdfPath("/World/GeoC")));
    EXPECT_FALSE(membership.IsPathIncluded(PXR_NS::SdfPath("/World")));
    EXPECT_EQ(std::string(kFilterAndLinks), messageOf(node));
}

TEST_F(USDLightFilterTest, IncludesMatchingNothingKeepTheIncludeRoot)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
    ASSERT_TRUE(bool(node));
    stringKnob(node, kUSDLightFilterParamIncludes)->setValue(std::string("/Nothing/*"));

    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/" + node->getScriptName_mt_safe()));
    ASSERT_TRUE(bool(prim));
    bool includeRoot = false;
    EXPECT_TRUE(PXR_NS::UsdLuxLightFilter(prim).GetFilterLinkCollectionAPI().GetIncludeRootAttr().Get(&includeRoot));
    EXPECT_TRUE(includeRoot);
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

namespace {
const char kProjectorPath[] = "/World/Projector";
const char kCombinedA[] = "/World/FilterA";
const char kCombinedB[] = "/World/FilterB";
const char kCookieTexture[] = "/tmp/natron-cookie.exr";

QJsonArray
moonRayLightFilterNodes()
{
    QFile file(QString::fromUtf8(":/Shaders/moonray_lightfilters.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        ADD_FAILURE() << "moonray_lightfilters.json is not a resource of the build";

        return QJsonArray();
    }

    return QJsonDocument::fromJson(file.readAll()).object().value(QLatin1String("nodes")).toArray();
}

std::string
stdString(const QJsonValue& value)
{
    return value.toString().toStdString();
}

// The value type moonray:<name> is authored with for a manifest attribute, MoonRay's rdl2 type
// read off as USD's.
PXR_NS::SdfValueTypeName
expectedType(const QJsonObject& attribute)
{
    const std::string type = stdString(attribute.value(QLatin1String("type")));

    if (type == "Float") {
        return PXR_NS::SdfValueTypeNames->Float;
    }
    if (type == "Bool") {
        return PXR_NS::SdfValueTypeNames->Bool;
    }
    if (type == "Int") {
        return attribute.contains(QLatin1String("enum")) ? PXR_NS::SdfValueTypeNames->Token : PXR_NS::SdfValueTypeNames->Int;
    }
    if (type == "Rgb") {
        return PXR_NS::SdfValueTypeNames->Color3f;
    }
    if (type == "String") {
        return attribute.contains(QLatin1String("asset")) ? PXR_NS::SdfValueTypeNames->Asset : PXR_NS::SdfValueTypeNames->String;
    }
    if (type == "FloatVector") {
        return PXR_NS::SdfValueTypeNames->FloatArray;
    }
    if (type == "IntVector") {
        return PXR_NS::SdfValueTypeNames->IntArray;
    }
    if (type == "RgbVector") {
        return PXR_NS::SdfValueTypeNames->Color3fArray;
    }

    return PXR_NS::SdfValueTypeName();
}

bool
isMoonRayProperty(const std::string& name)
{
    return (name.compare(0, 8, "moonray:") == 0) || (name.compare(0, 15, "inputs:moonray:") == 0);
}

// Moves knob off its default, whatever its kind; false when the test does not know the kind.
bool
moveOffDefault(const KnobIPtr& knob)
{
    if (KnobBool* k = dynamic_cast<KnobBool*>(knob.get())) {
        return k->setValue(!k->getValue()) != KnobHelper::eValueChangedReturnCodeNothingChanged;
    }
    if (KnobChoice* k = dynamic_cast<KnobChoice*>(knob.get())) {
        return (k->getNumEntries() > 1) && (k->setValue((k->getValue() + 1) % k->getNumEntries()) != KnobHelper::eValueChangedReturnCodeNothingChanged);
    }
    if (KnobInt* k = dynamic_cast<KnobInt*>(knob.get())) {
        return k->setValue(k->getValue() + 1) != KnobHelper::eValueChangedReturnCodeNothingChanged;
    }
    if (KnobDouble* k = dynamic_cast<KnobDouble*>(knob.get())) {
        for (int d = 0; d < k->getDimension(); ++d) {
            k->setValue(k->getValue(d) + 0.25, ViewSpec::all(), d);
        }

        return true;
    }
    if (KnobColor* k = dynamic_cast<KnobColor*>(knob.get())) {
        for (int d = 0; d < k->getDimension(); ++d) {
            k->setValue(k->getValue(d) + 0.25, ViewSpec::all(), d);
        }

        return true;
    }
    if (KnobFile* k = dynamic_cast<KnobFile*>(knob.get())) {
        return k->setValue(std::string("/tmp/natron-filter.vdb")) != KnobHelper::eValueChangedReturnCodeNothingChanged;
    }
    if (KnobString* k = dynamic_cast<KnobString*>(knob.get())) {
        return k->setValue(std::string("density")) != KnobHelper::eValueChangedReturnCodeNothingChanged;
    }
    if (KnobParametric* k = dynamic_cast<KnobParametric*>(knob.get())) {
        for (int d = 0; d < k->getDimension(); ++d) {
            if (k->addControlPoint(eValueChangedReasonUserEdited, d, 0.5, 0.25, eKeyframeTypeLinear) != eStatusOK) {
                return false;
            }
        }

        return true;
    }

    return false;
}
} // anonymous namespace

TEST_F(USDLightFilterTest, MoonRayKnobsShareANameOnlyWhereTheClassesAgree)
{
    const QJsonArray nodes = moonRayLightFilterNodes();
    ASSERT_EQ(9, nodes.size());

    std::map<std::string, std::string> heldBy;
    std::map<std::string, QByteArray> identityOf;
    for (const QJsonValue& item : nodes) {
        const QJsonObject node = item.toObject();
        const std::string className = stdString(node.value(QLatin1String("id")));
        for (const QJsonValue& value : node.value(QLatin1String("attributes")).toArray()) {
            QJsonObject attribute = value.toObject();
            const std::string name = stdString(attribute.value(QLatin1String("name")));
            const std::string knobName = USDLightFilter::getMoonRayKnobName(className, name);
            if (name == "node_xform") {
                EXPECT_TRUE(knobName.empty()) << className;
                continue;
            }
            ASSERT_FALSE(knobName.empty()) << className << "." << name;
            if (attribute.contains(QLatin1String("structure"))) {
                continue;
            }
            attribute.remove(QLatin1String("comment"));
            attribute.remove(QLatin1String("aliases"));
            const QByteArray identity = QJsonDocument(attribute).toJson(QJsonDocument::Compact);
            const std::map<std::string, QByteArray>::const_iterator seen = identityOf.find(knobName);
            if (seen == identityOf.end()) {
                identityOf[knobName] = identity;
                heldBy[knobName] = className + "." + name;
            } else {
                EXPECT_EQ(seen->second, identity) << knobName << " holds both " << heldBy[knobName] << " and " << className << "." << name;
            }
        }
    }
    EXPECT_EQ(std::string("on"), USDLightFilter::getMoonRayKnobName("DecayLightFilter", "on"));
    EXPECT_EQ(std::string("projectorFocal"), USDLightFilter::getMoonRayKnobName("CookieLightFilter_v2", "projector_focal"));
    EXPECT_EQ(std::string("rodColor"), USDLightFilter::getMoonRayKnobName("RodLightFilter", "color"));
    EXPECT_EQ(std::string("intensityColor"), USDLightFilter::getMoonRayKnobName("IntensityLightFilter", "color"));
    EXPECT_EQ(std::string("cookieV2Density"), USDLightFilter::getMoonRayKnobName("CookieLightFilter_v2", "density"));
    EXPECT_EQ(std::string("colorRampRamp"), USDLightFilter::getMoonRayKnobName("ColorRampLightFilter", "colors"));
}

TEST_F(USDLightFilterTest, MoonRayTypesAreListedByReadableName)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
    ASSERT_TRUE(bool(node));
    KnobChoice* type = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDLightFilterParamType).get());
    ASSERT_TRUE(type != NULL);

    std::map<std::string, std::string> labels;
    for (const ChoiceOption& option : type->getEntries_mt_safe()) {
        labels[option.id] = option.label;
    }
    EXPECT_EQ((std::size_t)10, labels.size());
    EXPECT_EQ(std::string("Decay"), labels["DecayLightFilter"]);
    EXPECT_EQ(std::string("Barn Door"), labels["BarnDoorLightFilter"]);
    EXPECT_EQ(std::string("Rod"), labels["RodLightFilter"]);
    EXPECT_EQ(std::string("Cookie"), labels["CookieLightFilter"]);
    EXPECT_EQ(std::string("Cookie V2"), labels["CookieLightFilter_v2"]);
    EXPECT_EQ(std::string("Intensity"), labels["IntensityLightFilter"]);
    EXPECT_EQ(std::string("Color Ramp"), labels["ColorRampLightFilter"]);
    EXPECT_EQ(std::string("Combine"), labels["CombineLightFilter"]);
    EXPECT_EQ(std::string("Vdb"), labels["VdbLightFilter"]);
}

TEST_F(USDLightFilterTest, AMoonRayTypeAtItsDefaultsAuthorsOnlyItsClass)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
    ASSERT_TRUE(bool(node));
    KnobChoice* type = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDLightFilterParamType).get());
    ASSERT_TRUE(type != NULL);
    const std::string path = "/" + node->getScriptName_mt_safe();

    for (const QJsonValue& item : moonRayLightFilterNodes()) {
        const std::string className = stdString(item.toObject().value(QLatin1String("id")));
        type->setValueFromID(className, 0);
        PXR_NS::UsdStageRefPtr stage = compose(node);
        ASSERT_TRUE(bool(stage));
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
        ASSERT_TRUE(prim.IsA<PXR_NS::UsdLuxLightFilter>()) << className;
        PXR_NS::TfToken authoredClass;
        EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("moonray:class")).Get(&authoredClass)) << className;
        EXPECT_EQ(className, authoredClass.GetString());
        for (const PXR_NS::UsdProperty& property : prim.GetAuthoredProperties()) {
            const std::string name = property.GetName().GetString();
            EXPECT_TRUE(!isMoonRayProperty(name) || (name == "moonray:class")) << className << " authors " << name;
        }
        EXPECT_EQ(std::string(kFilterOnly), messageOf(node));
    }

    type->setValueFromID(kUSDLightFilterTypeLightFilterID, 0);
    PXR_NS::UsdStageRefPtr stage = compose(node);
    ASSERT_TRUE(bool(stage));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath(path)).GetAttribute(PXR_NS::TfToken("moonray:class")).IsValid());
}

TEST_F(USDLightFilterTest, EveryMoonRayAttributeIsAuthoredForItsClassOnly)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHTFILTER));
    ASSERT_TRUE(bool(node));
    KnobChoice* type = dynamic_cast<KnobChoice*>(node->getKnobByName(kUSDLightFilterParamType).get());
    ASSERT_TRUE(type != NULL);
    const std::string path = "/" + node->getScriptName_mt_safe();
    const QJsonArray nodes = moonRayLightFilterNodes();
    ASSERT_EQ(9, nodes.size());

    // Every knob of every class off its default at once, so that a class authoring another's
    // attribute shows.
    std::set<std::string> moved;
    for (const QJsonValue& item : nodes) {
        const QJsonObject json = item.toObject();
        const std::string className = stdString(json.value(QLatin1String("id")));
        for (const QJsonValue& value : json.value(QLatin1String("attributes")).toArray()) {
            const QJsonObject attribute = value.toObject();
            const std::string name = stdString(attribute.value(QLatin1String("name")));
            const std::string knobName = USDLightFilter::getMoonRayKnobName(className, name);
            if (knobName.empty() || attribute.contains(QLatin1String("binding")) || moved.count(knobName)) {
                continue;
            }
            const KnobIPtr knob = node->getKnobByName(knobName);
            ASSERT_TRUE(bool(knob)) << className << "." << name << " has no knob " << knobName;
            EXPECT_TRUE(moveOffDefault(knob)) << knobName;
            moved.insert(knobName);
        }
    }
    KnobString* projector = stringKnob(node, USDLightFilter::getMoonRayKnobName("CookieLightFilter", "projector").c_str());
    ASSERT_TRUE(projector != NULL);
    projector->setValue(std::string(kProjectorPath));
    KnobString* combined = stringKnob(node, USDLightFilter::getMoonRayKnobName("CombineLightFilter", "light_filters").c_str());
    ASSERT_TRUE(combined != NULL);
    combined->setValue(std::string(kCombinedA) + " " + kCombinedB);
    KnobFile* textureMap = dynamic_cast<KnobFile*>(node->getKnobByName(USDLightFilter::getMoonRayKnobName("CookieLightFilter", "texture_map")).get());
    ASSERT_TRUE(textureMap != NULL);
    textureMap->setValue(std::string(kCookieTexture));

    for (const QJsonValue& item : nodes) {
        const QJsonObject json = item.toObject();
        const std::string className = stdString(json.value(QLatin1String("id")));
        type->setValueFromID(className, 0);
        PXR_NS::UsdStageRefPtr stage = compose(node);
        ASSERT_TRUE(bool(stage));
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
        ASSERT_TRUE(bool(prim)) << className;
        PXR_NS::TfToken authoredClass;
        EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("moonray:class")).Get(&authoredClass)) << className;
        EXPECT_EQ(className, authoredClass.GetString());

        std::set<std::string> own;
        own.insert("moonray:class");
        for (const QJsonValue& value : json.value(QLatin1String("attributes")).toArray()) {
            const QJsonObject attribute = value.toObject();
            const std::string name = stdString(attribute.value(QLatin1String("name")));
            const std::string binding = stdString(attribute.value(QLatin1String("binding")));
            const std::string usdName = "moonray:" + name;
            own.insert(usdName);
            own.insert("inputs:" + usdName);
            if ((name == "node_xform") || !binding.empty()) {
                continue;
            }
            const PXR_NS::UsdAttribute authored = prim.GetAttribute(PXR_NS::TfToken(usdName));
            ASSERT_TRUE(authored.IsValid()) << className << " does not author " << usdName;
            EXPECT_TRUE(authored.HasAuthoredValue()) << className << "." << usdName;
            EXPECT_EQ(expectedType(attribute), authored.GetTypeName()) << className << "." << usdName << " is " << authored.GetTypeName().GetAsToken().GetString();
            if (attribute.contains(QLatin1String("enum"))) {
                PXR_NS::TfToken option;
                EXPECT_TRUE(authored.Get(&option));
                std::set<std::string> options;
                for (const QJsonValue& entry : attribute.value(QLatin1String("enum")).toArray()) {
                    options.insert(stdString(entry.toObject().value(QLatin1String("name"))));
                }
                EXPECT_TRUE(options.count(option.GetString())) << className << "." << usdName << " = " << option.GetString();
            }
        }
        for (const PXR_NS::UsdProperty& property : prim.GetAuthoredProperties()) {
            const std::string name = property.GetName().GetString();
            EXPECT_TRUE(!isMoonRayProperty(name) || own.count(name)) << className << " authors " << name;
        }

        const bool cookie = (className == "CookieLightFilter");
        const bool projected = cookie || (className == "CookieLightFilter_v2");
        const PXR_NS::SdfPathVector projectorTargets = linkTargets(prim, "moonray:projector");
        if (projected) {
            ASSERT_EQ((std::size_t)1, projectorTargets.size()) << className;
            EXPECT_EQ(PXR_NS::SdfPath(kProjectorPath), projectorTargets[0]);
        } else {
            EXPECT_TRUE(projectorTargets.empty()) << className;
        }
        const PXR_NS::SdfPathVector combinedTargets = linkTargets(prim, "moonray:light_filters");
        if (className == "CombineLightFilter") {
            ASSERT_EQ((std::size_t)2, combinedTargets.size());
            EXPECT_EQ(PXR_NS::SdfPath(kCombinedA), combinedTargets[0]);
            EXPECT_EQ(PXR_NS::SdfPath(kCombinedB), combinedTargets[1]);
        } else {
            EXPECT_TRUE(combinedTargets.empty()) << className;
        }

        const PXR_NS::UsdShadeInput textureInput = PXR_NS::UsdShadeConnectableAPI(prim).GetInput(PXR_NS::TfToken("moonray:texture_map"));
        if (!cookie) {
            EXPECT_FALSE(textureInput.IsDefined()) << className;
            continue;
        }
        ASSERT_TRUE(textureInput.IsDefined());
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        ASSERT_TRUE(textureInput.GetConnectedSource(&source, &sourceName, &sourceType));
        EXPECT_EQ(PXR_NS::TfToken("out"), sourceName);
        EXPECT_EQ(PXR_NS::UsdShadeAttributeType::Output, sourceType);
        EXPECT_EQ(prim.GetPath(), source.GetPrim().GetPath().GetParentPath());
        const PXR_NS::UsdShadeShader shader(source.GetPrim());
        PXR_NS::TfToken shaderId;
        EXPECT_TRUE(shader.GetShaderId(&shaderId));
        EXPECT_EQ(PXR_NS::TfToken("ImageMap"), shaderId);
        PXR_NS::SdfAssetPath texture;
        EXPECT_TRUE(shader.GetInput(PXR_NS::TfToken("texture")).Get(&texture));
        EXPECT_EQ(std::string(kCookieTexture), texture.GetAssetPath());
    }
}
