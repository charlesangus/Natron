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
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"
#include "Engine/Nodes/Scene/Shaders/ShaderParameter.h"
#include "Engine/Nodes/Scene/Shaders/ShaderViewAuthoring.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"

#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

NATRON_NAMESPACE_USING
PXR_NAMESPACE_USING_DIRECTIVE

namespace {

const char* const kBuilderPath = "/Wood";
const char* const kViewPath = "/View";

struct Reached {
    UsdPrim prim;
    TfToken output;
};

/**
 * @brief Every shader output attribute reaches through its connections, walking up from each
 * source's inputs.
 **/
void
collectSources(const UsdAttribute& attribute,
               std::vector<Reached>* reached,
               std::set<SdfPath>* visited)
{
    for (const UsdShadeConnectionSourceInfo& source : UsdShadeConnectableAPI::GetConnectedSources(attribute)) {
        reached->push_back(Reached { source.source.GetPrim(), source.sourceName });
        if (!visited->insert(source.source.GetPath()).second) {
            continue;
        }
        for (const UsdShadeInput& input : source.source.GetInputs()) {
            collectSources(input.GetAttr(), reached, visited);
        }
    }
}

bool
reaches(const UsdShadeOutput& output,
        const SdfPath& prim,
        const std::string& name)
{
    std::vector<Reached> reached;
    std::set<SdfPath> visited;

    if (!output) {
        return false;
    }
    collectSources(output.GetAttr(), &reached, &visited);
    for (const Reached& source : reached) {
        if ((source.prim.GetPath() == prim) && (source.output.GetString() == name)) {
            return true;
        }
    }

    return false;
}

class ShaderViewAuthoringTest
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
            primPath->setValue(std::string(kBuilderPath));
        }
    }

    virtual void TearDown() OVERRIDE
    {
        _stage.Reset();
        _edit = SceneLayerEdit();
        _output.reset();
        _graph.reset();
        _builder.reset();
        getApp()->getProject()->reset(false, true);
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    NodePtr create(const std::string& pluginId)
    {
        return createShaderNode(getApp(), pluginId, _graph);
    }

    // A MaterialX node of node name node, set to type when type is not empty.
    NodePtr createMtlx(const std::string& node,
                       const std::string& type = std::string())
    {
        NodePtr created = create(mtlxPluginId(std::string(), node));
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

    // Connects port of downstream, shown first, to upstream's output.
    static bool connect(const NodePtr& upstream,
                        const std::string& output,
                        const NodePtr& downstream,
                        const std::string& port)
    {
        NetworkNode* network = shaderEffect(downstream);
        if (network) {
            (void)network->showPort(port);
        }

        return connectShaderPort(upstream, downstream, port, output);
    }

    // The builder's own material, as authorShaderNetwork() authors it.
    std::string builderLayer()
    {
        SceneLayerEdit edit;
        std::string error;
        std::vector<std::string> warnings;
        edit.layer = SdfLayer::CreateAnonymous();
        const UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, &error);
        EXPECT_TRUE(bool(stage)) << error;
        if (!stage) {
            return std::string();
        }
        EXPECT_TRUE(ShaderAuthoring::authorShaderNetwork(_output, stage, SdfPath(kBuilderPath), &edit, ShaderAuthoring::InputTextures(), &warnings, &error)) << error;
        std::string text;
        (void)edit.layer->ExportToString(&text);

        return text;
    }

    ShaderView::NodeView view(const NodePtr& node,
                              const std::string& output,
                              ShaderView::RendererEnum renderer = ShaderView::eRendererStorm,
                              bool negated = false)
    {
        ShaderView::NodeView ret;
        std::string error;
        _warnings.clear();
        _edit = SceneLayerEdit();
        _edit.layer = SdfLayer::CreateAnonymous();
        _stage = SceneNodeAuthoring::openLayerStage(_edit, &error);
        EXPECT_TRUE(bool(_stage)) << error;
        if (!_stage) {
            return ret;
        }
        EXPECT_TRUE(ShaderView::authorNodeView(node, output, renderer, negated, _stage, SdfPath(kViewPath), &_edit, ShaderAuthoring::InputTextures(), &ret,
                                               &_warnings, &error))
            << error;

        return ret;
    }

    UsdShadeMaterial material() const
    {
        return UsdShadeMaterial(_stage->GetPrimAtPath(SdfPath(kViewPath)));
    }

    // Where the view authors node of target.
    static SdfPath pathOf(const std::string& target,
                          const NodePtr& node)
    {
        return SdfPath(kViewPath).AppendChild(TfToken(target)).AppendChild(TfToken(node->getScriptName_mt_safe()));
    }

    static SdfPath wrapperPath(const std::string& name)
    {
        return SdfPath(kViewPath).AppendChild(TfToken("view")).AppendChild(TfToken(name));
    }

    bool exists(const SdfPath& path) const
    {
        return bool(_stage->GetPrimAtPath(path));
    }

    std::string shaderId(const SdfPath& path) const
    {
        TfToken id;
        (void)UsdShadeShader(_stage->GetPrimAtPath(path)).GetShaderId(&id);

        return id.GetString();
    }

    // The material's surface output of target's render context.
    UsdShadeOutput surfaceOf(const std::string& target) const
    {
        return material().GetSurfaceOutput((target == kShaderTargetPreview) ? UsdShadeTokens->universalRenderContext : TfToken(target));
    }

    bool viewReaches(const std::string& target,
                     const NodePtr& node,
                     const std::string& output) const
    {
        return reaches(surfaceOf(target), pathOf(target, node), output);
    }

    // The source the wrapper input input reads.
    SdfPath sourceOf(const SdfPath& wrapper,
                     const std::string& input) const
    {
        const UsdShadeInput shaderInput = UsdShadeShader(_stage->GetPrimAtPath(wrapper)).GetInput(TfToken(input));
        const UsdShadeSourceInfoVector sources = shaderInput ? UsdShadeConnectableAPI::GetConnectedSources(shaderInput) : UsdShadeSourceInfoVector();

        return (sources.size() == 1) ? sources.front().source.GetPath() : SdfPath();
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
    SceneLayerEdit _edit;
    UsdStageRefPtr _stage;
    std::vector<std::string> _warnings;
};

// A MaterialX surface reading a colour and a float constant, on the Output node.
struct MtlxNetwork {
    NodePtr colour;
    NodePtr metalness;
    NodePtr surface;
};
} // namespace

class ShaderViewAuthoringMtlxTest
    : public ShaderViewAuthoringTest {
protected:
    void build(MtlxNetwork* network)
    {
        network->colour = createMtlx("constant", "color3");
        network->metalness = createMtlx("constant", "float");
        network->surface = createMtlx("open_pbr_surface");
        ASSERT_TRUE(network->colour && network->metalness && network->surface && _output);
        ASSERT_TRUE(connect(network->colour, std::string(), network->surface, "base_color"));
        ASSERT_TRUE(connect(network->metalness, std::string(), network->surface, "base_metalness"));
        ASSERT_TRUE(connectShaderPort(network->surface, _output, "mtlx_surface"));
    }
};

TEST_F(ShaderViewAuthoringMtlxTest, AFloatIsConvertedToGreyAndShownUnlit)
{
    MtlxNetwork network;
    build(&network);
    const std::string before = builderLayer();
    const ShaderView::NodeView shown = view(network.metalness, std::string());

    EXPECT_EQ(ShaderView::eViewKindUnlit, shown.kind);
    EXPECT_EQ(ShaderView::eRendererStorm, shown.renderer);
    EXPECT_EQ(std::string(kShaderTargetMaterialX), shown.target);
    EXPECT_EQ(std::string("float"), shown.type);
    EXPECT_FALSE(shown.negativePass);
    EXPECT_TRUE(viewReaches(kShaderTargetMaterialX, network.metalness, "out"));
    EXPECT_EQ(std::string("ND_convert_float_color3"), shaderId(wrapperPath("convert")));
    EXPECT_EQ(std::string("ND_surface_unlit"), shaderId(wrapperPath("surface")));
    EXPECT_EQ(wrapperPath("convert"), sourceOf(wrapperPath("surface"), "emission_color"));
    EXPECT_FALSE(exists(wrapperPath("scale")));
    // What the float does not read is left out.
    EXPECT_FALSE(exists(pathOf(kShaderTargetMaterialX, network.colour)));
    EXPECT_FALSE(exists(pathOf(kShaderTargetMaterialX, network.surface)));
    EXPECT_EQ(before, builderLayer());
}

TEST_F(ShaderViewAuthoringMtlxTest, AColourConnectsToTheUnlitSurface)
{
    MtlxNetwork network;
    build(&network);
    const ShaderView::NodeView shown = view(network.colour, std::string());

    EXPECT_EQ(ShaderView::eViewKindUnlit, shown.kind);
    EXPECT_TRUE(viewReaches(kShaderTargetMaterialX, network.colour, "out"));
    EXPECT_EQ(pathOf(kShaderTargetMaterialX, network.colour), sourceOf(wrapperPath("surface"), "emission_color"));
    EXPECT_FALSE(exists(wrapperPath("convert")));
    EXPECT_FALSE(exists(pathOf(kShaderTargetMaterialX, network.metalness)));
}

TEST_F(ShaderViewAuthoringMtlxTest, VectorsAreConvertedToColours)
{
    for (const char* type : { "vector2", "vector3" }) {
        NodePtr vector = createMtlx("constant", type);
        ASSERT_TRUE(bool(vector)) << type;
        const ShaderView::NodeView shown = view(vector, std::string());
        EXPECT_EQ(ShaderView::eViewKindUnlit, shown.kind) << type;
        EXPECT_EQ(std::string(type), shown.type);
        EXPECT_EQ(std::string("ND_convert_") + type + "_color3", shaderId(wrapperPath("convert")));
        EXPECT_TRUE(viewReaches(kShaderTargetMaterialX, vector, "out")) << type;
    }
}

TEST_F(ShaderViewAuthoringMtlxTest, MoonRayNegatesTheSecondPass)
{
    MtlxNetwork network;
    build(&network);
    for (bool negated : { false, true }) {
        const ShaderView::NodeView shown = view(network.colour, std::string(), ShaderView::eRendererMoonRay, negated);
        EXPECT_EQ(ShaderView::eViewKindUnlit, shown.kind);
        EXPECT_EQ(ShaderView::eRendererMoonRay, shown.renderer);
        EXPECT_TRUE(shown.negativePass);
        EXPECT_EQ(std::string("ND_multiply_color3FA"), shaderId(wrapperPath("scale")));
        EXPECT_EQ(wrapperPath("scale"), sourceOf(wrapperPath("surface"), "emission_color"));
        float scale = 0.f;
        EXPECT_TRUE(UsdShadeShader(_stage->GetPrimAtPath(wrapperPath("scale"))).GetInput(TfToken("in2")).Get(&scale));
        EXPECT_EQ(negated ? -1.f : 1.f, scale);
        EXPECT_TRUE(viewReaches(kShaderTargetMaterialX, network.colour, "out"));
    }
    const ShaderView::NodeView cycles = view(network.colour, std::string(), ShaderView::eRendererCycles);
    EXPECT_EQ(ShaderView::eRendererCycles, cycles.renderer);
    EXPECT_FALSE(cycles.negativePass);
    EXPECT_FALSE(exists(wrapperPath("scale")));
}

TEST_F(ShaderViewAuthoringMtlxTest, ABsdfGetsThePlainSurfaceAndIsLit)
{
    NodePtr bsdf = createMtlx("oren_nayar_diffuse_bsdf");
    ASSERT_TRUE(bool(bsdf));
    const ShaderView::NodeView shown = view(bsdf, std::string());

    EXPECT_EQ(ShaderView::eViewKindLit, shown.kind);
    EXPECT_FALSE(shown.negativePass);
    EXPECT_EQ(std::string("ND_surface"), shaderId(wrapperPath("surface")));
    EXPECT_EQ(pathOf(kShaderTargetMaterialX, bsdf), sourceOf(wrapperPath("surface"), "bsdf"));
    EXPECT_TRUE(viewReaches(kShaderTargetMaterialX, bsdf, "out"));
}

TEST_F(ShaderViewAuthoringMtlxTest, ASurfaceConnectsDirectly)
{
    MtlxNetwork network;
    build(&network);
    const ShaderView::NodeView shown = view(network.surface, std::string(), ShaderView::eRendererCycles);

    EXPECT_EQ(ShaderView::eViewKindLit, shown.kind);
    EXPECT_FALSE(exists(SdfPath(kViewPath).AppendChild(TfToken("view"))));
    const UsdShadeSourceInfoVector sources = UsdShadeConnectableAPI::GetConnectedSources(surfaceOf(kShaderTargetMaterialX));
    ASSERT_EQ(1u, sources.size());
    EXPECT_EQ(pathOf(kShaderTargetMaterialX, network.surface), sources.front().source.GetPath());
    EXPECT_TRUE(exists(pathOf(kShaderTargetMaterialX, network.colour)));
    EXPECT_TRUE(exists(pathOf(kShaderTargetMaterialX, network.metalness)));
}

TEST_F(ShaderViewAuthoringMtlxTest, ANodeNoTerminalReachesIsAuthored)
{
    MtlxNetwork network;
    build(&network);
    NodePtr loose = createMtlx("constant", "color3");
    ASSERT_TRUE(bool(loose));
    const std::string before = builderLayer();
    const ShaderView::NodeView shown = view(loose, std::string());

    EXPECT_EQ(ShaderView::eViewKindUnlit, shown.kind);
    EXPECT_TRUE(viewReaches(kShaderTargetMaterialX, loose, "out"));
    EXPECT_FALSE(exists(pathOf(kShaderTargetMaterialX, network.surface)));
    EXPECT_EQ(before, builderLayer());
}

TEST_F(ShaderViewAuthoringMtlxTest, AStringHasNoPicture)
{
    NodePtr text = createMtlx("constant", "string");
    ASSERT_TRUE(bool(text));
    const ShaderView::NodeView shown = view(text, std::string());

    EXPECT_EQ(ShaderView::eViewKindNoPicture, shown.kind);
    EXPECT_EQ(std::string("string"), shown.type);
    EXPECT_NE(std::string::npos, shown.message.find("string"));
    EXPECT_FALSE(reaches(surfaceOf(kShaderTargetMaterialX), pathOf(kShaderTargetMaterialX, text), "out"));
}

TEST_F(ShaderViewAuthoringMtlxTest, TheOutputNodeShowsOneSurfaceWithItsDisplacement)
{
    MtlxNetwork network;
    build(&network);
    NodePtr displacement = createMtlx("displacement", "float");
    NodePtr cycles = create("cycles_diffuse_bsdf");
    ASSERT_TRUE(displacement && cycles);
    ASSERT_TRUE(connectShaderPort(displacement, _output, "mtlx_displacement"));
    ASSERT_TRUE(connectShaderPort(cycles, _output, "cycles_surface"));
    const std::string before = builderLayer();

    const ShaderView::NodeView first = view(_output, std::string(), ShaderView::eRendererMoonRay);
    EXPECT_EQ(ShaderView::eViewKindLit, first.kind);
    EXPECT_EQ(std::string("cycles_surface"), first.output);
    EXPECT_EQ(ShaderView::eRendererCycles, first.renderer);
    EXPECT_TRUE(viewReaches(kShaderTargetCycles, cycles, "BSDF"));
    EXPECT_FALSE(exists(pathOf(kShaderTargetMaterialX, network.surface)));

    const ShaderView::NodeView shown = view(_output, "mtlx_surface", ShaderView::eRendererMoonRay);
    EXPECT_EQ(ShaderView::eViewKindLit, shown.kind);
    EXPECT_EQ(ShaderView::eRendererMoonRay, shown.renderer);
    EXPECT_FALSE(shown.negativePass);
    EXPECT_TRUE(viewReaches(kShaderTargetMaterialX, network.surface, "out"));
    EXPECT_TRUE(reaches(material().GetDisplacementOutput(TfToken(kShaderTargetMaterialX)), pathOf(kShaderTargetMaterialX, displacement), "out"));
    EXPECT_FALSE(exists(pathOf(kShaderTargetCycles, cycles)));
    EXPECT_FALSE(material().GetSurfaceOutput(TfToken(kShaderTargetCycles)));

    const ShaderView::NodeView volume = view(_output, "mtlx_volume");
    EXPECT_EQ(ShaderView::eViewKindNoPicture, volume.kind);
    EXPECT_EQ(before, builderLayer());
}

TEST_F(ShaderViewAuthoringMtlxTest, AParameterIsShownThroughMaterialX)
{
    NodePtr parameter = create(PLUGINID_NATRON_SHADERPARAMETER);
    ShaderParameter* effect = parameter ? dynamic_cast<ShaderParameter*>(parameter->getEffectInstance().get()) : nullptr;
    ASSERT_TRUE(effect != nullptr);
    const KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(parameter->getKnobByName(kShaderParameterParamType));
    ASSERT_TRUE(bool(type));
    type->setValue((int)ShaderParameterType::Vector2);
    const ShaderView::NodeView shown = view(parameter, std::string(), ShaderView::eRendererCycles);

    EXPECT_EQ(ShaderView::eViewKindUnlit, shown.kind);
    EXPECT_EQ(std::string(kShaderTargetMaterialX), shown.target);
    EXPECT_EQ(std::string("ND_convert_vector2_color3"), shaderId(wrapperPath("convert")));
    const UsdShadeInput input = material().GetInput(TfToken(effect->getParameterName()));
    ASSERT_TRUE(bool(input));
    EXPECT_EQ(SdfPath(kViewPath), sourceOf(wrapperPath("convert"), "in"));

    type->setValue((int)ShaderParameterType::String);
    EXPECT_EQ(ShaderView::eViewKindNoPicture, view(parameter, std::string()).kind);
}

TEST_F(ShaderViewAuthoringMtlxTest, ANodeInsideAGroupIsNotViewed)
{
    NodePtr group = create(PLUGINID_NATRON_SHADERGROUP);
    const NodeCollectionPtr inside = group ? std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance()) : NodeCollectionPtr();
    ASSERT_TRUE(bool(inside));
    NodePtr nested = createShaderNode(getApp(), mtlxPluginId(std::string(), "open_pbr_surface"), inside);
    ASSERT_TRUE(bool(nested));

    EXPECT_EQ(ShaderView::eViewKindNoPicture, view(nested, std::string()).kind);
    EXPECT_EQ(ShaderView::eViewKindNoPicture, view(group, std::string()).kind);
}

class ShaderViewAuthoringCyclesTest
    : public ShaderViewAuthoringTest {
};

TEST_F(ShaderViewAuthoringCyclesTest, ValuesAreWrappedInEmission)
{
    NodePtr noise = create("cycles_noise_texture");
    NodePtr coordinates = create("cycles_texture_coordinate");
    NodePtr diffuse = create("cycles_diffuse_bsdf");
    ASSERT_TRUE(noise && coordinates && diffuse);
    ASSERT_TRUE(connect(noise, "color", diffuse, "color"));
    ASSERT_TRUE(connect(coordinates, "normal", diffuse, "normal"));
    ASSERT_TRUE(connectShaderPort(diffuse, _output, "cycles_surface"));
    const std::string before = builderLayer();

    const ShaderView::NodeView grey = view(noise, "fac", ShaderView::eRendererStorm);
    EXPECT_EQ(ShaderView::eViewKindUnlit, grey.kind);
    EXPECT_EQ(ShaderView::eRendererCycles, grey.renderer);
    EXPECT_FALSE(grey.negativePass);
    EXPECT_EQ(std::string("cycles_combine_color"), shaderId(wrapperPath("grey")));
    EXPECT_EQ(std::string("cycles_emission"), shaderId(wrapperPath("surface")));
    for (const char* channel : { "r", "g", "b" }) {
        EXPECT_EQ(pathOf(kShaderTargetCycles, noise), sourceOf(wrapperPath("grey"), channel)) << channel;
    }
    EXPECT_TRUE(viewReaches(kShaderTargetCycles, noise, "fac"));
    EXPECT_FALSE(exists(pathOf(kShaderTargetCycles, diffuse)));
    EXPECT_FALSE(exists(pathOf(kShaderTargetCycles, coordinates)));

    const ShaderView::NodeView colour = view(noise, "color");
    EXPECT_EQ(ShaderView::eViewKindUnlit, colour.kind);
    EXPECT_EQ(pathOf(kShaderTargetCycles, noise), sourceOf(wrapperPath("surface"), "color"));
    EXPECT_FALSE(exists(wrapperPath("grey")));

    const ShaderView::NodeView vector = view(coordinates, "UV");
    EXPECT_EQ(ShaderView::eViewKindUnlit, vector.kind);
    EXPECT_EQ(std::string("point"), vector.type);
    EXPECT_TRUE(viewReaches(kShaderTargetCycles, coordinates, "UV"));
    EXPECT_EQ(before, builderLayer());
}

TEST_F(ShaderViewAuthoringCyclesTest, ClosuresConnectDirectlyAndVolumesHaveNoPicture)
{
    NodePtr noise = create("cycles_noise_texture");
    NodePtr diffuse = create("cycles_diffuse_bsdf");
    NodePtr volume = create("cycles_principled_volume");
    ASSERT_TRUE(noise && diffuse && volume);
    ASSERT_TRUE(connect(noise, "color", diffuse, "color"));
    const ShaderView::NodeView shown = view(diffuse, std::string());

    EXPECT_EQ(ShaderView::eViewKindLit, shown.kind);
    const UsdShadeSourceInfoVector sources = UsdShadeConnectableAPI::GetConnectedSources(surfaceOf(kShaderTargetCycles));
    ASSERT_EQ(1u, sources.size());
    EXPECT_EQ(pathOf(kShaderTargetCycles, diffuse), sources.front().source.GetPath());
    EXPECT_EQ(std::string("BSDF"), sources.front().sourceName.GetString());
    EXPECT_TRUE(exists(pathOf(kShaderTargetCycles, noise)));

    EXPECT_EQ(ShaderView::eViewKindNoPicture, view(volume, std::string()).kind);
}

class ShaderViewAuthoringMoonRayTest
    : public ShaderViewAuthoringTest {
};

TEST_F(ShaderViewAuthoringMoonRayTest, MapsAreScaledIntoEmissionInTwoPasses)
{
    NodePtr checker = create("CheckerboardMap");
    NodePtr material = create("DwaBaseMaterial");
    ASSERT_TRUE(checker && material);
    ASSERT_TRUE(connect(checker, "out", material, "fuzz_albedo"));
    ASSERT_TRUE(connectShaderPort(material, _output, "moonray_surface"));
    const std::string before = builderLayer();

    for (bool negated : { false, true }) {
        const ShaderView::NodeView shown = view(checker, std::string(), ShaderView::eRendererStorm, negated);
        EXPECT_EQ(ShaderView::eViewKindUnlit, shown.kind);
        EXPECT_EQ(ShaderView::eRendererMoonRay, shown.renderer);
        EXPECT_TRUE(shown.negativePass);
        EXPECT_EQ(std::string("OpMap"), shaderId(wrapperPath("scale")));
        EXPECT_EQ(std::string("DwaEmissiveMaterial"), shaderId(wrapperPath("surface")));
        EXPECT_EQ(wrapperPath("scale"), sourceOf(wrapperPath("surface"), "emission"));
        GfVec3f scale(0.f);
        EXPECT_TRUE(UsdShadeShader(_stage->GetPrimAtPath(wrapperPath("scale"))).GetInput(TfToken("op2")).Get(&scale));
        EXPECT_EQ(GfVec3f(negated ? -1.f : 1.f), scale);
        // The manifest's index of OpMap's multiply.
        int operation = -1;
        EXPECT_TRUE(UsdShadeShader(_stage->GetPrimAtPath(wrapperPath("scale"))).GetInput(TfToken("operation")).Get(&operation));
        EXPECT_EQ(2, operation);
        EXPECT_TRUE(viewReaches(kShaderTargetMoonRay, checker, "out"));
        EXPECT_FALSE(exists(pathOf(kShaderTargetMoonRay, material)));
    }

    const ShaderView::NodeView lit = view(material, std::string());
    EXPECT_EQ(ShaderView::eViewKindLit, lit.kind);
    EXPECT_FALSE(lit.negativePass);
    EXPECT_TRUE(viewReaches(kShaderTargetMoonRay, material, "out"));
    EXPECT_TRUE(exists(pathOf(kShaderTargetMoonRay, checker)));
    EXPECT_EQ(before, builderLayer());
}

class ShaderViewAuthoringPreviewTest
    : public ShaderViewAuthoringTest {
};

TEST_F(ShaderViewAuthoringPreviewTest, TextureChannelsAreEmittedAndAFloat2HasNoPicture)
{
    NodePtr reader = create("preview_UsdPrimvarReader_float2");
    NodePtr texture = create("preview_UsdUVTexture");
    NodePtr surface = create("preview_UsdPreviewSurface");
    ASSERT_TRUE(reader && texture && surface);
    ASSERT_TRUE(connect(reader, "result", texture, "st"));
    ASSERT_TRUE(connect(texture, "rgb", surface, "diffuseColor"));
    ASSERT_TRUE(connectShaderPort(surface, _output, "preview_surface"));
    const std::string before = builderLayer();

    for (const char* output : { "rgb", "r" }) {
        const ShaderView::NodeView shown = view(texture, output, ShaderView::eRendererCycles);
        EXPECT_EQ(ShaderView::eViewKindUnlit, shown.kind) << output;
        EXPECT_EQ(ShaderView::eRendererStorm, shown.renderer);
        EXPECT_FALSE(shown.negativePass);
        EXPECT_EQ(std::string("UsdPreviewSurface"), shaderId(wrapperPath("surface")));
        EXPECT_EQ(pathOf(kShaderTargetPreview, texture), sourceOf(wrapperPath("surface"), "emissiveColor"));
        EXPECT_TRUE(viewReaches(kShaderTargetPreview, texture, output)) << output;
        EXPECT_TRUE(viewReaches(kShaderTargetPreview, reader, "result"));
        EXPECT_FALSE(exists(pathOf(kShaderTargetPreview, surface)));
    }

    const ShaderView::NodeView st = view(reader, std::string());
    EXPECT_EQ(ShaderView::eViewKindNoPicture, st.kind);
    EXPECT_EQ(std::string("float2"), st.type);

    const ShaderView::NodeView lit = view(surface, std::string());
    EXPECT_EQ(ShaderView::eViewKindLit, lit.kind);
    EXPECT_TRUE(viewReaches(kShaderTargetPreview, surface, "surface"));
    EXPECT_EQ(before, builderLayer());
}
