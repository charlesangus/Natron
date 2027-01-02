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

#include "Global/Macros.h"

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QString>

#include "BaseTest.h"
#include "ContextTestEffects.h"
#include "CountingTestEffect.h"
#include "NativeParity.h"
#include "RenderBothWays.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Color/ODTOpenDRT.h"
#include "Engine/Nodes/Color/OpenDRT.h"
#include "Engine/Nodes/Color/ViewerProcessInput.h"
#include "Engine/OpenGLViewerI.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderContext.h"
#include "Engine/RenderStats.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/UpdateViewerParams.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"
#include "Engine/ViewerProcess.h"

NATRON_NAMESPACE_USING

namespace {

const double kTime = 1.;
const int kFrameSize = 64;

// The viewer widget as the render thread sees it: the whole frame at 100%, in tiles of the size the viewer cache
// was set up for.
class OpenDrtFakeViewerUi
    : public OpenGLViewerI {
public:
    bool isViewerUIVisible() const OVERRIDE { return false; }
    double getZoomFactor() const OVERRIDE { return 1.; }
    void fitImageToFormat() OVERRIDE { }
    bool isClippingImageToFormat() const OVERRIDE { return true; }

    RectI getImageRectangleDisplayed(const RectI& pixelRod,
                                     const double /*par*/,
                                     unsigned int /*mipmapLevel*/) OVERRIDE
    {
        return pixelRod;
    }

    RectI getImageRectangleDisplayedRoundedToTileSize(int /*texIndex*/,
                                                      const RectD& rod,
                                                      const double par,
                                                      unsigned int mipmapLevel,
                                                      std::vector<RectI>* tiles,
                                                      std::vector<RectI>* tilesRounded,
                                                      int* tileSize,
                                                      RectI* roiNotRounded) OVERRIDE
    {
        RectI roi = rod.toPixelEnclosing(mipmapLevel, par);
        roi.clip(RectI(0, 0, kFrameSize >> mipmapLevel, kFrameSize >> mipmapLevel));
        // The viewer cache is tiled at the settings' tile size, so every texture tile must be too.
        const int tile = 1 << appPTR->getCurrentSettings()->getViewerTilesPowerOf2();
        if (tileSize) {
            *tileSize = tile;
        }
        if (roiNotRounded) {
            *roiNotRounded = roi;
        }
        if (roi.isNull()) {
            return roi;
        }
        const RectI rounded((roi.x1 / tile) * tile, (roi.y1 / tile) * tile,
                            ((roi.x2 + tile - 1) / tile) * tile, ((roi.y2 + tile - 1) / tile) * tile);
        for (int y = rounded.y1; y < rounded.y2; y += tile) {
            for (int x = rounded.x1; x < rounded.x2; x += tile) {
                const RectI t(x, y, x + tile, y + tile);
                if (tilesRounded) {
                    tilesRounded->push_back(t);
                }
                if (tiles) {
                    tiles->push_back(t.intersect(roi));
                }
            }
        }

        return rounded;
    }

    RectI getExactImageRectangleDisplayed(int /*texIndex*/,
                                          const RectD& rod,
                                          const double par,
                                          unsigned int mipmapLevel) OVERRIDE
    {
        RectI roi = rod.toPixelEnclosing(mipmapLevel, par);
        roi.clip(RectI(0, 0, kFrameSize >> mipmapLevel, kFrameSize >> mipmapLevel));

        return roi;
    }

    ImageBitDepthEnum getBitDepth() const OVERRIDE { return appPTR->getCurrentSettings()->getViewersBitDepth(); }
    bool isUserRegionOfInterestEnabled() const OVERRIDE { return false; }
    RectD getUserRegionOfInterest() const OVERRIDE { return RectD(); }
    void clearPartialUpdateTextures() OVERRIDE { }

    void transferBufferFromRAMtoGPU(const unsigned char* /*ramBuffer*/,
                                    size_t /*bytesCount*/,
                                    const RectI& /*roiRoundedToTileSize*/,
                                    const RectI& /*roi*/,
                                    const TextureRect& /*tileRect*/,
                                    int /*textureIndex*/,
                                    bool /*isPartialRect*/,
                                    bool /*isFirstTile*/,
                                    TexturePtr* /*texture*/) OVERRIDE
    {
    }

    void endTransferBufferFromRAMToGPU(int /*textureIndex*/,
                                       const TexturePtr& /*texture*/,
                                       const ImagePtr& /*image*/,
                                       int /*time*/,
                                       const RectD& /*rod*/,
                                       double /*par*/,
                                       ImageBitDepthEnum /*depth*/,
                                       unsigned int /*mipmapLevel*/,
                                       double /*gain*/,
                                       double /*gamma*/,
                                       double /*offset*/,
                                       bool /*recenterViewer*/,
                                       const Point& /*viewportCenter*/,
                                       bool /*isPartialRect*/) OVERRIDE
    {
    }

    void disconnectInputTexture(int /*textureIndex*/, bool /*clearRoD*/) OVERRIDE { }
    void updateColorPicker(int /*textureIndex*/, int /*x*/, int /*y*/) OVERRIDE { }

    void getTextureColorAt(int /*x*/, int /*y*/, double* r, double* g, double* b, double* a) OVERRIDE
    {
        *r = *g = *b = *a = 0.;
    }

    void makeOpenGLcontextCurrent() OVERRIDE { }
    void removeGUI() OVERRIDE { }
    ViewIdx getCurrentView() const OVERRIDE { return ViewIdx(0); }
    int getCurrentlyDisplayedTime() const OVERRIDE { return (int)kTime; }

    void getViewerFrameRange(int* first, int* last) const OVERRIDE
    {
        *first = 1;
        *last = 1;
    }

    ViewerCompositingOperatorEnum getCompositingOperator() const OVERRIDE { return eViewerCompositingOperatorNone; }
    void setCompositingOperator(ViewerCompositingOperatorEnum /*op*/) OVERRIDE { }
    TimeLinePtr getTimeline() const OVERRIDE { return timeline; }
    void saveOpenGLContext() OVERRIDE { }
    void restoreOpenGLContext() OVERRIDE { }
    void clearLastRenderedImage() OVERRIDE { }
    void redrawNow() OVERRIDE { }
    void toWidgetCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE { }
    void toCanonicalCoordinates(double* /*x*/, double* /*y*/) const OVERRIDE { }
    int getWidgetFontHeight() const OVERRIDE { return 10; }
    int getStringWidthForCurrentFont(const std::string& string) const OVERRIDE { return (int)string.size() * 6; }
    void swapOpenGLBuffers() OVERRIDE { }
    void redraw() OVERRIDE { }

    void getViewportSize(double& width, double& height) const OVERRIDE
    {
        width = kFrameSize;
        height = kFrameSize;
    }

    void getPixelScale(double& xScale, double& yScale) const OVERRIDE
    {
        xScale = 1.;
        yScale = 1.;
    }

    double getScreenPixelRatio() const OVERRIDE { return 1.; }

    void getBackgroundColour(double& r, double& g, double& b) const OVERRIDE
    {
        r = g = b = 0.;
    }

    RectD getViewportRect() const OVERRIDE { return RectD(0, 0, kFrameSize, kFrameSize); }

    void getCursorPosition(double& x, double& y) const OVERRIDE
    {
        x = 0.;
        y = 0.;
    }

    TimeLinePtr timeline;
};

NodePtr
childWithPlugin(const NodePtr& group,
                const char* pluginID)
{
    const NodeGroupPtr inside = group ? std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance()) : NodeGroupPtr();
    if (!inside) {
        return NodePtr();
    }
    const NodesList nodes = inside->getNodes();
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if ((*it)->getPluginID() == pluginID) {
            return *it;
        }
    }

    return NodePtr();
}

} // namespace

class ODTOpenDRTViewerProcessTest
    : public BaseTest {
protected:
    ODTOpenDRTViewerProcessTest()
        : _viewer(0)
    {
    }

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        ContextTestRegistry::reset();
    }

    virtual void TearDown() OVERRIDE
    {
        if (_viewer) {
            _viewerNode->quitAnyProcessing_blocking(false);
            _viewer->invalidateUiContext();
        }
        _viewer = 0;
        _viewerNode.reset();
        appPTR->clearAllCaches();
        getApp()->getProject()->reset(false, true);
        ContextTestRegistry::reset();
        BaseTest::TearDown();
    }

    // A Viewer Process group holding ViewerProcessInput -> ODT OpenDRT -> Output.
    NodePtr createOpenDrtProcess(NodePtr* odt)
    {
        const NodePtr group = ViewerProcess::createGroup(getApp(), NodeCollectionPtr());
        const NodeGroupPtr inside = group ? std::dynamic_pointer_cast<NodeGroup>(group->getEffectInstance()) : NodeGroupPtr();
        const NodePtr input = childWithPlugin(group, PLUGINID_NATRON_VIEWERPROCESSINPUT);
        const NodePtr output = childWithPlugin(group, PLUGINID_NATRON_OUTPUT);
        if (!inside || !input || !output) {
            ADD_FAILURE() << "the new Viewer Process lacks its input or output";

            return NodePtr();
        }
        CreateNodeArgs args(PLUGINID_NATRON_ODTOPENDRT, inside);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
        args.setProperty<int>(kCreateNodeArgsPropPluginVersion, PLUGIN_MAJOR_NATRON_ODTOPENDRT, 0);
        *odt = getApp()->createNode(args);
        if (!*odt) {
            ADD_FAILURE() << "ODT OpenDRT could not be created in the group";

            return NodePtr();
        }
        EXPECT_TRUE((*odt)->connectInput(input, 0));
        EXPECT_TRUE(output->replaceInput(*odt, 0));
        ViewerProcess::refreshAll(getApp());

        return group;
    }

    // A viewer with a UI context, showing source on input A.
    bool createViewer(const NodePtr& source)
    {
        CreateNodeArgs viewerArgs(PLUGINID_NATRON_VIEWER, getApp()->getProject());
        viewerArgs.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        _viewerNode = getApp()->createNode(viewerArgs);
        _viewer = _viewerNode ? _viewerNode->isEffectViewer() : 0;
        if (!_viewer) {
            return false;
        }
        _ui.timeline = getApp()->getTimeLine();
        _viewer->setUiContext(&_ui);
        connectNodes(source, _viewerNode, 0, true);

        return true;
    }

    bool renderArgs(ViewerArgs* args)
    {
        const U64 viewerHash = _viewer->getHash();
        const ViewerInstance::ViewerRenderRetCode ret = _viewer->getRenderViewerArgsAndCheckCache_public(
            (SequenceTime)kTime, false, ViewIdx(0), 0, viewerHash, true, NodePtr(), RenderStatsPtr(), args);
        EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, ret);

        return (ret != ViewerInstance::eViewerRenderRetCodeFail) && bool(args->params);
    }

    // What the viewer shows of source through its Viewer Process at each pixel of `pixels`, in red.
    // The host fills its output with the red of its input's pixel at the render window's origin, so
    // each pixel is rendered on its own.
    bool renderThroughTheProcess(const NodePtr& source,
                                 const std::vector<std::pair<int, int>>& pixels,
                                 std::vector<float>* reds)
    {
        EffectInstancePtr root;
        RenderContextPtr context;
        if (!_viewer->getViewerProcessRender(source->getEffectInstance(), &root, &context) || !root || !context) {
            ADD_FAILURE() << "the viewer has no Viewer Process render";

            return false;
        }
        if (!_host) {
            _host = createNode(QString::fromUtf8(kTestPluginIDViewerProcessHost));
            if (!_host) {
                ADD_FAILURE() << "no Viewer Process host";

                return false;
            }
            dynamic_cast<KnobString*>(_host->getKnobByName("source").get())->setValue(source->getFullyQualifiedName());
            dynamic_cast<KnobDouble*>(_host->getKnobByName("gain").get())->setValue(1.);
        }
        EXPECT_TRUE(_host->replaceInput(root->getNode(), 0));
        reds->clear();
        for (const std::pair<int, int>& pixel : pixels) {
            const RectI window(pixel.first, pixel.second, pixel.first + 1, pixel.second + 1);
            std::vector<RenderedPlane> planes;
            std::string error;
            if (!renderNodePlanesScheduled(_host, kTime, ViewIdx(0), 0, window, true, &planes, &error)) {
                ADD_FAILURE() << error;

                return false;
            }
            if (planes.empty() || planes.front().pixels.empty()) {
                ADD_FAILURE() << "no pixel rendered at " << pixel.first << "," << pixel.second;

                return false;
            }
            reds->push_back(planes.front().pixels.front());
        }

        return true;
    }

    // Pixels inside both the source's window and the host's region of definition.
    static std::vector<std::pair<int, int>> samplePixels(const RectI& window)
    {
        std::vector<std::pair<int, int>> pixels;
        for (int y = window.y1; y < std::min(window.y2, kCountingTestSize); y += 4) {
            for (int x = window.x1; x < std::min(window.x2, kCountingTestSize); x += 4) {
                pixels.push_back(std::make_pair(x, y));
            }
        }

        return pixels;
    }

    static void expectTheCore(const OpenDRT::Settings& s,
                              const std::vector<std::pair<int, int>>& pixels,
                              const std::vector<float>& reds)
    {
        ASSERT_EQ(pixels.size(), reds.size());
        const OpenDRT::Baked baked = OpenDRT::bake(s);
        for (std::size_t i = 0; i < pixels.size(); ++i) {
            const int x = pixels[i].first;
            const int y = pixels[i].second;
            float want[3] = { paritySourceColorValue(0, x, y, kTime), paritySourceColorValue(1, x, y, kTime), paritySourceColorValue(2, x, y, kTime) };
            OpenDRT::render(baked, want, x, y);
            EXPECT_TRUE(ParityTolerance::arithmetic().accepts(want[0], reds[i])) << "at " << x << "," << y << ": want " << want[0] << ", got " << reds[i];
        }
    }

    NodePtr _viewerNode;
    ViewerInstance* _viewer;
    NodePtr _host;
    OpenDrtFakeViewerUi _ui;
};

// Selected as the viewer's Viewer Process with Display Encoded on, the node is the whole display transform: the
// viewer adds no display conversion of its own, shows the core's output, and re-renders when a control changes.
TEST_F(ODTOpenDRTViewerProcessTest, DisplayEncodedProcessShowsTheCore)
{
    NodePtr odt;
    const NodePtr group = createOpenDrtProcess(&odt);
    ASSERT_TRUE(group && odt);
    const NodePtr source = createNodeAtMajor(getApp(), kTestPluginIDParitySource, -1);
    ASSERT_TRUE(bool(source));
    ASSERT_TRUE(createViewer(source));
    _viewer->setViewerProcessChoice(group->getFullyQualifiedName());
    _viewer->setViewerProcessDisplayEncoded(true);

    const ViewerProcess::Resolved resolved = ViewerProcess::resolve(_viewer);
    ASSERT_TRUE(resolved.active());
    EXPECT_TRUE(resolved.displayEncoded);
    EXPECT_EQ(group->getFullyQualifiedName(), resolved.name);
    EXPECT_TRUE(_viewer->isViewerProcessApplied(0));

    ViewerArgs before;
    ASSERT_TRUE(renderArgs(&before));
    EXPECT_TRUE(bool(before.processContext));
    EXPECT_EQ(ProjectColorManagement::getNoOpDisplayProcessor(), before.params->displayProcessor);

    const std::vector<std::pair<int, int>> pixels = samplePixels(paritySourceWindow(source, kTime, 0));
    ASSERT_FALSE(pixels.empty());
    std::vector<float> reds;
    ASSERT_TRUE(renderThroughTheProcess(source, pixels, &reds));
    OpenDRT::Settings s;
    expectTheCore(s, pixels, reds);

    ODTOpenDRT* effect = dynamic_cast<ODTOpenDRT*>(odt->getEffectInstance().get());
    ASSERT_TRUE(effect != NULL);
    const U64 odtHash = effect->getHash();
    const U64 viewerHash = _viewer->getHash();
    s.contrast = 1.6f;
    ASSERT_TRUE(setKnobValues(odt, "contrast", std::vector<double>(1, 1.6)));
    EXPECT_NE(odtHash, effect->getHash());
    EXPECT_NE(viewerHash, _viewer->getHash()) << "the viewer would show its cached frame";

    ViewerArgs after;
    ASSERT_TRUE(renderArgs(&after));
    EXPECT_NE(before.activeInputHash, after.activeInputHash) << "the viewer would show its cached frame";
    // A second edit, once the viewer has hashed the first, must move the viewer's hash again.
    const U64 editedViewerHash = _viewer->getHash();
    ASSERT_TRUE(setKnobValues(odt, "contrast", std::vector<double>(1, 1.4)));
    EXPECT_NE(editedViewerHash, _viewer->getHash()) << "the viewer would show its cached frame";
    ASSERT_TRUE(setKnobValues(odt, "contrast", std::vector<double>(1, 1.6)));
    EXPECT_EQ(ProjectColorManagement::getNoOpDisplayProcessor(), after.params->displayProcessor);

    std::vector<float> changed;
    ASSERT_TRUE(renderThroughTheProcess(source, pixels, &changed));
    EXPECT_NE(reds, changed);
    expectTheCore(s, pixels, changed);
}
