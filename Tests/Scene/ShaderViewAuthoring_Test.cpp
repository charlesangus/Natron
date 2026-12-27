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
    EXPECT_EQ(std::string("ND_surface"), shaderId(wrapperPath("surface")));
    EXPECT_EQ(std::string("ND_uniform_edf"), shaderId(wrapperPath("emission")));
    EXPECT_EQ(wrapperPath("emission"), sourceOf(wrapperPath("surface"), "edf"));
    EXPECT_TRUE(sourceOf(wrapperPath("surface"), "bsdf").IsEmpty());
    EXPECT_EQ(wrapperPath("convert"), sourceOf(wrapperPath("emission"), "color"));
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
    EXPECT_EQ(pathOf(kShaderTargetMaterialX, network.colour), sourceOf(wrapperPath("emission"), "color"));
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

namespace {
NodeCollectionPtr
collectionOf(const NodePtr& node)
{
    return node ? std::dynamic_pointer_cast<NodeCollection>(node->getEffectInstance()) : NodeCollectionPtr();
}

ShaderGroup*
groupOf(const NodePtr& node)
{
    return node ? dynamic_cast<ShaderGroup*>(node->getEffectInstance().get()) : nullptr;
}

NodePtr
onlyNodeOf(const NodePtr& group,
           const std::string& pluginId)
{
    NodePtr found;
    const NodeCollectionPtr collection = collectionOf(group);
    for (const NodePtr& node : collection ? collection->getNodes() : NodesList()) {
        if (node->getPluginID() == pluginId) {
            if (found) {
                return NodePtr();
            }
            found = node;
        }
    }

    return found;
}

void
setPortName(const NodePtr& node,
            const std::string& name)
{
    const KnobStringPtr knob = node ? std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kShaderGroupParamPortName)) : KnobStringPtr();
    ASSERT_TRUE(bool(knob));
    knob->setValue(name);
}

void
setType(const NodePtr& node,
        const std::string& id)
{
    const KnobChoicePtr knob = node ? std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kShaderGroupParamType)) : KnobChoicePtr();
    ASSERT_TRUE(bool(knob));
    const int index = shaderGroupPortTypeIndex(id);
    ASSERT_GE(index, 0) << id;
    knob->setValue(index);
}

void
setColour(const KnobIPtr& knob,
          double red,
          double green,
          double blue)
{
    const KnobColorPtr colour = std::dynamic_pointer_cast<KnobColor>(knob);
    ASSERT_TRUE(bool(colour));
    colour->setValue(red, ViewSpec::all(), 0);
    colour->setValue(green, ViewSpec::all(), 1);
    colour->setValue(blue, ViewSpec::all(), 2);
}

// The colour a shader input reads: the value of the constant it reads, else the value of the NodeGraph input.
GfVec3f
colourRead(const UsdShadeInput& input)
{
    GfVec3f colour(-1.f);
    const UsdShadeAttributeVector producers = input.GetValueProducingAttributes();

    EXPECT_EQ(1u, producers.size());
    if (producers.size() != 1) {
        return colour;
    }
    if (UsdShadeUtils::GetBaseNameAndType(producers.front().GetName()).second == UsdShadeAttributeType::Output) {
        (void)UsdShadeShader(producers.front().GetPrim()).GetInput(TfToken("value")).Get(&colour, UsdTimeCode(1.));
    } else {
        (void)producers.front().Get(&colour, UsdTimeCode(1.));
    }

    return colour;
}
} // namespace

// A multiply of a Group Input two Groups deep and a constant colour, read as a view's colour.
class ShaderViewAuthoringGroupTest
    : public ShaderViewAuthoringMtlxTest {
protected:
    // Two nested Groups, each with a color3 Group Input tint, the inner one's wired to the outer's;
    // a multiply in the inner one reads it and goes out through a Group Output of each.
    void buildNested()
    {
        _outer = create(PLUGINID_NATRON_SHADERGROUP);
        ASSERT_TRUE(bool(_outer));
        const NodePtr outerInput = onlyNodeOf(_outer, PLUGINID_NATRON_SHADERGROUPINPUT);
        const NodePtr outerOutput = onlyNodeOf(_outer, PLUGINID_NATRON_SHADERGROUPOUTPUT);
        ASSERT_TRUE(outerInput && outerOutput);
        (void)outerOutput->disconnectInput(0);
        _inner = createShaderNode(getApp(), PLUGINID_NATRON_SHADERGROUP, collectionOf(_outer));
        ASSERT_TRUE(bool(_inner));
        const NodePtr innerInput = onlyNodeOf(_inner, PLUGINID_NATRON_SHADERGROUPINPUT);
        const NodePtr innerOutput = onlyNodeOf(_inner, PLUGINID_NATRON_SHADERGROUPOUTPUT);
        ASSERT_TRUE(innerInput && innerOutput);
        (void)innerOutput->disconnectInput(0);
        for (const NodePtr& node : { outerInput, innerInput }) {
            setPortName(node, "tint");
            setType(node, "color3");
        }
        for (const NodePtr& node : { outerOutput, innerOutput }) {
            setPortName(node, "out");
            setType(node, "color3");
        }
        _multiply = createShaderNode(getApp(), mtlxPluginId(std::string(), "multiply"), collectionOf(_inner));
        ASSERT_TRUE(bool(_multiply));
        MtlxShaderNode* effect = dynamic_cast<MtlxShaderNode*>(_multiply->getEffectInstance().get());
        const std::vector<MtlxNodeVariant>* variants = effect ? findMtlxNodeVariants(effect->layout().pluginId) : nullptr;
        const KnobChoicePtr typeKnob = std::dynamic_pointer_cast<KnobChoice>(_multiply->getKnobByName(kMtlxShaderNodeParamType));
        ASSERT_TRUE(variants && typeKnob);
        for (std::size_t i = 0; i < variants->size(); ++i) {
            if ((*variants)[i].type == "color3") {
                typeKnob->setValue((int)i);
                break;
            }
        }
        ASSERT_TRUE(connect(innerInput, std::string(), _multiply, "in1"));
        ASSERT_TRUE(connectShaderPort(_multiply, innerOutput, kShaderGroupValuePort));
        ASSERT_TRUE(connectShaderPort(_inner, outerOutput, kShaderGroupValuePort, "out"));
        ASSERT_TRUE(groupOf(_inner)->connectPort(0, outerInput, std::string()));
    }

    SdfPath groupedPath(const NodePtr& node) const
    {
        SdfPath path = SdfPath(kViewPath).AppendChild(TfToken(kShaderTargetMaterialX));
        for (const NodePtr& group : { _outer, _inner }) {
            path = path.AppendChild(TfToken(group->getScriptName_mt_safe()));
        }

        return path.AppendChild(TfToken(node->getScriptName_mt_safe()));
    }

    NodePtr _outer;
    NodePtr _inner;
    NodePtr _multiply;
};

TEST_F(ShaderViewAuthoringGroupTest, ANodeTwoGroupsDeepReadsWhatFeedsTheGroupsFromOutside)
{
    buildNested();
    ASSERT_TRUE(bool(_multiply));
    NodePtr constant = createMtlx("constant", "color3");
    ASSERT_TRUE(bool(constant));
    setColour(shaderEffect(constant)->getAttributeKnob("value"), 0.25, 0.5, 0.75);
    ASSERT_TRUE(connectShaderPort(constant, _outer, "tint"));
    const std::string before = builderLayer();

    const ShaderView::NodeView shown = view(_multiply, std::string());
    EXPECT_EQ(ShaderView::eViewKindUnlit, shown.kind);
    EXPECT_EQ(std::string(kShaderTargetMaterialX), shown.target);
    EXPECT_TRUE(exists(groupedPath(_multiply)));
    EXPECT_EQ(TfToken("NodeGraph"), _stage->GetPrimAtPath(groupedPath(_multiply).GetParentPath()).GetTypeName());
    EXPECT_EQ(TfToken("NodeGraph"), _stage->GetPrimAtPath(groupedPath(_multiply).GetParentPath().GetParentPath()).GetTypeName());
    const GfVec3f grouped = colourRead(UsdShadeShader(_stage->GetPrimAtPath(groupedPath(_multiply))).GetInput(TfToken("in1")));
    EXPECT_EQ(GfVec3f(0.25f, 0.5f, 0.75f), grouped);
    EXPECT_TRUE(exists(pathOf(kShaderTargetMaterialX, constant)));

    // The same multiply in the builder's own graph, fed by the constant directly.
    NodePtr flat = createMtlx("multiply", "color3");
    ASSERT_TRUE(bool(flat));
    ASSERT_TRUE(connect(constant, std::string(), flat, "in1"));
    const ShaderView::NodeView flatShown = view(flat, std::string());
    EXPECT_EQ(shown.kind, flatShown.kind);
    EXPECT_EQ(shown.type, flatShown.type);
    EXPECT_EQ(grouped, colourRead(UsdShadeShader(_stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, flat))).GetInput(TfToken("in1"))));
    EXPECT_EQ(before, builderLayer());
}

TEST_F(ShaderViewAuthoringGroupTest, AnUnconnectedGroupInputUsesItsPanelValueTwoGroupsDeep)
{
    buildNested();
    ASSERT_TRUE(bool(_multiply));
    setColour(groupOf(_outer)->getInputControl(0), 0.1, 0.2, 0.3);

    const ShaderView::NodeView shown = view(_multiply, std::string());
    EXPECT_EQ(ShaderView::eViewKindUnlit, shown.kind);
    const UsdShadeShader multiply(_stage->GetPrimAtPath(groupedPath(_multiply)));
    ASSERT_TRUE(bool(multiply));
    const GfVec3f grouped = colourRead(multiply.GetInput(TfToken("in1")));
    EXPECT_FLOAT_EQ(0.1f, grouped[0]);
    EXPECT_FLOAT_EQ(0.2f, grouped[1]);
    EXPECT_FLOAT_EQ(0.3f, grouped[2]);

    // The flat network holding that value as a constant.
    NodePtr constant = createMtlx("constant", "color3");
    NodePtr flat = createMtlx("multiply", "color3");
    ASSERT_TRUE(constant && flat);
    setColour(shaderEffect(constant)->getAttributeKnob("value"), 0.1, 0.2, 0.3);
    ASSERT_TRUE(connect(constant, std::string(), flat, "in1"));
    (void)view(flat, std::string());
    EXPECT_EQ(grouped, colourRead(UsdShadeShader(_stage->GetPrimAtPath(pathOf(kShaderTargetMaterialX, flat))).GetInput(TfToken("in1"))));
}

TEST_F(ShaderViewAuthoringGroupTest, AGroupIsViewedOneOutputAtATime)
{
    NodePtr group = create(PLUGINID_NATRON_SHADERGROUP);
    ASSERT_TRUE(bool(group));
    const NodePtr first = onlyNodeOf(group, PLUGINID_NATRON_SHADERGROUPOUTPUT);
    ASSERT_TRUE(bool(first));
    const NodePtr second = createShaderNode(getApp(), PLUGINID_NATRON_SHADERGROUPOUTPUT, collectionOf(group));
    ASSERT_TRUE(bool(second));
    setPortName(first, "first");
    setPortName(second, "second");
    setType(first, "float");
    setType(second, "float");
    NodePtr inside = createShaderNode(getApp(), mtlxPluginId(std::string(), "constant"), collectionOf(group));
    ASSERT_TRUE(bool(inside));
    ASSERT_TRUE(connectShaderPort(inside, first, kShaderGroupValuePort));
    ASSERT_TRUE(connectShaderPort(inside, second, kShaderGroupValuePort));
    groupOf(group)->refreshGroupPorts();

    const std::vector<OutputPortDescriptor>& outputs = groupOf(group)->getOutputPorts();
    ASSERT_EQ(2u, outputs.size());
    EXPECT_EQ(std::string("first"), outputs[0].name);
    EXPECT_EQ(std::string("second"), outputs[1].name);
    for (const OutputPortDescriptor& output : outputs) {
        const ShaderView::NodeView shown = view(group, output.name);
        EXPECT_EQ(ShaderView::eViewKindUnlit, shown.kind) << output.name;
        EXPECT_EQ(output.name, shown.output);
        const SdfPath constantPath = SdfPath(kViewPath).AppendChild(TfToken(kShaderTargetMaterialX)).AppendChild(TfToken(group->getScriptName_mt_safe())).AppendChild(TfToken(inside->getScriptName_mt_safe()));
        EXPECT_TRUE(exists(constantPath)) << output.name;
        const UsdShadeShader convert(_stage->GetPrimAtPath(wrapperPath("convert")));
        const UsdShadeAttributeVector producers = convert.GetInput(TfToken("in")).GetValueProducingAttributes();
        ASSERT_EQ(1u, producers.size()) << output.name;
        EXPECT_EQ(constantPath, producers.front().GetPrimPath()) << output.name;
    }
    EXPECT_EQ(ShaderView::eViewKindUnlit, view(group, std::string()).kind);
    EXPECT_EQ(std::string("first"), view(group, std::string()).output);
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
        // A MoonRay choice is authored as its id, as the builder's own nodes author it.
        TfToken operation;
        EXPECT_TRUE(UsdShadeShader(_stage->GetPrimAtPath(wrapperPath("scale"))).GetInput(TfToken("operation")).Get(&operation));
        EXPECT_EQ(TfToken("multiply"), operation);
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

TEST_F(ShaderViewAuthoringPreviewTest, TextureChannelsAreEmitted)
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

    const ShaderView::NodeView lit = view(surface, std::string());
    EXPECT_EQ(ShaderView::eViewKindLit, lit.kind);
    EXPECT_TRUE(viewReaches(kShaderTargetPreview, surface, "surface"));
    EXPECT_EQ(before, builderLayer());
}

TEST_F(ShaderViewAuthoringPreviewTest, AFloat2IsShownThroughAMaterialXCopyOfItsReader)
{
    NodePtr reader = create("preview_UsdPrimvarReader_float2");
    NodePtr texture = create("preview_UsdUVTexture");
    NodePtr surface = create("preview_UsdPreviewSurface");
    ASSERT_TRUE(reader && texture && surface);
    KnobStringBase* varname = dynamic_cast<KnobStringBase*>(shaderEffect(reader)->getAttributeKnob("varname").get());
    KnobDoubleBase* fallback = dynamic_cast<KnobDoubleBase*>(shaderEffect(reader)->getAttributeKnob("fallback").get());
    ASSERT_TRUE(varname && fallback);
    varname->setValue(std::string("st"));
    fallback->setValue(0.25, ViewSpec::all(), 0);
    fallback->setValue(0.75, ViewSpec::all(), 1);
    ASSERT_TRUE(connect(reader, "result", texture, "st"));
    ASSERT_TRUE(connect(texture, "rgb", surface, "diffuseColor"));
    ASSERT_TRUE(connectShaderPort(surface, _output, "preview_surface"));
    const std::string before = builderLayer();

    const ShaderView::NodeView shown = view(reader, std::string(), ShaderView::eRendererCycles);
    EXPECT_EQ(ShaderView::eViewKindUnlit, shown.kind);
    EXPECT_EQ(ShaderView::eRendererStorm, shown.renderer);
    EXPECT_EQ(std::string(kShaderTargetPreview), shown.target);
    EXPECT_EQ(std::string("float2"), shown.type);
    EXPECT_FALSE(shown.negativePass);
    EXPECT_EQ(std::string("ND_UsdPrimvarReader_vector2"), shaderId(wrapperPath("primvar")));
    EXPECT_EQ(std::string("ND_convert_vector2_color3"), shaderId(wrapperPath("convert")));
    EXPECT_EQ(wrapperPath("primvar"), sourceOf(wrapperPath("convert"), "in"));
    EXPECT_EQ(wrapperPath("convert"), sourceOf(wrapperPath("emission"), "color"));
    EXPECT_EQ(std::string("ND_uniform_edf"), shaderId(wrapperPath("emission")));
    EXPECT_EQ(std::string("ND_surface"), shaderId(wrapperPath("surface")));
    EXPECT_TRUE(reaches(surfaceOf(kShaderTargetMaterialX), wrapperPath("primvar"), "out"));

    const UsdShadeShader copy(_stage->GetPrimAtPath(wrapperPath("primvar")));
    const UsdShadeInput copiedName = copy.GetInput(TfToken("varname"));
    ASSERT_TRUE(bool(copiedName));
    EXPECT_EQ(SdfValueTypeNames->String, copiedName.GetTypeName());
    EXPECT_EQ(SdfVariabilityUniform, copiedName.GetAttr().GetVariability());
    std::string name;
    EXPECT_TRUE(copiedName.Get(&name));
    EXPECT_EQ(std::string("st"), name);
    const UsdShadeInput copiedFallback = copy.GetInput(TfToken("fallback"));
    ASSERT_TRUE(bool(copiedFallback));
    EXPECT_EQ(SdfValueTypeNames->Float2, copiedFallback.GetTypeName());
    GfVec2f fallbackValue;
    EXPECT_TRUE(copiedFallback.Get(&fallbackValue));
    EXPECT_EQ(GfVec2f(0.25f, 0.75f), fallbackValue);

    // The Preview reader is authored but drawn by nothing; only what it reads is viewed.
    EXPECT_TRUE(exists(pathOf(kShaderTargetPreview, reader)));
    const UsdShadeOutput previewSurface = surfaceOf(kShaderTargetPreview);
    EXPECT_FALSE(previewSurface && previewSurface.HasConnectedSource());
    EXPECT_FALSE(exists(pathOf(kShaderTargetPreview, texture)));
    EXPECT_FALSE(exists(pathOf(kShaderTargetPreview, surface)));
    EXPECT_EQ(before, builderLayer());
}
