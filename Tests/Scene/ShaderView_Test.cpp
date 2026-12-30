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
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>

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
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxCyclesBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxLibrary.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxTranslator.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderGroup.h"
#include "Engine/Nodes/Scene/Shaders/ShaderView.h"
#include "Engine/Nodes/Scene/Shaders/ShaderViewAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderViewScene.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Plugin.h"
#include "Engine/Project.h"
#include "Engine/ViewIdx.h"

#include <pxr/imaging/hio/image.h>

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
// The pixels a side of each tile of the UDIM grid views.
const int kUdimResolution = 16;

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

    // Sets the view's double knob name to value.
    bool setViewDouble(const char* name,
                       double value)
    {
        const KnobIPtr knob = _view ? _view->getKnobByName(name) : KnobIPtr();
        if (KnobDoubleBase* number = dynamic_cast<KnobDoubleBase*>(knob.get())) {
            number->setValue(value);

            return true;
        }
        ADD_FAILURE() << "the view has no double knob " << name;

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
        HydraRender::Request request;
        RectI pixels;
        std::string error;
        if (renderer == ShaderView::eRendererStorm) {
            // A new Storm engine's first pass has llvmpipe compile every shader, which no abort
            // can stop. A cancelled render is usually one an edit replaces, on a warm engine.
            ASSERT_TRUE(setViewKnob(kShaderViewParamSamples, 1));
            HydraRender::Request warmRequest;
            RectI warmPixels;
            ASSERT_TRUE(viewEffect()->prepareRequest(1., ViewIdx(0), 0, RectI(0, 0, resolution, resolution), false, &warmRequest, &warmPixels, &error)) << error;
            HydraRender::Result warm;
            ASSERT_TRUE(HydraRender::render(warmRequest, &warm, &error)) << error;
        }
        ASSERT_TRUE(setViewKnob(kShaderViewParamSamples, samples));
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

    /**
     * @brief Renders layers of the view over roi, one plane each in *planes by layer name; false
     * after a gtest failure. Off the main thread with the caches emptied, as render() does.
     **/
    bool renderPlanes(const RectI& roi,
                      const std::list<ImageLayerDesc>& layers,
                      std::map<std::string, RenderedPlane>* planes)
    {
        std::vector<RenderedPlane> rendered;
        std::string error;
        bool ok = false;
        appPTR->clearAllCaches();
        std::thread worker([&]() {
            ok = renderNodePlanesDirect(_view, 1., ViewIdx(0), 0, roi, layers, &rendered, &error, false /*byPassCache*/);
        });
        worker.join();
        appPTR->clearAllCaches();
        if (!ok) {
            ADD_FAILURE() << "renderRoI failed: " << error;

            return false;
        }
        for (const RenderedPlane& plane : rendered) {
            (*planes)[plane.layer.getLayerID()] = plane;
        }
        for (const ImageLayerDesc& layer : layers) {
            const std::map<std::string, RenderedPlane>::const_iterator found = planes->find(layer.getLayerID());
            const std::size_t expected = (std::size_t)roi.width() * (std::size_t)roi.height() * (std::size_t)layer.getNumComponents();
            if ((found == planes->end()) || (found->second.pixels.size() != expected)) {
                ADD_FAILURE() << "the render gave no " << roi.width() << " x " << roi.height() << " plane " << layer.getLayerID();

                return false;
            }
        }

        return true;
    }

    /**
     * @brief Expects every pixel of plane, four channels a pixel, to be grey at value with alpha 1,
     * to Storm's half-float precision.
     **/
    static void expectGrey(const RenderedPlane& plane,
                           float value,
                           const std::string& what)
    {
        const float tolerance = std::max(kExact, std::fabs(value) * kHalfRelative);
        int wrong = 0;
        std::string firstWrong;
        for (std::size_t i = 0; (i + 3) < plane.pixels.size(); i += 4) {
            const float* pixel = &plane.pixels[i];
            const bool right = (std::fabs(pixel[0] - value) <= tolerance) && (std::fabs(pixel[1] - value) <= tolerance)
                && (std::fabs(pixel[2] - value) <= tolerance) && (std::fabs(pixel[3] - 1.f) <= kExact);
            if (!right) {
                if (wrong == 0) {
                    std::ostringstream s;
                    s << pixel[0] << ", " << pixel[1] << ", " << pixel[2] << ", " << pixel[3] << " for " << value << " grey";
                    firstWrong = s.str();
                }
                ++wrong;
            }
        }
        EXPECT_EQ(0, wrong) << what << ": " << wrong << " wrong pixels, first " << firstWrong;
    }

    // The layers the view produces, by name in order.
    std::vector<std::string> producedLayers() const
    {
        EffectInstance::ComponentsNeededMap comps;
        double passThroughTime = 0.;
        int passThroughView = 0;
        int passThroughInput = -1;
        viewEffect()->getComponentsNeededAndProduced(1., ViewIdx(0), &comps, &passThroughTime, &passThroughView, &passThroughInput);
        std::vector<std::string> ret;
        for (const ImageLayerDesc& layer : comps[-1]) {
            ret.push_back(layer.getLayerID());
        }

        return ret;
    }

    // separate3 of a constant colour of kSeparated, viewed on a Tile; null after a gtest failure.
    NodePtr viewSeparate(ShaderView::RendererEnum renderer)
    {
        const NodePtr colour = mtlx("constant", "color3");
        const NodePtr separate = mtlx("separate3", "color3");
        if (!colour || !separate || !setColour(colour, "value", kSeparated) || !connect(colour, std::string(), separate, "in")
            || !view(separate, std::string(), ShaderView::eShapeTile, renderer, kSeparatedResolution)) {
            return NodePtr();
        }

        return separate;
    }

    // Sets the view's checkbox name to value.
    bool setViewBool(const char* name,
                     bool value)
    {
        const KnobBoolPtr knob = _view ? std::dynamic_pointer_cast<KnobBool>(_view->getKnobByName(name)) : KnobBoolPtr();
        if (!knob) {
            ADD_FAILURE() << "the view has no checkbox " << name;

            return false;
        }
        knob->setValue(value);

        return true;
    }

    // Sets the file knob of attribute of a shader node to path.
    static bool setFile(const NodePtr& node,
                        const std::string& attribute,
                        const std::string& path)
    {
        NetworkNode* network = shaderEffect(node);
        KnobStringBase* knob = dynamic_cast<KnobStringBase*>(network ? network->getAttributeKnob(attribute).get() : nullptr);
        if (!knob) {
            ADD_FAILURE() << (node ? node->getPluginID() : std::string("no node")) << " has no file knob for " << attribute;

            return false;
        }
        knob->setValue(path);

        return true;
    }

    /**
     * @brief Writes a 4 x 4 PNG of the opaque primary colour channel (0 red, 1 green, 2 blue) for
     * each tile of tiles, as pattern with the tile number for <UDIM>, and views it through a
     * Preview texture on the Tile in Storm, which cannot draw a UDIM texture a MaterialX image
     * reads; false after a gtest failure.
     **/
    bool viewUdimFiles(const QTemporaryDir& dir,
                       const std::map<int, int>& tiles)
    {
        const QString pattern = dir.filePath(QString::fromUtf8("tile.<UDIM>.png"));
        for (const std::pair<const int, int>& tile : tiles) {
            std::vector<unsigned char> bytes;
            for (int i = 0; i < 16; ++i) {
                for (int c = 0; c < 4; ++c) {
                    bytes.push_back(((c == tile.second) || (c == 3)) ? 255 : 0);
                }
            }
            PXR_NS::HioImage::StorageSpec spec;
            spec.width = 4;
            spec.height = 4;
            spec.depth = 1;
            spec.format = PXR_NS::HioFormatUNorm8Vec4;
            spec.flipped = false;
            spec.data = bytes.data();
            const std::string path = QString(pattern).replace(QString::fromUtf8("<UDIM>"), QString::number(tile.first)).toStdString();
            const PXR_NS::HioImageSharedPtr image = PXR_NS::HioImage::OpenForWriting(path);
            if (!image || !image->Write(spec)) {
                ADD_FAILURE() << "could not write " << path;

                return false;
            }
        }
        const NodePtr reader = shader("preview_UsdPrimvarReader_float2");
        const NodePtr image = shader("preview_UsdUVTexture");

        return reader && image && setFile(reader, "varname", "st") && connect(reader, "result", image, "st")
            && setFile(image, "file", pattern.toStdString())
            && view(image, "rgb", ShaderView::eShapeTile, ShaderView::eRendererStorm, kUdimResolution);
    }

    // Expects out to hold one message that contains each of needles, and every pixel transparent black.
    static void expectBlackWithMessage(const ViewRender& out,
                                       const std::vector<std::string>& needles,
                                       const std::string& what)
    {
        int lit = 0;
        for (float value : out.rgba.pixels) {
            lit += (value != 0.f) ? 1 : 0;
        }
        EXPECT_EQ(0, lit) << what << ": " << lit << " channels are not black";
        for (const std::string& needle : needles) {
            EXPECT_NE(std::string::npos, out.message.find(needle)) << what << ": the message lacks \"" << needle << "\": " << out.message;
        }
    }

    // A MaterialX node the Cycles backend cannot translate and that has a picture; null when there is none.
    NodePtr unsupportedCyclesNode(std::string* reason)
    {
        const std::shared_ptr<const MtlxBackend> backend = MtlxSceneIndex::makeBackend(kMtlxCyclesRenderer);
        if (!backend) {
            return NodePtr();
        }
        const MtlxLibrary& library = MtlxLibrary::standard();
        const MtlxTranslator translator(*backend, library);
        int tried = 0;
        for (const MaterialX::NodeDefPtr& nodeDef : library.document()->getNodeDefs()) {
            const MtlxSupport support = translator.supports(nodeDef);
            const std::string id = mtlxPluginId(nodeDef->getNamespace(), nodeDef->getNodeString());
            const std::vector<MtlxNodeVariant>* variants = support.supported ? nullptr : findMtlxNodeVariants(id);
            const std::string qualified = nodeDef->getQualifiedName(nodeDef->getName());
            for (std::size_t i = 0; variants && (i < variants->size()) && (tried < 60); ++i) {
                if ((*variants)[i].layout.getShaderId() != qualified) {
                    continue;
                }
                ++tried;
                const NodePtr node = createShaderNode(getApp(), id, _graph);
                KnobChoicePtr typeKnob = node ? std::dynamic_pointer_cast<KnobChoice>(node->getKnobByName(kMtlxShaderNodeParamType)) : KnobChoicePtr();
                if (!typeKnob) {
                    continue;
                }
                typeKnob->setValue((int)i);
                ShaderView::NodeView probe;
                std::vector<std::string> warnings;
                std::string error;
                if (ShaderView::authorNodeView(node, std::string(), ShaderView::eRendererCycles, false, PXR_NS::UsdStageRefPtr(), PXR_NS::SdfPath(), nullptr, ShaderAuthoring::InputTextures(), &probe, &warnings, &error)
                    && (probe.kind != ShaderView::eViewKindNoPicture)) {
                    *reason = support.reason;

                    return node;
                }
                node->destroyNode(true, false);
            }
        }

        return NodePtr();
    }

    static constexpr int kSeparatedResolution = 16;
    static constexpr float kSeparated[3] = { 0.2f, 0.5f, 0.8f };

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

TEST_F(ShaderViewTest, EachOutputIsALayerAndTheFirstIsColor)
{
    ASSERT_TRUE(bool(viewSeparate(ShaderView::eRendererStorm)));
    const std::vector<std::string> expected = { kNatronColorLayerID, "outr", "outg", "outb" };
    EXPECT_EQ(expected, producedLayers());
    EXPECT_EQ(std::string("outr"), viewEffect()->getColourOutput());
}

TEST_F(ShaderViewTest, AnOutputLayerRendersAlone)
{
    if (!rendererOrSkip(ShaderView::eRendererStorm)) {
        return;
    }
    ASSERT_TRUE(bool(viewSeparate(ShaderView::eRendererStorm)));
    const ImageLayerDesc green = ShaderViewRender::outputLayer("outg");
    std::map<std::string, RenderedPlane> planes;
    ASSERT_TRUE(renderPlanes(RectI(0, 0, kSeparatedResolution, kSeparatedResolution), std::list<ImageLayerDesc> { green }, &planes));
    expectGrey(planes[green.getLayerID()], kSeparated[1], "outg");
    EXPECT_LT(0u, viewEffect()->getOutputAuthorCount("outg"));
    EXPECT_EQ(0u, viewEffect()->getOutputAuthorCount("outr")) << "the Color output rendered for a render of outg alone";
    EXPECT_EQ(0u, viewEffect()->getOutputAuthorCount("outb")) << "outb rendered for a render of outg alone";
}

TEST_F(ShaderViewTest, TheColorLayerIsTheFirstOutput)
{
    if (!rendererOrSkip(ShaderView::eRendererStorm)) {
        return;
    }
    ASSERT_TRUE(bool(viewSeparate(ShaderView::eRendererStorm)));
    const ImageLayerDesc red = ShaderViewRender::outputLayer("outr");
    std::map<std::string, RenderedPlane> planes;
    ASSERT_TRUE(renderPlanes(RectI(0, 0, kSeparatedResolution, kSeparatedResolution),
                             std::list<ImageLayerDesc> { ImageLayerDesc::getRGBAComponents(), red }, &planes));
    expectGrey(planes[kNatronColorLayerID], kSeparated[0], "Color");
    expectGrey(planes[red.getLayerID()], kSeparated[0], "outr");
    EXPECT_EQ(0u, viewEffect()->getOutputAuthorCount("outg"));
}

TEST_F(ShaderViewTest, AnOutputNodeHasALayerPerSurfaceEachFromItsRenderer)
{
    const NodePtr bsdf = shader("cycles_principled_bsdf");
    const NodePtr dwa = shader("DwaBaseMaterial");
    ASSERT_TRUE(bsdf && dwa && _output);
    ASSERT_TRUE(connectShaderPort(bsdf, _output, "cycles_surface"));
    ASSERT_TRUE(connectShaderPort(dwa, _output, "moonray_surface"));
    ASSERT_TRUE(view(_output, std::string(), ShaderView::eShapeTile, ShaderView::eRendererStorm, kSeparatedResolution));
    ASSERT_TRUE(setViewKnob(kShaderViewParamSamples, 1));

    const std::vector<std::string> surfaces = { "cycles_surface", "moonray_surface" };
    EXPECT_EQ(surfaces, ShaderViewRender::outputsOf(_output));
    const std::vector<std::string> expected = { kNatronColorLayerID, "cycles_surface", "moonray_surface" };
    EXPECT_EQ(expected, producedLayers());
    EXPECT_EQ(std::string("cycles_surface"), viewEffect()->getColourOutput());

    const RectI frame(0, 0, kSeparatedResolution, kSeparatedResolution);
    const bool cycles = CyclesTestUtils::cyclesOrSkip();
    const bool moonRay = MoonRayShaderTestUtils::moonRayOrSkip();
    HydraRender::Request request;
    RectI pixels;
    std::string error;
    if (cycles) {
        ASSERT_TRUE(viewEffect()->prepareOutputRequest("cycles_surface", 1., ViewIdx(0), 0, frame, false, &request, &pixels, &error)) << error;
        EXPECT_TRUE(CyclesAovs::isCycles(request.renderer)) << request.renderer;
    }
    if (moonRay) {
        HydraRender::Request moonRayRequest;
        ASSERT_TRUE(viewEffect()->prepareOutputRequest("moonray_surface", 1., ViewIdx(0), 0, frame, false, &moonRayRequest, &pixels, &error)) << error;
        EXPECT_TRUE(MoonRayAovs::isMoonRay(moonRayRequest.renderer)) << moonRayRequest.renderer;
        EXPECT_NE(request.owner, moonRayRequest.owner) << "the two surfaces share one renderer's engine";
    }
    if (!cycles || !moonRay) {
        return;
    }
    const std::list<ImageLayerDesc> layers = { ShaderViewRender::outputLayer("cycles_surface"), ShaderViewRender::outputLayer("moonray_surface") };
    std::map<std::string, RenderedPlane> planes;
    ASSERT_TRUE(renderPlanes(frame, layers, &planes));
    for (const ImageLayerDesc& layer : layers) {
        const RenderedPlane& plane = planes[layer.getLayerID()];
        const std::size_t centre = ((std::size_t)(kSeparatedResolution / 2) * kSeparatedResolution + (std::size_t)(kSeparatedResolution / 2)) * 4;
        EXPECT_NEAR(1.f, plane.pixels[centre + 3], kExact) << layer.getLayerID() << " does not cover the Tile";
    }
    EXPECT_LT(0u, viewEffect()->getOutputAuthorCount("cycles_surface"));
    EXPECT_LT(0u, viewEffect()->getOutputAuthorCount("moonray_surface"));
}

TEST_F(ShaderViewTest, UdimAllSizesTheImageToTheGridOfTheTilesRead)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(viewUdimFiles(dir, { { 1001, 0 }, { 1003, 1 }, { 1011, 2 } }));
    EXPECT_TRUE(viewEffect()->getGridTiles().empty());
    RectD rod;
    ASSERT_EQ(eStatusOK, viewEffect()->getRegionOfDefinition(0, 1., RenderScale(), ViewIdx(0), &rod));
    EXPECT_EQ(RectD(0., 0., kUdimResolution, kUdimResolution), rod);

    const U64 single = _view->getHashValue();
    ASSERT_TRUE(setViewBool(kShaderViewParamUdimAll, true));
    EXPECT_EQ((std::vector<int> { 1001, 1003, 1011 }), viewEffect()->getGridTiles());
    ASSERT_EQ(eStatusOK, viewEffect()->getRegionOfDefinition(0, 1., RenderScale(), ViewIdx(0), &rod));
    EXPECT_EQ(RectD(0., 0., 3 * kUdimResolution, 2 * kUdimResolution), rod);
    const U64 all = _view->getHashValue();
    EXPECT_NE(single, all);

    // A tile file added with nothing in the graph changing grows the grid and moves the hash.
    PXR_NS::HioImage::StorageSpec spec;
    const unsigned char texel[4] = { 255, 255, 255, 255 };
    spec.width = 1;
    spec.height = 1;
    spec.depth = 1;
    spec.format = PXR_NS::HioFormatUNorm8Vec4;
    spec.flipped = false;
    spec.data = const_cast<unsigned char*>(texel);
    const PXR_NS::HioImageSharedPtr written = PXR_NS::HioImage::OpenForWriting(dir.filePath(QString::fromUtf8("tile.1024.png")).toStdString());
    ASSERT_TRUE(written && written->Write(spec));
    _view->markHashDirty();
    EXPECT_EQ((std::vector<int> { 1001, 1003, 1011, 1024 }), viewEffect()->getGridTiles());
    EXPECT_NE(all, _view->getHashValue());

    ASSERT_TRUE(setViewKnob(kShaderViewParamShape, (int)ShaderView::eShapeSphere));
    EXPECT_TRUE(viewEffect()->getGridTiles().empty()) << "only the Tile lays out the grid";
    ASSERT_EQ(eStatusOK, viewEffect()->getRegionOfDefinition(0, 1., RenderScale(), ViewIdx(0), &rod));
    EXPECT_EQ(RectD(0., 0., kUdimResolution, kUdimResolution), rod);
}

TEST_F(ShaderViewTest, UdimAllWithNoUdimTextureShows1001)
{
    const NodePtr checker = mtlxChecker();
    ASSERT_TRUE(bool(checker));
    ASSERT_TRUE(view(checker, std::string(), ShaderView::eShapeTile, ShaderView::eRendererStorm, kUdimResolution));
    ASSERT_TRUE(setViewBool(kShaderViewParamUdimAll, true));
    EXPECT_EQ(std::vector<int> { 1001 }, viewEffect()->getGridTiles());
}

TEST_F(ShaderViewTest, AShaderGroupsUdimTilesAreTheTilesOfTheImageInsideIt)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(viewUdimFiles(dir, { { 1001, 0 }, { 1003, 1 } }));
    const NodePtr group = shader(PLUGINID_NATRON_SHADERGROUP);
    ShaderGroup* effect = group ? dynamic_cast<ShaderGroup*>(group->getEffectInstance().get()) : nullptr;
    const NodeCollectionPtr inside = group ? std::dynamic_pointer_cast<NodeCollection>(group->getEffectInstance()) : NodeCollectionPtr();
    ASSERT_TRUE(effect && inside);
    NodePtr output;
    for (const NodePtr& node : inside->getNodes()) {
        if (node->getPluginID() == PLUGINID_NATRON_SHADERGROUPOUTPUT) {
            output = node;
        }
    }
    ASSERT_TRUE(bool(output));
    const KnobStringPtr portName = std::dynamic_pointer_cast<KnobString>(output->getKnobByName(kShaderGroupParamPortName));
    const KnobChoicePtr portType = std::dynamic_pointer_cast<KnobChoice>(output->getKnobByName(kShaderGroupParamType));
    ASSERT_TRUE(portName && portType);
    portName->setValue("out");
    ASSERT_GE(shaderGroupPortTypeIndex("color3"), 0);
    portType->setValue(shaderGroupPortTypeIndex("color3"));
    const NodePtr image = createShaderNode(getApp(), mtlxPluginId(std::string(), "image"), inside);
    ASSERT_TRUE(bool(image));
    NetworkNode* imageEffect = shaderEffect(image);
    const std::vector<MtlxNodeVariant>* variants = imageEffect ? findMtlxNodeVariants(imageEffect->layout().pluginId) : nullptr;
    const KnobChoicePtr imageType = std::dynamic_pointer_cast<KnobChoice>(image->getKnobByName(kMtlxShaderNodeParamType));
    ASSERT_TRUE(variants && imageType);
    for (std::size_t i = 0; i < variants->size(); ++i) {
        if ((*variants)[i].type == "color3") {
            imageType->setValue((int)i);
        }
    }
    ASSERT_TRUE(setFile(image, "file", dir.filePath(QString::fromUtf8("tile.<UDIM>.png")).toStdString()));
    ASSERT_TRUE(connectShaderPort(image, output, kShaderGroupValuePort));
    effect->refreshGroupPorts();

    EXPECT_EQ((std::vector<int> { 1001, 1003 }), ShaderViewRender::udimTilesRead(group));
}

TEST_F(ShaderViewTest, OutsideTheSwatchIsBlackNotItsBorderStretched)
{
    const NodePtr checker = mtlxChecker();
    ASSERT_TRUE(bool(checker));
    ASSERT_TRUE(view(checker, std::string(), ShaderView::eShapeTile, ShaderView::eRendererStorm, kUdimResolution));
    NodeMetadata metadata;
    ASSERT_EQ(eStatusOK, viewEffect()->getPreferredMetadataAt(0., ViewIdx(0), metadata));
    EXPECT_TRUE(metadata.getEdgeMode() == EdgeMode::Black);
}

TEST_F(ShaderViewTest, AStormUdimAllGridShowsEachTileAndLeavesGapsTransparent)
{
    if (!rendererOrSkip(ShaderView::eRendererStorm)) {
        return;
    }
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::map<int, int> tiles = { { 1001, 0 }, { 1003, 1 }, { 1011, 2 } };
    ASSERT_TRUE(viewUdimFiles(dir, tiles));
    const int r = kUdimResolution;
    ViewRender single;
    ASSERT_TRUE(render(RectI(0, 0, r, r), &single));
    EXPECT_TRUE(single.message.empty()) << single.message;

    ASSERT_TRUE(setViewBool(kShaderViewParamUdimAll, true));
    const int width = 3 * r;
    const int height = 2 * r;
    ViewRender grid;
    ASSERT_TRUE(render(RectI(0, 0, width, height), &grid));
    EXPECT_TRUE(grid.message.empty()) << grid.message;
    const auto at = [&](const ViewRender& out, int w, int x, int y) {
        return &out.rgba.pixels[((std::size_t)y * (std::size_t)w + (std::size_t)x) * 4];
    };

    int differing = 0;
    for (int y = 0; y < r; ++y) {
        for (int x = 0; x < r; ++x) {
            for (int c = 0; c < 4; ++c) {
                if (std::fabs(at(grid, width, x, y)[c] - at(single, r, x, y)[c]) > 1e-6f) {
                    ++differing;
                    break;
                }
            }
        }
    }
    EXPECT_EQ(0, differing) << differing << " pixels of 1001 differ from the single-tile view's";

    for (int row = 0; row < 2; ++row) {
        for (int column = 0; column < 3; ++column) {
            const int tile = 1001 + column + 10 * row;
            const std::map<int, int>::const_iterator found = tiles.find(tile);
            int wrong = 0;
            std::string firstWrong;
            for (int y = row * r; y < (row + 1) * r; ++y) {
                for (int x = column * r; x < (column + 1) * r; ++x) {
                    const float* pixel = at(grid, width, x, y);
                    bool right = std::fabs(pixel[3] - ((found == tiles.end()) ? 0.f : 1.f)) <= kExact;
                    for (int c = 0; right && (found != tiles.end()) && (c < 3); ++c) {
                        right = std::fabs(pixel[c] - ((c == found->second) ? 1.f : 0.f)) <= 1e-3f;
                    }
                    if (!right) {
                        if (wrong == 0) {
                            std::ostringstream s;
                            s << "(" << x << ", " << y << ") is " << pixel[0] << ", " << pixel[1] << ", " << pixel[2] << ", " << pixel[3];
                            firstWrong = s.str();
                        }
                        ++wrong;
                    }
                }
            }
            EXPECT_EQ(0, wrong) << "tile " << tile << ((found == tiles.end()) ? " (absent)" : "") << ": " << wrong << " wrong pixels, first " << firstWrong;
        }
    }

    const RectI region(r / 2, r / 4, 2 * r + r / 2, r + r / 2);
    ViewRender part;
    ASSERT_TRUE(render(region, &part));
    int cropWrong = 0;
    for (int y = region.y1; y < region.y2; ++y) {
        for (int x = region.x1; x < region.x2; ++x) {
            for (int c = 0; c < 4; ++c) {
                if (std::fabs(at(grid, width, x, y)[c] - at(part, region.width(), x - region.x1, y - region.y1)[c]) > 1e-6f) {
                    ++cropWrong;
                    break;
                }
            }
        }
    }
    EXPECT_EQ(0, cropWrong) << cropWrong << " pixels of the region differ from the full grid's";
}

TEST_F(ShaderViewTest, AStormPreviewFloat2ReaderShowsItsExactTextureCoordinates)
{
    if (!rendererOrSkip(ShaderView::eRendererStorm)) {
        return;
    }
    const int r = kSeparatedResolution;
    const NodePtr reader = shader("preview_UsdPrimvarReader_float2");
    ASSERT_TRUE(reader && setFile(reader, "varname", "st"));
    ASSERT_TRUE(view(reader, "result", ShaderView::eShapeTile, ShaderView::eRendererStorm, r));
    ViewRender out;
    ASSERT_TRUE(render(RectI(0, 0, r, r), &out));
    EXPECT_TRUE(out.message.empty()) << out.message;
    int wrong = 0;
    std::string firstWrong;
    for (int y = 0; y < r; ++y) {
        for (int x = 0; x < r; ++x) {
            const float* pixel = &out.rgba.pixels[((std::size_t)y * (std::size_t)r + (std::size_t)x) * 4];
            const float expected[3] = { (x + 0.5f) / r, (y + 0.5f) / r, 0.f };
            bool right = std::fabs(pixel[3] - 1.f) <= kExact;
            for (int c = 0; c < 3; ++c) {
                right = right && (std::fabs(pixel[c] - expected[c]) <= std::max(kExact, expected[c] * kHalfRelative));
            }
            if (!right) {
                if (wrong == 0) {
                    std::ostringstream s;
                    s << "(" << x << ", " << y << ") is " << pixel[0] << ", " << pixel[1] << ", " << pixel[2] << ", " << pixel[3] << " for " << expected[0]
                      << ", " << expected[1] << ", 0, 1";
                    firstWrong = s.str();
                }
                ++wrong;
            }
        }
    }
    EXPECT_EQ(0, wrong) << wrong << " wrong pixels, first " << firstWrong;
}

TEST_F(ShaderViewTest, AnOutputWithNoPictureIsBlackWithOneMessageNamingTheNodeAndType)
{
    const NodePtr text = mtlx("constant", "string");
    ASSERT_TRUE(bool(text));
    ASSERT_TRUE(view(text, std::string(), ShaderView::eShapeTile, ShaderView::eRendererStorm, kSeparatedResolution));
    ViewRender out;
    ASSERT_TRUE(render(RectI(0, 0, kSeparatedResolution, kSeparatedResolution), &out));
    expectBlackWithMessage(out, { text->getScriptName_mt_safe(), "string" }, "a string output");
    EXPECT_EQ(std::string::npos, out.message.find('\n')) << out.message;

    if (!glOrSkip()) {
        return;
    }
    const NodePtr checker = mtlxChecker();
    ASSERT_TRUE(bool(checker));
    ASSERT_TRUE(view(checker, std::string(), ShaderView::eShapeTile, ShaderView::eRendererStorm, kCheckerResolution));
    expectChecker(ShaderView::eRendererStorm, "the message clears with its cause");
}

TEST_F(ShaderViewTest, AVolumeOnlyMaterialOnTheOutputNodeIsBlackWithAMessage)
{
    const NodePtr volume = shader("cycles_principled_volume");
    ASSERT_TRUE(volume && _output);
    ASSERT_TRUE(connectShaderPort(volume, _output, "cycles_volume"));
    ASSERT_TRUE(view(_output, std::string(), ShaderView::eShapeTile, ShaderView::eRendererStorm, kSeparatedResolution));
    ViewRender out;
    ASSERT_TRUE(render(RectI(0, 0, kSeparatedResolution, kSeparatedResolution), &out));
    expectBlackWithMessage(out, { "volume" }, "a volume-only material");
    EXPECT_EQ(std::string::npos, out.message.find('\n')) << out.message;

    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    const NodePtr bsdf = shader("cycles_principled_bsdf");
    ASSERT_TRUE(bsdf && connectShaderPort(bsdf, _output, "cycles_surface"));
    ViewRender fixed;
    ASSERT_TRUE(render(RectI(0, 0, kSeparatedResolution, kSeparatedResolution), &fixed));
    EXPECT_TRUE(fixed.message.empty()) << fixed.message;
}

TEST_F(ShaderViewTest, AMaterialXNodeTheRendererCannotTranslateIsRenderedAndNamed)
{
    std::string reason;
    const NodePtr node = unsupportedCyclesNode(&reason);
    if (!node) {
        return;
    }
    ASSERT_TRUE(view(node, std::string(), ShaderView::eShapeTile, ShaderView::eRendererCycles, kSeparatedResolution));
    ViewRender out;
    ASSERT_TRUE(render(RectI(0, 0, kSeparatedResolution, kSeparatedResolution), &out));
    EXPECT_NE(std::string::npos, out.message.find(node->getScriptName_mt_safe())) << out.message;
    EXPECT_NE(std::string::npos, out.message.find(reason)) << "the reason \"" << reason << "\" is not in: " << out.message;
    EXPECT_NE(std::string::npos, out.message.find("Cycles")) << out.message;
    if (!CyclesTestUtils::cyclesOrSkip()) {
        return;
    }
    EXPECT_EQ(std::string::npos, out.message.find("not available")) << "Cycles is swapped out or fails: " << out.message;
    int covered = 0;
    for (std::size_t i = 3; i < out.rgba.pixels.size(); i += 4) {
        covered += (out.rgba.pixels[i] > 0.5f) ? 1 : 0;
    }
    EXPECT_EQ(kSeparatedResolution * kSeparatedResolution, covered) << "Cycles draws its own fallback over the Tile";

    const NodePtr checker = mtlxChecker();
    ASSERT_TRUE(bool(checker));
    ASSERT_TRUE(view(checker, std::string(), ShaderView::eShapeTile, ShaderView::eRendererCycles, kCheckerResolution));
    ViewRender fixed;
    ASSERT_TRUE(render(RectI(0, 0, kCheckerResolution, kCheckerResolution), &fixed));
    EXPECT_TRUE(fixed.message.empty()) << fixed.message;
}

// Swapping the noise that feeds a surface for a new one adds and removes shader prims under the
// view's material, which a Cycles view must pick up as a translatable network, not the fallback.
TEST_F(ShaderViewTest, ACyclesViewOfASurfaceWhoseNoiseIsSwappedIsNotTheFallback)
{
    if (!rendererOrSkip(ShaderView::eRendererCycles)) {
        return;
    }
    const NodePtr noise = mtlx("noise2d");
    const NodePtr surface = mtlx("open_pbr_surface");
    ASSERT_TRUE(noise && surface);
    ASSERT_TRUE(connect(noise, std::string(), surface, "base_weight"));
    ASSERT_TRUE(view(surface, std::string(), ShaderView::eShapeTile, ShaderView::eRendererCycles, kSeparatedResolution));
    ASSERT_TRUE(setViewKnob(kShaderViewParamSamples, 4));

    const RectI full(0, 0, kSeparatedResolution, kSeparatedResolution);
    const auto expectNoFallback = [&](const ViewRender& out, const std::string& what) {
        EXPECT_EQ(std::string::npos, out.message.find("cannot translate")) << what << ": " << out.message;
        int magenta = 0;
        for (std::size_t i = 0; i + 3 < out.rgba.pixels.size(); i += 4) {
            const float r = out.rgba.pixels[i];
            const float g = out.rgba.pixels[i + 1];
            const float b = out.rgba.pixels[i + 2];
            magenta += ((r > 2.f * g + 0.2f) && (b > 2.f * g + 0.2f)) ? 1 : 0;
        }
        EXPECT_EQ(0, magenta) << what << ": " << magenta << " pixels show the magenta fallback";
    };

    ViewRender first;
    ASSERT_TRUE(render(full, &first));
    expectNoFallback(first, "the first noise");

    for (int i = 0; i < 8; ++i) {
        ASSERT_TRUE(set(noise, "amplitude", { 0.2 + 0.1 * i }));
        ViewRender edited;
        ASSERT_TRUE(render(full, &edited));
        expectNoFallback(edited, "an amplitude edit");
    }

    const NodePtr swapped = mtlx("noise2d");
    ASSERT_TRUE(bool(swapped));
    ASSERT_TRUE(connect(swapped, std::string(), surface, "base_weight"));
    ASSERT_TRUE(set(swapped, "amplitude", { 0.4 }));
    ViewRender afterSwap;
    ASSERT_TRUE(render(full, &afterSwap));
    expectNoFallback(afterSwap, "the swapped-in noise");

    ASSERT_TRUE(set(swapped, "amplitude", { 0.5 }));
    ViewRender afterEdit;
    ASSERT_TRUE(render(full, &afterEdit));
    expectNoFallback(afterEdit, "an edit of the swapped-in noise");

    ASSERT_TRUE(connect(noise, std::string(), surface, "base_weight"));
    ViewRender back;
    ASSERT_TRUE(render(full, &back));
    expectNoFallback(back, "the first noise again");
}

TEST_F(ShaderViewTest, AMissingRendererIsBlackWithAMessage)
{
    const struct {
        ShaderView::RendererEnum renderer;
        const char* id;
    } candidates[] = { { ShaderView::eRendererCycles, kRenderDelegateCyclesId }, { ShaderView::eRendererMoonRay, kMoonRayRendererId } };
    for (const auto& candidate : candidates) {
        const std::string unavailable = RenderDelegates::unavailableMessage(candidate.id);
        if (unavailable.empty()) {
            continue;
        }
        const NodePtr checker = mtlxChecker();
        ASSERT_TRUE(bool(checker));
        ASSERT_TRUE(view(checker, std::string(), ShaderView::eShapeTile, candidate.renderer, kCheckerResolution));
        ViewRender out;
        ASSERT_TRUE(render(RectI(0, 0, kCheckerResolution, kCheckerResolution), &out));
        expectBlackWithMessage(out, { unavailable }, candidate.id);
        EXPECT_EQ(std::string::npos, out.message.find('\n')) << out.message;

        if (glOrSkip()) {
            ASSERT_TRUE(setViewKnob(kShaderViewParamRenderer, (int)ShaderView::eRendererStorm));
            expectChecker(ShaderView::eRendererStorm, "the message clears with the renderer changed");
        }

        return;
    }
}

TEST_F(ShaderViewTest, AStormThatCannotStartIsBlackWithAMessage)
{
    pointEGLAtMesa();
    std::string contextError;
    if (!HydraRender::contextDescription(&contextError).empty()) {
        return;
    }
    const NodePtr checker = mtlxChecker();
    ASSERT_TRUE(bool(checker));
    ASSERT_TRUE(view(checker, std::string(), ShaderView::eShapeTile, ShaderView::eRendererStorm, kCheckerResolution));
    ViewRender out;
    ASSERT_TRUE(render(RectI(0, 0, kCheckerResolution, kCheckerResolution), &out));
    expectBlackWithMessage(out, std::vector<std::string>(), "no GL context");
    EXPECT_FALSE(out.message.empty()) << "a render that failed to start leaves no message";
}

TEST_F(ShaderViewTest, AMissingTextureFileNamesTheFileAndClearsWhenItExists)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const std::string path = dir.filePath(QString::fromUtf8("missing.png")).toStdString();
    const NodePtr image = mtlx("image", "color3");
    ASSERT_TRUE(image && setFile(image, "file", path));
    ASSERT_TRUE(view(image, std::string(), ShaderView::eShapeTile, ShaderView::eRendererStorm, kUdimResolution));
    ViewRender out;
    ASSERT_TRUE(render(RectI(0, 0, kUdimResolution, kUdimResolution), &out));
    EXPECT_NE(std::string::npos, out.message.find(path)) << out.message;
    EXPECT_NE(std::string::npos, out.message.find(image->getScriptName_mt_safe())) << out.message;

    if (!glOrSkip()) {
        return;
    }
    EXPECT_EQ(std::string::npos, out.message.find('\n')) << out.message;
    ASSERT_TRUE(viewUdimFiles(dir, { { 1001, 0 } }));
    ASSERT_TRUE(setFile(image, "file", dir.filePath(QString::fromUtf8("tile.1001.png")).toStdString()));
    ASSERT_TRUE(view(image, std::string(), ShaderView::eShapeTile, ShaderView::eRendererStorm, kUdimResolution));
    ViewRender fixed;
    ASSERT_TRUE(render(RectI(0, 0, kUdimResolution, kUdimResolution), &fixed));
    EXPECT_TRUE(fixed.message.empty()) << fixed.message;
}

TEST_F(ShaderViewTest, AMaterialXUdimTextureInStormNamesTheFileAndTheNode)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(viewUdimFiles(dir, { { 1001, 0 } }));
    const std::string pattern = dir.filePath(QString::fromUtf8("tile.<UDIM>.png")).toStdString();
    const NodePtr image = mtlx("image", "color3");
    ASSERT_TRUE(image && setFile(image, "file", pattern));
    ASSERT_TRUE(view(image, std::string(), ShaderView::eShapeTile, ShaderView::eRendererStorm, kUdimResolution));
    ViewRender out;
    ASSERT_TRUE(render(RectI(0, 0, kUdimResolution, kUdimResolution), &out));
    EXPECT_NE(std::string::npos, out.message.find("Storm cannot draw the UDIM texture " + pattern)) << out.message;
    EXPECT_NE(std::string::npos, out.message.find(image->getScriptName_mt_safe())) << out.message;
}

TEST_F(ShaderViewTest, AUdimTileTheTextureLacksIsNamedAndClearsWhenShown)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(viewUdimFiles(dir, { { 1001, 0 } }));
    ASSERT_TRUE(setViewKnob(kShaderViewParamUdimTile, 1002));
    ViewRender out;
    ASSERT_TRUE(render(RectI(0, 0, kUdimResolution, kUdimResolution), &out));
    EXPECT_NE(std::string::npos, out.message.find("1002")) << out.message;
    EXPECT_NE(std::string::npos, out.message.find("tile.<UDIM>.png")) << out.message;

    if (!glOrSkip()) {
        return;
    }
    EXPECT_EQ(std::string::npos, out.message.find('\n')) << out.message;
    ASSERT_TRUE(setViewKnob(kShaderViewParamUdimTile, 1001));
    ViewRender fixed;
    ASSERT_TRUE(render(RectI(0, 0, kUdimResolution, kUdimResolution), &fixed));
    EXPECT_TRUE(fixed.message.empty()) << fixed.message;
}

TEST_F(ShaderViewTest, UdimAllOnACurvedShapeShows1001WithAMessageThatAllAppliesToTheTile)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(viewUdimFiles(dir, { { 1001, 0 }, { 1002, 1 } }));
    ASSERT_TRUE(setViewBool(kShaderViewParamUdimAll, true));
    for (ShaderView::ShapeEnum shape : { ShaderView::eShapeSphere, ShaderView::eShapeShaderBall }) {
        ASSERT_TRUE(setViewKnob(kShaderViewParamShape, (int)shape));
        EXPECT_TRUE(viewEffect()->getGridTiles().empty());
        ViewRender out;
        ASSERT_TRUE(render(RectI(0, 0, kUdimResolution, kUdimResolution), &out));
        EXPECT_NE(std::string::npos, out.message.find("UDIM All applies to the Tile")) << out.message;
        EXPECT_NE(std::string::npos, out.message.find("1001")) << out.message;
        EXPECT_EQ(std::string::npos, out.message.find("no UDIM tile")) << "1001 is shown, which the texture has: " << out.message;
    }

    if (!glOrSkip()) {
        return;
    }
    ASSERT_TRUE(setViewKnob(kShaderViewParamShape, (int)ShaderView::eShapeTile));
    ViewRender fixed;
    ASSERT_TRUE(render(RectI(0, 0, 2 * kUdimResolution, kUdimResolution), &fixed));
    EXPECT_TRUE(fixed.message.empty()) << fixed.message;
}

namespace {
const int kBallResolution = 32;

float
alphaAt(const ViewRender& out,
        int x,
        int y)
{
    return out.rgba.pixels[((std::size_t)y * kBallResolution + (std::size_t)x) * 4 + 3];
}

const int kBallCorners[][2] = { { 0, 0 }, { kBallResolution - 1, 0 }, { 0, kBallResolution - 1 }, { kBallResolution - 1, kBallResolution - 1 } };
} // namespace

TEST_F(ShaderViewTest, AnUnlitShaderBallCoversOnlyItself)
{
    if (!glOrSkip()) {
        return;
    }
    const NodePtr checker = mtlxChecker();
    ASSERT_TRUE(bool(checker));
    ASSERT_TRUE(view(checker, std::string(), ShaderView::eShapeShaderBall, ShaderView::eRendererStorm, kBallResolution));
    ViewRender out;
    ASSERT_TRUE(render(RectI(0, 0, kBallResolution, kBallResolution), &out));
    EXPECT_TRUE(out.message.empty()) << out.message;
    EXPECT_NEAR(1.f, alphaAt(out, kBallResolution / 2, kBallResolution / 2), kExact);
    for (const int* corner : kBallCorners) {
        EXPECT_NEAR(0.f, alphaAt(out, corner[0], corner[1]), kExact) << "corner " << corner[0] << ", " << corner[1];
    }
}

TEST_F(ShaderViewTest, ALitShaderBallStandsOnAGroundInEveryRenderer)
{
    for (ShaderView::RendererEnum renderer : { ShaderView::eRendererStorm, ShaderView::eRendererCycles, ShaderView::eRendererMoonRay }) {
        if (!rendererOrSkip(renderer)) {
            continue;
        }
        const NodePtr surface = mtlx("open_pbr_surface");
        ASSERT_TRUE(bool(surface));
        ASSERT_TRUE(view(surface, std::string(), ShaderView::eShapeShaderBall, renderer, kBallResolution));
        ASSERT_TRUE(setViewKnob(kShaderViewParamSamples, 4));
        ViewRender out;
        ASSERT_TRUE(render(RectI(0, 0, kBallResolution, kBallResolution), &out)) << "renderer " << renderer;
        EXPECT_TRUE(out.message.empty()) << "renderer " << renderer << ": " << out.message;
        EXPECT_GT(alphaAt(out, kBallResolution / 2, kBallResolution / 2), 0.5f) << "renderer " << renderer;
        // The ball alone covers none of the corners; the ground reaches under the camera, not to the horizon.
        int ground = 0;
        int empty = 0;
        for (const int* corner : kBallCorners) {
            const float alpha = alphaAt(out, corner[0], corner[1]);
            ground += (alpha > 0.5f) ? 1 : 0;
            empty += (alpha <= kExact) ? 1 : 0;
        }
        EXPECT_GT(ground, 0) << "renderer " << renderer << ": no corner shows the ground";
        EXPECT_GT(empty, 0) << "renderer " << renderer << ": the ground fills every corner";
    }
}

namespace {
// The mean brightness of the right half of the picture's covered pixels less that of the left half.
float
rightOverLeft(const ViewRender& out)
{
    double sums[2] = { 0., 0. };
    int counts[2] = { 0, 0 };
    for (int y = 0; y < kBallResolution; ++y) {
        for (int x = 0; x < kBallResolution; ++x) {
            const float* pixel = &out.rgba.pixels[((std::size_t)y * kBallResolution + (std::size_t)x) * 4];
            if (pixel[3] <= 0.5f) {
                continue;
            }
            const int half = (x < kBallResolution / 2) ? 0 : 1;
            sums[half] += (pixel[0] + pixel[1] + pixel[2]) / 3.;
            ++counts[half];
        }
    }
    if (!counts[0] || !counts[1]) {
        return 0.f;
    }

    return (float)(sums[1] / counts[1] - sums[0] / counts[0]);
}
} // namespace

TEST_F(ShaderViewTest, TurningTheLightsChangesALitShaderBallInEveryRenderer)
{
    for (ShaderView::RendererEnum renderer : { ShaderView::eRendererStorm, ShaderView::eRendererCycles, ShaderView::eRendererMoonRay }) {
        if (!rendererOrSkip(renderer)) {
            continue;
        }
        const NodePtr surface = mtlx("open_pbr_surface");
        ASSERT_TRUE(bool(surface));
        ASSERT_TRUE(view(surface, std::string(), ShaderView::eShapeShaderBall, renderer, kBallResolution));
        ASSERT_TRUE(setViewKnob(kShaderViewParamSamples, 16));
        float balance[2] = { 0.f, 0.f };
        const double rotations[2] = { 0., 90. };
        for (int i = 0; i < 2; ++i) {
            ASSERT_TRUE(setViewDouble(kShaderViewParamLightRotation, rotations[i]));
            ViewRender out;
            ASSERT_TRUE(render(RectI(0, 0, kBallResolution, kBallResolution), &out)) << "renderer " << renderer << ", rotation " << rotations[i];
            EXPECT_TRUE(out.message.empty()) << "renderer " << renderer << ": " << out.message;
            balance[i] = rightOverLeft(out);
        }
        // A quarter turn of the key light moves the lit side of the ball across the picture.
        EXPECT_GT(std::abs(balance[1] - balance[0]), 0.02f) << "renderer " << renderer << ": balance " << balance[0] << " at 0, " << balance[1] << " at 90";
    }
}
