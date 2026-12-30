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
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderOutput.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/ScenePayload.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Engine/ViewIdx.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"
#include "Scene/ShaderNodeTestUtils.h"
#include "Serialization/ProjectBundleTestHelpers.h"
#include "Serialization/Yaml/ClipboardYaml.h"
#include "TestBuiltInPlugins.h"

NATRON_NAMESPACE_USING

namespace {

const char* const kPrincipledBsdf = "cycles_principled_bsdf";
const char* const kImageTexture = "cycles_image_texture";
const char* const kDwaBaseMaterial = "DwaBaseMaterial";
const char* const kRampMap = "RampMap";
const char* const kBadInputBsdf = "TestBadInputNameBsdf";
const char* const kBadInputName = "rough-ness";

// A Principled BSDF whose roughness port has a name USD cannot hold, even with "." namespaced as ":".
void
registerBadInputBsdfOnce()
{
    static std::once_flag once;

    std::call_once(once, []() {
        const NetworkNodeLayout* source = NetworkNode::findLayout(kPrincipledBsdf);
        if (!source) {
            return;
        }
        NetworkNodeLayout layout = *source;
        layout.pluginId = kBadInputBsdf;
        layout.label = "Test Bad Input Name BSDF";
        for (NetworkAttribute& attribute : layout.attributes) {
            if (attribute.name == "roughness") {
                attribute.name = kBadInputName;
                attribute.port.attribute = kBadInputName;
                attribute.knob = NetworkKnobKind::None;
                attribute.portOnly = true;
            }
        }
        std::replace(layout.defaultPorts.begin(), layout.defaultPorts.end(), std::string("roughness"), std::string(kBadInputName));
        const NetworkNodeLayout* added = NetworkNode::addLayout(layout);
        testRegisteredPluginIds().insert(added->pluginId);
        (void)NetworkNode::registerPlugin(*added);
    });
}

class USDMaterialBuilderTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        _graph = builderGraph(_builder);
        _output = builderOutput(_builder);
        KnobStringBase* primPath = _builder ? dynamic_cast<KnobStringBase*>(_builder->getKnobByName(kSceneParamPrimPath).get()) : nullptr;
        if (primPath) {
            primPath->setValue(std::string("/Wood"));
        }
    }

    virtual void TearDown() OVERRIDE
    {
        _output.reset();
        _graph.reset();
        _builder.reset();
        getApp()->getProject()->reset(false, true);
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& id)
    {
        return createShaderNode(getApp(), id, _graph);
    }

    PXR_NS::UsdStageRefPtr compose()
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  _builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }

    static PXR_NS::UsdShadeShader shaderAt(const PXR_NS::UsdStageRefPtr& stage,
                                           const std::string& renderer,
                                           const NodePtr& node)
    {
        return PXR_NS::UsdShadeShader(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood/" + renderer + "/" + node->getScriptName())));
    }

    static std::string shaderId(const PXR_NS::UsdShadeShader& shader)
    {
        PXR_NS::TfToken id;

        return (shader && shader.GetShaderId(&id)) ? id.GetString() : std::string();
    }

    static PXR_NS::UsdPrim surfaceSource(const PXR_NS::UsdStageRefPtr& stage,
                                         const std::string& renderer)
    {
        const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));

        return material ? material.ComputeSurfaceSource({ PXR_NS::TfToken(renderer) }).GetPrim() : PXR_NS::UsdPrim();
    }

    std::string warning() const
    {
        QString message;
        int type = 0;

        if (!_builder->hasPersistentMessage()) {
            return std::string();
        }
        _builder->getPersistentMessage(&message, &type, false);

        return (type == (int)eMessageTypeWarning) ? message.toStdString() : std::string();
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
};

template <typename KNOB>
std::shared_ptr<KNOB>
attributeKnob(const NodePtr& node,
              const std::string& attribute)
{
    NetworkNode* network = shaderEffect(node);

    return network ? std::dynamic_pointer_cast<KNOB>(network->getAttributeKnob(attribute)) : std::shared_ptr<KNOB>();
}

// The active Viewers of builder's graph.
std::vector<NodePtr>
graphViewers(const NodePtr& builder)
{
    std::vector<NodePtr> viewers;
    const NodeGroup* graph = builder ? dynamic_cast<const NodeGroup*>(builder->getEffectInstance().get()) : nullptr;
    NodesList nodes;

    if (graph) {
        graph->getActiveNodes(&nodes);
    }
    for (const NodePtr& node : nodes) {
        if (node->isEffectViewer()) {
            viewers.push_back(node);
        }
    }

    return viewers;
}

// Checks that builder's graph holds one Viewer, showing viewed.
void
expectOneViewerOn(const NodePtr& builder,
                  const NodePtr& viewed)
{
    const std::vector<NodePtr> viewers = graphViewers(builder);
    ASSERT_EQ(1u, viewers.size()) << builder->getScriptName();
    ASSERT_TRUE(bool(viewed));
    EXPECT_EQ(viewed, viewers.front()->getRealInput(0)) << builder->getScriptName();
}

NodePtr
firstNodeOf(const NodePtr& group,
            const std::string& pluginId)
{
    const NodeGroup* graph = group ? dynamic_cast<const NodeGroup*>(group->getEffectInstance().get()) : nullptr;
    NodesList nodes;

    if (graph) {
        graph->getActiveNodes(&nodes);
    }
    for (const NodePtr& node : nodes) {
        if (node->getPluginID() == pluginId) {
            return node;
        }
    }

    return NodePtr();
}

Serialization::ClipboardSerialization
copyToClipboard(const NodePtr& node)
{
    Serialization::ClipboardSerialization clipboard;
    Serialization::NodeSerializationPtr serialization = std::make_shared<Serialization::NodeSerialization>();

    node->toSerialization(serialization.get());
    clipboard.nodes.push_back(serialization);

    return Serialization::decodeClipboardYaml(Serialization::encodeClipboardYaml(clipboard));
}

// Keeps every record with the serial of the outermost step open when it was made.
class CreationRecorder
    : public UndoRecorderI {
public:
    CreationRecorder()
        : UndoRecorderI()
        , depth(0)
        , serial(0)
        , commands()
        , serials()
    {
    }

    virtual void openStep(const std::string& /*text*/) OVERRIDE FINAL
    {
        if (depth++ == 0) {
            ++serial;
        }
    }

    virtual void closeStep() OVERRIDE FINAL
    {
        if (depth > 0) {
            --depth;
        }
    }

    virtual bool isCapturing() const OVERRIDE FINAL
    {
        return depth > 0;
    }

    virtual std::uint64_t getCaptureSerial() const OVERRIDE FINAL
    {
        return serial;
    }

    virtual void record(const UndoCommandPtr& command,
                        const UndoTouched& /*touched*/) OVERRIDE FINAL
    {
        commands.push_back(command);
        serials.push_back(serial);
    }

    int depth;
    std::uint64_t serial;
    std::vector<UndoCommandPtr> commands;
    std::vector<std::uint64_t> serials;
};

} // namespace

TEST_F(USDMaterialBuilderTest, ACyclesNetworkAuthorsTheShadersItsTerminalReaches)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr texture = create(kImageTexture);
    NodePtr unreachable = create(kPrincipledBsdf);
    ASSERT_TRUE(_output && bsdf && texture && unreachable);
    (void)shaderEffect(bsdf)->showPort("base_color");
    ASSERT_TRUE(connectShaderPort(texture, bsdf, "base_color", "color"));
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));

    KnobDoublePtr roughness = attributeKnob<KnobDouble>(bsdf, "roughness");
    KnobChoicePtr distribution = attributeKnob<KnobChoice>(bsdf, "distribution");
    KnobStringBasePtr filename = attributeKnob<KnobStringBase>(texture, "filename");
    const NetworkAttribute* distributionAttribute = shaderEffect(bsdf)->findAttribute("distribution");
    ASSERT_TRUE(roughness && distribution && filename && distributionAttribute);
    ASSERT_GT(distributionAttribute->choices.size(), 1u);
    const int otherChoice = (distributionAttribute->defaultChoice == 0) ? 1 : 0;
    roughness->setValue(0.25);
    distribution->setValue(otherChoice);
    filename->setValue(std::string("/textures/wood.exr"));

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader bsdfShader = shaderAt(stage, "cycles", bsdf);
    const PXR_NS::UsdShadeShader textureShader = shaderAt(stage, "cycles", texture);
    EXPECT_EQ(std::string(kPrincipledBsdf), shaderId(bsdfShader));
    EXPECT_EQ(std::string(kImageTexture), shaderId(textureShader));
    EXPECT_EQ(bsdfShader.GetPrim(), surfaceSource(stage, "cycles"));
    EXPECT_FALSE(shaderAt(stage, "cycles", unreachable).GetPrim().IsValid());

    float roughnessValue = 0.f;
    ASSERT_TRUE(bsdfShader.GetInput(PXR_NS::TfToken("roughness")).Get(&roughnessValue));
    EXPECT_FLOAT_EQ(0.25f, roughnessValue);
    PXR_NS::TfToken distributionValue;
    ASSERT_TRUE(bsdfShader.GetInput(PXR_NS::TfToken("distribution")).Get(&distributionValue));
    EXPECT_EQ(distributionAttribute->choices[otherChoice].id, distributionValue.GetString());
    std::string filenameValue;
    ASSERT_TRUE(textureShader.GetInput(PXR_NS::TfToken("filename")).Get(&filenameValue));
    EXPECT_EQ(std::string("/textures/wood.exr"), filenameValue);
    EXPECT_FALSE(bsdfShader.GetInput(PXR_NS::TfToken("metallic")).GetAttr().IsValid());
    EXPECT_FALSE(bsdfShader.GetInput(PXR_NS::TfToken("ior")).GetAttr().IsValid());

    PXR_NS::UsdShadeConnectableAPI source;
    PXR_NS::TfToken sourceName;
    PXR_NS::UsdShadeAttributeType sourceType;
    ASSERT_TRUE(bsdfShader.GetInput(PXR_NS::TfToken("base_color")).GetConnectedSource(&source, &sourceName, &sourceType));
    EXPECT_EQ(textureShader.GetPrim(), source.GetPrim());
    EXPECT_EQ(PXR_NS::TfToken("color"), sourceName);
    EXPECT_TRUE(warning().empty()) << warning();
}

TEST_F(USDMaterialBuilderTest, CyclesAndMoonRayTerminalsAuthorOneRenderContextEach)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr dwa = create(kDwaBaseMaterial);
    ASSERT_TRUE(_output && bsdf && dwa);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));

    KnobDoublePtr roughness = attributeKnob<KnobDouble>(dwa, "roughness");
    KnobBoolPtr showDiffuse = attributeKnob<KnobBool>(dwa, "show_diffuse");
    ASSERT_TRUE(roughness && showDiffuse);
    roughness->setValue(0.3);
    showDiffuse->setValue(false);

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeShader dwaShader = shaderAt(stage, "moonray", dwa);
    EXPECT_EQ(std::string(kDwaBaseMaterial), shaderId(dwaShader));
    EXPECT_EQ(dwaShader.GetPrim(), surfaceSource(stage, "moonray"));
    EXPECT_EQ(shaderAt(stage, "cycles", bsdf).GetPrim(), surfaceSource(stage, "cycles"));

    float roughnessValue = 0.f;
    ASSERT_TRUE(dwaShader.GetInput(PXR_NS::TfToken("roughness")).Get(&roughnessValue));
    EXPECT_FLOAT_EQ(0.3f, roughnessValue);
    bool showDiffuseValue = true;
    ASSERT_TRUE(dwaShader.GetInput(PXR_NS::TfToken("show_diffuse")).Get(&showDiffuseValue));
    EXPECT_FALSE(showDiffuseValue);
    EXPECT_FALSE(dwaShader.GetInput(PXR_NS::TfToken("specular")).GetAttr().IsValid());
}

TEST_F(USDMaterialBuilderTest, WithNoTerminalWiredTheMaterialHasNoOutputsAndTheNodeWarns)
{
    ASSERT_TRUE(bool(create(kPrincipledBsdf)));

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));
    ASSERT_TRUE(bool(material));
    EXPECT_TRUE(material.GetOutputs().empty());
    EXPECT_FALSE(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood/cycles")).IsValid());
    EXPECT_FALSE(warning().empty());
}

TEST_F(USDMaterialBuilderTest, PromotedParametersAuthorOneInterfaceInputTheShadersConnectTo)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr dwa = create(kDwaBaseMaterial);
    ASSERT_TRUE(_output && bsdf && dwa);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    KnobDoublePtr bsdfRoughness = attributeKnob<KnobDouble>(bsdf, "roughness");
    KnobDoublePtr dwaRoughness = attributeKnob<KnobDouble>(dwa, "roughness");
    ASSERT_TRUE(bsdfRoughness && dwaRoughness);

    KnobIPtr promoted = bsdfRoughness->createDuplicateOnHolder(_builder->getEffectInstance().get(), KnobPagePtr(), KnobGroupPtr(), -1, true, "surfaceRoughness",
                                                               bsdfRoughness->getLabel(), bsdfRoughness->getHintToolTip(), true, true);
    ASSERT_TRUE(bool(promoted));
    ASSERT_EQ(promoted, bsdfRoughness->getAliasMaster());
    ASSERT_TRUE(dwaRoughness->setKnobAsAliasOfThis(promoted, true));
    KnobDoublePtr surfaceRoughness = std::dynamic_pointer_cast<KnobDouble>(promoted);
    ASSERT_TRUE(surfaceRoughness != nullptr);
    surfaceRoughness->setValueAtTime(1., 0.2, ViewSpec::all(), 0);
    surfaceRoughness->setValueAtTime(10., 0.6, ViewSpec::all(), 0);

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));
    ASSERT_TRUE(bool(material));
    const PXR_NS::UsdShadeInput interfaceInput = material.GetInput(PXR_NS::TfToken("surfaceRoughness"));
    ASSERT_TRUE(interfaceInput.GetAttr().IsValid());
    EXPECT_EQ(PXR_NS::SdfValueTypeNames->Float, interfaceInput.GetTypeName());
    std::vector<double> times;
    ASSERT_TRUE(interfaceInput.GetAttr().GetTimeSamples(&times));
    EXPECT_FALSE(times.empty());
    float first = 0.f;
    float last = 0.f;
    ASSERT_TRUE(interfaceInput.Get(&first, PXR_NS::UsdTimeCode(1.)));
    ASSERT_TRUE(interfaceInput.Get(&last, PXR_NS::UsdTimeCode(10.)));
    EXPECT_FLOAT_EQ(0.2f, first);
    EXPECT_FLOAT_EQ(0.6f, last);

    for (const std::pair<std::string, NodePtr>& shader : { std::make_pair(std::string("cycles"), bsdf), std::make_pair(std::string("moonray"), dwa) }) {
        const PXR_NS::UsdShadeInput roughness = shaderAt(stage, shader.first, shader.second).GetInput(PXR_NS::TfToken("roughness"));
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        ASSERT_TRUE(roughness.GetConnectedSource(&source, &sourceName, &sourceType)) << shader.first;
        EXPECT_EQ(material.GetPrim(), source.GetPrim()) << shader.first;
        EXPECT_EQ(PXR_NS::TfToken("surfaceRoughness"), sourceName) << shader.first;
        EXPECT_EQ(PXR_NS::UsdShadeAttributeType::Input, sourceType) << shader.first;
        EXPECT_FALSE(roughness.GetAttr().HasAuthoredValue()) << shader.first;
    }
    EXPECT_TRUE(warning().empty()) << warning();
}

// The arrays of a ramp share one knob, so one builder parameter; each array gets an interface
// input of its own type and value.
TEST_F(USDMaterialBuilderTest, APromotedRampAuthorsOneInterfaceInputPerArray)
{
    NodePtr ramp = create(kRampMap);
    NodePtr dwa = create(kDwaBaseMaterial);
    ASSERT_TRUE(_output && ramp && dwa);
    ASSERT_TRUE(connectShaderPort(ramp, dwa, "albedo"));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    KnobParametricPtr curves = attributeKnob<KnobParametric>(ramp, "positions");
    ASSERT_TRUE(curves != nullptr);

    KnobIPtr promoted = curves->createDuplicateOnHolder(_builder->getEffectInstance().get(), KnobPagePtr(), KnobGroupPtr(), -1, true, "albedoRamp",
                                                        curves->getLabel(), curves->getHintToolTip(), true, true);
    ASSERT_TRUE(bool(promoted));
    ASSERT_EQ(promoted, curves->getAliasMaster());
    KnobParametricPtr albedoRamp = std::dynamic_pointer_cast<KnobParametric>(promoted);
    ASSERT_TRUE(albedoRamp != nullptr);
    int points = 0;
    ASSERT_EQ(eStatusOK, albedoRamp->getNControlPoints(0, &points));
    for (int d = 0; d < albedoRamp->getDimension(); ++d) {
        ASSERT_EQ(eStatusOK, albedoRamp->addControlPoint(eValueChangedReasonUserEdited, d, 0.5, 1., eKeyframeTypeLinear));
    }

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeMaterial material(stage->GetPrimAtPath(PXR_NS::SdfPath("/Wood")));
    ASSERT_TRUE(bool(material));
    EXPECT_FALSE(material.GetInput(PXR_NS::TfToken("albedoRamp")).GetAttr().IsValid());
    const PXR_NS::UsdShadeShader rampShader = shaderAt(stage, "moonray", ramp);
    ASSERT_TRUE(bool(rampShader));
    const std::vector<std::pair<std::string, std::pair<std::string, PXR_NS::SdfValueTypeName>>> arrays = {
        { "positions", { "albedoRamp_positions", PXR_NS::SdfValueTypeNames->FloatArray } },
        { "colors", { "albedoRamp_values", PXR_NS::SdfValueTypeNames->Color3fArray } },
        { "interpolations", { "albedoRamp_interpolation_types", PXR_NS::SdfValueTypeNames->IntArray } },
    };
    for (const auto& array : arrays) {
        const PXR_NS::UsdShadeInput interfaceInput = material.GetInput(PXR_NS::TfToken(array.second.first));
        ASSERT_TRUE(interfaceInput.GetAttr().IsValid()) << array.first;
        EXPECT_EQ(array.second.second, interfaceInput.GetTypeName()) << array.first;
        const PXR_NS::UsdShadeInput input = rampShader.GetInput(PXR_NS::TfToken(array.first));
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        ASSERT_TRUE(input.GetConnectedSource(&source, &sourceName, &sourceType)) << array.first;
        EXPECT_EQ(material.GetPrim(), source.GetPrim()) << array.first;
        EXPECT_EQ(PXR_NS::TfToken(array.second.first), sourceName) << array.first;
        EXPECT_EQ(PXR_NS::UsdShadeAttributeType::Input, sourceType) << array.first;
        EXPECT_EQ(array.second.second, input.GetTypeName()) << array.first;
        EXPECT_FALSE(input.GetAttr().HasAuthoredValue()) << array.first;
    }

    PXR_NS::VtFloatArray positions;
    PXR_NS::VtVec3fArray colors;
    PXR_NS::VtIntArray interpolations;
    ASSERT_TRUE(material.GetInput(PXR_NS::TfToken("albedoRamp_positions")).Get(&positions));
    ASSERT_TRUE(material.GetInput(PXR_NS::TfToken("albedoRamp_values")).Get(&colors));
    ASSERT_TRUE(material.GetInput(PXR_NS::TfToken("albedoRamp_interpolation_types")).Get(&interpolations));
    EXPECT_EQ((std::size_t)points + 1, positions.size());
    EXPECT_EQ(positions.size(), colors.size());
    EXPECT_EQ(positions.size(), interpolations.size());
    bool found = false;
    for (std::size_t i = 0; i < positions.size(); ++i) {
        if (positions[i] == 0.5f) {
            found = true;
            EXPECT_EQ(PXR_NS::GfVec3f(1.f, 1.f, 1.f), colors[i]);
            EXPECT_EQ(1, interpolations[i]);
        }
    }
    EXPECT_TRUE(found);
    EXPECT_TRUE(warning().empty()) << warning();
}

TEST_F(USDMaterialBuilderTest, AChoiceConnectsOnlyToABuilderParameterWithTheSameEntries)
{
    NodePtr bsdf = create(kPrincipledBsdf);
    NodePtr otherBsdf = create(kPrincipledBsdf);
    NodePtr texture = create(kImageTexture);
    ASSERT_TRUE(bsdf && otherBsdf && texture);
    KnobChoicePtr distribution = attributeKnob<KnobChoice>(bsdf, "distribution");
    KnobChoicePtr otherDistribution = attributeKnob<KnobChoice>(otherBsdf, "distribution");
    KnobChoicePtr interpolation = attributeKnob<KnobChoice>(texture, "interpolation");
    KnobDoublePtr roughness = attributeKnob<KnobDouble>(otherBsdf, "roughness");
    ASSERT_TRUE(distribution && otherDistribution && interpolation && roughness);
    const NetworkBuilder* builder = dynamic_cast<const NetworkBuilder*>(_builder->getEffectInstance().get());
    ASSERT_TRUE(builder != nullptr);

    KnobIPtr promoted = distribution->createDuplicateOnHolder(_builder->getEffectInstance().get(), KnobPagePtr(), KnobGroupPtr(), -1, true, "surfaceDistribution",
                                                              distribution->getLabel(), distribution->getHintToolTip(), true, true);
    KnobChoicePtr promotedChoice = std::dynamic_pointer_cast<KnobChoice>(promoted);
    ASSERT_TRUE(promotedChoice != nullptr);
    const auto ids = [](const KnobChoicePtr& choice) {
        std::vector<std::string> result;
        for (const ChoiceOption& option : choice->getEntries_mt_safe()) {
            result.push_back(option.id);
        }

        return result;
    };
    const std::vector<std::string> entries = ids(promotedChoice);
    ASSERT_EQ(ids(distribution), entries);
    ASSERT_NE(ids(interpolation), entries);

    EXPECT_EQ(std::vector<KnobIPtr>({ promoted }), builder->getConnectableParameters(otherDistribution));
    EXPECT_TRUE(builder->getConnectableParameters(interpolation).empty());
    EXPECT_TRUE(builder->getConnectableParameters(roughness).empty());

    ASSERT_TRUE(otherDistribution->setKnobAsAliasOfThis(promoted, true));
    EXPECT_EQ(entries, ids(promotedChoice));
    EXPECT_EQ(entries, ids(distribution));
}

TEST_F(USDMaterialBuilderTest, AnInputUSDCannotNameLeavesWhatFeedsItUnauthored)
{
    registerBadInputBsdfOnce();
    NodePtr bad = create(kBadInputBsdf);
    NodePtr texture = create(kImageTexture);
    ASSERT_TRUE(_output && bad && texture);
    NetworkNode* badEffect = shaderEffect(bad);
    ASSERT_TRUE(badEffect != nullptr);
    (void)badEffect->showPort(kBadInputName);
    const std::vector<std::string> ports = badEffect->getPorts();
    const std::vector<std::string>::const_iterator port = std::find(ports.begin(), ports.end(), std::string(kBadInputName));
    ASSERT_TRUE(port != ports.end());
    ASSERT_TRUE(bad->connectInput(texture, (int)(port - ports.begin())));
    ASSERT_TRUE(connectShaderPort(bad, _output, "cycles_surface"));

    const PXR_NS::UsdStageRefPtr stage = compose();
    ASSERT_TRUE(bool(stage));
    EXPECT_TRUE(shaderAt(stage, "cycles", bad).GetPrim().IsValid());
    EXPECT_FALSE(shaderAt(stage, "cycles", texture).GetPrim().IsValid());
    EXPECT_NE(std::string::npos, warning().find(kBadInputName)) << warning();
}

TEST_F(USDMaterialBuilderTest, TheHelpPagesCarryTheBundledReferences)
{
    const QString builderPage = _builder->makeDocumentation(false);
    EXPECT_TRUE(builderPage.contains(QString::fromUtf8("## Promoted parameters"))) << builderPage.toStdString();
    EXPECT_FALSE(builderPage.contains(QString::fromUtf8("Tolerance:"))) << builderPage.toStdString();

    NodePtr texture = create(kImageTexture);
    ASSERT_TRUE(texture != nullptr);
    const QString texturePage = texture->makeDocumentation(false);
    EXPECT_TRUE(texturePage.contains(QString::fromUtf8("Cycles texture `cycles_image_texture`"))) << texturePage.toStdString();

    NodePtr uvTexture = create("preview_UsdUVTexture");
    ASSERT_TRUE(uvTexture != nullptr);
    const QString uvTexturePage = uvTexture->makeDocumentation(false);
    EXPECT_TRUE(uvTexturePage.contains(QString::fromUtf8("USD Preview texture `UsdUVTexture`"))) << uvTexturePage.toStdString();
}

// The presets of the nodes menu: a builder with a surface shader on one Output terminal.
TEST_F(USDMaterialBuilderTest, EveryNewBuilderAndPresetHasOneViewerOnItsOutputNode)
{
    expectOneViewerOn(_builder, _output);
    const std::vector<NodePtr> viewers = graphViewers(_builder);
    ASSERT_EQ(1u, viewers.size());
    EXPECT_NE(viewers.front(), getApp()->getActiveViewerNode()) << "the builder's Viewer became the active viewer";

    const std::pair<const char*, const char*> presets[] = {
        { kPrincipledBsdf, "cycles_surface" },
        { kDwaBaseMaterial, "moonray_surface" },
        { "mtlx_open_pbr_surface", "mtlx_surface" },
        { "mtlx_standard_surface", "mtlx_surface" },
    };
    for (const std::pair<const char*, const char*>& preset : presets) {
        const NodePtr builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        ASSERT_TRUE(bool(builder));
        const NodePtr output = builderOutput(builder);
        const NodePtr surface = createShaderNode(getApp(), preset.first, builderGraph(builder));
        ASSERT_TRUE(output && surface) << preset.first;
        ASSERT_TRUE(connectShaderPort(surface, output, preset.second)) << preset.first;
        expectOneViewerOn(builder, output);
    }
}

TEST_F(USDMaterialBuilderTest, ANewShaderGroupHasOneViewerOnItsGroupOutput)
{
    const NodePtr group = create(PLUGINID_NATRON_SHADERGROUP);
    ASSERT_TRUE(bool(group));
    expectOneViewerOn(group, firstNodeOf(group, PLUGINID_NATRON_SHADERGROUPOUTPUT));
    expectOneViewerOn(_builder, _output);
}

TEST_F(USDMaterialBuilderTest, TheViewerCannotBeDeletedDuplicatedOrJoinedByAnother)
{
    const std::vector<NodePtr> viewers = graphViewers(_builder);
    ASSERT_EQ(1u, viewers.size());
    const NodePtr viewer = viewers.front();
    EXPECT_FALSE(NetworkBuilder::isUserDeletable(viewer));
    EXPECT_TRUE(NetworkBuilder::isUserDeletable(create(kPrincipledBsdf)));

    const NetworkBuilder* builder = dynamic_cast<const NetworkBuilder*>(_graph.get());
    ASSERT_TRUE(builder != nullptr);
    std::string reason;
    EXPECT_TRUE(builder->refusesNewNode(PLUGINID_NATRON_VIEWER, &reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(create(PLUGINID_NATRON_VIEWER)) << "the builder took a second Viewer";

    const Serialization::ClipboardSerialization copied = copyToClipboard(viewer);
    ASSERT_EQ(1u, copied.nodes.size());
    EXPECT_FALSE(pasteSerializedNode(getApp(), copied.nodes.front(), _graph)) << "the builder took a duplicate of its Viewer";
    expectOneViewerOn(_builder, _output);

    const NodePtr projectViewer = createShaderNode(getApp(), PLUGINID_NATRON_VIEWER, getApp()->getProject());
    ASSERT_TRUE(bool(projectViewer));
    EXPECT_TRUE(NetworkBuilder::isUserDeletable(projectViewer));
    projectViewer->destroyNode(true, false);
}

TEST_F(USDMaterialBuilderTest, CopyAndPasteKeepOneViewerEach)
{
    const Serialization::ClipboardSerialization copied = copyToClipboard(_builder);
    ASSERT_EQ(1u, copied.nodes.size());
    const NodePtr pasted = pasteSerializedNode(getApp(), copied.nodes.front(), getApp()->getProject());
    ASSERT_TRUE(bool(pasted));
    ASSERT_NE(_builder, pasted);
    // Creating a Group from its serialization leaves its nodes to the paste, as the node graph's
    // paste and graph operations recreate them.
    const NodeGroupPtr pastedGraph = std::dynamic_pointer_cast<NodeGroup>(pasted->getEffectInstance());
    ASSERT_TRUE(bool(pastedGraph));
    std::map<std::string, bool> moduleUpdatesProcessed;
    ignore_result(NodeCollection::restoreFromSerialization(copied.nodes.front()->children, pastedGraph, true, &moduleUpdatesProcessed));

    expectOneViewerOn(pasted, builderOutput(pasted));
    expectOneViewerOn(_builder, _output);
}

TEST_F(USDMaterialBuilderTest, SaveAndLoadKeepOneViewer)
{
    const std::string builderName = _builder->getFullyQualifiedName();
    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("viewer.ntpz"), &yaml));
    _output.reset();
    _graph.reset();
    _builder.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("viewer.ntpz")));
    _builder = project->getNodeByFullySpecifiedName(builderName);
    ASSERT_TRUE(bool(_builder));
    _graph = builderGraph(_builder);
    _output = builderOutput(_builder);
    expectOneViewerOn(_builder, _output);
}

TEST_F(USDMaterialBuilderTest, ABuilderSavedWithoutAViewerLoadsWithNone)
{
    const std::vector<NodePtr> viewers = graphViewers(_builder);
    ASSERT_EQ(1u, viewers.size());
    viewers.front()->destroyNode(true, false);
    ASSERT_TRUE(graphViewers(_builder).empty());
    const std::string builderName = _builder->getFullyQualifiedName();

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string yaml;
    ASSERT_TRUE(saveProjectBundle(project, tmp, QString::fromUtf8("noviewer.ntpz"), &yaml));
    _output.reset();
    _graph.reset();
    _builder.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(tmp.path() + QLatin1Char('/'), QString::fromUtf8("noviewer.ntpz")));
    _builder = project->getNodeByFullySpecifiedName(builderName);
    ASSERT_TRUE(bool(_builder));
    _graph = builderGraph(_builder);
    _output = builderOutput(_builder);
    EXPECT_TRUE(bool(_output));
    EXPECT_TRUE(graphViewers(_builder).empty()) << "loading gave an old builder a Viewer";
}

TEST_F(USDMaterialBuilderTest, OneUndoRemovesTheBuilderWithItsViewer)
{
    std::shared_ptr<CreationRecorder> recorder = std::make_shared<CreationRecorder>();
    getApp()->setUndoRecorder(recorder);
    NodePtr builder;
    {
        UndoStepGuard step(getApp(), "create");
        builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        recordPythonNodeCreated(builder);
    }
    ASSERT_TRUE(bool(builder));
    const std::vector<NodePtr> viewers = graphViewers(builder);
    ASSERT_EQ(1u, viewers.size());
    EXPECT_EQ(builderGraph(builder), viewers.front()->getGroup());
    EXPECT_EQ(1u, recorder->serial) << "creating the builder took more than one undo step";
    ASSERT_FALSE(recorder->commands.empty());
    for (std::uint64_t serial : recorder->serials) {
        EXPECT_EQ(1u, serial);
    }

    {
        UndoReplayGuard replaying(getApp());
        for (std::vector<UndoCommandPtr>::reverse_iterator it = recorder->commands.rbegin(); it != recorder->commands.rend(); ++it) {
            (*it)->undo();
        }
    }
    EXPECT_FALSE(builder->isActivated()) << "the undo left the builder";
    EXPECT_EQ(builderGraph(builder), viewers.front()->getGroup()) << "the Viewer outlived its builder's removal";
    recorder->commands.clear();
    getApp()->setUndoRecorder(UndoRecorderPtr());
}

TEST_F(USDMaterialBuilderTest, ThePanelOpensOnTheControlsPageAndKeepsTheNodePage)
{
    ASSERT_TRUE(_builder != nullptr);
    const std::vector<std::string> pages = visiblePageLabels(_builder);
    ASSERT_FALSE(pages.empty());
    EXPECT_EQ(std::string("Controls"), pages.front());
    EXPECT_NE(pages.end(), std::find(pages.begin(), pages.end(), std::string(NATRON_PARAMETER_PAGE_NAME_EXTRA)));

    const KnobIPtr exportButton = _builder->getKnobByName("exportAsPyPlug");
    ASSERT_TRUE(exportButton != nullptr);
    const KnobIPtr parent = exportButton->getParentKnob();
    ASSERT_TRUE(parent != nullptr);
    EXPECT_EQ(std::string(NATRON_PARAMETER_PAGE_NAME_EXTRA), parent->getLabel());
}
