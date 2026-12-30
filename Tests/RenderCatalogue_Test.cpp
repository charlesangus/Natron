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
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QThreadPool>

#include "Engine/RenderCatalogue.h"
#include "Serialization/Bundle/ProjectBundle.h"
#include "Serialization/Yaml/CatalogueIndexYaml.h"

NATRON_NAMESPACE_USING

namespace {

bool
writeFile(const QString& path,
          const QByteArray& bytes)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }

    return file.write(bytes) == bytes.size();
}

QByteArray
readFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QByteArray();
    }

    return file.readAll();
}

// Stores stand-in image and graph files the way a capture does: staged, then renamed into place.
CatalogueEntry
storedEntry(RenderCatalogue& catalogue,
            const std::string& name,
            bool autoSnap)
{
    CatalogueEntry entry;
    entry.id = RenderCatalogue::newEntryId();
    entry.name = name;
    entry.autoSnap = autoSnap;
    entry.createdAt = 1700000000000LL;
    entry.sourceNodeId = "node-" + name;
    entry.sourceNodeName = name + "Node";
    entry.frame = 12;
    entry.view = 0;
    entry.renderMs = 42.5;
    entry.width = 64;
    entry.height = 32;
    entry.layers = { "RGBA", "depth" };
    entry.imagePath = CatalogueEntry::imageMember(entry.id);
    entry.thumbnailPath = CatalogueEntry::thumbnailMember(entry.id);
    entry.graphPath = CatalogueEntry::graphMember(entry.id);
    const CatalogueStoragePtr storage = catalogue.storage();
    for (const std::string& member : { entry.imagePath, entry.thumbnailPath, entry.graphPath }) {
        EXPECT_TRUE(writeFile(storage->stagingPath(member), QByteArray::fromStdString(name + ":" + member)));
        std::string error;
        EXPECT_TRUE(storage->commitMember(member, &error)) << error;
    }

    return entry;
}

// A bundle as a save writes it before the catalogue goes in.
void
writeProjectOnlyBundle(const QString& path)
{
    Serialization::ProjectBundleWriter writer;
    writer.setProject(Serialization::ProjectSerialization());
    writer.setRootFolder(QFileInfo(path).completeBaseName().toStdString());
    writer.write(path.toStdString());
}

} // anon namespace

TEST(RenderCatalogueTest, IdsAreThirtyTwoHexDigits)
{
    const std::string id = RenderCatalogue::newEntryId();
    ASSERT_EQ(id.size(), 32u);
    for (char c : id) {
        EXPECT_TRUE(((c >= '0') && (c <= '9')) || ((c >= 'a') && (c <= 'f'))) << id;
    }
    EXPECT_NE(id, RenderCatalogue::newEntryId());
}

TEST(RenderCatalogueTest, FramesAreWrittenWithAnX)
{
    EXPECT_EQ(CatalogueEntry::frameLabel(12.), QString::fromUtf8("x12"));
    EXPECT_EQ(CatalogueEntry::frameLabel(-3.), QString::fromUtf8("x-3"));
    EXPECT_EQ(CatalogueEntry::frameLabel(12.5), QString::fromUtf8("x12.5"));
    EXPECT_EQ(CatalogueEntry::defaultName("Blur1", 7.), std::string("Blur1 x7"));
}

TEST(RenderCatalogueTest, EditsPersistAndReload)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = dir.filePath(QString::fromUtf8("catalogue"));

    std::string firstId, secondId, autoId;
    {
        RenderCatalogue catalogue(std::make_shared<DirectoryCatalogueStorage>(root));
        int added = 0, changed = 0, removed = 0;
        QObject::connect(&catalogue, &RenderCatalogue::entryAdded, [&added](const QString&) { ++added; });
        QObject::connect(&catalogue, &RenderCatalogue::entryChanged, [&changed](const QString&) { ++changed; });
        QObject::connect(&catalogue, &RenderCatalogue::entryRemoved, [&removed](const QString&) { ++removed; });

        firstId = catalogue.add(storedEntry(catalogue, "first", false));
        secondId = catalogue.add(storedEntry(catalogue, "second", false));
        autoId = catalogue.add(storedEntry(catalogue, "auto", true));
        EXPECT_EQ(added, 3);
        ASSERT_EQ(catalogue.entries().size(), 3u);

        EXPECT_TRUE(catalogue.rename(firstId, "renamed"));
        EXPECT_TRUE(catalogue.setStarred(secondId, true));
        EXPECT_TRUE(catalogue.setNotes(secondId, "key light too hot\n---\nsecond line"));
        EXPECT_TRUE(catalogue.remove(autoId));
        EXPECT_FALSE(catalogue.remove(autoId));
        EXPECT_FALSE(catalogue.rename("0123", "nothing"));
        EXPECT_EQ(changed, 3);
        EXPECT_EQ(removed, 1);
        catalogue.flush();
        EXPECT_FALSE(QFileInfo::exists(QDir(root).filePath(QString::fromStdString(autoId))));
        EXPECT_TRUE(catalogue.takeSaveErrors().empty());
    }

    RenderCatalogue reloaded(std::make_shared<DirectoryCatalogueStorage>(root));
    std::vector<std::string> warnings;
    std::string error;
    ASSERT_TRUE(reloaded.load(&warnings, &error)) << error;
    EXPECT_TRUE(warnings.empty());
    const std::vector<CatalogueEntry> entries = reloaded.entries();
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0].id, firstId);
    EXPECT_EQ(entries[0].name, "renamed");
    EXPECT_FALSE(entries[0].starred);
    EXPECT_EQ(entries[1].id, secondId);
    EXPECT_TRUE(entries[1].starred);
    EXPECT_EQ(entries[1].notes, "key light too hot\n---\nsecond line");
    EXPECT_EQ(entries[1].createdAt, 1700000000000LL);
    EXPECT_EQ(entries[1].sourceNodeName, "secondNode");
    EXPECT_EQ(entries[1].frame, 12.);
    EXPECT_EQ(entries[1].renderMs, 42.5);
    EXPECT_EQ(entries[1].width, 64);
    EXPECT_EQ(entries[1].height, 32);
    EXPECT_EQ(entries[1].layers, (std::vector<std::string> { "RGBA", "depth" }));
    EXPECT_FALSE(entries[1].imageMissing);
    EXPECT_EQ(readFile(reloaded.absolutePath(entries[1].imagePath)), QByteArray::fromStdString("second:" + entries[1].imagePath));
}

// A snapshot of a render that had not finished, such as a progressive pass, is kept like any other.
TEST(RenderCatalogueTest, IncompleteSnapshotIsKeptAndFlagged)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = dir.filePath(QString::fromUtf8("catalogue"));

    std::string partialId, finishedId;
    {
        RenderCatalogue catalogue(std::make_shared<DirectoryCatalogueStorage>(root));
        CatalogueEntry partial = storedEntry(catalogue, "partial", false);
        partial.incomplete = true;
        partialId = catalogue.add(partial);
        finishedId = catalogue.add(storedEntry(catalogue, "finished", false));
        catalogue.flush();
        EXPECT_TRUE(catalogue.takeSaveErrors().empty());
    }

    RenderCatalogue reloaded(std::make_shared<DirectoryCatalogueStorage>(root));
    std::vector<std::string> warnings;
    std::string error;
    ASSERT_TRUE(reloaded.load(&warnings, &error)) << error;
    EXPECT_TRUE(warnings.empty());
    CatalogueEntry partial;
    ASSERT_TRUE(reloaded.find(partialId, &partial));
    EXPECT_TRUE(partial.incomplete);
    EXPECT_EQ(partial.status, eCatalogueEntryStatusComplete);
    EXPECT_FALSE(partial.imageMissing);
    CatalogueEntry finished;
    ASSERT_TRUE(reloaded.find(finishedId, &finished));
    EXPECT_FALSE(finished.incomplete);
}

TEST(RenderCatalogueTest, RenamingOrStarringKeepsAnAutoSnapshot)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RenderCatalogue catalogue(std::make_shared<DirectoryCatalogueStorage>(dir.path()));
    const std::string renamed = catalogue.add(storedEntry(catalogue, "a", true));
    const std::string starred = catalogue.add(storedEntry(catalogue, "b", true));
    const std::string noted = catalogue.add(storedEntry(catalogue, "c", true));
    catalogue.rename(renamed, "kept");
    catalogue.setStarred(starred, true);
    catalogue.setNotes(noted, "just a note");
    CatalogueEntry entry;
    ASSERT_TRUE(catalogue.find(renamed, &entry));
    EXPECT_FALSE(entry.autoSnap);
    ASSERT_TRUE(catalogue.find(starred, &entry));
    EXPECT_FALSE(entry.autoSnap);
    ASSERT_TRUE(catalogue.find(noted, &entry));
    EXPECT_TRUE(entry.autoSnap);
}

TEST(RenderCatalogueTest, LiveEntriesStayOutOfTheIndex)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::string id;
    {
        RenderCatalogue catalogue(std::make_shared<DirectoryCatalogueStorage>(dir.path()));
        CatalogueEntry entry = storedEntry(catalogue, "live", false);
        entry.live = true;
        id = catalogue.add(entry);
        RenderCatalogue reader(std::make_shared<DirectoryCatalogueStorage>(dir.path()));
        ASSERT_TRUE(reader.load(nullptr, nullptr));
        EXPECT_TRUE(reader.entries().empty());
        catalogue.updateEntry(id, [](CatalogueEntry& e) {
            e.live = false;
        });
    }
    QThreadPool::globalInstance()->waitForDone();
    RenderCatalogue reloaded(std::make_shared<DirectoryCatalogueStorage>(dir.path()));
    ASSERT_TRUE(reloaded.load(nullptr, nullptr));
    ASSERT_EQ(reloaded.entries().size(), 1u);
    EXPECT_EQ(reloaded.entries()[0].id, id);
    EXPECT_FALSE(reloaded.entries()[0].live);
}

TEST(RenderCatalogueTest, SaveIntoBundleCarriesTheCatalogue)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString work = dir.filePath(QString::fromUtf8("work"));
    const QString bundle = dir.filePath(QString::fromUtf8("shot.ntpz"));
    std::shared_ptr<ProjectCatalogueStorage> storage = std::make_shared<ProjectCatalogueStorage>(work, QString(), QString());
    ASSERT_TRUE(storage->isLocked());
    EXPECT_TRUE(storage->isTemporary());
    EXPECT_EQ(storage->root(), QDir(work).absolutePath());

    Serialization::CatalogueAutoOptions options;
    options.enabled = true;
    options.limitSeconds = 30.;
    options.waitSeconds = 5.;
    std::string id;
    {
        RenderCatalogue catalogue(storage);
        catalogue.setAutoOptions(options);
        id = catalogue.add(storedEntry(catalogue, "kept", false));
        catalogue.flush();
        EXPECT_TRUE(QFileInfo::exists(QDir(work).filePath(QString::fromUtf8("index.yaml"))));

        writeProjectOnlyBundle(bundle);
        catalogue.saveIntoBundle(bundle, bundle, 0);
        catalogue.flush();
        EXPECT_TRUE(catalogue.takeSaveErrors().empty());
        EXPECT_FALSE(storage->isTemporary());
        EXPECT_EQ(storage->bundlePath(), bundle);
        EXPECT_EQ(storage->location(), bundle);
    }
    storage.reset();

    const Serialization::ProjectBundleReader reader(bundle.toStdString());
    const std::vector<std::string> members = reader.archiveMembersUnder(Serialization::kBundleCatalogueFolder);
    EXPECT_EQ(members.size(), 4u);
    EXPECT_NE(std::find(members.begin(), members.end(), "catalogue/index.yaml"), members.end());
    EXPECT_NE(std::find(members.begin(), members.end(), "catalogue/" + CatalogueEntry::imageMember(id)), members.end());

    const QString reopenedWork = dir.filePath(QString::fromUtf8("reopened"));
    {
        std::shared_ptr<ProjectCatalogueStorage> reopened = std::make_shared<ProjectCatalogueStorage>(reopenedWork, bundle, QString());
        RenderCatalogue catalogue(reopened);
        std::string error;
        ASSERT_TRUE(catalogue.load(nullptr, &error)) << error;
        ASSERT_EQ(catalogue.entries().size(), 1u);
        const CatalogueEntry entry = catalogue.entries()[0];
        EXPECT_EQ(entry.id, id);
        EXPECT_FALSE(entry.imageMissing);
        EXPECT_TRUE(catalogue.autoOptions() == options);
        EXPECT_TRUE(reopened->exists(entry.graphPath));
        EXPECT_FALSE(QFileInfo::exists(catalogue.absolutePath(entry.graphPath)));
        EXPECT_FALSE(reopened->isMaterialized(entry.graphPath));
        ASSERT_TRUE(reopened->materialize(entry.graphPath, &error)) << error;
        EXPECT_TRUE(reopened->isMaterialized(entry.graphPath));
        EXPECT_EQ(readFile(catalogue.absolutePath(entry.graphPath)), QByteArray::fromStdString("kept:" + entry.graphPath));
    }
    QThreadPool::globalInstance()->waitForDone();
    EXPECT_FALSE(QFileInfo::exists(reopenedWork));
}

TEST(RenderCatalogueTest, SaveOverAnExistingBundleReplacesItWhole)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString bundle = dir.filePath(QString::fromUtf8("shot.ntpz"));
    writeProjectOnlyBundle(bundle);
    const QString projectArchive = dir.filePath(QString::fromUtf8(".natron-new-test"));
    writeProjectOnlyBundle(projectArchive);

    std::shared_ptr<ProjectCatalogueStorage> storage = std::make_shared<ProjectCatalogueStorage>(dir.filePath(QString::fromUtf8("work")), bundle, QString());
    RenderCatalogue catalogue(storage);
    const std::string id = catalogue.add(storedEntry(catalogue, "over", false));
    std::optional<RenderCatalogue::BundleSaveOutcome> outcome;
    catalogue.saveIntoBundle(projectArchive, bundle, 1, [&outcome](RenderCatalogue::BundleSaveOutcome result) { outcome = result; });
    catalogue.flush();
    ASSERT_TRUE(outcome.has_value());
    EXPECT_EQ(*outcome, RenderCatalogue::BundleSaveOutcome::eComplete);
    EXPECT_TRUE(catalogue.takeSaveErrors().empty());
    EXPECT_FALSE(QFileInfo::exists(projectArchive));
    EXPECT_TRUE(QFileInfo::exists(bundle + QString::fromUtf8(".~1~")));
    const Serialization::ProjectBundleReader previous((bundle + QString::fromUtf8(".~1~")).toStdString());
    EXPECT_TRUE(previous.archiveMembersUnder(Serialization::kBundleCatalogueFolder).empty());
    const Serialization::ProjectBundleReader saved(bundle.toStdString());
    EXPECT_EQ(saved.archiveMembersUnder(Serialization::kBundleCatalogueFolder).size(), 4u);
    EXPECT_TRUE(saved.findMember("catalogue/" + CatalogueEntry::thumbnailMember(id)).has_value());
}

TEST(RenderCatalogueTest, WorkFolderWinsOverTheBundleAndIsLocked)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString bundle = dir.filePath(QString::fromUtf8("shot.ntpz"));
    const QString work = dir.filePath(QString::fromUtf8("work"));
    std::string savedId;
    {
        std::shared_ptr<ProjectCatalogueStorage> storage = std::make_shared<ProjectCatalogueStorage>(dir.filePath(QString::fromUtf8("first")), QString(), QString());
        RenderCatalogue catalogue(storage);
        savedId = catalogue.add(storedEntry(catalogue, "saved", false));
        writeProjectOnlyBundle(bundle);
        catalogue.saveIntoBundle(bundle, bundle, 0);
        catalogue.flush();
    }

    std::string addedId;
    {
        std::shared_ptr<ProjectCatalogueStorage> storage = std::make_shared<ProjectCatalogueStorage>(work, bundle, QString());
        ASSERT_TRUE(storage->isLocked());
        EXPECT_TRUE(ProjectCatalogueStorage::isWorkFolderInUse(work));
        {
            ProjectCatalogueStorage second(work, bundle, QString());
            EXPECT_FALSE(second.isLocked());
        }
        EXPECT_TRUE(QFileInfo::exists(work));

        RenderCatalogue catalogue(storage);
        ASSERT_TRUE(catalogue.load(nullptr, nullptr));
        ASSERT_EQ(catalogue.entries().size(), 1u);
        EXPECT_TRUE(catalogue.remove(savedId));
        addedId = catalogue.add(storedEntry(catalogue, "added", false));
        catalogue.flush();
        // As a crash would: the folder outlives the session.
        storage->keepFiles();
    }
    QThreadPool::globalInstance()->waitForDone();
    ASSERT_TRUE(QFileInfo::exists(work));
    EXPECT_FALSE(ProjectCatalogueStorage::isWorkFolderInUse(work));

    {
        std::shared_ptr<ProjectCatalogueStorage> recovered = std::make_shared<ProjectCatalogueStorage>(work, bundle, QString());
        ASSERT_TRUE(recovered->isLocked());
        RenderCatalogue catalogue(recovered);
        ASSERT_TRUE(catalogue.load(nullptr, nullptr));
        ASSERT_EQ(catalogue.entries().size(), 1u);
        EXPECT_EQ(catalogue.entries()[0].id, addedId);
        EXPECT_FALSE(catalogue.entries()[0].imageMissing);
    }
    QThreadPool::globalInstance()->waitForDone();
    EXPECT_FALSE(QFileInfo::exists(work));
    const Serialization::ProjectBundleReader untouched(bundle.toStdString());
    EXPECT_TRUE(untouched.findMember("catalogue/" + CatalogueEntry::imageMember(savedId)).has_value());
}

TEST(RenderCatalogueTest, FolderProjectCatalogueIsReadInPlace)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString base = dir.filePath(QString::fromUtf8("shot/catalogue"));
    std::string id;
    {
        RenderCatalogue catalogue(std::make_shared<DirectoryCatalogueStorage>(base));
        id = catalogue.add(storedEntry(catalogue, "folder", false));
        catalogue.flush();
    }
    QThreadPool::globalInstance()->waitForDone();

    std::shared_ptr<ProjectCatalogueStorage> storage = std::make_shared<ProjectCatalogueStorage>(dir.filePath(QString::fromUtf8("work")), QString(), base);
    EXPECT_FALSE(storage->isTemporary());
    RenderCatalogue catalogue(storage);
    ASSERT_TRUE(catalogue.load(nullptr, nullptr));
    ASSERT_EQ(catalogue.entries().size(), 1u);
    const CatalogueEntry entry = catalogue.entries()[0];
    EXPECT_EQ(QDir(QFileInfo(catalogue.absolutePath(entry.imagePath)).absolutePath()).absolutePath(), QDir(QDir(base).filePath(QString::fromStdString(id))).absolutePath());

    const QString bundle = dir.filePath(QString::fromUtf8("shot.ntp"));
    writeProjectOnlyBundle(bundle);
    catalogue.saveIntoBundle(bundle, bundle, 0);
    catalogue.flush();
    EXPECT_TRUE(catalogue.takeSaveErrors().empty());
    EXPECT_EQ(storage->bundlePath(), bundle);
    const Serialization::ProjectBundleReader saved(bundle.toStdString());
    const std::optional<std::span<const std::byte>> image = saved.findMember("catalogue/" + entry.imagePath);
    ASSERT_TRUE(image.has_value());
    EXPECT_EQ(QByteArray(reinterpret_cast<const char*>(image->data()), (int)image->size()), QByteArray::fromStdString("folder:" + entry.imagePath));
    EXPECT_TRUE(QFileInfo::exists(QDir(base).filePath(QString::fromStdString(entry.imagePath))));
}

TEST(RenderCatalogueTest, TemporaryStoreIsRemovedWithIt)
{
    QString root;
    {
        DirectoryCatalogueStorage storage;
        root = storage.root();
        EXPECT_TRUE(writeFile(storage.stagingPath("x/image.exr"), "data"));
        std::string error;
        EXPECT_TRUE(storage.commitMember("x/image.exr", &error)) << error;
        EXPECT_TRUE(storage.exists("x/image.exr"));
    }
    EXPECT_FALSE(QFileInfo::exists(root));
}

TEST(RenderCatalogueTest, TruncatedIndexLoadsReadableEntries)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    {
        RenderCatalogue catalogue(std::make_shared<DirectoryCatalogueStorage>(dir.path()));
        catalogue.add(storedEntry(catalogue, "one", false));
        catalogue.add(storedEntry(catalogue, "two", false));
        catalogue.add(storedEntry(catalogue, "three", false));
    }
    QThreadPool::globalInstance()->waitForDone();
    const QString indexPath = QDir(dir.path()).filePath(QString::fromUtf8("index.yaml"));
    QByteArray text = readFile(indexPath);
    const int lastEntry = text.lastIndexOf("---\n");
    ASSERT_GT(lastEntry, 0);
    const int cut = text.indexOf("layers", lastEntry);
    ASSERT_GT(cut, lastEntry);
    text.truncate(cut + 12);
    ASSERT_TRUE(writeFile(indexPath, text));

    RenderCatalogue reloaded(std::make_shared<DirectoryCatalogueStorage>(dir.path()));
    std::vector<std::string> warnings;
    std::string error;
    ASSERT_TRUE(reloaded.load(&warnings, &error)) << error;
    ASSERT_EQ(reloaded.entries().size(), 2u);
    EXPECT_EQ(reloaded.entries()[0].name, "one");
    EXPECT_EQ(reloaded.entries()[1].name, "two");
    EXPECT_EQ(warnings.size(), 1u);
}

TEST(RenderCatalogueTest, IndexCutAtAnEntryBoundaryWarns)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    {
        RenderCatalogue catalogue(std::make_shared<DirectoryCatalogueStorage>(dir.path()));
        catalogue.add(storedEntry(catalogue, "one", false));
        catalogue.add(storedEntry(catalogue, "two", false));
    }
    QThreadPool::globalInstance()->waitForDone();
    const QString indexPath = QDir(dir.path()).filePath(QString::fromUtf8("index.yaml"));
    QByteArray text = readFile(indexPath);
    text.truncate(text.lastIndexOf("---\n"));
    ASSERT_TRUE(writeFile(indexPath, text));

    RenderCatalogue reloaded(std::make_shared<DirectoryCatalogueStorage>(dir.path()));
    std::vector<std::string> warnings;
    ASSERT_TRUE(reloaded.load(&warnings, nullptr));
    EXPECT_EQ(reloaded.entries().size(), 1u);
    EXPECT_EQ(warnings.size(), 1u);
}

TEST(RenderCatalogueTest, SupersededSaveLeavesTheFileAlone)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString bundle = dir.filePath(QString::fromUtf8("shot.ntpz"));
    writeProjectOnlyBundle(bundle);
    const QByteArray before = readFile(bundle);
    const QString projectArchive = dir.filePath(QString::fromUtf8(".natron-new-test"));
    writeProjectOnlyBundle(projectArchive);

    std::shared_ptr<ProjectCatalogueStorage> storage = std::make_shared<ProjectCatalogueStorage>(dir.filePath(QString::fromUtf8("work")), bundle, QString());
    RenderCatalogue catalogue(storage);
    catalogue.add(storedEntry(catalogue, "late", false));
    catalogue.flush();
    // Holding the writer makes the newer save land between the older save's queueing and its run.
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    catalogue.afterQueuedWrites([released]() { released.wait(); });
    std::optional<RenderCatalogue::BundleSaveOutcome> outcome;
    catalogue.saveIntoBundle(projectArchive, bundle, 1, [&outcome](RenderCatalogue::BundleSaveOutcome result) { outcome = result; });
    {
        std::unique_lock<std::mutex> publishing = RenderCatalogue::supersedeSaves(bundle);
        EXPECT_TRUE(publishing.owns_lock());
    }
    release.set_value();
    catalogue.flush();
    ASSERT_TRUE(outcome.has_value());
    EXPECT_EQ(*outcome, RenderCatalogue::BundleSaveOutcome::eSuperseded);
    EXPECT_FALSE(QFileInfo::exists(projectArchive));
    EXPECT_FALSE(QFileInfo::exists(bundle + QString::fromUtf8(".~1~")));
    EXPECT_EQ(readFile(bundle), before);
}

TEST(RenderCatalogueTest, SavesToTwoNewFilesKeepTheCatalogueInBoth)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString first = dir.filePath(QString::fromUtf8("first.ntpz"));
    const QString second = dir.filePath(QString::fromUtf8("second.ntpz"));
    std::shared_ptr<ProjectCatalogueStorage> storage = std::make_shared<ProjectCatalogueStorage>(dir.filePath(QString::fromUtf8("work")), QString(), QString());
    RenderCatalogue catalogue(storage);
    const std::string id = catalogue.add(storedEntry(catalogue, "both", false));
    catalogue.flush();
    // Holding the writer queues the second save before the first one runs.
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    catalogue.afterQueuedWrites([released]() { released.wait(); });
    std::optional<RenderCatalogue::BundleSaveOutcome> firstOutcome, secondOutcome;
    writeProjectOnlyBundle(first);
    catalogue.saveIntoBundle(first, first, 0, [&firstOutcome](RenderCatalogue::BundleSaveOutcome result) { firstOutcome = result; });
    writeProjectOnlyBundle(second);
    catalogue.saveIntoBundle(second, second, 0, [&secondOutcome](RenderCatalogue::BundleSaveOutcome result) { secondOutcome = result; });
    release.set_value();
    catalogue.flush();
    ASSERT_TRUE(firstOutcome.has_value());
    ASSERT_TRUE(secondOutcome.has_value());
    EXPECT_EQ(*firstOutcome, RenderCatalogue::BundleSaveOutcome::eComplete);
    EXPECT_EQ(*secondOutcome, RenderCatalogue::BundleSaveOutcome::eComplete);
    EXPECT_TRUE(catalogue.takeSaveErrors().empty());
    EXPECT_EQ(storage->bundlePath(), second);
    for (const QString& bundle : { first, second }) {
        const Serialization::ProjectBundleReader saved(bundle.toStdString());
        EXPECT_TRUE(saved.findMember("catalogue/index.yaml").has_value()) << bundle.toStdString();
        EXPECT_TRUE(saved.findMember("catalogue/" + CatalogueEntry::imageMember(id)).has_value()) << bundle.toStdString();
    }
}

TEST(RenderCatalogueTest, ClosingDoesNotWaitForAQueuedSave)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString work = dir.filePath(QString::fromUtf8("work"));
    const QString bundle = dir.filePath(QString::fromUtf8("shot.ntpz"));
    std::shared_ptr<ProjectCatalogueStorage> storage = std::make_shared<ProjectCatalogueStorage>(work, QString(), QString());
    std::unique_ptr<RenderCatalogue> catalogue(new RenderCatalogue(storage));
    storage.reset();
    const std::string queuedId = catalogue->add(storedEntry(*catalogue, "queued", false));
    catalogue->flush();

    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    const std::shared_ptr<std::atomic<bool>> timedOut = std::make_shared<std::atomic<bool>>(false);
    catalogue->afterQueuedWrites([released, timedOut]() {
        if (released.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
            timedOut->store(true);
        }
    });
    const std::shared_ptr<std::atomic<int>> outcome = std::make_shared<std::atomic<int>>(-1);
    writeProjectOnlyBundle(bundle);
    catalogue->saveIntoBundle(bundle, bundle, 0, [outcome](RenderCatalogue::BundleSaveOutcome result) { outcome->store(static_cast<int>(result)); });
    const std::string laterId = catalogue->add(storedEntry(*catalogue, "later", false));
    catalogue.reset();
    release.set_value();

    RenderCatalogue::waitForBundleCopies(bundle);
    EXPECT_FALSE(timedOut->load());
    EXPECT_EQ(outcome->load(), static_cast<int>(RenderCatalogue::BundleSaveOutcome::eComplete));
    QThreadPool::globalInstance()->waitForDone();
    EXPECT_FALSE(QFileInfo::exists(work));
    const Serialization::ProjectBundleReader saved(bundle.toStdString());
    EXPECT_TRUE(saved.findMember("catalogue/" + CatalogueEntry::imageMember(queuedId)).has_value());
    EXPECT_TRUE(saved.findMember("catalogue/" + CatalogueEntry::imageMember(laterId)).has_value());
}

TEST(RenderCatalogueTest, ReopeningDuringASaveLoadsOnceTheSaveIsIn)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString work = dir.filePath(QString::fromUtf8("work"));
    const QString reopenedWork = dir.filePath(QString::fromUtf8("reopened"));
    const QString bundle = dir.filePath(QString::fromUtf8("shot.ntpz"));
    const QString resave = dir.filePath(QString::fromUtf8("shot.resave.ntpz"));
    std::shared_ptr<ProjectCatalogueStorage> storage = std::make_shared<ProjectCatalogueStorage>(work, QString(), QString());
    std::unique_ptr<RenderCatalogue> closing(new RenderCatalogue(storage));
    storage.reset();
    Serialization::CatalogueAutoOptions options;
    options.enabled = true;
    options.limitSeconds = 12.;
    closing->setAutoOptions(options);
    const std::string savedId = closing->add(storedEntry(*closing, "saved", false));
    closing->flush();

    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    closing->afterQueuedWrites([released]() { released.wait(); });
    std::optional<RenderCatalogue::BundleSaveOutcome> closingOutcome, resaveOutcome;
    writeProjectOnlyBundle(bundle);
    closing->saveIntoBundle(bundle, bundle, 0, [&closingOutcome](RenderCatalogue::BundleSaveOutcome result) { closingOutcome = result; });
    closing.reset();
    EXPECT_TRUE(RenderCatalogue::bundleCopiesRunning(bundle));

    std::shared_ptr<ProjectCatalogueStorage> reopenedStorage = std::make_shared<ProjectCatalogueStorage>(reopenedWork, bundle, QString());
    RenderCatalogue reopened(reopenedStorage);
    reopened.loadAfterBundleCopies(bundle);
    EXPECT_TRUE(reopened.isLoadPending());
    EXPECT_TRUE(reopened.entries().empty());
    const std::string laterId = reopened.add(storedEntry(reopened, "later", false));
    // Queued while the load waits, this save must not supersede the one the load waits for.
    writeProjectOnlyBundle(resave);
    reopened.saveIntoBundle(resave, bundle, 0, [&resaveOutcome](RenderCatalogue::BundleSaveOutcome result) { resaveOutcome = result; });

    release.set_value();
    RenderCatalogue::waitForBundleCopies(bundle);
    reopened.flush();
    EXPECT_FALSE(reopened.isLoadPending());
    ASSERT_TRUE(closingOutcome.has_value());
    ASSERT_TRUE(resaveOutcome.has_value());
    EXPECT_EQ(*closingOutcome, RenderCatalogue::BundleSaveOutcome::eComplete);
    EXPECT_EQ(*resaveOutcome, RenderCatalogue::BundleSaveOutcome::eComplete);
    EXPECT_TRUE(reopened.takeSaveErrors().empty());
    const std::vector<CatalogueEntry> entries = reopened.entries();
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0].id, savedId);
    EXPECT_EQ(entries[1].id, laterId);
    EXPECT_TRUE(reopened.autoOptions() == options);
    const Serialization::ProjectBundleReader saved(bundle.toStdString());
    EXPECT_TRUE(saved.findMember("catalogue/" + CatalogueEntry::imageMember(savedId)).has_value());
    EXPECT_TRUE(saved.findMember("catalogue/" + CatalogueEntry::imageMember(laterId)).has_value());
}

TEST(RenderCatalogueTest, MissingImageIsReportedOnce)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString work = dir.filePath(QString::fromUtf8("work"));
    const QString bundle = dir.filePath(QString::fromUtf8("shot.ntpz"));
    std::shared_ptr<ProjectCatalogueStorage> storage = std::make_shared<ProjectCatalogueStorage>(work, QString(), QString());
    RenderCatalogue catalogue(storage);
    const CatalogueEntry entry = storedEntry(catalogue, "gone", false);
    catalogue.add(entry);
    catalogue.flush();
    ASSERT_TRUE(QFile::remove(QDir(work).filePath(QString::fromStdString(entry.imagePath))));

    const auto missingReports = [&catalogue]() {
        int count = 0;
        for (const std::string& error : catalogue.takeSaveErrors()) {
            if (error.find("lacks files") != std::string::npos) {
                ++count;
            }
        }

        return count;
    };
    for (int save = 0; save < 2; ++save) {
        writeProjectOnlyBundle(bundle);
        std::optional<RenderCatalogue::BundleSaveOutcome> outcome;
        catalogue.saveIntoBundle(bundle, bundle, 0, [&outcome](RenderCatalogue::BundleSaveOutcome result) { outcome = result; });
        catalogue.flush();
        ASSERT_TRUE(outcome.has_value());
        EXPECT_EQ(*outcome, RenderCatalogue::BundleSaveOutcome::eComplete);
        EXPECT_EQ(missingReports(), (save == 0) ? 1 : 0) << "save " << save;
    }
}

TEST(RenderCatalogueTest, MissingImageIsFlagged)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::string imagePath;
    {
        RenderCatalogue catalogue(std::make_shared<DirectoryCatalogueStorage>(dir.path()));
        const CatalogueEntry entry = storedEntry(catalogue, "gone", false);
        imagePath = entry.imagePath;
        catalogue.add(entry);
        catalogue.add(storedEntry(catalogue, "kept", false));
    }
    QThreadPool::globalInstance()->waitForDone();
    ASSERT_TRUE(QFile::remove(QDir(dir.path()).filePath(QString::fromStdString(imagePath))));

    RenderCatalogue reloaded(std::make_shared<DirectoryCatalogueStorage>(dir.path()));
    ASSERT_TRUE(reloaded.load(nullptr, nullptr));
    ASSERT_EQ(reloaded.entries().size(), 2u);
    EXPECT_TRUE(reloaded.entries()[0].imageMissing);
    EXPECT_FALSE(reloaded.entries()[1].imageMissing);
}

TEST(RenderCatalogueTest, MissingIndexIsAnEmptyCatalogue)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    RenderCatalogue catalogue(std::make_shared<DirectoryCatalogueStorage>(dir.filePath(QString::fromUtf8("none.catalogue"))));
    std::string error;
    EXPECT_TRUE(catalogue.load(nullptr, &error)) << error;
    EXPECT_TRUE(catalogue.entries().empty());
}

TEST(RenderCatalogueTest, IndexYamlRoundTrips)
{
    Serialization::CatalogueIndex index;
    index.autoOptions.enabled = true;
    index.autoOptions.limitSeconds = 12.5;
    Serialization::CatalogueIndexEntry record;
    record.id = RenderCatalogue::newEntryId();
    record.name = "a: \"quoted\" name";
    record.notes = "line\n---\nline";
    record.status = "stopped";
    record.statusMessage = "stopped by the user";
    record.incomplete = true;
    record.layers = { "RGBA" };
    index.entries.push_back(record);
    Serialization::YamlWarnings warnings;
    const Serialization::CatalogueIndex decoded = Serialization::decodeCatalogueIndexYaml(Serialization::encodeCatalogueIndexYaml(index), &warnings);
    EXPECT_TRUE(warnings.empty());
    EXPECT_TRUE(decoded == index);
}
