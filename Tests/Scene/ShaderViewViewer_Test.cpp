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
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <list>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include <gtest/gtest.h>

#include "BaseTest.h"
#include "RenderBothWays.h"
#include "Scene/ShaderBuilderTestUtils.h"
#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"
#include "Engine/Nodes/Network/Kernel/KernelGroup.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/Shaders/MtlxManifest.h"
#include "Engine/Nodes/Scene/Shaders/MtlxShaderNode.h"
#include "Engine/Nodes/Scene/Shaders/ShaderView.h"
#include "Engine/Nodes/Scene/Shaders/ShaderViewAuthoring.h"
#include "Engine/Nodes/Scene/Shaders/ShaderViewScene.h"
#include "Engine/Nodes/Scene/USDMaterialBuilder.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_USING

namespace {
const int kResolution = 16;
const float kConstant[3] = { 0.2f, 0.5f, 0.8f };
// A half float rounds to 11 significant bits.
const float kHalfRelative = 1.f / 1024.f;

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

ShaderViewRender*
shaderViewOf(const NodePtr& node)
{
    return node ? dynamic_cast<ShaderViewRender*>(node->getEffectInstance().get()) : nullptr;
}

class ShaderViewViewerTest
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
        if (ShaderViewRender* effect = shaderViewOf(_reference)) {
            effect->setViewedNode(NodePtr(), std::string());
        }
        if (_reference) {
            _reference->destroyNode(true, false);
        }
        _reference.reset();
        if (_viewer) {
            _viewer->destroyNode(true, false);
        }
        _viewer.reset();
        _output.reset();
        _graph.reset();
        _builder.reset();
        getApp()->getProject()->reset(false, true);
        HydraRender::releaseAllCpuEngines();
        SceneQueryPool::instance().releaseIdle();
        LiveTextureStore::instance().clear();
        BaseTest::TearDown();
    }

    // A MaterialX node of the builder set to its variant type, or left at its first for an empty type.
    NodePtr mtlx(const std::string& node,
                 const std::string& type = std::string())
    {
        NodePtr created = createShaderNode(getApp(), mtlxPluginId(std::string(), node), _graph);
        EXPECT_TRUE(bool(created)) << "no MaterialX node " << node;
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

    // Connects upstream's first output to port of downstream, showing the port first.
    static bool connect(const NodePtr& upstream,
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

        return connectShaderPort(upstream, downstream, port);
    }

    static bool setColour(const NodePtr& node,
                          const std::string& attribute,
                          const float* colour)
    {
        NetworkNode* network = shaderEffect(node);
        const KnobIPtr knob = network ? network->getAttributeKnob(attribute) : KnobIPtr();
        KnobDoubleBase* values = dynamic_cast<KnobDoubleBase*>(knob.get());
        if (!values) {
            ADD_FAILURE() << "no number knob for " << attribute;

            return false;
        }
        for (int i = 0; i < 3; ++i) {
            values->setValue(colour[i], ViewSpec::all(), i);
        }

        return true;
    }

    // The builder's Viewer showing node on its input 0; null after a gtest failure.
    ViewerInstance* viewNode(const NodePtr& node)
    {
        const NetworkBuilder* builder = dynamic_cast<const NetworkBuilder*>(_graph.get());
        _viewer = builder ? builder->getGraphViewer() : NodePtr();
        EXPECT_TRUE(bool(_viewer)) << "a material builder has no Viewer";
        ViewerInstance* viewer = _viewer ? _viewer->isEffectViewer() : nullptr;
        if (!viewer || !node) {
            return nullptr;
        }
        _viewer->disconnectInput(0);
        EXPECT_EQ(Node::eCanConnectInput_ok, _viewer->canConnectInput(node, 0));
        if (!_viewer->connectInput(node, 0)) {
            ADD_FAILURE() << "the Viewer did not connect to " << node->getPluginID();

            return nullptr;
        }

        return viewer;
    }

    static bool setViewKnob(const NodePtr& view,
                            const char* name,
                            int value)
    {
        const KnobIPtr knob = view ? view->getKnobByName(name) : KnobIPtr();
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

    static bool tileInStorm(const NodePtr& view)
    {
        return setViewKnob(view, kShaderViewParamShape, (int)ShaderView::eShapeTile) && setViewKnob(view, kShaderViewParamRenderer, (int)ShaderView::eRendererStorm)
            && setViewKnob(view, kShaderViewParamResolution, kResolution);
    }

    // The RGBA of view over its whole Tile, rendered off the main thread as renders are; false
    // after a gtest failure.
    static bool render(const NodePtr& view,
                       RenderedPlane* out)
    {
        std::list<ImageLayerDesc> layers;
        layers.push_back(ImageLayerDesc::getRGBAComponents());
        std::vector<RenderedPlane> planes;
        std::string error;
        bool rendered = false;
        const RectI roi(0, 0, kResolution, kResolution);
        appPTR->clearAllCaches();
        std::thread worker([&]() {
            rendered = renderNodePlanesDirect(view, 1., ViewIdx(0), 0, roi, layers, &planes, &error, false);
        });
        worker.join();
        appPTR->clearAllCaches();
        if (!rendered || (planes.size() != 1) || (planes[0].pixels.size() != (std::size_t)kResolution * kResolution * 4)) {
            ADD_FAILURE() << "the view gave no RGBA Tile: " << error;

            return false;
        }
        *out = planes[0];

        return true;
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

    std::string authoredLayer()
    {
        const PXR_NS::UsdStageRefPtr stage = compose();
        std::string text;
        EXPECT_TRUE(stage && stage->ExportToString(&text, false));

        return text;
    }

    NodePtr _builder;
    NodeCollectionPtr _graph;
    NodePtr _output;
    NodePtr _viewer;
    NodePtr _reference;
};
} // namespace

TEST_F(ShaderViewViewerTest, AViewerConnectsToAShaderNodeOfAMaterialBuilder)
{
    const NodePtr constant = mtlx("constant", "color3");
    ASSERT_TRUE(bool(constant));
    ViewerInstance* viewer = viewNode(constant);
    ASSERT_TRUE(viewer != nullptr);

    const NodePtr view = viewer->getShaderViewNode(0);
    ASSERT_TRUE(bool(view)) << "the Viewer made no ShaderView for its shader input";
    ASSERT_TRUE(shaderViewOf(view) != nullptr);
    EXPECT_EQ(constant, shaderViewOf(view)->getViewedNode());
    const NodesList projectNodes = getApp()->getProject()->getNodes();
    EXPECT_TRUE(std::find(projectNodes.begin(), projectNodes.end(), view) == projectNodes.end()) << "the ShaderView is in the project";
    EXPECT_FALSE(view->isPartOfProject());
    EXPECT_EQ(view->getEffectInstance(), viewer->getShaderViewOfInput(0));
    EXPECT_EQ(eDataKindImage, viewer->getActiveInputDataKind());

    _viewer->disconnectInput(0);
    EXPECT_FALSE(viewer->getShaderViewNode(0)) << "the ShaderView outlived its input";
}

TEST_F(ShaderViewViewerTest, AKernelGraphRefusesAViewer)
{
    const NodePtr graph = createShaderNode(getApp(), PLUGINID_NATRON_GEOKERNELGRAPH, getApp()->getProject());
    ASSERT_TRUE(bool(graph));
    const NodeGroupPtr graphCollection = std::dynamic_pointer_cast<NodeGroup>(graph->getEffectInstance());
    ASSERT_TRUE(bool(graphCollection));
    EXPECT_FALSE(createShaderNode(getApp(), PLUGINID_NATRON_VIEWER, graphCollection)) << "a kernel graph took a Viewer";

    const NodePtr group = createShaderNode(getApp(), PLUGINID_KERNEL_GROUP, graphCollection);
    ASSERT_TRUE(bool(group));
    const NodeGroupPtr groupCollection = std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance());
    ASSERT_TRUE(bool(groupCollection));
    EXPECT_FALSE(createShaderNode(getApp(), PLUGINID_NATRON_VIEWER, groupCollection)) << "a kernel Group took a Viewer";
    EXPECT_FALSE(ViewerInstance::getViewedShaderNode(group));
}

TEST_F(ShaderViewViewerTest, TheViewerShowsTheShaderViewsFrame)
{
    if (!glOrSkip()) {
        return;
    }
    const NodePtr constant = mtlx("constant", "color3");
    ASSERT_TRUE(constant && setColour(constant, "value", kConstant));
    ViewerInstance* viewer = viewNode(constant);
    ASSERT_TRUE(viewer != nullptr);
    const NodePtr hidden = viewer->getShaderViewNode(0);
    ASSERT_TRUE(hidden && tileInStorm(hidden));

    const SequenceTime time = (SequenceTime)getApp()->getTimeLine()->currentFrame();
    ViewerArgs args;
    // With no viewer UI the call fails once it needs the UI's settings, after it picks its input.
    viewer->getRenderViewerArgsAndCheckCache_public(time, false, ViewIdx(0), 0, viewer->getHash(), true, NodePtr(), RenderStatsPtr(), &args);
    EXPECT_EQ(hidden->getEffectInstance(), args.activeInputToRender) << "the Viewer renders something other than its ShaderView";

    _reference = ShaderViewRender::create(getApp());
    ASSERT_TRUE(shaderViewOf(_reference) != nullptr);
    shaderViewOf(_reference)->setViewedNode(constant, std::string());
    ASSERT_TRUE(tileInStorm(_reference));

    RenderedPlane shown;
    RenderedPlane expected;
    ASSERT_TRUE(render(hidden, &shown));
    ASSERT_TRUE(render(_reference, &expected));
    ASSERT_EQ(expected.pixels.size(), shown.pixels.size());
    for (std::size_t i = 0; i < shown.pixels.size(); ++i) {
        ASSERT_EQ(expected.pixels[i], shown.pixels[i]) << "pixel component " << i << " differs from a ShaderView of the same node";
    }
    const std::size_t centre = ((std::size_t)(kResolution / 2) * kResolution + kResolution / 2) * 4;
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(kConstant[c], shown.pixels[centre + c], kConstant[c] * kHalfRelative) << "channel " << c;
    }
}

TEST_F(ShaderViewViewerTest, AnEditOfAViewedNodeNoTerminalReadsReRenders)
{
    const NodePtr constant = mtlx("constant", "color3");
    ASSERT_TRUE(constant && _output);
    ViewerInstance* viewer = viewNode(constant);
    ASSERT_TRUE(viewer != nullptr);
    const NodePtr hidden = viewer->getShaderViewNode(0);
    ASSERT_TRUE(bool(hidden));

    std::list<ViewerInstance*> viewers;
    constant->hasViewersConnected(&viewers);
    EXPECT_TRUE(std::find(viewers.begin(), viewers.end(), viewer) != viewers.end()) << "an edit of the viewed node would not re-render the Viewer";

    const U64 viewerBefore = viewer->getHash();
    const U64 viewBefore = hidden->getHashValue();
    ASSERT_TRUE(setColour(constant, "value", kConstant));
    EXPECT_NE(viewBefore, hidden->getHashValue()) << "the edit left the ShaderView's hash";
    EXPECT_NE(viewerBefore, viewer->getHash()) << "the edit left the Viewer's hash, so it shows the cached frame";

    const U64 viewerAfter = viewer->getHash();
    ASSERT_TRUE(setViewKnob(hidden, kShaderViewParamResolution, kResolution));
    EXPECT_NE(viewerAfter, viewer->getHash()) << "an edit of the ShaderView's knobs left the Viewer's hash";
}

TEST_F(ShaderViewViewerTest, AViewerLeavesTheBuildersHashAndLayer)
{
    const NodePtr constant = mtlx("constant", "color3");
    const NodePtr surface = mtlx("open_pbr_surface");
    const NodePtr unread = mtlx("constant", "color3");
    ASSERT_TRUE(constant && surface && unread && _output);
    ASSERT_TRUE(connect(constant, surface, "base_color"));
    ASSERT_TRUE(connectShaderPort(surface, _output, "mtlx_surface"));

    const U64 hashBefore = _builder->getContentHash();
    const std::string layerBefore = authoredLayer();
    ASSERT_FALSE(layerBefore.empty());

    ViewerInstance* viewer = viewNode(unread);
    ASSERT_TRUE(viewer != nullptr);
    EXPECT_EQ(hashBefore, _builder->getContentHash()) << "viewing a node the builder does not read moved its hash";
    EXPECT_EQ(layerBefore, authoredLayer()) << "viewing a node changed what the builder authors";

    _viewer->disconnectInput(0);
    ASSERT_TRUE(_viewer->connectInput(constant, 0));
    EXPECT_EQ(hashBefore, _builder->getContentHash()) << "viewing a node the builder reads moved its hash";
    EXPECT_EQ(layerBefore, authoredLayer());

    _viewer->destroyNode(true, false);
    _viewer.reset();
    EXPECT_EQ(hashBefore, _builder->getContentHash()) << "the builder's hash counts its Viewer";
    EXPECT_EQ(layerBefore, authoredLayer());
}
