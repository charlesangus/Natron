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

#include <pxr/usd/usdLux/lightAPI.h>
#include <pxr/usd/usdLux/meshLightAPI.h>
#include <pxr/usd/usdLux/shadowAPI.h>
#include <pxr/usd/usdLux/shapingAPI.h>
#include <pxr/usd/usdLux/tokens.h>
#include <pxr/usd/usdLux/volumeLightAPI.h>

#include "Global/Macros.h"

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
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDGeometryLight.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
const char* const kScene = R"(#usda 1.0
def Xform "World"
{
    def Mesh "Card"
    {
    }
    def Mesh "Floor"
    {
    }
    def Volume "Smoke"
    {
    }
    def Points "Dust"
    {
    }
    def Xform "Group"
    {
        def Mesh "Inner"
        {
        }
    }
}
def Scope "Lights"
{
    def LightFilter "Blocker"
    {
    }
}
)";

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
} // anonymous namespace

class USDGeometryLightTest
    : public BaseTest {
protected:
    virtual void TearDown() OVERRIDE
    {
        SceneQueryPool::instance().releaseIdle();

        BaseTest::TearDown();
    }

    // A USDGeometryLight over a USDRead of kScene, matching pattern; null after a gtest failure.
    NodePtr createLight(const std::string& pattern)
    {
        EXPECT_TRUE(_dir.isValid());
        const QString path = _dir.filePath(QString::fromUtf8("geometry-light.usda"));
        {
            QFile file(path);
            EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
            file.write(kScene);
        }
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDGEOMETRYLIGHT));
        EXPECT_TRUE(reader && light);
        if (!reader || !light) {
            return NodePtr();
        }
        KnobFilePtr file = knobOf<KnobFile>(reader, kUSDReadParamFile);
        EXPECT_TRUE(file != nullptr);
        if (!file) {
            return NodePtr();
        }
        file->setValue(path.toStdString());
        EXPECT_TRUE(light->connectInput(reader, 0));
        setPattern(light, pattern);

        return light;
    }

    static void setPattern(const NodePtr& light,
                           const std::string& pattern)
    {
        KnobStringPtr knob = knobOf<KnobString>(light, kUSDGeometryLightParamPrimPattern);

        ASSERT_TRUE(knob != nullptr);
        knob->setValue(pattern);
    }

    // The composed output of light; null after a failed check.
    static PXR_NS::UsdStageRefPtr compose(const NodePtr& light)
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  light->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        if (!stage) {
            ADD_FAILURE() << "no stage";
        }

        return stage;
    }

    static PXR_NS::UsdPrim primOf(const PXR_NS::UsdStageRefPtr& stage,
                                  const char* path)
    {
        return stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(path)) : PXR_NS::UsdPrim();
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
    static std::shared_ptr<KNOB> knobOf(const NodePtr& node,
                                        const std::string& name)
    {
        return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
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

    static bool boolInput(const PXR_NS::UsdPrim& prim,
                          const char* name)
    {
        const PXR_NS::UsdAttribute attr = prim.GetAttribute(PXR_NS::TfToken(name));
        bool value = false;

        EXPECT_TRUE(attr.HasAuthoredValue()) << name;
        EXPECT_TRUE(attr.Get(&value)) << name;

        return value;
    }

    static std::string stringOf(const PXR_NS::UsdPrim& prim,
                                const char* name)
    {
        const PXR_NS::UsdAttribute attr = prim.GetAttribute(PXR_NS::TfToken(name));
        std::string value;

        EXPECT_TRUE(attr && attr.HasAuthoredValue()) << name;
        if (attr) {
            EXPECT_TRUE(attr.Get(&value)) << name;
        }

        return value;
    }

    static bool isAuthored(const PXR_NS::UsdPrim& prim,
                           const char* name)
    {
        const PXR_NS::UsdAttribute attr = prim.GetAttribute(PXR_NS::TfToken(name));

        return attr && attr.HasAuthoredValue();
    }

    static PXR_NS::TfToken syncModeOf(const PXR_NS::UsdPrim& prim)
    {
        const PXR_NS::UsdAttribute attr = PXR_NS::UsdLuxLightAPI(prim).GetMaterialSyncModeAttr();
        PXR_NS::TfToken mode;

        EXPECT_TRUE(attr.HasAuthoredValue());
        EXPECT_TRUE(attr.Get(&mode));

        return mode;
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

    QTemporaryDir _dir;
};

TEST_F(USDGeometryLightTest, AMeshGetsMeshLightAPIWithEveryInput)
{
    NodePtr light = createLight("/World/Card");
    ASSERT_TRUE(bool(light));
    EXPECT_TRUE(light->getEffectInstance()->producesSceneData());
    EXPECT_EQ(1, light->getNInputs());
    KnobColorPtr color = knobOf<KnobColor>(light, kUSDLightParamColor);
    KnobDoublePtr intensity = knobOf<KnobDouble>(light, kUSDLightParamIntensity);
    KnobDoublePtr exposure = knobOf<KnobDouble>(light, kUSDLightParamExposure);
    KnobBoolPtr normalize = knobOf<KnobBool>(light, kUSDLightParamNormalize);
    KnobDoublePtr diffuse = knobOf<KnobDouble>(light, kUSDLightParamDiffuse);
    KnobDoublePtr specular = knobOf<KnobDouble>(light, kUSDLightParamSpecular);
    KnobBoolPtr enableColorTemperature = knobOf<KnobBool>(light, kUSDLightParamEnableColorTemperature);
    KnobDoublePtr colorTemperature = knobOf<KnobDouble>(light, kUSDLightParamColorTemperature);
    KnobStringPtr filters = knobOf<KnobString>(light, kUSDLightParamFilters);
    ASSERT_TRUE(color != nullptr);
    ASSERT_TRUE(intensity != nullptr);
    ASSERT_TRUE(exposure != nullptr);
    ASSERT_TRUE(normalize != nullptr);
    ASSERT_TRUE(diffuse != nullptr);
    ASSERT_TRUE(specular != nullptr);
    ASSERT_TRUE(enableColorTemperature != nullptr);
    ASSERT_TRUE(colorTemperature != nullptr);
    ASSERT_TRUE(filters != nullptr);
    EXPECT_TRUE(normalize->getValue());
    color->setValue(0.25, ViewSpec::all(), 0);
    color->setValue(0.5, ViewSpec::all(), 1);
    color->setValue(2., ViewSpec::all(), 2);
    intensity->setValue(3.);
    exposure->setValue(1.5);
    normalize->setValue(false);
    diffuse->setValue(0.75);
    specular->setValue(0.5);
    enableColorTemperature->setValue(true);
    colorTemperature->setValue(3200.);
    filters->setValue("/Lights/Blocker");

    const PXR_NS::UsdStageRefPtr stage = compose(light);
    const PXR_NS::UsdPrim prim = primOf(stage, "/World/Card");
    ASSERT_TRUE(prim.IsValid());
    EXPECT_EQ(std::string("Mesh"), prim.GetTypeName().GetString());
    EXPECT_TRUE(prim.HasAPI<PXR_NS::UsdLuxMeshLightAPI>());
    EXPECT_TRUE(prim.HasAPI<PXR_NS::UsdLuxLightAPI>());
    EXPECT_FALSE(prim.HasAPI<PXR_NS::UsdLuxVolumeLightAPI>());
    EXPECT_EQ(PXR_NS::UsdLuxTokens->materialGlowTintsLight, syncModeOf(prim));
    PXR_NS::GfVec3f authoredColor;
    ASSERT_TRUE(PXR_NS::UsdLuxLightAPI(prim).GetColorAttr().Get(&authoredColor));
    EXPECT_FLOAT_EQ(0.25f, authoredColor[0]);
    EXPECT_FLOAT_EQ(0.5f, authoredColor[1]);
    EXPECT_FLOAT_EQ(2.f, authoredColor[2]);
    EXPECT_FLOAT_EQ(3.f, floatInput(prim, "inputs:intensity"));
    EXPECT_FLOAT_EQ(1.5f, floatInput(prim, "inputs:exposure"));
    EXPECT_FALSE(boolInput(prim, "inputs:normalize"));
    EXPECT_FLOAT_EQ(0.75f, floatInput(prim, "inputs:diffuse"));
    EXPECT_FLOAT_EQ(0.5f, floatInput(prim, "inputs:specular"));
    EXPECT_TRUE(boolInput(prim, "inputs:enableColorTemperature"));
    EXPECT_FLOAT_EQ(3200.f, floatInput(prim, "inputs:colorTemperature"));
    PXR_NS::SdfPathVector targets;
    ASSERT_TRUE(PXR_NS::UsdLuxLightAPI(prim).GetFiltersRel().GetTargets(&targets));
    EXPECT_EQ(PXR_NS::SdfPathVector({ PXR_NS::SdfPath("/Lights/Blocker") }), targets);

    const PXR_NS::UsdPrim floor = primOf(stage, "/World/Floor");
    ASSERT_TRUE(floor.IsValid());
    EXPECT_FALSE(floor.HasAPI<PXR_NS::UsdLuxLightAPI>());
}

TEST_F(USDGeometryLightTest, AVolumeGetsVolumeLightAPI)
{
    NodePtr light = createLight("/World/Smoke");
    ASSERT_TRUE(bool(light));
    KnobDoublePtr intensity = knobOf<KnobDouble>(light, kUSDLightParamIntensity);
    ASSERT_TRUE(intensity != nullptr);
    intensity->setValue(2.);

    const PXR_NS::UsdStageRefPtr stage = compose(light);
    const PXR_NS::UsdPrim prim = primOf(stage, "/World/Smoke");
    ASSERT_TRUE(prim.IsValid());
    EXPECT_TRUE(prim.HasAPI<PXR_NS::UsdLuxVolumeLightAPI>());
    EXPECT_TRUE(prim.HasAPI<PXR_NS::UsdLuxLightAPI>());
    EXPECT_FALSE(prim.HasAPI<PXR_NS::UsdLuxMeshLightAPI>());
    EXPECT_EQ(PXR_NS::UsdLuxTokens->materialGlowTintsLight, syncModeOf(prim));
    EXPECT_FLOAT_EQ(2.f, floatInput(prim, "inputs:intensity"));
    EXPECT_TRUE(boolInput(prim, "inputs:normalize"));
}

TEST_F(USDGeometryLightTest, EachMaterialSyncModeIsAuthored)
{
    NodePtr light = createLight("/World/Card /World/Smoke");
    ASSERT_TRUE(bool(light));
    KnobChoicePtr mode = knobOf<KnobChoice>(light, kUSDGeometryLightParamMaterialSyncMode);
    ASSERT_TRUE(mode != nullptr);
    EXPECT_EQ(0, mode->getValue());
    EXPECT_EQ(std::string("Material Sync Mode"), mode->getLabel());

    for (const PXR_NS::TfToken& token : { PXR_NS::UsdLuxTokens->materialGlowTintsLight, PXR_NS::UsdLuxTokens->independent, PXR_NS::UsdLuxTokens->noMaterialResponse }) {
        SCOPED_TRACE(token.GetString());
        mode->setValueFromID(token.GetString(), 0);
        const PXR_NS::UsdStageRefPtr stage = compose(light);
        for (const char* path : { "/World/Card", "/World/Smoke" }) {
            const PXR_NS::UsdPrim prim = primOf(stage, path);
            ASSERT_TRUE(prim.IsValid()) << path;
            EXPECT_EQ(token, syncModeOf(prim)) << path;
            const PXR_NS::UsdAttribute attr = PXR_NS::UsdLuxLightAPI(prim).GetMaterialSyncModeAttr();
            EXPECT_EQ(PXR_NS::SdfVariabilityUniform, attr.GetVariability()) << path;
            EXPECT_EQ(0u, attr.GetNumTimeSamples()) << path;
        }
    }
}

TEST_F(USDGeometryLightTest, AnimatedIntensityAuthorsTimeSamples)
{
    NodePtr light = createLight("/World/Card");
    ASSERT_TRUE(bool(light));
    KnobDoublePtr intensity = knobOf<KnobDouble>(light, kUSDLightParamIntensity);
    ASSERT_TRUE(intensity != nullptr);
    setFrameRange(1, 10);
    intensity->setValueAtTime(1., 1., ViewSpec::all(), 0);
    intensity->setValueAtTime(10., 4., ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr stage = compose(light);
    const PXR_NS::UsdPrim prim = primOf(stage, "/World/Card");
    ASSERT_TRUE(prim.IsValid());
    std::vector<double> times;
    ASSERT_TRUE(prim.GetAttribute(PXR_NS::TfToken("inputs:intensity")).GetTimeSamples(&times));
    EXPECT_GT(times.size(), (std::size_t)1);
    EXPECT_FLOAT_EQ(1.f, floatInput(prim, "inputs:intensity", PXR_NS::UsdTimeCode(1.)));
    EXPECT_FLOAT_EQ(4.f, floatInput(prim, "inputs:intensity", PXR_NS::UsdTimeCode(10.)));
}

TEST_F(USDGeometryLightTest, ShapingIsAuthoredOnlyWhileEnabled)
{
    NodePtr light = createLight("/World/Card");
    ASSERT_TRUE(bool(light));
    KnobBoolPtr enable = knobOf<KnobBool>(light, kUSDLightParamEnableShaping);
    KnobDoublePtr coneAngle = knobOf<KnobDouble>(light, kUSDLightParamShapingConeAngle);
    ASSERT_TRUE(enable != nullptr);
    ASSERT_TRUE(coneAngle != nullptr);
    EXPECT_FALSE(enable->getValue());
    coneAngle->setValue(30.);
    {
        SCOPED_TRACE("disabled");
        const PXR_NS::UsdStageRefPtr stage = compose(light);
        const PXR_NS::UsdPrim prim = primOf(stage, "/World/Card");
        ASSERT_TRUE(prim.IsValid());
        EXPECT_FALSE(prim.HasAPI<PXR_NS::UsdLuxShapingAPI>());
        EXPECT_FALSE(isAuthored(prim, "inputs:shaping:cone:angle"));
    }
    enable->setValue(true);
    {
        SCOPED_TRACE("enabled");
        const PXR_NS::UsdStageRefPtr stage = compose(light);
        const PXR_NS::UsdPrim prim = primOf(stage, "/World/Card");
        ASSERT_TRUE(prim.IsValid());
        EXPECT_TRUE(prim.HasAPI<PXR_NS::UsdLuxShapingAPI>());
        EXPECT_FLOAT_EQ(30.f, floatInput(prim, "inputs:shaping:cone:angle"));
    }
}

TEST_F(USDGeometryLightTest, ShadowInputsAreAuthoredOnlyOnceTheirToggleIsOn)
{
    NodePtr light = createLight("/World/Card");
    ASSERT_TRUE(bool(light));
    KnobDoublePtr shadowDistance = knobOf<KnobDouble>(light, kUSDLightParamShadowDistance);
    ASSERT_TRUE(shadowDistance != nullptr);
    {
        SCOPED_TRACE("none authored");
        const PXR_NS::UsdStageRefPtr stage = compose(light);
        const PXR_NS::UsdPrim prim = primOf(stage, "/World/Card");
        ASSERT_TRUE(prim.IsValid());
        EXPECT_FALSE(prim.HasAPI<PXR_NS::UsdLuxShadowAPI>());
    }
    shadowDistance->setValue(5.);
    {
        SCOPED_TRACE("distance authored");
        const PXR_NS::UsdStageRefPtr stage = compose(light);
        const PXR_NS::UsdPrim prim = primOf(stage, "/World/Card");
        ASSERT_TRUE(prim.IsValid());
        EXPECT_TRUE(prim.HasAPI<PXR_NS::UsdLuxShadowAPI>());
        EXPECT_FLOAT_EQ(5.f, floatInput(prim, "inputs:shadow:distance"));
        for (const char* name : { "inputs:shadow:enable", "inputs:shadow:color", "inputs:shadow:falloff", "inputs:shadow:falloffGamma" }) {
            EXPECT_FALSE(isAuthored(prim, name)) << name;
        }
    }
}

TEST_F(USDGeometryLightTest, ABlankPatternOrAnEmptyInputPassesTheSceneThroughSilently)
{
    NodePtr light = createLight("");
    ASSERT_TRUE(bool(light));
    {
        SCOPED_TRACE("blank pattern");
        const PXR_NS::UsdStageRefPtr stage = compose(light);
        for (const char* path : { "/World/Card", "/World/Smoke" }) {
            const PXR_NS::UsdPrim prim = primOf(stage, path);
            ASSERT_TRUE(prim.IsValid()) << path;
            EXPECT_FALSE(prim.HasAPI<PXR_NS::UsdLuxLightAPI>()) << path;
        }
        EXPECT_FALSE(light->hasPersistentMessage()) << warningOf(light);
    }

    NodePtr unconnected = createNode(QString::fromUtf8(PLUGINID_NATRON_USDGEOMETRYLIGHT));
    ASSERT_TRUE(bool(unconnected));
    setPattern(unconnected, "/World/Card");
    {
        SCOPED_TRACE("empty input");
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  unconnected->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
        EXPECT_TRUE(payload.isEmpty());
        EXPECT_FALSE(unconnected->hasPersistentMessage()) << warningOf(unconnected);
    }
}

TEST_F(USDGeometryLightTest, EveryKnobIsOnItsTabAndInItsGroupInOrder)
{
    NodePtr light = createNode(QString::fromUtf8(PLUGINID_NATRON_USDGEOMETRYLIGHT));
    ASSERT_TRUE(bool(light));

    struct PageSpec {
        const char* name;
        // Empty for the Controls page, found through the pattern it holds.
        std::vector<std::string> children;
        std::vector<GroupSpec> groups;
    };
    const std::vector<PageSpec> pages = {
        { "",
          { kUSDGeometryLightParamPrimPattern, kUSDGeometryLightParamMaterialSyncMode, kUSDLightParamColor, kUSDLightParamIntensity, kUSDLightParamExposure,
            kUSDLightParamNormalize, kUSDLightParamLightGroup, kUSDLightGroupColorTemperature, kUSDLightGroupContribution },
          { { kUSDLightGroupColorTemperature, "Color Temperature", true, { kUSDLightParamEnableColorTemperature, kUSDLightParamColorTemperature } },
            { kUSDLightGroupContribution, "Contribution", false, { kUSDLightParamDiffuse, kUSDLightParamSpecular } } } },
        { kUSDLightPageShapingAndShadow,
          { kUSDLightParamFilters, kUSDLightParamShapingGroup, kUSDLightParamShadowGroup },
          { { kUSDLightParamShapingGroup, "Shaping", true, { kUSDLightParamEnableShaping, kUSDLightParamShapingConeAngle, kUSDLightParamShapingConeSoftness, kUSDLightParamShapingFocus, kUSDLightParamShapingFocusTint, kUSDLightParamShapingIESFile, kUSDLightParamShapingIESAngleScale, kUSDLightParamShapingIESNormalize } },
            { kUSDLightParamShadowGroup, "Shadow", true, { kUSDLightParamShadowEnable "Authored", kUSDLightParamShadowEnable, kUSDLightParamShadowColor "Authored", kUSDLightParamShadowColor, kUSDLightParamShadowDistance "Authored", kUSDLightParamShadowDistance, kUSDLightParamShadowFalloff "Authored", kUSDLightParamShadowFalloff, kUSDLightParamShadowFalloffGamma "Authored", kUSDLightParamShadowFalloffGamma } } } },
    };
    for (const PageSpec& spec : pages) {
        KnobIPtr page = std::string(spec.name).empty() ? light->getKnobByName(kUSDGeometryLightParamPrimPattern)->getParentKnob() : light->getKnobByName(spec.name);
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
    for (const char* name : { kUSDLightParamCaustics, kUSDLightParamVisibleInRender, kSceneParamPrimPath }) {
        EXPECT_FALSE(bool(light->getKnobByName(name))) << name;
    }
}

TEST_F(USDGeometryLightTest, ALightGroupAuthorsEachRenderersAttributeAndTheCyclesPrimvarOnEveryMatch)
{
    NodePtr light = createLight("/World/Card /World/Smoke");
    ASSERT_TRUE(bool(light));
    KnobStringPtr group = knobOf<KnobString>(light, kUSDLightParamLightGroup);
    ASSERT_TRUE(group != nullptr);
    group->setValue("pan\nel");

    const PXR_NS::UsdStageRefPtr stage = compose(light);
    for (const char* path : { "/World/Card", "/World/Smoke" }) {
        SCOPED_TRACE(path);
        const PXR_NS::UsdPrim prim = primOf(stage, path);
        ASSERT_TRUE(prim.IsValid());
        for (const char* name : { kUSDLightGroupAttribute, kUSDLightCyclesGroupAttribute, kUSDLightMoonRayGroupAttribute }) {
            EXPECT_EQ(std::string("panel"), stringOf(prim, name)) << name;
        }
        const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(PXR_NS::TfToken(kUSDLightCyclesGeometryGroupPrimvar));
        ASSERT_TRUE(primvar.IsDefined());
        EXPECT_EQ(PXR_NS::UsdGeomTokens->constant, primvar.GetInterpolation());
        EXPECT_EQ(PXR_NS::SdfValueTypeNames->String, primvar.GetTypeName());
        EXPECT_EQ(std::string("panel"), stringOf(prim, kUSDLightCyclesGeometryGroupPrimvar));
    }
}

TEST_F(USDGeometryLightTest, AnEmptyLightGroupAuthorsNothing)
{
    NodePtr light = createLight("/World/Card");
    ASSERT_TRUE(bool(light));

    const PXR_NS::UsdStageRefPtr stage = compose(light);
    const PXR_NS::UsdPrim prim = primOf(stage, "/World/Card");
    ASSERT_TRUE(prim.IsValid());
    EXPECT_TRUE(prim.HasAPI<PXR_NS::UsdLuxMeshLightAPI>());
    for (const char* name : { kUSDLightGroupAttribute, kUSDLightCyclesGroupAttribute, kUSDLightMoonRayGroupAttribute, kUSDLightCyclesGeometryGroupPrimvar }) {
        EXPECT_FALSE(isAuthored(prim, name)) << name;
    }
}

TEST_F(USDGeometryLightTest, APatternMatchingNothingAuthorsNothingWithAWarning)
{
    NodePtr light = createLight("/World/NoSuchPrim");
    ASSERT_TRUE(bool(light));

    const PXR_NS::UsdStageRefPtr stage = compose(light);
    const PXR_NS::UsdPrim prim = primOf(stage, "/World/Card");
    ASSERT_TRUE(prim.IsValid());
    EXPECT_FALSE(prim.HasAPI<PXR_NS::UsdLuxLightAPI>());
    const std::string warning = warningOf(light);
    EXPECT_NE(std::string::npos, warning.find("nothing is authored")) << warning;
    EXPECT_EQ(std::string::npos, warning.find("Renderers that ignore")) << warning;
}

TEST_F(USDGeometryLightTest, OnlyMeshesAndVolumesBecomeLightsAndOtherMatchesAreWarnedAbout)
{
    NodePtr light = createLight("/World/Card /World/Group /World/Dust");
    ASSERT_TRUE(bool(light));

    const PXR_NS::UsdStageRefPtr stage = compose(light);
    const PXR_NS::UsdPrim card = primOf(stage, "/World/Card");
    ASSERT_TRUE(card.IsValid());
    EXPECT_TRUE(card.HasAPI<PXR_NS::UsdLuxMeshLightAPI>());
    for (const char* path : { "/World/Group", "/World/Group/Inner", "/World/Dust" }) {
        const PXR_NS::UsdPrim prim = primOf(stage, path);
        ASSERT_TRUE(prim.IsValid()) << path;
        EXPECT_FALSE(prim.HasAPI<PXR_NS::UsdLuxLightAPI>()) << path;
        EXPECT_FALSE(isAuthored(prim, "light:materialSyncMode")) << path;
    }
    const std::string warning = warningOf(light);
    EXPECT_NE(std::string::npos, warning.find("Prim Pattern matches 2 prim(s) that are neither a mesh nor a volume, so nothing is authored on them: "
                                              "/World/Dust, /World/Group."))
        << warning;
    EXPECT_EQ(std::string::npos, warning.find("/World/Card")) << warning;
}

TEST_F(USDGeometryLightTest, TheWarningNamesTheRenderersIgnoringMeshOrVolumeLights)
{
    struct Case {
        const char* pattern;
        bool (*honours)(const std::string& id);
        const char* what;
    };
    const Case cases[] = {
        { "/World/Card", &RenderDelegates::honoursMeshLights, "mesh lights" },
        { "/World/Smoke", &RenderDelegates::honoursVolumeLights, "volume lights" },
    };
    for (const Case& c : cases) {
        SCOPED_TRACE(c.pattern);
        NodePtr light = createLight(c.pattern);
        ASSERT_TRUE(bool(light));
        (void)compose(light);
        const std::string warning = warningOf(light);
        const std::vector<std::string> ignoring = RenderDelegates::bundledWithout(c.honours);
        const std::string expected = RenderDelegates::describeIgnoring(c.honours, c.what);
        EXPECT_EQ(expected, warning);
        EXPECT_EQ(ignoring.empty(), expected.empty());
        for (const std::string& name : ignoring) {
            EXPECT_NE(std::string::npos, warning.find(name)) << name << ": " << warning;
        }
        if (!ignoring.empty()) {
            EXPECT_NE(std::string::npos, warning.find(std::string("Renderers that ignore ") + c.what + ": ")) << warning;
        }
    }
}

TEST_F(USDGeometryLightTest, AMeshAndAVolumeGetALineEachWhenDifferentRenderersIgnoreThem)
{
    NodePtr light = createLight("/World/Card /World/Smoke");
    ASSERT_TRUE(bool(light));
    (void)compose(light);
    EXPECT_EQ(std::string("Renderers that ignore mesh lights: Storm, Natron Utility. The lights are authored all the same, "
                          "but these renderers cast no light from the geometry.\n"
                          "Renderers that ignore volume lights: Storm, Natron Utility, MoonRay. The lights are authored all the same, "
                          "but these renderers cast no light from the geometry."),
              warningOf(light));
}

TEST_F(USDGeometryLightTest, TheWrongTypeWarningClearsOnceThePatternIsFixed)
{
    NodePtr light = createLight("/World/Dust");
    ASSERT_TRUE(bool(light));
    (void)compose(light);
    std::string warning = warningOf(light);
    EXPECT_NE(std::string::npos, warning.find("neither a mesh nor a volume")) << warning;
    EXPECT_EQ(std::string::npos, warning.find("Renderers that ignore")) << warning;

    setPattern(light, "/World/Card");
    (void)compose(light);
    warning = warningOf(light);
    EXPECT_EQ(std::string::npos, warning.find("neither a mesh nor a volume")) << warning;
    EXPECT_EQ(RenderDelegates::describeIgnoring(&RenderDelegates::honoursMeshLights, "mesh lights"), warning);
}
