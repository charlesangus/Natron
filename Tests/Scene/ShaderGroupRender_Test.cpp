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
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifdef emit
#define NATRON_SHADERGROUPRENDER_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/dataSourceMaterialNetworkInterface.h>
#include <pxr/imaging/hd/material.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/imaging/hd/materialSchema.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/connectableAPI.h>
#include <pxr/usd/usdShade/input.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usdImaging/usdImaging/sceneIndices.h>
#include <pxr/usdImaging/usdImaging/stageSceneIndex.h>
#ifdef NATRON_SHADERGROUPRENDER_TEST_RESTORE_EMIT
#undef NATRON_SHADERGROUPRENDER_TEST_RESTORE_EMIT
#define emit
#endif

#include <gtest/gtest.h>

#include <QString>

#include "Scene/CyclesShaderTestUtils.h"
#include "Scene/CyclesTestUtils.h"
#include "Scene/MoonRayShaderTestUtils.h"
#include "Scene/ShaderRenderTestUtils.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

/*
 * The same material built twice in a USDMaterialBuilder: flat, then with some of its nodes inside
 * Groups, authored as NodeGraphs. Each renderer renders the grouped network as it renders the flat
 * one, and the automatic preview translates both to the same preview surface.
 */

namespace {
const char* const kSphere = "/World/Sphere";
const char* const kTexture = NATRON_TESTS_FIXTURES_DIR "/moonray-texture.png";
const char* const kLooksCycles = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-looks-sphere.usda";
const char* const kLooksMoonRay = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-looks-sphere.usda";
const int kLookSize = 64;
const int kCyclesSamples = 16;
const int kMoonRaySamples = 4;
const char* const kStormDisplayName = "GL";
// Sampling is seeded and the shading is the same, so the two renders differ by less than an edit
// of the network makes them.
const double kSameDifference = 0.005;
const double kRoughness = 0.4;
const double kMix = 0.3;

// The node's warning or error; an info message only notes an approximated input.
std::string
warningOf(const NodePtr& node)
{
    QString message;
    int type = (int)eMessageTypeInfo;

    if (!node->hasPersistentMessage()) {
        return std::string();
    }
    node->getPersistentMessage(&message, &type, false);

    return (type == (int)eMessageTypeInfo) ? std::string() : message.toStdString();
}

// What the delegate warned of rendering grouped that it did not rendering flat.
std::string
newDelegateWarnings(const ShaderRenderTestUtils::ShaderRender& grouped,
                    const ShaderRenderTestUtils::ShaderRender& flat)
{
    const std::set<std::string> known(flat.delegateWarnings.begin(), flat.delegateWarnings.end());
    std::string ret;

    for (const std::string& message : grouped.delegateWarnings) {
        if (!known.count(message)) {
            ret += message + "\n";
        }
    }

    return ret;
}

class StormShaderTest
    : public ShaderRenderTestUtils::ShaderRenderTest {
protected:
    StormShaderTest()
        : ShaderRenderTest(kRenderDelegateStormId)
    {
    }

    virtual std::map<std::string, PXR_NS::VtValue> rendererSettings() const OVERRIDE
    {
        return std::map<std::string, PXR_NS::VtValue>();
    }
};

// The nodes of the material bound to a prim in Hydra, under one render context.
struct HydraNetwork {
    bool found = false;
    std::string surfaceType;
    std::multiset<std::string> nodeTypes;
};

template <class Base>
class GroupRenderTest
    : public Base {
protected:
    static NodeCollectionPtr collectionOf(const NodePtr& node)
    {
        return node ? std::dynamic_pointer_cast<NodeCollection>(node->getEffectInstance()) : NodeCollectionPtr();
    }

    static ShaderGroup* groupOf(const NodePtr& node)
    {
        return node ? dynamic_cast<ShaderGroup*>(node->getEffectInstance().get()) : nullptr;
    }

    static NodePtr onlyNodeOf(const NodePtr& group,
                              const std::string& pluginId)
    {
        NodePtr found;
        const NodeCollectionPtr collection = collectionOf(group);
        if (!collection) {
            return found;
        }
        for (const NodePtr& node : collection->getNodes()) {
            if (node->getPluginID() == pluginId) {
                if (found) {
                    return NodePtr();
                }
                found = node;
            }
        }

        return found;
    }

    static bool setPortName(const NodePtr& connector,
                            const std::string& name)
    {
        const KnobStringPtr knob = connector ? std::dynamic_pointer_cast<KnobString>(connector->getKnobByName(kShaderGroupParamPortName)) : KnobStringPtr();
        EXPECT_TRUE(bool(knob)) << "no Port Name to name " << name;
        if (!knob) {
            return false;
        }
        knob->setValue(name);

        return true;
    }

    NodePtr createIn(const NodeCollectionPtr& collection,
                     const std::string& pluginId)
    {
        NodePtr node = createShaderNode(this->getApp(), pluginId, collection);
        EXPECT_TRUE(bool(node)) << "no shader node " << pluginId;

        return node;
    }

    // A node of the MaterialX library in collection set to its variant type, or to its first for an
    // empty type.
    NodePtr mtlxIn(const NodeCollectionPtr& collection,
                   const std::string& node,
                   const std::string& type)
    {
        NodePtr created = createIn(collection, mtlxPluginId(std::string(), node));
        if (!created || type.empty()) {
            return created;
        }
        NetworkNode* effect = shaderEffect(created);
        const std::vector<MtlxNodeVariant>* variants = effect ? findMtlxNodeVariants(effect->layout().pluginId) : nullptr;
        KnobChoicePtr typeKnob = std::dynamic_pointer_cast<KnobChoice>(created->getKnobByName(kMtlxShaderNodeParamType));
        for (std::size_t i = 0; variants && typeKnob && (i < variants->size()); ++i) {
            if ((*variants)[i].type == type) {
                typeKnob->setValue((int)i);

                return created;
            }
        }
        ADD_FAILURE() << node << " has no " << type << " variant";

        return NodePtr();
    }

    /**
     * @brief A Group in the builder's graph whose own Group Input and Group Output, unwired, are
     * named input and output; their Types follow what they are wired to.
     **/
    NodePtr group(const std::string& input,
                  const std::string& output,
                  NodePtr* groupInput,
                  NodePtr* groupOutput)
    {
        NodePtr created = createIn(this->_graph, PLUGINID_NATRON_SHADERGROUP);
        *groupInput = onlyNodeOf(created, PLUGINID_NATRON_SHADERGROUPINPUT);
        *groupOutput = onlyNodeOf(created, PLUGINID_NATRON_SHADERGROUPOUTPUT);
        EXPECT_TRUE(created && *groupInput && *groupOutput) << "a new Group holds no Group Input and Group Output";
        if (!created || !*groupInput || !*groupOutput) {
            return NodePtr();
        }
        (void)(*groupOutput)->disconnectInput(0);
        if (!setPortName(*groupInput, input) || !setPortName(*groupOutput, output)) {
            return NodePtr();
        }

        return created;
    }

    NodePtr addGroupInput(const NodePtr& group,
                          const std::string& name)
    {
        NodePtr created = createIn(collectionOf(group), PLUGINID_NATRON_SHADERGROUPINPUT);

        return (created && setPortName(created, name)) ? created : NodePtr();
    }

    // The index of the Group's input port; -1, after a gtest failure, when it has none.
    static int groupPort(const NodePtr& group,
                         const std::string& port)
    {
        const ShaderGroup* effect = groupOf(group);
        const std::vector<std::string> ports = effect ? effect->getPorts() : std::vector<std::string>();
        const std::vector<std::string>::const_iterator it = std::find(ports.begin(), ports.end(), port);
        if (it == ports.end()) {
            ADD_FAILURE() << "the Group has no input " << port;

            return -1;
        }

        return (int)(it - ports.begin());
    }

    static bool connectToGroup(const NodePtr& upstream,
                               const std::string& output,
                               const NodePtr& group,
                               const std::string& port)
    {
        const int inputNb = groupPort(group, port);
        std::string reason;
        const bool connected = (inputNb >= 0) && groupOf(group)->connectPort(inputNb, upstream, output, &reason);
        EXPECT_TRUE(connected) << upstream->getPluginID() << "." << output << " does not connect to the Group's " << port << ": " << reason;

        return connected;
    }

    // Sets the value the Group's unconnected input port holds, as its panel control does.
    static bool setGroupValue(const NodePtr& group,
                              const std::string& port,
                              double value)
    {
        const int inputNb = groupPort(group, port);
        const ShaderGroup* effect = groupOf(group);
        KnobIPtr knob = (inputNb >= 0) ? effect->getInputControl(inputNb) : KnobIPtr();
        if (!knob && (inputNb >= 0)) {
            const ShaderGroupInputNode* connector = effect->getShaderGroupInput(inputNb);
            knob = connector ? connector->getValueKnob() : KnobIPtr();
        }
        KnobDoubleBase* number = dynamic_cast<KnobDoubleBase*>(knob.get());
        EXPECT_TRUE(number != nullptr) << "the Group's " << port << " holds no number";
        if (!number) {
            return false;
        }
        number->setValue(value, ViewSpec::all(), 0);

        return true;
    }

    // Renders, without a warning of the USDRender node or of the builder; false after a gtest failure.
    bool renderClean(ShaderRenderTestUtils::ShaderRender* rendered)
    {
        if (!this->render(rendered)) {
            return false;
        }
        EXPECT_TRUE(rendered->warning.empty()) << rendered->warning;
        EXPECT_TRUE(warningOf(this->_builder).empty()) << warningOf(this->_builder);

        return true;
    }

    // The grouped render shows what the flat one does, with nothing new for the delegate to warn of.
    static void expectSameRender(const ShaderRenderTestUtils::ShaderRender& grouped,
                                 const ShaderRenderTestUtils::ShaderRender& flat)
    {
        EXPECT_LT(ShaderRenderTestUtils::meanDifference(grouped, flat), kSameDifference);
        EXPECT_EQ(std::string(), newDelegateWarnings(grouped, flat));
    }

    PXR_NS::UsdStageRefPtr composeBuilder()
    {
        ScenePayload payload;
        std::string error;

        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  this->_builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;

        return SceneOps::compose(payload);
    }

    /**
     * @brief The builder's preview surface, input by input: the value it holds, or the file of the
     * texture feeding it and the output read. Texture prims are named after their nodes, which the
     * two networks name differently, so they are left out.
     **/
    std::map<std::string, std::string> previewSurface()
    {
        std::map<std::string, std::string> ret;
        const PXR_NS::UsdStageRefPtr stage = composeBuilder();
        const PXR_NS::UsdShadeShader surface(stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(std::string(ShaderRenderTestUtils::kMaterialPath) + "/preview/PreviewSurface")) : PXR_NS::UsdPrim());
        EXPECT_TRUE(bool(surface)) << "the material has no preview surface";
        if (!surface) {
            return ret;
        }
        for (const PXR_NS::UsdShadeInput& input : surface.GetInputs()) {
            PXR_NS::UsdShadeConnectableAPI source;
            PXR_NS::TfToken sourceName;
            PXR_NS::UsdShadeAttributeType sourceType;
            std::ostringstream text;
            if (input.GetConnectedSource(&source, &sourceName, &sourceType)) {
                PXR_NS::SdfAssetPath file;
                const PXR_NS::UsdShadeInput fileInput = PXR_NS::UsdShadeShader(source.GetPrim()).GetInput(PXR_NS::TfToken("file"));
                (void)(fileInput && fileInput.Get(&file));
                text << "texture " << file.GetAssetPath() << " ." << sourceName.GetString();
            } else {
                PXR_NS::VtValue value;
                (void)input.Get(&value);
                text << value;
            }
            ret[input.GetBaseName().GetString()] = text.str();
        }

        return ret;
    }

    // The network, in renderContext, of the material bound to prim as UsdImaging hands it to Hydra.
    HydraNetwork hydraNetwork(const char* prim,
                              const char* renderContext)
    {
        HydraNetwork ret;
        const NodePtr settings = this->_render->getInput(0);
        const NodePtr assign = settings ? settings->getInput(0) : NodePtr();
        EXPECT_TRUE(assign != nullptr);
        if (!assign) {
            return ret;
        }
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, assign->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        EXPECT_TRUE(lease.isValid()) << error;
        const PXR_NS::UsdStageRefPtr stage = lease.isValid() ? lease.getStage() : PXR_NS::UsdStageRefPtr();
        const PXR_NS::UsdPrim bound = stage ? stage->GetPrimAtPath(PXR_NS::SdfPath(prim)) : PXR_NS::UsdPrim();
        const PXR_NS::UsdShadeMaterial material = bound ? PXR_NS::UsdShadeMaterialBindingAPI(bound).ComputeBoundMaterial() : PXR_NS::UsdShadeMaterial();
        EXPECT_TRUE(bool(material)) << prim << " has no bound material";
        if (!material) {
            return ret;
        }
        const PXR_NS::SdfPath materialPath = material.GetPath();
        const PXR_NS::UsdImagingSceneIndices indices = PXR_NS::UsdImagingCreateSceneIndices(PXR_NS::UsdImagingCreateSceneIndicesInfo());
        indices.stageSceneIndex->SetStage(stage);
        indices.stageSceneIndex->ApplyPendingUpdates();
        const PXR_NS::HdSceneIndexPrim hydraPrim = indices.finalSceneIndex->GetPrim(materialPath);
        const PXR_NS::HdContainerDataSourceHandle container = hydraPrim.dataSource ? PXR_NS::HdContainerDataSource::Cast(hydraPrim.dataSource->Get(PXR_NS::HdMaterialSchemaTokens->material)) : PXR_NS::HdContainerDataSourceHandle();
        const PXR_NS::HdContainerDataSourceHandle network = container ? PXR_NS::HdContainerDataSource::Cast(container->Get(PXR_NS::TfToken(renderContext))) : PXR_NS::HdContainerDataSourceHandle();
        if (network) {
            PXR_NS::HdDataSourceMaterialNetworkInterface read(materialPath, network, PXR_NS::HdContainerDataSourceHandle());
            const std::pair<bool, PXR_NS::HdMaterialNetworkInterface::InputConnection> surface = read.GetTerminalConnection(PXR_NS::HdMaterialTerminalTokens->surface);
            ret.found = surface.first;
            if (surface.first) {
                ret.surfaceType = read.GetNodeType(surface.second.upstreamNodeName).GetString();
            }
            for (const PXR_NS::TfToken& node : read.GetNodeNames()) {
                ret.nodeTypes.insert(read.GetNodeType(node).GetString());
            }
        }
        indices.stageSceneIndex->SetStage(PXR_NS::UsdStageRefPtr());

        return ret;
    }

    /**
     * @brief An image on the base colour of an open_pbr_surface, mixed with a second, blue one
     * when mix is set, on the MaterialX surface terminal; the image is in a Group, and so is the
     * mix when grouped. False after a gtest failure.
     **/
    bool buildMtlx(bool grouped,
                   bool mix)
    {
        NodePtr surface = mtlxIn(this->_graph, "open_pbr_surface", std::string());
        if (!surface) {
            return false;
        }
        NodePtr textures;
        NodePtr groupInput;
        NodePtr groupOutput;
        if (grouped) {
            textures = group("unused", "colour", &groupInput, &groupOutput);
            if (!textures) {
                return false;
            }
        }
        NodePtr image = mtlxIn(grouped ? collectionOf(textures) : this->_graph, "image", "color3");
        if (!image || !this->setText(image, "file", kTexture)) {
            return false;
        }
        if (grouped) {
            if (!this->connect(image, std::string(), groupOutput, kShaderGroupValuePort) || !this->connect(textures, "colour", surface, "base_color")) {
                return false;
            }
        } else if (!this->connect(image, std::string(), surface, "base_color")) {
            return false;
        }
        if (!mix) {
            return this->connectTerminal(surface, std::string(), "mtlx_surface");
        }
        NodePtr blue = mtlxIn(this->_graph, "open_pbr_surface", std::string());
        if (!blue || !this->set(blue, "base_color", { 0.1, 0.3, 0.8 })) {
            return false;
        }
        if (!grouped) {
            NodePtr mixer = mtlxIn(this->_graph, "mix", "surfaceshader");

            return mixer && this->set(mixer, "mix", { kMix }) && this->connect(surface, std::string(), mixer, "fg")
                && this->connect(blue, std::string(), mixer, "bg") && this->connectTerminal(mixer, std::string(), "mtlx_surface");
        }
        NodePtr amount;
        NodePtr out;
        NodePtr mixGroup = group("amount", "out", &amount, &out);
        NodePtr fg = mixGroup ? addGroupInput(mixGroup, "fg") : NodePtr();
        NodePtr bg = mixGroup ? addGroupInput(mixGroup, "bg") : NodePtr();
        NodePtr mixer = mixGroup ? mtlxIn(collectionOf(mixGroup), "mix", "surfaceshader") : NodePtr();

        return fg && bg && mixer && this->connect(fg, std::string(), mixer, "fg") && this->connect(bg, std::string(), mixer, "bg")
            && this->connect(amount, std::string(), mixer, "mix") && this->connect(mixer, std::string(), out, kShaderGroupValuePort)
            && connectToGroup(surface, std::string(), mixGroup, "fg") && connectToGroup(blue, std::string(), mixGroup, "bg")
            && setGroupValue(mixGroup, "amount", kMix) && this->connectTerminal(mixGroup, "out", "mtlx_surface");
    }

    // Renders the MaterialX network flat, then grouped in place of it: both render the same.
    void expectMtlxGroupsRenderFlat(bool mix)
    {
        ASSERT_TRUE(buildMtlx(false, mix));
        ShaderRenderTestUtils::ShaderRender flat;
        ASSERT_TRUE(renderClean(&flat));

        ASSERT_TRUE(this->disconnectTerminal("mtlx_surface"));
        ASSERT_TRUE(buildMtlx(true, mix));
        ShaderRenderTestUtils::ShaderRender grouped;
        ASSERT_TRUE(renderClean(&grouped));
        expectSameRender(grouped, flat);
    }
};

template <class Base>
class MtlxGroupRenderTest
    : public GroupRenderTest<Base> {
protected:
    explicit MtlxGroupRenderTest(const char* fixture)
        : _fixture(fixture)
    {
    }

    bool buildLook()
    {
        this->_size = kLookSize;

        return this->buildGraph(_fixture, kSphere);
    }

    const char* const _fixture;
};
} // anon namespace

class ShaderGroupRenderCyclesMtlxTest
    : public MtlxGroupRenderTest<CyclesShaderTestUtils::CyclesShaderTest> {
protected:
    ShaderGroupRenderCyclesMtlxTest()
        : MtlxGroupRenderTest(kLooksCycles)
    {
    }

    virtual void SetUp() OVERRIDE
    {
        MtlxGroupRenderTest::SetUp();
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(kCyclesSamples));
    }
};

class ShaderGroupRenderMoonRayMtlxTest
    : public MtlxGroupRenderTest<MoonRayShaderTestUtils::MoonRayShaderTest> {
protected:
    ShaderGroupRenderMoonRayMtlxTest()
        : MtlxGroupRenderTest(kLooksMoonRay)
    {
    }

    virtual void SetUp() OVERRIDE
    {
        MtlxGroupRenderTest::SetUp();
        std::map<std::string, PXR_NS::VtValue> settings = MoonRayShaderTestUtils::pixelSamples(kMoonRaySamples);
        // Each pixel sample fans out into light x bsdf samples, which dominates the render time.
        settings["moonray:sceneVariable:light_samples"] = PXR_NS::VtValue(1);
        settings["moonray:sceneVariable:bsdf_samples"] = PXR_NS::VtValue(1);
        settings["moonray:sceneVariable:max_depth"] = PXR_NS::VtValue(4);
        HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    }
};

class ShaderGroupRenderStormMtlxTest
    : public MtlxGroupRenderTest<StormShaderTest> {
protected:
    ShaderGroupRenderStormMtlxTest()
        : MtlxGroupRenderTest(kLooksCycles)
    {
    }
};

class ShaderGroupRenderCyclesTest
    : public GroupRenderTest<CyclesShaderTestUtils::CyclesShaderTest> {
protected:
    /**
     * @brief A principled BSDF with an image texture on its base colour and kRoughness for its
     * roughness, on the Cycles surface terminal. Grouped, both nodes are in a Group whose output
     * goes to the terminal, and the roughness is the value of its Group Input. False after a gtest
     * failure.
     **/
    bool build(bool grouped)
    {
        NodePtr look;
        NodePtr rough;
        NodePtr out;
        if (grouped) {
            look = group("rough", "shader", &rough, &out);
            if (!look) {
                return false;
            }
        }
        const NodeCollectionPtr collection = grouped ? collectionOf(look) : _graph;
        NodePtr texture = createIn(collection, "cycles_image_texture");
        NodePtr bsdf = createIn(collection, "cycles_principled_bsdf");
        if (!texture || !bsdf || !setText(texture, "filename", kTexture) || !connect(texture, "color", bsdf, "base_color")) {
            return false;
        }
        if (!grouped) {
            return set(bsdf, "roughness", { kRoughness }) && connectTerminal(bsdf, "BSDF", "cycles_surface");
        }

        return connect(rough, std::string(), bsdf, "roughness") && setGroupValue(look, "rough", kRoughness)
            && connect(bsdf, "BSDF", out, kShaderGroupValuePort) && connectTerminal(look, "shader", "cycles_surface");
    }
};

class ShaderGroupRenderMoonRayTest
    : public GroupRenderTest<MoonRayShaderTestUtils::MoonRayShaderTest> {
protected:
    // As ShaderGroupRenderCyclesTest::build(), with an ImageMap on the albedo of a DwaBaseMaterial.
    bool build(bool grouped)
    {
        NodePtr look;
        NodePtr rough;
        NodePtr out;
        if (grouped) {
            look = group("rough", "material", &rough, &out);
            if (!look) {
                return false;
            }
        }
        const NodeCollectionPtr collection = grouped ? collectionOf(look) : _graph;
        NodePtr image = createIn(collection, "ImageMap");
        NodePtr dwa = createIn(collection, "DwaBaseMaterial");
        if (!image || !dwa || !setText(image, "texture", kTexture) || !connect(image, "out", dwa, "albedo")) {
            return false;
        }
        if (!grouped) {
            return set(dwa, "roughness", { kRoughness }) && connectTerminal(dwa, "out", "moonray_surface");
        }

        return connect(rough, std::string(), dwa, "roughness") && setGroupValue(look, "rough", kRoughness)
            && connect(dwa, "out", out, kShaderGroupValuePort) && connectTerminal(look, "material", "moonray_surface");
    }
};

TEST_F(ShaderGroupRenderCyclesMtlxTest, AGroupedOpenPBRNetworkWithAMixRendersAsTheFlatOne)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildLook());
    expectMtlxGroupsRenderFlat(true);
}

// MoonRay's MaterialX backend has no mix of surface shaders, so the network is left without one.
TEST_F(ShaderGroupRenderMoonRayMtlxTest, AGroupedOpenPBRNetworkRendersAsTheFlatOne)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildLook());
    expectMtlxGroupsRenderFlat(false);
}

// Storm compiles the mtlx network itself: past the NodeGraphs, it gets the nodes the flat network
// gives it, with the mix on its surface terminal.
TEST_F(ShaderGroupRenderStormMtlxTest, AGroupedOpenPBRNetworkReachesStormAsTheFlatOne)
{
    EXPECT_TRUE(MtlxSceneIndex::makeBackend(kStormDisplayName) == nullptr);
    ASSERT_TRUE(buildLook());
    ASSERT_TRUE(buildMtlx(false, true));
    const HydraNetwork flat = hydraNetwork(kSphere, "mtlx");
    ASSERT_TRUE(flat.found) << "the flat network has no mtlx surface terminal in Hydra";
    EXPECT_EQ("ND_mix_surfaceshader", flat.surfaceType);

    ASSERT_TRUE(disconnectTerminal("mtlx_surface"));
    ASSERT_TRUE(buildMtlx(true, true));
    const HydraNetwork grouped = hydraNetwork(kSphere, "mtlx");
    ASSERT_TRUE(grouped.found) << "the grouped network has no mtlx surface terminal in Hydra";
    EXPECT_EQ(flat.surfaceType, grouped.surfaceType);
    EXPECT_EQ(flat.nodeTypes, grouped.nodeTypes);
    for (const char* nodeDef : { "ND_image_color3", "ND_open_pbr_surface_surfaceshader" }) {
        EXPECT_TRUE(grouped.nodeTypes.count(nodeDef) != 0) << "the grouped network has no " << nodeDef << " node in Hydra";
    }
    EXPECT_TRUE(warningOf(_builder).empty()) << warningOf(_builder);
}

// The Group's output on the surface terminal reaches Cycles as the BSDF it carries, and the
// preview looks through the Group to the texture and the Group Input's value.
TEST_F(ShaderGroupRenderCyclesTest, AGroupedNativeNetworkRendersAndPreviewsAsTheFlatOne)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(CyclesShaderTestUtils::kPlaneFixture, ShaderRenderTestUtils::kPlane));
    ASSERT_TRUE(build(false));
    ShaderRenderTestUtils::ShaderRender flat;
    ASSERT_TRUE(renderClean(&flat));
    const std::map<std::string, std::string> flatPreview = previewSurface();
    ASSERT_EQ(1u, flatPreview.count("diffuseColor"));
    EXPECT_EQ(0u, flatPreview.at("diffuseColor").find("texture ")) << flatPreview.at("diffuseColor");

    ASSERT_TRUE(disconnectTerminal("cycles_surface"));
    ASSERT_TRUE(build(true));
    ShaderRenderTestUtils::ShaderRender grouped;
    ASSERT_TRUE(renderClean(&grouped));
    expectSameRender(grouped, flat);
    EXPECT_EQ(flatPreview, previewSurface());
}

TEST_F(ShaderGroupRenderMoonRayTest, AGroupedNativeNetworkRendersAndPreviewsAsTheFlatOne)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildGraph(MoonRayShaderTestUtils::kPlaneFixture, ShaderRenderTestUtils::kPlane));
    ASSERT_TRUE(build(false));
    ShaderRenderTestUtils::ShaderRender flat;
    ASSERT_TRUE(renderClean(&flat));
    const std::map<std::string, std::string> flatPreview = previewSurface();
    ASSERT_EQ(1u, flatPreview.count("diffuseColor"));
    EXPECT_EQ(0u, flatPreview.at("diffuseColor").find("texture ")) << flatPreview.at("diffuseColor");

    ASSERT_TRUE(disconnectTerminal("moonray_surface"));
    ASSERT_TRUE(build(true));
    ShaderRenderTestUtils::ShaderRender grouped;
    ASSERT_TRUE(renderClean(&grouped));
    expectSameRender(grouped, flat);
    EXPECT_EQ(flatPreview, previewSurface());
}
