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

#include <initializer_list>
#include <memory>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <QAbstractItemModelTester>
#include <QMimeData>
#include <QPersistentModelIndex>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QUrl>

#include "Gui/AssetGalleryModel.h"

NATRON_NAMESPACE_USING

using AssetGalleryScan::AssetEntry;
using AssetGalleryScan::AssetKind;

namespace {

const char* const kRootA = "/library/a";
const char* const kRootB = "/library/b";

QString
str(const char* text)
{
    return QString::fromUtf8(text);
}

AssetEntry
makeEntry(const char* root,
          const QString& relPath,
          AssetKind kind,
          const QString& name,
          qint64 mtime = 1000)
{
    AssetEntry entry;
    entry.root = str(root);
    entry.relPath = relPath;
    entry.kind = kind;
    entry.name = name;
    entry.mtime = mtime;
    entry.size = 10;

    return entry;
}

AssetEntry
component(const char* root,
          const char* name,
          qint64 mtime = 1000)
{
    const QString n = str(name);

    return makeEntry(root, n + QLatin1Char('/') + n + str(".usd"), AssetKind::Component, n, mtime);
}

AssetEntry
plainFile(const char* root,
          const char* relPath,
          const char* name)
{
    return makeEntry(root, str(relPath), AssetKind::File, str(name));
}

AssetEntry
variantLayer(const char* root,
             const char* componentName,
             const char* variant)
{
    const QString n = str(componentName);
    const QString v = str(variant);
    AssetEntry entry = makeEntry(root, n + str("/variants/") + n + QLatin1Char('_') + v + str(".usd"), AssetKind::VariantLayer, n + str(" · ") + v);
    entry.variant = v;
    entry.componentRelPath = n + QLatin1Char('/') + n + str(".usd");

    return entry;
}

std::vector<AssetEntry>
batchOf(std::initializer_list<AssetEntry> entries)
{
    return std::vector<AssetEntry>(entries);
}

QStringList
shownNames(const AssetGalleryFilter& filter)
{
    QStringList names;
    for (int row = 0; row < filter.rowCount(); ++row) {
        names.push_back(filter.index(row, 0).data(AssetGalleryModel::eRoleName).toString());
    }

    return names;
}

AssetGallerySidecar::LoadResult
sidecarOf(std::initializer_list<std::pair<QString, AssetGallerySidecar::AssetTags>> assets)
{
    AssetGallerySidecar::LoadResult result;
    for (const auto& asset : assets) {
        result.assets[asset.first] = asset.second;
    }

    return result;
}

AssetGallerySidecar::AssetTags
tagged(bool star,
       const QStringList& tags)
{
    AssetGallerySidecar::AssetTags value;
    value.star = star;
    value.tags = tags;

    return value;
}

struct Gallery {
    AssetGalleryModel model;
    AssetGalleryFilter filter;

    Gallery()
    {
        model.setRoots(QStringList() << str(kRootA) << str(kRootB));
        filter.setGalleryModel(&model);
    }
};

} // anon namespace

TEST(AssetGalleryModel, BatchesInsertIncrementally)
{
    Gallery gallery;
    QAbstractItemModelTester tester(&gallery.model, QAbstractItemModelTester::FailureReportingMode::Warning);
    QSignalSpy inserted(&gallery.model, &QAbstractItemModel::rowsInserted);
    QSignalSpy reset(&gallery.model, &QAbstractItemModel::modelReset);

    gallery.model.addBatch(batchOf({ component(kRootA, "chair"), component(kRootA, "table") }));
    EXPECT_EQ(gallery.model.rowCount(), 2);
    gallery.model.addBatch(batchOf({ plainFile(kRootB, "set.usda", "set"), component(kRootA, "chair") }));
    EXPECT_EQ(gallery.model.rowCount(), 3);
    gallery.model.addBatch(batchOf({ plainFile("/elsewhere", "x.usd", "x") }));
    EXPECT_EQ(gallery.model.rowCount(), 3);

    EXPECT_EQ(inserted.count(), 2);
    EXPECT_EQ(reset.count(), 0);
    const QList<QVariant> second = inserted.at(1);
    EXPECT_EQ(second.at(1).toInt(), 2);
    EXPECT_EQ(second.at(2).toInt(), 2);

    const int setRow = gallery.model.rowOfPath(str("/library/b/set.usda"));
    ASSERT_GE(setRow, 0);
    const QModelIndex set = gallery.model.index(setRow, 0);
    EXPECT_EQ(set.data(AssetGalleryModel::eRoleRootIndex).toInt(), 1);
    EXPECT_EQ(set.data(AssetGalleryModel::eRoleRelPath).toString(), str("set.usda"));
    EXPECT_EQ(set.data(AssetGalleryModel::eRoleKind).toInt(), int(AssetKind::File));
    EXPECT_TRUE(set.data(Qt::ToolTipRole).toString().contains(str("/library/b/set.usda")));
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("chair") << str("set") << str("table"));
}

TEST(AssetGalleryModel, RescanDiffKeepsUnchangedRows)
{
    Gallery gallery;
    QAbstractItemModelTester tester(&gallery.model, QAbstractItemModelTester::FailureReportingMode::Warning);
    gallery.model.addBatch(batchOf({ component(kRootA, "chair"), component(kRootA, "table"), component(kRootA, "lamp"), plainFile(kRootB, "set.usda", "set") }));

    const QPersistentModelIndex chair(gallery.model.index(gallery.model.rowOfPath(str("/library/a/chair/chair.usd")), 0));
    const QPersistentModelIndex table(gallery.model.index(gallery.model.rowOfPath(str("/library/a/table/table.usd")), 0));
    const QPersistentModelIndex set(gallery.model.index(gallery.model.rowOfPath(str("/library/b/set.usda")), 0));
    ASSERT_TRUE(chair.isValid());
    ASSERT_TRUE(table.isValid());
    ASSERT_TRUE(set.isValid());

    QSignalSpy reset(&gallery.model, &QAbstractItemModel::modelReset);
    QSignalSpy changed(&gallery.model, &QAbstractItemModel::dataChanged);
    QSignalSpy removed(&gallery.model, &QAbstractItemModel::rowsRemoved);
    QSignalSpy inserted(&gallery.model, &QAbstractItemModel::rowsInserted);

    gallery.model.beginRescan(str(kRootA));
    gallery.model.addBatch(batchOf({ component(kRootA, "chair"), component(kRootA, "table", 2000) }));
    gallery.model.addBatch(batchOf({ component(kRootA, "stool") }));
    gallery.model.endRescan(str(kRootA));

    EXPECT_EQ(reset.count(), 0);
    EXPECT_EQ(removed.count(), 1);
    EXPECT_EQ(inserted.count(), 1);
    EXPECT_EQ(changed.count(), 1);
    EXPECT_TRUE(chair.isValid());
    EXPECT_TRUE(table.isValid());
    EXPECT_TRUE(set.isValid());
    EXPECT_EQ(chair.data(AssetGalleryModel::eRoleName).toString(), str("chair"));
    EXPECT_EQ(table.data(AssetGalleryModel::eRoleMtime).toLongLong(), 2000);
    EXPECT_EQ(set.data(AssetGalleryModel::eRoleName).toString(), str("set"));
    EXPECT_EQ(gallery.model.rowOfPath(str("/library/a/lamp/lamp.usd")), -1);
    EXPECT_GE(gallery.model.rowOfPath(str("/library/a/stool/stool.usd")), 0);
    EXPECT_EQ(gallery.model.rowCount(), 4);

    gallery.model.applyRescan(str(kRootB), std::vector<AssetEntry>());
    EXPECT_FALSE(set.isValid());
    EXPECT_TRUE(chair.isValid());
    EXPECT_EQ(gallery.model.rowCount(), 3);

    gallery.model.setRoots(QStringList() << str(kRootB));
    EXPECT_EQ(gallery.model.rowCount(), 0);
}

TEST(AssetGalleryModel, SearchMatchesNamePathAndTags)
{
    Gallery gallery;
    gallery.model.addBatch(batchOf({ component(kRootA, "chair"), component(kRootA, "Table"), plainFile(kRootB, "props/Wood/crate.usdc", "crate") }));
    gallery.model.setSidecar(str(kRootA), sidecarOf({ { str("Table/Table.usd"), tagged(false, QStringList() << str("oak")) } }));

    gallery.filter.setSearchText(str("CHAIR"));
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("chair"));
    gallery.filter.setSearchText(str("wood"));
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("crate"));
    gallery.filter.setSearchText(str("Oak"));
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("Table"));
    gallery.filter.setSearchText(str("  props   crate "));
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("crate"));
    gallery.filter.setSearchText(str("props chair"));
    EXPECT_TRUE(shownNames(gallery.filter).isEmpty());
    gallery.filter.setSearchText(QString());
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("chair") << str("crate") << str("Table"));
}

TEST(AssetGalleryModel, StarredAndTagFiltersCombine)
{
    Gallery gallery;
    gallery.model.addBatch(batchOf({ component(kRootA, "chair"), component(kRootA, "table"), component(kRootA, "lamp"), plainFile(kRootB, "set.usda", "set") }));
    gallery.model.setSidecar(str(kRootA), sidecarOf({ { str("chair/chair.usd"), tagged(true, QStringList() << str("wood") << str("seat")) }, { str("table/table.usd"), tagged(false, QStringList() << str("wood")) }, { str("lamp/lamp.usd"), tagged(true, QStringList()) } }));
    gallery.model.setSidecar(str(kRootB), sidecarOf({ { str("set.usda"), tagged(true, QStringList() << str("wood")) } }));
    EXPECT_EQ(gallery.model.allTags(), QStringList() << str("seat") << str("wood"));

    gallery.filter.setStarredOnly(true);
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("chair") << str("lamp") << str("set"));
    gallery.filter.setRequiredTags(QStringList() << str("wood"));
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("chair") << str("set"));
    gallery.filter.setRootIndex(0);
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("chair"));
    gallery.filter.setRootIndex(-1);
    gallery.filter.setRequiredTags(QStringList() << str("wood") << str("seat"));
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("chair"));
    gallery.filter.setStarredOnly(false);
    gallery.filter.setRequiredTags(QStringList() << str("wood"));
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("chair") << str("set") << str("table"));

    gallery.model.setSidecar(str(kRootA), sidecarOf({}));
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("set"));
}

TEST(AssetGalleryModel, VariantLayersHiddenUnlessKindShown)
{
    Gallery gallery;
    gallery.model.addBatch(batchOf({ component(kRootA, "chair"), variantLayer(kRootA, "chair", "oak"), variantLayer(kRootA, "chair", "pine"), plainFile(kRootA, "set.usda", "set") }));
    gallery.model.setSidecar(str(kRootA), sidecarOf({ { str("chair/chair.usd"), tagged(true, QStringList() << str("wood")) } }));

    EXPECT_EQ(gallery.filter.kinds(), int(AssetGalleryFilter::eKindDefault));
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("chair") << str("set"));
    gallery.filter.setKinds(AssetGalleryFilter::eKindDefault | AssetGalleryFilter::eKindVariantLayers);
    EXPECT_EQ(gallery.filter.rowCount(), 4);
    gallery.filter.setKinds(AssetGalleryFilter::eKindVariantLayers);
    EXPECT_EQ(shownNames(gallery.filter), QStringList() << str("chair · oak") << str("chair · pine"));
    gallery.filter.setStarredOnly(true);
    EXPECT_EQ(gallery.filter.rowCount(), 2);
    gallery.filter.setKinds(AssetGalleryFilter::eKindFiles);
    EXPECT_EQ(gallery.filter.rowCount(), 0);
}

TEST(AssetGalleryModel, MimeDataRoundTrip)
{
    Gallery gallery;
    gallery.model.addBatch(batchOf({ component(kRootA, "chair"), plainFile(kRootB, "sets/Café.usda", "Café") }));
    const QModelIndex chair = gallery.model.index(gallery.model.rowOfPath(str("/library/a/chair/chair.usd")), 0);
    const QModelIndex cafe = gallery.model.index(gallery.model.rowOfPath(str("/library/b/sets/Café.usda")), 0);

    EXPECT_TRUE(gallery.model.mimeTypes().contains(AssetGalleryModel::assetsMimeType()));
    EXPECT_TRUE(gallery.model.flags(chair).testFlag(Qt::ItemIsDragEnabled));
    std::unique_ptr<QMimeData> mime(gallery.model.mimeData(QModelIndexList() << cafe << chair << cafe));
    ASSERT_TRUE(mime.get() != nullptr);
    const QStringList paths = AssetGalleryModel::pathsFromMimeData(mime.get());
    EXPECT_EQ(paths, QStringList() << str("/library/a/chair/chair.usd") << str("/library/b/sets/Café.usda"));
    ASSERT_EQ(mime->urls().size(), 2);
    EXPECT_EQ(mime->urls().at(1).toLocalFile(), str("/library/b/sets/Café.usda"));

    QMimeData plain;
    plain.setText(str("/library/a/chair/chair.usd"));
    EXPECT_TRUE(AssetGalleryModel::pathsFromMimeData(&plain).isEmpty());
    EXPECT_TRUE(gallery.model.mimeData(QModelIndexList()) == nullptr);
}

TEST(AssetGalleryModel, TenThousandEntriesFilterUnderABudgetOfRowsTouched)
{
    const int total = 10000;
    const int batchSize = 200;
    Gallery gallery;
    gallery.filter.resetFilterCalls();

    for (int first = 0; first < total; first += batchSize) {
        std::vector<AssetEntry> batch;
        for (int i = first; i < first + batchSize; ++i) {
            const QString name = QString::fromUtf8("asset%1").arg(i, 5, 10, QLatin1Char('0'));
            batch.push_back(makeEntry(kRootA, name + QLatin1Char('/') + name + str(".usd"), AssetKind::Component, name));
        }
        gallery.model.addBatch(std::move(batch));
    }
    EXPECT_EQ(gallery.filter.rowCount(), total);
    const quint64 insertCalls = gallery.filter.filterCalls();
    EXPECT_GE(insertCalls, quint64(total));
    EXPECT_LE(insertCalls, quint64(2 * total));

    gallery.filter.resetFilterCalls();
    gallery.filter.setSearchText(str("asset0999"));
    EXPECT_EQ(gallery.filter.rowCount(), 10);
    EXPECT_LE(gallery.filter.filterCalls(), quint64(2 * total));

    gallery.filter.resetFilterCalls();
    gallery.filter.setSearchText(str("asset0999"));
    gallery.filter.setSearchText(str(" asset0999 "));
    EXPECT_EQ(gallery.filter.filterCalls(), quint64(0));

    gallery.filter.resetFilterCalls();
    gallery.model.beginRescan(str(kRootA));
    gallery.model.addBatch(batchOf({ component(kRootA, "extra") }));
    EXPECT_LE(gallery.filter.filterCalls(), quint64(2));
}
