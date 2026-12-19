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

#include <set>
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
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRenderGeometrySettings.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
// Ground binds Floor for full rendering only and stronger than descendants; Child binds nothing.
const char* const kUpstreamAsset = R"(#usda 1.0
def Xform "World"
{
    def Mesh "Ground" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding:full = </Looks/Floor> (
            bindMaterialAs = "strongerThanDescendants"
        )
    }

    def Xform "Group"
    {
        def Mesh "Child"
        {
        }

        def Sphere "Ball"
        {
        }
    }
}

def Scope "Looks"
{
    def Material "Floor"
    {
        token outputs:surface.connect = </Looks/Floor/surface.outputs:surface>

        def Shader "surface"
        {
            uniform token info:id = "UsdPreviewSurface"
            token outputs:surface
        }
    }
}
)";

enum class Kind {
    Bool,
    Int,
    Float,
    Enum,
};

struct ExpectedPrimvar {
    std::string name;
    // Bool, Int or Float, as authored.
    Kind type;
};

struct ExpectedSetting {
    std::string scriptName;
    Kind kind;
    double defaultValue;
    std::vector<ExpectedPrimvar> primvars;
};

const std::vector<ExpectedSetting>&
expectedSettings()
{
    static const std::vector<ExpectedSetting> settings = {
        { "camera", Kind::Bool, 1., { { "cycles:object:visibility:camera", Kind::Bool }, { "moonray:visible_in_camera", Kind::Bool } } },
        { "shadow", Kind::Bool, 1., { { "cycles:object:visibility:shadow", Kind::Bool }, { "moonray:visible_shadow", Kind::Bool } } },
        { "diffuse", Kind::Bool, 1., { { "cycles:object:visibility:diffuse", Kind::Bool }, { "moonray:visible_diffuse_reflection", Kind::Bool }, { "moonray:visible_diffuse_transmission", Kind::Bool } } },
        { "glossy", Kind::Bool, 1., { { "cycles:object:visibility:glossy", Kind::Bool }, { "moonray:visible_glossy_reflection", Kind::Bool }, { "moonray:visible_mirror_reflection", Kind::Bool } } },
        { "transmission", Kind::Bool, 1., { { "cycles:object:visibility:transmission", Kind::Bool }, { "moonray:visible_glossy_transmission", Kind::Bool }, { "moonray:visible_mirror_transmission", Kind::Bool } } },
        { "volumeScatter", Kind::Bool, 1., { { "cycles:object:visibility:scatter", Kind::Bool }, { "moonray:visible_volume", Kind::Bool } } },
        { "holdout", Kind::Bool, 0., { { "cycles:object:use_holdout", Kind::Bool } } },
        { "shadowCatcher", Kind::Bool, 0., { { "cycles:object:is_shadow_catcher", Kind::Bool } } },
        { "motionBlur", Kind::Bool, 1., { { "cycles:geometry:use_motion_blur", Kind::Bool }, { "moonray:motion_blur_type", Kind::Int } } },
        { "dicingRate", Kind::Float, 1., { { "cycles:dicing_rate", Kind::Float } } },
        { "maxSubdivisionLevel", Kind::Int, 12., { { "cycles:max_level", Kind::Int } } },
        { "meshResolution", Kind::Float, 2., { { "moonray:mesh_resolution", Kind::Float } } },
        { "adaptiveError", Kind::Float, 0., { { "moonray:adaptive_error", Kind::Float } } },
        { "shadowTerminatorShadingOffset", Kind::Float, 0., { { "cycles:object:shadow_terminator_shading_offset", Kind::Float } } },
        { "shadowTerminatorGeometryOffset", Kind::Float, 0.1, { { "cycles:object:shadow_terminator_geometry_offset", Kind::Float } } },
        { "causticsCaster", Kind::Bool, 0., { { "cycles:object:is_caustics_caster", Kind::Bool } } },
        { "causticsReceiver", Kind::Bool, 0., { { "cycles:object:is_caustics_receiver", Kind::Bool } } },
        { "doubleSided", Kind::Enum, 0., { { "moonray:side_type", Kind::Int } } },
    };

    return settings;
}

template <typename KNOB>
std::shared_ptr<KNOB>
getKnob(const NodePtr& node,
        const std::string& name)
{
    return std::dynamic_pointer_cast<KNOB>(node->getKnobByName(name));
}

// The words of a camelCase name, capitalised; an acronym stays whole.
std::string
readableScriptName(const std::string& scriptName)
{
    std::string ret;

    for (std::size_t i = 0; i < scriptName.size(); ++i) {
        const char c = scriptName[i];
        const bool upper = (c >= 'A') && (c <= 'Z');
        if (upper && (i > 0)) {
            const char previous = scriptName[i - 1];
            const bool previousLower = (previous >= 'a') && (previous <= 'z');
            const bool previousUpper = (previous >= 'A') && (previous <= 'Z');
            const bool nextLower = (i + 1 < scriptName.size()) && (scriptName[i + 1] >= 'a') && (scriptName[i + 1] <= 'z');
            if (previousLower || (previousUpper && nextLower)) {
                ret += ' ';
            }
        }
        ret += ((i == 0) && (c >= 'a') && (c <= 'z')) ? (char)(c - 'a' + 'A') : c;
    }

    return ret;
}

// The value setNonDefault() gives a knob, as the number a primvar of type carries.
double
nonDefaultOf(const ExpectedSetting& setting)
{
    switch (setting.kind) {
    case Kind::Bool:
        return (setting.defaultValue == 0.) ? 1. : 0.;
    case Kind::Int:
        return setting.defaultValue - 7.;
    case Kind::Float:
        return setting.defaultValue + 0.5;
    case Kind::Enum:
        return 1.;
    }

    return 0.;
}

// What the primvar holds for a setting at its non-default value.
double
expectedPrimvarValue(const ExpectedSetting& setting,
                     const ExpectedPrimvar& primvar)
{
    const double value = nonDefaultOf(setting);
    if (primvar.name == "moonray:motion_blur_type") {
        return (value != 0.) ? -1. : 0.;
    }

    return value;
}

std::set<std::string>
authoredPrimvarNames(const PXR_NS::UsdPrim& prim)
{
    std::set<std::string> names;
    for (const PXR_NS::UsdGeomPrimvar& primvar : PXR_NS::UsdGeomPrimvarsAPI(prim).GetAuthoredPrimvars()) {
        names.insert(primvar.GetPrimvarName().GetString());
    }

    return names;
}

PXR_NS::SdfPath
boundMaterial(const PXR_NS::UsdStageRefPtr& stage,
              const char* path)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
    if (!prim) {
        return PXR_NS::SdfPath();
    }
    const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(PXR_NS::UsdShadeTokens->full);

    return material ? material.GetPath() : PXR_NS::SdfPath();
}

bool
holdoutConfig(const PXR_NS::UsdStageRefPtr& stage,
              const PXR_NS::SdfPath& path)
{
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
    const PXR_NS::UsdAttribute config = prim ? prim.GetAttribute(PXR_NS::TfToken(kUSDRenderGeometrySettingsHoldoutConfig)) : PXR_NS::UsdAttribute();
    bool value = false;

    return config && config.Get(&value) && value;
}
} // anonymous namespace

class USDRenderGeometrySettingsTest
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

    // A USDRenderGeometrySettings over the upstream asset, on the prims pattern selects; null after a gtest failure.
    NodePtr createSettings(const std::string& pattern)
    {
        const QString path = _dir.filePath(QString::fromUtf8("upstream.usda"));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(kUpstreamAsset);
        file.close();

        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(reader != nullptr);
        KnobFile* fileKnob = reader ? dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get()) : NULL;
        EXPECT_TRUE(fileKnob != NULL);
        if (!fileKnob) {
            return NodePtr();
        }
        fileKnob->setValue(path.toStdString());

        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERGEOMETRYSETTINGS));
        EXPECT_TRUE(node != nullptr);
        if (!node) {
            return NodePtr();
        }
        EXPECT_TRUE(node->connectInput(reader, 0));
        KnobStringPtr knob = getKnob<KnobString>(node, kUSDRenderGeometrySettingsParamPrimPattern);
        EXPECT_TRUE(knob != nullptr);
        if (!knob) {
            return NodePtr();
        }
        knob->setValue(pattern);

        return node;
    }

    // The toggle is set after the value, because editing a value turns its toggle on.
    static void setAuthored(const NodePtr& node,
                            const std::string& scriptName,
                            bool authored)
    {
        KnobBoolPtr knob = getKnob<KnobBool>(node, scriptName + "Authored");
        ASSERT_TRUE(knob != nullptr) << scriptName;
        knob->setValue(authored);
    }

    static void setNonDefault(const NodePtr& node,
                              const ExpectedSetting& setting)
    {
        const double value = nonDefaultOf(setting);
        switch (setting.kind) {
        case Kind::Bool: {
            KnobBoolPtr knob = getKnob<KnobBool>(node, setting.scriptName);
            ASSERT_TRUE(knob != nullptr) << setting.scriptName;
            knob->setValue(value != 0.);
            break;
        }
        case Kind::Int: {
            KnobIntPtr knob = getKnob<KnobInt>(node, setting.scriptName);
            ASSERT_TRUE(knob != nullptr) << setting.scriptName;
            knob->setValue((int)value);
            break;
        }
        case Kind::Float: {
            KnobDoublePtr knob = getKnob<KnobDouble>(node, setting.scriptName);
            ASSERT_TRUE(knob != nullptr) << setting.scriptName;
            knob->setValue(value);
            break;
        }
        case Kind::Enum: {
            KnobChoicePtr knob = getKnob<KnobChoice>(node, setting.scriptName);
            ASSERT_TRUE(knob != nullptr) << setting.scriptName;
            knob->setValue((int)value);
            break;
        }
        }
    }

    static void expectPrimvar(const PXR_NS::UsdPrim& prim,
                              const ExpectedSetting& setting,
                              const ExpectedPrimvar& expected)
    {
        SCOPED_TRACE(expected.name);
        const PXR_NS::UsdGeomPrimvar primvar = PXR_NS::UsdGeomPrimvarsAPI(prim).GetPrimvar(PXR_NS::TfToken(expected.name));
        ASSERT_TRUE(primvar.HasAuthoredValue());
        EXPECT_EQ("primvars:" + expected.name, primvar.GetAttr().GetName().GetString());
        EXPECT_EQ(PXR_NS::UsdGeomTokens->constant, primvar.GetInterpolation());
        const double value = expectedPrimvarValue(setting, expected);
        switch (expected.type) {
        case Kind::Bool: {
            bool got = value == 0.;
            EXPECT_EQ(PXR_NS::SdfValueTypeNames->Bool, primvar.GetTypeName());
            ASSERT_TRUE(primvar.Get(&got));
            EXPECT_EQ(value != 0., got);
            break;
        }
        case Kind::Int:
        case Kind::Enum: {
            int got = 1000;
            EXPECT_EQ(PXR_NS::SdfValueTypeNames->Int, primvar.GetTypeName());
            ASSERT_TRUE(primvar.Get(&got));
            EXPECT_EQ((int)value, got);
            break;
        }
        case Kind::Float: {
            float got = -1000.f;
            EXPECT_EQ(PXR_NS::SdfValueTypeNames->Float, primvar.GetTypeName());
            ASSERT_TRUE(primvar.Get(&got));
            EXPECT_NEAR(value, got, 1e-6);
            break;
        }
        }
    }

    QTemporaryDir _dir;
};

TEST_F(USDRenderGeometrySettingsTest, EverySettingHasAReadableLabelAndAnAuthoredToggleOff)
{
    NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERGEOMETRYSETTINGS));
    ASSERT_TRUE(node != nullptr);

    for (const ExpectedSetting& setting : expectedSettings()) {
        SCOPED_TRACE(setting.scriptName);
        KnobIPtr value = node->getKnobByName(setting.scriptName);
        ASSERT_TRUE(value != nullptr);
        EXPECT_EQ(readableScriptName(setting.scriptName), value->getLabel());
        KnobBoolPtr authored = getKnob<KnobBool>(node, setting.scriptName + "Authored");
        ASSERT_TRUE(authored != nullptr);
        EXPECT_FALSE(authored->getValue());
        switch (setting.kind) {
        case Kind::Bool: {
            KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(value);
            ASSERT_TRUE(knob != nullptr);
            EXPECT_EQ(setting.defaultValue != 0., knob->getValue());
            break;
        }
        case Kind::Int: {
            KnobIntPtr knob = std::dynamic_pointer_cast<KnobInt>(value);
            ASSERT_TRUE(knob != nullptr);
            EXPECT_EQ((int)setting.defaultValue, knob->getValue());
            break;
        }
        case Kind::Float: {
            KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(value);
            ASSERT_TRUE(knob != nullptr);
            EXPECT_DOUBLE_EQ(setting.defaultValue, knob->getValue());
            break;
        }
        case Kind::Enum: {
            KnobChoicePtr knob = std::dynamic_pointer_cast<KnobChoice>(value);
            ASSERT_TRUE(knob != nullptr);
            EXPECT_EQ((int)setting.defaultValue, knob->getValue());
            EXPECT_EQ(3, knob->getNumEntries());
            break;
        }
        }
    }
}

TEST_F(USDRenderGeometrySettingsTest, EachAuthoredToggleWritesExactlyItsPrimvars)
{
    NodePtr node = createSettings("/World/Group/Child");
    ASSERT_TRUE(node != nullptr);

    for (const ExpectedSetting& setting : expectedSettings()) {
        SCOPED_TRACE(setting.scriptName);
        setNonDefault(node, setting);
        for (const ExpectedSetting& other : expectedSettings()) {
            setAuthored(node, other.scriptName, other.scriptName == setting.scriptName);
        }

        ScenePayload payload;
        ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
        ASSERT_TRUE(stage != nullptr);
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Group/Child"));
        ASSERT_TRUE(prim.IsValid());

        std::set<std::string> expectedNames;
        for (const ExpectedPrimvar& primvar : setting.primvars) {
            expectedNames.insert(primvar.name);
            expectPrimvar(prim, setting, primvar);
        }
        EXPECT_EQ(expectedNames, authoredPrimvarNames(prim));
    }
}

TEST_F(USDRenderGeometrySettingsTest, TogglesOffWriteNothing)
{
    NodePtr node = createSettings("/World");
    ASSERT_TRUE(node != nullptr);
    for (const ExpectedSetting& setting : expectedSettings()) {
        setNonDefault(node, setting);
        setAuthored(node, setting.scriptName, false);
    }

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        EXPECT_TRUE(authoredPrimvarNames(prim).empty()) << prim.GetPath().GetString();
    }
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath(kUSDRenderGeometrySettingsHoldoutScope)).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Looks/Floor_holdout")).IsValid());
    EXPECT_EQ(PXR_NS::SdfPath("/Looks/Floor"), boundMaterial(stage, "/World/Ground"));
}

TEST_F(USDRenderGeometrySettingsTest, ThePatternSelectsPrimsWhoseDescendantsInherit)
{
    NodePtr node = createSettings("/World/Group");
    ASSERT_TRUE(node != nullptr);
    KnobBoolPtr camera = getKnob<KnobBool>(node, "camera");
    ASSERT_TRUE(camera != nullptr);
    camera->setValue(false);
    setAuthored(node, "camera", true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::TfToken name("cycles:object:visibility:camera");
    for (const char* path : { "/World/Group/Child", "/World/Group/Ball" }) {
        SCOPED_TRACE(path);
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
        ASSERT_TRUE(prim.IsValid());
        EXPECT_TRUE(authoredPrimvarNames(prim).empty());
        const PXR_NS::UsdGeomPrimvar inherited = PXR_NS::UsdGeomPrimvarsAPI(prim).FindPrimvarWithInheritance(name);
        ASSERT_TRUE(inherited.HasAuthoredValue());
        bool value = true;
        ASSERT_TRUE(inherited.Get(&value));
        EXPECT_FALSE(value);
    }
    const PXR_NS::UsdPrim ground = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Ground"));
    ASSERT_TRUE(ground.IsValid());
    EXPECT_FALSE(PXR_NS::UsdGeomPrimvarsAPI(ground).FindPrimvarWithInheritance(name).HasAuthoredValue());
}

TEST_F(USDRenderGeometrySettingsTest, APatternMatchingOnlyAMaterialChangesNothing)
{
    NodePtr node = createSettings("/Looks/Floor");
    ASSERT_TRUE(node != nullptr);
    setAuthored(node, "camera", true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::UsdPrim floor = stage->GetPrimAtPath(PXR_NS::SdfPath("/Looks/Floor"));
    ASSERT_TRUE(floor.IsValid());
    EXPECT_TRUE(authoredPrimvarNames(floor).empty());

    QString message;
    int type = 0;
    node->getPersistentMessage(&message, &type, false);
    EXPECT_EQ((int)eMessageTypeWarning, type);
}

TEST_F(USDRenderGeometrySettingsTest, HoldoutBindsHoldoutVariantsKeepingPurposeAndStrength)
{
    NodePtr node = createSettings("/World");
    ASSERT_TRUE(node != nullptr);
    KnobBoolPtr holdout = getKnob<KnobBool>(node, kUSDRenderGeometrySettingsParamHoldout);
    ASSERT_TRUE(holdout != nullptr);
    holdout->setValue(true);
    setAuthored(node, kUSDRenderGeometrySettingsParamHoldout, true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    EXPECT_FALSE(node->hasPersistentMessage());
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);

    const PXR_NS::UsdPrim world = stage->GetPrimAtPath(PXR_NS::SdfPath("/World"));
    ASSERT_TRUE(world.IsValid());
    bool useHoldout = false;
    ASSERT_TRUE(PXR_NS::UsdGeomPrimvarsAPI(world).GetPrimvar(PXR_NS::TfToken("cycles:object:use_holdout")).Get(&useHoldout));
    EXPECT_TRUE(useHoldout);

    // The variant specializes the original, so it composes the original's shaders.
    const PXR_NS::SdfPath variant("/Looks/Floor_holdout");
    const PXR_NS::UsdPrim variantPrim = stage->GetPrimAtPath(variant);
    ASSERT_TRUE(variantPrim.IsValid());
    EXPECT_TRUE(variantPrim.IsA<PXR_NS::UsdShadeMaterial>());
    EXPECT_TRUE(stage->GetPrimAtPath(variant.AppendChild(PXR_NS::TfToken("surface"))).IsValid());
    EXPECT_TRUE(holdoutConfig(stage, variant));
    EXPECT_FALSE(holdoutConfig(stage, PXR_NS::SdfPath("/Looks/Floor")));

    const PXR_NS::UsdPrim ground = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Ground"));
    ASSERT_TRUE(ground.IsValid());
    const PXR_NS::UsdRelationship rel = PXR_NS::UsdShadeMaterialBindingAPI(ground).GetDirectBindingRel(PXR_NS::UsdShadeTokens->full);
    ASSERT_TRUE(rel.IsValid());
    PXR_NS::SdfPathVector targets;
    ASSERT_TRUE(rel.GetTargets(&targets));
    ASSERT_EQ(1u, targets.size());
    EXPECT_EQ(variant, targets[0]);
    EXPECT_EQ(PXR_NS::UsdShadeTokens->strongerThanDescendants, PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(rel));
    EXPECT_FALSE(PXR_NS::UsdShadeMaterialBindingAPI(ground).GetDirectBindingRel().IsValid());

    // Unbound gprims share one holdout variant of the default material.
    const PXR_NS::SdfPath defaultVariant = PXR_NS::SdfPath(kUSDRenderGeometrySettingsHoldoutScope).AppendChild(PXR_NS::TfToken(kUSDRenderGeometrySettingsDefaultHoldout));
    EXPECT_EQ(defaultVariant, boundMaterial(stage, "/World/Group/Child"));
    EXPECT_EQ(defaultVariant, boundMaterial(stage, "/World/Group/Ball"));
    EXPECT_TRUE(holdoutConfig(stage, defaultVariant));
    const PXR_NS::UsdShadeMaterial defaultMaterial(stage->GetPrimAtPath(defaultVariant));
    ASSERT_TRUE(defaultMaterial.GetPrim().IsValid());
    EXPECT_TRUE(defaultMaterial.ComputeSurfaceSource().GetPrim().IsValid());
}

TEST_F(USDRenderGeometrySettingsTest, HoldoutOffWritesOnlyTheCyclesPrimvar)
{
    NodePtr node = createSettings("/World");
    ASSERT_TRUE(node != nullptr);
    setAuthored(node, kUSDRenderGeometrySettingsParamHoldout, true);

    ScenePayload payload;
    ASSERT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));
    PXR_NS::UsdStageRefPtr stage = SceneOps::compose(payload);
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::UsdPrim world = stage->GetPrimAtPath(PXR_NS::SdfPath("/World"));
    ASSERT_TRUE(world.IsValid());
    bool useHoldout = true;
    ASSERT_TRUE(PXR_NS::UsdGeomPrimvarsAPI(world).GetPrimvar(PXR_NS::TfToken("cycles:object:use_holdout")).Get(&useHoldout));
    EXPECT_FALSE(useHoldout);
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Looks/Floor_holdout")).IsValid());
    EXPECT_EQ(PXR_NS::SdfPath("/Looks/Floor"), boundMaterial(stage, "/World/Ground"));
    EXPECT_TRUE(boundMaterial(stage, "/World/Group/Child").IsEmpty());
}
