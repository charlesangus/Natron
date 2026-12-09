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
#include <iostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

// clang-format off
CLANG_DIAG_OFF(deprecated-declarations)
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
CLANG_DIAG_ON(deprecated-declarations)
// clang-format on

#include "Engine/AssetGallerySidecar.h"

NATRON_NAMESPACE_USING

using AssetGallerySidecar::AssetTagsMap;
using AssetGallerySidecar::Edit;
using AssetGallerySidecar::LoadResult;

namespace {

QString
qs(const char* text)
{
    return QString::fromUtf8(text);
}

QStringList
list(std::initializer_list<const char*> items)
{
    QStringList result;
    for (const char* item : items) {
        result.push_back(qs(item));
    }

    return result;
}

std::vector<std::string>
stdStrings(const QStringList& items)
{
    std::vector<std::string> result;
    for (const QString& item : items) {
        result.push_back(item.toStdString());
    }

    return result;
}

std::vector<std::string>
expected(std::initializer_list<const char*> items)
{
    return stdStrings(list(items));
}

QByteArray
readBytes(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return QByteArray();
    }

    return file.readAll();
}

bool
writeBytes(const QString& path,
           const QByteArray& bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }

    return file.write(bytes) == bytes.size();
}

QJsonObject
readJson(const QString& path)
{
    return QJsonDocument::fromJson(readBytes(path)).object();
}

Edit
starEdit(std::initializer_list<const char*> relPaths,
         bool star)
{
    Edit edit;
    edit.relPaths = list(relPaths);
    edit.setStar = star;

    return edit;
}

Edit
tagEdit(std::initializer_list<const char*> relPaths,
        std::initializer_list<const char*> add,
        std::initializer_list<const char*> remove)
{
    Edit edit;
    edit.relPaths = list(relPaths);
    edit.addTags = list(add);
    edit.removeTags = list(remove);

    return edit;
}

bool
hasAsset(const LoadResult& result,
         const char* relPath)
{
    return result.assets.find(qs(relPath)) != result.assets.end();
}

} // anon namespace

TEST(AssetGallerySidecar, RoundTripStarsAndTags)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = dir.path();

    const LoadResult empty = AssetGallerySidecar::load(root);
    EXPECT_TRUE(empty.error.isEmpty());
    EXPECT_TRUE(empty.editable);
    EXPECT_TRUE(empty.assets.empty());

    QString error;
    ASSERT_TRUE(AssetGallerySidecar::apply(root, starEdit({ "chair/chair.usd" }, true), &error)) << error.toStdString();
    ASSERT_TRUE(AssetGallerySidecar::apply(root, tagEdit({ "chair/chair.usd", "sets/stühl.usda" }, { " wood ", "metal", "wood", "Wood", "" }, {}), &error)) << error.toStdString();

    LoadResult loaded = AssetGallerySidecar::load(root);
    EXPECT_TRUE(loaded.error.isEmpty());
    ASSERT_EQ(2u, loaded.assets.size());
    const AssetGallerySidecar::AssetTags chair = loaded.assets[qs("chair/chair.usd")];
    EXPECT_TRUE(chair.star);
    EXPECT_EQ(expected({ "metal", "Wood", "wood" }), stdStrings(chair.tags));
    const AssetGallerySidecar::AssetTags stuhl = loaded.assets[qs("sets/stühl.usda")];
    EXPECT_FALSE(stuhl.star);
    EXPECT_EQ(expected({ "metal", "Wood", "wood" }), stdStrings(stuhl.tags));

    ASSERT_TRUE(AssetGallerySidecar::apply(root, tagEdit({ "chair/chair.usd" }, {}, { "Wood", " metal" }), &error)) << error.toStdString();
    ASSERT_TRUE(AssetGallerySidecar::apply(root, starEdit({ "chair/chair.usd" }, false), &error)) << error.toStdString();
    loaded = AssetGallerySidecar::load(root);
    const AssetGallerySidecar::AssetTags unstarred = loaded.assets[qs("chair/chair.usd")];
    EXPECT_FALSE(unstarred.star);
    EXPECT_EQ(expected({ "wood" }), stdStrings(unstarred.tags));

    const QJsonObject json = readJson(AssetGallerySidecar::sidecarPath(root));
    EXPECT_EQ(1, json.value(qs("format")).toInt());
    EXPECT_TRUE(json.value(qs("assets")).toObject().contains(qs("sets/stühl.usda")));
    EXPECT_EQ(std::string(kAssetGallerySidecarFileName), QFileInfo(AssetGallerySidecar::sidecarPath(root)).fileName().toStdString());
}

TEST(AssetGallerySidecar, ApplyMergesConcurrentEdit)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = dir.path();
    QString error;
    ASSERT_TRUE(AssetGallerySidecar::apply(root, tagEdit({ "a.usd" }, { "old" }, {}), &error)) << error.toStdString();

    const LoadResult before = AssetGallerySidecar::load(root);
    ASSERT_TRUE(before.editable);

    ASSERT_TRUE(AssetGallerySidecar::apply(root, starEdit({ "a.usd", "b.usd" }, true), &error)) << error.toStdString();

    ASSERT_TRUE(AssetGallerySidecar::apply(root, tagEdit({ "a.usd" }, { "new" }, {}), &error)) << error.toStdString();

    LoadResult after = AssetGallerySidecar::load(root);
    ASSERT_EQ(2u, after.assets.size());
    EXPECT_TRUE(after.assets[qs("a.usd")].star);
    EXPECT_EQ(expected({ "new", "old" }), stdStrings(after.assets[qs("a.usd")].tags));
    EXPECT_TRUE(after.assets[qs("b.usd")].star);
    EXPECT_TRUE(after.assets[qs("b.usd")].tags.isEmpty());
}

TEST(AssetGallerySidecar, UnknownKeysPreserved)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = dir.path();
    const QString path = AssetGallerySidecar::sidecarPath(root);
    ASSERT_TRUE(writeBytes(path, "{\"format\": 1, \"owner\": \"lookdev\", \"assets\": {"
                                 "\"a.usd\": {\"tags\": [\"wood\"], \"rating\": 4},"
                                 "\"b.usd\": [\"not\", \"an\", \"entry\"]}}"));

    QString error;
    ASSERT_TRUE(AssetGallerySidecar::apply(root, starEdit({ "a.usd" }, true), &error)) << error.toStdString();

    const QJsonObject json = readJson(path);
    EXPECT_EQ(std::string("lookdev"), json.value(qs("owner")).toString().toStdString());
    const QJsonObject assets = json.value(qs("assets")).toObject();
    const QJsonObject a = assets.value(qs("a.usd")).toObject();
    EXPECT_EQ(4, a.value(qs("rating")).toInt());
    EXPECT_TRUE(a.value(qs("star")).toBool());
    EXPECT_EQ(std::string("wood"), a.value(qs("tags")).toArray().at(0).toString().toStdString());
    EXPECT_TRUE(assets.value(qs("b.usd")).isArray());
}

TEST(AssetGallerySidecar, MalformedFileNeverOverwritten)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = dir.path();
    const QString path = AssetGallerySidecar::sidecarPath(root);
    const char* const malformed[] = {
        "{\"format\": 1, \"assets\": {\"a.usd\": {\"star\": tr",
        "",
        "[1, 2]",
        "{\"format\": 2, \"assets\": {}}",
        "{\"assets\": {}}",
        "{\"format\": 1, \"assets\": []}",
        "{\"format\": 1, \"assets\": {\"a.usd\": 3}}",
    };
    for (const char* content : malformed) {
        const QByteArray bytes(content);
        ASSERT_TRUE(writeBytes(path, bytes));

        const LoadResult loaded = AssetGallerySidecar::load(root);
        QString error;
        const bool applied = AssetGallerySidecar::apply(root, starEdit({ "a.usd" }, true), &error);

        const bool loadRefuses = !loaded.editable;
        EXPECT_FALSE(applied) << content;
        EXPECT_FALSE(error.isEmpty()) << content;
        EXPECT_EQ(bytes, readBytes(path)) << content;
        if (bytes.contains("\"a.usd\": 3")) {
            EXPECT_TRUE(loaded.editable) << content;
        } else {
            EXPECT_TRUE(loadRefuses) << content;
            EXPECT_FALSE(loaded.error.isEmpty()) << content;
        }
    }
}

TEST(AssetGallerySidecar, ReadOnlyRootRefused)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = dir.path();
    const QString path = AssetGallerySidecar::sidecarPath(root);
    QString error;
    ASSERT_TRUE(AssetGallerySidecar::apply(root, tagEdit({ "a.usd" }, { "wood" }, {}), &error)) << error.toStdString();
    const QByteArray before = readBytes(path);

    const QFileDevice::Permissions writable = QFile::permissions(root);
    ASSERT_TRUE(QFile::setPermissions(root, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
    QFile probe(QDir(root).filePath(qs("probe")));
    const bool permissionsApply = !probe.open(QIODevice::WriteOnly);
    probe.close();

    error.clear();
    const bool applied = AssetGallerySidecar::apply(root, starEdit({ "a.usd" }, true), &error);

    if (!permissionsApply) {
        QFile::remove(probe.fileName());
    }
    ASSERT_TRUE(QFile::setPermissions(root, writable));
    if (!permissionsApply) {
        std::cerr << "Skipping: the folder stays writable for this user." << std::endl;

        return;
    }
    EXPECT_FALSE(applied);
    EXPECT_FALSE(error.isEmpty());
    EXPECT_EQ(before, readBytes(path));
    const QStringList files = QDir(root).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
    EXPECT_EQ(expected({ kAssetGallerySidecarFileName }), stdStrings(files));
}

TEST(AssetGallerySidecar, MissingAssetEntriesKept)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = dir.path();
    ASSERT_TRUE(QDir().mkpath(QDir(root).filePath(qs("present"))));
    ASSERT_TRUE(writeBytes(QDir(root).filePath(qs("present/present.usd")), QByteArray()));
    ASSERT_TRUE(writeBytes(AssetGallerySidecar::sidecarPath(root), "{\"format\": 1, \"assets\": {"
                                                                   "\"gone/gone.usd\": {\"star\": true, \"tags\": [\"hero\"]}}}"));

    const LoadResult before = AssetGallerySidecar::load(root);
    EXPECT_TRUE(hasAsset(before, "gone/gone.usd"));

    QString error;
    ASSERT_TRUE(AssetGallerySidecar::apply(root, tagEdit({ "present/present.usd" }, { "hero" }, {}), &error)) << error.toStdString();

    LoadResult after = AssetGallerySidecar::load(root);
    ASSERT_TRUE(hasAsset(after, "gone/gone.usd"));
    EXPECT_TRUE(after.assets[qs("gone/gone.usd")].star);
    EXPECT_EQ(expected({ "hero" }), stdStrings(after.assets[qs("gone/gone.usd")].tags));
    EXPECT_TRUE(hasAsset(after, "present/present.usd"));
}
