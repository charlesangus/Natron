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

#include <list>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>

#include "BaseTest.h"
#include "RenderBothWays.h"

#include "Engine/AbortableRenderInfo.h"
#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/Image.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/LayerRegistry.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Channel/AddLayers.h"
#include "Engine/Nodes/Generator/CheckerBoard.h"
#include "Engine/Project.h"
#include "Engine/RenderCatalogue.h"
#include "Engine/RenderCatalogueCapture.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

class RenderCatalogueCaptureTest
    : public BaseTest {
protected:
    virtual void SetUp() OVERRIDE
    {
        BaseTest::SetUp();
        getApp()->getProject()->reset(false, true);
    }

    virtual void TearDown() OVERRIDE
    {
        getApp()->getProject()->reset(false, true);
        BaseTest::TearDown();
    }

    NodePtr checkerBoard()
    {
        return createNode(QString::fromUtf8(PLUGINID_NATRON_CHECKERBOARD));
    }

    static RectI formatOf(const NodePtr& node)
    {
        const NodeMetadataConstPtr metadata = node->getEffectInstance()->getMetadata(1., ViewIdx(0));

        return metadata ? metadata->getOutputFormat() : RectI();
    }

    // Renders node's present layers over its format and expects image to hold exactly them.
    void expectEqualsRender(const NodePtr& node,
                            const RenderCatalogueCapture::ImageData& image)
    {
        const RectI format = formatOf(node);
        ASSERT_FALSE(format.isNull());
        EXPECT_EQ(image.window.x1, format.x1);
        EXPECT_EQ(image.window.y1, format.y1);
        EXPECT_EQ(image.window.x2, format.x2);
        EXPECT_EQ(image.window.y2, format.y2);
        std::list<ImageLayerDesc> layers;
        node->getEffectInstance()->getPresentLayers(1., ViewIdx(0), -1, &layers);
        ASSERT_FALSE(layers.empty());
        std::vector<RenderedPlane> rendered;
        std::string error;
        ASSERT_TRUE(renderNodePlanesDirect(node, 1., ViewIdx(0), 0, format, layers, &rendered, &error, false /*byPassCache*/, false /*draftMode*/)) << error;
        ASSERT_EQ(image.planes.size(), rendered.size());
        for (std::size_t p = 0; p < rendered.size(); ++p) {
            const RenderCatalogueCapture::ImagePlane& plane = image.planes[p];
            EXPECT_EQ(plane.layerId, rendered[p].layer.getLayerID());
            EXPECT_EQ(plane.channels, rendered[p].channels);
            ASSERT_EQ(plane.pixels.size(), rendered[p].pixels.size()) << plane.layerId;
            std::size_t mismatches = 0;
            for (std::size_t i = 0; i < plane.pixels.size(); ++i) {
                mismatches += (plane.pixels[i] != rendered[p].pixels[i]) ? 1 : 0;
            }
            EXPECT_EQ(mismatches, 0u) << plane.layerId;
        }
    }
};

TEST_F(RenderCatalogueCaptureTest, SnapWritesTheRenderAndAThumbnail)
{
    NodePtr checker = checkerBoard();
    ASSERT_NE(checker, nullptr);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    DirectoryCatalogueStorage storage(dir.path());
    const std::string id = RenderCatalogue::newEntryId();

    RenderCatalogueCapture::SnapRequest request;
    request.node = checker;
    request.frame = 1.;
    const RenderCatalogueCapture::SnapResult result = RenderCatalogueCapture::snapImageInput(request, storage, id);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_FALSE(result.aborted);
    const RectI format = formatOf(checker);
    EXPECT_EQ(result.width, format.width());
    EXPECT_EQ(result.height, format.height());
    EXPECT_GE(result.renderMs, 0.);
    ASSERT_FALSE(result.layers.empty());
    EXPECT_EQ(result.layers.front(), ImageLayerDesc::getRGBAComponents().getLayerID());

    RenderCatalogueCapture::ImageData image;
    std::string error;
    ASSERT_TRUE(RenderCatalogueCapture::readImageFile(storage.absolutePath(CatalogueEntry::imageMember(id)), &image, &error)) << error;
    expectEqualsRender(checker, image);

    RenderCatalogueCapture::ImageData thumbnail;
    ASSERT_TRUE(RenderCatalogueCapture::readImageFile(storage.absolutePath(CatalogueEntry::thumbnailMember(id)), &thumbnail, &error)) << error;
    EXPECT_EQ(std::max(thumbnail.window.width(), thumbnail.window.height()), std::min(RenderCatalogueCapture::kThumbnailSize, std::max(format.width(), format.height())));
    ASSERT_EQ(thumbnail.planes.size(), 1u);
    EXPECT_EQ(thumbnail.planes[0].channels.size(), 3u);
}

TEST_F(RenderCatalogueCaptureTest, SnapKeepsEveryLayer)
{
    std::string error;
    const LayerRegistry::AddResultEnum added = getApp()->getProject()->addLayer(ImageLayerDesc("mask", std::vector<std::string>(1, "A")), LayerRegistryEntry::eOriginUser, &error);
    ASSERT_TRUE((added == LayerRegistry::eAddResultAdded) || (added == LayerRegistry::eAddResultGrown)) << error;
    NodePtr checker = checkerBoard();
    ASSERT_NE(checker, nullptr);
    NodePtr addLayers = createNode(QString::fromUtf8(PLUGINID_NATRON_ADDLAYERS));
    ASSERT_NE(addLayers, nullptr);
    connectNodes(checker, addLayers, 0, true);
    KnobChannelSetPtr layersKnob = std::dynamic_pointer_cast<KnobChannelSet>(addLayers->getKnobByName(kAddLayersParamLayers));
    ASSERT_NE(layersKnob, nullptr);
    layersKnob->setLayer(0, "mask", NULL);

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    DirectoryCatalogueStorage storage(dir.path());
    const std::string id = RenderCatalogue::newEntryId();
    RenderCatalogueCapture::SnapRequest request;
    request.node = addLayers;
    request.frame = 1.;
    const RenderCatalogueCapture::SnapResult result = RenderCatalogueCapture::snapImageInput(request, storage, id);
    ASSERT_TRUE(result.ok) << result.error;
    ASSERT_EQ(result.layers.size(), 2u);
    EXPECT_EQ(result.layers[1], "mask");

    RenderCatalogueCapture::ImageData image;
    ASSERT_TRUE(RenderCatalogueCapture::readImageFile(storage.absolutePath(CatalogueEntry::imageMember(id)), &image, &error)) << error;
    expectEqualsRender(addLayers, image);
}

// A viewer image that is still refining is stored as it stands, flagged incomplete, with no render.
TEST_F(RenderCatalogueCaptureTest, SnapKeepsTheShownImageAsItStands)
{
    NodePtr checker = checkerBoard();
    ASSERT_NE(checker, nullptr);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    DirectoryCatalogueStorage storage(dir.path());
    const std::string id = RenderCatalogue::newEntryId();

    const RectI bounds(0, 0, 8, 4);
    ImagePtr shown = std::make_shared<Image>(ImageLayerDesc::getRGBAComponents(), RectD(0., 0., 8., 4.), bounds, 0, 1., eImageBitDepthFloat, eImageFieldingOrderNone, false);
    shown->fill(bounds, 0.25f, 0.5f, 0.75f, 1.f);

    RenderCatalogueCapture::SnapRequest request;
    request.node = checker;
    request.frame = 1.;
    request.shown = shown;
    // Taller than what was rendered so far: the rows not reached yet stay empty.
    request.shownFormat = RectI(0, 0, 8, 6);
    request.shownPixelAspectRatio = 1.;
    request.shownIncomplete = true;
    const RenderCatalogueCapture::SnapResult result = RenderCatalogueCapture::snapImageInput(request, storage, id);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.incomplete);
    EXPECT_EQ(result.width, 8);
    EXPECT_EQ(result.height, 6);
    ASSERT_EQ(result.layers.size(), 1u);
    EXPECT_EQ(result.layers.front(), ImageLayerDesc::getRGBAComponents().getLayerID());

    RenderCatalogueCapture::ImageData image;
    std::string error;
    ASSERT_TRUE(RenderCatalogueCapture::readImageFile(storage.absolutePath(CatalogueEntry::imageMember(id)), &image, &error)) << error;
    EXPECT_EQ(image.window.width(), 8);
    EXPECT_EQ(image.window.height(), 6);
    ASSERT_EQ(image.planes.size(), 1u);
    const std::vector<float>& pixels = image.planes[0].pixels;
    ASSERT_EQ(pixels.size(), std::size_t(8 * 6 * 4));
    int covered = 0;
    int empty = 0;
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        if (pixels[i + 3] == 1.f) {
            ++covered;
            EXPECT_NEAR(pixels[i], 0.25f, 1e-6f);
            EXPECT_NEAR(pixels[i + 1], 0.5f, 1e-6f);
            EXPECT_NEAR(pixels[i + 2], 0.75f, 1e-6f);
        } else if ((pixels[i] == 0.f) && (pixels[i + 3] == 0.f)) {
            ++empty;
        }
    }
    EXPECT_EQ(covered, 8 * 4);
    EXPECT_EQ(empty, 8 * 2);

    request.shownIncomplete = false;
    const RenderCatalogueCapture::SnapResult finished = RenderCatalogueCapture::snapImageInput(request, storage, RenderCatalogue::newEntryId());
    ASSERT_TRUE(finished.ok) << finished.error;
    EXPECT_FALSE(finished.incomplete);
}

// A finished viewer image that holds only part of its region of definition, as a zoomed-in viewer
// keeps, or that was drawn at a reduced level, is flagged incomplete.
TEST_F(RenderCatalogueCaptureTest, SnapFlagsACroppedOrReducedShownImageIncomplete)
{
    NodePtr checker = checkerBoard();
    ASSERT_NE(checker, nullptr);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    DirectoryCatalogueStorage storage(dir.path());

    const RectI bounds(0, 0, 8, 4);
    ImagePtr shown = std::make_shared<Image>(ImageLayerDesc::getRGBAComponents(), RectD(0., 0., 8., 4.), bounds, 0, 1., eImageBitDepthFloat, eImageFieldingOrderNone, false);
    shown->fill(bounds, 0.25f, 0.5f, 0.75f, 1.f);

    RenderCatalogueCapture::SnapRequest request;
    request.node = checker;
    request.frame = 1.;
    request.shown = shown;
    request.shownFormat = RectI(0, 0, 8, 6);
    request.shownPixelAspectRatio = 1.;
    request.shownIncomplete = false;

    request.shownRoD = RectI(0, 0, 8, 4);
    const RenderCatalogueCapture::SnapResult whole = RenderCatalogueCapture::snapImageInput(request, storage, RenderCatalogue::newEntryId());
    ASSERT_TRUE(whole.ok) << whole.error;
    EXPECT_FALSE(whole.incomplete);

    request.shownRoD = RectI(-2, 0, 8, 6);
    const RenderCatalogueCapture::SnapResult cropped = RenderCatalogueCapture::snapImageInput(request, storage, RenderCatalogue::newEntryId());
    ASSERT_TRUE(cropped.ok) << cropped.error;
    EXPECT_TRUE(cropped.incomplete);

    request.shownRoD = RectI(0, 0, 8, 4);
    request.shownMipmapLevel = 1;
    const RenderCatalogueCapture::SnapResult reduced = RenderCatalogueCapture::snapImageInput(request, storage, RenderCatalogue::newEntryId());
    ASSERT_TRUE(reduced.ok) << reduced.error;
    EXPECT_TRUE(reduced.incomplete);
}

TEST_F(RenderCatalogueCaptureTest, AbortLeavesNoFiles)
{
    NodePtr checker = checkerBoard();
    ASSERT_NE(checker, nullptr);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    CatalogueStoragePtr storage = std::make_shared<DirectoryCatalogueStorage>(dir.path());
    const std::string id = RenderCatalogue::newEntryId();

    RenderCatalogueCapture::SnapRequest request;
    request.node = checker;
    request.frame = 1.;
    request.abortInfo = AbortableRenderInfo::create(true, 0);
    request.abortInfo->setAborted();
    const RenderCatalogueCapture::SnapResult result = RenderCatalogueCapture::snapImageInput(request, *storage, id);
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(result.aborted);
    EXPECT_FALSE(storage->exists(CatalogueEntry::imageMember(id)));
    EXPECT_FALSE(storage->exists(CatalogueEntry::thumbnailMember(id)));

    RenderCatalogueCapture::SnapRequest pooled;
    pooled.node = checker;
    pooled.frame = 1.;
    bool called = false;
    RenderCatalogueCapture::SnapJobPtr job = RenderCatalogueCapture::startSnap(pooled, storage, id, [&called](const RenderCatalogueCapture::SnapResult&) {
        called = true;
    });
    job->abort();
    const RenderCatalogueCapture::SnapResult pooledResult = job->wait();
    EXPECT_TRUE(called);
    if (!pooledResult.ok) {
        EXPECT_TRUE(pooledResult.aborted) << pooledResult.error;
    }
    EXPECT_EQ(QFileInfo::exists(storage->absolutePath(CatalogueEntry::imageMember(id))), pooledResult.ok);
    const QStringList left = QDir(storage->absolutePath(id)).entryList(QStringList() << QString::fromUtf8("*.partial"), QDir::Files);
    EXPECT_TRUE(left.isEmpty());
}

TEST_F(RenderCatalogueCaptureTest, PooledSnapCompletes)
{
    NodePtr checker = checkerBoard();
    ASSERT_NE(checker, nullptr);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    CatalogueStoragePtr storage = std::make_shared<DirectoryCatalogueStorage>(dir.path());
    const std::string id = RenderCatalogue::newEntryId();
    RenderCatalogueCapture::SnapRequest request;
    request.node = checker;
    request.frame = 1.;
    RenderCatalogueCapture::SnapJobPtr job = RenderCatalogueCapture::startSnap(request, storage, id, std::function<void(const RenderCatalogueCapture::SnapResult&)>());
    const RenderCatalogueCapture::SnapResult result = job->wait();
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(storage->exists(CatalogueEntry::imageMember(id)));
    EXPECT_TRUE(storage->exists(CatalogueEntry::thumbnailMember(id)));
}

namespace {

// A width x height snapshot with RGBA and a one-channel mask layer, stored as entry id of storage.
CatalogueEntry
storeTwoLayerSnapshot(CatalogueStorage& storage,
                      int width,
                      int height)
{
    RenderCatalogueCapture::ImageData image;
    image.window = RectI(0, 0, width, height);
    image.format = image.window;
    RenderCatalogueCapture::ImagePlane colour;
    colour.layerId = ImageLayerDesc::getRGBAComponents().getLayerID();
    colour.channels = { "R", "G", "B", "A" };
    RenderCatalogueCapture::ImagePlane mask;
    mask.layerId = "mask";
    mask.channels = { "A" };
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            colour.pixels.push_back((float)x / (float)width);
            colour.pixels.push_back((float)y / (float)height);
            colour.pixels.push_back(0.25f);
            colour.pixels.push_back(1.f);
            mask.pixels.push_back((x < width / 2) ? 1.f : 0.f);
        }
    }
    image.planes.push_back(colour);
    image.planes.push_back(mask);

    CatalogueEntry entry;
    entry.id = RenderCatalogue::newEntryId();
    std::string error;
    EXPECT_TRUE(RenderCatalogueCapture::storeImage(storage, entry.id, image, ProjectColorManagement::DisplayProcessorPtr(), &error)) << error;
    entry.imagePath = CatalogueEntry::imageMember(entry.id);
    entry.thumbnailPath = CatalogueEntry::thumbnailMember(entry.id);
    entry.width = width;
    entry.height = height;

    return entry;
}

} // anon namespace

TEST_F(RenderCatalogueCaptureTest, ExportKeepsEveryLayerInExr)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    DirectoryCatalogueStorage storage(dir.filePath(QString::fromUtf8("catalogue")));
    const CatalogueEntry entry = storeTwoLayerSnapshot(storage, 40, 30);

    const QString target = dir.filePath(QString::fromUtf8("export.exr"));
    std::string error;
    ASSERT_TRUE(RenderCatalogueCapture::exportSnapshot(storage, entry, target, ProjectColorManagement::DisplayProcessorPtr(), &error)) << error;
    RenderCatalogueCapture::ImageData image;
    ASSERT_TRUE(RenderCatalogueCapture::readImageFile(target, &image, &error)) << error;
    EXPECT_EQ(image.window.width(), 40);
    EXPECT_EQ(image.window.height(), 30);
    ASSERT_EQ(image.planes.size(), 2u);
    EXPECT_EQ(image.planes[1].layerId, "mask");
}

TEST_F(RenderCatalogueCaptureTest, ExportPngIsRgbaOfTheSourceSize)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    DirectoryCatalogueStorage storage(dir.filePath(QString::fromUtf8("catalogue")));
    const CatalogueEntry entry = storeTwoLayerSnapshot(storage, 40, 30);

    const QString target = dir.filePath(QString::fromUtf8("export.png"));
    std::string error;
    ASSERT_TRUE(RenderCatalogueCapture::exportSnapshot(storage, entry, target, ProjectColorManagement::DisplayProcessorPtr(), &error)) << error;
    RenderCatalogueCapture::ImageData image;
    ASSERT_TRUE(RenderCatalogueCapture::readImageFile(target, &image, &error)) << error;
    EXPECT_EQ(image.window.width(), 40);
    EXPECT_EQ(image.window.height(), 30);
    ASSERT_EQ(image.planes.size(), 1u);
    EXPECT_EQ(image.planes[0].channels.size(), 4u);
    const QStringList left = QDir(dir.path()).entryList(QStringList() << QString::fromUtf8("*.partial*"), QDir::Files);
    EXPECT_TRUE(left.isEmpty());
}

TEST_F(RenderCatalogueCaptureTest, ExportRefusesAnUnwritableExtension)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    DirectoryCatalogueStorage storage(dir.filePath(QString::fromUtf8("catalogue")));
    const CatalogueEntry entry = storeTwoLayerSnapshot(storage, 8, 8);

    const QString target = dir.filePath(QString::fromUtf8("export.notaformat"));
    std::string error;
    EXPECT_FALSE(RenderCatalogueCapture::exportSnapshot(storage, entry, target, ProjectColorManagement::DisplayProcessorPtr(), &error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(QFileInfo::exists(target));
}
