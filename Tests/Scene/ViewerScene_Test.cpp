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

#include <future>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Filter/Blur.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoPrimitive.h"
#include "Engine/Nodes/Geometry/GeoTransform.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Loop/LoopEnd.h"
#include "Engine/Nodes/Scene/GeoTexturePaint.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneDisplayBinding.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDRead.h"
#include "Engine/Nodes/Scene/USDRender.h"
#include "Engine/Nodes/Scene/USDTexturePaint.h"
#include "Engine/OpenGLViewerI.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/SceneDisplaySource.h"
#include "Engine/ScenePayload.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/UpdateViewerParams.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_USING

namespace {

// Just enough of a viewer widget for the render path to run: a scene never reaches the texture
// calls, so they do nothing.
class SceneFakeViewerUi
    : public OpenGLViewerI {
public:
    bool isViewerUIVisible() const OVERRIDE { return false; }
    double getZoomFactor() const OVERRIDE { return 1.; }
    void fitImageToFormat() OVERRIDE { }
    bool isClippingImageToFormat() const OVERRIDE { return true; }
    RectI getImageRectangleDisplayed(const RectI& pixelRod, const double /*par*/, unsigned int /*mipmapLevel*/) OVERRIDE { return pixelRod; }

    RectI getImageRectangleDisplayedRoundedToTileSize(int /*texIndex*/,
                                                      const RectD& /*rod*/,
                                                      const double /*par*/,
                                                      unsigned int /*mipmapLevel*/,
                                                      std::vector<RectI>* /*tiles*/,
                                                      std::vector<RectI>* /*tilesRounded*/,
                                                      int* /*tileSize*/,
                                                      RectI* /*roiNotRounded*/) OVERRIDE
    {
        return RectI();
    }

    RectI getExactImageRectangleDisplayed(int /*texIndex*/, const RectD& /*rod*/, const double /*par*/, unsigned int /*mipmapLevel*/) OVERRIDE { return RectI(); }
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
    int getCurrentlyDisplayedTime() const OVERRIDE { return (int)getTimeline()->currentFrame(); }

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
        width = 64.;
        height = 64.;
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

    RectD getViewportRect() const OVERRIDE { return RectD(0, 0, 64, 64); }

    void getCursorPosition(double& x, double& y) const OVERRIDE
    {
        x = 0.;
        y = 0.;
    }

    TimeLinePtr timeline;
};

} // namespace

class ViewerSceneTest
    : public BaseTest {
protected:
    ViewerSceneTest()
        : BaseTest()
        , _ui()
        , _viewer(0)
        , _viewerNode()
    {
    }

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        CreateNodeArgs viewerArgs(PLUGINID_NATRON_VIEWER, getApp()->getProject());
        viewerArgs.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        _viewerNode = getApp()->createNode(viewerArgs);
        ASSERT_TRUE(bool(_viewerNode));
        _viewer = _viewerNode->isEffectViewer();
        ASSERT_TRUE(_viewer != NULL);
        _ui.timeline = getApp()->getTimeLine();
        _viewer->setUiContext(&_ui);
    }

    virtual void TearDown() OVERRIDE
    {
        if (_viewer) {
            // The context is cleared with no render of the viewer's left to read it, rather than while one may.
            _viewerNode->quitAnyProcessing_blocking(false);
            _viewer->invalidateUiContext();
        }
        _viewer = 0;
        _viewerNode.reset();
        getApp()->getProject()->reset(false, true);
        SceneQueryPool::instance().releaseIdle();
        BaseTest::TearDown();
    }

    NodePtr createUsdRead(const std::string& path)
    {
        NodePtr reader = createNode(QString::fromUtf8(PLUGINID_NATRON_USDREAD));
        if (reader) {
            KnobFile* file = dynamic_cast<KnobFile*>(reader->getKnobByName(kUSDReadParamFile).get());
            EXPECT_TRUE(file != NULL);
            if (file) {
                file->setValue(path);
            }
        }

        return reader;
    }

    // A GeoPrimitive grid, whose polygons have uv.
    NodePtr createGeoGrid()
    {
        NodePtr grid = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOPRIMITIVE));
        if (grid) {
            KnobChoicePtr type = std::dynamic_pointer_cast<KnobChoice>(grid->getKnobByName(kGeoPrimitiveParamType));
            EXPECT_TRUE(bool(type));
            if (type) {
                type->setValueFromID("grid", 0);
            }
        }

        return grid;
    }

    // The A input through the 2D path as the viewer's current-frame render runs it: arguments on
    // this thread, the render on a thread of its own.
    ViewerInstance::ViewerRenderRetCode renderFrame()
    {
        const SequenceTime time = (SequenceTime)getApp()->getTimeLine()->currentFrame();
        const U64 viewerHash = _viewer->getHash();
        ViewerArgsPtr args[2];
        args[0] = std::make_shared<ViewerArgs>();
        const ViewerInstance::ViewerRenderRetCode prepared = _viewer->getRenderViewerArgsAndCheckCache_public(time, false, ViewIdx(0), 0, viewerHash, true, NodePtr(), RenderStatsPtr(), args[0].get());
        if (prepared != ViewerInstance::eViewerRenderRetCodeRender) {
            return prepared;
        }
        EXPECT_TRUE(args[0]->sceneUpstream);
        ViewerInstance::ViewerRenderRetCode ret = ViewerInstance::eViewerRenderRetCodeFail;
        ViewerInstance* viewer = _viewer;
        std::thread renderThread([&ret, &args, viewer, viewerHash]() {
            try {
                ret = viewer->renderViewer(ViewIdx(0), false, false, viewerHash, true, NodePtr(), true, args,
                                           ViewerCurrentFrameRequestSchedulerStartArgsPtr(), RenderStatsPtr());
            } catch (...) {
                ret = ViewerInstance::eViewerRenderRetCodeFail;
            }
        });
        renderThread.join();
        if (args[0] && args[0]->params) {
            EXPECT_TRUE(args[0]->params->tiles.empty());
        }

        return ret;
    }

    SceneFakeViewerUi _ui;
    ViewerInstance* _viewer;
    NodePtr _viewerNode;
};

TEST_F(ViewerSceneTest, ShowsASceneThroughTheSceneActionAndFlipsBackForAnImage)
{
    // The fixture is a centimetre scene: a project in the same units reads it without a warning.
    KnobDouble* metersPerUnit = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("metersPerUnit").get());
    ASSERT_TRUE(metersPerUnit != NULL);
    metersPerUnit->setValue(0.01);
    NodePtr reader = createUsdRead(NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda");
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(reader && constant);
    ASSERT_EQ(eDataKindScene, reader->getEffectiveOutputDataKind());

    int kindChanges = 0;
    QObject::connect(_viewer, &ViewerInstance::activeInputDataKindChanged, [&kindChanges]() {
        ++kindChanges;
    });

    EXPECT_EQ(eDataKindImage, _viewer->getActiveInputDataKind());
    EXPECT_EQ(Node::eCanConnectInput_ok, _viewerNode->canConnectInput(reader, 0));
    connectNodes(reader, _viewerNode, 0, true);
    EXPECT_FALSE(_viewerNode->isInputDataKindUnacceptable(reader, 0));
    EXPECT_FALSE(_viewerNode->hasPersistentMessage());
    EXPECT_EQ(eDataKindScene, _viewer->getActiveInputDataKind());
    EXPECT_TRUE(_viewer->isWipeDisabledByDataKind());
    EXPECT_GE(kindChanges, 1);

    // The 2D path hands the scene to the scene action and renders no texture, without failing.
    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload scene;
    std::string error;
    EXPECT_TRUE(_viewer->getLastEvaluatedScene(0, &scene, &error)) << error;
    EXPECT_FALSE(scene.isEmpty());
    EXPECT_FALSE(reader->hasPersistentMessage());
    EXPECT_FALSE(_viewerNode->hasPersistentMessage());

    const int changesBeforeImage = kindChanges;
    _viewerNode->disconnectInput(0);
    connectNodes(constant, _viewerNode, 0, true);
    EXPECT_EQ(eDataKindImage, _viewer->getActiveInputDataKind());
    EXPECT_FALSE(_viewer->isWipeDisabledByDataKind());
    EXPECT_GT(kindChanges, changesBeforeImage);
    EXPECT_FALSE(_viewer->getLastEvaluatedScene(0, NULL, NULL));

    // Mixed kinds: A decides what is shown, and wipe is off.
    connectNodes(reader, _viewerNode, 1, true);
    _viewer->setInputA(0);
    _viewer->setInputB(1);
    EXPECT_EQ(eDataKindImage, _viewer->getActiveInputDataKind());
    EXPECT_EQ(eDataKindScene, _viewer->getInputDataKindForTexture(1));
    EXPECT_TRUE(_viewer->isWipeDisabledByDataKind());
}

TEST_F(ViewerSceneTest, AFailingSceneIsReportedWithoutFailingTheViewer)
{
    NodePtr reader = createUsdRead(NATRON_TESTS_FIXTURES_DIR "/no-such-scene.usda");
    ASSERT_TRUE(bool(reader));
    connectNodes(reader, _viewerNode, 0, true);
    ASSERT_EQ(eDataKindScene, _viewer->getActiveInputDataKind());

    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    std::string error;
    EXPECT_FALSE(_viewer->getLastEvaluatedScene(0, NULL, &error));
    EXPECT_FALSE(error.empty());
}

TEST_F(ViewerSceneTest, APausedViewerRendersNoLiveStroke)
{
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr rotoPaint = createNode(QString::fromUtf8(PLUGINID_NATRON_ROTOPAINT));
    ASSERT_TRUE(constant && rotoPaint);
    connectNodes(constant, rotoPaint, 0, true);
    connectNodes(rotoPaint, _viewerNode, 0, true);
    _viewer->setViewerPaused(true, true);

    // The live stroke render, as the viewer's render thread runs it while the pen is down.
    const SequenceTime time = (SequenceTime)getApp()->getTimeLine()->currentFrame();
    const U64 viewerHash = _viewer->getHash();
    ViewerArgsPtr argsA, argsB;
    ViewerInstance::ViewerRenderRetCode ret = ViewerInstance::eViewerRenderRetCodeFail;
    ViewerInstance* viewer = _viewer;
    std::thread renderThread([&]() {
        try {
            ret = viewer->getViewerArgsAndRenderViewer(time, true, ViewIdx(0), viewerHash, rotoPaint, RotoStrokeItemPtr(), RenderStatsPtr(), &argsA, &argsB);
        } catch (...) {
            ret = ViewerInstance::eViewerRenderRetCodeFail;
        }
    });
    renderThread.join();

    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, ret);
    EXPECT_FALSE(argsA && argsA->params);
    EXPECT_FALSE(argsB && argsB->params);
}

namespace {
KnobBoolPtr
view3DKnob(const NodePtr& viewerNode)
{
    return std::dynamic_pointer_cast<KnobBool>(viewerNode->getKnobByName(kViewerParamView3D));
}
} // namespace

TEST_F(ViewerSceneTest, View3DShowsTheSceneOfAnImageNodeWithADisplaySource)
{
    NodePtr reader = createUsdRead(NATRON_TESTS_FIXTURES_DIR "/texture-paint-quad.usda");
    NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    NodePtr dot = createNode(QString::fromUtf8(PLUGINID_NATRON_DOT));
    ASSERT_TRUE(reader && render && constant && dot);
    connectNodes(reader, render, 0, true);
    connectNodes(render, _viewerNode, 0, true);
    KnobBoolPtr view3D = view3DKnob(_viewerNode);
    ASSERT_TRUE(bool(view3D));

    EXPECT_FALSE(view3D->getValue());
    EXPECT_EQ(eDataKindImage, _viewer->getActiveInputDataKind());
    EXPECT_EQ(ViewerInstance::eActiveDisplayImage, _viewer->getActiveInputDisplay());
    EXPECT_TRUE(_viewer->canSwitchTo3D());
    EXPECT_FALSE(_viewer->isWipeDisabledByDataKind());

    int kindChanges = 0;
    const QMetaObject::Connection counter = QObject::connect(_viewer, &ViewerInstance::activeInputDataKindChanged, [&kindChanges]() {
        ++kindChanges;
    });
    view3D->setValue(true);
    QObject::disconnect(counter);
    EXPECT_EQ(ViewerInstance::eActiveDisplayImageScene, _viewer->getActiveInputDisplay());
    EXPECT_TRUE(_viewer->canSwitchTo3D());
    EXPECT_TRUE(_viewer->isWipeDisabledByDataKind());
    EXPECT_EQ(1, kindChanges);

    // A Dot between the viewer and the node passes the node's source through.
    _viewerNode->disconnectInput(0);
    connectNodes(render, dot, 0, true);
    connectNodes(dot, _viewerNode, 0, true);
    EXPECT_EQ(ViewerInstance::eActiveDisplayImageScene, _viewer->getActiveInputDisplay());
    EXPECT_TRUE(_viewer->canSwitchTo3D());

    // A node without a source shows its image and keeps View 3D for the next one with a source.
    _viewerNode->disconnectInput(0);
    connectNodes(constant, _viewerNode, 0, true);
    EXPECT_EQ(ViewerInstance::eActiveDisplayImage, _viewer->getActiveInputDisplay());
    EXPECT_FALSE(_viewer->canSwitchTo3D());
    EXPECT_FALSE(_viewer->isWipeDisabledByDataKind());
    EXPECT_TRUE(view3D->getValue());

    // A scene kind is always shown in 3D, without a switch.
    _viewerNode->disconnectInput(0);
    connectNodes(reader, _viewerNode, 0, true);
    EXPECT_EQ(ViewerInstance::eActiveDisplayScene, _viewer->getActiveInputDisplay());
    EXPECT_FALSE(_viewer->canSwitchTo3D());
}

TEST_F(ViewerSceneTest, View3DSurvivesSaveAndLoad)
{
    ProjectPtr project = getApp()->getProject();
    const std::string name = _viewerNode->getScriptName();
    KnobBoolPtr view3D = view3DKnob(_viewerNode);
    ASSERT_TRUE(bool(view3D));
    view3D->setValue(true);
    view3D.reset();

    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    const QString dirPath = tmp.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("viewer-view3d.ntp");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    ASSERT_TRUE(QFile::exists(savedFilePath));

    _viewer->invalidateUiContext();
    _viewer = 0;
    _viewerNode.reset();
    project->reset(false, true);

    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    NodePtr loaded = project->getNodeByName(name);
    ASSERT_TRUE(bool(loaded));
    KnobBoolPtr loadedView3D = view3DKnob(loaded);
    ASSERT_TRUE(bool(loadedView3D));
    EXPECT_TRUE(loadedView3D->getValue());
}

TEST_F(ViewerSceneTest, View3DEvaluatesTheSourcesSceneInputAndPublishesItsCamera)
{
    // The fixture is a centimetre scene: a project in the same units reads it without a warning.
    KnobDouble* metersPerUnit = dynamic_cast<KnobDouble*>(getApp()->getProject()->getKnobByName("metersPerUnit").get());
    ASSERT_TRUE(metersPerUnit != NULL);
    metersPerUnit->setValue(0.01);
    NodePtr reader = createUsdRead(NATRON_TESTS_FIXTURES_DIR "/scene-reference.usda");
    NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(reader && render);
    connectNodes(reader, render, 0, true);

    // The reader's own payload, as the viewer evaluates it with the reader on A.
    connectNodes(reader, _viewerNode, 0, true);
    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload readerScene;
    std::string error;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &readerScene, &error)) << error;
    EXPECT_FALSE(_viewer->getLastEvaluatedSceneDisplay(0, NULL, NULL));

    _viewerNode->disconnectInput(0);
    connectNodes(render, _viewerNode, 0, true);
    KnobBoolPtr view3D = view3DKnob(_viewerNode);
    ASSERT_TRUE(bool(view3D));
    view3D->setValue(true);
    ASSERT_EQ(ViewerInstance::eActiveDisplayImageScene, _viewer->getActiveInputDisplay());

    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload scene;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &scene, &error)) << error;
    EXPECT_FALSE(scene.isEmpty());
    EXPECT_EQ(readerScene.getStackHash(), scene.getStackHash());
    std::string cameraPath;
    NodePtr sourceNode;
    EXPECT_TRUE(_viewer->getLastEvaluatedSceneDisplay(0, &cameraPath, &sourceNode));
    // Found on the viewer's own evaluation: the render has never run.
    EXPECT_EQ(std::string("/World/Cam"), cameraPath);
    EXPECT_TRUE(sourceNode == render);
    NodePtr sceneNode;
    EXPECT_TRUE(_viewer->getActiveDisplaySceneNode(&sceneNode));
    EXPECT_TRUE(sceneNode == reader);

    // A pending load evaluates the same source's input.
    ViewerInstance* viewer = _viewer;
    const SceneLoadSetPtr loadSet = _viewer->getSceneLoadSet();
    std::string loadError;
    ScenePayload loadScene;
    const bool loaded = std::async(std::launch::async, [viewer, loadSet, &loadScene, &loadError]() {
        SceneLoadReachPtr reach;

        return viewer->evaluateSceneForLoadSet(loadSet, &loadScene, &reach, &loadError); }).get();
    EXPECT_TRUE(loaded) << loadError;
    EXPECT_EQ(scene.getStackHash(), loadScene.getStackHash());

    view3D->setValue(false);
    EXPECT_EQ(ViewerInstance::eActiveDisplayImage, _viewer->getActiveInputDisplay());
    ScenePayload cleared;
    EXPECT_FALSE(_viewer->getLastEvaluatedScene(0, &cleared, NULL));
    EXPECT_TRUE(cleared.isEmpty());
    EXPECT_FALSE(_viewer->getLastEvaluatedSceneDisplay(0, NULL, NULL));
    EXPECT_FALSE(_viewer->getActiveDisplaySceneNode(&sceneNode));
    EXPECT_FALSE(bool(sceneNode));
}

TEST_F(ViewerSceneTest, View3DOfATexturePaintBindsItsOutputAndFollowsItsKnobs)
{
    NodePtr reader = createUsdRead(NATRON_TESTS_FIXTURES_DIR "/texture-paint-quad.usda");
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_USDTEXTUREPAINT));
    ASSERT_TRUE(reader && paint);
    connectNodes(reader, paint, 0, true);

    // What USDRead alone shows, for the stack the binding layer is added to.
    connectNodes(reader, _viewerNode, 0, true);
    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload readerScene;
    std::string error;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &readerScene, &error)) << error;

    _viewerNode->disconnectInput(0);
    connectNodes(paint, _viewerNode, 0, true);
    KnobBoolPtr view3D = view3DKnob(_viewerNode);
    ASSERT_TRUE(bool(view3D));
    view3D->setValue(true);
    ASSERT_EQ(ViewerInstance::eActiveDisplayImageScene, _viewer->getActiveInputDisplay());

    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload scene;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &scene, &error)) << error;
    EXPECT_EQ(readerScene.getNumLayers() + 1, scene.getNumLayers());
    EXPECT_TRUE(_viewer->getLastEvaluatedSceneMessages(0).empty());

    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(scene);
    ASSERT_TRUE(bool(stage));
    const PXR_NS::UsdShadeMaterialBindingAPI binding(stage->GetPrimAtPath(PXR_NS::SdfPath("/World/Quad")));
    EXPECT_NE(std::string::npos, binding.ComputeBoundMaterial().GetPath().GetString().find(kSceneDisplayBindingRootPath));

    // A bake lands: the output's content hash moves, and the texture's URI version with it.
    const LiveTextureSourceList before = SceneOps::getLiveTextures(scene);
    ASSERT_FALSE(before.empty());
    const std::string uriBefore = before.front().getUri(1.);
    KnobIntPtr generation = std::dynamic_pointer_cast<KnobInt>(paint->getKnobByName(kUSDTexturePaintParamBakeGeneration));
    ASSERT_TRUE(bool(generation));
    generation->setValue(generation->getValue() + 1);
    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload rebaked;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &rebaked, &error)) << error;
    const LiveTextureSourceList after = SceneOps::getLiveTextures(rebaked);
    ASSERT_FALSE(after.empty());
    EXPECT_NE(uriBefore, after.front().getUri(1.));

    // A pattern matching nothing leaves the scene as USDRead shows it, and says why.
    KnobStringPtr pattern = std::dynamic_pointer_cast<KnobString>(paint->getKnobByName(kUSDTexturePaintParamPrimPattern));
    ASSERT_TRUE(bool(pattern));
    pattern->setValue("/World/Nothing*");
    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload unbound;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &unbound, &error)) << error;
    EXPECT_EQ(readerScene.getNumLayers(), unbound.getNumLayers());
    const std::vector<std::string> messages = _viewer->getLastEvaluatedSceneMessages(0);
    ASSERT_FALSE(messages.empty());
    EXPECT_NE(std::string::npos, messages.front().find("/World/Nothing*"));
}

TEST_F(ViewerSceneTest, View3DOfAnUnconnectedSceneInputReportsIt)
{
    NodePtr render = createNode(QString::fromUtf8(PLUGINID_NATRON_USDRENDER));
    ASSERT_TRUE(bool(render));
    connectNodes(render, _viewerNode, 0, true);
    KnobBoolPtr view3D = view3DKnob(_viewerNode);
    ASSERT_TRUE(bool(view3D));
    view3D->setValue(true);
    ASSERT_EQ(ViewerInstance::eActiveDisplayImageScene, _viewer->getActiveInputDisplay());

    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    std::string error;
    EXPECT_FALSE(_viewer->getLastEvaluatedScene(0, NULL, &error));
    EXPECT_EQ(render->getScriptName() + ": Scene input is not connected", error);
    NodePtr sceneNode = render;
    EXPECT_TRUE(_viewer->getActiveDisplaySceneNode(&sceneNode));
    EXPECT_FALSE(bool(sceneNode));

    ViewerInstance* viewer = _viewer;
    const SceneLoadSetPtr loadSet = _viewer->getSceneLoadSet();
    std::string loadError;
    const bool loaded = std::async(std::launch::async, [viewer, loadSet, &loadError]() {
        ScenePayload scene;

        return viewer->evaluateSceneForLoadSet(loadSet, &scene, NULL, &loadError); }).get();
    EXPECT_FALSE(loaded);
    EXPECT_EQ(error, loadError);
}

namespace {
// The meshes of the scene the viewer published for texture 0 that are bound to a viewer binding
// material.
std::size_t
countViewerBoundMeshes(const ScenePayload& scene)
{
    const PXR_NS::UsdStageRefPtr stage = SceneOps::compose(SceneOps::withGeometryLayer(scene, true, NULL, NULL));
    if (!stage) {
        return 0;
    }
    std::size_t bound = 0;
    for (const PXR_NS::UsdPrim& prim : stage->Traverse()) {
        if (prim.IsA<PXR_NS::UsdGeomMesh>() && (PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial().GetPath().GetString().find(kSceneDisplayBindingRootPath) != std::string::npos)) {
            ++bound;
        }
    }

    return bound;
}
} // namespace

TEST_F(ViewerSceneTest, View3DOfAGeoTexturePaintBindsItsGroupOnTheGeometry)
{
    NodePtr grid = createGeoGrid();
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
    ASSERT_TRUE(grid && paint);
    connectNodes(grid, paint, kGeoTexturePaintInputGeometry, true);

    // What the grid alone shows: the viewer's geometry layer.
    connectNodes(grid, _viewerNode, 0, true);
    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload gridScene;
    std::string error;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &gridScene, &error)) << error;
    ASSERT_TRUE(gridScene.getGeometry() != nullptr);
    EXPECT_TRUE(gridScene.getGeometryBinding() == nullptr);
    EXPECT_EQ(0u, countViewerBoundMeshes(gridScene));

    _viewerNode->disconnectInput(0);
    connectNodes(paint, _viewerNode, 0, true);
    EXPECT_EQ(ViewerInstance::eActiveDisplayImage, _viewer->getActiveInputDisplay());
    EXPECT_TRUE(_viewer->canSwitchTo3D());
    KnobBoolPtr view3D = view3DKnob(_viewerNode);
    ASSERT_TRUE(bool(view3D));
    view3D->setValue(true);
    ASSERT_EQ(ViewerInstance::eActiveDisplayImageScene, _viewer->getActiveInputDisplay());
    NodePtr sceneNode;
    EXPECT_TRUE(_viewer->getActiveDisplaySceneNode(&sceneNode));
    EXPECT_EQ(grid, sceneNode);

    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload scene;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &scene, &error)) << error;
    EXPECT_EQ(gridScene.getNumLayers() + 1, scene.getNumLayers());
    EXPECT_TRUE(scene.getGeometry() != nullptr);
    ASSERT_TRUE(scene.getGeometryBinding() != nullptr);
    EXPECT_TRUE(scene.getGeometryBinding()->overs != nullptr);
    EXPECT_GT(countViewerBoundMeshes(scene), 0u);
    NodePtr shownSource;
    EXPECT_TRUE(_viewer->getLastEvaluatedSceneDisplay(0, NULL, &shownSource));
    EXPECT_EQ(paint, shownSource);

    // A bake lands: the output's content hash moves, and the texture's URI version with it.
    const LiveTextureSourceList before = SceneOps::getLiveTextures(scene);
    ASSERT_FALSE(before.empty());
    const std::string uriBefore = before.front().getUri(1.);
    KnobIntPtr generation = std::dynamic_pointer_cast<KnobInt>(paint->getKnobByName(kTexturePaintParamBakeGeneration));
    ASSERT_TRUE(bool(generation));
    generation->setValue(generation->getValue() + 1);
    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload rebaked;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &rebaked, &error)) << error;
    EXPECT_EQ(scene.getNumLayers(), rebaked.getNumLayers());
    const LiveTextureSourceList after = SceneOps::getLiveTextures(rebaked);
    ASSERT_FALSE(after.empty());
    EXPECT_NE(uriBefore, after.front().getUri(1.));

    // A group selecting nothing leaves the geometry as the grid shows it, and says why.
    KnobStringPtr group = std::dynamic_pointer_cast<KnobString>(paint->getKnobByName(kGeoTexturePaintParamGroup));
    ASSERT_TRUE(bool(group));
    group->setValue(std::string("nothing"));
    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload unbound;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &unbound, &error)) << error;
    EXPECT_EQ(gridScene.getNumLayers(), unbound.getNumLayers());
    EXPECT_TRUE(unbound.getGeometryBinding() == nullptr);
    const std::vector<std::string> messages = _viewer->getLastEvaluatedSceneMessages(0);
    ASSERT_FALSE(messages.empty());
    EXPECT_NE(std::string::npos, messages.front().find("nothing"));
}

TEST_F(ViewerSceneTest, View3DOfAGeoTexturePaintWithoutGeometryReportsIt)
{
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
    ASSERT_TRUE(bool(paint));
    connectNodes(paint, _viewerNode, 0, true);
    KnobBoolPtr view3D = view3DKnob(_viewerNode);
    ASSERT_TRUE(bool(view3D));
    view3D->setValue(true);
    ASSERT_EQ(ViewerInstance::eActiveDisplayImageScene, _viewer->getActiveInputDisplay());

    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    std::string error;
    EXPECT_FALSE(_viewer->getLastEvaluatedScene(0, NULL, &error));
    EXPECT_EQ(paint->getScriptName() + ": Geometry input is not connected", error);
    NodePtr sceneNode = paint;
    EXPECT_TRUE(_viewer->getActiveDisplaySceneNode(&sceneNode));
    EXPECT_FALSE(bool(sceneNode));
}

TEST_F(ViewerSceneTest, GeometryPaintPreviewBindsGeometryFeedingIt)
{
    NodePtr grid = createGeoGrid();
    NodePtr other = createGeoGrid();
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
    ASSERT_TRUE(grid && other && paint);
    connectNodes(grid, paint, kGeoTexturePaintInputGeometry, true);
    connectNodes(grid, _viewerNode, 0, true);
    ASSERT_EQ(eDataKindGeometry, _viewer->getActiveInputDataKind());

    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload plain;
    std::string error;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &plain, &error)) << error;
    EXPECT_TRUE(plain.getGeometryBinding() == nullptr);
    EXPECT_EQ(0u, countViewerBoundMeshes(plain));
    EXPECT_TRUE(_viewer->showGeometryFrame(0, getApp()->getTimeLine()->currentFrame()));

    // The preview is part of the viewer's hash.
    const U64 hashBefore = _viewer->getHash();
    _viewer->setGeometryPaintPreview(paint);
    EXPECT_EQ(paint, _viewer->getGeometryPaintPreview());
    EXPECT_NE(hashBefore, _viewer->getHash());

    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload previewed;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &previewed, &error)) << error;
    EXPECT_EQ(plain.getNumLayers() + 1, previewed.getNumLayers());
    EXPECT_TRUE(previewed.getGeometry() != nullptr);
    EXPECT_TRUE(previewed.getGeometryBinding() != nullptr);
    EXPECT_GT(countViewerBoundMeshes(previewed), 0u);
    // The geometry shown is unchanged, so the 3D view learns of the preview from the stack alone.
    const int frame = getApp()->getTimeLine()->currentFrame();
    EXPECT_FALSE(_viewer->showGeometryFrame(0, frame));
    EXPECT_FALSE(previewed.isSameStack(plain));
    // The viewer shows the grid, not the paint node's display source.
    EXPECT_FALSE(_viewer->getLastEvaluatedSceneDisplay(0, NULL, NULL));

    // The viewer is not downstream of the paint node, yet its edits reach the viewer as if it
    // were: the walks that pick the viewers to re-render find it.
    std::list<ViewerInstance*> reached;
    paint->hasViewersConnected(&reached);
    ASSERT_EQ(1u, reached.size());
    EXPECT_EQ(_viewer, reached.front());

    // A bake moves the paint node's hash and with it the viewer's, unasked, and the next
    // evaluation shows the new texture version.
    const LiveTextureSourceList before = SceneOps::getLiveTextures(previewed);
    ASSERT_FALSE(before.empty());
    const std::string uriBefore = before.front().getUri(1.);
    const U64 hashPreviewed = _viewer->getHash();
    KnobIntPtr generation = std::dynamic_pointer_cast<KnobInt>(paint->getKnobByName(kTexturePaintParamBakeGeneration));
    ASSERT_TRUE(bool(generation));
    generation->setValue(generation->getValue() + 1);
    EXPECT_NE(hashPreviewed, _viewer->getHash());
    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload rebaked;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &rebaked, &error)) << error;
    const LiveTextureSourceList after = SceneOps::getLiveTextures(rebaked);
    ASSERT_FALSE(after.empty());
    EXPECT_NE(uriBefore, after.front().getUri(1.));
    EXPECT_FALSE(_viewer->showGeometryFrame(0, frame));
    EXPECT_FALSE(rebaked.isSameStack(previewed));

    // So does connecting a Base image: an edit of the paint node, which is not upstream of the viewer.
    NodePtr base = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(bool(base));
    const std::string uriRebaked = after.front().getUri(1.);
    const U64 hashRebaked = _viewer->getHash();
    connectNodes(base, paint, kGeoTexturePaintInputBase, true);
    EXPECT_NE(hashRebaked, _viewer->getHash());
    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload withBase;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &withBase, &error)) << error;
    const LiveTextureSourceList afterBase = SceneOps::getLiveTextures(withBase);
    ASSERT_FALSE(afterBase.empty());
    EXPECT_NE(uriRebaked, afterBase.front().getUri(1.));
    EXPECT_GT(countViewerBoundMeshes(withBase), 0u);
    EXPECT_FALSE(_viewer->showGeometryFrame(0, frame));
    EXPECT_FALSE(withBase.isSameStack(rebaked));

    // Geometry that does not feed the paint node gets no binding.
    _viewerNode->disconnectInput(0);
    connectNodes(other, _viewerNode, 0, true);
    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload unrelated;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &unrelated, &error)) << error;
    EXPECT_EQ(plain.getNumLayers(), unrelated.getNumLayers());
    EXPECT_TRUE(unrelated.getGeometryBinding() == nullptr);
    EXPECT_EQ(0u, countViewerBoundMeshes(unrelated));

    // Clearing the preview drops the binding layer.
    _viewerNode->disconnectInput(0);
    connectNodes(grid, _viewerNode, 0, true);
    _viewer->setGeometryPaintPreview(NodePtr());
    EXPECT_FALSE(bool(_viewer->getGeometryPaintPreview()));
    reached.clear();
    paint->hasViewersConnected(&reached);
    EXPECT_TRUE(reached.empty());
    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload cleared;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &cleared, &error)) << error;
    EXPECT_EQ(plain.getNumLayers(), cleared.getNumLayers());
    EXPECT_TRUE(cleared.getGeometryBinding() == nullptr);
    EXPECT_EQ(0u, countViewerBoundMeshes(cleared));
}

TEST_F(ViewerSceneTest, GeometryPaintPreviewLeavesViewersItDoesNotApplyTo)
{
    NodePtr grid = createGeoGrid();
    NodePtr other = createGeoGrid();
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
    NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_TRUE(grid && other && paint && constant);
    connectNodes(grid, paint, kGeoTexturePaintInputGeometry, true);
    KnobIntPtr generation = std::dynamic_pointer_cast<KnobInt>(paint->getKnobByName(kTexturePaintParamBakeGeneration));
    ASSERT_TRUE(bool(generation));

    const auto expectLeftAlone = [&](const char* what) {
        EXPECT_EQ(paint, _viewer->getGeometryPaintPreview()) << what;
        EXPECT_FALSE(bool(_viewer->getAppliedGeometryPaintPreview())) << what;
        std::list<ViewerInstance*> reached;
        paint->hasViewersConnected(&reached);
        EXPECT_TRUE(reached.empty()) << what;
        const U64 hash = _viewer->getHash();
        generation->setValue(generation->getValue() + 1);
        EXPECT_EQ(hash, _viewer->getHash()) << what;
    };

    // An image: requesting the preview changes nothing, nor do edits of the paint node.
    connectNodes(constant, _viewerNode, 0, true);
    ASSERT_NE(eDataKindGeometry, _viewer->getActiveInputDataKind());
    const U64 imageHash = _viewer->getHash();
    _viewer->setGeometryPaintPreview(paint);
    EXPECT_EQ(imageHash, _viewer->getHash());
    expectLeftAlone("image");

    // Geometry that does not feed the paint node.
    _viewerNode->disconnectInput(0);
    connectNodes(other, _viewerNode, 0, true);
    ASSERT_EQ(eDataKindGeometry, _viewer->getActiveInputDataKind());
    expectLeftAlone("unrelated geometry");

    // Geometry feeding it: the preview applies.
    _viewerNode->disconnectInput(0);
    connectNodes(grid, _viewerNode, 0, true);
    EXPECT_EQ(paint, _viewer->getAppliedGeometryPaintPreview());
    std::list<ViewerInstance*> reached;
    paint->hasViewersConnected(&reached);
    ASSERT_EQ(1u, reached.size());
    EXPECT_EQ(_viewer, reached.front());
    const U64 appliedHash = _viewer->getHash();
    generation->setValue(generation->getValue() + 1);
    EXPECT_NE(appliedHash, _viewer->getHash());

    // Back on an image, the preview stops applying though it stays requested.
    _viewerNode->disconnectInput(0);
    connectNodes(constant, _viewerNode, 0, true);
    expectLeftAlone("image again");
}

TEST_F(ViewerSceneTest, GeometryPaintPreviewAppliesOncePluggedIntoTheViewedGeometry)
{
    NodePtr grid = createGeoGrid();
    NodePtr other = createGeoGrid();
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOMERGE));
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
    ASSERT_TRUE(grid && other && merge && paint);
    connectNodes(grid, merge, 0, true);
    connectNodes(other, merge, 1, true);
    connectNodes(merge, _viewerNode, 0, true);
    ASSERT_EQ(eDataKindGeometry, _viewer->getActiveInputDataKind());

    // Requested while the paint node has no geometry input: it does not apply yet.
    _viewer->setGeometryPaintPreview(paint);
    EXPECT_EQ(paint, _viewer->getGeometryPaintPreview());
    EXPECT_TRUE(_viewer->getAppliedGeometryPaintPreview() == nullptr);

    // Plugging the viewed merge into the paint node changes no input of the viewer.
    const U64 unpluggedHash = _viewer->getHash();
    connectNodes(merge, paint, kGeoTexturePaintInputGeometry, true);
    EXPECT_EQ(paint, _viewer->getAppliedGeometryPaintPreview());
    EXPECT_NE(unpluggedHash, _viewer->getHash());
    std::list<ViewerInstance*> reached;
    paint->hasViewersConnected(&reached);
    ASSERT_EQ(1u, reached.size());
    EXPECT_EQ(_viewer, reached.front());

    EXPECT_NE(ViewerInstance::eViewerRenderRetCodeFail, renderFrame());
    ScenePayload previewed;
    std::string error;
    ASSERT_TRUE(_viewer->getLastEvaluatedScene(0, &previewed, &error)) << error;
    EXPECT_TRUE(previewed.getGeometryBinding() != nullptr);
    EXPECT_GT(countViewerBoundMeshes(previewed), 0u);

    // Unplugging it again stops the preview applying, though it stays requested.
    paint->disconnectInput(kGeoTexturePaintInputGeometry);
    EXPECT_EQ(paint, _viewer->getGeometryPaintPreview());
    EXPECT_TRUE(_viewer->getAppliedGeometryPaintPreview() == nullptr);
    reached.clear();
    paint->hasViewersConnected(&reached);
    EXPECT_TRUE(reached.empty());

    // Once the request moves elsewhere, the paint node's inputs no longer move it.
    _viewer->setGeometryPaintPreview(NodePtr());
    connectNodes(merge, paint, kGeoTexturePaintInputGeometry, true);
    EXPECT_TRUE(_viewer->getAppliedGeometryPaintPreview() == nullptr);
}

TEST_F(ViewerSceneTest, GeometryPaintPreviewFollowsRewiringUpstreamOfTheViewedNode)
{
    NodePtr gridA = createGeoGrid();
    NodePtr gridB = createGeoGrid();
    NodePtr transform = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTRANSFORM));
    NodePtr merge = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOMERGE));
    NodePtr paint = createNode(QString::fromUtf8(PLUGINID_NATRON_GEOTEXTUREPAINT));
    ASSERT_TRUE(gridA && gridB && transform && merge && paint);
    connectNodes(gridA, transform, 0, true);
    connectNodes(transform, paint, kGeoTexturePaintInputGeometry, true);
    connectNodes(transform, merge, 0, true);
    connectNodes(gridB, merge, 1, true);
    connectNodes(merge, _viewerNode, 0, true);
    ASSERT_EQ(eDataKindGeometry, _viewer->getActiveInputDataKind());

    _viewer->setGeometryPaintPreview(paint);
    EXPECT_EQ(paint, _viewer->getAppliedGeometryPaintPreview());

    // Neither the viewer's inputs nor the paint node's change here, only the merge's.
    merge->disconnectInput(0);
    connectNodes(gridB, merge, 0, true);
    EXPECT_EQ(paint, _viewer->getGeometryPaintPreview());
    EXPECT_TRUE(_viewer->getAppliedGeometryPaintPreview() == nullptr);
    std::list<ViewerInstance*> reached;
    paint->hasViewersConnected(&reached);
    EXPECT_TRUE(reached.empty());

    const U64 unappliedHash = _viewer->getHash();
    merge->disconnectInput(0);
    connectNodes(transform, merge, 0, true);
    EXPECT_EQ(paint, _viewer->getAppliedGeometryPaintPreview());
    EXPECT_NE(unappliedHash, _viewer->getHash());
    reached.clear();
    paint->hasViewersConnected(&reached);
    ASSERT_EQ(1u, reached.size());
    EXPECT_EQ(_viewer, reached.front());

    // A knob edit leaves the graph generation alone, so the upstream walk is skipped.
    KnobIntPtr rows = std::dynamic_pointer_cast<KnobInt>(gridA->getKnobByName(kGeoPrimitiveParamGridRows));
    ASSERT_TRUE(bool(rows));
    const U64 generation = LoopEnd::getGraphGeneration();
    rows->setValue(rows->getValue() + 1);
    EXPECT_EQ(generation, LoopEnd::getGraphGeneration());
    EXPECT_FALSE(_viewer->refreshGeometryPaintPreviewIfGraphMoved());
    EXPECT_EQ(paint, _viewer->getAppliedGeometryPaintPreview());
}

class SceneDisplaySourceTest
    : public BaseTest {
};

TEST_F(SceneDisplaySourceTest, PlainImageNodeHasNone)
{
    NodePtr blur = createNode(QString::fromUtf8(PLUGINID_NATRON_BLUR));
    ASSERT_TRUE(bool(blur));
    SceneDisplaySource source;
    source.sceneInput = 7;
    source.camera = [](const ScenePayload&, const SceneLoadSetPtr&) { return std::string("/World/Cam"); };
    EXPECT_FALSE(blur->getEffectInstance()->getSceneDisplaySource(1., ViewIdx(0), &source));
    EXPECT_EQ(7, source.sceneInput);
    ASSERT_TRUE(bool(source.camera));
    EXPECT_EQ(std::string("/World/Cam"), source.camera(ScenePayload(), SceneLoadSetPtr()));
    EXPECT_FALSE(source.bindOutput.has_value());
}
