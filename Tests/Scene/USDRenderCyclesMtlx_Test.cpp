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

#include <cmath>
#include <fstream>
#include <list>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/ViewIdx.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"

NATRON_NAMESPACE_USING

namespace {
const int kSize = 32;
const char* const kCamera = "/World/Cam";

// A sphere under a white dome, so a diffuse surface reads its base colour back.
const char* const kStage = "#usda 1.0\n(\n    defaultPrim = \"World\"\n    metersPerUnit = 0.01\n    upAxis = \"Y\"\n)\n\n"
                           "def Xform \"World\"\n{\n"
                           "    def Camera \"Cam\"\n    {\n        float focalLength = 35\n        float horizontalAperture = 36\n"
                           "        float verticalAperture = 36\n        float2 clippingRange = (0.1, 100)\n"
                           "        double3 xformOp:translate = (0, 0, 6)\n        uniform token[] xformOpOrder = [\"xformOp:translate\"]\n    }\n"
                           "    def DomeLight \"Fill\"\n    {\n        float inputs:intensity = 1\n    }\n"
                           "    def Sphere \"Ball\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
                           "        double radius = 1.5\n        rel material:binding = </MaterialX/Materials/Mat>\n    }\n}\n\n"
                           "def Scope \"MaterialX\" (\n    references = @./material.mtlx@</MaterialX>\n)\n{\n}\n";

std::string
surfaceDocument(const std::string& nodes,
                const std::string& baseColor)
{
    return "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\" colorspace=\"lin_rec709\">\n" + nodes
        + "  <standard_surface name=\"Surface\" type=\"surfaceshader\">\n" + baseColor
        + "    <input name=\"specular_roughness\" type=\"float\" value=\"0.6\" />\n"
          "  </standard_surface>\n"
          "  <surfacematerial name=\"Mat\" type=\"material\">\n"
          "    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"Surface\" />\n"
          "  </surfacematerial>\n</materialx>\n";
}

const char* const kConstantTimesHalf = "  <constant name=\"Base\" type=\"color3\">\n"
                                       "    <input name=\"value\" type=\"color3\" value=\"0.5, 0.5, 0.5\" />\n  </constant>\n"
                                       "  <multiply name=\"Product\" type=\"color3\">\n"
                                       "    <input name=\"in1\" type=\"color3\" nodename=\"Base\" />\n"
                                       "    <input name=\"in2\" type=\"color3\" value=\"0.5, 0.5, 0.5\" />\n  </multiply>\n";

const char* const kProductAsBaseColor = "    <input name=\"base_color\" type=\"color3\" nodename=\"Product\" />\n";

std::string
literalBaseColor(const char* value)
{
    return std::string("    <input name=\"base_color\" type=\"color3\" value=\"") + value + "\" />\n";
}

// noise2d has no Cycles mapping yet, so a material using it cannot be translated.
const char* const kNoiseNode = "  <noise2d name=\"Noise\" type=\"color3\" />\n";
const char* const kNoiseAsBaseColor = "    <input name=\"base_color\" type=\"color3\" nodename=\"Noise\" />\n";

std::size_t
pixelIndex(int x,
           int y)
{
    return (std::size_t)y * (std::size_t)kSize + (std::size_t)x;
}
} // anon namespace

class USDRenderCyclesMtlxTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(16));
    }

    virtual void TearDown() OVERRIDE
    {
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    static bool write(const QString& path,
                      const std::string& text)
    {
        std::ofstream out(path.toStdString().c_str());
        out << text;

        return bool(out);
    }

    // Renders the sphere of a stage whose material is the document, on a fresh engine; the render
    // node is kept in *render for its messages. False after a gtest failure.
    bool renderMaterial(const std::string& document,
                        std::vector<float>* rgba,
                        NodePtr* render)
    {
        HydraRender::releaseAllCpuEngines();
        const QString dir = _dir.path();
        const QString stage = dir + QString::fromUtf8("/stage") + QString::number(_files) + QString::fromUtf8(".usda");
        const QString mtlx = dir + QString::fromUtf8("/material.mtlx");
        ++_files;
        if (!_dir.isValid() || !write(stage, kStage) || !write(mtlx, document)) {
            ADD_FAILURE() << "cannot write the stage under " << dir.toStdString();

            return false;
        }
        NodePtr read = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        *render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!read || !settings || !*render) {
            ADD_FAILURE() << "a 3D node is not registered";

            return false;
        }
        KnobFile* file = dynamic_cast<KnobFile*>(read->getKnobByName(kUSDReadParamFile).get());
        KnobChoice* renderer = dynamic_cast<KnobChoice*>((*render)->getKnobByName(kUSDRenderParamRenderer).get());
        if (!file || !renderer) {
            ADD_FAILURE() << "USDRead or USDRender lacks a knob";

            return false;
        }
        file->setValue(stage.toStdString());
        bool found = false;
        const std::vector<ChoiceOption> entries = renderer->getEntries_mt_safe();
        for (std::size_t i = 0; i < entries.size() && !found; ++i) {
            if (entries[i].id == kRenderDelegateCyclesId) {
                renderer->setValue((int)i);
                found = true;
            }
        }
        if (!found) {
            ADD_FAILURE() << "the Renderer menu has no " << kRenderDelegateCyclesId;

            return false;
        }
        connectNodes(read, settings, 0, true);
        connectNodes(settings, *render, 0, true);
        if (!RenderSettingsTestUtils::configure(settings, kCamera, kSize, kSize)) {
            return false;
        }
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        if (!renderNodePlanesDirect(*render, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), layers, &planes, &error)) {
            ADD_FAILURE() << error;

            return false;
        }
        if (planes.size() != 1 || planes[0].pixels.size() != (std::size_t)kSize * (std::size_t)kSize * 4) {
            ADD_FAILURE() << "the render is not one RGBA plane of the format";

            return false;
        }
        *rgba = planes[0].pixels;

        return true;
    }

    QTemporaryDir _dir;
    int _files = 0;
};

TEST_F(USDRenderCyclesMtlxTest, BackendIsRegisteredForCycles)
{
    bool found = false;
    for (const std::string& name : MtlxSceneIndex::registeredRenderers()) {
        found = found || (name == kMtlxCyclesRenderer);
    }
    EXPECT_TRUE(found);
    const std::shared_ptr<const MtlxBackend> backend = MtlxSceneIndex::makeBackend(kMtlxCyclesRenderer);
    ASSERT_TRUE(backend != nullptr);
    EXPECT_EQ(std::string("cycles"), backend->context());
    EXPECT_EQ(std::string("surface"), backend->terminal(MtlxTerminal::Surface));
    for (const char* nodeDef : { "ND_constant_float", "ND_constant_color3", "ND_multiply_float", "ND_multiply_color3", "ND_normal_vector3", "ND_tangent_vector3", "ND_texcoord_vector2" }) {
        EXPECT_TRUE(backend->isAtomic(nodeDef)) << nodeDef;
    }
    EXPECT_TRUE(backend->mapsDirectly("ND_standard_surface_surfaceshader"));
}

TEST_F(USDRenderCyclesMtlxTest, FallbackIsAMagentaPrincipledBsdf)
{
    const MtlxNetwork fallback = MtlxSceneIndex::makeBackend(kMtlxCyclesRenderer)->fallback();
    ASSERT_EQ(1u, fallback.nodes.size());
    EXPECT_EQ(std::string("cycles_principled_bsdf"), fallback.nodes.begin()->second.nodeDef);
    ASSERT_EQ(1u, fallback.terminals.count("surface"));
    EXPECT_EQ(fallback.nodes.begin()->first, fallback.terminals.at("surface").node);
}

// A constant of 0.5 times 0.5 into base_color lights the sphere as a literal base_color of 0.25
// does, since both reach the same Principled BSDF with the same sampling and seed.
TEST_F(USDRenderCyclesMtlxTest, ConstantIntoMultiplyIntoSurfaceMatchesTheLiteralValue)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> network;
    std::vector<float> literal;
    std::vector<float> brighter;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(surfaceDocument(kConstantTimesHalf, kProductAsBaseColor), &network, &render));
    EXPECT_FALSE(render->hasPersistentMessage());
    ASSERT_TRUE(renderMaterial(surfaceDocument(std::string(), literalBaseColor("0.25, 0.25, 0.25")), &literal, &render));
    ASSERT_TRUE(renderMaterial(surfaceDocument(std::string(), literalBaseColor("0.8, 0.8, 0.8")), &brighter, &render));

    const std::size_t centre = pixelIndex(kSize / 2, kSize / 2);
    for (int c = 0; c < 3; ++c) {
        EXPECT_GT(network[centre * 4 + c], 0.02f);
        EXPECT_NEAR(literal[centre * 4 + c], network[centre * 4 + c], 0.02f * literal[centre * 4 + c] + 1e-4f) << "channel " << c;
        EXPECT_GT(brighter[centre * 4 + c], 1.5f * network[centre * 4 + c]) << "channel " << c;
    }
}

// The network cannot be translated, so the sphere gets the flat magenta fallback and the render
// says why.
TEST_F(USDRenderCyclesMtlxTest, UntranslatableMaterialRendersMagentaWithAWarning)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    std::vector<float> rgba;
    NodePtr render;
    ASSERT_TRUE(renderMaterial(surfaceDocument(kNoiseNode, kNoiseAsBaseColor), &rgba, &render));

    const std::size_t centre = pixelIndex(kSize / 2, kSize / 2);
    const float red = rgba[centre * 4];
    const float green = rgba[centre * 4 + 1];
    const float blue = rgba[centre * 4 + 2];
    EXPECT_GT(red, 0.5f);
    EXPECT_NEAR(red, blue, 0.1f * red);
    EXPECT_LT(green, 0.1f * red);

    ASSERT_TRUE(render->hasPersistentMessage());
    QString message;
    int type = 0;
    render->getPersistentMessage(&message, &type, false);
    EXPECT_NE(std::string::npos, message.toStdString().find("cannot translate MaterialX node ND_noise2d_color3")) << message.toStdString();
}
