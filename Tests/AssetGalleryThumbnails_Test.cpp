/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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
#include <vector>

#include <gtest/gtest.h>

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QImageReader>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "Gui/AssetGalleryModel.h"
#include "Gui/AssetGalleryThumbnails.h"

NATRON_NAMESPACE_USING

using AssetGalleryScan::AssetEntry;
using AssetGalleryScan::AssetKind;

namespace {

const int kWaitMs = 10000;

QString
writePng(const QTemporaryDir& dir,
         const char* name,
         int width,
         int height,
         const QColor& colour)
{
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(colour);
    const QString path = dir.filePath(QString::fromUtf8(name));
    EXPECT_TRUE(image.save(path));

    return path;
}

QColor
centreColour(const QPixmap& pixmap)
{
    const QImage image = pixmap.toImage();

    return image.pixelColor(image.width() / 2, image.height() / 2);
}

// Requests one image and waits for its result; returns the final lookup.
AssetGalleryThumbnails::Lookup
loadOne(AssetGalleryThumbnails& thumbnails,
        const QString& path,
        qint64 mtime,
        int bucket)
{
    QSignalSpy spy(&thumbnails, &AssetGalleryThumbnails::loaded);
    const AssetGalleryThumbnails::Lookup first = thumbnails.request(path, mtime, bucket, QStringLiteral("row"));
    if (first.state != AssetGalleryThumbnails::eStateLoading) {
        return first;
    }
    EXPECT_TRUE(spy.wait(kWaitMs));

    return thumbnails.peek(path, mtime, bucket);
}

} // anon namespace

TEST(AssetGalleryThumbnails, DecodesScaledToBucket)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString wide = writePng(dir, "wide.png", 600, 300, QColor(200, 30, 30));
    const QString small = writePng(dir, "small.png", 40, 20, QColor(30, 200, 30));
    AssetGalleryThumbnails thumbnails;

    EXPECT_EQ(64, AssetGalleryThumbnails::bucketFor(48));
    EXPECT_EQ(128, AssetGalleryThumbnails::bucketFor(128));
    EXPECT_EQ(256, AssetGalleryThumbnails::bucketFor(129));

    const AssetGalleryThumbnails::Lookup first = thumbnails.request(wide, 1, 128, QStringLiteral("row"));
    EXPECT_EQ(AssetGalleryThumbnails::eStateLoading, first.state);
    const AssetGalleryThumbnails::Lookup scaled = loadOne(thumbnails, wide, 1, 128);
    ASSERT_EQ(AssetGalleryThumbnails::eStateReady, scaled.state);
    EXPECT_EQ(128, scaled.pixmap.width());
    EXPECT_EQ(64, scaled.pixmap.height());
    EXPECT_EQ(200, centreColour(scaled.pixmap).red());

    const AssetGalleryThumbnails::Lookup unscaled = loadOne(thumbnails, small, 1, 128);
    ASSERT_EQ(AssetGalleryThumbnails::eStateReady, unscaled.state);
    EXPECT_EQ(40, unscaled.pixmap.width());
    EXPECT_EQ(20, unscaled.pixmap.height());
}

TEST(AssetGalleryThumbnails, BrokenPngGivesBrokenStateAndReason)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString truncated = writePng(dir, "truncated.png", 64, 64, QColor(10, 10, 10));
    QFile file(truncated);
    ASSERT_TRUE(file.open(QIODevice::ReadWrite));
    file.resize(40);
    file.close();
    const QString garbage = dir.filePath(QStringLiteral("garbage.png"));
    QFile out(garbage);
    ASSERT_TRUE(out.open(QIODevice::WriteOnly));
    out.write("not an image at all");
    out.close();
    AssetGalleryThumbnails thumbnails;

    const AssetGalleryThumbnails::Lookup a = loadOne(thumbnails, truncated, 1, 128);
    EXPECT_EQ(AssetGalleryThumbnails::eStateBroken, a.state);
    EXPECT_FALSE(a.error.isEmpty());
    const AssetGalleryThumbnails::Lookup b = loadOne(thumbnails, garbage, 1, 128);
    EXPECT_EQ(AssetGalleryThumbnails::eStateBroken, b.state);
    EXPECT_FALSE(b.error.isEmpty());
    const AssetGalleryThumbnails::Lookup c = loadOne(thumbnails, dir.filePath(QStringLiteral("missing.png")), 1, 128);
    EXPECT_EQ(AssetGalleryThumbnails::eStateBroken, c.state);
    EXPECT_FALSE(c.error.isEmpty());
}

TEST(AssetGalleryThumbnails, LargeThumbnailDecodesScaled)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QImage image(9000, 9000, QImage::Format_Grayscale8);
    image.fill(150);
    const QString path = dir.filePath(QStringLiteral("large.png"));
    ASSERT_TRUE(image.save(path));
    image = QImage();

    QImageReader header(path);
    EXPECT_TRUE(AssetGalleryThumbnails::exceedsReaderAllocationLimit(header.size(), header.imageFormat()));
    EXPECT_FALSE(AssetGalleryThumbnails::exceedsReaderAllocationLimit(QSize(600, 300), QImage::Format_RGB32));

    AssetGalleryThumbnails thumbnails;
    const AssetGalleryThumbnails::Lookup large = loadOne(thumbnails, path, 1, 128);
    ASSERT_EQ(AssetGalleryThumbnails::eStateReady, large.state);
    EXPECT_TRUE(large.error.isEmpty());
    EXPECT_EQ(128, large.pixmap.width());
    EXPECT_EQ(128, large.pixmap.height());
    const QColor centre = centreColour(large.pixmap);
    EXPECT_EQ(150, centre.red());
    EXPECT_EQ(150, centre.green());
    EXPECT_EQ(150, centre.blue());
    EXPECT_EQ(255, centre.alpha());
}

TEST(AssetGalleryThumbnails, MtimeChangeReloads)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = writePng(dir, "t.png", 32, 32, QColor(200, 0, 0));
    AssetGalleryThumbnails thumbnails;

    const AssetGalleryThumbnails::Lookup before = loadOne(thumbnails, path, 100, 64);
    ASSERT_EQ(AssetGalleryThumbnails::eStateReady, before.state);
    EXPECT_EQ(200, centreColour(before.pixmap).red());

    writePng(dir, "t.png", 32, 32, QColor(0, 0, 200));
    EXPECT_EQ(200, centreColour(thumbnails.request(path, 100, 64, QStringLiteral("row")).pixmap).red());
    EXPECT_EQ(AssetGalleryThumbnails::eStateLoading, thumbnails.peek(path, 200, 64).state);
    const AssetGalleryThumbnails::Lookup after = loadOne(thumbnails, path, 200, 64);
    ASSERT_EQ(AssetGalleryThumbnails::eStateReady, after.state);
    EXPECT_EQ(200, centreColour(after.pixmap).blue());
}

TEST(AssetGalleryThumbnails, StaleGenerationDropped)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = writePng(dir, "t.png", 32, 32, QColor(200, 0, 0));
    AssetGalleryThumbnails thumbnails;
    QSignalSpy spy(&thumbnails, &AssetGalleryThumbnails::loaded);

    const quint64 generation = thumbnails.generation();
    thumbnails.request(path, 1, 64, QStringLiteral("row"));
    EXPECT_EQ(QStringList(QStringLiteral("row")), thumbnails.bumpGeneration());
    EXPECT_EQ(generation + 1, thumbnails.generation());
    thumbnails.waitForJobs();
    QCoreApplication::processEvents();

    EXPECT_EQ(0, spy.count());
    EXPECT_EQ(AssetGalleryThumbnails::eStateLoading, thumbnails.peek(path, 1, 64).state);
    EXPECT_EQ(0, thumbnails.cachedBytes());

    const AssetGalleryThumbnails::Lookup again = loadOne(thumbnails, path, 1, 64);
    EXPECT_EQ(AssetGalleryThumbnails::eStateReady, again.state);
}

TEST(AssetGalleryThumbnails, BudgetEvictsLeastRecent)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString a = writePng(dir, "a.png", 32, 32, QColor(200, 0, 0));
    const QString b = writePng(dir, "b.png", 32, 32, QColor(0, 200, 0));
    const QString c = writePng(dir, "c.png", 32, 32, QColor(0, 0, 200));
    const qint64 one = 32 * 32 * 4;
    AssetGalleryThumbnails thumbnails(nullptr, one * 2 + one / 2);

    ASSERT_EQ(AssetGalleryThumbnails::eStateReady, loadOne(thumbnails, a, 1, 64).state);
    ASSERT_EQ(AssetGalleryThumbnails::eStateReady, loadOne(thumbnails, b, 1, 64).state);
    EXPECT_EQ(AssetGalleryThumbnails::eStateReady, thumbnails.request(a, 1, 64, QStringLiteral("row")).state);
    ASSERT_EQ(AssetGalleryThumbnails::eStateReady, loadOne(thumbnails, c, 1, 64).state);

    EXPECT_EQ(AssetGalleryThumbnails::eStateReady, thumbnails.peek(a, 1, 64).state);
    EXPECT_EQ(AssetGalleryThumbnails::eStateLoading, thumbnails.peek(b, 1, 64).state);
    EXPECT_EQ(AssetGalleryThumbnails::eStateReady, thumbnails.peek(c, 1, 64).state);
    EXPECT_LE(thumbnails.cachedBytes(), thumbnails.budgetBytes());
}

TEST(AssetGalleryThumbnails, PlainFileUsesSiblingThumbnailElsePlaceholder)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = QDir(dir.path()).canonicalPath();
    const QString sibling = writePng(dir, "rock_thumbnail.png", 32, 32, QColor(0, 200, 0));

    AssetEntry rock;
    rock.root = root;
    rock.relPath = QStringLiteral("rock.usd");
    rock.kind = AssetKind::File;
    rock.name = QStringLiteral("rock");
    rock.mtime = 1;
    rock.thumbnailMtime = 1;
    rock.thumbnailPath = sibling;
    AssetEntry plain = rock;
    plain.relPath = QStringLiteral("plain.usd");
    plain.name = QStringLiteral("plain");
    plain.thumbnailPath.clear();
    AssetEntry packed = plain;
    packed.relPath = QStringLiteral("packed.usdz");
    packed.name = QStringLiteral("packed");
    AssetEntry comp = plain;
    comp.relPath = QStringLiteral("comp/comp.usd");
    comp.kind = AssetKind::Component;
    comp.name = QStringLiteral("comp");

    AssetGalleryModel model;
    model.setRoots(QStringList(root));
    std::vector<AssetEntry> batch { rock, plain, packed, comp };
    model.addBatch(std::move(batch));
    model.setThumbnailSize(64);
    ASSERT_EQ(4, model.rowCount());

    const QModelIndex rockIndex = model.index(model.rowOfPath(root + QStringLiteral("/rock.usd")), 0);
    const QModelIndex plainIndex = model.index(model.rowOfPath(root + QStringLiteral("/plain.usd")), 0);
    const QModelIndex packedIndex = model.index(model.rowOfPath(root + QStringLiteral("/packed.usdz")), 0);
    const QModelIndex compIndex = model.index(model.rowOfPath(root + QStringLiteral("/comp/comp.usd")), 0);

    QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
    EXPECT_EQ(int(AssetGalleryThumbnails::eStateLoading), model.data(rockIndex, AssetGalleryModel::eRoleThumbnailState).toInt());
    const QPixmap loading = model.data(rockIndex, Qt::DecorationRole).value<QPixmap>();
    EXPECT_FALSE(loading.isNull());
    ASSERT_TRUE(changed.wait(kWaitMs));
    EXPECT_EQ(int(AssetGalleryThumbnails::eStateReady), model.data(rockIndex, AssetGalleryModel::eRoleThumbnailState).toInt());
    const QPixmap loaded = model.data(rockIndex, Qt::DecorationRole).value<QPixmap>();
    EXPECT_EQ(32, loaded.width());
    EXPECT_EQ(200, centreColour(loaded).green());

    const QPixmap usd = model.data(plainIndex, Qt::DecorationRole).value<QPixmap>();
    const QPixmap usdz = model.data(packedIndex, Qt::DecorationRole).value<QPixmap>();
    const QPixmap component = model.data(compIndex, Qt::DecorationRole).value<QPixmap>();
    EXPECT_FALSE(usd.isNull());
    EXPECT_EQ(int(AssetGalleryThumbnails::eStateLoading), model.data(plainIndex, AssetGalleryModel::eRoleThumbnailState).toInt());
    EXPECT_NE(usd.toImage(), usdz.toImage());
    EXPECT_NE(usd.toImage(), component.toImage());
    EXPECT_NE(usd.toImage(), loaded.toImage());
    EXPECT_EQ(quint64(1), model.thumbnails()->decodesQueued());
}

TEST(AssetGalleryThumbnails, SiblingThumbnailMtimeChangeReloads)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = QDir(dir.path()).canonicalPath();
    const QString sibling = writePng(dir, "rock_thumbnail.png", 32, 32, QColor(0, 200, 0));

    AssetEntry rock;
    rock.root = root;
    rock.relPath = QStringLiteral("rock.usd");
    rock.kind = AssetKind::File;
    rock.name = QStringLiteral("rock");
    rock.mtime = 1;
    rock.thumbnailMtime = 10;
    rock.thumbnailPath = sibling;

    AssetGalleryModel model;
    model.setRoots(QStringList(root));
    std::vector<AssetEntry> first { rock };
    model.addBatch(std::move(first));
    model.setThumbnailSize(64);
    const QModelIndex index = model.index(model.rowOfPath(root + QStringLiteral("/rock.usd")), 0);

    QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
    model.data(index, Qt::DecorationRole);
    ASSERT_TRUE(changed.wait(kWaitMs));
    EXPECT_EQ(200, centreColour(model.data(index, Qt::DecorationRole).value<QPixmap>()).green());

    writePng(dir, "rock_thumbnail.png", 32, 32, QColor(0, 0, 200));
    rock.thumbnailMtime = 20;
    std::vector<AssetEntry> second { rock };
    model.addBatch(std::move(second));
    EXPECT_EQ(int(AssetGalleryThumbnails::eStateLoading), model.data(index, AssetGalleryModel::eRoleThumbnailState).toInt());
    changed.clear();
    model.data(index, Qt::DecorationRole);
    ASSERT_TRUE(changed.wait(kWaitMs));
    EXPECT_EQ(int(AssetGalleryThumbnails::eStateReady), model.data(index, AssetGalleryModel::eRoleThumbnailState).toInt());
    EXPECT_EQ(200, centreColour(model.data(index, Qt::DecorationRole).value<QPixmap>()).blue());
}

TEST(AssetGalleryThumbnails, RunningDecodeKeptWhenRequestedAgain)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString path = writePng(dir, "t.png", 32, 32, QColor(0, 0, 200));
    AssetGalleryThumbnails thumbnails;
    QSignalSpy spy(&thumbnails, &AssetGalleryThumbnails::loaded);

    thumbnails.request(path, 1, 64, QStringLiteral("row"));
    thumbnails.waitForJobs();
    thumbnails.bumpGeneration();
    EXPECT_EQ(AssetGalleryThumbnails::eStateLoading, thumbnails.request(path, 1, 64, QStringLiteral("row")).state);
    thumbnails.waitForJobs();
    QCoreApplication::processEvents();

    EXPECT_EQ(1, spy.count());
    EXPECT_EQ(AssetGalleryThumbnails::eStateReady, thumbnails.peek(path, 1, 64).state);
}

// A view repaints only the strip a scroll exposes, so the rows whose decode a scroll dropped must be
// announced again; the one still requested then loads, and the one nobody asks for stays queued out.
TEST(AssetGalleryThumbnails, DroppedRequestsAnnouncedAgainUntilLoaded)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = QDir(dir.path()).canonicalPath();
    const QString shownThumbnail = writePng(dir, "shown.png", 32, 32, QColor(200, 0, 0));
    const QString goneThumbnail = writePng(dir, "gone.png", 32, 32, QColor(0, 200, 0));

    AssetEntry shown;
    shown.root = root;
    shown.relPath = QStringLiteral("shown/shown.usd");
    shown.kind = AssetKind::Component;
    shown.name = QStringLiteral("shown");
    shown.mtime = 1;
    shown.thumbnailMtime = 1;
    shown.thumbnailPath = shownThumbnail;
    AssetEntry gone = shown;
    gone.relPath = QStringLiteral("gone/gone.usd");
    gone.name = QStringLiteral("gone");
    gone.thumbnailPath = goneThumbnail;

    AssetGalleryModel model;
    model.setRoots(QStringList(root));
    std::vector<AssetEntry> batch { shown, gone };
    model.addBatch(std::move(batch));
    model.setThumbnailSize(64);
    const QModelIndex shownIndex = model.index(model.rowOfPath(root + QStringLiteral("/shown/shown.usd")), 0);
    const QModelIndex goneIndex = model.index(model.rowOfPath(root + QStringLiteral("/gone/gone.usd")), 0);
    ASSERT_TRUE(shownIndex.isValid());
    ASSERT_TRUE(goneIndex.isValid());

    QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);
    model.data(shownIndex, Qt::DecorationRole);
    model.data(goneIndex, Qt::DecorationRole);
    model.invalidateThumbnailRequests();
    model.invalidateThumbnailRequests();
    model.thumbnails()->waitForJobs();
    QCoreApplication::processEvents();
    EXPECT_EQ(int(AssetGalleryThumbnails::eStateLoading), model.data(shownIndex, AssetGalleryModel::eRoleThumbnailState).toInt());

    if (changed.count() == 0) {
        ASSERT_TRUE(changed.wait(kWaitMs));
    }
    std::vector<int> announced;
    for (int i = 0; i < changed.count(); ++i) {
        const QModelIndex topLeft = changed.at(i).at(0).value<QModelIndex>();
        const QList<int> roles = changed.at(i).at(2).value<QList<int>>();
        EXPECT_TRUE(roles.contains(Qt::DecorationRole));
        announced.push_back(topLeft.row());
    }
    std::sort(announced.begin(), announced.end());
    const std::vector<int> expected { std::min(shownIndex.row(), goneIndex.row()), std::max(shownIndex.row(), goneIndex.row()) };
    EXPECT_EQ(expected, announced);

    changed.clear();
    model.data(shownIndex, Qt::DecorationRole);
    ASSERT_TRUE(changed.wait(kWaitMs));
    EXPECT_EQ(int(AssetGalleryThumbnails::eStateReady), model.data(shownIndex, AssetGalleryModel::eRoleThumbnailState).toInt());
    EXPECT_EQ(200, centreColour(model.data(shownIndex, Qt::DecorationRole).value<QPixmap>()).red());
    EXPECT_EQ(int(AssetGalleryThumbnails::eStateLoading), model.data(goneIndex, AssetGalleryModel::eRoleThumbnailState).toInt());
    EXPECT_EQ(quint64(3), model.thumbnails()->decodesQueued());
}
