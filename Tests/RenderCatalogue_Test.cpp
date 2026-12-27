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

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include "Engine/RenderCatalogue.h"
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

TEST(RenderCatalogueTest, EditsPersistAndReload)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = dir.filePath(QString::fromUtf8("shot.catalogue"));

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
    EXPECT_EQ(entries[1].sourceNodeName, "secondNode");
    EXPECT_EQ(entries[1].frame, 12.);
    EXPECT_EQ(entries[1].renderMs, 42.5);
    EXPECT_EQ(entries[1].width, 64);
    EXPECT_EQ(entries[1].height, 32);
    EXPECT_EQ(entries[1].layers, (std::vector<std::string> { "RGBA", "depth" }));
    EXPECT_FALSE(entries[1].imageMissing);
    EXPECT_EQ(readFile(reloaded.absolutePath(entries[1].imagePath)), QByteArray::fromStdString("second:" + entries[1].imagePath));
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
    RenderCatalogue reloaded(std::make_shared<DirectoryCatalogueStorage>(dir.path()));
    ASSERT_TRUE(reloaded.load(nullptr, nullptr));
    ASSERT_EQ(reloaded.entries().size(), 1u);
    EXPECT_EQ(reloaded.entries()[0].id, id);
    EXPECT_FALSE(reloaded.entries()[0].live);
}

TEST(RenderCatalogueTest, MoveToCarriesFiles)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    std::shared_ptr<DirectoryCatalogueStorage> storage = std::make_shared<DirectoryCatalogueStorage>();
    EXPECT_TRUE(storage->isTemporary());
    const QString temporaryRoot = storage->root();
    ASSERT_FALSE(temporaryRoot.isEmpty());

    RenderCatalogue catalogue(storage);
    Serialization::CatalogueAutoOptions options;
    options.enabled = true;
    options.limitSeconds = 30.;
    options.waitSeconds = 5.;
    catalogue.setAutoOptions(options);
    const std::string id = catalogue.add(storedEntry(catalogue, "moved", false));
    catalogue.flush();
    EXPECT_TRUE(QFileInfo::exists(QDir(temporaryRoot).filePath(QString::fromUtf8("index.yaml"))));

    const QString target = DirectoryCatalogueStorage::folderForProject(dir.filePath(QString::fromUtf8("shot_v002.ntp")));
    EXPECT_EQ(QFileInfo(target).fileName(), QString::fromUtf8("shot_v002.catalogue"));
    std::string error;
    ASSERT_TRUE(catalogue.moveTo(target, &error)) << error;
    EXPECT_FALSE(storage->isTemporary());
    EXPECT_FALSE(QFileInfo::exists(temporaryRoot));

    RenderCatalogue reloaded(std::make_shared<DirectoryCatalogueStorage>(target));
    ASSERT_TRUE(reloaded.load(nullptr, &error)) << error;
    ASSERT_EQ(reloaded.entries().size(), 1u);
    const CatalogueEntry entry = reloaded.entries()[0];
    EXPECT_EQ(entry.id, id);
    EXPECT_FALSE(entry.imageMissing);
    EXPECT_EQ(readFile(reloaded.absolutePath(entry.graphPath)), QByteArray::fromStdString("moved:" + entry.graphPath));
    EXPECT_TRUE(reloaded.autoOptions() == options);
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
    record.layers = { "RGBA" };
    index.entries.push_back(record);
    Serialization::YamlWarnings warnings;
    const Serialization::CatalogueIndex decoded = Serialization::decodeCatalogueIndexYaml(Serialization::encodeCatalogueIndexYaml(index), &warnings);
    EXPECT_TRUE(warnings.empty());
    EXPECT_TRUE(decoded == index);
}
