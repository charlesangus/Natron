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
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QBuffer>
#include <QByteArray>
#include <QColor>
#include <QImage>
#include <QItemSelectionModel>
#include <QSignalSpy>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>

#include <exiv2/exiv2.hpp>
#include <unistd.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoTakes.h"
#include "Engine/Settings.h"
#include "Gui/PhotoLibraryModel.h"

NATRON_NAMESPACE_USING

namespace {

constexpr int kImages = 1000;
constexpr int kWithPreview = 50;

QByteArray
jpegBytes(int w, int h)
{
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(Qt::blue);
    QByteArray data;
    QBuffer buffer(&data);
    buffer.open(QIODevice::WriteOnly);
    img.save(&buffer, "JPEG", 90);
    return data;
}

class PhotoLibraryModelTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        std::string tmpl = (std::filesystem::temp_directory_path() / "natron_photolib_XXXXXX").string();
        ASSERT_TRUE(mkdtemp(&tmpl[0]) != nullptr);
        _dir = tmpl;
        _lib = _dir / "lib";
        std::filesystem::create_directories(_lib);
        ASSERT_EQ("", _catalog.create((_dir / "lib.ntcat").string()));

        PhotoCatalog::ImageWriter writer(_catalog);
        ASSERT_EQ("", writer.begin());
        for (int i = 0; i < kImages; ++i) {
            PhotoCatalog::ImageRecord record;
            record.folder = _lib.string();
            record.filename = name(i);
            bool inserted = false;
            ASSERT_EQ("", writer.insert(record, &inserted));
        }
        PhotoCatalog::ImageRecord other;
        other.folder = (_dir / "other").string();
        other.filename = "o.jpg";
        bool inserted = false;
        ASSERT_EQ("", writer.insert(other, &inserted));
        ASSERT_EQ("", writer.commit());

        for (int i = 0; i < kWithPreview; ++i) {
            writeJpegWithPreview((_lib / name(i)).string());
        }
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove_all(_dir, ec);
    }

    static std::string name(int i)
    {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "img%04d.jpg", i);
        return buf;
    }

    static void writeJpegWithPreview(const std::string& path)
    {
        const QByteArray main = jpegBytes(8, 6);
        {
            std::ofstream out(path, std::ios::binary);
            out.write(main.constData(), main.size());
        }
        const QByteArray thumb = jpegBytes(160, 90);
        Exiv2::Image::UniquePtr image = Exiv2::ImageFactory::open(path);
        image->readMetadata();
        Exiv2::ExifThumb exifThumb(image->exifData());
        exifThumb.setJpegThumbnail(reinterpret_cast<const Exiv2::byte*>(thumb.constData()), static_cast<size_t>(thumb.size()));
        image->writeMetadata();
    }

    static bool waitFor(const std::function<bool()>& done, int timeoutMs = 20000)
    {
        for (int waited = 0; waited < timeoutMs && !done(); waited += 10) {
            QTest::qWait(10);
        }
        return done();
    }

    /// The model reads the catalog on a worker, so its rows are only final once that settles.
    static bool settled(PhotoLibraryModel& model)
    {
        return waitFor([&] { return !model.isLoading(); });
    }

    std::filesystem::path _dir;
    std::filesystem::path _lib;
    PhotoCatalog _catalog;
};

} // namespace

TEST_F(PhotoLibraryModelTest, ThousandRowsPopulateUnderOneSecond)
{
    PhotoLibraryModel model;
    const auto start = std::chrono::steady_clock::now();
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    EXPECT_EQ(kImages + 1, model.rowCount());
    EXPECT_LT(seconds, 1.) << "populate took " << seconds << " s";
    EXPECT_EQ("", model.lastError().toStdString());
    EXPECT_EQ(QString::fromStdString(name(0)), model.data(model.index(0), PhotoLibraryModel::FileNameRole).toString());
    EXPECT_EQ(QString::fromStdString((_lib / name(0)).string()), model.data(model.index(0), PhotoLibraryModel::PathRole).toString());
    EXPECT_EQ(0, model.requestedThumbnailCount());
}

TEST_F(PhotoLibraryModelTest, OnlyRequestedRowsLoadTheirThumbnails)
{
    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));
    for (int i = 0; i < kWithPreview; ++i) {
        const QVariant placeholder = model.data(model.index(i), Qt::DecorationRole);
        EXPECT_TRUE(placeholder.canConvert<QPixmap>());
    }
    ASSERT_TRUE(waitFor([&] { return model.loadedThumbnailCount() == kWithPreview; })) << model.loadedThumbnailCount();
    QTest::qWait(100);
    EXPECT_EQ(kWithPreview, model.requestedThumbnailCount());
    EXPECT_EQ(kWithPreview, model.decodeCount());
    EXPECT_EQ(kWithPreview, model.loadedThumbnailCount());

    PhotoCatalog::ThumbnailData stored;
    bool found = false;
    std::vector<PhotoCatalog::ImageRow> rows;
    ASSERT_EQ("", _catalog.listImages(0, true, &rows));
    ASSERT_EQ("", _catalog.thumbnail(rows[0].id, 0, PhotoThumbnailRenderer::kLongEdge, &stored, &found));
    EXPECT_TRUE(found);
    ASSERT_EQ("", _catalog.thumbnail(rows[kWithPreview].id, 0, PhotoThumbnailRenderer::kLongEdge, &stored, &found));
    EXPECT_FALSE(found);

    const QPixmap loaded = model.data(model.index(0), Qt::DecorationRole).value<QPixmap>();
    EXPECT_EQ(160, loaded.width());
    EXPECT_EQ(kWithPreview, model.requestedThumbnailCount()) << "a loaded row asks for nothing more";
}

TEST_F(PhotoLibraryModelTest, StoredThumbnailsLoadWithoutDecoding)
{
    {
        PhotoLibraryModel first;
        first.setCatalog(&_catalog);
        ASSERT_TRUE(settled(first));
        for (int i = 0; i < 5; ++i) {
            first.data(first.index(i), Qt::DecorationRole);
        }
        ASSERT_TRUE(waitFor([&] { return first.loadedThumbnailCount() == 5; }));
    }
    PhotoLibraryModel second;
    second.setCatalog(&_catalog);
    ASSERT_TRUE(settled(second));
    for (int i = 0; i < 5; ++i) {
        second.data(second.index(i), Qt::DecorationRole);
    }
    ASSERT_TRUE(waitFor([&] { return second.loadedThumbnailCount() == 5; }));
    EXPECT_EQ(0, second.decodeCount());
}

TEST_F(PhotoLibraryModelTest, UndecodableStoredThumbnailFallsBackToTheFile)
{
    std::vector<PhotoCatalog::ImageRow> rows;
    ASSERT_EQ("", _catalog.listImages(0, true, &rows));
    {
        PhotoLibraryModel first;
        first.setCatalog(&_catalog);
        ASSERT_TRUE(settled(first));
        first.data(first.index(0), Qt::DecorationRole);
        ASSERT_TRUE(waitFor([&] { return first.loadedThumbnailCount() == 1; }));
    }
    PhotoCatalog::ThumbnailData stored;
    bool found = false;
    ASSERT_EQ("", _catalog.thumbnail(rows[0].id, 0, PhotoThumbnailRenderer::kLongEdge, &stored, &found));
    ASSERT_TRUE(found);
    ASSERT_EQ("", _catalog.storeThumbnail(rows[0].id, 0, PhotoThumbnailRenderer::kLongEdge, stored.sourceKey, "not an image"));

    PhotoLibraryModel second;
    second.setCatalog(&_catalog);
    ASSERT_TRUE(settled(second));
    second.data(second.index(0), Qt::DecorationRole);
    ASSERT_TRUE(waitFor([&] { return second.loadedThumbnailCount() == 1; }));
    EXPECT_EQ(1, second.decodeCount());
    EXPECT_EQ(160, second.data(second.index(0), Qt::DecorationRole).value<QPixmap>().width());
}

TEST_F(PhotoLibraryModelTest, ThumbnailsWaitWhileTheCatalogIsBusyWithoutAnError)
{
    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));
    {
        PhotoCatalog::ImportLease lease(_catalog);
        ASSERT_TRUE(lease.ok());
        model.data(model.index(0), Qt::DecorationRole);
        QTest::qWait(100);
        EXPECT_EQ(0, model.loadedThumbnailCount());
        EXPECT_EQ(0, model.decodeCount());
        EXPECT_EQ("", model.lastError().toStdString());
    }
    model.refresh();
    ASSERT_TRUE(settled(model));
    model.data(model.index(0), Qt::DecorationRole);
    ASSERT_TRUE(waitFor([&] { return model.loadedThumbnailCount() == 1; }));
}

TEST_F(PhotoLibraryModelTest, ImagesWithoutAnEmbeddedPreviewAreDecodedDirectly)
{
    const int jpegRow = kWithPreview + 10;
    const int pngRow = kWithPreview + 11;
    QImage big(2000, 1500, QImage::Format_RGB32);
    big.fill(Qt::red);
    ASSERT_TRUE(big.save(QString::fromStdString((_lib / name(jpegRow)).string()), "JPEG", 90));
    ASSERT_TRUE(big.scaled(300, 200).save(QString::fromStdString((_lib / name(pngRow)).string()), "PNG"));

    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));
    model.data(model.index(jpegRow), Qt::DecorationRole);
    model.data(model.index(pngRow), Qt::DecorationRole);
    ASSERT_TRUE(waitFor([&] { return model.loadedThumbnailCount() == 2; })) << model.loadedThumbnailCount();

    const QPixmap jpeg = model.data(model.index(jpegRow), Qt::DecorationRole).value<QPixmap>();
    EXPECT_FALSE(jpeg.isNull());
    EXPECT_EQ(PhotoThumbnailRenderer::kLongEdge, std::max(jpeg.width(), jpeg.height()));
    const QPixmap png = model.data(model.index(pngRow), Qt::DecorationRole).value<QPixmap>();
    EXPECT_EQ(300, png.width());
    EXPECT_EQ(200, png.height());

    std::vector<PhotoCatalog::ImageRow> rows;
    ASSERT_EQ("", _catalog.listImages(0, true, &rows));
    PhotoCatalog::ThumbnailData stored;
    bool found = false;
    ASSERT_EQ("", _catalog.thumbnail(rows[jpegRow].id, 0, PhotoThumbnailRenderer::kLongEdge, &stored, &found));
    ASSERT_TRUE(found);
    EXPECT_EQ(0u, stored.sourceKey.rfind("image:", 0));
}

TEST_F(PhotoLibraryModelTest, AnImageWithoutAFileStaysAPlaceholder)
{
    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));
    const int row = kWithPreview + 3;
    model.data(model.index(row), Qt::DecorationRole);
    ASSERT_TRUE(waitFor([&] { return model.decodeCount() == 1; }));
    QTest::qWait(100);
    EXPECT_EQ(0, model.loadedThumbnailCount());
    model.data(model.index(row), Qt::DecorationRole);
    QTest::qWait(50);
    EXPECT_EQ(1, model.requestedThumbnailCount()) << "a failed decode is not retried";
}

TEST_F(PhotoLibraryModelTest, RatingChangeEmitsOneDataChanged)
{
    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));
    const int row = 7;
    const std::int64_t id = model.data(model.index(row), PhotoLibraryModel::ImageIdRole).toLongLong();

    QSignalSpy spy(&model, &QAbstractItemModel::dataChanged);
    ASSERT_EQ("", _catalog.setRating(PhotoCatalog::ItemKind::eImage, { id }, 3));
    ASSERT_TRUE(spy.wait(2000));
    QTest::qWait(50);
    ASSERT_EQ(1, spy.count());
    EXPECT_EQ(row, spy.at(0).at(0).value<QModelIndex>().row());
    EXPECT_EQ(row, spy.at(0).at(1).value<QModelIndex>().row());
    EXPECT_EQ(3, model.data(model.index(row), PhotoLibraryModel::RatingRole).toInt());

    spy.clear();
    ASSERT_EQ("", _catalog.setPick(PhotoCatalog::ItemKind::eImage, { id }, -1));
    ASSERT_TRUE(spy.wait(2000));
    EXPECT_EQ(-1, model.data(model.index(row), PhotoLibraryModel::PickRole).toInt());
}

TEST_F(PhotoLibraryModelTest, StacksExpandIntoTakeRowsWithTheirOwnRatings)
{
    std::vector<PhotoCatalog::ImageRow> rows;
    ASSERT_EQ("", _catalog.listImages(0, true, &rows));
    const std::int64_t id = rows[2].id;
    std::int64_t mainTake = 0;
    std::int64_t bwTake = 0;
    ASSERT_EQ("", _catalog.setTakeLatestVersion(id, "", 1, &mainTake));
    ASSERT_EQ("", _catalog.setTakeLatestVersion(id, "bw", 2, &bwTake));

    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));
    EXPECT_EQ(2, model.data(model.index(2), PhotoLibraryModel::TakeCountRole).toInt());
    EXPECT_EQ(-1, model.data(model.index(2), PhotoLibraryModel::TakeIdRole).toLongLong());

    QSignalSpy inserted(&model, &QAbstractItemModel::rowsInserted);
    model.setStackExpanded(id, true);
    ASSERT_EQ(1, inserted.count());
    EXPECT_EQ(kImages + 3, model.rowCount());
    EXPECT_EQ(5, model.rowOfImage(rows[3].id));
    EXPECT_EQ(4, model.rowOfTake(bwTake));
    EXPECT_EQ(QString(), model.data(model.index(3), PhotoLibraryModel::TakeNameRole).toString());
    EXPECT_EQ(QStringLiteral("bw"), model.data(model.index(4), PhotoLibraryModel::TakeNameRole).toString());
    EXPECT_EQ(1, model.data(model.index(3), PhotoLibraryModel::TakeVersionRole).toInt());
    EXPECT_EQ(2, model.data(model.index(4), PhotoLibraryModel::TakeVersionRole).toInt());
    EXPECT_EQ(0, model.data(model.index(2), PhotoLibraryModel::TakeVersionRole).toInt());

    QSignalSpy spy(&model, &QAbstractItemModel::dataChanged);
    ASSERT_EQ("", _catalog.setRating(PhotoCatalog::ItemKind::eTake, { bwTake }, 4));
    ASSERT_TRUE(spy.wait(2000));
    QTest::qWait(50);
    ASSERT_EQ(1, spy.count());
    EXPECT_EQ(4, spy.at(0).at(0).value<QModelIndex>().row());
    EXPECT_EQ(4, model.data(model.index(4), PhotoLibraryModel::RatingRole).toInt());
    EXPECT_EQ(0, model.data(model.index(3), PhotoLibraryModel::RatingRole).toInt());
    EXPECT_EQ(0, model.data(model.index(2), PhotoLibraryModel::RatingRole).toInt());

    model.setStackExpanded(id, false);
    EXPECT_EQ(kImages + 1, model.rowCount());
    EXPECT_EQ(-1, model.rowOfTake(bwTake));
}

TEST_F(PhotoLibraryModelTest, AVersionBumpKeepsTheTakeTileSelected)
{
    std::vector<PhotoCatalog::ImageRow> rows;
    ASSERT_EQ("", _catalog.listImages(0, true, &rows));
    const std::int64_t id = rows[2].id;
    std::int64_t mainTake = 0;
    ASSERT_EQ("", _catalog.setTakeLatestVersion(id, "", 1, &mainTake));

    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));
    model.setStackExpanded(id, true);
    const int takeRow = model.rowOfTake(mainTake);
    ASSERT_EQ(3, takeRow);

    QItemSelectionModel selection(&model);
    selection.setCurrentIndex(model.index(takeRow), QItemSelectionModel::ClearAndSelect);
    ASSERT_TRUE(selection.isSelected(model.index(takeRow)));

    QSignalSpy removed(&model, &QAbstractItemModel::rowsRemoved);
    QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
    ASSERT_EQ("", _catalog.setTakeLatestVersion(id, "", 2, nullptr, true));
    ASSERT_TRUE(waitFor([&] { return model.data(model.index(takeRow), PhotoLibraryModel::TakeVersionRole).toInt() == 2; }));
    EXPECT_EQ(0, removed.count());
    EXPECT_GE(changed.count(), 1);
    EXPECT_EQ(mainTake, model.data(model.index(takeRow), PhotoLibraryModel::TakeIdRole).toLongLong());
    EXPECT_TRUE(selection.isSelected(model.index(takeRow)));
    EXPECT_EQ(takeRow, selection.currentIndex().row());

    std::int64_t bwTake = 0;
    ASSERT_EQ("", _catalog.setTakeLatestVersion(id, "bw", 1, &bwTake));
    ASSERT_TRUE(waitFor([&] { return model.rowOfTake(bwTake) >= 0; }));
    EXPECT_EQ(kImages + 3, model.rowCount());
    EXPECT_EQ(takeRow, model.rowOfTake(mainTake));
    EXPECT_EQ(takeRow + 1, model.rowOfTake(bwTake));
    EXPECT_EQ(takeRow + 2, model.rowOfImage(rows[3].id));
    int mainRows = 0;
    int bwRows = 0;
    for (int r = 0; r < model.rowCount(); ++r) {
        const std::int64_t take = model.data(model.index(r), PhotoLibraryModel::TakeIdRole).toLongLong();
        mainRows += take == mainTake ? 1 : 0;
        bwRows += take == bwTake ? 1 : 0;
    }
    EXPECT_EQ(1, mainRows);
    EXPECT_EQ(1, bwRows);
}

TEST_F(PhotoLibraryModelTest, ATakeNamedMainIsNotTheMainTake)
{
    std::vector<PhotoCatalog::ImageRow> rows;
    ASSERT_EQ("", _catalog.listImages(0, true, &rows));
    const std::int64_t id = rows[2].id;
    std::int64_t mainTake = 0;
    std::int64_t namedMain = 0;
    ASSERT_EQ("", _catalog.setTakeLatestVersion(id, "", 1, &mainTake));
    ASSERT_EQ("", _catalog.setTakeLatestVersion(id, "main", 3, &namedMain));

    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));
    model.setStackExpanded(id, true);
    const int mainRow = model.rowOfTake(mainTake);
    const int namedRow = model.rowOfTake(namedMain);
    ASSERT_GE(mainRow, 0);
    ASSERT_GE(namedRow, 0);
    EXPECT_EQ(QString(), model.data(model.index(mainRow), PhotoLibraryModel::TakeNameRole).toString());
    EXPECT_EQ(QStringLiteral("main"), model.data(model.index(namedRow), PhotoLibraryModel::TakeNameRole).toString());
    EXPECT_EQ(1, model.data(model.index(mainRow), PhotoLibraryModel::TakeVersionRole).toInt());
    EXPECT_EQ(3, model.data(model.index(namedRow), PhotoLibraryModel::TakeVersionRole).toInt());
}

TEST_F(PhotoLibraryModelTest, TheTakeRendererLeavesTheCatalogAloneDuringALoad)
{
    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    EXPECT_TRUE(model.isLoading());
    EXPECT_TRUE(model.thumbnailRenderer().catalogHeld());
    ASSERT_TRUE(settled(model));
    EXPECT_FALSE(model.thumbnailRenderer().catalogHeld());

    model.holdThumbnailReads(true);
    EXPECT_TRUE(model.thumbnailRenderer().catalogHeld());
    model.holdThumbnailReads(false);
    EXPECT_FALSE(model.thumbnailRenderer().catalogHeld());

    model.refresh();
    EXPECT_TRUE(model.thumbnailRenderer().catalogHeld());
    ASSERT_TRUE(settled(model));
    EXPECT_FALSE(model.thumbnailRenderer().catalogHeld());
}

TEST_F(PhotoLibraryModelTest, ATakeRequestDuringALoadWaitsForItAndLeavesItRunning)
{
    std::vector<PhotoCatalog::ImageRow> images;
    ASSERT_EQ("", _catalog.listImages(0, true, &images));
    ASSERT_FALSE(images.empty());
    const std::int64_t imageId = images[0].id;

    PhotoLibraryModel model;
    QSignalSpy loaded(&model, &PhotoLibraryModel::loaded);
    int answers = 0;
    int answersDuringALoad = 0;
    // The image has no take, so a request is answered as soon as the renderer reads the catalog.
    QObject::connect(&model.thumbnailRenderer(), &PhotoThumbnailRenderer::thumbnailFailed, &model, [&](qlonglong, qlonglong, const QString&, bool) {
        ++answers;
        if (model.isLoading()) {
            ++answersDuringALoad;
        }
    });

    model.setCatalog(&_catalog);
    ASSERT_TRUE(model.isLoading());
    model.thumbnailRenderer().request(imageId, PhotoThumbnailRenderer::kDefaultTake);
    ASSERT_TRUE(settled(model));
    EXPECT_EQ(1, loaded.count());
    EXPECT_TRUE(waitFor([&] { return answers == 1; }));
    EXPECT_EQ(0, answersDuringALoad);

    model.refresh();
    ASSERT_TRUE(model.isLoading());
    model.thumbnailRenderer().request(imageId, PhotoThumbnailRenderer::kDefaultTake);
    ASSERT_TRUE(settled(model));
    EXPECT_EQ(2, loaded.count());
    EXPECT_TRUE(waitFor([&] { return answers == 2; }));
    EXPECT_EQ(0, answersDuringALoad);
}

TEST_F(PhotoLibraryModelTest, FolderFilterNarrowsTheRows)
{
    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));
    std::vector<PhotoCatalog::FolderRow> folders;
    ASSERT_EQ("", _catalog.listFolders(&folders));
    std::int64_t otherId = 0;
    for (const PhotoCatalog::FolderRow& f : folders) {
        if (f.path == (_dir / "other").string()) {
            otherId = f.id;
        }
    }
    ASSERT_NE(0, otherId);
    model.setFolderFilter(otherId, false);
    ASSERT_TRUE(settled(model));
    EXPECT_EQ(1, model.rowCount());
    model.setFolderFilter(0, true);
    ASSERT_TRUE(settled(model));
    EXPECT_EQ(kImages + 1, model.rowCount());
}

TEST_F(PhotoLibraryModelTest, ANewerFilterSupersedesTheLoadInFlight)
{
    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));
    QSignalSpy loaded(&model, &PhotoLibraryModel::loaded);
    for (int i = 0; i < 20; ++i) {
        PhotoFilter filter;
        filter.text = name(i);
        model.setFilter(filter);
    }
    ASSERT_TRUE(settled(model));
    // Only the last filter's rows ever reach the view; the earlier loads were dropped.
    EXPECT_EQ(1, loaded.count());
    ASSERT_EQ(1, model.rowCount());
    EXPECT_EQ(QString::fromStdString(name(19)), model.data(model.index(0), PhotoLibraryModel::FileNameRole).toString());
}

TEST_F(PhotoLibraryModelTest, OnlyChangesToTheShownCollectionReloadIt)
{
    std::vector<PhotoCatalog::ImageRow> images;
    ASSERT_EQ("", _catalog.listImages(0, true, &images));
    std::int64_t shown = 0;
    std::int64_t other = 0;
    ASSERT_EQ("", _catalog.createCollection(0, "shown", PhotoCatalog::CollectionKind::eManual, &shown));
    ASSERT_EQ("", _catalog.createCollection(0, "other", PhotoCatalog::CollectionKind::eManual, &other));
    ASSERT_EQ("", _catalog.addToCollection(shown, { images[0].id }));

    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    PhotoCatalog::QueryScope scope;
    scope.kind = PhotoCatalog::QueryScope::Kind::eCollection;
    scope.id = shown;
    model.setScope(scope);
    ASSERT_TRUE(settled(model));
    ASSERT_EQ(1, model.rowCount());

    QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
    ASSERT_EQ("", _catalog.addToCollection(other, { images[1].id }));
    ASSERT_EQ("", _catalog.renameCollection(other, "renamed"));
    QTest::qWait(100);
    ASSERT_TRUE(settled(model));
    EXPECT_EQ(0, resets.count());

    ASSERT_EQ("", _catalog.addToCollection(shown, { images[1].id }));
    ASSERT_TRUE(waitFor([&] { return resets.count() > 0; }));
    ASSERT_TRUE(settled(model));
    EXPECT_EQ(2, model.rowCount());
}

TEST_F(PhotoLibraryModelTest, StacksToggledDuringALoadKeepTheirState)
{
    std::vector<PhotoCatalog::ImageRow> rows;
    ASSERT_EQ("", _catalog.listImages(0, true, &rows));
    const std::int64_t collapsing = rows[2].id;
    const std::int64_t expanding = rows[5].id;
    std::int64_t collapsingTake = 0;
    std::int64_t expandingTake = 0;
    ASSERT_EQ("", _catalog.setTakeLatestVersion(collapsing, "bw", 1, &collapsingTake));
    ASSERT_EQ("", _catalog.setTakeLatestVersion(expanding, "bw", 1, &expandingTake));

    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));
    model.setStackExpanded(collapsing, true);
    ASSERT_NE(-1, model.rowOfTake(collapsingTake));

    // The load is handed the expanded set as it starts, and its rows cannot land before control
    // returns to the event loop.
    model.refresh();
    ASSERT_TRUE(model.isLoading());
    model.setStackExpanded(collapsing, false);
    model.setStackExpanded(expanding, true);
    ASSERT_TRUE(settled(model));

    EXPECT_FALSE(model.isStackExpanded(collapsing));
    EXPECT_EQ(-1, model.rowOfTake(collapsingTake));
    EXPECT_TRUE(model.isStackExpanded(expanding));
    EXPECT_EQ(model.rowOfImage(expanding) + 1, model.rowOfTake(expandingTake));
    EXPECT_EQ(kImages + 2, model.rowCount());
}

TEST_F(PhotoLibraryModelTest, ALoadWaitingToRetryStillReportsLoading)
{
    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));
    {
        PhotoCatalog::ImportLease lease(_catalog);
        ASSERT_TRUE(lease.ok());
        model.refresh();
        ASSERT_TRUE(waitFor([&] { return model.loadPending(); }));
        EXPECT_TRUE(model.isLoading());
    }
    ASSERT_TRUE(settled(model));
    EXPECT_FALSE(model.loadPending());
    EXPECT_EQ(kImages + 1, model.rowCount());
}

TEST_F(PhotoLibraryModelTest, DetachingWakesALoadWaitingForAnotherWorkerRead)
{
    PhotoLibraryModel model;
    model.setCatalog(&_catalog);
    ASSERT_TRUE(settled(model));

    std::promise<void> holding;
    std::promise<void> detached;
    std::shared_future<void> detachedFuture = detached.get_future().share();
    std::atomic<bool> otherGaveUp { false };
    std::thread other([this, &holding, detachedFuture, &otherGaveUp] {
        PhotoCatalog::PreemptibleReads reads(_catalog);
        PhotoCatalog::ImportLease lease(_catalog);
        holding.set_value();
        otherGaveUp = detachedFuture.wait_for(std::chrono::seconds(10)) != std::future_status::ready;
    });
    holding.get_future().wait();
    model.refresh();
    ASSERT_TRUE(model.isLoading());
    model.setCatalog(nullptr);
    detached.set_value();
    other.join();
    EXPECT_FALSE(otherGaveUp.load());
    EXPECT_FALSE(model.isLoading());
    EXPECT_EQ(0, model.rowCount());
}

namespace {

constexpr int kTakeImages = 3;
// Each image's main take and a "bw" take of the first.
constexpr int kTakes = kTakeImages + 1;
constexpr int kRenderTimeoutMs = 240000;

class PhotoLibraryBackgroundTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(_dir.isValid());
        const std::string folder = std::filesystem::canonical(_dir.path().toStdString()).string();
        _catalog = std::make_shared<PhotoCatalog>();
        ASSERT_EQ("", _catalog->create(folder + "/lib" + PhotoCatalog::extension()));
        {
            PhotoCatalog::ImageWriter writer(*_catalog);
            ASSERT_EQ("", writer.begin());
            for (int i = 0; i < kTakeImages; ++i) {
                const std::string fileName = "IMG_000" + std::to_string(i) + ".png";
                QImage image(16, 8, QImage::Format_RGB32);
                image.fill(QColor(128, 128, 128));
                ASSERT_TRUE(image.save(QString::fromStdString(folder + "/" + fileName)));
                PhotoCatalog::ImageRecord record;
                record.folder = folder;
                record.filename = fileName;
                bool inserted = false;
                ASSERT_EQ("", writer.insert(record, &inserted));
                _images.push_back(folder + "/" + fileName);
            }
            ASSERT_EQ("", writer.commit());
        }
        for (const std::string& path : _images) {
            std::int64_t imageId = 0;
            ASSERT_EQ("", _catalog->imageIdForPath(path, &imageId));
            ASSERT_NE(0, imageId);
            _imageIds.push_back(imageId);
            ASSERT_EQ("", createTake(*_catalog, imageId, "", std::string(), nullptr));
        }
        ASSERT_EQ("", createTake(*_catalog, _imageIds[0], "bw", std::string(), nullptr));
    }

    void TearDown() override
    {
        if (_app) {
            _app->setPhotoCatalog(std::shared_ptr<PhotoCatalog>());
        }
        waitForTakeRecords(10000);
    }

    static bool waitFor(const std::function<bool()>& done, int timeoutMs = 20000)
    {
        for (int waited = 0; waited < timeoutMs && !done(); waited += 10) {
            QTest::qWait(10);
        }
        return done();
    }

    /// Takes without a stored thumbnail, or -1 when the catalog cannot say.
    int missing()
    {
        std::vector<PhotoCatalog::TakeThumbnailWork> work;
        const std::string error = _catalog->takesNeedingThumbnail(0, 1000, &work);
        return error.empty() ? static_cast<int>(work.size()) : -1;
    }

    static void prepare(PhotoLibraryModel& model)
    {
        model.thumbnailRenderer().setBusyCheck([]() { return false; });
    }

    QTemporaryDir _dir;
    std::shared_ptr<PhotoCatalog> _catalog;
    std::vector<std::string> _images;
    std::vector<std::int64_t> _imageIds;
    AppInstancePtr _app;
};

} // namespace

TEST_F(PhotoLibraryBackgroundTest, TakesFillInWithoutTheirRowsBeingAskedFor)
{
    ASSERT_EQ(kTakes, missing());
    PhotoLibraryModel model;
    prepare(model);
    QSignalSpy changed(&model, &PhotoLibraryModel::backgroundChanged);
    int failures = 0;
    QString failure;
    QObject::connect(&model.thumbnailRenderer(), &PhotoThumbnailRenderer::thumbnailFailed, &model, [&](qlonglong, qlonglong, const QString& error) {
        ++failures;
        failure = error;
    });

    model.setCatalog(_catalog.get());
    ASSERT_TRUE(waitFor([&] { return !model.isLoading(); }));
    EXPECT_TRUE(waitFor([&] { return missing() == 0 || failures > 0; }, kRenderTimeoutMs)) << missing();
    EXPECT_EQ(0, failures) << failure.toStdString();
    EXPECT_EQ(0, missing());
    EXPECT_TRUE(waitFor([&] { return model.backgroundRemaining() == 0 && !model.backgroundScanActive(); }));
    EXPECT_GT(changed.count(), 0) << "the remaining count was reported as it changed";
    EXPECT_EQ(0, model.requestedThumbnailCount()) << "no row was asked for its decoration";

    model.setCatalog(nullptr);
}

TEST_F(PhotoLibraryBackgroundTest, ASavedTakeIsRenderedAgain)
{
    PhotoLibraryModel model;
    prepare(model);
    std::vector<std::pair<qlonglong, qlonglong>> ready;
    QObject::connect(&model.thumbnailRenderer(), &PhotoThumbnailRenderer::thumbnailReady, &model, [&](qlonglong imageId, qlonglong, qlonglong takeId, const QByteArray&) {
        ready.emplace_back(imageId, takeId);
    });
    model.setCatalog(_catalog.get());
    ASSERT_TRUE(waitFor([&] { return missing() == 0; }, kRenderTimeoutMs)) << missing();
    ASSERT_TRUE(waitFor([&] { return model.backgroundRemaining() == 0 && !model.backgroundScanActive(); }));

    _app = appPTR->getTopLevelInstance();
    ASSERT_TRUE(bool(_app));
    _app->setPhotoCatalog(_catalog);

    std::vector<PhotoCatalog::TakeRow> takes;
    ASSERT_EQ("", _catalog->takesOfImage(_imageIds[0], &takes));
    std::int64_t bwTakeId = 0;
    for (const PhotoCatalog::TakeRow& take : takes) {
        if (take.name == "bw") {
            bwTakeId = take.id;
        }
    }
    ASSERT_NE(0, bwTakeId);

    // Its stack is collapsed, so it has no row and comes back as background work.
    TakeName bw;
    bw.imagePath = _images[0];
    bw.take = "bw";
    bw.version = 1;
    ready.clear();
    ASSERT_EQ("", recordTakeSaved(_app, bw));
    EXPECT_EQ(1, missing()) << "the save dropped its thumbnail";
    EXPECT_TRUE(waitFor([&] { return missing() == 0; }, kRenderTimeoutMs)) << missing();
    EXPECT_TRUE(std::find(ready.begin(), ready.end(), std::make_pair(qlonglong(_imageIds[0]), qlonglong(bwTakeId))) != ready.end());

    // The main take is the one its image row shows.
    TakeName mainTake;
    mainTake.imagePath = _images[1];
    mainTake.version = 1;
    ready.clear();
    ASSERT_EQ("", recordTakeSaved(_app, mainTake));
    EXPECT_EQ(1, missing());
    EXPECT_TRUE(waitFor([&] { return missing() == 0; }, kRenderTimeoutMs)) << missing();
    bool mainReady = false;
    for (const std::pair<qlonglong, qlonglong>& entry : ready) {
        mainReady = mainReady || entry.first == _imageIds[1];
    }
    EXPECT_TRUE(mainReady);
    EXPECT_EQ(0, model.requestedThumbnailCount());

    model.setCatalog(nullptr);
}

TEST_F(PhotoLibraryBackgroundTest, ASaveReachesAModelAfterAnotherModelLetsGoOfTheCatalog)
{
    PhotoLibraryModel model;
    prepare(model);
    std::vector<std::pair<qlonglong, qlonglong>> ready;
    QObject::connect(&model.thumbnailRenderer(), &PhotoThumbnailRenderer::thumbnailReady, &model, [&](qlonglong imageId, qlonglong, qlonglong takeId, const QByteArray&) {
        ready.emplace_back(imageId, takeId);
    });
    model.setCatalog(_catalog.get());
    ASSERT_TRUE(waitFor([&] { return missing() == 0; }, kRenderTimeoutMs)) << missing();
    ASSERT_TRUE(waitFor([&] { return model.backgroundRemaining() == 0 && !model.backgroundScanActive(); }));

    {
        PhotoLibraryModel other;
        prepare(other);
        other.setCatalog(_catalog.get());
        ASSERT_TRUE(waitFor([&] { return !other.isLoading() && !other.backgroundScanActive(); }));
        other.setCatalog(nullptr);
    }

    _app = appPTR->getTopLevelInstance();
    ASSERT_TRUE(bool(_app));
    _app->setPhotoCatalog(_catalog);

    std::vector<PhotoCatalog::TakeRow> takes;
    ASSERT_EQ("", _catalog->takesOfImage(_imageIds[0], &takes));
    std::int64_t bwTakeId = 0;
    for (const PhotoCatalog::TakeRow& take : takes) {
        if (take.name == "bw") {
            bwTakeId = take.id;
        }
    }
    ASSERT_NE(0, bwTakeId);

    TakeName bw;
    bw.imagePath = _images[0];
    bw.take = "bw";
    bw.version = 1;
    ready.clear();
    ASSERT_EQ("", recordTakeSaved(_app, bw));
    EXPECT_EQ(1, missing()) << "the save dropped its thumbnail";
    EXPECT_TRUE(waitFor([&] { return missing() == 0; }, kRenderTimeoutMs)) << missing();
    EXPECT_TRUE(std::find(ready.begin(), ready.end(), std::make_pair(qlonglong(_imageIds[0]), qlonglong(bwTakeId))) != ready.end());

    model.setCatalog(nullptr);
}

TEST_F(PhotoLibraryBackgroundTest, RegeneratingRowsNobodySeesRendersThemInTheBackground)
{
    PhotoLibraryModel model;
    prepare(model);
    model.setCatalog(_catalog.get());
    ASSERT_TRUE(waitFor([&] { return missing() == 0; }, kRenderTimeoutMs)) << missing();
    ASSERT_TRUE(waitFor([&] { return model.backgroundRemaining() == 0 && !model.backgroundScanActive(); }));

    int rendered = 0;
    QObject::connect(&model.thumbnailRenderer(), &PhotoThumbnailRenderer::thumbnailReady, &model, [&](qlonglong, qlonglong, qlonglong, const QByteArray&) { ++rendered; });
    std::vector<int> rows;
    for (int row = 0; row < model.rowCount(); ++row) {
        rows.push_back(row);
    }
    model.regenerateThumbnails(rows, [](int) { return false; });
    EXPECT_GT(model.backgroundRemaining(), 0) << "the pending drops count as work left";
    EXPECT_TRUE(waitFor([&] { return rendered >= kTakes; }, kRenderTimeoutMs)) << rendered;
    EXPECT_EQ(0, missing());
    EXPECT_TRUE(waitFor([&] { return model.backgroundRemaining() == 0 && !model.backgroundScanActive(); }));
    EXPECT_EQ(0, model.requestedThumbnailCount());

    model.setCatalog(nullptr);
}

TEST_F(PhotoLibraryBackgroundTest, RegeneratingAShownImageWithoutTakesLeavesItAlone)
{
    const std::string folder = std::filesystem::path(_images[0]).parent_path().string();
    const std::string fileName = "IMG_plain.png";
    QImage plain(16, 8, QImage::Format_RGB32);
    plain.fill(QColor(64, 64, 64));
    ASSERT_TRUE(plain.save(QString::fromStdString(folder + "/" + fileName)));
    {
        PhotoCatalog::ImageWriter writer(*_catalog);
        ASSERT_EQ("", writer.begin());
        PhotoCatalog::ImageRecord record;
        record.folder = folder;
        record.filename = fileName;
        bool inserted = false;
        ASSERT_EQ("", writer.insert(record, &inserted));
        ASSERT_EQ("", writer.commit());
    }
    std::int64_t plainId = 0;
    ASSERT_EQ("", _catalog->imageIdForPath(folder + "/" + fileName, &plainId));
    ASSERT_NE(0, plainId);

    PhotoLibraryModel model;
    prepare(model);
    model.setCatalog(_catalog.get());
    ASSERT_TRUE(waitFor([&] { return missing() == 0; }, kRenderTimeoutMs)) << missing();
    ASSERT_TRUE(waitFor([&] { return model.backgroundRemaining() == 0 && !model.backgroundScanActive(); }));

    int plainRow = -1;
    std::vector<int> rows;
    for (int row = 0; row < model.rowCount(); ++row) {
        rows.push_back(row);
        if (model.data(model.index(row), PhotoLibraryModel::ImageIdRole).toLongLong() == plainId) {
            plainRow = row;
        }
    }
    ASSERT_GE(plainRow, 0);
    ASSERT_EQ(0, model.data(model.index(plainRow), PhotoLibraryModel::TakeCountRole).toInt());

    int rendered = 0;
    int plainFailures = 0;
    QObject::connect(&model.thumbnailRenderer(), &PhotoThumbnailRenderer::thumbnailReady, &model, [&](qlonglong, qlonglong, qlonglong, const QByteArray&) { ++rendered; });
    QObject::connect(&model.thumbnailRenderer(), &PhotoThumbnailRenderer::thumbnailFailed, &model, [&](qlonglong imageId, qlonglong, const QString&) {
        if (imageId == plainId) {
            ++plainFailures;
        }
    });
    model.regenerateThumbnails(rows, [](int) { return true; });
    EXPECT_TRUE(waitFor([&] { return rendered >= kTakes; }, kRenderTimeoutMs)) << rendered;
    EXPECT_TRUE(waitFor([&] { return model.backgroundRemaining() == 0 && !model.backgroundScanActive(); }));
    EXPECT_EQ(0, plainFailures) << "nothing was asked of an image without takes";
    EXPECT_TRUE(model.data(model.index(plainRow), PhotoLibraryModel::ThumbnailErrorRole).toString().isEmpty());

    model.setCatalog(nullptr);
}

TEST_F(PhotoLibraryBackgroundTest, TurningTheOptionOffStopsFurtherRenders)
{
    PhotoLibraryModel model;
    prepare(model);
    int answers = 0;
    QObject::connect(&model.thumbnailRenderer(), &PhotoThumbnailRenderer::thumbnailReady, &model, [&](qlonglong, qlonglong, qlonglong, const QByteArray&) { ++answers; });
    QObject::connect(&model.thumbnailRenderer(), &PhotoThumbnailRenderer::thumbnailFailed, &model, [&](qlonglong, qlonglong, const QString&) { ++answers; });

    model.setCatalog(_catalog.get());
    ASSERT_TRUE(waitFor([&] { return model.backgroundRemaining() > 0; })) << "the scan queued the takes";
    model.setBackgroundThumbnailsEnabled(false);
    EXPECT_FALSE(model.backgroundThumbnailsEnabled());
    EXPECT_EQ(0, model.backgroundRemaining());
    EXPECT_FALSE(model.backgroundScanActive());
    const int answered = answers;
    const int left = missing();
    EXPECT_GT(left, 0);
    EXPECT_FALSE(waitFor([&] { return answers != answered; }, 3000)) << "nothing renders while the option is off";
    EXPECT_EQ(left, missing());

    model.refresh();
    EXPECT_FALSE(model.backgroundScanActive()) << "a refresh does not start it while the option is off";

    model.setBackgroundThumbnailsEnabled(true);
    EXPECT_TRUE(model.backgroundScanActive());
    EXPECT_TRUE(waitFor([&] { return model.thumbnailRenderer().pendingCount() > 0 || model.thumbnailRenderer().workerRunning(); }, kRenderTimeoutMs)) << "turning it back on queues renders or starts the child";
    EXPECT_TRUE(waitFor([&] { return missing() == 0; }, kRenderTimeoutMs)) << missing();

    model.setCatalog(nullptr);
}

TEST(PhotoLibraryThumbnailWork, TheMessageNamesTheRunningItemAndThePause)
{
    EXPECT_EQ(QStringLiteral("0 of 2 thumbnails"), PhotoLibraryModel::describeThumbnailWork(0, 2, false, false));
    EXPECT_EQ(QStringLiteral("2 of 2 thumbnails"), PhotoLibraryModel::describeThumbnailWork(2, 2, false, false));
    EXPECT_EQ(QStringLiteral("Rendering 1 of 2 thumbnails"), PhotoLibraryModel::describeThumbnailWork(0, 2, true, false));
    EXPECT_EQ(QStringLiteral("Rendering 2 of 2 thumbnails"), PhotoLibraryModel::describeThumbnailWork(1, 2, true, false));
    EXPECT_EQ(QStringLiteral("Rendering 1 of 2 thumbnails, paused while the viewer renders"), PhotoLibraryModel::describeThumbnailWork(0, 2, true, true));
    EXPECT_EQ(QStringLiteral("Rendering 3 of 3 thumbnails"), PhotoLibraryModel::describeThumbnailWork(2, 2, true, false)) << "the running item is never past the total";
    EXPECT_EQ(QStringLiteral("3 of 3 thumbnails"), PhotoLibraryModel::describeThumbnailWork(3, 2, false, false));
}

TEST_F(PhotoLibraryBackgroundTest, TheWorkMessageShowsTheViewerPause)
{
    // Declared before the model, which may still call into them while it is destroyed.
    int busyChecks = 0;
    bool viewerBusy = true;
    QStringList messages;
    PhotoLibraryModel model;
    // Dispatch asks once before it starts the child; the viewer poll then finds the viewer busy until released.
    model.thumbnailRenderer().setBusyCheck([&]() { return ++busyChecks > 1 && viewerBusy; });
    QObject::connect(&model, &PhotoLibraryModel::thumbnailWorkChanged, &model, [&]() { messages << model.thumbnailWorkMessage(); });

    model.setBackgroundThumbnailsEnabled(true);
    model.setCatalog(_catalog.get());
    ASSERT_TRUE(waitFor([&] { return model.thumbnailRenderer().workerStopped(); }, kRenderTimeoutMs)) << "the busy viewer stopped the child";
    EXPECT_TRUE(model.thumbnailRenderer().jobRendering());
    const QString paused = model.thumbnailWorkMessage();
    EXPECT_TRUE(paused.startsWith(QStringLiteral("Rendering 1 of "))) << paused.toStdString();
    EXPECT_TRUE(paused.endsWith(QStringLiteral(", paused while the viewer renders"))) << paused.toStdString();
    EXPECT_TRUE(messages.contains(paused)) << "the pause was reported as it happened";

    viewerBusy = false;
    ASSERT_TRUE(waitFor([&] { return !model.thumbnailRenderer().workerStopped(); }, 10000)) << "the idle viewer let the child run again";
    EXPECT_FALSE(messages.isEmpty() || messages.last().contains(QStringLiteral("paused"))) << "the end of the pause was reported";
    EXPECT_TRUE(waitFor([&] { return missing() == 0; }, kRenderTimeoutMs)) << missing();
    EXPECT_TRUE(waitFor([&] { return !model.thumbnailRenderer().jobRendering(); }, 10000));
    EXPECT_FALSE(model.thumbnailWorkMessage().startsWith(QStringLiteral("Rendering"))) << model.thumbnailWorkMessage().toStdString();

    model.cancelThumbnailWork();
    model.setCatalog(nullptr);
}

TEST_F(PhotoLibraryBackgroundTest, CancellingTheThumbnailWorkStopsItForTheSessionOnly)
{
    const SettingsPtr settings = appPTR->getCurrentSettings();
    ASSERT_TRUE(settings != nullptr);
    const bool saved = settings->getPhotoBackgroundThumbnails();

    PhotoLibraryModel model;
    prepare(model);
    int answers = 0;
    int workChanges = 0;
    QObject::connect(&model.thumbnailRenderer(), &PhotoThumbnailRenderer::thumbnailReady, &model, [&](qlonglong, qlonglong, qlonglong, const QByteArray&) { ++answers; });
    QObject::connect(&model.thumbnailRenderer(), &PhotoThumbnailRenderer::thumbnailFailed, &model, [&](qlonglong, qlonglong, const QString&) { ++answers; });
    QObject::connect(&model, &PhotoLibraryModel::thumbnailWorkChanged, &model, [&]() { ++workChanges; });

    model.setBackgroundThumbnailsEnabled(true);
    EXPECT_FALSE(model.thumbnailWorkActive()) << "no catalog, no work";
    model.setCatalog(_catalog.get());
    ASSERT_TRUE(waitFor([&] { return model.thumbnailRenderer().workerRunning(); }, kRenderTimeoutMs)) << "the background fill started the child";
    EXPECT_TRUE(model.thumbnailWorkActive());
    EXPECT_GT(workChanges, 0);
    EXPECT_GE(model.thumbnailWorkTotal(), model.thumbnailWorkDone());
    EXPECT_GT(model.thumbnailWorkTotal(), 0);

    model.cancelThumbnailWork();
    EXPECT_FALSE(model.thumbnailWorkActive());
    EXPECT_EQ(0, model.thumbnailWorkDone());
    EXPECT_FALSE(model.thumbnailRenderer().workerRunning()) << "the child is killed at once";
    EXPECT_EQ(0, model.thumbnailRenderer().pendingCount());
    EXPECT_FALSE(model.backgroundThumbnailsEnabled());
    EXPECT_EQ(0, model.backgroundRemaining());
    EXPECT_FALSE(model.backgroundScanActive());
    EXPECT_EQ(saved, settings->getPhotoBackgroundThumbnails()) << "the saved preference is left alone";
    const int answered = answers;
    const int left = missing();
    EXPECT_GT(left, 0);
    EXPECT_FALSE(waitFor([&] { return answers != answered; }, 3000)) << "nothing renders after the cancel";
    EXPECT_EQ(left, missing());
    EXPECT_FALSE(model.thumbnailWorkActive());

    model.refresh();
    EXPECT_FALSE(model.backgroundScanActive()) << "a refresh does not start it again";

    for (int i = 0; i < model.rowCount(); ++i) {
        model.data(model.index(i), Qt::DecorationRole);
    }
    EXPECT_EQ(0, model.thumbnailRenderer().pendingCount()) << "a tile asking for its thumbnail queues nothing after the cancel";
    EXPECT_FALSE(model.thumbnailRenderer().workerRunning()) << "a tile asking for its thumbnail starts no child after the cancel";
    EXPECT_FALSE(waitFor([&] { return model.thumbnailRenderer().workerRunning(); }, 1000));

    model.setBackgroundThumbnailsEnabled(true);
    EXPECT_TRUE(model.backgroundScanActive());
    EXPECT_TRUE(waitFor([&] { return model.thumbnailRenderer().pendingCount() > 0 || model.thumbnailRenderer().workerRunning(); }, kRenderTimeoutMs)) << "turning it back on queues renders or starts the child";
    EXPECT_TRUE(waitFor([&] { return missing() == 0; }, kRenderTimeoutMs)) << missing();
    EXPECT_TRUE(waitFor([&] { return !model.thumbnailWorkActive(); }, 60000)) << "the work ends once the child exits on idle";

    model.setCatalog(nullptr);
}
