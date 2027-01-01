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
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxTranslator.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/RendererSupport.h"
#include "Engine/Nodes/Scene/Shaders/ShaderPlaceholder.h"
#include "Engine/Nodes/Scene/USDEditMaterial.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

#ifdef emit
#define NATRON_RENDERERSUPPORT_TEST_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/materialNetwork2Interface.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#ifdef NATRON_RENDERERSUPPORT_TEST_RESTORE_EMIT
#undef NATRON_RENDERERSUPPORT_TEST_RESTORE_EMIT
#define emit
#endif

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

// Weighs both sides of the mix, where the test is about the nodes on both.
const float kMixWeight = 0.5f;

// What the installed MoonRay shaders would contribute, without needing MoonRay. The check cannot see
// the helper classes an expansion builds from, so those a heighttonormal with no height needs are
// here: its default texcoord flips v with a vector2 multiply, and its flat normal is a constant.
const std::set<std::string>&
moonRayClasses()
{
    static const std::set<std::string> classes = {
        "ND_extract_vector3", "ND_constant_float", "ND_normalmap_float", "ND_position_vector3", "ND_normal_vector3",
        "ND_tangent_vector3", "ND_bitangent_vector3", "ND_texcoord_vector2", "ND_geompropvalue_float",
        "ND_multiply_float", "ND_image_color3", "ND_tiledimage_color3", "ND_constant_color3",
        "ND_multiply_vector2", "ND_constant_vector3"
    };

    return classes;
}

// The installed classes once MoonRay's closure shaders are among them.
std::set<std::string>
moonRayClassesWithClosures()
{
    std::set<std::string> classes = moonRayClasses();
    classes.insert({ "ND_surface", "ND_mix_bsdf", "ND_oren_nayar_diffuse_bsdf", "ND_dielectric_bsdf" });

    return classes;
}

class RendererSupportTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        _graph = builderGraph(_builder);
        _output = builderOutput(_builder);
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

    NodePtr createMtlx(const std::string& node,
                       const std::string& type = std::string())
    {
        NodePtr created = createShaderNode(getApp(), mtlxPluginId(std::string(), node), _graph);
        if (!created || type.empty()) {
            return created;
        }
        MtlxShaderNode* effect = dynamic_cast<MtlxShaderNode*>(created->getEffectInstance().get());
        const std::vector<MtlxNodeVariant>* variants = effect ? findMtlxNodeVariants(effect->layout().pluginId) : nullptr;
        const KnobChoicePtr typeKnob = std::dynamic_pointer_cast<KnobChoice>(created->getKnobByName(kMtlxShaderNodeParamType));
        for (std::size_t i = 0; variants && typeKnob && (i < variants->size()); ++i) {
            if ((*variants)[i].type == type) {
                typeKnob->setValue((int)i);

                return created;
            }
        }

        return NodePtr();
    }

    // Connects and records the connection, for network() to repeat.
    bool connect(const NodePtr& upstream,
                 const NodePtr& downstream,
                 const std::string& port)
    {
        NetworkNode* effect = shaderEffect(downstream);
        if (!effect || !effect->showPort(port) || !connectShaderPort(upstream, downstream, port)) {
            return false;
        }
        _wires.push_back(Wire { upstream, downstream, port });

        return true;
    }

    // surface <- mix(glossy, diffuse), diffuse's normal <- heighttonormal, as a Blender export has it.
    void buildBlenderShape(float weight)
    {
        _surface = createMtlx("surface");
        _mix = createMtlx("mix", "bsdf");
        _diffuse = createMtlx("oren_nayar_diffuse_bsdf");
        _glossy = createMtlx("dielectric_bsdf");
        _height = createMtlx("heighttonormal", "vector3");
        ASSERT_TRUE(_surface && _mix && _diffuse && _glossy && _height);
        ASSERT_TRUE(connectShaderPort(_surface, _output, "mtlx_surface"));
        ASSERT_TRUE(connect(_mix, _surface, "bsdf"));
        ASSERT_TRUE(connect(_glossy, _mix, "fg"));
        ASSERT_TRUE(connect(_diffuse, _mix, "bg"));
        ASSERT_TRUE(connect(_height, _diffuse, "normal"));
        const KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(_mix->getKnobByName("mix"));
        ASSERT_TRUE(bool(knob));
        knob->setValue(weight);
        _weight = weight;
    }

    // A blur feeding reader's port: MoonRay rejects its category whatever shaders it has.
    void addBlur(const NodePtr& reader,
                 const std::string& port)
    {
        _blur = createMtlx("blur", "color3");
        ASSERT_TRUE(bool(_blur));
        ASSERT_TRUE(connect(_blur, reader, port));
    }

    static SdfPath pathOf(const NodePtr& node)
    {
        return SdfPath("/Mat/" + node->getScriptName_mt_safe());
    }

    // The recorded network as translate() reads it.
    HdMaterialNetwork2 network() const
    {
        HdMaterialNetwork2 network;
        for (const Wire& wire : _wires) {
            for (const NodePtr& node : { wire.from, wire.to }) {
                network.nodes[pathOf(node)].nodeTypeId = TfToken(shaderEffect(node)->getShaderId());
            }
            network.nodes[pathOf(wire.to)].inputConnections[TfToken(wire.port)] = { HdMaterialConnection2 { pathOf(wire.from), TfToken("out") } };
        }
        network.nodes[pathOf(_mix)].parameters[TfToken("mix")] = VtValue(_weight);
        network.terminals[TfToken("surface")] = HdMaterialConnection2 { pathOf(_surface), TfToken("out") };

        return network;
    }

    MtlxTranslation translate(const MtlxBackend& backend) const
    {
        HdMaterialNetwork2 hd = network();
        HdMaterialNetwork2Interface networkInterface(SdfPath("/Mat"), &hd);

        return MtlxTranslator(backend).translate(&networkInterface);
    }

    static std::set<std::string> failedPaths(const MtlxTranslation& translation)
    {
        std::set<std::string> failed;
        for (const MtlxUntranslatable& entry : translation.untranslatable) {
            failed.insert(entry.node);
        }

        return failed;
    }

    static std::string describeFailures(const MtlxTranslation& translation)
    {
        std::string text;
        for (const MtlxUntranslatable& entry : translation.untranslatable) {
            text += entry.node + ": " + entry.detail + "\n";
        }

        return text;
    }

    const NetworkBuilder& builder() const
    {
        return *dynamic_cast<const NetworkBuilder*>(_builder->getEffectInstance().get());
    }

    static std::set<NodePtr> nodesOf(const std::vector<RendererSupport::UnsupportedNode>& found)
    {
        std::set<NodePtr> nodes;
        for (const RendererSupport::UnsupportedNode& entry : found) {
            nodes.insert(entry.node);
        }

        return nodes;
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
    NodePtr _surface;
    NodePtr _mix;
    NodePtr _diffuse;
    NodePtr _glossy;
    NodePtr _height;
    NodePtr _blur;

    struct Wire {
        NodePtr from;
        NodePtr to;
        std::string port;
    };
    std::vector<Wire> _wires;
    float _weight = 0.f;
};

} // namespace

TEST_F(RendererSupportTest, ChoicesAreNoneThenTheRegisteredBackends)
{
    const std::vector<std::string> choices = RendererSupport::checkRendererChoices();
    const std::vector<std::string> registered = MtlxSceneIndex::registeredRenderers();

    ASSERT_EQ(registered.size() + 1, choices.size());
    EXPECT_EQ(std::string(kRendererSupportNone), choices.front());
    EXPECT_TRUE(std::equal(registered.begin(), registered.end(), choices.begin() + 1));
    EXPECT_FALSE(registered.empty());
}

TEST_F(RendererSupportTest, MoonRayWithoutClosureShadersMarksTheBsdfMixButNotHeightToNormal)
{
    buildBlenderShape(kMixWeight);
    const std::shared_ptr<const MtlxBackend> backend = mtlxMoonRayBackend(moonRayClasses());

    const std::set<NodePtr> marked = nodesOf(RendererSupport::findUnsupportedNodes(builder(), *backend));

    EXPECT_EQ(1u, marked.count(_mix));
    EXPECT_EQ(0u, marked.count(_height));
    EXPECT_EQ(0u, marked.count(_surface));
}

TEST_F(RendererSupportTest, MoonRayWithClosureShadersMarksOnlyWhatItRejects)
{
    buildBlenderShape(kMixWeight);
    addBlur(_diffuse, "color");
    const std::shared_ptr<const MtlxBackend> backend = mtlxMoonRayBackend(moonRayClassesWithClosures());

    const std::set<NodePtr> marked = nodesOf(RendererSupport::findUnsupportedNodes(builder(), *backend));

    EXPECT_EQ(std::set<NodePtr>({ _blur }), marked);
}

// The check judges nodes without their values, so it does not drop what a constant mix switches off.
TEST_F(RendererSupportTest, ANodeBehindAMixAtZeroIsStillMarkedThoughTranslateDropsIt)
{
    buildBlenderShape(0.f);
    addBlur(_glossy, "tint");
    const std::shared_ptr<const MtlxBackend> backend = mtlxMoonRayBackend(moonRayClassesWithClosures());

    const std::set<NodePtr> marked = nodesOf(RendererSupport::findUnsupportedNodes(builder(), *backend));
    const MtlxTranslation translation = translate(*backend);

    EXPECT_EQ(std::set<NodePtr>({ _blur }), marked);
    EXPECT_TRUE(translation.translated()) << describeFailures(translation);
}

TEST_F(RendererSupportTest, CyclesMarksAHeightToNormalThatNoNormalMapReads)
{
    buildBlenderShape(kMixWeight);
    const std::shared_ptr<const MtlxBackend> backend = mtlxCyclesBackend();

    const std::vector<RendererSupport::UnsupportedNode> found = RendererSupport::findUnsupportedNodes(builder(), *backend);

    ASSERT_EQ(1u, found.size());
    EXPECT_TRUE(_height == found.front().node);
    EXPECT_NE(std::string::npos, found.front().reason.find("normalmap"));
}

TEST_F(RendererSupportTest, CyclesAcceptsAHeightToNormalReadByANormalMap)
{
    _surface = createMtlx("surface");
    _diffuse = createMtlx("oren_nayar_diffuse_bsdf");
    _height = createMtlx("heighttonormal", "vector3");
    const NodePtr normalMap = createMtlx("normalmap", "float");
    ASSERT_TRUE(_surface && _diffuse && _height && normalMap);
    ASSERT_TRUE(connectShaderPort(_surface, _output, "mtlx_surface"));
    ASSERT_TRUE(connect(_diffuse, _surface, "bsdf"));
    ASSERT_TRUE(connect(normalMap, _diffuse, "normal"));
    ASSERT_TRUE(connect(_height, normalMap, "in"));

    EXPECT_TRUE(RendererSupport::findUnsupportedNodes(builder(), *mtlxCyclesBackend()).empty());
}

TEST_F(RendererSupportTest, TheResultAgreesWithTranslate)
{
    buildBlenderShape(kMixWeight);
    const struct {
        const char* name;
        std::shared_ptr<const MtlxBackend> backend;
        NodePtr failing;
    } renderers[] = {
        { "Cycles", mtlxCyclesBackend(), _height },
        { "MoonRay", mtlxMoonRayBackend(moonRayClasses()), _mix },
        { "MoonRay with closures", mtlxMoonRayBackend(moonRayClassesWithClosures()), NodePtr() },
    };
    // Every node here has one reader.
    std::map<NodePtr, NodePtr> downstreamOf;
    for (const Wire& wire : _wires) {
        downstreamOf[wire.from] = wire.to;
    }

    for (const auto& renderer : renderers) {
        SCOPED_TRACE(renderer.name);
        const std::set<NodePtr> marked = nodesOf(RendererSupport::findUnsupportedNodes(builder(), *renderer.backend));
        const MtlxTranslation translation = translate(*renderer.backend);
        const std::set<std::string> failed = failedPaths(translation);

        // translate() names nodes by path and stops at the first failure along a path, so a marked
        // node is reported only when nothing downstream of it is marked too.
        for (const NodePtr& node : { _surface, _mix, _diffuse, _glossy, _height }) {
            bool hidden = false;
            for (std::map<NodePtr, NodePtr>::const_iterator it = downstreamOf.find(node); it != downstreamOf.end(); it = downstreamOf.find(it->second)) {
                hidden = hidden || (marked.count(it->second) != 0);
            }
            const std::string path = pathOf(node).GetString();
            const bool isMarked = marked.count(node) != 0;
            EXPECT_EQ(isMarked && !hidden, failed.count(path) != 0) << path;
        }
        if (renderer.failing) {
            EXPECT_EQ(1u, failed.count(pathOf(renderer.failing).GetString())) << describeFailures(translation);
        } else {
            EXPECT_TRUE(failed.empty()) << describeFailures(translation);
        }
    }
}

TEST_F(RendererSupportTest, OpenPbrMarksNothing)
{
    const NodePtr surface = createMtlx("open_pbr_surface");
    ASSERT_TRUE(bool(surface));
    ASSERT_TRUE(connectShaderPort(surface, _output, "mtlx_surface"));

    for (const std::string& renderer : MtlxSceneIndex::registeredRenderers()) {
        if (renderer == kMtlxMoonRayRenderer) {
            continue;
        }
        EXPECT_TRUE(RendererSupport::findUnsupportedNodes(builder(), renderer).empty()) << renderer;
    }
    EXPECT_TRUE(RendererSupport::findUnsupportedNodes(builder(), *mtlxMoonRayBackend(moonRayClasses())).empty());
    EXPECT_TRUE(RendererSupport::findUnsupportedNodes(builder(), std::string(kRendererSupportNone)).empty());
}

TEST_F(RendererSupportTest, APlaceholderIsUnsupportedAndNamesItsShader)
{
    const NodePtr surface = createMtlx("open_pbr_surface");
    const NodePtr placeholder = createShaderNode(getApp(), PLUGINID_NATRON_SHADERPLACEHOLDER, _graph);
    ASSERT_TRUE(surface && placeholder && _output);
    ShaderPlaceholder* effect = dynamic_cast<ShaderPlaceholder*>(placeholder->getEffectInstance().get());
    ASSERT_TRUE(effect != nullptr);
    OutputPortDescriptor out;
    out.name = "out";
    out.type = "color3";
    effect->setPlaceholderShape("/Library/Existing", "ND_custom_vendor_shader", { out });
    ASSERT_TRUE(connect(placeholder, surface, "base_color"));
    ASSERT_TRUE(connectShaderPort(surface, _output, "mtlx_surface"));

    const std::vector<RendererSupport::UnsupportedNode> found = RendererSupport::findUnsupportedNodes(builder(), std::string(kMtlxCyclesRenderer));

    ASSERT_EQ(1u, found.size());
    EXPECT_TRUE(placeholder == found.front().node);
    EXPECT_NE(std::string::npos, found.front().reason.find("ND_custom_vendor_shader"));
}

TEST_F(RendererSupportTest, ChangingTheCheckKnobChangesNeitherTheHashNorTheLayer)
{
    buildBlenderShape(kMixWeight);
    addBlur(_diffuse, "color");
    const KnobChoicePtr check = std::dynamic_pointer_cast<KnobChoice>(_builder->getKnobByName(kRendererSupportParamCheckRenderer));
    ASSERT_TRUE(bool(check));
    USDMaterialBuilder* builderEffect = dynamic_cast<USDMaterialBuilder*>(_builder->getEffectInstance().get());
    ASSERT_TRUE(builderEffect != nullptr);
    const auto evaluate = [this]() {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk,
                  _builder->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error))
            << error;
    };
    evaluate();
    const U64 hash = _builder->getContentHash();
    const U64 authored = builderEffect->getSceneLayerAuthorCount();

    check->setValueFromID(kMtlxMoonRayRenderer, 0);
    const std::vector<RendererSupport::UnsupportedNode> found = builderEffect->refreshRendererCheck();
    evaluate();

    EXPECT_FALSE(found.empty());
    EXPECT_EQ(hash, _builder->getContentHash());
    EXPECT_EQ(authored, builderEffect->getSceneLayerAuthorCount());
    const KnobStringPtr label = std::dynamic_pointer_cast<KnobString>(_builder->getKnobByName(kRendererSupportParamCheckResult));
    ASSERT_TRUE(bool(label));
    EXPECT_FALSE(label->getValue().empty());
}

TEST_F(RendererSupportTest, TheEditNodeHasTheKnobAndItDoesNotChangeItsHash)
{
    const NodePtr edit = createShaderNode(getApp(), PLUGINID_NATRON_USDEDITMATERIAL, getApp()->getProject());
    ASSERT_TRUE(bool(edit));
    const KnobChoicePtr check = std::dynamic_pointer_cast<KnobChoice>(edit->getKnobByName(kRendererSupportParamCheckRenderer));
    ASSERT_TRUE(bool(check));
    EXPECT_EQ(std::string(kRendererSupportNone), check->getActiveEntry().id);
    EXPECT_EQ(std::string("Check Renderer"), check->getLabel());
    const U64 hash = edit->getContentHash();

    check->setValueFromID(kMtlxMoonRayRenderer, 0);

    EXPECT_EQ(hash, edit->getContentHash());
}
