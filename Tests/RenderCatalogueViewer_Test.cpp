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

#include <chrono>
#include <cmath>
#include <exception>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QString>
#include <QTemporaryDir>

#include "BaseTest.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Generator/Constant.h"
#include "Engine/OpenGLViewerI.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"
#include "Engine/RenderCatalogue.h"
#include "Engine/RenderCatalogueCapture.h"
#include "Engine/RenderCatalogueJobs.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/UpdateViewerParams.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"
#include "Serialization/Bundle/ProjectBundle.h"

NATRON_NAMESPACE_USING

namespace {

// Enough of a viewer widget for the render path to pick its inputs, with the operator a test sets.
class CompareFakeViewerUi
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

    ViewerCompositingOperatorEnum getCompositingOperator() const OVERRIDE { return op; }
    void setCompositingOperator(ViewerCompositingOperatorEnum value) OVERRIDE { op = value; }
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
    ViewerCompositingOperatorEnum op = eViewerCompositingOperatorNone;
};

void
setConstantColour(const NodePtr& constant,
                  double r,
                  double g,
                  double b)
{
    KnobColor* colour = dynamic_cast<KnobColor*>(constant->getKnobByName(kConstantParamColor).get());

    ASSERT_TRUE(colour != NULL);
    colour->setValues(r, g, b, 1., ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
}

// The colour layer's red, green and blue at the centre of what node renders.
bool
centreColour(const NodePtr& node,
             double rgb[3],
             std::string* error)
{
    RenderCatalogueCapture::SnapRequest request;
    request.node = node;
    request.frame = 1.;
    RenderCatalogueCapture::ImageData image;
    const RenderCatalogueCapture::SnapResult result = RenderCatalogueCapture::renderImage(request, &image);
    if (!result.ok) {
        *error = result.error;

        return false;
    }
    const RenderCatalogueCapture::ImagePlane* plane = image.colourPlane();
    if (!plane || (plane->channels.size() < 3) || image.window.isNull()) {
        *error = "no colour layer";

        return false;
    }
    const int width = image.window.width();
    const std::size_t pixel = static_cast<std::size_t>((image.window.height() / 2) * width + width / 2) * plane->channels.size();
    for (int c = 0; c < 3; ++c) {
        rgb[c] = plane->pixels[pixel + c];
    }

    return true;
}

void
processEventsFor(int rounds)
{
    for (int i = 0; i < rounds; ++i) {
        QCoreApplication::processEvents();
    }
}

std::set<std::string>
projectNodeNames(const ProjectPtr& project)
{
    std::set<std::string> names;
    const NodesList nodes = project->getNodes();
    for (const NodePtr& node : nodes) {
        if (node && node->isPartOfProject()) {
            names.insert(node->getScriptName_mt_safe());
        }
    }

    return names;
}

bool
bundleHoldsCatalogueEntry(const QString& bundlePath,
                          const std::string& id)
{
    try {
        const Serialization::ProjectBundleReader reader(bundlePath.toStdString());
        const std::string folder(Serialization::kBundleCatalogueFolder);

        return reader.findMember(folder + "index.yaml").has_value() && reader.findMember(folder + CatalogueEntry::imageMember(id)).has_value()
            && reader.findMember(folder + CatalogueEntry::thumbnailMember(id)).has_value();
    } catch (const std::exception& e) {
        ADD_FAILURE() << e.what();

        return false;
    }
}

} // namespace

class RenderCatalogueViewerTest
    : public BaseTest {
protected:
    RenderCatalogueViewerTest()
        : BaseTest()
        , _ui()
        , _viewer(0)
    {
    }

    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        ASSERT_TRUE(_dir.isValid());
        _catalogue = std::make_shared<RenderCatalogue>(std::make_shared<DirectoryCatalogueStorage>(QDir(_dir.path()).filePath(QString::fromUtf8("store"))));
        _jobs = RenderCatalogueJobs::forApp(getApp().get());
        ASSERT_NE(_jobs, nullptr);
        _jobs->setCatalogue(_catalogue);
        createViewer();
    }

    virtual void TearDown() OVERRIDE
    {
        releaseViewer();
        if (_jobs) {
            _jobs->setCatalogue(std::shared_ptr<RenderCatalogue>());
        }
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    void createViewer()
    {
        CreateNodeArgs viewerArgs(PLUGINID_NATRON_VIEWER, getApp()->getProject());
        viewerArgs.setProperty<bool>(kCreateNodeArgsPropAllowNonUserCreatablePlugins, true);
        _viewerNode = getApp()->createNode(viewerArgs);
        ASSERT_TRUE(bool(_viewerNode));
        attachViewer(_viewerNode);
    }

    void attachViewer(const NodePtr& node)
    {
        _viewerNode = node;
        _viewer = node->isEffectViewer();
        ASSERT_TRUE(_viewer != NULL);
        _ui.timeline = getApp()->getTimeLine();
        _viewer->setUiContext(&_ui);
    }

    void releaseViewer()
    {
        if (_viewer) {
            _viewerNode->quitAnyProcessing_blocking(false);
            _viewer->invalidateUiContext();
        }
        _viewer = 0;
        _viewerNode.reset();
    }

    // A snapshot of a constant of the given colour, added to the catalogue. The constant is
    // destroyed, so that only the stored image can show it.
    std::string snapConstant(double r,
                             double g,
                             double b)
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        EXPECT_NE(constant, nullptr);
        if (!constant) {
            return std::string();
        }
        setConstantColour(constant, r, g, b);
        const std::string id = RenderCatalogue::newEntryId();
        RenderCatalogueCapture::SnapRequest request;
        request.node = constant;
        request.frame = 1.;
        const RenderCatalogueCapture::SnapResult result = RenderCatalogueCapture::snapImageInput(request, *_catalogue->storage(), id);
        EXPECT_TRUE(result.ok) << result.error;
        constant->destroyNode(true, false);
        if (!result.ok) {
            return std::string();
        }
        CatalogueEntry entry;
        entry.id = id;
        entry.name = "Snapshot";
        entry.frame = 1.;
        entry.width = result.width;
        entry.height = result.height;
        entry.layers = result.layers;
        entry.imagePath = CatalogueEntry::imageMember(id);
        entry.thumbnailPath = CatalogueEntry::thumbnailMember(id);

        return _catalogue->add(entry);
    }

    // The effect the viewer renders for textureIndex, as its render thread resolves it.
    EffectInstancePtr renderedInput(int textureIndex)
    {
        ViewerArgs args;
        ViewerInstance* viewer = _viewer;
        const SequenceTime time = (SequenceTime)getApp()->getTimeLine()->currentFrame();
        const U64 viewerHash = viewer->getHash();
        std::thread renderThread([&]() {
            try {
                (void)viewer->getRenderViewerArgsAndCheckCache_public(time, false, ViewIdx(0), textureIndex, viewerHash, false, NodePtr(), RenderStatsPtr(), &args);
            } catch (...) {
                args.activeInputToRender.reset();
            }
        });
        renderThread.join();

        return args.activeInputToRender;
    }

    QTemporaryDir _dir;
    std::shared_ptr<RenderCatalogue> _catalogue;
    std::shared_ptr<RenderCatalogueJobs> _jobs;
    CompareFakeViewerUi _ui;
    NodePtr _viewerNode;
    ViewerInstance* _viewer;
};

TEST_F(RenderCatalogueViewerTest, SnapshotSideShowsTheStoredPixels)
{
    const std::string id = snapConstant(1., 0., 0.);
    ASSERT_FALSE(id.empty());
    NodePtr green = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
    ASSERT_NE(green, nullptr);
    setConstantColour(green, 0., 1., 0.);
    connectNodes(green, _viewerNode, 0, true);

    _viewer->setSideSnapshot(0, id);
    _viewer->setInputB(0);
    _ui.op = eViewerCompositingOperatorWipeMinus;

    int a = -1, b = -1;
    _viewer->getActiveInputs(a, b);
    EXPECT_EQ(a, ViewerInstance::snapshotInputIndex(0));
    EXPECT_EQ(b, 0);

    const NodePtr reader = _jobs->snapshotReader(id);
    ASSERT_NE(reader, nullptr);
    EXPECT_FALSE(reader->isPartOfProject());
    EXPECT_EQ(_viewer->getActiveInputNode(a), reader);

    const EffectInstancePtr sideA = renderedInput(0);
    const EffectInstancePtr sideB = renderedInput(1);
    ASSERT_NE(sideA, nullptr);
    ASSERT_NE(sideB, nullptr);
    EXPECT_EQ(sideA->getNode(), reader);
    EXPECT_EQ(sideB->getNode(), green);

    double rgbA[3] = { 0., 0., 0. };
    double rgbB[3] = { 0., 0., 0. };
    std::string error;
    ASSERT_TRUE(centreColour(sideA->getNode(), rgbA, &error)) << error;
    ASSERT_TRUE(centreColour(sideB->getNode(), rgbB, &error)) << error;
    // Wipe Minus shows A - B on the A side of the wipe line.
    const double expected[3] = { 1., -1., 0. };
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(rgbA[c] - rgbB[c], expected[c], 1e-5) << "channel " << c;
    }
}

TEST_F(RenderCatalogueViewerTest, DeletingTheSnapshotShowsNone)
{
    const std::string id = snapConstant(1., 0., 0.);
    ASSERT_FALSE(id.empty());
    _viewer->setSideSnapshot(0, id);
    const NodePtr reader = _jobs->snapshotReader(id);
    ASSERT_NE(reader, nullptr);

    ASSERT_TRUE(_catalogue->remove(id));
    processEventsFor(5);
    _catalogue->flush();

    EXPECT_TRUE(_viewer->getSideSnapshot(0).empty());
    int a = 0, b = 0;
    _viewer->getActiveInputs(a, b);
    EXPECT_EQ(a, -1);
    EXPECT_FALSE(reader->isActivated());
    EXPECT_EQ(renderedInput(0), nullptr);
}

TEST_F(RenderCatalogueViewerTest, SaveAndReloadAddsNoNode)
{
    const std::string id = snapConstant(1., 0., 0.);
    ASSERT_FALSE(id.empty());
    _viewer->setSideSnapshot(0, id);
    ASSERT_NE(_jobs->snapshotReader(id), nullptr);
    const std::string viewerName = _viewerNode->getScriptName_mt_safe();

    ProjectPtr project = getApp()->getProject();
    const std::set<std::string> before = projectNodeNames(project);
    QTemporaryDir projectDir;
    ASSERT_TRUE(projectDir.isValid());
    const QString dirPath = projectDir.path() + QLatin1Char('/');
    const QString fileName = QString::fromUtf8("compare.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(dirPath, fileName, &savedFilePath));
    // The catalogue goes into the saved bundle on its writer thread.
    processEventsFor(5);
    _catalogue->flush();
    EXPECT_TRUE(bundleHoldsCatalogueEntry(dirPath + fileName, id));

    releaseViewer();
    project->reset(false, true);
    processEventsFor(5);
    ASSERT_TRUE(project->loadProject(dirPath, fileName));
    processEventsFor(5);

    EXPECT_EQ(projectNodeNames(project), before);
    const NodePtr viewerNode = project->getNodeByName(viewerName);
    ASSERT_NE(viewerNode, nullptr);
    attachViewer(viewerNode);
    EXPECT_EQ(_viewer->getSideSnapshot(0), id);
    // The image is copied out of the bundle on a pool thread, and the side fills in once it lands.
    const int side = ViewerInstance::snapshotInputIndex(0);
    NodePtr reader;
    for (int i = 0; (i < 1000) && !reader; ++i) {
        QCoreApplication::processEvents();
        reader = _viewer->getActiveInputNode(side);
        if (!reader) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    ASSERT_NE(reader, nullptr);
    int a = -1, b = -1;
    _viewer->getActiveInputs(a, b);
    EXPECT_EQ(a, side);
    EXPECT_FALSE(reader->isPartOfProject());
    double rgb[3] = { 0., 0., 0. };
    std::string error;
    ASSERT_TRUE(centreColour(reader, rgb, &error)) << error;
    EXPECT_NEAR(rgb[0], 1., 1e-5);
    EXPECT_NEAR(rgb[1], 0., 1e-5);
}

namespace {

bool
waitUntilGone(const QString& path)
{
    for (int i = 0; i < 500; ++i) {
        if (!QFileInfo::exists(path)) {
            return true;
        }
        QCoreApplication::processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    return !QFileInfo::exists(path);
}

} // namespace

class RenderCatalogueProjectTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
        _jobs = RenderCatalogueJobs::forApp(getApp().get());
        ASSERT_NE(_jobs, nullptr);
        _jobs->setCatalogue(std::shared_ptr<RenderCatalogue>());
    }

    virtual void TearDown() OVERRIDE
    {
        if (_jobs) {
            _jobs->setCatalogue(std::shared_ptr<RenderCatalogue>());
        }
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    std::string snapInto(const std::shared_ptr<RenderCatalogue>& catalogue)
    {
        NodePtr constant = createNode(QString::fromUtf8(PLUGINID_NATRON_CONSTANT));
        EXPECT_NE(constant, nullptr);
        if (!constant) {
            return std::string();
        }
        setConstantColour(constant, 0.25, 0.5, 0.75);
        const std::string id = RenderCatalogue::newEntryId();
        RenderCatalogueCapture::SnapRequest request;
        request.node = constant;
        request.frame = 1.;
        const RenderCatalogueCapture::SnapResult result = RenderCatalogueCapture::snapImageInput(request, *catalogue->storage(), id);
        EXPECT_TRUE(result.ok) << result.error;
        if (!result.ok) {
            return std::string();
        }
        CatalogueEntry entry;
        entry.id = id;
        entry.name = "Kept";
        entry.width = result.width;
        entry.height = result.height;
        entry.imagePath = CatalogueEntry::imageMember(id);
        entry.thumbnailPath = CatalogueEntry::thumbnailMember(id);

        return catalogue->add(entry);
    }

    std::shared_ptr<RenderCatalogueJobs> _jobs;
};

TEST_F(RenderCatalogueProjectTest, UnsavedCatalogueFollowsTheProject)
{
    std::shared_ptr<RenderCatalogue> catalogue = _jobs->catalogue();
    ASSERT_NE(catalogue, nullptr);
    EXPECT_TRUE(catalogue->storage()->isTemporary());
    const QString workFolder = catalogue->storage()->root();
    const std::string id = snapInto(catalogue);
    ASSERT_FALSE(id.empty());
    ASSERT_TRUE(catalogue->setStarred(id, true));
    ASSERT_TRUE(catalogue->setNotes(id, "warmer key"));
    catalogue->flush();
    EXPECT_TRUE(QFileInfo::exists(QDir(workFolder).filePath(QString::fromUtf8("index.yaml"))));

    ProjectPtr project = getApp()->getProject();
    QTemporaryDir firstDir;
    ASSERT_TRUE(firstDir.isValid());
    const QString firstPath = firstDir.path() + QLatin1Char('/');
    const QString firstName = QString::fromUtf8("first.ntpz");
    QString savedFilePath;
    ASSERT_TRUE(project->saveProject(firstPath, firstName, &savedFilePath));
    processEventsFor(5);
    catalogue->flush();
    EXPECT_TRUE(catalogue->takeSaveErrors().empty());
    EXPECT_FALSE(catalogue->storage()->isTemporary());
    EXPECT_EQ(catalogue->storage()->location(), firstPath + firstName);
    EXPECT_TRUE(bundleHoldsCatalogueEntry(firstPath + firstName, id));
    EXPECT_FALSE(QFileInfo::exists(firstPath + QString::fromUtf8("first.catalogue")));
    catalogue.reset();

    project->reset(false, true);
    processEventsFor(5);
    EXPECT_EQ(_jobs->currentCatalogue(), nullptr);
    EXPECT_TRUE(waitUntilGone(workFolder));
    ASSERT_TRUE(project->loadProject(firstPath, firstName));
    processEventsFor(5);

    catalogue = _jobs->catalogue();
    ASSERT_NE(catalogue, nullptr);
    EXPECT_EQ(catalogue->storage()->location(), firstPath + firstName);
    CatalogueEntry entry;
    ASSERT_TRUE(catalogue->find(id, &entry));
    EXPECT_EQ(entry.name, "Kept");
    EXPECT_TRUE(entry.starred);
    EXPECT_EQ(entry.notes, "warmer key");
    EXPECT_FALSE(entry.imageMissing);
    ASSERT_TRUE(catalogue->storage()->materialize(entry.imagePath, nullptr));
    EXPECT_TRUE(QFileInfo::exists(catalogue->absolutePath(entry.imagePath)));
    ASSERT_TRUE(catalogue->storage()->materialize(entry.thumbnailPath, nullptr));
    EXPECT_TRUE(QFileInfo::exists(catalogue->absolutePath(entry.thumbnailPath)));

    QTemporaryDir secondDir;
    ASSERT_TRUE(secondDir.isValid());
    const QString secondPath = secondDir.path() + QLatin1Char('/');
    const QString secondName = QString::fromUtf8("second.ntpz");
    ASSERT_TRUE(project->saveProject(secondPath, secondName, &savedFilePath));
    processEventsFor(5);
    catalogue->flush();
    EXPECT_TRUE(catalogue->takeSaveErrors().empty());
    EXPECT_EQ(catalogue->storage()->location(), secondPath + secondName);
    ASSERT_TRUE(catalogue->find(id, &entry));
    EXPECT_TRUE(entry.starred);
    EXPECT_TRUE(bundleHoldsCatalogueEntry(secondPath + secondName, id));
    EXPECT_TRUE(bundleHoldsCatalogueEntry(firstPath + firstName, id));
}

TEST_F(RenderCatalogueProjectTest, ClosingAnUnsavedProjectDiscardsItsCatalogue)
{
    std::shared_ptr<RenderCatalogue> catalogue = _jobs->catalogue();
    ASSERT_NE(catalogue, nullptr);
    ASSERT_TRUE(catalogue->storage()->isTemporary());
    ASSERT_FALSE(snapInto(catalogue).empty());
    catalogue->flush();
    const QString root = catalogue->storage()->root();
    ASSERT_TRUE(QFileInfo::exists(root));
    catalogue.reset();

    getApp()->getProject()->reset(false, true);
    processEventsFor(5);

    EXPECT_EQ(_jobs->currentCatalogue(), nullptr);
    EXPECT_TRUE(waitUntilGone(root));
}
