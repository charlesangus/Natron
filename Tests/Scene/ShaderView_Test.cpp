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
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <list>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "RenderBothWays.h"
#include "Scene/CyclesTestUtils.h"
#include "Scene/MoonRayShaderTestUtils.h"
#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderView.h"
#include "Engine/Nodes/Scene/Shaders/ShaderViewAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderViewScene.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {
typedef std::chrono::steady_clock Clock;

// A checker of 8 x 8 cells on a 64-pixel Tile: each cell is 8 pixels wide, so no pixel centre lies
// near a cell's edge.
const int kCheckerResolution = 64;
const int kCheckerCells = 8;
// Negative and above-1 components, which a renderer flooring or clamping emission would change.
const float kColour1[3] = { 0.8f, -0.25f, 2.f };
const float kColour2[3] = { 0.1f, 0.5f, -1.5f };
const float kExact = 1e-4f;
// A half float rounds to 11 significant bits.
const float kHalfRelative = 1.f / 1024.f;
const double kAbortBudgetMs = 200.;

void
pointEGLAtMesa()
{
    if (!std::getenv("__EGL_VENDOR_LIBRARY_FILENAMES") && !std::getenv("__EGL_VENDOR_LIBRARY_DIRS")
        && (access("/usr/share/glvnd/egl_vendor.d", F_OK) == 0) && (access("/usr/local/share/glvnd/egl_vendor.d", F_OK) == 0)) {
        setenv("__EGL_VENDOR_LIBRARY_DIRS", "/usr/share/glvnd/egl_vendor.d", 1);
    }
}

// The bundled gtest has no GTEST_SKIP, so the test returns early on false;
// NATRON_TEST_REQUIRE_GL=1 turns that skip into a failure.
bool
glOrSkip()
{
    pointEGLAtMesa();
    std::string error;
    if (!HydraRender::contextDescription(&error).empty()) {
        return true;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::string(require) == "1")) {
        ADD_FAILURE() << error << " (NATRON_TEST_REQUIRE_GL=1)";
    } else {
        std::printf("[  SKIPPED ] %s\n", error.c_str());
    }

    return false;
}

// MaterialX through MoonRay also needs its ND_* shader classes installed.
bool
mtlxMoonRayOrSkip()
{
    if (!MoonRayShaderTestUtils::moonRayOrSkip()) {
        return false;
    }
    if (mtlxMoonRayInstalledShaderClasses().empty()) {
        const char* require = std::getenv("NATRON_TEST_REQUIRE_MOONRAY");
        if (require && (std::string(require) == "1")) {
            ADD_FAILURE() << "NATRON_TEST_REQUIRE_MOONRAY=1 but RDL2_DSO_PATH holds no MoonRay ND_* shader";
        } else {
            std::printf("[  SKIPPED ] RDL2_DSO_PATH holds no MoonRay ND_* shader\n");
        }

        return false;
    }

    return true;
}

bool
rendererOrSkip(ShaderView::RendererEnum renderer)
{
    switch (renderer) {
    case ShaderView::eRendererCycles:
        return CyclesTestUtils::cyclesOrSkip();
    case ShaderView::eRendererMoonRay:
        return mtlxMoonRayOrSkip();
    case ShaderView::eRendererStorm:
        break;
    }

    return glOrSkip();
}

// Both checkers here give colour1 where the cells' indices sum to an odd number, colour2 elsewhere.
const float*
checkerColour(int x,
              int y)
{
    const int cell = kCheckerResolution / kCheckerCells;

    return (((x / cell) + (y / cell)) % 2 == 1) ? kColour1 : kColour2;
}

struct ViewRender {
    RenderedPlane rgba;
    // The view's warning or error after the render, empty when it has none.
    std::string message;
};

class ShaderViewTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _builder = createShaderNode(getApp(), PLUGINID_NATRON_USDMATERIALBUILDER, getApp()->getProject());
        _graph = builderGraph(_builder);
        _output = builderOutput(_builder);
        _view = ShaderViewRender::create(getApp());
    }

    virtual void TearDown() OVERRIDE
    {
        if (ShaderViewRender* effect = viewEffect()) {
            effect->setViewedNode(NodePtr(), std::string());
        }
        if (_view) {
            _view->destroyNode(true, false);
        }
        _view.reset();
        _output.reset();
        _graph.reset();
        _builder.reset();
        getApp()->getProject()->reset(false, true);
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        LiveTextureStore::instance().clear();
        BaseTest::TearDown();
    }

    ShaderViewRender* viewEffect() const
    {
        return _view ? dynamic_cast<ShaderViewRender*>(_view->getEffectInstance().get()) : nullptr;
    }

    NodePtr shader(const std::string& id)
    {
        NodePtr node = createShaderNode(getApp(), id, _graph);
        EXPECT_TRUE(bool(node)) << "no shader node " << id;

        return node;
    }

    // A MaterialX node of the builder set to its variant type, or left at its first for an empty type.
    NodePtr mtlx(const std::string& node,
                 const std::string& type = std::string())
    {
        NodePtr created = shader(mtlxPluginId(std::string(), node));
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

    // Connects output of upstream to port of downstream, showing the port first.
    static bool connect(const NodePtr& upstream,
                        const std::string& output,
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
        const bool connected = connectShaderPort(upstream, downstream, port, output);
        EXPECT_TRUE(connected) << upstream->getPluginID() << "." << output << " does not connect to " << downstream->getPluginID() << "." << port;

        return connected;
    }

    // Sets the knob of attribute of a shader node to values, one per dimension.
    static bool set(const NodePtr& node,
                    const std::string& attribute,
                    const std::vector<double>& values)
    {
        NetworkNode* network = shaderEffect(node);
        const KnobIPtr knob = network ? network->getAttributeKnob(attribute) : KnobIPtr();
        if (!knob) {
            ADD_FAILURE() << (node ? node->getPluginID() : std::string("no node")) << " has no knob for " << attribute;

            return false;
        }
        for (std::size_t i = 0; i < values.size(); ++i) {
            if (KnobDoubleBase* d = dynamic_cast<KnobDoubleBase*>(knob.get())) {
                d->setValue(values[i], ViewSpec::all(), (int)i);
            } else if (KnobIntBase* n = dynamic_cast<KnobIntBase*>(knob.get())) {
                n->setValue((int)values[i], ViewSpec::all(), (int)i);
            } else {
                ADD_FAILURE() << attribute << " of " << node->getPluginID() << " is not a number knob";

                return false;
            }
        }

        return true;
    }

    static bool setColour(const NodePtr& node,
                          const std::string& attribute,
                          const float* colour)
    {
        return set(node, attribute, { colour[0], colour[1], colour[2] });
    }

    // Sets the view's int or menu knob name to value.
    bool setViewKnob(const char* name,
                     int value)
    {
        const KnobIPtr knob = _view ? _view->getKnobByName(name) : KnobIPtr();
        if (KnobChoice* choice = dynamic_cast<KnobChoice*>(knob.get())) {
            choice->setValue(value);

            return true;
        }
        if (KnobInt* integer = dynamic_cast<KnobInt*>(knob.get())) {
            integer->setValue(value);

            return true;
        }
        ADD_FAILURE() << "the view has no int or menu knob " << name;

        return false;
    }

    // Views output of node on shape with renderer at resolution pixels a side; false after a gtest failure.
    bool view(const NodePtr& node,
              const std::string& output,
              ShaderView::ShapeEnum shape,
              ShaderView::RendererEnum renderer,
              int resolution)
    {
        ShaderViewRender* effect = viewEffect();
        EXPECT_TRUE(effect && node);
        if (!effect || !node) {
            return false;
        }
        effect->setViewedNode(node, output);

        return setViewKnob(kShaderViewParamShape, (int)shape) && setViewKnob(kShaderViewParamRenderer, (int)renderer)
            && setViewKnob(kShaderViewParamResolution, resolution);
    }

    /**
     * @brief Renders roi of the view's RGBA; false after a gtest failure. The render runs off the main
     * thread, as renders do outside the tests, and the caches, which belong to the main thread, are
     * emptied here on both sides of it.
     **/
    bool render(const RectI& roi,
                ViewRender* out)
    {
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        bool rendered = false;
        appPTR->clearAllCaches();
        std::thread worker([&]() {
            rendered = renderNodePlanesDirect(_view, 1., ViewIdx(0), 0, roi, layers, &planes, &error, false /*byPassCache*/);
        });
        worker.join();
        appPTR->clearAllCaches();
        const std::size_t expected = (std::size_t)roi.width() * (std::size_t)roi.height() * 4;
        if (!rendered || (planes.size() != 1) || (planes[0].pixels.size() != expected)) {
            ADD_FAILURE() << (rendered ? std::string() : "renderRoI failed: " + error + "; ") << "the render gave no " << roi.width() << " x " << roi.height()
                          << " RGBA plane";

            return false;
        }
        out->rgba = planes[0];
        QString message;
        int type = (int)eMessageTypeInfo;
        _view->getPersistentMessage(&message, &type, false);
        out->message = ((type == (int)eMessageTypeWarning) || (type == (int)eMessageTypeError)) ? message.toStdString() : std::string();

        return true;
    }

    // Expects the full render of the view to be the checker of kColour1 and kColour2 in every pixel.
    void expectChecker(ShaderView::RendererEnum renderer,
                       const std::string& what)
    {
        ViewRender out;
        ASSERT_TRUE(render(RectI(0, 0, kCheckerResolution, kCheckerResolution), &out)) << what;
        EXPECT_TRUE(out.message.empty()) << what << ": " << out.message;
        const bool half = (renderer == ShaderView::eRendererStorm);
        int wrong = 0;
        std::string firstWrong;
        for (int y = 0; y < kCheckerResolution; ++y) {
            for (int x = 0; x < kCheckerResolution; ++x) {
                const float* pixel = &out.rgba.pixels[((std::size_t)y * kCheckerResolution + (std::size_t)x) * 4];
                const float* expected = checkerColour(x, y);
                bool right = std::fabs(pixel[3] - 1.f) <= kExact;
                for (int c = 0; c < 3; ++c) {
                    const float tolerance = half ? std::max(kExact, std::fabs(expected[c]) * kHalfRelative) : kExact;
                    right = right && (std::fabs(pixel[c] - expected[c]) <= tolerance);
                }
                if (!right) {
                    if (wrong == 0) {
                        std::ostringstream s;
                        s << "(" << x << ", " << y << ") is " << pixel[0] << ", " << pixel[1] << ", " << pixel[2] << ", " << pixel[3] << " for "
                          << expected[0] << ", " << expected[1] << ", " << expected[2] << ", 1";
                        firstWrong = s.str();
                    }
                    ++wrong;
                }
            }
        }
        EXPECT_EQ(0, wrong) << what << ": " << wrong << " wrong pixels, first " << firstWrong;
    }

    // A MaterialX checkerboard of kCheckerCells cells a side in kColour1 and kColour2; null after a
    // gtest failure.
    NodePtr mtlxChecker()
    {
        NodePtr checker = mtlx("checkerboard");
        if (!checker || !setColour(checker, "color1", kColour1) || !setColour(checker, "color2", kColour2)
            || !set(checker, "uvtiling", { (double)kCheckerCells, (double)kCheckerCells })) {
            return NodePtr();
        }

        return checker;
    }

    void expectMtlxChecker(ShaderView::RendererEnum renderer,
                           const std::string& what)
    {
        const NodePtr checker = mtlxChecker();
        ASSERT_TRUE(bool(checker));
        ASSERT_TRUE(view(checker, std::string(), ShaderView::eShapeTile, renderer, kCheckerResolution));
        expectChecker(renderer, what);
    }

    // Expects a region render of the checker's Tile to be the same crop of the full render.
    void expectRegionIsCrop(ShaderView::RendererEnum renderer)
    {
        const NodePtr checker = mtlxChecker();
        ASSERT_TRUE(bool(checker));
        ASSERT_TRUE(view(checker, std::string(), ShaderView::eShapeTile, renderer, kCheckerResolution));
        const RectI region(11, 5, 43, 30);

        HydraRender::Request request;
        RectI pixels;
        std::string error;
        ASSERT_TRUE(viewEffect()->prepareRequest(1., ViewIdx(0), 0, region, false, &request, &pixels, &error)) << error;
        EXPECT_EQ(region, pixels);
        EXPECT_EQ(region.width(), request.width);
        EXPECT_EQ(region.height(), request.height);

        ViewRender full;
        ASSERT_TRUE(render(RectI(0, 0, kCheckerResolution, kCheckerResolution), &full));
        ViewRender part;
        ASSERT_TRUE(render(region, &part));
        int wrong = 0;
        for (int y = region.y1; y < region.y2; ++y) {
            for (int x = region.x1; x < region.x2; ++x) {
                const float* whole = &full.rgba.pixels[((std::size_t)y * kCheckerResolution + (std::size_t)x) * 4];
                const float* cropped = &part.rgba.pixels[((std::size_t)(y - region.y1) * (std::size_t)region.width() + (std::size_t)(x - region.x1)) * 4];
                for (int c = 0; c < 4; ++c) {
                    if (std::fabs(whole[c] - cropped[c]) > 1e-6f) {
                        ++wrong;
                        break;
                    }
                }
            }
        }
        EXPECT_EQ(0, wrong) << wrong << " pixels of the region differ from the full render's";
    }

    // Expects an abort of a lit view that would render for minutes to return within kAbortBudgetMs.
    void expectAbortReturnsPromptly(ShaderView::RendererEnum renderer,
                                    int resolution,
                                    int samples)
    {
        const NodePtr surface = mtlx("open_pbr_surface");
        ASSERT_TRUE(bool(surface));
        ASSERT_TRUE(view(surface, std::string(), ShaderView::eShapeSphere, renderer, resolution));
        ASSERT_TRUE(setViewKnob(kShaderViewParamSamples, samples));
        HydraRender::Request request;
        RectI pixels;
        std::string error;
        ASSERT_TRUE(viewEffect()->prepareRequest(1., ViewIdx(0), 0, RectI(0, 0, resolution, resolution), false, &request, &pixels, &error)) << error;

        const Clock::time_point start = Clock::now();
        Clock::time_point abortedAt;
        bool abortSeen = false;
        request.aborted = [&]() {
            if (!abortSeen && (Clock::now() - start > std::chrono::milliseconds(500))) {
                abortSeen = true;
                abortedAt = Clock::now();
            }

            return abortSeen;
        };
        HydraRender::Result result;
        const bool rendered = HydraRender::render(request, &result, &error);
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - abortedAt).count();
        HydraRender::release(request.owner);
        EXPECT_FALSE(rendered);
        ASSERT_TRUE(abortSeen) << "the render ended before it was aborted: " << error;
        EXPECT_LT(ms, kAbortBudgetMs) << error;
        EXPECT_NE(std::string::npos, error.find("cancelled")) << error;
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
    NodePtr _view;
};
} // namespace

TEST_F(ShaderViewTest, IsAHiddenImageNodeOutsideTheProject)
{
    ASSERT_TRUE(bool(_view));
    ASSERT_TRUE(viewEffect() != nullptr);
    const Plugin* plugin = appPTR->getPluginBinary(QString::fromUtf8(PLUGINID_NATRON_SHADERVIEW), -1, -1, false);
    ASSERT_TRUE(plugin != nullptr);
    EXPECT_TRUE(plugin->getIsForInternalUseOnly());
    const NodesList nodes = getApp()->getProject()->getNodes();
    EXPECT_TRUE(std::find(nodes.begin(), nodes.end(), _view) == nodes.end());
}

TEST_F(ShaderViewTest, OutputsASquareAtResolution)
{
    const NodePtr checker = mtlxChecker();
    ASSERT_TRUE(bool(checker));
    ASSERT_TRUE(view(checker, std::string(), ShaderView::eShapeSphere, ShaderView::eRendererStorm, 96));
    RectD rod;
    ASSERT_EQ(eStatusOK, viewEffect()->getRegionOfDefinition(0, 1., RenderScale(), ViewIdx(0), &rod));
    EXPECT_EQ(RectD(0., 0., 96., 96.), rod);
}

TEST_F(ShaderViewTest, AStormCheckerShowsItsExactPixels)
{
    if (!rendererOrSkip(ShaderView::eRendererStorm)) {
        return;
    }
    expectMtlxChecker(ShaderView::eRendererStorm, "MaterialX in Storm");
}

TEST_F(ShaderViewTest, ACyclesCheckerShowsItsExactPixels)
{
    if (!rendererOrSkip(ShaderView::eRendererCycles)) {
        return;
    }
    expectMtlxChecker(ShaderView::eRendererCycles, "MaterialX in Cycles");
}

TEST_F(ShaderViewTest, AMoonRayCheckerShowsItsExactPixelsInTwoPasses)
{
    if (!rendererOrSkip(ShaderView::eRendererMoonRay)) {
        return;
    }
    expectMtlxChecker(ShaderView::eRendererMoonRay, "MaterialX in MoonRay");
}

TEST_F(ShaderViewTest, ANativeCyclesCheckerShowsItsExactPixels)
{
    if (!rendererOrSkip(ShaderView::eRendererCycles)) {
        return;
    }
    const NodePtr checker = shader("cycles_checker_texture");
    const NodePtr coordinates = shader("cycles_texture_coordinate");
    ASSERT_TRUE(checker && coordinates);
    ASSERT_TRUE(setColour(checker, "color1", kColour1) && setColour(checker, "color2", kColour2) && set(checker, "scale", { (double)kCheckerCells }));
    ASSERT_TRUE(connect(coordinates, "UV", checker, "vector"));
    // The Renderer menu is for MaterialX: a native node is drawn by its own renderer.
    ASSERT_TRUE(view(checker, "color", ShaderView::eShapeTile, ShaderView::eRendererStorm, kCheckerResolution));
    expectChecker(ShaderView::eRendererCycles, "the Cycles checker");
}

TEST_F(ShaderViewTest, TheHashFollowsWhatTheViewedOutputReads)
{
    const NodePtr colour = mtlx("constant", "color3");
    const NodePtr checker = mtlx("checkerboard");
    const NodePtr unrelated = mtlx("constant", "color3");
    const NodePtr surface = mtlx("open_pbr_surface");
    ASSERT_TRUE(colour && checker && unrelated && surface && _output);
    ASSERT_TRUE(connect(colour, std::string(), checker, "color1"));
    ASSERT_TRUE(connect(unrelated, std::string(), surface, "base_color"));
    ASSERT_TRUE(connectShaderPort(surface, _output, "mtlx_surface"));
    ASSERT_TRUE(view(checker, std::string(), ShaderView::eShapeTile, ShaderView::eRendererStorm, kCheckerResolution));

    const U64 before = _view->getHashValue();
    ASSERT_TRUE(set(unrelated, "value", { 0.3, 0.6, 0.9 }));
    EXPECT_EQ(before, _view->getHashValue()) << "an edit of a node the viewed output does not read moved the hash";

    ASSERT_TRUE(set(colour, "value", { 0.9, 0.1, 0.4 }));
    const U64 edited = _view->getHashValue();
    EXPECT_NE(before, edited) << "an edit of a node the viewed output reads left the hash";

    ASSERT_TRUE(set(checker, "uvtiling", { 3., 5. }));
    EXPECT_NE(edited, _view->getHashValue()) << "an edit of the viewed node left the hash";

    const U64 beforeSetting = _view->getHashValue();
    ASSERT_TRUE(setViewKnob(kShaderViewParamResolution, kCheckerResolution * 2));
    EXPECT_NE(beforeSetting, _view->getHashValue()) << "an edit of Resolution left the hash";
}

TEST_F(ShaderViewTest, AStormRegionRenderIsTheCropOfTheFullRender)
{
    if (!rendererOrSkip(ShaderView::eRendererStorm)) {
        return;
    }
    expectRegionIsCrop(ShaderView::eRendererStorm);
}

TEST_F(ShaderViewTest, ACyclesRegionRenderIsTheCropOfTheFullRender)
{
    if (!rendererOrSkip(ShaderView::eRendererCycles)) {
        return;
    }
    expectRegionIsCrop(ShaderView::eRendererCycles);
}

TEST_F(ShaderViewTest, AStormAbortReturnsPromptly)
{
    if (!rendererOrSkip(ShaderView::eRendererStorm)) {
        return;
    }
    // Storm cancels between passes: a small frame keeps each pass well inside the budget.
    expectAbortReturnsPromptly(ShaderView::eRendererStorm, 64, 20000);
}

TEST_F(ShaderViewTest, ACyclesAbortReturnsPromptly)
{
    if (!rendererOrSkip(ShaderView::eRendererCycles)) {
        return;
    }
    expectAbortReturnsPromptly(ShaderView::eRendererCycles, 256, 1000000);
    EXPECT_TRUE(HydraRender::waitForReapedEngines(30000));
}
