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
#include <atomic>
#include <initializer_list>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include <gtest/gtest.h>

// clang-format off
CLANG_DIAG_OFF(deprecated-declarations)
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
CLANG_DIAG_ON(deprecated-declarations)
// clang-format on

#include "Engine/AssetGalleryScan.h"

NATRON_NAMESPACE_USING

using AssetGalleryScan::AssetEntry;
using AssetGalleryScan::AssetKind;
using AssetGalleryScan::ScanReport;

namespace {

bool
touch(const QString& root,
      const QString& relPath,
      const QByteArray& content = QByteArray())
{
    const QString path = QDir(root).filePath(relPath);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) {
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }

    return file.write(content) == content.size();
}

// A component as USDComponentOutput publishes it under Location <dir>/<name>.usd with every
// optional output on: parts, thumbnail, textures, sidecar layers and variant layers.
bool
publishComponent(const QString& root,
                 const QString& dir,
                 const QString& name,
                 const QStringList& variants)
{
    const QString prefix = dir + QLatin1Char('/');
    bool ok = touch(root, prefix + name + QString::fromLatin1(".usd"), "#usda 1.0\n");
    for (const char* part : { "payload.usdc", "geo.usdc", "mtl.usdc", "extra.usdc", "thumbnail.png", "textures/wood_diffuse.png", "textures/wood_rough.exr" }) {
        ok = ok && touch(root, prefix + QString::fromLatin1(part));
    }
    ok = ok && touch(root, prefix + name + QString::fromLatin1("_layer1.usd"));
    for (const QString& variant : variants) {
        ok = ok && touch(root, prefix + QString::fromLatin1("variants/") + name + QLatin1Char('_') + variant + QString::fromLatin1(".usd"));
    }

    return ok;
}

struct ScanResult {
    std::vector<AssetEntry> entries;
    ScanReport report;
    int batches = 0;
};

ScanResult
scan(const QString& root,
     const QStringList& skipRoots = QStringList())
{
    ScanResult result;
    std::atomic<bool> cancelled(false);
    result.report = AssetGalleryScan::scanRoot(root, skipRoots, cancelled, [&result](std::vector<AssetEntry>&& batch) {
        ++result.batches;
        result.entries.insert(result.entries.end(), batch.begin(), batch.end());
    });

    return result;
}

std::vector<std::string>
sortedRelPaths(const std::vector<AssetEntry>& entries,
               AssetKind kind)
{
    std::vector<std::string> paths;
    for (const AssetEntry& entry : entries) {
        if (entry.kind == kind) {
            paths.push_back(entry.relPath.toStdString());
        }
    }
    std::sort(paths.begin(), paths.end());

    return paths;
}

std::vector<std::string>
strings(std::initializer_list<const char*> items)
{
    std::vector<std::string> result;
    for (const char* item : items) {
        result.push_back(item);
    }
    std::sort(result.begin(), result.end());

    return result;
}

const AssetEntry*
findEntry(const std::vector<AssetEntry>& entries,
          const char* relPath)
{
    for (const AssetEntry& entry : entries) {
        if (entry.relPath == QString::fromUtf8(relPath)) {
            return &entry;
        }
    }

    return nullptr;
}

QString
canonicalPath(const QTemporaryDir& dir)
{
    return QFileInfo(dir.path()).canonicalFilePath();
}

} // anon namespace

TEST(AssetGalleryScan, ComponentFolderListedOnceWithThumbnail)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonicalPath(dir);
    ASSERT_TRUE(publishComponent(root, QString::fromLatin1("assets/chair"), QString::fromLatin1("chair"), QStringList() << QString::fromLatin1("red")));
    ASSERT_TRUE(touch(root, QString::fromLatin1("assets/lamp/lamp.usdc")));
    ASSERT_TRUE(touch(root, QString::fromLatin1("assets/lamp/lamp.usda")));
    ASSERT_TRUE(touch(root, QString::fromLatin1("assets/lamp/thumbnail.jpg")));
    ASSERT_TRUE(touch(root, QString::fromLatin1("assets/rock/rock.usdc")));

    const ScanResult result = scan(root);

    EXPECT_TRUE(result.report.errors.isEmpty());
    EXPECT_FALSE(result.report.cancelled);
    EXPECT_EQ(strings({ "assets/chair/chair.usd", "assets/lamp/lamp.usda", "assets/rock/rock.usdc" }), sortedRelPaths(result.entries, AssetKind::Component));

    const AssetEntry* chair = findEntry(result.entries, "assets/chair/chair.usd");
    ASSERT_TRUE(chair != nullptr);
    EXPECT_EQ(std::string("chair"), chair->name.toStdString());
    EXPECT_EQ(root.toStdString(), chair->root.toStdString());
    EXPECT_EQ(QDir(root).filePath(QString::fromLatin1("assets/chair/thumbnail.png")).toStdString(), chair->thumbnailPath.toStdString());
    EXPECT_GT(chair->mtime, 0);

    const AssetEntry* lamp = findEntry(result.entries, "assets/lamp/lamp.usda");
    ASSERT_TRUE(lamp != nullptr);
    EXPECT_EQ(QDir(root).filePath(QString::fromLatin1("assets/lamp/thumbnail.jpg")).toStdString(), lamp->thumbnailPath.toStdString());

    const AssetEntry* rock = findEntry(result.entries, "assets/rock/rock.usdc");
    ASSERT_TRUE(rock != nullptr);
    EXPECT_TRUE(rock->thumbnailPath.isEmpty());
}

TEST(AssetGalleryScan, PartFilesAndTexturesNotListed)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonicalPath(dir);
    ASSERT_TRUE(publishComponent(root, QString::fromLatin1("chair"), QString::fromLatin1("chair"), QStringList() << QString::fromLatin1("red")));
    ASSERT_TRUE(touch(root, QString::fromLatin1("chair/textures/extra.usda")));
    ASSERT_TRUE(touch(root, QString::fromLatin1("chair/old/chair_old.usd")));

    const ScanResult result = scan(root);

    EXPECT_EQ(strings({ "chair/chair.usd" }), sortedRelPaths(result.entries, AssetKind::Component));
    EXPECT_TRUE(sortedRelPaths(result.entries, AssetKind::File).empty());
    EXPECT_EQ(strings({ "chair/variants/chair_red.usd" }), sortedRelPaths(result.entries, AssetKind::VariantLayer));
    EXPECT_EQ(2u, result.entries.size());
}

TEST(AssetGalleryScan, VariantLayersRecorded)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonicalPath(dir);
    ASSERT_TRUE(publishComponent(root, QString::fromLatin1("props/chair"), QString::fromLatin1("chair"), QStringList() << QString::fromLatin1("red") << QString::fromLatin1("oak_dark")));
    ASSERT_TRUE(touch(root, QString::fromLatin1("props/chair/variants/table_red.usd")));
    ASSERT_TRUE(touch(root, QString::fromLatin1("props/chair/variants/chair_blue.usda")));
    ASSERT_TRUE(touch(root, QString::fromLatin1("props/chair/variants/chair_.usd")));

    const ScanResult result = scan(root);

    EXPECT_EQ(strings({ "props/chair/variants/chair_oak_dark.usd", "props/chair/variants/chair_red.usd" }), sortedRelPaths(result.entries, AssetKind::VariantLayer));
    const AssetEntry* red = findEntry(result.entries, "props/chair/variants/chair_red.usd");
    ASSERT_TRUE(red != nullptr);
    EXPECT_EQ(std::string("red"), red->variant.toStdString());
    EXPECT_EQ(std::string("chair · red"), red->name.toStdString());
    EXPECT_EQ(std::string("props/chair/chair.usd"), red->componentRelPath.toStdString());
    EXPECT_EQ(QDir(root).filePath(QString::fromLatin1("props/chair/thumbnail.png")).toStdString(), red->thumbnailPath.toStdString());
    const AssetEntry* oak = findEntry(result.entries, "props/chair/variants/chair_oak_dark.usd");
    ASSERT_TRUE(oak != nullptr);
    EXPECT_EQ(std::string("oak_dark"), oak->variant.toStdString());
}

TEST(AssetGalleryScan, PlainFilesAllExtensions)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonicalPath(dir);
    for (const char* file : { "a.usd", "sets/b.usda", "sets/c.usdc", "sets/deep/d.usdz", "e.USDA", "notes.txt", "d_thumbnail.png", "sets/deep/d_thumbnail.png", "sets/deep/d_thumbnail.jpg", "sets/c_thumbnail.jpg" }) {
        ASSERT_TRUE(touch(root, QString::fromLatin1(file)));
    }

    const QDateTime thumbnailTime = QDateTime::fromMSecsSinceEpoch(1000000000000LL);
    {
        QFile thumbnail(QDir(root).filePath(QString::fromLatin1("sets/deep/d_thumbnail.png")));
        ASSERT_TRUE(thumbnail.open(QIODevice::ReadWrite));
        ASSERT_TRUE(thumbnail.setFileTime(thumbnailTime, QFileDevice::FileModificationTime));
    }

    const ScanResult result = scan(root);

    EXPECT_EQ(strings({ "a.usd", "e.USDA", "sets/b.usda", "sets/c.usdc", "sets/deep/d.usdz" }), sortedRelPaths(result.entries, AssetKind::File));
    EXPECT_EQ(result.entries.size(), sortedRelPaths(result.entries, AssetKind::File).size());
    const AssetEntry* d = findEntry(result.entries, "sets/deep/d.usdz");
    ASSERT_TRUE(d != nullptr);
    EXPECT_EQ(std::string("d"), d->name.toStdString());
    EXPECT_EQ(QDir(root).filePath(QString::fromLatin1("sets/deep/d_thumbnail.png")).toStdString(), d->thumbnailPath.toStdString());
    EXPECT_EQ(thumbnailTime.toMSecsSinceEpoch(), d->thumbnailMtime);
    EXPECT_NE(d->mtime, d->thumbnailMtime);
    const AssetEntry* c = findEntry(result.entries, "sets/c.usdc");
    ASSERT_TRUE(c != nullptr);
    EXPECT_EQ(QDir(root).filePath(QString::fromLatin1("sets/c_thumbnail.jpg")).toStdString(), c->thumbnailPath.toStdString());
    const AssetEntry* a = findEntry(result.entries, "a.usd");
    ASSERT_TRUE(a != nullptr);
    EXPECT_TRUE(a->thumbnailPath.isEmpty());
    EXPECT_EQ(qint64(0), a->thumbnailMtime);
}

TEST(AssetGalleryScan, SidecarLayerFilesHidden)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonicalPath(dir);
    for (const char* file : { "shot.usda", "shot_layer1.usda", "shot_layer12.usda", "shot_layer1.usdc", "orphan_layer1.usd", "shot_layerA.usda" }) {
        ASSERT_TRUE(touch(root, QString::fromLatin1(file)));
    }

    const ScanResult result = scan(root);

    EXPECT_EQ(strings({ "orphan_layer1.usd", "shot.usda", "shot_layer1.usdc", "shot_layerA.usda" }), sortedRelPaths(result.entries, AssetKind::File));
}

TEST(AssetGalleryScan, HiddenFoldersSkipped)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonicalPath(dir);
    for (const char* file : { ".git/objects/x.usd", ".thumbnails/y.usda", "visible/z.usdc", ".hidden.usd" }) {
        ASSERT_TRUE(touch(root, QString::fromLatin1(file)));
    }

    const ScanResult result = scan(root);

    EXPECT_EQ(strings({ "visible/z.usdc" }), sortedRelPaths(result.entries, AssetKind::File));
    EXPECT_EQ(1u, result.entries.size());
}

TEST(AssetGalleryScan, NonAsciiPathsKept)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonicalPath(dir);
    const QString name = QString::fromUtf8("stühl_椅子");
    ASSERT_TRUE(publishComponent(root, QString::fromUtf8("möbel/") + name, name, QStringList() << QString::fromUtf8("grün")));
    ASSERT_TRUE(touch(root, QString::fromUtf8("möbel/café.usda")));

    const ScanResult result = scan(root);

    const std::string component = (QString::fromUtf8("möbel/") + name + QLatin1Char('/') + name + QString::fromLatin1(".usd")).toStdString();
    const std::vector<std::string> components = sortedRelPaths(result.entries, AssetKind::Component);
    ASSERT_EQ(1u, components.size());
    EXPECT_EQ(component, components[0]);
    EXPECT_EQ(strings({ "möbel/café.usda" }), sortedRelPaths(result.entries, AssetKind::File));
    const std::vector<std::string> layers = sortedRelPaths(result.entries, AssetKind::VariantLayer);
    ASSERT_EQ(1u, layers.size());
    const AssetEntry* layer = findEntry(result.entries, layers[0].c_str());
    ASSERT_TRUE(layer != nullptr);
    EXPECT_EQ(std::string("grün"), layer->variant.toStdString());
}

TEST(AssetGalleryScan, NestedRootSkipped)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString outer = canonicalPath(dir);
    const QString inner = QDir(outer).filePath(QString::fromLatin1("lib/inner"));
    ASSERT_TRUE(touch(outer, QString::fromLatin1("top.usd")));
    ASSERT_TRUE(touch(outer, QString::fromLatin1("lib/inner/x.usd")));
    ASSERT_TRUE(touch(outer, QString::fromLatin1("lib/innerSibling/y.usd")));

    const QStringList roots = AssetGalleryScan::canonicalRoots(QStringList() << outer << inner << outer + QString::fromLatin1("/") << outer + QString::fromLatin1("/lib/../lib/inner"));
    ASSERT_EQ(2, roots.size());
    EXPECT_EQ(outer.toStdString(), roots[0].toStdString());
    EXPECT_EQ(inner.toStdString(), roots[1].toStdString());
    const QStringList outerSkips = AssetGalleryScan::nestedRoots(outer, roots);
    ASSERT_EQ(1, outerSkips.size());
    EXPECT_TRUE(AssetGalleryScan::nestedRoots(inner, roots).isEmpty());

    const ScanResult outerScan = scan(outer, outerSkips);
    EXPECT_EQ(strings({ "lib/innerSibling/y.usd", "top.usd" }), sortedRelPaths(outerScan.entries, AssetKind::File));

    const ScanResult innerScan = scan(inner, AssetGalleryScan::nestedRoots(inner, roots));
    EXPECT_EQ(strings({ "x.usd" }), sortedRelPaths(innerScan.entries, AssetKind::File));
    ASSERT_EQ(1u, innerScan.entries.size());
    EXPECT_EQ(inner.toStdString(), innerScan.entries[0].root.toStdString());
}

TEST(AssetGalleryScan, SymlinkLoopTerminates)
{
    QTemporaryDir dir;
    QTemporaryDir outside;
    ASSERT_TRUE(dir.isValid());
    ASSERT_TRUE(outside.isValid());
    const QString root = canonicalPath(dir);
    ASSERT_TRUE(touch(root, QString::fromLatin1("a/f.usd")));
    ASSERT_TRUE(QFile::link(root, QDir(root).filePath(QString::fromLatin1("a/loop"))));
    ASSERT_TRUE(QFile::link(QDir(root).filePath(QString::fromLatin1("a")), QDir(root).filePath(QString::fromLatin1("b"))));
    ASSERT_TRUE(touch(canonicalPath(outside), QString::fromLatin1("g.usda")));
    ASSERT_TRUE(QFile::link(canonicalPath(outside), QDir(root).filePath(QString::fromLatin1("shared"))));

    const ScanResult result = scan(root);

    EXPECT_FALSE(result.report.cancelled);
    EXPECT_EQ(strings({ "a/f.usd", "shared/g.usda" }), sortedRelPaths(result.entries, AssetKind::File));
    EXPECT_EQ(2u, result.entries.size());
}

TEST(AssetGalleryScan, UnreadableSubfolderReported)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonicalPath(dir);
    ASSERT_TRUE(touch(root, QString::fromLatin1("ok.usd")));
    ASSERT_TRUE(touch(root, QString::fromLatin1("locked/hidden.usd")));
    const QString locked = QDir(root).filePath(QString::fromLatin1("locked"));
    const QFileDevice::Permissions original = QFile::permissions(locked);
    ASSERT_TRUE(QFile::setPermissions(locked, QFileDevice::Permissions()));
    const bool permissionsApply = QDir(locked).entryList(QDir::Files).isEmpty();

    const ScanResult result = scan(root);

    ASSERT_TRUE(QFile::setPermissions(locked, original));
    if (!permissionsApply) {
        std::cerr << "Skipping: the folder stays readable for this user." << std::endl;

        return;
    }
    EXPECT_EQ(strings({ "ok.usd" }), sortedRelPaths(result.entries, AssetKind::File));
    ASSERT_EQ(1, result.report.unreadableDirs.size());
    EXPECT_EQ(locked.toStdString(), result.report.unreadableDirs[0].toStdString());
    EXPECT_FALSE(result.report.errors.isEmpty());
    EXPECT_FALSE(result.report.rootMissing);
    EXPECT_FALSE(result.report.rootUnreadable);
}

TEST(AssetGalleryScan, MissingRootReported)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString missing = QDir(canonicalPath(dir)).filePath(QString::fromLatin1("gone"));

    const ScanResult result = scan(missing);

    EXPECT_TRUE(result.report.rootMissing);
    EXPECT_FALSE(result.report.errors.isEmpty());
    EXPECT_TRUE(result.entries.empty());
}

TEST(AssetGalleryScan, CancelStopsEarly)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString root = canonicalPath(dir);
    const int folderCount = 5000;
    for (int i = 0; i < folderCount; ++i) {
        const QString name = QString::fromLatin1("c%1").arg(i, 4, 10, QLatin1Char('0'));
        ASSERT_TRUE(touch(root, name + QLatin1Char('/') + name + QString::fromLatin1(".usda")));
    }

    std::atomic<bool> cancelled(false);
    int callbacks = 0;
    std::size_t received = 0;
    const ScanReport report = AssetGalleryScan::scanRoot(root, QStringList(), cancelled, [&](std::vector<AssetEntry>&& batch) {
        ++callbacks;
        received += batch.size();
        if (callbacks == 3) {
            cancelled = true;
        } }, 1, 1000000);

    EXPECT_TRUE(report.cancelled);
    EXPECT_EQ(3, callbacks);
    EXPECT_EQ(3u, received);
    EXPECT_LT(report.dirsVisited, static_cast<std::size_t>(folderCount / 100));
}

TEST(AssetGalleryScan, FileKnobValueUsesProjectPath)
{
    std::map<std::string, std::string> variables;
    variables[NATRON_PROJECT_ENV_VAR_NAME] = "/work/show";
    variables["OCIO"] = "/opt/ocio";

    EXPECT_EQ(QString::fromUtf8("[Project]/library/assets/chair/chair.usd"),
              AssetGalleryScan::fileKnobValue(variables, QString::fromUtf8("/work/show/library/assets/chair/chair.usd")));
    EXPECT_EQ(QString::fromUtf8("[Project]/library/Möbel/stühl.usd"),
              AssetGalleryScan::fileKnobValue(variables, QString::fromUtf8("/work/show/library/Möbel/stühl.usd")));
    EXPECT_EQ(QString::fromUtf8("/work/showreel/chair.usd"),
              AssetGalleryScan::fileKnobValue(variables, QString::fromUtf8("/work/showreel/chair.usd")));
}

TEST(AssetGalleryScan, FileKnobValueAbsoluteWithoutProject)
{
    const QString path = QString::fromUtf8("/library/assets/chair/chair.usd");

    EXPECT_EQ(path, AssetGalleryScan::fileKnobValue(std::map<std::string, std::string>(), path));
    EXPECT_EQ(path, AssetGalleryScan::fileKnobValue(ProjectPtr(), path));

    std::map<std::string, std::string> variables;
    variables["OCIO"] = "/opt/ocio";
    EXPECT_EQ(path, AssetGalleryScan::fileKnobValue(variables, path));
}

TEST(AssetGalleryScan, FileKnobValueLongestPathVariableWins)
{
    std::map<std::string, std::string> variables;
    variables[NATRON_PROJECT_ENV_VAR_NAME] = "/show";
    variables["Library"] = "/show/library";

    EXPECT_EQ(QString::fromUtf8("[Library]/assets/chair/chair.usd"),
              AssetGalleryScan::fileKnobValue(variables, QString::fromUtf8("/show/library/assets/chair/chair.usd")));
    EXPECT_EQ(QString::fromUtf8("[Project]/sets/set.usda"),
              AssetGalleryScan::fileKnobValue(variables, QString::fromUtf8("/show/sets/set.usda")));
    EXPECT_EQ(QString::fromUtf8("[Project]/library2/rock.usdc"),
              AssetGalleryScan::fileKnobValue(variables, QString::fromUtf8("/show/library2/rock.usdc")));
}

TEST(AssetGalleryScan, FileKnobValueResolvesSymbolicLinks)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString real = canonicalPath(dir);
    ASSERT_TRUE(touch(real, QString::fromLatin1("mnt/show/library/chair/chair.usd")));
    const QString show = QDir(real).filePath(QString::fromLatin1("mnt/show"));
    const QString linked = QDir(real).filePath(QString::fromLatin1("home/show"));
    ASSERT_TRUE(QDir().mkpath(QFileInfo(linked).absolutePath()));
    ASSERT_TRUE(QFile::link(show, linked));
    const QString expected = QString::fromUtf8("[Project]/library/chair/chair.usd");

    std::map<std::string, std::string> variables;
    variables[NATRON_PROJECT_ENV_VAR_NAME] = linked.toStdString();
    EXPECT_EQ(expected, AssetGalleryScan::fileKnobValue(variables, show + QString::fromLatin1("/library/chair/chair.usd")));

    variables[NATRON_PROJECT_ENV_VAR_NAME] = show.toStdString();
    EXPECT_EQ(expected, AssetGalleryScan::fileKnobValue(variables, linked + QString::fromLatin1("/library/chair/chair.usd")));
}

TEST(AssetGalleryScan, NodeNameForAssetSanitises)
{
    const auto name = [](const char* text) { return AssetGalleryScan::nodeNameForAsset(QString::fromUtf8(text)).toStdString(); };

    EXPECT_EQ("chair", name("chair"));
    EXPECT_EQ("chair_oak", name("chair_oak"));
    EXPECT_EQ("my_chair_v2_1", name("my chair-v2.1"));
    EXPECT_EQ("p3d_rock", name("3d_rock"));
    EXPECT_EQ("Stuhl_Mobel", name("Stühl Möbel"));
    EXPECT_EQ("chair", name("__chair__"));
    EXPECT_EQ("class_", name("class"));
    EXPECT_EQ("Asset", name("椅子"));
    EXPECT_EQ("Asset", name(""));
}
