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

#include "OutputRecipeStore.h"

#include <algorithm>
#include <list>
#include <map>
#include <string>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QStandardPaths>

#include "Engine/AppManager.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kExportFormat = "natron.outputRecipeExport";
const int kExportFormatVersion = 1;
const char* const kRecipeFormat = "natron.outputRecipe";

QString
tr(const char* text)
{
    return QCoreApplication::translate("OutputRecipeStore", text);
}

QString
str(const char* text)
{
    return QString::fromLatin1(text);
}

bool
isProfileFileName(const QString& fileName)
{
    const QString suffix = QFileInfo(fileName).suffix().toLower();

    return (suffix == str("icc")) || (suffix == str("icm"));
}

QString
problemsText(const std::vector<OutputRecipe::Problem>& problems)
{
    QStringList parts;
    for (const OutputRecipe::Problem& p : problems) {
        parts << (p.field.isEmpty() ? p.message : (p.field + str(" ") + p.message));
    }

    return parts.join(str("; "));
}

bool
readFile(const QString& path, QByteArray* data, QString* error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = tr("cannot be read: %1").arg(file.errorString());

        return false;
    }
    *data = file.readAll();

    return true;
}

bool
writeFile(const QString& path, const QByteArray& data, QString* error)
{
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath())) {
        *error = tr("Cannot make the folder %1.").arg(info.absolutePath());

        return false;
    }
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || (out.write(data) != data.size()) || !out.commit()) {
        *error = tr("Cannot write %1: %2").arg(path, out.errorString());

        return false;
    }

    return true;
}

bool
folderWritable(const QString& folder)
{
    const QFileInfo info(folder);

    return info.isDir() && info.isWritable();
}

} // namespace

const OutputRecipeStore::Entry*
OutputRecipeStore::Snapshot::find(const QString& id) const
{
    for (const Entry& e : recipes) {
        if (!e.shadowed && (e.recipe.id == id)) {
            return &e;
        }
    }

    return 0;
}

OutputRecipeStore::Folders
OutputRecipeStore::Folders::defaults()
{
    Folders f;
    f.user = QDir::cleanPath(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + str("/OutputRecipes"));
    if (!appPTR || !appPTR->getCurrentSettings()) {
        return f;
    }
    std::list<std::string> paths;
    appPTR->getCurrentSettings()->getRecipeFolders(&paths);
    for (const std::string& p : paths) {
        QString path = QString::fromUtf8(p.c_str()).trimmed();
        if (path.isEmpty()) {
            continue;
        }
        if ((path == str("~")) || path.startsWith(str("~/"))) {
            path = QDir::homePath() + path.mid(1);
        }
        // A relative entry would resolve against whatever working directory this launch has.
        if (QDir::isRelativePath(path)) {
            continue;
        }
        path = QDir::cleanPath(path);
        if ((path != f.user) && !f.shared.contains(path)) {
            f.shared << path;
        }
    }

    return f;
}

OutputRecipeStore::OutputRecipeStore(const Folders& folders)
    : _folders(folders)
{
    std::shared_ptr<Snapshot> initial = std::make_shared<Snapshot>();
    initial->folders = folders;
    for (const OutputRecipe& r : OutputRecipe::shippedRecipes()) {
        Entry e;
        e.recipe = r;
        initial->recipes.push_back(e);
    }
    _snapshot = initial;
}

std::shared_ptr<OutputRecipeStore>
OutputRecipeStore::instance()
{
    static const std::shared_ptr<OutputRecipeStore> store = std::make_shared<OutputRecipeStore>(Folders::defaults());

    return store;
}

OutputRecipeStore::Folders
OutputRecipeStore::folders() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);

    return _folders;
}

void
OutputRecipeStore::setFolders(const Folders& folders)
{
    std::lock_guard<std::mutex> lock(_stateMutex);
    _folders = folders;
}

OutputRecipeStore::SnapshotPtr
OutputRecipeStore::snapshot() const
{
    std::lock_guard<std::mutex> lock(_stateMutex);

    return _snapshot;
}

QString
OutputRecipeStore::profilesFolder(const QString& recipeFolder)
{
    return QDir(recipeFolder).filePath(str("Profiles"));
}

OutputRecipeStore::SnapshotPtr
OutputRecipeStore::scan(const Folders& folders) const
{
    std::shared_ptr<Snapshot> snap = std::make_shared<Snapshot>();
    snap->folders = folders;
    std::map<QString, QString> winners;
    for (const OutputRecipe& r : OutputRecipe::shippedRecipes()) {
        Entry e;
        e.recipe = r;
        snap->recipes.push_back(e);
        winners[r.id] = tr("the shipped recipe \"%1\"").arg(r.name);
    }

    std::vector<std::pair<QString, Origin>> order;
    if (!folders.user.isEmpty()) {
        order.push_back(std::make_pair(folders.user, eOriginUser));
    }
    for (const QString& shared : folders.shared) {
        order.push_back(std::make_pair(shared, eOriginShared));
    }

    for (const std::pair<QString, Origin>& folder : order) {
        const QDir dir(folder.first);
        if (!dir.exists()) {
            continue;
        }
        const bool writable = folderWritable(folder.first);
        const QFileInfoList files = dir.entryInfoList(QStringList(str("*.json")), QDir::Files | QDir::Readable | QDir::Hidden, QDir::Name);
        for (const QFileInfo& info : files) {
            QByteArray data;
            QString reason;
            if (!readFile(info.absoluteFilePath(), &data, &reason)) {
                snap->unreadable.push_back(Unreadable { info.absoluteFilePath(), folder.second, reason });
                continue;
            }
            OutputRecipe recipe;
            std::vector<OutputRecipe::Problem> problems;
            if (!OutputRecipe::fromJson(data, &recipe, &problems) || !problems.empty()) {
                snap->unreadable.push_back(Unreadable { info.absoluteFilePath(), folder.second, problemsText(problems) });
                continue;
            }
            Entry e;
            e.recipe = recipe;
            e.origin = folder.second;
            e.path = info.absoluteFilePath();
            e.readOnly = !writable || !info.isWritable();
            const std::map<QString, QString>::const_iterator winner = winners.find(recipe.id);
            if (winner != winners.end()) {
                e.shadowed = true;
                e.shadowedBy = winner->second;
            } else {
                winners[recipe.id] = e.path;
            }
            snap->recipes.push_back(e);
        }

        const QDir profiles(profilesFolder(folder.first));
        if (!profiles.exists()) {
            continue;
        }
        const QFileInfoList iccFiles = profiles.entryInfoList(QDir::Files | QDir::Readable | QDir::Hidden, QDir::Name);
        for (const QFileInfo& info : iccFiles) {
            if (!isProfileFileName(info.fileName())) {
                continue;
            }
            ProfileFile p;
            p.path = info.absoluteFilePath();
            p.fileName = info.fileName();
            p.origin = folder.second;
            p.profile = IccProfile::fromFile(p.path, &p.error);
            snap->profiles.push_back(p);
        }
    }

    return snap;
}

OutputRecipeStore::SnapshotPtr
OutputRecipeStore::rescanLocked()
{
    const SnapshotPtr snap = scan(folders());
    std::lock_guard<std::mutex> lock(_stateMutex);
    _snapshot = snap;

    return snap;
}

OutputRecipeStore::SnapshotPtr
OutputRecipeStore::refresh()
{
    std::lock_guard<std::mutex> disk(_diskMutex);

    return rescanLocked();
}

bool
OutputRecipeStore::writeRecipeLocked(const OutputRecipe& recipe, const QString& path, OutputRecipe* saved, QString* error)
{
    int onDisk = 0;
    if (QFileInfo::exists(path)) {
        QByteArray data;
        QString reason;
        OutputRecipe current;
        std::vector<OutputRecipe::Problem> problems;
        if (!readFile(path, &data, &reason) || !OutputRecipe::fromJson(data, &current, &problems) || !problems.empty()) {
            *error = tr("%1 holds a recipe that cannot be read (%2), so it is not replaced.")
                         .arg(path, reason.isEmpty() ? problemsText(problems) : reason);

            return false;
        }
        if (current.id != recipe.id) {
            *error = tr("%1 holds another recipe, so it is not replaced.").arg(path);

            return false;
        }
        onDisk = current.revision;
    }
    OutputRecipe out = recipe;
    out.revision = std::max(recipe.revision, onDisk) + 1;
    if (!writeFile(path, out.toJson(), error)) {
        return false;
    }
    if (saved) {
        *saved = out;
    }

    return true;
}

bool
OutputRecipeStore::saveRecipe(const OutputRecipe& recipe, OutputRecipe* saved, QString* error)
{
    std::lock_guard<std::mutex> disk(_diskMutex);
    if (recipe.isShipped()) {
        *error = tr("\"%1\" is a shipped recipe and cannot be changed; duplicate it to make your own.").arg(recipe.name);

        return false;
    }
    const std::vector<OutputRecipe::Check> checks = recipe.validate();
    for (const OutputRecipe::Check& c : checks) {
        if (c.level == OutputRecipe::Check::eLevelError) {
            *error = c.message;

            return false;
        }
    }
    const SnapshotPtr snap = snapshot();
    const Folders where = folders();
    QString path;
    const Entry* existing = snap->find(recipe.id);
    if (existing) {
        if (existing->readOnly) {
            *error = tr("\"%1\" is read-only; duplicate it to make your own.").arg(existing->recipe.name);

            return false;
        }
        path = existing->path;
    } else {
        if (where.user.isEmpty()) {
            *error = tr("There is no folder to save recipes in.");

            return false;
        }
        path = QDir(where.user).filePath(recipe.id + str(".json"));
    }
    if (!writeRecipeLocked(recipe, path, saved, error)) {
        return false;
    }
    rescanLocked();

    return true;
}

QString
OutputRecipeStore::copyName(const QString& name) const
{
    const SnapshotPtr snap = snapshot();
    const QString base = tr("%1 copy").arg(name);
    for (int n = 1;; ++n) {
        const QString candidate = (n == 1) ? base : str("%1 %2").arg(base).arg(n);
        bool used = false;
        for (const Entry& e : snap->recipes) {
            if (e.recipe.name == candidate) {
                used = true;
                break;
            }
        }
        if (!used) {
            return candidate;
        }
    }
}

bool
OutputRecipeStore::duplicateRecipe(const QString& id, OutputRecipe* copy, QString* error)
{
    std::lock_guard<std::mutex> disk(_diskMutex);
    const SnapshotPtr snap = snapshot();
    const Entry* source = snap->find(id);
    if (!source) {
        *error = tr("There is no recipe to duplicate.");

        return false;
    }
    const Folders where = folders();
    if (where.user.isEmpty()) {
        *error = tr("There is no folder to save recipes in.");

        return false;
    }
    const OutputRecipe dup = source->recipe.duplicate(copyName(source->recipe.name));
    if (!writeRecipeLocked(dup, QDir(where.user).filePath(dup.id + str(".json")), copy, error)) {
        return false;
    }
    rescanLocked();

    return true;
}

bool
OutputRecipeStore::deleteRecipe(const QString& id, QString* error)
{
    std::lock_guard<std::mutex> disk(_diskMutex);
    const SnapshotPtr snap = snapshot();
    const Entry* entry = snap->find(id);
    if (!entry) {
        *error = tr("There is no recipe to delete.");

        return false;
    }
    if (entry->origin == eOriginShipped) {
        *error = tr("\"%1\" is a shipped recipe and cannot be deleted.").arg(entry->recipe.name);

        return false;
    }
    if (entry->readOnly) {
        *error = tr("\"%1\" is read-only and cannot be deleted.").arg(entry->recipe.name);

        return false;
    }
    QFile file(entry->path);
    if (!file.remove()) {
        *error = tr("Cannot delete %1: %2").arg(entry->path, file.errorString());

        return false;
    }
    rescanLocked();

    return true;
}

QString
OutputRecipeStore::unusableReason(const IccProfile& profile, ProfileRole role, bool allowProofProfileAsFileProfile)
{
    if (profile.kind() == IccProfile::eKindUnsupported) {
        return profile.unsupportedReason();
    }
    if (role == eRoleProof) {
        return profile.canProof() ? QString() : tr("It is neither an RGB nor a CMYK profile, so it cannot proof.");
    }
    if (!profile.isRgb()) {
        return tr("Files are written in RGB, and this is not an RGB profile.");
    }
    if ((profile.deviceClass() == IccProfile::eClassOutput) && !allowProofProfileAsFileProfile) {
        return tr("It is a printer profile. Turn on Allow Proof Profile As File Profile to write files in it.");
    }

    return QString();
}

OutputRecipeStore::ProfileResolution
OutputRecipeStore::resolveProfile(const OutputRecipe::ProfileRef& ref, ProfileRole role, bool allowProofProfileAsFileProfile) const
{
    ProfileResolution res;
    const QString roleName = (role == eRoleFile) ? tr("file profile") : tr("proof profile");
    switch (ref.kind) {
    case OutputRecipe::ProfileRef::eKindNone:
        res.status = ProfileResolution::eStatusNone;
        res.message = (role == eRoleFile) ? tr("There is no file profile.") : tr("Choose your paper's profile to proof; the proof is off until then.");

        return res;
    case OutputRecipe::ProfileRef::eKindPicture:
        if (role == eRoleProof) {
            res.status = ProfileResolution::eStatusUnusable;
            res.message = tr("The proof profile must be an ICC profile.");
        } else {
            res.status = ProfileResolution::eStatusPicture;
            res.message = tr("The file is written in the picture's own colour space.");
        }

        return res;
    case OutputRecipe::ProfileRef::eKindProof:
        res.status = ProfileResolution::eStatusUnusable;
        res.message = tr("The %1 cannot refer to the proof profile here.").arg(roleName);

        return res;
    case OutputRecipe::ProfileRef::eKindBuiltin:
        res.profile = IccProfile::builtin(ref.builtin);
        res.status = res.profile ? ProfileResolution::eStatusResolved : ProfileResolution::eStatusMissing;
        break;
    case OutputRecipe::ProfileRef::eKindFile: {
        const SnapshotPtr snap = snapshot();
        const ProfileFile* byHash = 0;
        const ProfileFile* byName = 0;
        for (const ProfileFile& p : snap->profiles) {
            if (!p.profile) {
                continue;
            }
            if (!byHash && !ref.sha256.isEmpty() && (p.profile->sha256Hex() == ref.sha256)) {
                byHash = &p;
            }
            if (!byName && !ref.name.isEmpty() && (p.fileName == ref.name)) {
                byName = &p;
            }
        }
        if (!byHash && byName && ref.sha256.isEmpty()) {
            byHash = byName;
        }
        if (byHash) {
            res.profile = byHash->profile;
            res.path = byHash->path;
        }
        if (byName && (byName != byHash) && (!byHash || (byName->profile->sha256Hex() != ref.sha256))) {
            res.status = ProfileResolution::eStatusChanged;
            res.changedTo = byName->profile;
            res.changedToPath = byName->path;
            res.message = byHash
                ? tr("\"%1\" has changed. The recipe keeps the bytes it was made with; use the new profile instead?").arg(ref.name)
                : tr("\"%1\" has changed and its old bytes are gone. Use the new profile to go on.").arg(ref.name);
        } else if (byHash) {
            res.status = ProfileResolution::eStatusResolved;
        } else {
            res.status = ProfileResolution::eStatusMissing;
            res.message = tr("The %1 \"%2\" is missing.").arg(roleName, ref.displayName());

            return res;
        }
        break;
    }
    }
    if (!res.profile) {
        return res;
    }
    const QString reason = unusableReason(*res.profile, role, allowProofProfileAsFileProfile);
    if (!reason.isEmpty()) {
        res.status = ProfileResolution::eStatusUnusable;
        res.message = tr("The %1 \"%2\" cannot be used: %3").arg(roleName, ref.displayName(), reason);
    }

    return res;
}

OutputRecipeStore::Usability
OutputRecipeStore::usability(const OutputRecipe& recipe) const
{
    Usability u;
    const std::vector<OutputRecipe::Check> checks = recipe.validate();
    QString error;
    for (const OutputRecipe::Check& c : checks) {
        if (c.level == OutputRecipe::Check::eLevelError) {
            error = c.message;
            break;
        }
    }

    u.file = resolveProfile(recipe.effectiveFileProfile(), eRoleFile, recipe.allowProofProfileAsFileProfile);
    if ((recipe.fileProfile.kind == OutputRecipe::ProfileRef::eKindProof) && (u.file.status == ProfileResolution::eStatusNone)) {
        u.file.message = tr("Choose your paper's profile: the file is converted to it.");
    }
    u.proof = resolveProfile(recipe.proofProfile, eRoleProof, false);

    const bool fileOk = (u.file.status == ProfileResolution::eStatusResolved) || (u.file.status == ProfileResolution::eStatusPicture) || ((u.file.status == ProfileResolution::eStatusChanged) && u.file.profile);
    u.exportUsable = error.isEmpty() && fileOk;
    if (!error.isEmpty()) {
        u.exportMessage = error;
    } else if (!fileOk) {
        u.exportMessage = tr("Cannot export: %1").arg(u.file.message);
    } else if (u.file.status == ProfileResolution::eStatusChanged) {
        u.exportMessage = u.file.message;
    }

    u.proofUsable = (u.proof.status == ProfileResolution::eStatusResolved) || ((u.proof.status == ProfileResolution::eStatusChanged) && u.proof.profile);
    if (!u.proofUsable) {
        u.proofMessage = (u.proof.status == ProfileResolution::eStatusNone) ? u.proof.message : tr("The proof is off. %1").arg(u.proof.message);
    } else if (u.proof.status == ProfileResolution::eStatusChanged) {
        u.proofMessage = u.proof.message;
    }

    return u;
}

bool
OutputRecipeStore::storeProfileBytesLocked(const IccProfile::Bytes& bytes, const QString& requestedName, NameClash clash, OutputRecipe::ProfileRef* ref, QString* error)
{
    const IccProfile::Ptr profile = IccProfile::fromBytes(bytes, requestedName, error);
    if (!profile) {
        return false;
    }
    if (profile->kind() == IccProfile::eKindUnsupported) {
        *error = tr("\"%1\" cannot be used: %2").arg(requestedName, profile->unsupportedReason());

        return false;
    }
    if (!profile->canProof()) {
        *error = tr("\"%1\" cannot be used: %2").arg(requestedName, unusableReason(*profile, eRoleProof, false));

        return false;
    }
    const Folders where = folders();
    if (where.user.isEmpty()) {
        *error = tr("There is no folder to keep profiles in.");

        return false;
    }
    QString fileName = QFileInfo(requestedName).fileName();
    if (fileName.isEmpty() || fileName.startsWith(QLatin1Char('.'))) {
        fileName = str("profile.icc");
    }
    if (!isProfileFileName(fileName)) {
        fileName += str(".icc");
    }
    const QString sha = profile->sha256Hex();
    const QDir dir(profilesFolder(where.user));
    if (!QDir().mkpath(dir.absolutePath())) {
        *error = tr("Cannot make the folder %1.").arg(dir.absolutePath());

        return false;
    }

    const QStringList existing = dir.entryList(QDir::Files | QDir::Hidden, QDir::Name);
    for (const QString& other : existing) {
        if (!isProfileFileName(other)) {
            continue;
        }
        QByteArray data;
        QString ignored;
        if (readFile(dir.filePath(other), &data, &ignored) && (QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex()) == sha)) {
            *ref = OutputRecipe::ProfileRef::fromFile(other, sha);

            return true;
        }
    }

    const QByteArray data(reinterpret_cast<const char*>(bytes.data()), static_cast<int>(bytes.size()));
    const QFileInfo info(fileName);
    const auto hashedName = [&info](const QString& hex) {
        return str("%1-%2.%3").arg(info.completeBaseName(), hex.left(8), info.suffix());
    };
    if (QFileInfo::exists(dir.filePath(fileName)) && (clash == eNameClashKeepExisting)) {
        fileName = hashedName(sha);
    }
    const QString target = dir.filePath(fileName);
    if (!QFileInfo::exists(target)) {
        if (!writeFile(target, data, error)) {
            return false;
        }
        *ref = OutputRecipe::ProfileRef::fromFile(fileName, sha);

        return true;
    }
    if (clash == eNameClashKeepExisting) {
        *error = tr("Cannot store \"%1\" as %2: that file already exists.").arg(requestedName, target);

        return false;
    }

    QByteArray old;
    if (!readFile(target, &old, error)) {
        *error = tr("%1 %2").arg(target, *error);

        return false;
    }
    const QString kept = dir.filePath(hashedName(QString::fromLatin1(QCryptographicHash::hash(old, QCryptographicHash::Sha256).toHex())));
    if (QFileInfo::exists(kept)) {
        *error = tr("Cannot keep the old %1 as %2: that file already exists.").arg(fileName, kept);

        return false;
    }
    // Not a profile file name, so a rescan never lists it; the old file moves only once the new
    // bytes are safely on disk, and comes back if the last rename fails.
    const QString incoming = dir.filePath(str(".%1.incoming").arg(fileName));
    QFile::remove(incoming);
    if (!writeFile(incoming, data, error)) {
        return false;
    }
    if (!QFile::rename(target, kept)) {
        QFile::remove(incoming);
        *error = tr("Cannot keep the old %1 as %2.").arg(fileName, kept);

        return false;
    }
    if (!QFile::rename(incoming, target)) {
        QFile::rename(kept, target);
        QFile::remove(incoming);
        *error = tr("Cannot write %1.").arg(target);

        return false;
    }
    *ref = OutputRecipe::ProfileRef::fromFile(fileName, sha);

    return true;
}

bool
OutputRecipeStore::importProfile(const QString& path, OutputRecipe::ProfileRef* ref, QString* error)
{
    std::lock_guard<std::mutex> disk(_diskMutex);
    const IccProfile::Ptr profile = IccProfile::fromFile(path, error);
    if (!profile) {
        return false;
    }
    if (!storeProfileBytesLocked(profile->bytes(), QFileInfo(path).fileName(), eNameClashKeepIncoming, ref, error)) {
        return false;
    }
    rescanLocked();

    return true;
}

bool
OutputRecipeStore::exportRecipe(const QString& id, const QString& path, bool withProfiles, QString* error)
{
    std::lock_guard<std::mutex> disk(_diskMutex);
    const SnapshotPtr snap = snapshot();
    const Entry* entry = snap->find(id);
    if (!entry) {
        *error = tr("There is no recipe to export.");

        return false;
    }
    const OutputRecipe& recipe = entry->recipe;
    QJsonArray profiles;
    if (withProfiles) {
        QStringList written;
        for (const OutputRecipe::ProfileRef* ref : { &recipe.fileProfile, &recipe.proofProfile }) {
            if ((ref->kind != OutputRecipe::ProfileRef::eKindFile) || written.contains(ref->sha256)) {
                continue;
            }
            const ProfileResolution res = resolveProfile(*ref, eRoleProof, true);
            if (!res.profile) {
                *error = tr("The profile \"%1\" is missing, so it cannot go with the recipe.").arg(ref->displayName());

                return false;
            }
            const IccProfile::Bytes& bytes = res.profile->bytes();
            QJsonObject p;
            p.insert(str("name"), ref->name);
            p.insert(str("sha256"), res.profile->sha256Hex());
            p.insert(str("data"), QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<int>(bytes.size())).toBase64()));
            profiles.append(p);
            written << ref->sha256;
        }
    }
    QJsonObject root;
    root.insert(str("format"), str(kExportFormat));
    root.insert(str("version"), kExportFormatVersion);
    root.insert(str("recipe"), recipe.toJsonObject());
    root.insert(str("profiles"), profiles);

    return writeFile(path, QJsonDocument(root).toJson(QJsonDocument::Indented), error);
}

bool
OutputRecipeStore::importRecipe(const QString& path, OutputRecipe* imported, QString* error)
{
    std::lock_guard<std::mutex> disk(_diskMutex);
    QByteArray data;
    if (!readFile(path, &data, error)) {
        *error = tr("%1 %2").arg(path, *error);

        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(data, &parseError);
    if ((parseError.error != QJsonParseError::NoError) || !doc.isObject()) {
        *error = tr("%1 is not a recipe: %2").arg(path, parseError.errorString());

        return false;
    }
    const QJsonObject root = doc.object();
    const QString format = root.value(str("format")).toString();
    QJsonObject recipeObject;
    QJsonArray profiles;
    if (format == str(kExportFormat)) {
        const int version = root.value(str("version")).toInt(0);
        if ((version < 1) || (version > kExportFormatVersion)) {
            *error = tr("%1 was written in export format version %2, and this version reads up to %3.").arg(path).arg(version).arg(kExportFormatVersion);

            return false;
        }
        recipeObject = root.value(str("recipe")).toObject();
        profiles = root.value(str("profiles")).toArray();
    } else if (format == str(kRecipeFormat)) {
        recipeObject = root;
    } else {
        *error = tr("%1 is not a recipe.").arg(path);

        return false;
    }
    OutputRecipe recipe;
    std::vector<OutputRecipe::Problem> problems;
    if (!OutputRecipe::fromJsonObject(recipeObject, &recipe, &problems) || !problems.empty()) {
        *error = tr("%1 holds a recipe that cannot be read: %2").arg(path, problemsText(problems));

        return false;
    }
    if (OutputRecipe::hasErrors(recipe.validate())) {
        for (const OutputRecipe::Check& c : recipe.validate()) {
            if (c.level == OutputRecipe::Check::eLevelError) {
                *error = tr("%1: %2").arg(path, c.message);
                break;
            }
        }

        return false;
    }

    std::vector<std::pair<IccProfile::Bytes, QString>> carried;
    for (const QJsonValue& value : profiles) {
        const QJsonObject p = value.toObject();
        const QString name = p.value(str("name")).toString();
        const QByteArray bytes = QByteArray::fromBase64(p.value(str("data")).toString().toLatin1());
        const QString declared = p.value(str("sha256")).toString().toLower();
        if (QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex()) != declared) {
            *error = tr("The profile \"%1\" in %2 is damaged: its bytes do not match its hash.").arg(name, path);

            return false;
        }
        carried.push_back(std::make_pair(IccProfile::Bytes(bytes.begin(), bytes.end()), name));
    }
    for (const std::pair<IccProfile::Bytes, QString>& p : carried) {
        OutputRecipe::ProfileRef stored;
        if (!storeProfileBytesLocked(p.first, p.second, eNameClashKeepExisting, &stored, error)) {
            return false;
        }
        for (OutputRecipe::ProfileRef* ref : { &recipe.fileProfile, &recipe.proofProfile }) {
            if ((ref->kind == OutputRecipe::ProfileRef::eKindFile) && (ref->sha256.compare(stored.sha256, Qt::CaseInsensitive) == 0)) {
                ref->name = stored.name;
                ref->sha256 = stored.sha256;
            }
        }
    }

    const SnapshotPtr snap = snapshot();
    bool taken = recipe.isShipped();
    for (const Entry& e : snap->recipes) {
        taken = taken || (e.recipe.id == recipe.id);
    }
    if (taken) {
        recipe.id = OutputRecipe::newId();
    }
    const Folders where = folders();
    if (where.user.isEmpty()) {
        *error = tr("There is no folder to save recipes in.");

        return false;
    }
    if (!writeRecipeLocked(recipe, QDir(where.user).filePath(recipe.id + str(".json")), imported, error)) {
        return false;
    }
    rescanLocked();

    return true;
}

NATRON_NAMESPACE_EXIT
