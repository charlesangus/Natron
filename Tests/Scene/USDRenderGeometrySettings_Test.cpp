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
#include "Engine/Nodes/Scene/NoMaterialFallback.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDPreviewSurface.h"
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

// The holdout cases: Strong binds Floor stronger than descendants over Inner's own Paint; Collected
// binds Paint through a collection on itself; Faces has a subset with a binding of its own and one
// without; Twin shares Paint with Faces; Bare and Spare bind nothing; Part is inside a native
// instance; Coated binds a material inside one.
const char* const kHoldoutCasesAsset = R"(#usda 1.0
(
    defaultPrim = "World"
)

def Xform "World"
{
    def Xform "Strong" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </World/Looks/Floor> (
            bindMaterialAs = "strongerThanDescendants"
        )

        def Mesh "Inner" (
            prepend apiSchemas = ["MaterialBindingAPI"]
        )
        {
            rel material:binding = </World/Looks/Paint>
        }
    }

    def Mesh "Collected" (
        prepend apiSchemas = ["MaterialBindingAPI", "CollectionAPI:mine"]
    )
    {
        rel collection:mine:includes = </World/Collected>
        rel material:binding:collection:mine = [
            </World/Collected.collection:mine>,
            </World/Looks/Paint>,
        ]
    }

    def Mesh "Faces" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </World/Looks/Paint>

        def GeomSubset "Own" (
            prepend apiSchemas = ["MaterialBindingAPI"]
        )
        {
            uniform token elementType = "face"
            uniform token familyName = "materialBind"
            int[] indices = [0]
            rel material:binding = </World/Looks/Floor>
        }

        def GeomSubset "Follows"
        {
            uniform token elementType = "face"
            uniform token familyName = "materialBind"
            int[] indices = [1]
        }
    }

    def Mesh "Twin" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </World/Looks/Paint>
    }

    def Mesh "Bare"
    {
    }

    def Mesh "Spare"
    {
    }

    def Xform "Instanced" (
        instanceable = true
        prepend references = </Prototype>
    )
    {
    }

    def Xform "Kit" (
        instanceable = true
        prepend references = </KitPrototype>
    )
    {
    }

    def Mesh "Coated" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    )
    {
        rel material:binding = </World/Kit/Coat>
    }

    def Scope "Looks"
    {
        def Material "Floor"
        {
            token outputs:surface.connect = </World/Looks/Floor/surface.outputs:surface>

            def Shader "surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                token outputs:surface
            }
        }

        def Material "Paint"
        {
            token outputs:surface.connect = </World/Looks/Paint/surface.outputs:surface>

            def Shader "surface"
            {
                uniform token info:id = "UsdPreviewSurface"
                token outputs:surface
            }
        }
    }
}

class Xform "Prototype"
{
    def Mesh "Part"
    {
    }
}

class Xform "KitPrototype"
{
    def Material "Coat"
    {
    }
}
)";

// Three meshes under one group, for USDAssignMaterial to bind.
const char* const kAssignedAsset = R"(#usda 1.0
def Xform "World"
{
    def Xform "Ball"
    {
        def Mesh "Surface"
        {
        }

        def Mesh "Other"
        {
        }

        def Mesh "Third"
        {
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

// The targets of path's direct binding for purpose, empty when it has none.
PXR_NS::SdfPathVector
directBindingTargets(const PXR_NS::UsdStageRefPtr& stage,
                     const char* path,
                     const PXR_NS::TfToken& purpose)
{
    PXR_NS::SdfPathVector targets;
    const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(PXR_NS::SdfPath(path));
    const PXR_NS::UsdRelationship rel = prim ? PXR_NS::UsdShadeMaterialBindingAPI(prim).GetDirectBindingRel(purpose) : PXR_NS::UsdRelationship();
    if (rel) {
        rel.GetTargets(&targets);
    }

    return targets;
}

PXR_NS::SdfPath
defaultHoldoutUnder(const PXR_NS::SdfPath& parent)
{
    return parent.AppendChild(PXR_NS::TfToken(kUSDRenderGeometrySettingsHoldoutScope)).AppendChild(PXR_NS::TfToken(kUSDRenderGeometrySettingsDefaultHoldout));
}

std::string
shaderIdOf(const PXR_NS::UsdShadeShader& shader)
{
    PXR_NS::TfToken id;
    if (!shader.GetPrim().IsValid() || !shader.GetShaderId(&id)) {
        return std::string();
    }

    return id.GetString();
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

    // A USDRead of asset; null after a gtest failure.
    NodePtr createReader(const char* asset)
    {
        const QString path = _dir.filePath(QString::fromUtf8("upstream%1.usda").arg(_files++));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(asset);
        file.close();

        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        EXPECT_TRUE(reader != nullptr);
        KnobFile* fileKnob = reader ? dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get()) : NULL;
        EXPECT_TRUE(fileKnob != NULL);
        if (!fileKnob) {
            return NodePtr();
        }
        fileKnob->setValue(path.toStdString());

        return reader;
    }

    // A USDRenderGeometrySettings over input, on the prims pattern selects; null after a gtest failure.
    NodePtr createSettingsOn(const NodePtr& input,
                             const std::string& pattern)
    {
        if (!input) {
            return NodePtr();
        }
        NodePtr node = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERGEOMETRYSETTINGS));
        EXPECT_TRUE(node != nullptr);
        if (!node) {
            return NodePtr();
        }
        EXPECT_TRUE(node->connectInput(input, 0));
        KnobStringPtr knob = getKnob<KnobString>(node, kUSDRenderGeometrySettingsParamPrimPattern);
        EXPECT_TRUE(knob != nullptr);
        if (!knob) {
            return NodePtr();
        }
        knob->setValue(pattern);

        return node;
    }

    // A USDAssignMaterial binding, on input, the prims pattern selects to a USDPreviewSurface made
    // at materialPrimPath; null after a gtest failure.
    NodePtr createAssignOn(const NodePtr& input,
                           const std::string& materialPrimPath,
                           const std::string& pattern)
    {
        NodePtr material = createNode(QString::fromUtf8(PLUGINID_NATRON_USDPREVIEWSURFACE));
        NodePtr assign = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));
        EXPECT_TRUE(input && material && assign);
        if (!input || !material || !assign) {
            return NodePtr();
        }
        KnobStringPtr primPath = getKnob<KnobString>(material, kSceneParamPrimPath);
        KnobStringPtr assignPattern = getKnob<KnobString>(assign, kUSDAssignMaterialParamPrimPattern);
        EXPECT_TRUE(primPath && assignPattern);
        if (!primPath || !assignPattern) {
            return NodePtr();
        }
        primPath->setValue(materialPrimPath);
        assignPattern->setValue(pattern);
        EXPECT_TRUE(assign->connectInput(input, kUSDAssignMaterialInputScene));
        EXPECT_TRUE(assign->connectInput(material, kUSDAssignMaterialInputMaterial));

        return assign;
    }

    // A USDRenderGeometrySettings over asset, on the prims pattern selects; null after a gtest failure.
    NodePtr createSettings(const std::string& pattern,
                           const char* asset = kUpstreamAsset)
    {
        return createSettingsOn(createReader(asset), pattern);
    }

    static void setHoldout(const NodePtr& node,
                           bool holdout)
    {
        KnobBoolPtr knob = getKnob<KnobBool>(node, kUSDRenderGeometrySettingsParamHoldout);
        ASSERT_TRUE(knob != nullptr);
        knob->setValue(holdout);
        setAuthored(node, kUSDRenderGeometrySettingsParamHoldout, true);
    }

    // The node's warning, empty when it shows none.
    static std::string warningOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return (node->hasPersistentMessage() && (type == (int)eMessageTypeWarning)) ? message.toStdString() : std::string();
    }

    // The composed output of node; null after a gtest failure.
    static PXR_NS::UsdStageRefPtr composeOutput(const NodePtr& node)
    {
        ScenePayload payload;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, evaluate(node, &payload));

        return SceneOps::compose(payload);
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
    int _files = 0;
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
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(kUSDRenderGeometrySettingsHoldoutScope))).IsValid());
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

    // Unbound gprims share one holdout variant of the default material, at the root of a stage with
    // no default prim.
    const PXR_NS::SdfPath defaultVariant = defaultHoldoutUnder(PXR_NS::SdfPath::AbsoluteRootPath());
    EXPECT_EQ(defaultVariant, boundMaterial(stage, "/World/Group/Child"));
    EXPECT_EQ(defaultVariant, boundMaterial(stage, "/World/Group/Ball"));
    EXPECT_TRUE(holdoutConfig(stage, defaultVariant));
    const PXR_NS::UsdShadeMaterial defaultMaterial(stage->GetPrimAtPath(defaultVariant));
    ASSERT_TRUE(defaultMaterial.GetPrim().IsValid());
}

// The default holdout is the surface NoMaterialFallback gives a gprim with no material in every
// renderer, so a held-out unbound gprim shadows and bounces light as before.
TEST_F(USDRenderGeometrySettingsTest, TheDefaultHoldoutLooksLikeNoMaterialInEachRenderer)
{
    NodePtr node = createSettings("/World/Group");
    ASSERT_TRUE(node != nullptr);
    setHoldout(node, true);
    PXR_NS::UsdStageRefPtr stage = composeOutput(node);
    ASSERT_TRUE(stage != nullptr);
    const PXR_NS::UsdPrim materialPrim = stage->GetPrimAtPath(defaultHoldoutUnder(PXR_NS::SdfPath::AbsoluteRootPath()));
    ASSERT_TRUE(materialPrim.IsValid());
    const PXR_NS::UsdShadeMaterial material(materialPrim);

    // An output that was never authored is invalid, and asking an invalid output for its source throws.
    for (const char* const context : { "moonray", "cycles" }) {
        const PXR_NS::UsdShadeOutput contextOutput = material.GetSurfaceOutput(PXR_NS::TfToken(context));
        EXPECT_TRUE(!contextOutput || !contextOutput.HasConnectedSource()) << context;
    }
    const PXR_NS::UsdShadeShader surface = material.ComputeSurfaceSource();
    ASSERT_EQ("UsdPreviewSurface", shaderIdOf(surface));
    EXPECT_FALSE(surface.GetInput(PXR_NS::TfToken("diffuseColor")).HasConnectedSource());
    PXR_NS::GfVec3f diffuse(0.f);
    EXPECT_TRUE(surface.GetInput(PXR_NS::TfToken("diffuseColor")).Get(&diffuse));
    EXPECT_EQ(PXR_NS::GfVec3f(NoMaterialFallback::kDiffuseGrey), diffuse);
    EXPECT_FALSE(surface.GetInput(PXR_NS::TfToken("opacity")).IsDefined());
    EXPECT_FALSE(surface.GetInput(PXR_NS::TfToken("roughness")).IsDefined());
}

// An unbound gprim with displayColor and displayOpacity gets a default holdout of its own whose
// surface reads them, as NoMaterialFallback's does; one without keeps the constant grey.
TEST_F(USDRenderGeometrySettingsTest, TheDefaultHoldoutReadsTheDisplayPrimvarsAPrimHas)
{
    const char* const asset = R"(#usda 1.0
def Xform "World"
{
    def Mesh "Painted"
    {
        color3f[] primvars:displayColor = [(1, 0, 0)]
        float[] primvars:displayOpacity = [0.5]
    }

    def Mesh "Plain"
    {
    }
}
)";
    NodePtr node = createSettings("/World", asset);
    ASSERT_TRUE(node != nullptr);
    setHoldout(node, true);
    PXR_NS::UsdStageRefPtr stage = composeOutput(node);
    ASSERT_TRUE(stage != nullptr);

    const PXR_NS::SdfPath plain = defaultHoldoutUnder(PXR_NS::SdfPath::AbsoluteRootPath());
    const PXR_NS::SdfPath painted = boundMaterial(stage, "/World/Painted");
    EXPECT_EQ(plain, boundMaterial(stage, "/World/Plain"));
    ASSERT_FALSE(painted.IsEmpty());
    EXPECT_NE(plain, painted);
    EXPECT_TRUE(holdoutConfig(stage, painted));

    const PXR_NS::UsdPrim paintedPrim = stage->GetPrimAtPath(painted);
    ASSERT_TRUE(paintedPrim.IsValid());
    const PXR_NS::UsdShadeMaterial material(paintedPrim);
    const PXR_NS::UsdShadeShader surface = material.ComputeSurfaceSource();
    ASSERT_EQ("UsdPreviewSurface", shaderIdOf(surface));
    const char* const readers[][3] = { { "diffuseColor", "UsdPrimvarReader_float3", "displayColor" }, { "opacity", "UsdPrimvarReader_float", "displayOpacity" } };
    for (const auto& reader : readers) {
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        ASSERT_TRUE(surface.GetInput(PXR_NS::TfToken(reader[0])).GetConnectedSource(&source, &sourceName, &sourceType)) << reader[0];
        const PXR_NS::UsdShadeShader shader(source.GetPrim());
        EXPECT_EQ(reader[1], shaderIdOf(shader));
        std::string varname;
        EXPECT_TRUE(shader.GetInput(PXR_NS::TfToken("varname")).Get(&varname));
        EXPECT_EQ(reader[2], varname);
    }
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

TEST_F(USDRenderGeometrySettingsTest, HoldoutRebindsAMatchedStrongerAncestorSubsetsAndSharedMaterials)
{
    NodePtr node = createSettings("/World", kHoldoutCasesAsset);
    ASSERT_TRUE(node != nullptr);
    setHoldout(node, true);
    PXR_NS::UsdStageRefPtr stage = composeOutput(node);
    ASSERT_TRUE(stage != nullptr);

    const PXR_NS::SdfPath floor("/World/Looks/Floor_holdout");
    const PXR_NS::SdfPath paint("/World/Looks/Paint_holdout");
    EXPECT_TRUE(holdoutConfig(stage, floor));
    EXPECT_TRUE(holdoutConfig(stage, paint));

    // The stronger binding is rebound where it is, keeping its strength, and Inner keeps its own.
    EXPECT_EQ(PXR_NS::SdfPathVector { floor }, directBindingTargets(stage, "/World/Strong", PXR_NS::UsdShadeTokens->allPurpose));
    const PXR_NS::UsdPrim strong = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Strong"));
    ASSERT_TRUE(strong.IsValid());
    EXPECT_EQ(PXR_NS::UsdShadeTokens->strongerThanDescendants,
              PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(PXR_NS::UsdShadeMaterialBindingAPI(strong).GetDirectBindingRel()));
    EXPECT_EQ(PXR_NS::SdfPathVector { PXR_NS::SdfPath("/World/Looks/Paint") }, directBindingTargets(stage, "/World/Strong/Inner", PXR_NS::UsdShadeTokens->allPurpose));
    EXPECT_EQ(floor, boundMaterial(stage, "/World/Strong/Inner"));

    // A subset with its own binding gets that material's variant; one without follows its gprim.
    EXPECT_EQ(paint, boundMaterial(stage, "/World/Faces"));
    EXPECT_EQ(PXR_NS::SdfPathVector { floor }, directBindingTargets(stage, "/World/Faces/Own", PXR_NS::UsdShadeTokens->allPurpose));
    EXPECT_EQ(floor, boundMaterial(stage, "/World/Faces/Own"));
    EXPECT_TRUE(directBindingTargets(stage, "/World/Faces/Follows", PXR_NS::UsdShadeTokens->allPurpose).empty());
    EXPECT_EQ(paint, boundMaterial(stage, "/World/Faces/Follows"));

    // Gprims on one material share its variant.
    EXPECT_EQ(paint, boundMaterial(stage, "/World/Twin"));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Looks/Paint_holdout1")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Looks/Floor_holdout1")).IsValid());

    // The default variant goes under the default prim, and so does the variant of a material inside
    // an instance, which cannot have a sibling.
    const PXR_NS::SdfPath defaultVariant = defaultHoldoutUnder(PXR_NS::SdfPath("/World"));
    EXPECT_EQ(defaultVariant, boundMaterial(stage, "/World/Bare"));
    EXPECT_EQ(defaultVariant, boundMaterial(stage, "/World/Spare"));
    EXPECT_FALSE(stage->GetPrimAtPath(defaultHoldoutUnder(PXR_NS::SdfPath::AbsoluteRootPath())).IsValid());
    const PXR_NS::SdfPath coat = PXR_NS::SdfPath("/World").AppendChild(PXR_NS::TfToken(kUSDRenderGeometrySettingsHoldoutScope)).AppendChild(PXR_NS::TfToken("Coat_holdout"));
    EXPECT_EQ(coat, boundMaterial(stage, "/World/Coated"));
    EXPECT_TRUE(holdoutConfig(stage, coat));

    // The collection binding on Collected itself is overtaken by one ordered ahead of it there; the
    // instanced Part cannot be rebound.
    EXPECT_EQ(paint, boundMaterial(stage, "/World/Collected"));
    EXPECT_TRUE(boundMaterial(stage, "/World/Instanced/Part").IsEmpty());
    const std::string warning = warningOf(node);
    EXPECT_EQ(std::string::npos, warning.find("/World/Collected")) << warning;
    EXPECT_NE(std::string::npos, warning.find("/World/Instanced/Part")) << warning;
    EXPECT_EQ(std::string::npos, warning.find("/World/Strong/Inner")) << warning;
    EXPECT_EQ(std::string::npos, warning.find("/World/Faces")) << warning;
}

// USDAssignMaterial binds through a collection, stronger than descendants, on the root prim above
// the matches, where a direct binding on a held-out gprim cannot win.
TEST_F(USDRenderGeometrySettingsTest, HoldoutOvertakesTheCollectionBindingOfAnAssignMaterial)
{
    NodePtr assign = createAssignOn(createReader(kAssignedAsset), "/Looks/F26", "/World/Ball");
    ASSERT_TRUE(assign != nullptr);
    NodePtr node = createSettingsOn(assign, "/World/Ball/Surface");
    ASSERT_TRUE(node != nullptr);
    setHoldout(node, true);
    PXR_NS::UsdStageRefPtr stage = composeOutput(node);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_EQ(std::string(), warningOf(node));

    const PXR_NS::SdfPath original("/materials/Looks/F26");
    const PXR_NS::SdfPath variant("/materials/Looks/F26_holdout");
    EXPECT_TRUE(holdoutConfig(stage, variant));
    const PXR_NS::UsdPrim surface = stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Ball/Surface"));
    ASSERT_TRUE(surface.IsValid());
    const PXR_NS::TfToken purposes[] = { PXR_NS::UsdShadeTokens->allPurpose, PXR_NS::UsdShadeTokens->full, PXR_NS::UsdShadeTokens->preview };
    for (const PXR_NS::TfToken& purpose : purposes) {
        SCOPED_TRACE(purpose.GetString());
        PXR_NS::UsdRelationship winner;
        const PXR_NS::UsdShadeMaterial bound = PXR_NS::UsdShadeMaterialBindingAPI(surface).ComputeBoundMaterial(purpose, &winner);
        ASSERT_TRUE(bound.GetPrim().IsValid());
        EXPECT_EQ(variant, bound.GetPath());
        ASSERT_TRUE(winner.IsValid());
        EXPECT_EQ(PXR_NS::SdfPath("/World"), winner.GetPrim().GetPath());
        EXPECT_TRUE(PXR_NS::UsdShadeMaterialBindingAPI::CollectionBinding::IsCollectionBindingRel(winner));
        EXPECT_EQ(PXR_NS::UsdShadeTokens->strongerThanDescendants, PXR_NS::UsdShadeMaterialBindingAPI::GetMaterialBindingStrength(winner));
    }
    EXPECT_TRUE(directBindingTargets(stage, "/World/Ball/Surface", PXR_NS::UsdShadeTokens->allPurpose).empty());

    // The prims the pattern leaves out keep the assigned material.
    EXPECT_EQ(original, boundMaterial(stage, "/World/Ball/Other"));
    EXPECT_EQ(original, boundMaterial(stage, "/World/Ball/Third"));
}

// Each assign adds a collection binding ahead of the last one on the same root prim; the holdout
// overtakes whichever decides each gprim and leaves the rest of every collection alone.
TEST_F(USDRenderGeometrySettingsTest, HoldoutFollowsChainedAssignMaterials)
{
    NodePtr first = createAssignOn(createReader(kAssignedAsset), "/MatA", "/World/Ball");
    ASSERT_TRUE(first != nullptr);
    NodePtr second = createAssignOn(first, "/MatB", "/World/Ball/Other");
    ASSERT_TRUE(second != nullptr);
    NodePtr node = createSettingsOn(second, "/World/Ball/Surface /World/Ball/Other");
    ASSERT_TRUE(node != nullptr);
    setHoldout(node, true);
    PXR_NS::UsdStageRefPtr stage = composeOutput(node);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_EQ(std::string(), warningOf(node));

    EXPECT_EQ(PXR_NS::SdfPath("/materials/MatA_holdout"), boundMaterial(stage, "/World/Ball/Surface"));
    EXPECT_EQ(PXR_NS::SdfPath("/materials/MatB_holdout"), boundMaterial(stage, "/World/Ball/Other"));
    EXPECT_EQ(PXR_NS::SdfPath("/materials/MatA"), boundMaterial(stage, "/World/Ball/Third"));

    // A second holdout over the first finds every gprim already held out.
    NodePtr again = createSettingsOn(node, "/World/Ball");
    ASSERT_TRUE(again != nullptr);
    setHoldout(again, true);
    PXR_NS::UsdStageRefPtr chained = composeOutput(again);
    ASSERT_TRUE(chained != nullptr);
    EXPECT_EQ(std::string(), warningOf(again));
    EXPECT_EQ(PXR_NS::SdfPath("/materials/MatA_holdout"), boundMaterial(chained, "/World/Ball/Surface"));
    EXPECT_EQ(PXR_NS::SdfPath("/materials/MatB_holdout"), boundMaterial(chained, "/World/Ball/Other"));
    EXPECT_EQ(PXR_NS::SdfPath("/materials/MatA_holdout"), boundMaterial(chained, "/World/Ball/Third"));
    EXPECT_FALSE(chained->GetPrimAtPath(PXR_NS::SdfPath("/materials/MatA_holdout1")).IsValid());
}

TEST_F(USDRenderGeometrySettingsTest, HoldoutWarnsOfAStrongerBindingOnAnUnmatchedAncestor)
{
    NodePtr node = createSettings("/World/Strong/Inner", kHoldoutCasesAsset);
    ASSERT_TRUE(node != nullptr);
    setHoldout(node, true);
    PXR_NS::UsdStageRefPtr stage = composeOutput(node);
    ASSERT_TRUE(stage != nullptr);

    EXPECT_EQ(PXR_NS::SdfPath("/World/Looks/Floor"), boundMaterial(stage, "/World/Strong/Inner"));
    EXPECT_EQ(PXR_NS::SdfPathVector { PXR_NS::SdfPath("/World/Looks/Floor") }, directBindingTargets(stage, "/World/Strong", PXR_NS::UsdShadeTokens->allPurpose));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Looks/Floor_holdout")).IsValid());
    const std::string warning = warningOf(node);
    EXPECT_NE(std::string::npos, warning.find("/World/Strong/Inner")) << warning;
}

TEST_F(USDRenderGeometrySettingsTest, AChainedHoldoutReusesTheUpstreamVariants)
{
    NodePtr first = createSettings("/World/Twin /World/Bare", kHoldoutCasesAsset);
    ASSERT_TRUE(first != nullptr);
    setHoldout(first, true);
    NodePtr second = createSettingsOn(first, "/World/Faces /World/Spare");
    ASSERT_TRUE(second != nullptr);
    setHoldout(second, true);
    PXR_NS::UsdStageRefPtr stage = composeOutput(second);
    ASSERT_TRUE(stage != nullptr);

    const PXR_NS::SdfPath paint("/World/Looks/Paint_holdout");
    const PXR_NS::SdfPath defaultVariant = defaultHoldoutUnder(PXR_NS::SdfPath("/World"));
    EXPECT_EQ(paint, boundMaterial(stage, "/World/Twin"));
    EXPECT_EQ(paint, boundMaterial(stage, "/World/Faces"));
    EXPECT_EQ(defaultVariant, boundMaterial(stage, "/World/Bare"));
    EXPECT_EQ(defaultVariant, boundMaterial(stage, "/World/Spare"));
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Looks/Paint_holdout1")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath(defaultVariant.GetString() + "1")).IsValid());
    // The subset's Floor has no variant upstream, so this node makes one.
    EXPECT_EQ(PXR_NS::SdfPath("/World/Looks/Floor_holdout"), boundMaterial(stage, "/World/Faces/Own"));
}

TEST_F(USDRenderGeometrySettingsTest, TurningHoldoutOffDropsTheVariantsAndBindings)
{
    NodePtr node = createSettings("/World");
    ASSERT_TRUE(node != nullptr);
    setHoldout(node, true);
    {
        PXR_NS::UsdStageRefPtr stage = composeOutput(node);
        ASSERT_TRUE(stage != nullptr);
        EXPECT_EQ(PXR_NS::SdfPath("/Looks/Floor_holdout"), boundMaterial(stage, "/World/Ground"));
    }

    setHoldout(node, false);
    PXR_NS::UsdStageRefPtr stage = composeOutput(node);
    ASSERT_TRUE(stage != nullptr);
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Looks/Floor_holdout")).IsValid());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(PXR_NS::TfToken(kUSDRenderGeometrySettingsHoldoutScope))).IsValid());
    EXPECT_EQ(PXR_NS::SdfPath("/Looks/Floor"), boundMaterial(stage, "/World/Ground"));
    EXPECT_TRUE(boundMaterial(stage, "/World/Group/Child").IsEmpty());
}
