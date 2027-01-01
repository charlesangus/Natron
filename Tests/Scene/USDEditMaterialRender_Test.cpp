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
#include <sstream>
#include <string>
#include <vector>

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/token.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/connectableAPI.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdShade/utils.h>

#include <gtest/gtest.h>

#include <QColor>
#include <QFile>
#include <QImage>
#include <QString>
#include <QTemporaryDir>

#include "Scene/CyclesShaderTestUtils.h"
#include "Scene/CyclesTestUtils.h"
#include "Scene/MoonRayShaderTestUtils.h"
#include "Scene/RenderSettingsTestUtils.h"
#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"
#include "Scene/ShaderRenderTestUtils.h"

#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/NetworkPorts.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/USDEditMaterial.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

/*
 * A sphere bound to a material shaped as Blender exports MaterialX, loaded into a USDEditMaterial
 * that sits between the scene and the render: each edit must show in the render, at the centre of
 * the sphere.
 */

namespace {
const char* const kSphere = "/World/Sphere";
const char* const kMaterial = "/Looks/Body";
const char* const kImage = "/Looks/Body/Image";
const char* const kDiffuse = "/Looks/Body/NodeGraphs/Diffuse";
const char* const kCyclesStage = NATRON_TESTS_FIXTURES_DIR "/scene-cycles-looks-stage.usda";
const char* const kMoonRayStage = NATRON_TESTS_FIXTURES_DIR "/scene-moonray-looks-stage.usda";
const char* const kFallbackWarning = "cannot translate MaterialX node";
// Storm draws without a backend of Natron's, under the display name its scene indices register for.
const char* const kStormDisplayName = "GL";
const int kRenderSize = 32;
const int kCyclesSamples = 4;
const int kMoonRaySamples = 2;

// The texture's sRGB red, far from both the edited green and the fallback's magenta.
const QColor kTextureColour(204, 26, 26);
const double kEditedGreen[] = { 0.05, 0.6, 0.05 };
// Neither the texture's red nor the edited green, so the replaced surface shows apart from both.
const double kReplacedBlue[] = { 0.05, 0.05, 0.6 };

/*
 * The Image sits outside the nodegraph, feeding it through a nodegraph input, because an Image
 * input of the builder cannot reach a node inside a Group.
 */
std::string
sceneText(const std::string& stage,
          const std::string& texture)
{
    std::ostringstream text;
    text << "#usda 1.0\n"
         << "(\n"
         << "    defaultPrim = \"World\"\n"
         << "    subLayers = [\n"
         << "        @" << stage << "@\n"
         << "    ]\n"
         << "    upAxis = \"Y\"\n"
         << ")\n"
         << "\n"
         << "over \"World\"\n"
         << "{\n"
         << "    def Sphere \"Sphere\" (\n"
         << "        prepend apiSchemas = [\"MaterialBindingAPI\"]\n"
         << "    )\n"
         << "    {\n"
         << "        double radius = 1.6\n"
         << "        rel material:binding = </Looks/Body>\n"
         << "    }\n"
         << "}\n"
         << "\n"
         << "def Scope \"Looks\"\n"
         << "{\n"
         << "    def Material \"Body\"\n"
         << "    {\n"
         << "        float inputs:roughness = 0.4\n"
         << "        token outputs:mtlx:surface.connect = </Looks/Body/Surface.outputs:surface>\n"
         << "        token outputs:surface.connect = </Looks/Body/Preview.outputs:surface>\n"
         << "\n"
         << "        def Shader \"Preview\"\n"
         << "        {\n"
         << "            uniform token info:id = \"UsdPreviewSurface\"\n"
         << "            color3f inputs:diffuseColor = (0.8, 0.8, 0.8)\n"
         << "            token outputs:surface\n"
         << "        }\n"
         << "\n"
         << "        def Shader \"Image\"\n"
         << "        {\n"
         << "            uniform token info:id = \"ND_image_color3\"\n"
         << "            asset inputs:file = @" << texture << "@ (\n"
         << "                colorSpace = \"srgb_texture\"\n"
         << "            )\n"
         << "            color3f outputs:out\n"
         << "        }\n"
         << "\n"
         << "        def Shader \"Surface\"\n"
         << "        {\n"
         << "            uniform token info:id = \"ND_surface\"\n"
         << "            token inputs:bsdf.connect = </Looks/Body/NodeGraphs.outputs:Mix_BSDF_out>\n"
         << "            token inputs:edf.connect = </Looks/Body/NodeGraphs.outputs:Emission_EDF_out>\n"
         << "            float inputs:opacity.connect = </Looks/Body/NodeGraphs.outputs:Opacity_out>\n"
         << "            token outputs:surface\n"
         << "        }\n"
         << "\n"
         << "        def NodeGraph \"NodeGraphs\"\n"
         << "        {\n"
         << "            color3f inputs:base_color.connect = </Looks/Body/Image.outputs:out>\n"
         << "            token outputs:Emission_EDF_out.connect = </Looks/Body/NodeGraphs/Emission.outputs:out>\n"
         << "            token outputs:Mix_BSDF_out.connect = </Looks/Body/NodeGraphs/Mix.outputs:out>\n"
         << "            float outputs:Opacity_out.connect = </Looks/Body/NodeGraphs/Opacity.outputs:out>\n"
         << "\n"
         << "            def Shader \"Diffuse\"\n"
         << "            {\n"
         << "                uniform token info:id = \"ND_oren_nayar_diffuse_bsdf\"\n"
         << "                color3f inputs:color.connect = </Looks/Body/NodeGraphs.inputs:base_color>\n"
         << "                float inputs:roughness.connect = </Looks/Body.inputs:roughness>\n"
         << "                token outputs:out\n"
         << "            }\n"
         << "\n"
         << "            def Shader \"Glossy\"\n"
         << "            {\n"
         << "                uniform token info:id = \"ND_dielectric_bsdf\"\n"
         << "                float inputs:weight = 0.2\n"
         << "                token outputs:out\n"
         << "            }\n"
         << "\n"
         << "            def Shader \"Mix\"\n"
         << "            {\n"
         << "                uniform token info:id = \"ND_mix_bsdf\"\n"
         << "                token inputs:bg.connect = </Looks/Body/NodeGraphs/Glossy.outputs:out>\n"
         << "                token inputs:fg.connect = </Looks/Body/NodeGraphs/Diffuse.outputs:out>\n"
         << "                float inputs:mix = 0.8\n"
         << "                token outputs:out\n"
         << "            }\n"
         << "\n"
         << "            def Shader \"Emission\"\n"
         << "            {\n"
         << "                uniform token info:id = \"ND_uniform_edf\"\n"
         << "                color3f inputs:color = (0, 0, 0)\n"
         << "                token outputs:out\n"
         << "            }\n"
         << "\n"
         << "            def Shader \"Opacity\"\n"
         << "            {\n"
         << "                uniform token info:id = \"ND_constant_float\"\n"
         << "                float inputs:value = 1\n"
         << "                float outputs:out\n"
         << "            }\n"
         << "        }\n"
         << "    }\n"
         << "}\n";

    return text.str();
}

// The mean RGB of the 4 x 4 pixels at the centre of a size x size render.
PXR_NS::GfVec3f
centreColour(const ShaderRenderTestUtils::ShaderRender& render,
             int size)
{
    PXR_NS::GfVec3f sum(0.f);
    int count = 0;
    for (int y = size / 2 - 2; y < size / 2 + 2; ++y) {
        for (int x = size / 2 - 2; x < size / 2 + 2; ++x) {
            const std::size_t at = ((std::size_t)y * (std::size_t)size + (std::size_t)x) * 4;
            if (at + 2 < render.rgba.pixels.size()) {
                sum += PXR_NS::GfVec3f(render.rgba.pixels[at], render.rgba.pixels[at + 1], render.rgba.pixels[at + 2]);
                ++count;
            }
        }
    }

    return count ? sum / (float)count : sum;
}

std::string
describe(const PXR_NS::GfVec3f& colour)
{
    std::ostringstream text;
    text << "centre (" << colour[0] << ", " << colour[1] << ", " << colour[2] << ")";

    return text.str();
}

void
expectRedDominant(const PXR_NS::GfVec3f& colour)
{
    EXPECT_GT(colour[0], 0.02f) << describe(colour);
    EXPECT_GT(colour[0], 3.f * colour[1]) << describe(colour);
    EXPECT_GT(colour[0], 3.f * colour[2]) << describe(colour);
}

void
expectGreenDominant(const PXR_NS::GfVec3f& colour)
{
    EXPECT_GT(colour[1], 0.02f) << describe(colour);
    EXPECT_GT(colour[1], 3.f * colour[0]) << describe(colour);
    EXPECT_GT(colour[1], 3.f * colour[2]) << describe(colour);
}

void
expectBlueDominant(const PXR_NS::GfVec3f& colour)
{
    EXPECT_GT(colour[2], 0.02f) << describe(colour);
    EXPECT_GT(colour[2], 3.f * colour[0]) << describe(colour);
    EXPECT_GT(colour[2], 3.f * colour[1]) << describe(colour);
}

void
expectNoFallbackWarning(const ShaderRenderTestUtils::ShaderRender& render)
{
    EXPECT_EQ(std::string::npos, render.warning.find(kFallbackWarning)) << render.warning;
}

class StormEditTest
    : public ShaderRenderTestUtils::ShaderRenderTest {
protected:
    StormEditTest()
        : ShaderRenderTest(kRenderDelegateStormId)
    {
    }

    virtual std::map<std::string, PXR_NS::VtValue> rendererSettings() const OVERRIDE
    {
        return std::map<std::string, PXR_NS::VtValue>();
    }
};

/*
 * USDRead -> USDEditMaterial -> USDRenderSettings -> USDRender through Base's renderer, with the
 * scene's material loaded into the USDEditMaterial as its Load button does.
 */
template <class Base>
class EditMaterialRenderTest
    : public Base {
protected:
    explicit EditMaterialRenderTest(const char* stage)
        : _stage(stage)
    {
    }

    virtual void SetUp() OVERRIDE
    {
        Base::SetUp();
        this->_size = kRenderSize;
    }

    virtual void TearDown() OVERRIDE
    {
        _loaded.clear();
        _openPbr.reset();
        _edit.reset();
        Base::TearDown();
    }

    // False after a gtest failure.
    bool buildAndLoad()
    {
        EXPECT_TRUE(_dir.isValid());
        const QString texture = _dir.filePath(QString::fromUtf8("albedo.png"));
        QImage pixels(8, 8, QImage::Format_RGB32);
        pixels.fill(kTextureColour);
        EXPECT_TRUE(pixels.save(texture)) << texture.toStdString();
        const QString scene = _dir.filePath(QString::fromUtf8("scene.usda"));
        QFile file(scene);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(sceneText(_stage, texture.toStdString()).c_str());
        file.close();

        this->_read = this->createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        _edit = createShaderNode(this->getApp(), PLUGINID_NATRON_USDEDITMATERIAL, this->getApp()->getProject());
        NodePtr settings = this->createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        this->_render = this->createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        EXPECT_TRUE(this->_read && _edit && settings && this->_render);
        if (!this->_read || !_edit || !settings || !this->_render) {
            return false;
        }
        KnobFile* fileKnob = dynamic_cast<KnobFile*>(this->_read->getKnobByName(kUSDReadParamFile).get());
        KnobStringBase* path = dynamic_cast<KnobStringBase*>(_edit->getKnobByName(kUSDEditMaterialParamMaterialPath).get());
        KnobChoice* renderer = dynamic_cast<KnobChoice*>(this->_render->getKnobByName(kUSDRenderParamRenderer).get());
        EXPECT_TRUE(fileKnob && path && renderer);
        if (!fileKnob || !path || !renderer) {
            return false;
        }
        fileKnob->setValue(scene.toStdString());
        path->setValue(std::string(kMaterial));
        if (!this->selectEntry(renderer, this->_rendererId)) {
            ADD_FAILURE() << "the Renderer menu has no " << this->_rendererId;

            return false;
        }
        EXPECT_TRUE(_edit->connectInput(this->_read, kUSDEditMaterialInputScene));
        this->connectNodes(_edit, settings, 0, true);
        this->connectNodes(settings, this->_render, 0, true);
        if (!RenderSettingsTestUtils::configure(settings, ShaderRenderTestUtils::kCamera, this->_size, this->_size)) {
            return false;
        }

        USDEditMaterial* effect = dynamic_cast<USDEditMaterial*>(_edit->getEffectInstance().get());
        EXPECT_TRUE(effect != nullptr);
        if (!effect) {
            return false;
        }
        MaterialLoadReport report;
        const std::shared_ptr<MaterialLoadCommand> command = effect->prepareMaterialLoadFromInput(false, &report);
        report = effect->commitMaterialLoad(command, report, [](const UndoCommandPtr& pushed) { pushed->redo(); });
        EXPECT_TRUE(command && report.loaded) << report.toString();
        if (!command || !report.loaded) {
            return false;
        }
        _loaded = command->getLoadedNodes();
        EXPECT_TRUE(loadedNode(kImage) && loadedNode(kDiffuse));

        return loadedNode(kImage) && loadedNode(kDiffuse);
    }

    NodePtr loadedNode(const char* prim) const
    {
        const std::map<std::string, NodePtr>::const_iterator found = _loaded.find(prim);

        return (found == _loaded.end()) ? NodePtr() : found->second;
    }

    // An open_pbr_surface on the mtlx terminal, its base colour read from the loaded Image, or
    // the replaced blue without readsImage.
    bool replaceSurfaceWithOpenPbr(bool readsImage = true)
    {
        _openPbr = createShaderNode(this->getApp(), mtlxPluginId(std::string(), "open_pbr_surface"), builderGraph(_edit));
        EXPECT_TRUE(_openPbr != nullptr);
        if (!_openPbr) {
            return false;
        }
        const bool coloured = readsImage ? readImageOnOpenPbr() : this->set(_openPbr, "base_color", { kReplacedBlue[0], kReplacedBlue[1], kReplacedBlue[2] });

        return coloured && this->connect(_openPbr, std::string(), builderOutput(_edit), "mtlx_surface");
    }

    bool readImageOnOpenPbr()
    {
        return this->connect(loadedNode(kImage), "out", _openPbr, "base_color");
    }

    // A Constant of the edited green, through an Input of the builder, in place of the Image's file.
    bool swapTextureForImageInput()
    {
        const NodePtr input = createShaderNode(this->getApp(), PLUGINID_NATRON_INPUT, builderGraph(_edit));
        const NodePtr constant = this->createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        EXPECT_TRUE(input && constant);
        if (!input || !constant) {
            return false;
        }
        KnobDoubleBase* colour = dynamic_cast<KnobDoubleBase*>(constant->getKnobByName(kConstantParamColor).get());
        EXPECT_TRUE(colour != nullptr);
        if (!colour) {
            return false;
        }
        for (int d = 0; d < std::min(3, colour->getDimension()); ++d) {
            colour->setValue(kEditedGreen[d], ViewSpec::all(), d);
        }
        EXPECT_EQ(2, _edit->getNInputs());
        EXPECT_TRUE(_edit->connectInput(constant, 1));

        return (_edit->getInput(1) == constant) && this->connect(input, std::string(), loadedNode(kImage), "file");
    }

    // Diffuse's colour unlinked from the texture and set to the edited green.
    bool editBaseColour()
    {
        const NodePtr diffuse = loadedNode(kDiffuse);
        const NetworkPorts* ports = networkPortsOf(diffuse);
        const std::vector<std::string> labels = ports ? ports->getPorts() : std::vector<std::string>();
        const std::vector<std::string>::const_iterator it = std::find(labels.begin(), labels.end(), std::string("color"));
        EXPECT_TRUE(it != labels.end()) << kDiffuse << " has no color port";
        if (it == labels.end()) {
            return false;
        }
        const int port = (int)(it - labels.begin());
        EXPECT_TRUE(diffuse->getInput(port) != nullptr) << kDiffuse << ".color was loaded unlinked";
        (void)diffuse->disconnectInput(port);

        return (diffuse->getInput(port) == nullptr) && this->set(diffuse, "color", { kEditedGreen[0], kEditedGreen[1], kEditedGreen[2] });
    }

    const std::string _stage;
    QTemporaryDir _dir;
    NodePtr _edit;
    NodePtr _openPbr;
    std::map<std::string, NodePtr> _loaded;
};
} // anon namespace

class USDEditMaterialRenderCyclesTest
    : public EditMaterialRenderTest<CyclesShaderTestUtils::CyclesShaderTest> {
protected:
    USDEditMaterialRenderCyclesTest()
        : EditMaterialRenderTest(kCyclesStage)
    {
    }

    virtual void SetUp() OVERRIDE
    {
        EditMaterialRenderTest::SetUp();
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(kCyclesSamples));
    }
};

class USDEditMaterialRenderMoonRayTest
    : public EditMaterialRenderTest<MoonRayShaderTestUtils::MoonRayShaderTest> {
protected:
    USDEditMaterialRenderMoonRayTest()
        : EditMaterialRenderTest(kMoonRayStage)
    {
    }

    virtual void SetUp() OVERRIDE
    {
        EditMaterialRenderTest::SetUp();
        std::map<std::string, PXR_NS::VtValue> settings = MoonRayShaderTestUtils::pixelSamples(kMoonRaySamples);
        // Each pixel sample fans out into light x bsdf samples, which dominates the render time.
        settings["moonray:sceneVariable:light_samples"] = PXR_NS::VtValue(1);
        settings["moonray:sceneVariable:bsdf_samples"] = PXR_NS::VtValue(1);
        settings["moonray:sceneVariable:max_depth"] = PXR_NS::VtValue(2);
        HydraRender::setRendererSettings(kMoonRayRendererId, settings);
    }
};

class USDEditMaterialRenderStormTest
    : public EditMaterialRenderTest<StormEditTest> {
protected:
    USDEditMaterialRenderStormTest()
        : EditMaterialRenderTest(kCyclesStage)
    {
    }

    // The surface the composed material's mtlx context resolves to, on the stage the edit passes on.
    PXR_NS::UsdShadeShader composedMtlxSurface(SceneQueryPool::Lease* lease)
    {
        ScenePayload payload;
        std::string error;
        EXPECT_EQ(EffectInstance::eRenderRoIRetCodeOk, _edit->getEffectInstance()->evaluateScene(EffectInstance::EvaluateSceneArgs(1., ViewIdx(0)), &payload, &error)) << error;
        *lease = SceneQueryPool::instance().borrow(payload, SceneLoadSet::everything(), &error);
        EXPECT_TRUE(lease->isValid()) << error;
        const PXR_NS::UsdStageRefPtr stage = lease->getStage();
        if (!stage) {
            return PXR_NS::UsdShadeShader();
        }
        const PXR_NS::UsdShadeMaterial material = PXR_NS::UsdShadeMaterialBindingAPI(stage->GetPrimAtPath(PXR_NS::SdfPath(kSphere))).ComputeBoundMaterial();
        EXPECT_EQ(PXR_NS::SdfPath(kMaterial), material.GetPath());

        return material ? material.ComputeSurfaceSource(PXR_NS::TfToken("mtlx")) : PXR_NS::UsdShadeShader();
    }
};

TEST_F(USDEditMaterialRenderCyclesTest, AnEditedBaseColourShowsAtTheSphereCentre)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildAndLoad());
    ShaderRenderTestUtils::ShaderRender loaded;
    ASSERT_TRUE(render(&loaded));
    expectNoFallbackWarning(loaded);
    expectRedDominant(centreColour(loaded, _size));

    ASSERT_TRUE(editBaseColour());
    ShaderRenderTestUtils::ShaderRender edited;
    ASSERT_TRUE(render(&edited));
    expectNoFallbackWarning(edited);
    expectGreenDominant(centreColour(edited, _size));
}

TEST_F(USDEditMaterialRenderCyclesTest, AnImageInputInPlaceOfTheTextureShowsItsColour)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildAndLoad());
    ShaderRenderTestUtils::ShaderRender loaded;
    ASSERT_TRUE(render(&loaded));
    expectRedDominant(centreColour(loaded, _size));

    ASSERT_TRUE(swapTextureForImageInput());
    ShaderRenderTestUtils::ShaderRender swapped;
    ASSERT_TRUE(render(&swapped));
    expectNoFallbackWarning(swapped);
    expectGreenDominant(centreColour(swapped, _size));
}

TEST_F(USDEditMaterialRenderMoonRayTest, AnOpenPbrSurfaceReplacesTheBsdfMixThenTakesAnImageInput)
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return;
    }
    ASSERT_TRUE(buildAndLoad());
    ShaderRenderTestUtils::ShaderRender loaded;
    ASSERT_TRUE(render(&loaded));
    expectNoFallbackWarning(loaded);
    expectRedDominant(centreColour(loaded, _size));

    ASSERT_TRUE(replaceSurfaceWithOpenPbr(false));
    ShaderRenderTestUtils::ShaderRender replaced;
    ASSERT_TRUE(render(&replaced));
    expectNoFallbackWarning(replaced);
    expectBlueDominant(centreColour(replaced, _size));

    ASSERT_TRUE(readImageOnOpenPbr());
    ASSERT_TRUE(swapTextureForImageInput());
    ShaderRenderTestUtils::ShaderRender swapped;
    ASSERT_TRUE(render(&swapped));
    expectNoFallbackWarning(swapped);
    expectGreenDominant(centreColour(swapped, _size));
}

// Storm compiles the mtlx network itself, so the composed material's mtlx surface is what it draws.
TEST_F(USDEditMaterialRenderStormTest, TheComposedMtlxSurfaceIsTheEditedOne)
{
    EXPECT_TRUE(MtlxSceneIndex::makeBackend(kStormDisplayName) == nullptr);
    ASSERT_TRUE(buildAndLoad());
    {
        SceneQueryPool::Lease lease;
        const PXR_NS::UsdShadeShader loaded = composedMtlxSurface(&lease);
        ASSERT_TRUE(bool(loaded));
        EXPECT_EQ(PXR_NS::SdfPath(std::string(kMaterial) + "/Surface"), loaded.GetPath());
    }

    ASSERT_TRUE(replaceSurfaceWithOpenPbr());
    SceneQueryPool::Lease lease;
    const PXR_NS::UsdShadeShader edited = composedMtlxSurface(&lease);
    ASSERT_TRUE(bool(edited));
    EXPECT_EQ(PXR_NS::SdfPath(kMaterial), edited.GetPath().GetParentPath());
    PXR_NS::TfToken id;
    EXPECT_TRUE(edited.GetShaderId(&id));
    EXPECT_EQ(PXR_NS::TfToken("ND_open_pbr_surface_surfaceshader"), id);
    const PXR_NS::UsdShadeInput baseColour = edited.GetInput(PXR_NS::TfToken("base_color"));
    ASSERT_TRUE(bool(baseColour));
    const PXR_NS::UsdShadeAttributeVector sources = PXR_NS::UsdShadeUtils::GetValueProducingAttributes(baseColour);
    ASSERT_EQ(1u, sources.size());
    EXPECT_EQ(PXR_NS::SdfPath(std::string(kImage) + ".outputs:out"), sources[0].GetPath());
}
