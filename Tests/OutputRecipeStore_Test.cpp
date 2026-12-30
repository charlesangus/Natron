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

#include <gtest/gtest.h>

#include <unistd.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include "Engine/Output/OutputRecipeStore.h"
#include "IccTestProfiles.h"

NATRON_NAMESPACE_USING

namespace {

typedef OutputRecipeStore::ProfileResolution Resolution;

const char* const kLabSrgbId = "7586d2ab-eef5-45d6-8da5-5132f2618249";

QString
qs(const char* text)
{
    return QString::fromUtf8(text);
}

void
writeBytes(const QString& path, const QByteArray& data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    ASSERT_EQ(data.size(), f.write(data));
}

QByteArray
asBytes(const IccTestProfiles::Bytes& b)
{
    return QByteArray(reinterpret_cast<const char*>(b.data()), static_cast<int>(b.size()));
}

QByteArray
readBytes(const QString& path)
{
    QFile f(path);

    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

OutputRecipeStore::Folders
userOnly(const QTemporaryDir& dir)
{
    OutputRecipeStore::Folders f;
    f.user = dir.filePath(qs("OutputRecipes"));

    return f;
}

const OutputRecipeStore::Entry*
byName(const OutputRecipeStore::SnapshotPtr& snap, const QString& name)
{
    for (const OutputRecipeStore::Entry& e : snap->recipes) {
        if (e.recipe.name == name) {
            return &e;
        }
    }

    return 0;
}

} // namespace

TEST(OutputRecipeStore, DuplicateEditAndDelete)
{
    QTemporaryDir tmp;
    ASSERT_TRUE(tmp.isValid());
    OutputRecipeStore store(userOnly(tmp));
    OutputRecipeStore::SnapshotPtr snap = store.refresh();
    ASSERT_EQ(5u, snap->recipes.size());
    const OutputRecipe original = snap->find(qs(kLabSrgbId))->recipe;

    OutputRecipe copy;
    QString error;
    ASSERT_TRUE(store.duplicateRecipe(qs(kLabSrgbId), &copy, &error)) << error.toStdString();
    EXPECT_EQ(qs("Lab Print (sRGB) copy"), copy.name);
    EXPECT_NE(original.id, copy.id);
    EXPECT_EQ(1, copy.revision);
    EXPECT_EQ(original.contentHash(), copy.contentHash());
    snap = store.snapshot();
    const OutputRecipeStore::Entry* entry = snap->find(copy.id);
    ASSERT_TRUE(entry);
    EXPECT_EQ(OutputRecipeStore::eOriginUser, entry->origin);
    EXPECT_FALSE(entry->readOnly);
    EXPECT_TRUE(QFileInfo::exists(entry->path));

    OutputRecipe edited = entry->recipe;
    edited.quality = 70;
    OutputRecipe saved;
    ASSERT_TRUE(store.saveRecipe(edited, &saved, &error)) << error.toStdString();
    EXPECT_EQ(2, saved.revision);
    snap = store.refresh();
    EXPECT_EQ(70, snap->find(copy.id)->recipe.quality);
    EXPECT_EQ(2, snap->find(copy.id)->recipe.revision);
    EXPECT_EQ(original.contentHash(), snap->find(qs(kLabSrgbId))->recipe.contentHash());

    OutputRecipe second;
    ASSERT_TRUE(store.duplicateRecipe(qs(kLabSrgbId), &second, &error));
    EXPECT_EQ(qs("Lab Print (sRGB) copy 2"), second.name);

    ASSERT_TRUE(store.deleteRecipe(copy.id, &error)) << error.toStdString();
    snap = store.snapshot();
    EXPECT_FALSE(snap->find(copy.id));
    EXPECT_TRUE(snap->find(second.id));
    EXPECT_EQ(6u, snap->recipes.size());
}

TEST(OutputRecipeStore, ShippedRecipesCannotBeSavedOver)
{
    QTemporaryDir tmp;
    OutputRecipeStore store(userOnly(tmp));
    store.refresh();
    bool found = false;
    OutputRecipe shipped = OutputRecipe::shippedRecipe(qs(kLabSrgbId), &found);
    ASSERT_TRUE(found);
    const QByteArray before = shipped.contentHash();
    shipped.quality = 10;
    QString error;
    EXPECT_FALSE(store.saveRecipe(shipped, 0, &error));
    EXPECT_FALSE(error.isEmpty());
    EXPECT_FALSE(store.deleteRecipe(shipped.id, &error));
    const OutputRecipeStore::SnapshotPtr snap = store.refresh();
    EXPECT_EQ(before, snap->find(qs(kLabSrgbId))->recipe.contentHash());
    EXPECT_TRUE(snap->find(qs(kLabSrgbId))->readOnly);
    EXPECT_FALSE(QDir(userOnly(tmp).user).exists() && !QDir(userOnly(tmp).user).entryList(QStringList(qs("*.json"))).isEmpty());

    // A user file with a shipped ID never hides the shipped recipe.
    OutputRecipe impostor = shipped;
    impostor.name = qs("Impostor");
    writeBytes(QDir(userOnly(tmp).user).filePath(qs("impostor.json")), impostor.toJson());
    const OutputRecipeStore::SnapshotPtr again = store.refresh();
    EXPECT_EQ(qs("Lab Print (sRGB)"), again->find(qs(kLabSrgbId))->recipe.name);
    const OutputRecipeStore::Entry* hidden = byName(again, qs("Impostor"));
    ASSERT_TRUE(hidden);
    EXPECT_TRUE(hidden->shadowed);
}

TEST(OutputRecipeStore, ChangedProfileUnderTheSameName)
{
    QTemporaryDir tmp;
    OutputRecipeStore store(userOnly(tmp));
    store.refresh();
    const QString first = tmp.filePath(qs("a/Paper.icc"));
    const QString second = tmp.filePath(qs("b/Paper.icc"));
    writeBytes(first, asBytes(IccTestProfiles::printerRgbLut()));
    writeBytes(second, asBytes(IccTestProfiles::outputMatrixVersion2()));

    OutputRecipe::ProfileRef oldRef;
    QString error;
    ASSERT_TRUE(store.importProfile(first, &oldRef, &error)) << error.toStdString();
    EXPECT_EQ(qs("Paper.icc"), oldRef.name);
    Resolution res = store.resolveProfile(oldRef, OutputRecipeStore::eRoleProof, false);
    EXPECT_EQ(Resolution::eStatusResolved, res.status);

    OutputRecipe::ProfileRef again;
    ASSERT_TRUE(store.importProfile(first, &again, &error));
    EXPECT_TRUE(again == oldRef);

    OutputRecipe::ProfileRef newRef;
    ASSERT_TRUE(store.importProfile(second, &newRef, &error)) << error.toStdString();
    EXPECT_EQ(qs("Paper.icc"), newRef.name);
    EXPECT_NE(oldRef.sha256, newRef.sha256);
    const QDir profiles(OutputRecipeStore::profilesFolder(userOnly(tmp).user));
    EXPECT_EQ(2, profiles.entryList(QDir::Files).size());

    res = store.resolveProfile(oldRef, OutputRecipeStore::eRoleProof, false);
    EXPECT_EQ(Resolution::eStatusChanged, res.status);
    ASSERT_TRUE(res.profile != nullptr);
    EXPECT_EQ(oldRef.sha256, res.profile->sha256Hex());
    ASSERT_TRUE(res.changedTo != nullptr);
    EXPECT_EQ(newRef.sha256, res.changedTo->sha256Hex());
    EXPECT_EQ(Resolution::eStatusResolved, store.resolveProfile(newRef, OutputRecipeStore::eRoleProof, false).status);

    OutputRecipe recipe = OutputRecipe::shippedRecipes()[1].duplicate(qs("Mine"));
    recipe.proofProfile = oldRef;
    EXPECT_TRUE(store.usability(recipe).proofUsable);

    ASSERT_TRUE(QFile::remove(res.path));
    store.refresh();
    res = store.resolveProfile(oldRef, OutputRecipeStore::eRoleProof, false);
    EXPECT_EQ(Resolution::eStatusChanged, res.status);
    EXPECT_FALSE(res.profile != nullptr);
    EXPECT_TRUE(res.changedTo != nullptr);
    EXPECT_FALSE(store.usability(recipe).proofUsable);
}

TEST(OutputRecipeStore, MissingProfiles)
{
    QTemporaryDir tmp;
    OutputRecipeStore store(userOnly(tmp));
    store.refresh();
    OutputRecipe recipe = OutputRecipe::shippedRecipes()[1].duplicate(qs("Mine"));

    OutputRecipeStore::Usability u = store.usability(recipe);
    EXPECT_TRUE(u.exportUsable);
    EXPECT_FALSE(u.proofUsable);
    EXPECT_FALSE(u.proofMessage.isEmpty());

    recipe.proofProfile = OutputRecipe::ProfileRef::fromFile(qs("Lustre.icc"), QString(64, QLatin1Char('c')));
    u = store.usability(recipe);
    EXPECT_TRUE(u.exportUsable);
    EXPECT_FALSE(u.proofUsable);
    EXPECT_TRUE(u.proofMessage.contains(qs("Lustre.icc"))) << u.proofMessage.toStdString();

    recipe.fileProfile = OutputRecipe::ProfileRef::fromFile(qs("Gone.icc"), QString(64, QLatin1Char('d')));
    u = store.usability(recipe);
    EXPECT_FALSE(u.exportUsable);
    EXPECT_EQ(Resolution::eStatusMissing, u.file.status);
    EXPECT_TRUE(u.exportMessage.contains(qs("Gone.icc"))) << u.exportMessage.toStdString();

    // The fine art recipe converts to the paper's profile, so it cannot export without one.
    const OutputRecipe fineArt = OutputRecipe::shippedRecipes()[3];
    EXPECT_FALSE(store.usability(fineArt).exportUsable);
    const QString printer = tmp.filePath(qs("printer.icc"));
    writeBytes(printer, asBytes(IccTestProfiles::printerRgbLut()));
    OutputRecipe::ProfileRef paper;
    QString error;
    ASSERT_TRUE(store.importProfile(printer, &paper, &error));
    OutputRecipe withPaper = fineArt.duplicate(qs("Paper"));
    withPaper.proofProfile = paper;
    EXPECT_TRUE(store.usability(withPaper).exportUsable) << store.usability(withPaper).exportMessage.toStdString();
    withPaper.fileProfile = paper;
    withPaper.allowProofProfileAsFileProfile = false;
    EXPECT_FALSE(store.usability(withPaper).exportUsable);
    EXPECT_EQ(Resolution::eStatusUnusable, store.usability(withPaper).file.status);
}

TEST(OutputRecipeStore, UnusableProfilesAreRefused)
{
    QTemporaryDir tmp;
    OutputRecipeStore store(userOnly(tmp));
    store.refresh();
    const QString grey = tmp.filePath(qs("grey.icc"));
    writeBytes(grey, asBytes(IccTestProfiles::grey()));
    OutputRecipe::ProfileRef ref;
    QString error;
    EXPECT_FALSE(store.importProfile(grey, &ref, &error));
    EXPECT_FALSE(error.isEmpty());

    const QString cmyk = tmp.filePath(qs("cmyk.icc"));
    writeBytes(cmyk, asBytes(IccTestProfiles::cmykOutput()));
    ASSERT_TRUE(store.importProfile(cmyk, &ref, &error)) << error.toStdString();
    EXPECT_EQ(Resolution::eStatusResolved, store.resolveProfile(ref, OutputRecipeStore::eRoleProof, false).status);
    EXPECT_EQ(Resolution::eStatusUnusable, store.resolveProfile(ref, OutputRecipeStore::eRoleFile, true).status);

    const QString junk = tmp.filePath(qs("junk.icc"));
    writeBytes(junk, QByteArray("not a profile"));
    EXPECT_FALSE(store.importProfile(junk, &ref, &error));
}

TEST(OutputRecipeStore, SharedFoldersShadowingAndReadOnly)
{
    QTemporaryDir tmp;
    OutputRecipeStore::Folders folders = userOnly(tmp);
    const QString shared = tmp.filePath(qs("shared"));
    folders.shared << tmp.filePath(qs("absent")) << shared;
    OutputRecipeStore store(folders);

    OutputRecipe both = OutputRecipe::shippedRecipes()[1].duplicate(qs("Both"));
    OutputRecipe sharedOnly = OutputRecipe::shippedRecipes()[0].duplicate(qs("Shared Only"));
    writeBytes(QDir(shared).filePath(qs("both.json")), both.toJson());
    writeBytes(QDir(shared).filePath(qs("shared.json")), sharedOnly.toJson());
    OutputRecipe mine = both;
    mine.name = qs("Both (mine)");
    writeBytes(QDir(folders.user).filePath(qs("both.json")), mine.toJson());

    QFile::setPermissions(shared, QFileDevice::ReadOwner | QFileDevice::ExeOwner | QFileDevice::ReadGroup | QFileDevice::ExeGroup);
    QFile::setPermissions(QDir(shared).filePath(qs("shared.json")), QFileDevice::ReadOwner | QFileDevice::ReadGroup);

    OutputRecipeStore::SnapshotPtr snap = store.refresh();
    EXPECT_TRUE(snap->unreadable.empty());
    EXPECT_EQ(8u, snap->recipes.size());
    const OutputRecipeStore::Entry* winner = snap->find(both.id);
    ASSERT_TRUE(winner);
    EXPECT_EQ(qs("Both (mine)"), winner->recipe.name);
    EXPECT_EQ(OutputRecipeStore::eOriginUser, winner->origin);
    const OutputRecipeStore::Entry* shadowed = byName(snap, qs("Both"));
    ASSERT_TRUE(shadowed);
    EXPECT_TRUE(shadowed->shadowed);
    EXPECT_EQ(winner->path, shadowed->shadowedBy);

    const OutputRecipeStore::Entry* fromShared = snap->find(sharedOnly.id);
    ASSERT_TRUE(fromShared);
    EXPECT_EQ(OutputRecipeStore::eOriginShared, fromShared->origin);
    // Root writes anywhere, so only an ordinary user sees the folder as read-only.
    if (::geteuid() != 0) {
        EXPECT_TRUE(fromShared->readOnly);
        OutputRecipe edit = fromShared->recipe;
        edit.quality = 5;
        QString error;
        EXPECT_FALSE(store.saveRecipe(edit, 0, &error));
        EXPECT_FALSE(store.deleteRecipe(edit.id, &error));
        OutputRecipe copy;
        ASSERT_TRUE(store.duplicateRecipe(edit.id, &copy, &error)) << error.toStdString();
        EXPECT_EQ(OutputRecipeStore::eOriginUser, store.snapshot()->find(copy.id)->origin);
    }

    QString error;
    ASSERT_TRUE(store.deleteRecipe(both.id, &error)) << error.toStdString();
    snap = store.snapshot();
    ASSERT_TRUE(snap->find(both.id));
    EXPECT_EQ(qs("Both"), snap->find(both.id)->recipe.name);

    QFile::setPermissions(shared, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QFile::setPermissions(QDir(shared).filePath(qs("shared.json")), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

TEST(OutputRecipeStore, DamagedAndNewerFilesAreNeverTouched)
{
    QTemporaryDir tmp;
    OutputRecipeStore store(userOnly(tmp));
    OutputRecipe recipe = OutputRecipe::shippedRecipes()[1].duplicate(qs("Newer"));
    QJsonObject newer = recipe.toJsonObject();
    newer.insert(qs("version"), 99);
    const QString newerPath = QDir(userOnly(tmp).user).filePath(recipe.id + qs(".json"));
    const QByteArray newerBytes = QJsonDocument(newer).toJson();
    writeBytes(newerPath, newerBytes);
    const QString damagedPath = QDir(userOnly(tmp).user).filePath(qs("damaged.json"));
    writeBytes(damagedPath, QByteArray("{\"format\": \"natron.outputRecipe\", "));

    const OutputRecipeStore::SnapshotPtr snap = store.refresh();
    ASSERT_EQ(2u, snap->unreadable.size());
    for (const OutputRecipeStore::Unreadable& u : snap->unreadable) {
        EXPECT_FALSE(u.reason.isEmpty()) << u.path.toStdString();
    }
    EXPECT_EQ(5u, snap->recipes.size());

    QString error;
    EXPECT_FALSE(store.saveRecipe(recipe, 0, &error));
    EXPECT_FALSE(error.isEmpty());
    EXPECT_FALSE(store.deleteRecipe(recipe.id, &error));
    EXPECT_EQ(newerBytes, readBytes(newerPath));
    EXPECT_TRUE(QFileInfo::exists(damagedPath));
}

TEST(OutputRecipeStore, ExportedRecipeImportsIntoAnEmptyStore)
{
    QTemporaryDir source;
    QTemporaryDir target;
    OutputRecipeStore from(userOnly(source));
    from.refresh();
    const QString monitor = source.filePath(qs("Monitor.icc"));
    const QString printer = source.filePath(qs("Lustre.icc"));
    writeBytes(monitor, asBytes(IccTestProfiles::monitorRgb()));
    writeBytes(printer, asBytes(IccTestProfiles::printerRgbLut()));
    OutputRecipe::ProfileRef fileRef;
    OutputRecipe::ProfileRef proofRef;
    QString error;
    ASSERT_TRUE(from.importProfile(monitor, &fileRef, &error)) << error.toStdString();
    ASSERT_TRUE(from.importProfile(printer, &proofRef, &error)) << error.toStdString();

    OutputRecipe recipe = OutputRecipe::shippedRecipes()[1].duplicate(qs("Lab Lustre"));
    recipe.fileProfile = fileRef;
    recipe.proofProfile = proofRef;
    OutputRecipe saved;
    ASSERT_TRUE(from.saveRecipe(recipe, &saved, &error)) << error.toStdString();
    const QString bundle = source.filePath(qs("export/Lab Lustre.json"));
    ASSERT_TRUE(from.exportRecipe(saved.id, bundle, true, &error)) << error.toStdString();
    const QString bare = source.filePath(qs("export/bare.json"));
    ASSERT_TRUE(from.exportRecipe(saved.id, bare, false, &error)) << error.toStdString();

    OutputRecipeStore to(userOnly(target));
    to.refresh();
    OutputRecipe imported;
    ASSERT_TRUE(to.importRecipe(bundle, &imported, &error)) << error.toStdString();
    EXPECT_EQ(saved.id, imported.id);
    EXPECT_EQ(saved.contentHash(), imported.contentHash());
    EXPECT_EQ(saved.name, imported.name);
    const OutputRecipeStore::Usability u = to.usability(imported);
    EXPECT_TRUE(u.exportUsable) << u.exportMessage.toStdString();
    EXPECT_TRUE(u.proofUsable) << u.proofMessage.toStdString();
    EXPECT_EQ(Resolution::eStatusResolved, u.file.status);
    EXPECT_EQ(fileRef.sha256, u.file.profile->sha256Hex());
    EXPECT_EQ(proofRef.sha256, u.proof.profile->sha256Hex());

    // Its ID is taken now, so a second import gets a new one.
    OutputRecipe second;
    ASSERT_TRUE(to.importRecipe(bare, &second, &error)) << error.toStdString();
    EXPECT_NE(saved.id, second.id);
    EXPECT_EQ(saved.contentHash(), second.contentHash());
    EXPECT_EQ(2, QDir(OutputRecipeStore::profilesFolder(userOnly(target).user)).entryList(QDir::Files).size());

    QTemporaryDir empty;
    OutputRecipeStore bareStore(userOnly(empty));
    bareStore.refresh();
    OutputRecipe withoutProfiles;
    ASSERT_TRUE(bareStore.importRecipe(bare, &withoutProfiles, &error)) << error.toStdString();
    EXPECT_FALSE(bareStore.usability(withoutProfiles).exportUsable);
}

TEST(OutputRecipeStore, ImportedProfilesNeverReplaceTheUsersOwn)
{
    QTemporaryDir source;
    QTemporaryDir target;
    OutputRecipeStore from(userOnly(source));
    from.refresh();
    const QString monitor = source.filePath(qs("Monitor.icc"));
    const QString printer = source.filePath(qs("Lustre.icc"));
    writeBytes(monitor, asBytes(IccTestProfiles::monitorRgb()));
    writeBytes(printer, asBytes(IccTestProfiles::printerRgbLut()));
    OutputRecipe::ProfileRef theirFile;
    OutputRecipe::ProfileRef theirProof;
    QString error;
    ASSERT_TRUE(from.importProfile(monitor, &theirFile, &error)) << error.toStdString();
    ASSERT_TRUE(from.importProfile(printer, &theirProof, &error)) << error.toStdString();
    OutputRecipe recipe = OutputRecipe::shippedRecipes()[1].duplicate(qs("Their Lustre"));
    recipe.fileProfile = theirFile;
    recipe.proofProfile = theirProof;
    OutputRecipe saved;
    ASSERT_TRUE(from.saveRecipe(recipe, &saved, &error)) << error.toStdString();
    const QString bundle = source.filePath(qs("export/Their Lustre.json"));
    ASSERT_TRUE(from.exportRecipe(saved.id, bundle, true, &error)) << error.toStdString();

    OutputRecipeStore to(userOnly(target));
    to.refresh();
    const QString ownMonitor = target.filePath(qs("in/MyMonitor.icc"));
    const QString ownLustre = target.filePath(qs("in/Lustre.icc"));
    writeBytes(ownMonitor, asBytes(IccTestProfiles::monitorRgb()));
    writeBytes(ownLustre, asBytes(IccTestProfiles::outputMatrixVersion2()));
    OutputRecipe::ProfileRef myMonitor;
    OutputRecipe::ProfileRef myLustre;
    ASSERT_TRUE(to.importProfile(ownMonitor, &myMonitor, &error)) << error.toStdString();
    ASSERT_TRUE(to.importProfile(ownLustre, &myLustre, &error)) << error.toStdString();
    ASSERT_EQ(qs("Lustre.icc"), myLustre.name);
    OutputRecipe mine = OutputRecipe::shippedRecipes()[1].duplicate(qs("My Lustre"));
    mine.proofProfile = myLustre;

    OutputRecipe imported;
    ASSERT_TRUE(to.importRecipe(bundle, &imported, &error)) << error.toStdString();

    const QDir profiles(OutputRecipeStore::profilesFolder(userOnly(target).user));
    EXPECT_EQ(3, profiles.entryList(QDir::Files | QDir::Hidden).size());
    EXPECT_EQ(asBytes(IccTestProfiles::outputMatrixVersion2()), readBytes(profiles.filePath(qs("Lustre.icc"))));
    EXPECT_EQ(Resolution::eStatusResolved, to.resolveProfile(myLustre, OutputRecipeStore::eRoleProof, false).status);
    EXPECT_TRUE(to.usability(mine).proofUsable);

    EXPECT_EQ(myMonitor.name, imported.fileProfile.name);
    EXPECT_EQ(theirFile.sha256, imported.fileProfile.sha256);
    EXPECT_EQ(qs("Lustre-%1.icc").arg(theirProof.sha256.left(8)), imported.proofProfile.name);
    EXPECT_EQ(theirProof.sha256, imported.proofProfile.sha256);
    const OutputRecipeStore::Usability u = to.usability(imported);
    EXPECT_TRUE(u.exportUsable) << u.exportMessage.toStdString();
    EXPECT_EQ(Resolution::eStatusResolved, u.file.status) << u.file.message.toStdString();
    EXPECT_EQ(Resolution::eStatusResolved, u.proof.status) << u.proof.message.toStdString();
    ASSERT_TRUE(u.proof.profile != nullptr);
    EXPECT_EQ(theirProof.sha256, u.proof.profile->sha256Hex());

    OutputRecipe again;
    ASSERT_TRUE(to.importRecipe(bundle, &again, &error)) << error.toStdString();
    EXPECT_EQ(3, profiles.entryList(QDir::Files | QDir::Hidden).size());
}

TEST(OutputRecipeStore, FileRefWithoutHashResolvesByName)
{
    QTemporaryDir tmp;
    OutputRecipeStore store(userOnly(tmp));
    store.refresh();
    const QString printer = tmp.filePath(qs("in/Lustre.icc"));
    writeBytes(printer, asBytes(IccTestProfiles::printerRgbLut()));
    OutputRecipe::ProfileRef stored;
    QString error;
    ASSERT_TRUE(store.importProfile(printer, &stored, &error)) << error.toStdString();

    const Resolution res = store.resolveProfile(OutputRecipe::ProfileRef::fromFile(qs("Lustre.icc"), QString()), OutputRecipeStore::eRoleProof, false);
    EXPECT_EQ(Resolution::eStatusResolved, res.status) << res.message.toStdString();
    ASSERT_TRUE(res.profile != nullptr);
    EXPECT_EQ(stored.sha256, res.profile->sha256Hex());
}
