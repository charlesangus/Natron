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

#include <pxr/usd/usdLux/cylinderLight.h>
#include <pxr/usd/usdLux/diskLight.h>
#include <pxr/usd/usdLux/domeLight_1.h>
#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usd/usdLux/portalLight.h>
#include <pxr/usd/usdLux/shadowAPI.h>
#include <pxr/usd/usdLux/shapingAPI.h>

#include "Global/Macros.h"

#include <algorithm>
#include <memory>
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
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/RenderSettingsPrim.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

class USDLightTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    // The light prim at the node's default path, "/" and its script name, of its composed stage;
    // invalid after a failed check.
    static PXR_NS::UsdPrim composeLight(const NodePtr& node,
                                        PXR_NS::UsdStageRefPtr* stage)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  node->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
        *stage = SceneOps::compose(payload);
        if (!*stage) {
            ADD_FAILURE() << "no stage";

            return PXR_NS::UsdPrim();
        }

        return (*stage)->GetPrimAtPath(PXR_NS::SdfPath("/" + node->getScriptName_mt_safe()));
    }

    static void setTexture(const NodePtr& light,
                           const std::string& path)
    {
        KnobFile* textureFile = dynamic_cast<KnobFile*>(light->getKnobByName(kUSDLightParamTextureFile).get());

        ASSERT_TRUE(textureFile != NULL);
        textureFile->setValue(path);
    }

    static void setType(const NodePtr& light,
                        const char* typeID)
    {
        KnobChoice* type = dynamic_cast<KnobChoice*>(light->getKnobByName(kUSDLightParamType).get());

        ASSERT_TRUE(type != NULL);
        type->setValueFromID(typeID, 0);
    }

    // Animated knobs author a sample at every frame of the project range.
    void setFrameRange(int first,
                       int last)
    {
        KnobInt* range = dynamic_cast<KnobInt*>(getApp()->getProject()->getKnobByName("frameRange").get());

        ASSERT_TRUE(range != NULL);
        range->setValue(first, ViewSpec::all(), 0);
        range->setValue(last, ViewSpec::all(), 1);
    }

    template <typename KNOB>
    static std::shared_ptr<KNOB> knobOf(const NodePtr& light,
                                        const std::string& name)
    {
        return std::dynamic_pointer_cast<KNOB>(light->getKnobByName(name));
    }

    static void setChoice(const NodePtr& light,
                          const char* name,
                          const char* id)
    {
        KnobChoicePtr choice = knobOf<KnobChoice>(light, name);

        ASSERT_TRUE(choice != nullptr) << name;
        choice->setValueFromID(id, 0);
    }

    static float floatInput(const PXR_NS::UsdPrim& prim,
                            const char* name,
                            PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default())
    {
        const PXR_NS::UsdAttribute attr = prim.GetAttribute(PXR_NS::TfToken(name));
        float value = -12345.f;

        EXPECT_TRUE(attr.HasAuthoredValue()) << name;
        EXPECT_TRUE(attr.Get(&value, time)) << name;

        return value;
    }

    static bool isAuthored(const PXR_NS::UsdPrim& prim,
                           const char* name)
    {
        const PXR_NS::UsdAttribute attr = prim.GetAttribute(PXR_NS::TfToken(name));

        return attr && attr.HasAuthoredValue();
    }

    static std::string warningOf(const NodePtr& light)
    {
        if (!light->hasPersistentMessage()) {
            return std::string();
        }
        QString message;
        int type = 0;
        light->getPersistentMessage(&message, &type, false);
        EXPECT_EQ((int)eMessageTypeWarning, type);

        return message.toStdString();
    }
};

TEST_F(USDLightTest, EachTypeAuthorsItsUsdLuxPrimWithTheSharedInputs)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    EXPECT_TRUE(light->getEffectInstance()->producesSceneData());
    EXPECT_EQ(0, light->getNInputs());
    EXPECT_EQ(0, light->getEffectInstance()->getNInputs());
    KnobColor* color = dynamic_cast<KnobColor*>(light->getKnobByName(kUSDLightParamColor).get());
    KnobDouble* intensity = dynamic_cast<KnobDouble*>(light->getKnobByName(kUSDLightParamIntensity).get());
    KnobDouble* exposure = dynamic_cast<KnobDouble*>(light->getKnobByName(kUSDLightParamExposure).get());
    ASSERT_TRUE(color && intensity && exposure);
    // Working-space values outside [0, 1] are written unchanged.
    color->setValue(0.25, ViewSpec::all(), 0);
    color->setValue(0.5, ViewSpec::all(), 1);
    color->setValue(2., ViewSpec::all(), 2);
    intensity->setValue(3.);
    exposure->setValue(1.5);

    struct Case {
        const char* id;
        const char* typeName;
        const char* sizeAttribute;
        float size;
    };
    const Case cases[] = {
        { "distant", "DistantLight", "inputs:angle", 0.53f },
        { "sphere", "SphereLight", "inputs:radius", 0.5f },
        { "rect", "RectLight", "inputs:width", 1.f },
        { "disk", "DiskLight", "inputs:radius", 0.5f },
        { "cylinder", "CylinderLight", "inputs:length", 1.f },
        { "dome", "DomeLight", NULL, 0.f },
        { "portal", "PortalLight", "inputs:height", 1.f },
    };
    for (const Case& c : cases) {
        SCOPED_TRACE(c.id);
        setType(light, c.id);
        PXR_NS::UsdStageRefPtr stage;
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        EXPECT_EQ(PXR_NS::TfToken(c.typeName), prim.GetTypeName());
        EXPECT_EQ((std::size_t)1, stage->GetPseudoRoot().GetAllChildrenNames().size());

        const PXR_NS::UsdLuxLightAPI lightAPI(prim);
        PXR_NS::GfVec3f colorValue;
        ASSERT_TRUE(lightAPI.GetColorAttr().Get(&colorValue));
        EXPECT_FLOAT_EQ(0.25f, colorValue[0]);
        EXPECT_FLOAT_EQ(0.5f, colorValue[1]);
        EXPECT_FLOAT_EQ(2.f, colorValue[2]);
        float value = 0.f;
        ASSERT_TRUE(lightAPI.GetIntensityAttr().Get(&value));
        EXPECT_FLOAT_EQ(3.f, value);
        ASSERT_TRUE(lightAPI.GetExposureAttr().Get(&value));
        EXPECT_FLOAT_EQ(1.5f, value);
        EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("inputs:intensity")).HasAuthoredValue());
        if (c.sizeAttribute) {
            const PXR_NS::UsdAttribute size = prim.GetAttribute(PXR_NS::TfToken(c.sizeAttribute));
            ASSERT_TRUE(size.HasAuthoredValue());
            ASSERT_TRUE(size.Get(&value));
            EXPECT_FLOAT_EQ(c.size, value);
        }
        // No texture, no warning.
        EXPECT_FALSE(light->hasPersistentMessage());
    }
}

TEST_F(USDLightTest, VisibleInRenderAuthorsThePrimaryRayVisibilityOfDomeAndSphereLights)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    KnobChoice* visible = dynamic_cast<KnobChoice*>(light->getKnobByName(kUSDLightParamVisibleInRender).get());
    ASSERT_TRUE(visible != NULL);
    EXPECT_EQ((int)USDLight::eVisibleInRenderDefault, visible->getValue());

    for (const char* id : { "dome", "sphere" }) {
        setType(light, id);
        {
            SCOPED_TRACE(std::string(id) + " default");
            visible->setValueFromID("default", 0);
            PXR_NS::UsdStageRefPtr stage;
            const PXR_NS::UsdPrim prim = composeLight(light, &stage);
            ASSERT_TRUE(prim.IsValid());
            EXPECT_FALSE(prim.GetAttribute(PXR_NS::TfToken(kLightVisibleInPrimaryRayAttribute)).IsValid());
        }
        for (const bool expected : { true, false }) {
            SCOPED_TRACE(std::string(id) + (expected ? " visible" : " hidden"));
            visible->setValueFromID(expected ? "on" : "off", 0);
            PXR_NS::UsdStageRefPtr stage;
            const PXR_NS::UsdPrim prim = composeLight(light, &stage);
            ASSERT_TRUE(prim.IsValid());
            const PXR_NS::UsdAttribute attr = prim.GetAttribute(PXR_NS::TfToken(kLightVisibleInPrimaryRayAttribute));
            ASSERT_TRUE(attr.HasAuthoredValue());
            bool value = !expected;
            ASSERT_TRUE(attr.Get(&value));
            EXPECT_EQ(expected, value);
        }
    }
}

TEST_F(USDLightTest, AMissingDomeTextureIsAuthoredWithAWarning)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string missing = dir.filePath(QString::fromUtf8("missing_sky.exr")).toStdString();
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    setType(light, "dome");
    setTexture(light, missing);

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdPrim prim = composeLight(light, &stage);
    ASSERT_TRUE(prim.IsValid());
    EXPECT_EQ(PXR_NS::TfToken("DomeLight"), prim.GetTypeName());
    PXR_NS::SdfAssetPath texture;
    ASSERT_TRUE(PXR_NS::UsdLuxDomeLight(prim).GetTextureFileAttr().Get(&texture));
    EXPECT_EQ(missing, texture.GetAssetPath());
    EXPECT_TRUE(prim.GetAttribute(PXR_NS::TfToken("inputs:texture:file")).HasAuthoredValue());

    ASSERT_TRUE(light->hasPersistentMessage());
    QString message;
    int type = 0;
    light->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
    EXPECT_TRUE(message.contains(QString::fromStdString(missing))) << message.toStdString();

    // A texture that resolves clears the warning.
    const std::string present = dir.filePath(QString::fromUtf8("present_sky.exr")).toStdString();
    {
        QFile f(QString::fromStdString(present));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("not read");
    }
    setTexture(light, present);
    const PXR_NS::UsdPrim resolved = composeLight(light, &stage);
    ASSERT_TRUE(resolved.IsValid());
    ASSERT_TRUE(PXR_NS::UsdLuxDomeLight(resolved).GetTextureFileAttr().Get(&texture));
    EXPECT_EQ(present, texture.GetAssetPath());
    EXPECT_FALSE(light->hasPersistentMessage());

    // So does a type that has no texture.
    setTexture(light, missing);
    (void)composeLight(light, &stage);
    EXPECT_TRUE(light->hasPersistentMessage());
    setType(light, "sphere");
    (void)composeLight(light, &stage);
    EXPECT_FALSE(light->hasPersistentMessage());
}

TEST_F(USDLightTest, DiskCylinderPortalAndSphereAuthorTheirSizeInputs)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    KnobDoublePtr radius = knobOf<KnobDouble>(light, kUSDLightParamRadius);
    KnobDoublePtr length = knobOf<KnobDouble>(light, kUSDLightParamLength);
    KnobDoublePtr width = knobOf<KnobDouble>(light, kUSDLightParamWidth);
    KnobDoublePtr height = knobOf<KnobDouble>(light, kUSDLightParamHeight);
    KnobBoolPtr treatAsPoint = knobOf<KnobBool>(light, kUSDLightParamTreatAsPoint);
    KnobBoolPtr treatAsLine = knobOf<KnobBool>(light, kUSDLightParamTreatAsLine);
    ASSERT_TRUE(radius != nullptr);
    ASSERT_TRUE(length != nullptr);
    ASSERT_TRUE(width != nullptr);
    ASSERT_TRUE(height != nullptr);
    ASSERT_TRUE(treatAsPoint != nullptr);
    ASSERT_TRUE(treatAsLine != nullptr);
    EXPECT_FALSE(treatAsPoint->getValue());
    EXPECT_FALSE(treatAsLine->getValue());
    radius->setValue(0.75);
    length->setValue(3.);
    width->setValue(2.);
    height->setValue(4.);
    treatAsPoint->setValue(true);
    treatAsLine->setValue(true);

    PXR_NS::UsdStageRefPtr stage;
    {
        SCOPED_TRACE("sphere");
        setType(light, "sphere");
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        EXPECT_EQ(PXR_NS::TfToken("SphereLight"), prim.GetTypeName());
        EXPECT_FLOAT_EQ(0.75f, floatInput(prim, "inputs:radius"));
        bool flag = false;
        ASSERT_TRUE(PXR_NS::UsdLuxSphereLight(prim).GetTreatAsPointAttr().Get(&flag));
        EXPECT_TRUE(flag);
        EXPECT_FALSE(isAuthored(prim, "inputs:length"));
    }
    {
        SCOPED_TRACE("disk");
        setType(light, "disk");
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        EXPECT_EQ(PXR_NS::TfToken("DiskLight"), prim.GetTypeName());
        EXPECT_FLOAT_EQ(0.75f, floatInput(prim, "inputs:radius"));
        EXPECT_FALSE(isAuthored(prim, "inputs:length"));
        EXPECT_FALSE(isAuthored(prim, "treatAsPoint"));
        EXPECT_FALSE(isAuthored(prim, "inputs:width"));
    }
    {
        SCOPED_TRACE("cylinder");
        setType(light, "cylinder");
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        EXPECT_EQ(PXR_NS::TfToken("CylinderLight"), prim.GetTypeName());
        EXPECT_FLOAT_EQ(0.75f, floatInput(prim, "inputs:radius"));
        EXPECT_FLOAT_EQ(3.f, floatInput(prim, "inputs:length"));
        bool flag = false;
        ASSERT_TRUE(PXR_NS::UsdLuxCylinderLight(prim).GetTreatAsLineAttr().Get(&flag));
        EXPECT_TRUE(flag);
        EXPECT_TRUE(isAuthored(prim, "treatAsLine"));
    }
    {
        SCOPED_TRACE("portal");
        setType(light, "portal");
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        EXPECT_EQ(PXR_NS::TfToken("PortalLight"), prim.GetTypeName());
        EXPECT_FLOAT_EQ(2.f, floatInput(prim, "inputs:width"));
        EXPECT_FLOAT_EQ(4.f, floatInput(prim, "inputs:height"));
        EXPECT_FALSE(isAuthored(prim, "inputs:radius"));
        EXPECT_FALSE(light->hasPersistentMessage());
    }
}

TEST_F(USDLightTest, AnimatedSizeKnobsAuthorTimeSamples)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    KnobDoublePtr length = knobOf<KnobDouble>(light, kUSDLightParamLength);
    KnobDoublePtr width = knobOf<KnobDouble>(light, kUSDLightParamWidth);
    ASSERT_TRUE(length != nullptr);
    ASSERT_TRUE(width != nullptr);
    setFrameRange(1, 10);
    length->setValueAtTime(1., 1., ViewSpec::all(), 0);
    length->setValueAtTime(10., 5., ViewSpec::all(), 0);
    width->setValueAtTime(1., 2., ViewSpec::all(), 0);
    width->setValueAtTime(10., 6., ViewSpec::all(), 0);

    struct Case {
        const char* id;
        const char* attribute;
        float first;
        float last;
    };
    const Case cases[] = {
        { "cylinder", "inputs:length", 1.f, 5.f },
        { "portal", "inputs:width", 2.f, 6.f },
    };
    for (const Case& c : cases) {
        SCOPED_TRACE(c.id);
        setType(light, c.id);
        PXR_NS::UsdStageRefPtr stage;
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        std::vector<double> times;
        ASSERT_TRUE(prim.GetAttribute(PXR_NS::TfToken(c.attribute)).GetTimeSamples(&times));
        EXPECT_GT(times.size(), (std::size_t)1);
        EXPECT_FLOAT_EQ(c.first, floatInput(prim, c.attribute, PXR_NS::UsdTimeCode(1.)));
        EXPECT_FLOAT_EQ(c.last, floatInput(prim, c.attribute, PXR_NS::UsdTimeCode(10.)));
    }
}

TEST_F(USDLightTest, SwitchingTypeShowsOnlyThatTypesKnobs)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));

    const char* const knobs[] = {
        kUSDLightParamAngle,
        kUSDLightParamRadius,
        kUSDLightParamLength,
        kUSDLightParamTreatAsPoint,
        kUSDLightParamTreatAsLine,
        kUSDLightParamWidth,
        kUSDLightParamHeight,
        kUSDLightParamTextureFile,
        kUSDLightParamTextureFormat,
        kUSDLightParamGuideRadius,
        kUSDLightParamPoleAxis,
        kUSDLightParamPortals,
        kUSDLightParamShapingGroup,
    };
    struct Case {
        const char* id;
        std::vector<std::string> visible;
    };
    const Case cases[] = {
        { "distant", { kUSDLightParamAngle } },
        { "sphere", { kUSDLightParamRadius, kUSDLightParamTreatAsPoint, kUSDLightParamShapingGroup } },
        { "rect", { kUSDLightParamWidth, kUSDLightParamHeight, kUSDLightParamTextureFile, kUSDLightParamShapingGroup } },
        { "disk", { kUSDLightParamRadius, kUSDLightParamShapingGroup } },
        { "cylinder", { kUSDLightParamRadius, kUSDLightParamLength, kUSDLightParamTreatAsLine, kUSDLightParamShapingGroup } },
        { "dome", { kUSDLightParamTextureFile, kUSDLightParamTextureFormat, kUSDLightParamGuideRadius, kUSDLightParamPoleAxis, kUSDLightParamPortals } },
        { "portal", { kUSDLightParamWidth, kUSDLightParamHeight } },
    };
    for (const Case& c : cases) {
        setType(light, c.id);
        for (const char* name : knobs) {
            SCOPED_TRACE(std::string(c.id) + " " + name);
            const KnobIPtr knob = light->getKnobByName(name);
            ASSERT_TRUE(knob != nullptr);
            const bool visible = std::find(c.visible.begin(), c.visible.end(), std::string(name)) != c.visible.end();
            EXPECT_EQ(!visible, knob->getIsSecret());
        }
    }
}

namespace {
std::vector<KnobIPtr>
childrenOf(const KnobIPtr& container)
{
    if (KnobPage* page = dynamic_cast<KnobPage*>(container.get())) {
        return page->getChildren();
    }
    if (KnobGroup* group = dynamic_cast<KnobGroup*>(container.get())) {
        return group->getChildren();
    }

    return std::vector<KnobIPtr>();
}

std::vector<std::string>
childNames(const KnobIPtr& container)
{
    std::vector<std::string> names;
    for (const KnobIPtr& child : childrenOf(container)) {
        names.push_back(child->getName());
    }

    return names;
}

struct GroupSpec {
    const char* name;
    const char* label;
    bool opened;
    std::vector<std::string> children;
};
} // namespace

TEST_F(USDLightTest, EveryKnobIsOnItsTabAndInItsGroupInOrder)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));

    struct PageSpec {
        const char* name;
        // Empty for the Controls page, found through the prim path it holds.
        std::vector<std::string> children;
        std::vector<GroupSpec> groups;
    };
    const std::vector<PageSpec> pages = {
        { "",
          { kSceneParamPrimPath, kUSDLightParamType, kUSDLightParamColor, kUSDLightParamIntensity, kUSDLightParamExposure, kUSDLightParamNormalize,
            kUSDLightGroupShape, kUSDLightGroupColorTemperature, kUSDLightGroupContribution, kUSDLightGroupTransform },
          { { kUSDLightGroupShape, "Shape", true, { kUSDLightParamAngle, kUSDLightParamRadius, kUSDLightParamLength, kUSDLightParamTreatAsPoint, kUSDLightParamTreatAsLine, kUSDLightParamWidth, kUSDLightParamHeight, kUSDLightParamTextureFile, kUSDLightParamTextureFormat, kUSDLightParamGuideRadius, kUSDLightParamPoleAxis, kUSDLightParamPortals } },
            { kUSDLightGroupColorTemperature, "Color Temperature", true, { kUSDLightParamEnableColorTemperature, kUSDLightParamColorTemperature } },
            { kUSDLightGroupContribution, "Contribution", false, { kUSDLightParamDiffuse, kUSDLightParamSpecular, kUSDLightParamVisibleInRender, kUSDLightParamCaustics } },
            { kUSDLightGroupTransform, "Transform", true, { kSceneParamTranslate, kSceneParamRotate, kSceneParamScale, kSceneParamUniformScale, kSceneParamRotateOrder } } } },
        { kUSDLightPageShapingAndShadow,
          { kUSDLightParamFilters, kUSDLightParamShapingGroup, kUSDLightParamShadowGroup },
          { { kUSDLightParamShapingGroup, "Shaping", true, { kUSDLightParamEnableShaping, kUSDLightParamShapingConeAngle, kUSDLightParamShapingConeSoftness, kUSDLightParamShapingFocus, kUSDLightParamShapingFocusTint, kUSDLightParamShapingIESFile, kUSDLightParamShapingIESAngleScale, kUSDLightParamShapingIESNormalize } },
            { kUSDLightParamShadowGroup, "Shadow", true, { kUSDLightParamShadowEnable "Authored", kUSDLightParamShadowEnable, kUSDLightParamShadowColor "Authored", kUSDLightParamShadowColor, kUSDLightParamShadowDistance "Authored", kUSDLightParamShadowDistance, kUSDLightParamShadowFalloff "Authored", kUSDLightParamShadowFalloff, kUSDLightParamShadowFalloffGamma "Authored", kUSDLightParamShadowFalloffGamma } } } },
    };
    for (const PageSpec& spec : pages) {
        KnobIPtr page = std::string(spec.name).empty() ? light->getKnobByName(kSceneParamPrimPath)->getParentKnob() : light->getKnobByName(spec.name);
        ASSERT_TRUE(bool(page)) << spec.name;
        ASSERT_TRUE(dynamic_cast<KnobPage*>(page.get()) != NULL) << spec.name;
        EXPECT_EQ(spec.children, childNames(page)) << spec.name;
        for (const GroupSpec& groupSpec : spec.groups) {
            KnobIPtr groupKnob = light->getKnobByName(groupSpec.name);
            ASSERT_TRUE(bool(groupKnob)) << groupSpec.name;
            KnobGroup* group = dynamic_cast<KnobGroup*>(groupKnob.get());
            ASSERT_TRUE(group != NULL) << groupSpec.name;
            EXPECT_EQ(std::string(groupSpec.label), group->getLabel()) << groupSpec.name;
            EXPECT_EQ(groupSpec.opened, group->getDefaultValue(0)) << groupSpec.name;
            EXPECT_EQ(groupSpec.children, childNames(groupKnob)) << groupSpec.name;
        }
    }
}

TEST_F(USDLightTest, EveryShownGroupShowsAKnobOnEveryType)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));

    const char* const groups[] = {
        kUSDLightGroupShape,
        kUSDLightGroupColorTemperature,
        kUSDLightGroupContribution,
        kUSDLightGroupTransform,
        kUSDLightParamShapingGroup,
        kUSDLightParamShadowGroup,
    };
    for (const char* id : { "distant", "sphere", "rect", "disk", "cylinder", "dome", "portal" }) {
        setType(light, id);
        for (const char* name : groups) {
            SCOPED_TRACE(std::string(id) + " " + name);
            const KnobIPtr group = light->getKnobByName(name);
            ASSERT_TRUE(bool(group));
            if (group->getIsSecret()) {
                continue;
            }
            bool shown = false;
            for (const KnobIPtr& child : childrenOf(group)) {
                shown = shown || !child->getIsSecret();
            }
            EXPECT_TRUE(shown);
        }
    }
}

TEST_F(USDLightTest, DiffuseSpecularAndColorTemperatureOnEveryType)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    KnobDoublePtr diffuse = knobOf<KnobDouble>(light, kUSDLightParamDiffuse);
    KnobDoublePtr specular = knobOf<KnobDouble>(light, kUSDLightParamSpecular);
    KnobBoolPtr enable = knobOf<KnobBool>(light, kUSDLightParamEnableColorTemperature);
    KnobDoublePtr temperature = knobOf<KnobDouble>(light, kUSDLightParamColorTemperature);
    ASSERT_TRUE(diffuse != nullptr);
    ASSERT_TRUE(specular != nullptr);
    ASSERT_TRUE(enable != nullptr);
    ASSERT_TRUE(temperature != nullptr);
    EXPECT_EQ(1., diffuse->getValue());
    EXPECT_EQ(1., specular->getValue());
    EXPECT_FALSE(enable->getValue());
    EXPECT_EQ(6500., temperature->getValue());
    EXPECT_TRUE(temperature->getIsSecret());
    diffuse->setValue(0.5);
    specular->setValue(2.);
    temperature->setValue(3000.);

    for (const bool enabled : { false, true }) {
        enable->setValue(enabled);
        EXPECT_EQ(!enabled, temperature->getIsSecret());
        for (const char* id : { "distant", "sphere", "rect", "disk", "cylinder", "dome", "portal" }) {
            SCOPED_TRACE(std::string(id) + (enabled ? " enabled" : " disabled"));
            setType(light, id);
            PXR_NS::UsdStageRefPtr stage;
            const PXR_NS::UsdPrim prim = composeLight(light, &stage);
            ASSERT_TRUE(prim.IsValid());
            EXPECT_FLOAT_EQ(0.5f, floatInput(prim, "inputs:diffuse"));
            EXPECT_FLOAT_EQ(2.f, floatInput(prim, "inputs:specular"));
            const PXR_NS::UsdLuxLightAPI lightAPI(prim);
            bool authoredEnable = !enabled;
            EXPECT_TRUE(isAuthored(prim, "inputs:enableColorTemperature"));
            ASSERT_TRUE(lightAPI.GetEnableColorTemperatureAttr().Get(&authoredEnable));
            EXPECT_EQ(enabled, authoredEnable);
            if (enabled) {
                EXPECT_FLOAT_EQ(3000.f, floatInput(prim, "inputs:colorTemperature"));
            } else {
                EXPECT_FALSE(isAuthored(prim, "inputs:colorTemperature"));
            }
        }
    }
}

TEST_F(USDLightTest, DomeTextureFormatGuideRadiusAndPoleAxis)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    setType(light, "dome");
    KnobDoublePtr guideRadius = knobOf<KnobDouble>(light, kUSDLightParamGuideRadius);
    ASSERT_TRUE(guideRadius != nullptr);
    EXPECT_EQ(100000., guideRadius->getValue());

    PXR_NS::UsdStageRefPtr stage;
    for (const char* format : { "automatic", "latlong", "mirroredBall", "angular", "cubeMapVerticalCross" }) {
        SCOPED_TRACE(format);
        setChoice(light, kUSDLightParamTextureFormat, format);
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        PXR_NS::TfToken token;
        EXPECT_TRUE(isAuthored(prim, "inputs:texture:format"));
        ASSERT_TRUE(PXR_NS::UsdLuxDomeLight(prim).GetTextureFormatAttr().Get(&token));
        EXPECT_EQ(PXR_NS::TfToken(format), token);
    }

    guideRadius->setValue(50.);
    {
        SCOPED_TRACE("scene");
        setChoice(light, kUSDLightParamPoleAxis, "scene");
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        EXPECT_EQ(PXR_NS::TfToken("DomeLight"), prim.GetTypeName());
        EXPECT_FALSE(isAuthored(prim, "poleAxis"));
        EXPECT_FLOAT_EQ(50.f, floatInput(prim, "guideRadius"));
    }
    for (const char* axis : { "Y", "Z" }) {
        SCOPED_TRACE(axis);
        setChoice(light, kUSDLightParamPoleAxis, axis);
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        EXPECT_EQ(PXR_NS::TfToken("DomeLight_1"), prim.GetTypeName());
        PXR_NS::TfToken token;
        EXPECT_TRUE(isAuthored(prim, "poleAxis"));
        ASSERT_TRUE(PXR_NS::UsdLuxDomeLight_1(prim).GetPoleAxisAttr().Get(&token));
        EXPECT_EQ(PXR_NS::TfToken(axis), token);
        EXPECT_FLOAT_EQ(50.f, floatInput(prim, "guideRadius"));
        ASSERT_TRUE(PXR_NS::UsdLuxDomeLight_1(prim).GetTextureFormatAttr().Get(&token));
        EXPECT_EQ(PXR_NS::TfToken("cubeMapVerticalCross"), token);
    }
}

TEST_F(USDLightTest, DomePortalsBecomeRelationshipTargets)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    setType(light, "dome");
    KnobStringPtr portals = knobOf<KnobString>(light, kUSDLightParamPortals);
    ASSERT_TRUE(portals != nullptr);
    const std::string lightPath = "/" + light->getScriptName_mt_safe();

    PXR_NS::UsdStageRefPtr stage;
    {
        SCOPED_TRACE("no portals");
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        PXR_NS::SdfPathVector targets;
        EXPECT_FALSE(PXR_NS::UsdLuxDomeLight(prim).GetPortalsRel().GetTargets(&targets) && !targets.empty());
    }
    for (const char* axis : { "scene", "Y" }) {
        SCOPED_TRACE(axis);
        setChoice(light, kUSDLightParamPoleAxis, axis);
        portals->setValue(std::string("/World/WindowA /World/WindowB"));
        PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        PXR_NS::SdfPathVector targets;
        ASSERT_TRUE(prim.GetRelationship(PXR_NS::TfToken("portals")).GetTargets(&targets));
        ASSERT_EQ((std::size_t)2, targets.size());
        EXPECT_EQ(PXR_NS::SdfPath("/World/WindowA"), targets[0]);
        EXPECT_EQ(PXR_NS::SdfPath("/World/WindowB"), targets[1]);
        EXPECT_FALSE(light->hasPersistentMessage());

        // The dome itself is no portal: left out, with a warning naming it.
        portals->setValue("/World/WindowA " + lightPath);
        prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        targets.clear();
        ASSERT_TRUE(prim.GetRelationship(PXR_NS::TfToken("portals")).GetTargets(&targets));
        ASSERT_EQ((std::size_t)1, targets.size());
        EXPECT_EQ(PXR_NS::SdfPath("/World/WindowA"), targets[0]);
        const std::string warning = warningOf(light);
        EXPECT_NE(std::string::npos, warning.find(lightPath)) << warning;

        portals->setValue(std::string());
        (void)composeLight(light, &stage);
        EXPECT_FALSE(light->hasPersistentMessage());
    }
}

TEST_F(USDLightTest, FiltersBecomeLightFiltersRelationshipTargets)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    KnobStringPtr filters = knobOf<KnobString>(light, kUSDLightParamFilters);
    ASSERT_TRUE(filters != nullptr);
    const std::string lightPath = "/" + light->getScriptName_mt_safe();

    for (const char* type : { "sphere", "dome" }) {
        SCOPED_TRACE(type);
        setType(light, type);
        filters->setValue(std::string());
        PXR_NS::UsdStageRefPtr stage;
        PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        PXR_NS::SdfPathVector targets;
        EXPECT_FALSE(PXR_NS::UsdLuxLightAPI(prim).GetFiltersRel().GetTargets(&targets) && !targets.empty());
        EXPECT_FALSE(light->hasPersistentMessage());

        filters->setValue(std::string("/World/FilterA /World/FilterB"));
        prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        targets.clear();
        ASSERT_TRUE(prim.GetRelationship(PXR_NS::TfToken("light:filters")).GetTargets(&targets));
        ASSERT_EQ((std::size_t)2, targets.size());
        EXPECT_EQ(PXR_NS::SdfPath("/World/FilterA"), targets[0]);
        EXPECT_EQ(PXR_NS::SdfPath("/World/FilterB"), targets[1]);
        EXPECT_EQ(std::string("Renderers that ignore light filters: Storm, Natron Utility, Cycles. The filters are authored all the same."), warningOf(light));

        // The light itself is no filter: left out, with a warning naming it.
        filters->setValue("/World/FilterA " + lightPath);
        prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        targets.clear();
        ASSERT_TRUE(prim.GetRelationship(PXR_NS::TfToken("light:filters")).GetTargets(&targets));
        ASSERT_EQ((std::size_t)1, targets.size());
        EXPECT_EQ(PXR_NS::SdfPath("/World/FilterA"), targets[0]);
        const std::string warning = warningOf(light);
        EXPECT_NE(std::string::npos, warning.find(lightPath)) << warning;
        EXPECT_NE(std::string::npos, warning.find("Renderers that ignore light filters: Storm, Natron Utility, Cycles.")) << warning;
        EXPECT_EQ(std::string::npos, warning.find("MoonRay")) << warning;

        filters->setValue(std::string("/Nothing/*"));
        prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        targets.clear();
        EXPECT_FALSE(PXR_NS::UsdLuxLightAPI(prim).GetFiltersRel().GetTargets(&targets) && !targets.empty());
        const std::string noMatch = warningOf(light);
        EXPECT_NE(std::string::npos, noMatch.find("Filters matches no light filter on this node's stage")) << noMatch;

        filters->setValue(std::string("   "));
        (void)composeLight(light, &stage);
        EXPECT_FALSE(light->hasPersistentMessage());

        filters->setValue(std::string());
        (void)composeLight(light, &stage);
        EXPECT_FALSE(light->hasPersistentMessage());
    }
}

TEST_F(USDLightTest, DomePortalsWildcardsMatchOnlyTheNodesOwnLayer)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    setType(light, "dome");
    KnobStringPtr portals = knobOf<KnobString>(light, kUSDLightParamPortals);
    ASSERT_TRUE(portals != nullptr);
    const std::string lightPath = "/" + light->getScriptName_mt_safe();

    {
        SCOPED_TRACE("wildcard matching only the dome");
        portals->setValue(std::string("/*"));
        PXR_NS::UsdStageRefPtr stage;
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        PXR_NS::SdfPathVector targets;
        EXPECT_FALSE(prim.GetRelationship(PXR_NS::TfToken("portals")).GetTargets(&targets) && !targets.empty());
        const std::string warning = warningOf(light);
        EXPECT_NE(std::string::npos, warning.find(lightPath)) << warning;
    }
    {
        SCOPED_TRACE("unparsable pattern");
        portals->setValue(std::string("/World/(unclosed"));
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeFailed,
                  light->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error));
        EXPECT_NE(std::string::npos, error.find("Portals:")) << error;
    }
}

TEST_F(USDLightTest, AMissingRectTextureIsAuthoredWithAWarning)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string missing = dir.filePath(QString::fromUtf8("missing_card.exr")).toStdString();
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    setType(light, "rect");
    setTexture(light, missing);

    PXR_NS::UsdStageRefPtr stage;
    const PXR_NS::UsdPrim prim = composeLight(light, &stage);
    ASSERT_TRUE(prim.IsValid());
    EXPECT_EQ(PXR_NS::TfToken("RectLight"), prim.GetTypeName());
    PXR_NS::SdfAssetPath texture;
    EXPECT_TRUE(isAuthored(prim, "inputs:texture:file"));
    ASSERT_TRUE(PXR_NS::UsdLuxRectLight(prim).GetTextureFileAttr().Get(&texture));
    EXPECT_EQ(missing, texture.GetAssetPath());
    const std::string warning = warningOf(light);
    EXPECT_NE(std::string::npos, warning.find(missing)) << warning;

    // A disk has no texture: the path is neither authored nor warned about.
    setType(light, "disk");
    const PXR_NS::UsdPrim disk = composeLight(light, &stage);
    ASSERT_TRUE(disk.IsValid());
    EXPECT_FALSE(isAuthored(disk, "inputs:texture:file"));
    EXPECT_FALSE(light->hasPersistentMessage());
}

TEST_F(USDLightTest, ShapingIsAuthoredOnlyWhileEnabledOnAreaLights)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string missing = dir.filePath(QString::fromUtf8("missing_profile.ies")).toStdString();
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    KnobBoolPtr enable = knobOf<KnobBool>(light, kUSDLightParamEnableShaping);
    KnobDoublePtr coneAngle = knobOf<KnobDouble>(light, kUSDLightParamShapingConeAngle);
    KnobDoublePtr coneSoftness = knobOf<KnobDouble>(light, kUSDLightParamShapingConeSoftness);
    KnobDoublePtr focus = knobOf<KnobDouble>(light, kUSDLightParamShapingFocus);
    KnobColorPtr focusTint = knobOf<KnobColor>(light, kUSDLightParamShapingFocusTint);
    KnobFilePtr iesFile = knobOf<KnobFile>(light, kUSDLightParamShapingIESFile);
    KnobDoublePtr iesAngleScale = knobOf<KnobDouble>(light, kUSDLightParamShapingIESAngleScale);
    KnobBoolPtr iesNormalize = knobOf<KnobBool>(light, kUSDLightParamShapingIESNormalize);
    ASSERT_TRUE(enable != nullptr);
    ASSERT_TRUE(coneAngle != nullptr);
    ASSERT_TRUE(coneSoftness != nullptr);
    ASSERT_TRUE(focus != nullptr);
    ASSERT_TRUE(focusTint != nullptr);
    ASSERT_TRUE(iesFile != nullptr);
    ASSERT_TRUE(iesAngleScale != nullptr);
    ASSERT_TRUE(iesNormalize != nullptr);
    EXPECT_FALSE(enable->getValue());
    EXPECT_EQ(90., coneAngle->getValue());
    EXPECT_EQ(0., coneSoftness->getValue());
    EXPECT_EQ(0., focus->getValue());
    EXPECT_EQ(0., focusTint->getValue(0));
    EXPECT_EQ(0., iesAngleScale->getValue());
    EXPECT_FALSE(iesNormalize->getValue());

    setFrameRange(1, 10);
    coneAngle->setValueAtTime(1., 30., ViewSpec::all(), 0);
    coneAngle->setValueAtTime(10., 60., ViewSpec::all(), 0);
    coneSoftness->setValue(0.25);
    focus->setValue(2.);
    focusTint->setValue(0.5, ViewSpec::all(), 0);
    iesAngleScale->setValue(0.1);
    iesNormalize->setValue(true);
    iesFile->setValue(missing);

    setType(light, "sphere");
    PXR_NS::UsdStageRefPtr stage;
    {
        SCOPED_TRACE("disabled");
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        EXPECT_FALSE(prim.HasAPI<PXR_NS::UsdLuxShapingAPI>());
        for (const char* name : { "inputs:shaping:cone:angle", "inputs:shaping:cone:softness", "inputs:shaping:focus", "inputs:shaping:focusTint",
                                  "inputs:shaping:ies:file", "inputs:shaping:ies:angleScale", "inputs:shaping:ies:normalize" }) {
            EXPECT_FALSE(isAuthored(prim, name)) << name;
        }
        EXPECT_FALSE(light->hasPersistentMessage());
    }

    enable->setValue(true);
    {
        SCOPED_TRACE("enabled");
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        EXPECT_TRUE(prim.HasAPI<PXR_NS::UsdLuxShapingAPI>());
        std::vector<double> times;
        ASSERT_TRUE(prim.GetAttribute(PXR_NS::TfToken("inputs:shaping:cone:angle")).GetTimeSamples(&times));
        EXPECT_GT(times.size(), (std::size_t)1);
        EXPECT_FLOAT_EQ(30.f, floatInput(prim, "inputs:shaping:cone:angle", PXR_NS::UsdTimeCode(1.)));
        EXPECT_FLOAT_EQ(60.f, floatInput(prim, "inputs:shaping:cone:angle", PXR_NS::UsdTimeCode(10.)));
        EXPECT_FLOAT_EQ(0.25f, floatInput(prim, "inputs:shaping:cone:softness"));
        EXPECT_FLOAT_EQ(2.f, floatInput(prim, "inputs:shaping:focus"));
        EXPECT_FLOAT_EQ(0.1f, floatInput(prim, "inputs:shaping:ies:angleScale"));
        const PXR_NS::UsdLuxShapingAPI shaping(prim);
        PXR_NS::GfVec3f tint;
        ASSERT_TRUE(shaping.GetShapingFocusTintAttr().Get(&tint));
        EXPECT_FLOAT_EQ(0.5f, tint[0]);
        EXPECT_FLOAT_EQ(0.f, tint[1]);
        bool normalized = false;
        ASSERT_TRUE(shaping.GetShapingIesNormalizeAttr().Get(&normalized));
        EXPECT_TRUE(normalized);
        PXR_NS::SdfAssetPath ies;
        ASSERT_TRUE(shaping.GetShapingIesFileAttr().Get(&ies));
        EXPECT_EQ(missing, ies.GetAssetPath());
        const std::string warning = warningOf(light);
        EXPECT_NE(std::string::npos, warning.find(missing)) << warning;
    }

    for (const char* id : { "distant", "dome", "portal" }) {
        SCOPED_TRACE(id);
        setType(light, id);
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        EXPECT_FALSE(prim.HasAPI<PXR_NS::UsdLuxShapingAPI>());
        EXPECT_FALSE(isAuthored(prim, "inputs:shaping:cone:angle"));
        EXPECT_FALSE(light->hasPersistentMessage());
    }
}

TEST_F(USDLightTest, ShadowInputsAreAuthoredOnlyOnceTheirToggleIsOn)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDLIGHT));
    ASSERT_TRUE(bool(light));
    setType(light, "sphere");
    const char* const names[] = {
        kUSDLightParamShadowEnable,
        kUSDLightParamShadowColor,
        kUSDLightParamShadowDistance,
        kUSDLightParamShadowFalloff,
        kUSDLightParamShadowFalloffGamma,
    };
    for (const char* name : names) {
        KnobBoolPtr companion = knobOf<KnobBool>(light, std::string(name) + "Authored");
        ASSERT_TRUE(companion != nullptr) << name;
        EXPECT_FALSE(companion->getValue()) << name;
    }
    KnobBoolPtr shadowEnable = knobOf<KnobBool>(light, kUSDLightParamShadowEnable);
    KnobColorPtr shadowColor = knobOf<KnobColor>(light, kUSDLightParamShadowColor);
    KnobDoublePtr shadowDistance = knobOf<KnobDouble>(light, kUSDLightParamShadowDistance);
    KnobDoublePtr shadowFalloff = knobOf<KnobDouble>(light, kUSDLightParamShadowFalloff);
    KnobDoublePtr shadowFalloffGamma = knobOf<KnobDouble>(light, kUSDLightParamShadowFalloffGamma);
    ASSERT_TRUE(shadowEnable != nullptr);
    ASSERT_TRUE(shadowColor != nullptr);
    ASSERT_TRUE(shadowDistance != nullptr);
    ASSERT_TRUE(shadowFalloff != nullptr);
    ASSERT_TRUE(shadowFalloffGamma != nullptr);
    EXPECT_TRUE(shadowEnable->getValue());
    EXPECT_EQ(0., shadowColor->getValue(0));
    EXPECT_EQ(-1., shadowDistance->getValue());
    EXPECT_EQ(-1., shadowFalloff->getValue());
    EXPECT_EQ(1., shadowFalloffGamma->getValue());

    PXR_NS::UsdStageRefPtr stage;
    {
        SCOPED_TRACE("none authored");
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        EXPECT_FALSE(prim.HasAPI<PXR_NS::UsdLuxShadowAPI>());
        EXPECT_FALSE(isAuthored(prim, "inputs:shadow:enable"));
    }

    shadowDistance->setValue(5.);
    EXPECT_TRUE(knobOf<KnobBool>(light, std::string(kUSDLightParamShadowDistance) + "Authored")->getValue());
    EXPECT_FALSE(knobOf<KnobBool>(light, std::string(kUSDLightParamShadowEnable) + "Authored")->getValue());
    {
        SCOPED_TRACE("distance authored");
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        EXPECT_TRUE(prim.HasAPI<PXR_NS::UsdLuxShadowAPI>());
        EXPECT_FLOAT_EQ(5.f, floatInput(prim, "inputs:shadow:distance"));
        for (const char* name : { "inputs:shadow:enable", "inputs:shadow:color", "inputs:shadow:falloff", "inputs:shadow:falloffGamma" }) {
            EXPECT_FALSE(isAuthored(prim, name)) << name;
        }
    }

    shadowEnable->setValue(false);
    {
        SCOPED_TRACE("enable authored");
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        bool enabled = true;
        EXPECT_TRUE(isAuthored(prim, "inputs:shadow:enable"));
        ASSERT_TRUE(PXR_NS::UsdLuxShadowAPI(prim).GetShadowEnableAttr().Get(&enabled));
        EXPECT_FALSE(enabled);
    }

    // A reset to default (not an edit that happens to equal it) turns the toggles off, and the API goes with them.
    shadowDistance->resetToDefaultValue(0);
    shadowEnable->resetToDefaultValue(0);
    EXPECT_FALSE(knobOf<KnobBool>(light, std::string(kUSDLightParamShadowDistance) + "Authored")->getValue());
    {
        SCOPED_TRACE("defaults restored");
        const PXR_NS::UsdPrim prim = composeLight(light, &stage);
        ASSERT_TRUE(prim.IsValid());
        EXPECT_FALSE(prim.HasAPI<PXR_NS::UsdLuxShadowAPI>());
    }
}
