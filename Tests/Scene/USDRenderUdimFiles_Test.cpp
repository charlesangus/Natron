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
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <OpenImageIO/imageio.h>

#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "CyclesTestUtils.h"
#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Format.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/USDAssignMaterial.h"
#include "Engine/Nodes/Scene/USDCamera.h"
#include "Engine/Nodes/Scene/USDLight.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDOpenPBR.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDRenderSettings.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"
#include "LightLevelsTestUtils.h"
#include "QtWarningCollector.h"
#include "RenderBothWays.h"
#include "RenderSettingsTestUtils.h"
#include "Scene/ShaderBuilderTestUtils.h"
#include "Tests/Native/NativeGolden.h"
#include "Tests/TestWatchdog.h"

NATRON_NAMESPACE_USING

namespace {
const int kSize = 64;
const char* const kGoldenGroup = "USDRender";
// The quad's pixels from kTileFrom to kTileTo across its width are well inside tile 1001, and those
// from 1 - kTileTo to 1 - kTileFrom inside tile 1002; the filter blurs the edge between them.
const double kTileFrom = 0.15;
const double kTileTo = 0.4;
// How far the mean colour of a tile's pixels may be from another delegate's. The tiles are flat
// colours shown unlit, so only sampling noise and filtering at the quad's edges tell them apart.
const double kAcrossDelegatesTolerance = 0.05;

/*
 * The tolerances of a delegate's render against its golden: a pixel differs when a channel is off
 * by more than channel, up to differing of them may, and the mean difference stays under mean.
 * Cycles' run-time-picked CPU kernels and fast math move a pixel by a sixteenth of what it carries
 * at 16 samples; MoonRay at 2 samples by one half step of its fine passes.
 */
struct GoldenTolerance {
    float channel;
    double differing;
    double mean;
};

const GoldenTolerance kCyclesTolerance = { 0.08f, 0.01, 0.005 };
const GoldenTolerance kMoonRayTolerance = { 0.02f, 0.01, 0.005 };

std::map<std::string, PXR_NS::VtValue>
moonRaySamples(int samples)
{
    std::map<std::string, PXR_NS::VtValue> settings;
    settings["moonray:sceneVariable:pixel_samples"] = PXR_NS::VtValue(samples);

    return settings;
}

// Records rgba as the golden case when NATRON_GOLDEN_RECORD_DIR is set, otherwise compares it to the
// recorded one within tolerance.
void
matchGolden(const RenderedPlane& rgba,
            const char* goldenCase,
            const GoldenTolerance& tolerance)
{
    const ImageLayerDesc layer = ImageLayerDesc::getRGBAComponents();
    const std::string recordDir = goldenRecordDir();
    std::string error;
    if (!recordDir.empty()) {
        ParityF32Image image;
        image.width = rgba.window.width();
        image.height = rgba.window.height();
        image.nComps = (int)rgba.channels.size();
        image.pixels = rgba.pixels;
        const std::string path = parityReferencePath(recordDir, kGoldenGroup, goldenCase, 0, layer);
        EXPECT_TRUE(writeParityF32(path, image, &error)) << "cannot record: " << error;
        std::cout << "[ golden ] recorded " << path << std::endl;

        return;
    }
    const std::string refDir = goldenReferenceDir();
    const std::string path = parityReferencePath(refDir, kGoldenGroup, goldenCase, 0, layer);
    ParityF32Image reference;
    if (!readParityF32(path, &reference, &error)) {
        ADD_FAILURE() << "no golden reference " << path << " (" << error << "). Record it in the published build image "
                      << "by running this test with NATRON_GOLDEN_RECORD_DIR=" << refDir << " and commit the file.";

        return;
    }
    ASSERT_EQ(rgba.window.width(), reference.width) << path;
    ASSERT_EQ(rgba.window.height(), reference.height) << path;
    ASSERT_EQ((int)rgba.channels.size(), reference.nComps) << path;
    ASSERT_EQ(rgba.pixels.size(), reference.pixels.size()) << path;

    const int nComps = reference.nComps;
    const std::size_t pixels = reference.pixels.size() / (std::size_t)nComps;
    std::size_t differing = 0;
    double sum = 0.;
    float worst = 0.f;
    for (std::size_t p = 0; p < pixels; ++p) {
        bool differs = false;
        for (int k = 0; k < nComps; ++k) {
            const float d = std::fabs(rgba.pixels[p * nComps + k] - reference.pixels[p * nComps + k]);
            sum += d;
            differs = differs || !(d <= tolerance.channel);
            worst = std::max(worst, d);
        }
        differing += differs ? 1 : 0;
    }
    const double mean = sum / (double)reference.pixels.size();
    EXPECT_LE((double)differing, tolerance.differing * (double)pixels) << differing << " of " << pixels << " pixels differ from " << path << "; worst " << worst;
    EXPECT_LE(mean, tolerance.mean) << "mean difference from " << path << "; worst " << worst;
}

// The mean colour of each tile's pixels on the quad, tile 1001 on its left half, 1002 on its right.
struct TileMeans {
    std::array<double, 3> first;
    std::array<double, 3> second;
};
} // anonymous namespace

/*
 * A quad whose texture coordinates run 0 to 2 in u, so that its left half shows tile 1001 of a UDIM
 * file on disk and its right half tile 1002, bound to a MaterialX material at /Live that emits the
 * file with no base or specular, seen from 5 units, kSize x kSize. The suites below render it through
 * one delegate each, and USDRenderUdimFilesTest through every delegate there is.
 */
class UdimFilesRenderTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        _watchdog.start();
        TestWatchdog::setPhase("setup");
        BaseTest::SetUp();
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, CyclesTestUtils::fixedSampling(16));
        HydraRender::setRendererSettings(kMoonRayRendererId, moonRaySamples(2));
        ProjectPtr project = getApp()->getProject();
        project->setAutoSetProjectFormatEnabled(true);
        project->setOrAddProjectFormat(Format(0, 0, kSize, kSize, "udimFiles", 1.));
        TestWatchdog::setPhase("test body");
    }

    virtual void TearDown() OVERRIDE
    {
        _watchdog.start();
        TestWatchdog::setPhase("teardown: renderer settings");
        LiveTextureStore::instance().clear();
        HydraRender::setRendererSettings(kRenderDelegateCyclesId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::setRendererSettings(kMoonRayRendererId, std::map<std::string, PXR_NS::VtValue>());
        HydraRender::setRenderStatsForTests(kMoonRayRendererId, PXR_NS::VtDictionary());
        HydraRender::setMoonRayEngineNeverReadyForTests(false);
        TestWatchdog::setPhase("teardown: release cpu engines");
        HydraRender::releaseAllCpuEngines();
        TestWatchdog::setPhase("teardown: release scene queries");
        SceneQueryPool::instance().releaseIdle();
        TestWatchdog::setPhase("teardown: base");
        BaseTest::TearDown();
        _watchdog.stop();
    }

    TestWatchdog _watchdog;

    template <typename KNOB>
    static KNOB* knob(const NodePtr& node,
                      const char* name)
    {
        KNOB* k = dynamic_cast<KNOB*>(node->getKnobByName(name).get());
        EXPECT_TRUE(k != nullptr) << node->getPluginID() << " has no knob " << name;

        return k;
    }

    static bool setString(const NodePtr& node,
                          const char* name,
                          const char* value)
    {
        KnobString* k = knob<KnobString>(node, name);
        if (k) {
            k->setValue(std::string(value));
        }

        return k != nullptr;
    }

    static bool selectRenderer(KnobChoice* knob,
                               const std::string& id)
    {
        const std::vector<ChoiceOption> entries = knob->getEntries_mt_safe();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].id == id) {
                knob->setValue((int)i);

                return true;
            }
        }

        return false;
    }

    static std::string messageOf(const NodePtr& node)
    {
        QString message;
        int type = 0;
        node->getPersistentMessage(&message, &type, false);

        return message.toStdString();
    }

    static bool writeUdimQuad(const std::string& path)
    {
        std::ofstream file(path.c_str());

        file << "#usda 1.0\n"
                "(\n    upAxis = \"Y\"\n    metersPerUnit = 1\n)\n"
                "def Mesh \"Quad\" (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n"
                "    int[] faceVertexCounts = [4]\n"
                "    int[] faceVertexIndices = [0, 1, 2, 3]\n"
                "    point3f[] points = [(-1.5, -0.5, 0), (1.5, -0.5, 0), (1.5, 0.5, 0), (-1.5, 0.5, 0)]\n"
                "    texCoord2f[] primvars:st = [(0, 0), (2, 0), (2, 1), (0, 1)] (\n        interpolation = \"vertex\"\n    )\n"
                "    uniform token subdivisionScheme = \"none\"\n"
                "    rel material:binding = </Live>\n"
                "}\n";

        return bool(file);
    }

    // A small opaque EXR of one colour, a tile of a UDIM file set.
    static bool writeTileExr(const std::string& path,
                             float r,
                             float g,
                             float b)
    {
        const int size = 4;
        std::vector<float> pixels(std::size_t(size) * size * 4);
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            pixels[i + 0] = r;
            pixels[i + 1] = g;
            pixels[i + 2] = b;
            pixels[i + 3] = 1.f;
        }
        std::unique_ptr<OIIO::ImageOutput> out = OIIO::ImageOutput::create(path);
        if (!out) {
            ADD_FAILURE() << OIIO::geterror();

            return false;
        }
        const OIIO::ImageSpec spec(size, size, 4, OIIO::TypeDesc::FLOAT);
        const bool written = out->open(path, spec) && out->write_image(OIIO::TypeDesc::FLOAT, pixels.data());
        const bool closed = out->close();
        EXPECT_TRUE(written && closed) << out->geterror();

        return written && closed;
    }

    /*
     * In dir: the quad, and the tiles of tiles, 1001 green and any other red. Sets *quadPath and
     * *pattern, the UDIM path of the tiles.
     */
    static bool writeScene(const std::string& dir,
                           const std::vector<int>& tiles,
                           std::string* quadPath,
                           std::string* pattern)
    {
        *quadPath = dir + "/quad.usda";
        *pattern = dir + "/tile.<UDIM>.exr";
        if (!writeUdimQuad(*quadPath)) {
            ADD_FAILURE() << "cannot write " << *quadPath;

            return false;
        }
        for (const int tile : tiles) {
            const bool green = (tile == 1001);
            if (!writeTileExr(dir + "/tile." + std::to_string(tile) + ".exr", green ? 0.f : 1.f, green ? 1.f : 0.f, 0.f)) {
                return false;
            }
        }

        return true;
    }

    // The MaterialX node of type variant type in graph, null after a gtest failure.
    NodePtr createMtlxNode(const NodeCollectionPtr& graph,
                           const std::string& node,
                           const std::string& type)
    {
        NodePtr created = createShaderNode(getApp(), mtlxPluginId(std::string(), node), graph);
        if (!created) {
            ADD_FAILURE() << "no MaterialX node " << node;

            return NodePtr();
        }
        if (type.empty()) {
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

    // Connects output of upstream to port of downstream, showing the port first.
    static bool connectMtlxPort(const NodePtr& upstream,
                                const NodePtr& downstream,
                                const std::string& port)
    {
        NetworkNode* network = shaderEffect(downstream);
        if (!network || !upstream) {
            ADD_FAILURE() << "no shader node to connect " << port << " of";

            return false;
        }
        const std::vector<std::string> ports = network->getPorts();
        if (std::find(ports.begin(), ports.end(), port) == ports.end()) {
            EXPECT_TRUE(network->showPort(port)) << downstream->getPluginID() << " has no port " << port;
        }
        const bool connected = connectShaderPort(upstream, downstream, port);
        EXPECT_TRUE(connected) << upstream->getPluginID() << " does not connect to " << downstream->getPluginID() << "." << port;

        return connected;
    }

    // A USDOpenPBR at /Live emitting texturePath, null after a gtest failure.
    NodePtr createOpenPbr(const std::string& texturePath)
    {
        NodePtr shader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDOPENPBR));
        if (!shader) {
            ADD_FAILURE() << "USDOpenPBR is not registered";

            return NodePtr();
        }
        KnobDouble* base = knob<KnobDouble>(shader, "base_weight");
        KnobDouble* specular = knob<KnobDouble>(shader, "specular_weight");
        KnobDouble* luminance = knob<KnobDouble>(shader, "emission_luminance");
        KnobFile* texture = knob<KnobFile>(shader, (std::string("emission_color") + kUSDOpenPBRTextureSuffix).c_str());
        if (!base || !specular || !luminance || !texture || !setString(shader, kSceneParamPrimPath, "/Live")) {
            return NodePtr();
        }
        base->setValue(0.);
        specular->setValue(0.);
        luminance->setValue(1.);
        texture->setValue(texturePath);

        return shader;
    }

    /*
     * A USDMaterialBuilder's material at /Live: an OpenPBR surface emitting, with no base or
     * specular, what a MaterialX node of imageNode (image or tiledimage) reads from texturePath.
     * Returns the builder, null after a gtest failure.
     */
    NodePtr createBuilder(const std::string& texturePath,
                          const std::string& imageNode)
    {
        NodePtr builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        if (!builder || !setString(builder, kSceneParamPrimPath, "/Live")) {
            ADD_FAILURE() << "could not set up the builder";

            return NodePtr();
        }
        const NodeCollectionPtr graph = builderGraph(builder);
        const NodePtr output = builderOutput(builder);
        NodePtr surface = createMtlxNode(graph, "open_pbr_surface", std::string());
        NodePtr image = createMtlxNode(graph, imageNode, "color3");
        if (!output || !surface || !image) {
            return NodePtr();
        }
        const char* const weights[] = { "base_weight", "specular_weight" };
        for (const char* weight : weights) {
            KnobDoublePtr value = std::dynamic_pointer_cast<KnobDouble>(shaderEffect(surface)->getAttributeKnob(weight));
            if (!value) {
                ADD_FAILURE() << "open_pbr_surface has no " << weight;

                return NodePtr();
            }
            value->setValue(0.);
        }
        KnobDoublePtr luminance = std::dynamic_pointer_cast<KnobDouble>(shaderEffect(surface)->getAttributeKnob("emission_luminance"));
        KnobStringBasePtr file = std::dynamic_pointer_cast<KnobStringBase>(shaderEffect(image)->getAttributeKnob("file"));
        if (!luminance || !file) {
            ADD_FAILURE() << "no emission luminance or file knob";

            return NodePtr();
        }
        luminance->setValue(1.);
        file->setValue(texturePath);
        if (!connectMtlxPort(image, surface, "emission_color") || !connectMtlxPort(surface, output, "mtlx_surface")) {
            return NodePtr();
        }

        return builder;
    }

    /*
     * The quad of quadPath with the material described above, a USDOpenPBR for an empty imageNode
     * and a builder's imageNode node otherwise, rendered by renderer. Returns the USDRender, null
     * after a gtest failure.
     */
    NodePtr createGraph(const std::string& quadPath,
                        const std::string& texturePath,
                        const std::string& imageNode,
                        const std::string& renderer)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        NodePtr camera = createNode(QString::fromUtf8(PLUGINID_NATRON_USDCAMERA));
        NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_USDMERGE));
        NodePtr settings = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDERSETTINGS));
        NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
        if (!reader || !camera || !merge || !settings || !render) {
            ADD_FAILURE() << "a node is not registered";

            return NodePtr();
        }
        KnobFile* file = knob<KnobFile>(reader, kUSDReadParamFile);
        KnobDouble* translate = knob<KnobDouble>(camera, kSceneParamTranslate);
        KnobChoice* rendererKnob = knob<KnobChoice>(render, kUSDRenderParamRenderer);
        if (!file || !translate || !rendererKnob || !setString(camera, kSceneParamPrimPath, "/Cam")) {
            return NodePtr();
        }
        file->setValue(quadPath);
        translate->setValue(5., ViewSpec::all(), 2);
        if (!selectRenderer(rendererKnob, renderer)) {
            ADD_FAILURE() << "the Renderer menu has no " << renderer;

            return NodePtr();
        }
        connectNodes(reader, merge, 0, true);
        connectNodes(camera, merge, 1, true);
        NodePtr scene = merge;
        if (imageNode.empty()) {
            NodePtr material = createOpenPbr(texturePath);
            if (!material) {
                return NodePtr();
            }
            connectNodes(material, merge, 2, true);
        } else {
            NodePtr builder = createBuilder(texturePath, imageNode);
            NodePtr assign = createNode(QString::fromUtf8(PLUGINID_NATRON_USDASSIGNMATERIAL));
            if (!builder || !assign || !setString(assign, kUSDAssignMaterialParamPrimPattern, "/Quad")) {
                ADD_FAILURE() << "could not assign the builder's material";

                return NodePtr();
            }
            connectNodes(merge, assign, kUSDAssignMaterialInputScene, true);
            connectNodes(builder, assign, kUSDAssignMaterialInputMaterial, true);
            scene = assign;
        }
        connectNodes(scene, settings, 0, true);
        connectNodes(settings, render, 0, true);
        if (!RenderSettingsTestUtils::configure(settings, "/Cam", kSize, kSize)) {
            return NodePtr();
        }

        return render;
    }

    static bool renderOffMainThread(const NodePtr& render,
                                    std::vector<RenderedPlane>* planes)
    {
        bool rendered = false;
        std::string error;

        appPTR->clearAllCaches();
        std::thread worker([&]() {
            rendered = renderNodePlanesDirect(render, 1., ViewIdx(0), 0, RectI(0, 0, kSize, kSize), std::list<ImageLayerDesc>(1, ImageLayerDesc::getRGBAComponents()), planes, &error, false);
        });
        worker.join();
        appPTR->clearAllCaches();
        EXPECT_TRUE(rendered) << error;

        return rendered && (planes->size() == 1u);
    }

    /*
     * The mean colour over the pixels of the quad from from to to across its width, 0 being its left
     * edge, and how many there are. The quad is what is brighter than the black around it.
     */
    static int meanAcrossQuad(const RenderedPlane& plane,
                              double from,
                              double to,
                              std::array<double, 3>* mean)
    {
        const auto covered = [&plane](int x, int y) {
            const std::size_t i = (std::size_t(y) * kSize + x) * 4;

            return std::max({ plane.pixels[i], plane.pixels[i + 1], plane.pixels[i + 2] }) > 0.5f;
        };
        int left = kSize;
        int right = -1;
        for (int y = 0; y < kSize; ++y) {
            for (int x = 0; x < kSize; ++x) {
                if (covered(x, y)) {
                    left = std::min(left, x);
                    right = std::max(right, x);
                }
            }
        }
        *mean = { 0., 0., 0. };
        if (right - left < 16) {
            return 0;
        }
        int count = 0;
        for (int y = 0; y < kSize; ++y) {
            for (int x = left; x <= right; ++x) {
                const double across = (x - left + 0.5) / double(right - left + 1);
                if (!covered(x, y) || (across < from) || (across > to)) {
                    continue;
                }
                const std::size_t i = (std::size_t(y) * kSize + x) * 4;
                for (int k = 0; k < 3; ++k) {
                    (*mean)[k] += plane.pixels[i + k];
                }
                ++count;
            }
        }
        for (int k = 0; (k < 3) && count; ++k) {
            (*mean)[k] /= count;
        }

        return count;
    }

    static bool tileMeansOf(const RenderedPlane& plane,
                            TileMeans* means)
    {
        const int first = meanAcrossQuad(plane, kTileFrom, kTileTo, &means->first);
        const int second = meanAcrossQuad(plane, 1. - kTileTo, 1. - kTileFrom, &means->second);
        EXPECT_GT(first, 20) << "the quad is not drawn";
        EXPECT_GT(second, 20) << "the quad is not drawn";

        return (first > 20) && (second > 20);
    }

    // That the quad's left half shows tile 1001, green, and its right half second.
    static void expectTiles(const TileMeans& means,
                            const std::array<double, 3>& second,
                            const std::string& what)
    {
        EXPECT_GT(means.first[1], 0.9) << what << ": u in 0 to 1 is tile 1001, green: " << means.first[0] << ", " << means.first[1] << ", " << means.first[2];
        EXPECT_LT(means.first[0], 0.05) << what;
        EXPECT_LT(means.first[2], 0.05) << what;
        for (int k = 0; k < 3; ++k) {
            EXPECT_NEAR(second[k], means.second[k], 0.1) << what << ": u in 1 to 2, channel " << k << ": " << means.second[0] << ", " << means.second[1] << ", " << means.second[2];
        }
    }

    static std::array<double, 3> red()
    {
        return { 1., 0., 0. };
    }

    static std::array<double, 3> magenta()
    {
        return { kLiveTextureMissingColour[0], kLiveTextureMissingColour[1], kLiveTextureMissingColour[2] };
    }

    /*
     * Renders the quad with tiles on disk through renderer, the material a USDOpenPBR or a builder's
     * imageNode node, and expects tile 1002 to show second; with a goldenCase, matches it too. An
     * absent 1002 below a tile on disk is warned of.
     */
    void expectUdimFile(const std::string& renderer,
                        const std::vector<int>& tiles,
                        const std::string& imageNode,
                        const std::array<double, 3>& second,
                        const char* goldenCase,
                        const GoldenTolerance& tolerance)
    {
        QTemporaryDir tmp;
        ASSERT_TRUE(tmp.isValid());
        std::string quadPath;
        std::string pattern;
        ASSERT_TRUE(writeScene(tmp.path().toStdString(), tiles, &quadPath, &pattern));
        QtWarningCollector warnings;
        NodePtr render = createGraph(quadPath, pattern, imageNode, renderer);
        ASSERT_TRUE(bool(render));

        std::vector<RenderedPlane> planes;
        ASSERT_TRUE(renderOffMainThread(render, &planes));
        const std::string what = renderer + (imageNode.empty() ? std::string(" OpenPBR") : " " + imageNode);
        const bool gap = (std::find(tiles.begin(), tiles.end(), 1002) == tiles.end());
        if (gap) {
            EXPECT_TRUE(warnings.any(pattern, "1002")) << what << "\n"
                                                       << warnings.all();
        } else {
            EXPECT_FALSE(warnings.any(pattern, "UDIM texture")) << what << "\n"
                                                                << warnings.all();
        }
        TileMeans means;
        ASSERT_TRUE(tileMeansOf(planes[0], &means));
        expectTiles(means, second, what);
        if (goldenCase) {
            matchGolden(planes[0], goldenCase, tolerance);
        }
    }
};

class USDRenderUdimFilesCyclesTest
    : public UdimFilesRenderTest {
};

class USDRenderUdimFilesMoonRayTest
    : public UdimFilesRenderTest {
};

class USDRenderUdimFilesTest
    : public UdimFilesRenderTest {
};

// Cycles' MaterialX image nodes get the tiles of a UDIM file on disk as its UsdUVTexture does.
TEST_F(USDRenderUdimFilesCyclesTest, AnOpenPbrUdimFileShowsEveryTile)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectUdimFile(kRenderDelegateCyclesId, { 1001, 1002 }, std::string(), red(), "CyclesUdimFileOpenPbr", kCyclesTolerance);
}

TEST_F(USDRenderUdimFilesCyclesTest, ABuilderUdimImageShowsEveryTile)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectUdimFile(kRenderDelegateCyclesId, { 1001, 1002 }, "image", red(), nullptr, kCyclesTolerance);
}

TEST_F(USDRenderUdimFilesCyclesTest, ABuilderUdimTiledImageShowsEveryTile)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectUdimFile(kRenderDelegateCyclesId, { 1001, 1002 }, "tiledimage", red(), "CyclesUdimFileTiledImage", kCyclesTolerance);
}

// Tiles 1001 and 1003 on disk: 1002, below the highest, shows magenta and is warned of.
TEST_F(USDRenderUdimFilesCyclesTest, AnOpenPbrGapInAUdimFileShowsMagentaAndWarns)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    expectUdimFile(kRenderDelegateCyclesId, { 1001, 1003 }, std::string(), magenta(), nullptr, kCyclesTolerance);
}

// A UDIM file with no tile on disk shows the missing colour over the whole quad, not the image's
// default input.
TEST_F(USDRenderUdimFilesCyclesTest, AnOpenPbrUdimFileWithNoTileShowsMagentaAndWarns)
{
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string quadPath;
    std::string pattern;
    ASSERT_TRUE(writeScene(tmp.path().toStdString(), std::vector<int>(), &quadPath, &pattern));
    QtWarningCollector warnings;
    NodePtr render = createGraph(quadPath, pattern, std::string(), kRenderDelegateCyclesId);
    ASSERT_TRUE(bool(render));

    std::vector<RenderedPlane> planes;
    ASSERT_TRUE(renderOffMainThread(render, &planes));
    EXPECT_TRUE(warnings.any(pattern, "no tile")) << warnings.all();
    std::array<double, 3> whole;
    ASSERT_GT(meanAcrossQuad(planes[0], 0., 1., &whole), 20);
    for (int k = 0; k < 3; ++k) {
        EXPECT_NEAR(magenta()[k], whole[k], 0.1) << "channel " << k << ": " << whole[0] << ", " << whole[1] << ", " << whole[2];
    }
}

// MoonRay's vectorized MaterialX image shaders cannot read a UDIM file; the filter expands it per tile.
TEST_F(USDRenderUdimFilesMoonRayTest, AnOpenPbrUdimFileShowsEveryTile)
{
    if (!LightLevelsTestUtils::moonRayOrSkip()) {
        return;
    }
    expectUdimFile(kMoonRayRendererId, { 1001, 1002 }, std::string(), red(), "MoonRayUdimFileOpenPbr", kMoonRayTolerance);
}

TEST_F(USDRenderUdimFilesMoonRayTest, ABuilderUdimTiledImageShowsEveryTile)
{
    if (!LightLevelsTestUtils::moonRayOrSkip()) {
        return;
    }
    expectUdimFile(kMoonRayRendererId, { 1001, 1002 }, "tiledimage", red(), nullptr, kMoonRayTolerance);
}

// Tiles 1001 and 1003 on disk: 1002, below the highest, shows magenta, as in Cycles, and is warned of.
TEST_F(USDRenderUdimFilesMoonRayTest, AnOpenPbrGapInAUdimFileShowsMagentaAndWarns)
{
    if (!LightLevelsTestUtils::moonRayOrSkip()) {
        return;
    }
    expectUdimFile(kMoonRayRendererId, { 1001, 1003 }, std::string(), magenta(), nullptr, kMoonRayTolerance);
}

// One OpenPBR scene through Storm, Cycles and MoonRay: each tile's mean colour is the same in every
// delegate. A delegate missing here is left out.
TEST_F(USDRenderUdimFilesTest, EveryDelegateLaysOutTheTilesOfAnOpenPbrUdimFileAlike)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    std::string quadPath;
    std::string pattern;
    ASSERT_TRUE(writeScene(tmp.path().toStdString(), { 1001, 1002 }, &quadPath, &pattern));

    struct Delegate {
        const char* id;
        const char* phase;
        bool available;
    };
    const Delegate delegates[] = {
        { kRenderDelegateStormId, "render: Storm", LightLevelsTestUtils::stormOrSkip() },
        { kRenderDelegateCyclesId, "render: Cycles", CyclesTestUtils::cyclesOrSkip() },
        { kMoonRayRendererId, "render: MoonRay", LightLevelsTestUtils::moonRayOrSkip() },
    };
    std::vector<std::pair<std::string, TileMeans>> rendered;
    for (const Delegate& delegate : delegates) {
        if (!delegate.available) {
            continue;
        }
        TestWatchdog::setPhase(delegate.phase);
        NodePtr render = createGraph(quadPath, pattern, std::string(), delegate.id);
        ASSERT_TRUE(bool(render)) << delegate.id;
        std::vector<RenderedPlane> planes;
        ASSERT_TRUE(renderOffMainThread(render, &planes)) << delegate.id;
        TileMeans means;
        ASSERT_TRUE(tileMeansOf(planes[0], &means)) << delegate.id;
        expectTiles(means, red(), delegate.id);
        rendered.push_back(std::make_pair(std::string(delegate.id), means));
        HydraRender::releaseAllCpuEngines();
    }
    TestWatchdog::setPhase("test body");
    for (std::size_t i = 1; i < rendered.size(); ++i) {
        for (int k = 0; k < 3; ++k) {
            EXPECT_NEAR(rendered[0].second.first[k], rendered[i].second.first[k], kAcrossDelegatesTolerance) << "tile 1001, channel " << k << ": " << rendered[0].first << " against " << rendered[i].first;
            EXPECT_NEAR(rendered[0].second.second[k], rendered[i].second.second[k], kAcrossDelegatesTolerance) << "tile 1002, channel " << k << ": " << rendered[0].first << " against " << rendered[i].first;
        }
    }
}
