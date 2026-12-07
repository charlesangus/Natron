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

#include <chrono>
#include <thread>

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QPersistentModelIndex>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include "Engine/AssetGalleryScan.h"
#include "Engine/AssetGallerySidecar.h"
#include "Gui/AssetGalleryModel.h"
#include "Gui/AssetGalleryScanner.h"

NATRON_NAMESPACE_USING

namespace {

const int kWaitMs = 30000;

QString
str(const char* text)
{
    return QString::fromUtf8(text);
}

bool
touch(const QString& root,
      const QString& relPath)
{
    const QString path = QDir(root).filePath(relPath);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    const QByteArray content("#usda 1.0\n");

    return file.write(content) == content.size();
}

bool
component(const QString& root,
          const QString& dir,
          const QString& name)
{
    const QString prefix = dir.isEmpty() ? QString() : (dir + QLatin1Char('/'));

    return touch(root, prefix + name + QLatin1Char('/') + name + str(".usd")) && touch(root, prefix + name + str("/payload.usdc"))
        && touch(root, prefix + name + str("/thumbnail.png"));
}

QString
canonical(const QString& path)
{
    return AssetGalleryScan::canonicalRoots(QStringList(path)).value(0);
}

template <typename Done>
bool
processEventsUntil(Done done,
                   int timeoutMs = kWaitMs)
{
    QElapsedTimer timer;

    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    return true;
}

void
spin(int ms)
{
    processEventsUntil([]() { return false; }, ms);
}

QStringList
namesOf(const AssetGalleryModel& model)
{
    QStringList names;
    for (int row = 0; row < model.rowCount(); ++row) {
        names.push_back(model.entryAt(row).name);
    }
    names.sort();

    return names;
}

} // anon namespace

TEST(AssetGalleryScanner, ScanFillsModel)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonical(dir.path());
    ASSERT_TRUE(component(root, str("assets"), str("chair")));
    ASSERT_TRUE(component(root, str("assets"), str("table")));
    ASSERT_TRUE(touch(root, str("sets/set.usda")));

    AssetGalleryModel model;
    AssetGalleryScanner scanner(&model);
    scanner.setActive(true);
    scanner.setRoots(QStringList(root));
    EXPECT_TRUE(scanner.isBusy());
    ASSERT_TRUE(processEventsUntil([&]() { return scanner.scansFinished() == 1; }));

    EXPECT_FALSE(scanner.isBusy());
    EXPECT_EQ(namesOf(model), QStringList() << str("chair") << str("set") << str("table"));
    EXPECT_TRUE(scanner.errors().isEmpty());
    EXPECT_EQ(scanner.scansStarted(), quint64(1));
    const int chair = model.rowOfPath(QDir(root).filePath(str("assets/chair/chair.usd")));
    ASSERT_GE(chair, 0);
    EXPECT_EQ(model.entryAt(chair).thumbnailPath, QDir(root).filePath(str("assets/chair/thumbnail.png")));
}

TEST(AssetGalleryScanner, RootChangeCancelsAndRestarts)
{
    QTemporaryDir bigDir;
    QTemporaryDir smallDir;
    ASSERT_TRUE(bigDir.isValid());
    ASSERT_TRUE(smallDir.isValid());
    const QString big = canonical(bigDir.path());
    const QString small = canonical(smallDir.path());
    const int bigCount = 2000;
    for (int i = 0; i < bigCount; ++i) {
        ASSERT_TRUE(touch(big, QString::fromUtf8("group%1/asset%2.usda").arg(i % 40).arg(i)));
    }
    ASSERT_TRUE(component(small, QString(), str("lamp")));

    AssetGalleryModel model;
    AssetGalleryScanner scanner(&model);
    scanner.setActive(true);
    scanner.setRoots(QStringList(big));
    scanner.setRoots(QStringList(small));
    EXPECT_EQ(scanner.scansCancelled(), quint64(1));
    EXPECT_EQ(scanner.scansStarted(), quint64(2));
    ASSERT_TRUE(processEventsUntil([&]() { return scanner.scansFinished() == 1 && !scanner.isBusy(); }));
    spin(200);

    EXPECT_EQ(scanner.scansFinished(), quint64(1));
    EXPECT_EQ(namesOf(model), QStringList() << str("lamp"));
    for (int row = 0; row < model.rowCount(); ++row) {
        EXPECT_EQ(model.entryAt(row).root, small);
    }

    scanner.setRoots(QStringList() << small << big);
    ASSERT_TRUE(processEventsUntil([&]() { return scanner.scansFinished() == 2; }));
    EXPECT_EQ(model.rowCount(), bigCount + 1);
}

TEST(AssetGalleryScanner, RefreshPicksUpAddedAndRemovedFolders)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonical(dir.path());
    ASSERT_TRUE(component(root, str("props"), str("chair")));
    ASSERT_TRUE(touch(root, str("props/old/old.usda")));

    AssetGalleryModel model;
    AssetGalleryScanner scanner(&model);
    scanner.setActive(true);
    scanner.setRoots(QStringList(root));
    ASSERT_TRUE(processEventsUntil([&]() { return scanner.scansFinished() == 1; }));
    ASSERT_EQ(namesOf(model), QStringList() << str("chair") << str("old"));
    const QPersistentModelIndex chair(model.index(model.rowOfPath(QDir(root).filePath(str("props/chair/chair.usd"))), 0));
    ASSERT_TRUE(chair.isValid());

    ASSERT_TRUE(QDir(QDir(root).filePath(str("props/old"))).removeRecursively());
    ASSERT_TRUE(component(root, str("props"), str("lamp")));
    scanner.refresh();
    ASSERT_TRUE(processEventsUntil([&]() { return scanner.scansFinished() == 2; }));

    EXPECT_EQ(namesOf(model), QStringList() << str("chair") << str("lamp"));
    EXPECT_TRUE(chair.isValid());
    EXPECT_EQ(chair.data(AssetGalleryModel::eRoleName).toString(), str("chair"));
}

TEST(AssetGalleryScanner, SidecarEditByAnotherWriterReloads)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonical(dir.path());
    ASSERT_TRUE(component(root, QString(), str("chair")));

    AssetGalleryModel model;
    AssetGalleryScanner scanner(&model);
    scanner.setActive(true);
    scanner.setRoots(QStringList(root));
    ASSERT_TRUE(processEventsUntil([&]() { return scanner.scansFinished() == 1; }));
    const int chair = model.rowOfPath(QDir(root).filePath(str("chair/chair.usd")));
    ASSERT_GE(chair, 0);
    EXPECT_FALSE(model.starAt(chair));

    AssetGallerySidecar::Edit edit;
    edit.relPaths.push_back(str("chair/chair.usd"));
    edit.setStar = true;
    edit.addTags.push_back(str("wood"));
    QString error;
    ASSERT_TRUE(AssetGallerySidecar::apply(root, edit, &error)) << error.toStdString();
    ASSERT_TRUE(processEventsUntil([&]() { return model.starAt(chair); }));
    EXPECT_EQ(model.tagsAt(chair), QStringList(str("wood")));

    AssetGallerySidecar::Edit second;
    second.relPaths.push_back(str("chair/chair.usd"));
    second.addTags.push_back(str("oak"));
    ASSERT_TRUE(AssetGallerySidecar::apply(root, second, &error)) << error.toStdString();
    ASSERT_TRUE(processEventsUntil([&]() { return model.tagsAt(chair).contains(str("oak")); }));

    EXPECT_GE(scanner.sidecarReloads(), quint64(2));
    EXPECT_EQ(scanner.scansStarted(), quint64(1));
}

TEST(AssetGalleryScanner, InactiveScansNothing)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonical(dir.path());
    ASSERT_TRUE(component(root, QString(), str("chair")));

    AssetGalleryModel model;
    AssetGalleryScanner scanner(&model);
    scanner.setRoots(QStringList(root));
    spin(300);
    EXPECT_EQ(model.rowCount(), 0);
    EXPECT_EQ(scanner.scansStarted(), quint64(0));
    EXPECT_FALSE(scanner.isBusy());

    scanner.setActive(true);
    ASSERT_TRUE(processEventsUntil([&]() { return scanner.scansFinished() == 1; }));
    EXPECT_EQ(model.rowCount(), 1);

    scanner.setActive(false);
    ASSERT_TRUE(component(root, QString(), str("lamp")));
    AssetGallerySidecar::Edit edit;
    edit.relPaths.push_back(str("chair/chair.usd"));
    edit.setStar = true;
    QString error;
    ASSERT_TRUE(AssetGallerySidecar::apply(root, edit, &error)) << error.toStdString();
    spin(600);
    EXPECT_EQ(scanner.scansStarted(), quint64(1));
    EXPECT_EQ(scanner.sidecarReloads(), quint64(0));
    EXPECT_EQ(model.rowCount(), 1);

    scanner.setActive(true);
    ASSERT_TRUE(processEventsUntil([&]() { return scanner.scansFinished() == 2; }));
    EXPECT_EQ(model.rowCount(), 2);
}

TEST(AssetGalleryScanner, EditsAndCanonicalRootsReportOnTheMainThread)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonical(dir.path());
    ASSERT_TRUE(component(root, QString(), str("chair")));

    AssetGalleryModel model;
    AssetGalleryScanner scanner(&model);

    bool canonicalized = false;
    QStringList canonicalRoots;
    scanner.canonicalize(QStringList(dir.path()), [&](const QStringList& result) {
        canonicalized = true;
        canonicalRoots = result;
    });
    EXPECT_FALSE(canonicalized);
    ASSERT_TRUE(processEventsUntil([&]() { return canonicalized; }));
    EXPECT_EQ(canonicalRoots, QStringList(root));

    scanner.setActive(true);
    scanner.setRoots(QStringList(root));
    ASSERT_TRUE(processEventsUntil([&]() { return scanner.scansFinished() == 1; }));
    const int chair = model.rowOfPath(QDir(root).filePath(str("chair/chair.usd")));
    ASSERT_GE(chair, 0);

    AssetGallerySidecar::Edit edit;
    edit.relPaths.push_back(str("chair/chair.usd"));
    edit.setStar = true;
    int calls = 0;
    bool written = false;
    scanner.applySidecarEdit(root, edit, [&](bool ok, const QString& error) {
        ++calls;
        written = ok;
        EXPECT_TRUE(error.isEmpty()) << error.toStdString();
    });
    EXPECT_FALSE(model.starAt(chair));
    ASSERT_TRUE(processEventsUntil([&]() { return calls == 1; }));
    EXPECT_TRUE(written);
    EXPECT_TRUE(model.starAt(chair));
    EXPECT_TRUE(AssetGallerySidecar::load(root).editable);
}

TEST(AssetGalleryScanner, DestroyedScannerDropsPendingCallbacks)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    bool called = false;
    {
        AssetGalleryModel model;
        AssetGalleryScanner scanner(&model);
        scanner.canonicalize(QStringList(dir.path()), [&](const QStringList&) { called = true; });
    }
    spin(200);
    EXPECT_FALSE(called);
}
