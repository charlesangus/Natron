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

#include "PhotoExport.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <list>
#include <set>
#include <system_error>
#include <utility>

#include <QtCore/QByteArray>
#include <QtCore/QDate>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonParseError>
#include <QtCore/QJsonValue>
#include <QtCore/QSaveFile>
#include <QtCore/QStandardPaths>
#include <QtCore/QString>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/IO/NativeWrite.h"
#include "Engine/Nodes/IO/OiioWriteSupport.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/OutputEffectInstance.h"
#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoScratchApp.h"
#include "Engine/Photo/PhotoTakes.h"
#include "Engine/Photo/RenderOutputAttach.h"
#include "Engine/ProcessHandler.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_ENTER

namespace {
const char kThumbnailPurpose[] = "thumbnail";
const int kPresetsFormatVersion = 1;

QString
fromStd(const std::string& s)
{
    return QString::fromStdString(s);
}

std::string
stringField(const QJsonObject& o, const char* key)
{
    return o.value(QString::fromUtf8(key)).toString().toStdString();
}

// A separator, or a whole value of "." or "..", would move the files into another folder.
std::string
pathSafe(const std::string& value)
{
    if ((value == ".") || (value == "..")) {
        return "_";
    }
    std::string out = value;
    std::replace(out.begin(), out.end(), '/', '_');
    std::replace(out.begin(), out.end(), '\\', '_');

    return out;
}

std::string
versionToken(int version)
{
    if (version < 1) {
        return std::string();
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "v%03d", version);

    return buffer;
}

// "<base>_<n>.<ext>" for the first n from 2 that names neither an existing file nor one in taken.
std::string
freeName(const std::string& path, const std::set<std::string>& taken)
{
    const std::filesystem::path p(path);
    const std::string folder = p.parent_path().string();
    const std::string stem = p.stem().string();
    const std::string ext = p.extension().string();
    for (int n = 2;; ++n) {
        const std::string candidate = folder + "/" + stem + "_" + std::to_string(n) + ext;
        if (!taken.count(candidate) && !QFileInfo::exists(fromStd(candidate))) {
            return candidate;
        }
    }
}

// The file type comes from the extension, and setting it may refresh the bit depth menu, so the
// depth chosen for the first path is put back.
void
retarget(const NodePtr& writer, const std::string& path)
{
    KnobChoice* depth = dynamic_cast<KnobChoice*>(writer->getKnobByName(kNatronWriteParamBitDepth).get());
    const std::string chosen = depth ? depth->getActiveEntry().id : std::string();
    writer->setOutputFilesForWriter(path);
    if (depth && (depth->getActiveEntry().id != chosen)) {
        depth->setValueFromID(chosen, 0);
    }
}

std::string
imageFileOf(const PhotoCatalog::ImageRow& row)
{
    return row.folder + "/" + row.filename;
}
} // namespace

// ---------------------------------------------------------------------------------------------
// Presets

bool
PhotoExportPreset::operator==(const PhotoExportPreset& other) const
{
    return name == other.name && purposes == other.purposes && fileType == other.fileType && resize == other.resize && resizeValue == other.resizeValue && colourspace == other.colourspace && matchViewer == other.matchViewer && bitDepth == other.bitDepth && quality == other.quality && folderTemplate == other.folderTemplate && fileNameTemplate == other.fileNameTemplate && conflict == other.conflict && builtIn == other.builtIn;
}

RenderOutputOverrides
PhotoExportPreset::overrides(const std::string& folder) const
{
    RenderOutputOverrides o;
    o.folder = folder;
    if (!fileType.empty()) {
        o.fileType = fileType;
    }
    if (!resize.empty()) {
        o.resize = resize;
        if (resizeValue > 0) {
            o.resizeValue = resizeValue;
        }
    }
    if (!colourspace.empty()) {
        o.outputColourspace = colourspace;
    } else if (matchViewer) {
        o.viewTransform = RenderOutputViewTransform();
    }
    if (!bitDepth.empty()) {
        o.bitDepth = bitDepth;
    }
    if (quality > 0) {
        o.quality = quality;
    }
    std::string subfolders;
    const std::string name = splitExportFileName(fileNameTemplate, &subfolders);
    if (!name.empty()) {
        o.fileNameTemplate = name;
    }

    return o;
}

const char*
PhotoExportPreset::conflictId(ConflictPolicy policy)
{
    switch (policy) {
    case eConflictOverwrite:
        return "overwrite";
    case eConflictSkip:
        return "skip";
    case eConflictUniqueName:
        break;
    }

    return "unique";
}

bool
PhotoExportPreset::conflictFromId(const std::string& id, ConflictPolicy* policy)
{
    const ConflictPolicy all[] = { eConflictOverwrite, eConflictSkip, eConflictUniqueName };
    for (ConflictPolicy p : all) {
        if (id == conflictId(p)) {
            *policy = p;

            return true;
        }
    }

    return false;
}

std::vector<std::string>
exportFileTypes()
{
    return OiioWriteSupport::writableExtensions();
}

std::vector<std::string>
exportBitDepths()
{
    using OiioWriteSupport::DataType;
    const DataType all[] = { DataType::UInt8, DataType::UInt10, DataType::UInt12, DataType::UInt16, DataType::Half,
                             DataType::UInt32, DataType::Float, DataType::UInt64, DataType::Double };
    std::vector<std::string> ids;
    for (DataType type : all) {
        ids.push_back(OiioWriteSupport::dataTypeId(type));
    }

    return ids;
}

std::vector<PhotoExportPreset>
builtInExportPresets()
{
    std::vector<PhotoExportPreset> presets;

    PhotoExportPreset web;
    web.name = "Web JPEG 2048";
    web.fileType = "jpg";
    web.resize = kRenderOutputResizeLongEdge;
    web.resizeValue = 2048;
    web.bitDepth = "8i";
    web.quality = 90;
    web.fileNameTemplate = "export/{purpose}/{stem}";
    web.builtIn = true;
    presets.push_back(web);

    PhotoExportPreset tiff;
    tiff.name = "Full TIFF 16-bit";
    tiff.fileType = "tif";
    tiff.resize = kRenderOutputResizeNone;
    tiff.bitDepth = "16i";
    tiff.fileNameTemplate = "export/{purpose}/{stem}";
    tiff.builtIn = true;
    presets.push_back(tiff);

    return presets;
}

std::string
exportPresetsFile()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation).toStdString() + "/PhotoExportPresets.json";
}

std::string
exportPresetsToJson(const std::vector<PhotoExportPreset>& presets)
{
    QJsonArray list;
    for (const PhotoExportPreset& p : presets) {
        if (p.builtIn) {
            continue;
        }
        QJsonObject o;
        o.insert(QStringLiteral("name"), fromStd(p.name));
        QJsonArray purposes;
        for (const std::string& purpose : p.purposes) {
            purposes.append(fromStd(purpose));
        }
        o.insert(QStringLiteral("purposes"), purposes);
        o.insert(QStringLiteral("fileType"), fromStd(p.fileType));
        o.insert(QStringLiteral("resize"), fromStd(p.resize));
        o.insert(QStringLiteral("resizeValue"), p.resizeValue);
        o.insert(QStringLiteral("colourspace"), fromStd(p.colourspace));
        o.insert(QStringLiteral("matchViewer"), p.matchViewer);
        o.insert(QStringLiteral("bitDepth"), fromStd(p.bitDepth));
        o.insert(QStringLiteral("quality"), p.quality);
        o.insert(QStringLiteral("folderTemplate"), fromStd(p.folderTemplate));
        o.insert(QStringLiteral("fileNameTemplate"), fromStd(p.fileNameTemplate));
        o.insert(QStringLiteral("conflict"), QString::fromUtf8(PhotoExportPreset::conflictId(p.conflict)));
        list.append(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), kPresetsFormatVersion);
    root.insert(QStringLiteral("presets"), list);

    return QJsonDocument(root).toJson(QJsonDocument::Indented).toStdString();
}

std::string
exportPresetsFromJson(const std::string& json, std::vector<PhotoExportPreset>* presets, std::vector<std::string>* problems)
{
    presets->clear();
    std::vector<std::string> ignored;
    std::vector<std::string>& found = problems ? *problems : ignored;
    found.clear();
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(json), &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        return "The export presets are not valid JSON: " + parseError.errorString().toStdString();
    }
    if (!doc.isObject() || !doc.object().value(QStringLiteral("presets")).isArray()) {
        return "The export presets file holds no preset list";
    }
    const int version = doc.object().value(QStringLiteral("version")).toInt(kPresetsFormatVersion);
    if (version > kPresetsFormatVersion) {
        found.push_back("the file was written in a newer format (version " + std::to_string(version) + "), so some settings may be missing");
    }
    const QJsonArray list = doc.object().value(QStringLiteral("presets")).toArray();
    for (int index = 0; index < list.size(); ++index) {
        const QJsonValue value = list.at(index);
        const std::string where = "entry " + std::to_string(index + 1);
        if (!value.isObject()) {
            found.push_back(where + " is not a preset");
            continue;
        }
        const QJsonObject o = value.toObject();
        PhotoExportPreset p;
        p.name = stringField(o, "name");
        if (p.name.empty()) {
            found.push_back(where + " has no name");
            continue;
        }
        const std::string conflict = stringField(o, "conflict");
        if (!conflict.empty() && !PhotoExportPreset::conflictFromId(conflict, &p.conflict)) {
            found.push_back(p.name + " has an unknown conflict policy: " + conflict);
            continue;
        }
        for (const QJsonValue& purpose : o.value(QStringLiteral("purposes")).toArray()) {
            if (purpose.isString()) {
                p.purposes.push_back(purpose.toString().toStdString());
            } else {
                found.push_back(p.name + " has a purpose that is not text, which was dropped");
            }
        }
        p.fileType = stringField(o, "fileType");
        p.resize = stringField(o, "resize");
        p.resizeValue = o.value(QStringLiteral("resizeValue")).toInt(0);
        p.colourspace = stringField(o, "colourspace");
        p.matchViewer = o.value(QStringLiteral("matchViewer")).toBool(true);
        p.bitDepth = stringField(o, "bitDepth");
        p.quality = o.value(QStringLiteral("quality")).toInt(0);
        p.folderTemplate = stringField(o, "folderTemplate");
        p.fileNameTemplate = stringField(o, "fileNameTemplate");
        presets->push_back(p);
    }

    return std::string();
}

std::string
loadExportPresets(const std::string& file, std::vector<PhotoExportPreset>* presets)
{
    *presets = builtInExportPresets();
    QFile in(fromStd(file));
    if (!in.exists()) {
        return std::string();
    }
    const std::string kept = " The file is copied beside itself before presets are next saved.";
    if (!in.open(QIODevice::ReadOnly)) {
        return "Cannot read the export presets in " + file + "; only the built-in presets are offered, and the file is not replaced.";
    }
    std::vector<PhotoExportPreset> stored;
    std::vector<std::string> problems;
    const std::string error = exportPresetsFromJson(in.readAll().toStdString(), &stored, &problems);
    if (!error.empty()) {
        return error + " (" + file + "); only the built-in presets are offered." + kept;
    }
    for (const PhotoExportPreset& p : stored) {
        bool replaced = false;
        for (PhotoExportPreset& existing : *presets) {
            if (existing.name == p.name) {
                existing = p;
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            presets->push_back(p);
        }
    }
    if (problems.empty()) {
        return std::string();
    }
    std::string message = "Some of the export presets in " + file + " could not be read: ";
    for (std::size_t i = 0; i < problems.size(); ++i) {
        message += (i == 0 ? "" : "; ") + problems[i];
    }

    return message + "." + kept;
}

namespace {
// Copies data to the first of "<file>.bak", "<file>.bak2", ... that is free or already holds it, so
// no earlier copy is ever overwritten.
std::string
backUpPresets(const QString& path, const QByteArray& data, std::string* backup)
{
    for (int n = 1;; ++n) {
        const QString candidate = path + QStringLiteral(".bak") + (n == 1 ? QString() : QString::number(n));
        QFile existing(candidate);
        if (existing.exists()) {
            if (existing.open(QIODevice::ReadOnly) && (existing.readAll() == data)) {
                *backup = candidate.toStdString();

                return std::string();
            }
            continue;
        }
        QSaveFile out(candidate);
        if (!out.open(QIODevice::WriteOnly) || (out.write(data) != data.size()) || !out.commit()) {
            return "Cannot keep a copy of the export presets file as " + candidate.toStdString() + ", so it is not replaced";
        }
        *backup = candidate.toStdString();

        return std::string();
    }
}
} // namespace

std::string
saveExportPresets(const std::string& file, const std::vector<PhotoExportPreset>& presets, std::string* backup)
{
    std::string kept;
    const QFileInfo info(fromStd(file));
    if (info.exists()) {
        QFile in(info.absoluteFilePath());
        if (!in.open(QIODevice::ReadOnly)) {
            return "Cannot read the export presets in " + file + ", so it is not replaced";
        }
        const QByteArray old = in.readAll();
        in.close();
        std::vector<PhotoExportPreset> parsed;
        std::vector<std::string> problems;
        const std::string error = exportPresetsFromJson(old.toStdString(), &parsed, &problems);
        if (!error.empty() || !problems.empty()) {
            const std::string failure = backUpPresets(info.absoluteFilePath(), old, &kept);
            if (!failure.empty()) {
                return failure;
            }
        }
    }
    if (backup) {
        *backup = kept;
    }
    if (!QDir().mkpath(info.absolutePath())) {
        return "Cannot create the folder " + info.absolutePath().toStdString();
    }
    QSaveFile out(info.absoluteFilePath());
    const QByteArray data = QByteArray::fromStdString(exportPresetsToJson(presets));
    if (!out.open(QIODevice::WriteOnly) || (out.write(data) != data.size()) || !out.commit()) {
        return "Cannot write the export presets to " + file;
    }

    return std::string();
}

std::string
exportFolderError(const std::string& folder)
{
    if (folder.find_first_of("{}") != std::string::npos) {
        return "The export folder is a plain folder and takes no tokens; put subfolders with tokens in the file name, such as export/{purpose}/{stem}";
    }

    return std::string();
}

std::string
splitExportFileName(const std::string& fileNameTemplate, std::string* subfolders)
{
    const std::size_t slash = fileNameTemplate.find_last_of('/');
    if (slash == std::string::npos) {
        subfolders->clear();

        return fileNameTemplate;
    }
    *subfolders = fileNameTemplate.substr(0, slash);

    return fileNameTemplate.substr(slash + 1);
}

std::string
expandExportFolder(const std::string& folder, const std::string& fileNameTemplate, const std::string& imagePath, const std::string& purpose,
                   const std::string& take, const std::string& date)
{
    const QFileInfo image(fromStd(imagePath));
    const QString imageFolder = image.absolutePath();
    const QString tokens[] = { QStringLiteral("{purpose}"), QStringLiteral("{stem}"), QStringLiteral("{take}"), QStringLiteral("{date}") };
    const QString values[] = { fromStd(pathSafe(purpose)), fromStd(pathSafe(image.completeBaseName().toStdString())), fromStd(pathSafe(take)),
                               fromStd(pathSafe(date.empty() ? QDate::currentDate().toString(QStringLiteral("yyyyMMdd")).toStdString() : date)) };
    std::string subfolders;
    splitExportFileName(fileNameTemplate, &subfolders);
    const QString tmpl = fromStd(subfolders);
    QString sub;
    for (qsizetype i = 0; i < tmpl.size();) {
        bool matched = false;
        for (std::size_t t = 0; t < sizeof(tokens) / sizeof(tokens[0]); ++t) {
            if (QStringView(tmpl).mid(i).startsWith(tokens[t])) {
                sub += values[t];
                i += tokens[t].size();
                matched = true;
                break;
            }
        }
        if (!matched) {
            sub += tmpl[i++];
        }
    }
    QString path = fromStd(folder);
    if (path.startsWith(QStringLiteral("~/"))) {
        path = QDir::homePath() + path.mid(1);
    }
    if (path.isEmpty()) {
        path = imageFolder;
    } else if (QDir::isRelativePath(path)) {
        path = imageFolder + QLatin1Char('/') + path;
    }
    if (!sub.isEmpty()) {
        path += QLatin1Char('/') + sub;
    }

    return QDir::cleanPath(path).toStdString();
}

std::vector<std::string>
removeRenderTemporaries(const std::string& target, std::int64_t pid)
{
    std::vector<std::string> left;
    if (pid <= 0) {
        return left;
    }
    // The image writer writes "<dir>/.<stem>.tmp-<pid>-<n><ext>" and renames it over the target.
    const std::filesystem::path path(target);
    const std::string prefix = "." + path.stem().string() + ".tmp-" + std::to_string(pid) + "-";
    const std::string suffix = path.extension().string();
    std::error_code ec;
    std::filesystem::directory_iterator it(path.parent_path(), ec);
    if (ec) {
        return left;
    }
    std::vector<std::filesystem::path> matches;
    for (; it != std::filesystem::directory_iterator(); it.increment(ec)) {
        if (ec) {
            break;
        }
        const std::string name = it->path().filename().string();
        if ((name.size() <= prefix.size() + suffix.size()) || (name.compare(0, prefix.size(), prefix) != 0) || (name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0)) {
            continue;
        }
        const std::string counter = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
        if (std::all_of(counter.begin(), counter.end(), [](char c) { return (c >= '0') && (c <= '9'); })) {
            matches.push_back(it->path());
        }
    }
    for (const std::filesystem::path& match : matches) {
        std::error_code removeError;
        if (!std::filesystem::remove(match, removeError) && removeError) {
            left.push_back(match.string());
        }
    }

    return left;
}

// ---------------------------------------------------------------------------------------------
// Items

std::string
resolveExportItems(PhotoCatalog& catalog, const std::vector<std::int64_t>& imageIds, const std::vector<std::int64_t>& takeIds,
                   std::vector<PhotoExportItem>* items, std::vector<std::string>* skipped)
{
    items->clear();
    skipped->clear();
    std::set<std::int64_t> images;
    std::set<std::int64_t> takes;

    auto findImage = [&](std::int64_t imageId, PhotoCatalog::ImageRow* row, bool* usable) -> std::string {
        bool found = false;
        *usable = false;
        const std::string error = catalog.imageRow(imageId, row, &found);
        if (!error.empty()) {
            return error;
        }
        if (!found) {
            skipped->push_back("An image is no longer in the catalog");
        } else if (row->missing || !QFileInfo::exists(fromStd(imageFileOf(*row)))) {
            skipped->push_back(row->filename + ": the image file is missing");
        } else {
            *usable = true;
        }

        return std::string();
    };

    auto addTake = [&](const PhotoCatalog::ImageRow& row, const PhotoCatalog::TakeRow* take) {
        PhotoExportItem item;
        item.imageId = row.id;
        item.imagePath = imageFileOf(row);
        item.label = row.filename;
        TakeName name;
        if (take && catalogTakeName(item.imagePath, take->name, take->latestVersion, &name)) {
            item.takeId = take->id;
            item.takeName = take->name;
            item.version = take->latestVersion;
            item.takeFile = name.format();
            if (!take->name.empty()) {
                item.label += " (" + take->name + ")";
            }
            if (!QFileInfo::exists(fromStd(item.takeFile))) {
                skipped->push_back(item.label + ": the take file " + item.takeFile + " is missing");

                return;
            }
            takes.insert(take->id);
        }
        items->push_back(item);
    };

    for (std::int64_t imageId : imageIds) {
        if (!images.insert(imageId).second) {
            continue;
        }
        PhotoCatalog::ImageRow row;
        bool usable = false;
        std::string error = findImage(imageId, &row, &usable);
        if (!error.empty()) {
            return error;
        }
        if (!usable) {
            continue;
        }
        std::vector<PhotoCatalog::TakeRow> rows;
        error = catalog.takesOfImage(imageId, &rows);
        if (!error.empty()) {
            return error;
        }
        addTake(row, PhotoCatalog::defaultTake(rows));
    }

    std::vector<std::int64_t> wanted;
    for (std::int64_t takeId : takeIds) {
        if (!takes.count(takeId) && (std::find(wanted.begin(), wanted.end(), takeId) == wanted.end())) {
            wanted.push_back(takeId);
        }
    }
    if (wanted.empty()) {
        return std::string();
    }
    std::vector<PhotoCatalog::TakeRow> rows;
    std::string error = catalog.takeRows(wanted, &rows);
    if (!error.empty()) {
        return error;
    }
    for (std::int64_t takeId : wanted) {
        const auto it = std::find_if(rows.begin(), rows.end(), [takeId](const PhotoCatalog::TakeRow& r) { return r.id == takeId; });
        if (it == rows.end()) {
            skipped->push_back("A take is no longer in the catalog");
            continue;
        }
        PhotoCatalog::ImageRow image;
        bool usable = false;
        error = findImage(it->imageId, &image, &usable);
        if (!error.empty()) {
            return error;
        }
        if (usable) {
            addTake(image, &*it);
        }
    }

    return std::string();
}

// ---------------------------------------------------------------------------------------------
// Planning

namespace {
std::string
loadItem(const AppInstancePtr& app, const PhotoExportItem& item, const std::string& templatePath)
{
    if (item.takeFile.empty()) {
        return buildTakeGraph(app, item.imagePath, templatePath);
    }
    Project::OpenTarget open;
    QString refusal;
    if (!Project::classifyOpenTarget(fromStd(item.takeFile), &open, &refusal)) {
        return refusal.toStdString();
    }
    if (!app->getProject()->loadProject(QString(), open.source)) {
        return "Cannot load " + item.takeFile;
    }

    return std::string();
}

// The purposes an item exports, or none with *skip saying why.
std::vector<std::string>
choosePurposes(const std::set<std::string>& present, const PhotoExportPreset& preset, bool hasTake, std::string* skip)
{
    std::vector<std::string> chosen;
    if (preset.purposes.empty()) {
        for (const std::string& p : present) {
            if (p != kThumbnailPurpose) {
                chosen.push_back(p);
            }
        }
    } else {
        for (const std::string& p : preset.purposes) {
            if (present.count(p) && (std::find(chosen.begin(), chosen.end(), p) == chosen.end())) {
                chosen.push_back(p);
            }
        }
    }
    if (chosen.empty() && !hasTake && present.count(std::string())) {
        chosen.push_back(std::string());
    }
    if (chosen.empty()) {
        std::string wanted;
        for (const std::string& p : preset.purposes) {
            wanted += (wanted.empty() ? "" : ", ") + p;
        }
        *skip = present.empty() ? std::string("the project has no RenderOutput") : "no RenderOutput for " + (wanted.empty() ? std::string("any exported purpose") : wanted);
    }

    return chosen;
}

typedef std::vector<std::pair<std::string, std::vector<std::string>>> FolderGroups;

// Purposes whose folders coincide are attached together, so their names are made distinct the
// way attachOutputs makes them.
FolderGroups
groupByFolder(const std::vector<std::string>& chosen, const PhotoExportPreset& preset, const PhotoExportItem& item, const std::string& date)
{
    FolderGroups groups;
    for (const std::string& p : chosen) {
        const std::string folder = expandExportFolder(preset.folderTemplate, preset.fileNameTemplate, item.imagePath, p, item.takeName, date);
        auto it = std::find_if(groups.begin(), groups.end(), [&folder](const FolderGroups::value_type& g) { return g.first == folder; });
        if (it == groups.end()) {
            groups.push_back(std::make_pair(folder, std::vector<std::string>(1, p)));
        } else {
            it->second.push_back(p);
        }
    }

    return groups;
}

RenderOutputOverrides
itemOverrides(const PhotoExportPreset& preset, const std::string& folder, const PhotoExportItem& item, const std::string& date)
{
    const QFileInfo image(fromStd(item.imagePath));
    RenderOutputOverrides overrides = preset.overrides(folder);
    overrides.stem = image.completeBaseName().toStdString();
    overrides.sourceExtension = image.suffix().toStdString();
    overrides.take = item.takeName;
    overrides.version = versionToken(item.version);
    overrides.date = date;

    return overrides;
}

// The file an output writes under the conflict policy, or empty when the policy keeps the
// existing file. Two outputs of one export never share a file, whatever the policy.
std::string
resolveTarget(const std::string& file, PhotoExportPreset::ConflictPolicy policy, std::set<std::string>* planned)
{
    std::string target = file;
    const bool exists = QFileInfo::exists(fromStd(target));
    if (planned->count(target)) {
        target = freeName(target, *planned);
    } else if (exists && (policy == PhotoExportPreset::eConflictSkip)) {
        return std::string();
    } else if (exists && (policy == PhotoExportPreset::eConflictUniqueName)) {
        target = freeName(target, *planned);
    }
    planned->insert(target);

    return target;
}

struct ItemPlan {
    PhotoExportJob::ItemState state = PhotoExportJob::eItemDone;
    std::string message;
    std::vector<std::string> files;
    std::vector<std::string> kept;
};

ItemPlan
planItem(const PhotoExportItem& item, const PhotoExportItemOutputs& described, const PhotoExportPreset& preset, const std::string& date,
         std::set<std::string>* planned)
{
    ItemPlan plan;
    const std::string folderError = exportFolderError(preset.folderTemplate);
    if (!folderError.empty()) {
        plan.state = PhotoExportJob::eItemFailed;
        plan.message = folderError;

        return plan;
    }
    if (!described.error.empty()) {
        plan.state = PhotoExportJob::eItemFailed;
        plan.message = described.error;

        return plan;
    }
    std::set<std::string> present;
    for (const RenderOutputDescription& output : described.outputs) {
        present.insert(output.purpose);
    }
    std::string skip;
    const std::vector<std::string> chosen = choosePurposes(present, preset, !item.takeFile.empty(), &skip);
    if (chosen.empty()) {
        plan.state = PhotoExportJob::eItemSkipped;
        plan.message = skip;

        return plan;
    }
    std::vector<std::string> files;
    for (const FolderGroups::value_type& group : groupByFolder(chosen, preset, item, date)) {
        std::vector<std::string> groupFiles;
        const std::string error = planOutputFiles(described.outputs, group.second, itemOverrides(preset, group.first, item, date), &groupFiles);
        if (!error.empty()) {
            plan.state = PhotoExportJob::eItemFailed;
            plan.message = error;

            return plan;
        }
        files.insert(files.end(), groupFiles.begin(), groupFiles.end());
    }
    for (const std::string& file : files) {
        const std::string target = resolveTarget(file, preset.conflict, planned);
        if (target.empty()) {
            plan.kept.push_back(file);
        } else {
            plan.files.push_back(target);
        }
    }
    if (plan.files.empty() && !plan.kept.empty()) {
        plan.message = "Every output already exists and was kept";
    }

    return plan;
}
} // namespace

PhotoExportItemOutputs
describeExportItem(const PhotoExportItem& item, const std::string& templatePath)
{
    PhotoExportItemOutputs described;
    PhotoScratchApp scratch;
    const AppInstancePtr app = scratch.app();
    if (!app) {
        described.error = "Cannot create a project for the export";

        return described;
    }
    described.error = loadItem(app, item, templatePath);
    scratch.restoreTopLevel();
    if (described.error.empty()) {
        described.outputs = describeRenderOutputs(app->getProject());
    }

    return described;
}

PhotoExportPlan
planExport(const std::vector<PhotoExportItem>& items, const std::vector<PhotoExportItemOutputs>& outputs, const PhotoExportPreset& preset,
           const std::string& date, const std::atomic<bool>& cancel)
{
    PhotoExportPlan plan;
    std::set<std::string> planned;
    const std::size_t count = std::min(items.size(), outputs.size());
    for (std::size_t i = 0; i < count; ++i) {
        if (cancel.load()) {
            plan.cancelled = true;

            return plan;
        }
        const ItemPlan item = planItem(items[i], outputs[i], preset, date, &planned);
        plan.files.insert(plan.files.end(), item.files.begin(), item.files.end());
        plan.kept += static_cast<int>(item.kept.size());
        if ((item.state == PhotoExportJob::eItemFailed) || (item.state == PhotoExportJob::eItemSkipped)) {
            plan.problems.push_back(items[i].label + ": " + item.message);
        }
    }

    return plan;
}

// ---------------------------------------------------------------------------------------------
// The job

namespace {
// Beside the ProcessHandler return codes 0 to 2.
const int kFailedToStart = 3;

struct WriterRun {
    int item = 0;
    NodePtr writer;
    OutputEffectInstance* effect = nullptr;
    std::string file;
    // Known at attach: the render runs in another process, whose node messages never come back.
    std::string profileWarning;
    bool existed = false;
    QDateTime modifiedBefore;
    ProcessHandlerPtr process;
};

struct ItemRun {
    std::unique_ptr<PhotoScratchApp> scratch;
    int frame = 1;
    int pending = 0;
    int written = 0;
    int planned = 0;
    bool cancelled = false;
    std::vector<std::string> errors;
};

// A render that did not write its file, whose process may have left a temporary file behind.
struct Leftover {
    int item = 0;
    std::string file;
    std::int64_t pid = 0;
    std::weak_ptr<ProcessHandler> process;
};
} // namespace

struct PhotoExportJob::Implementation {
    PhotoExportJob* q;
    std::vector<PhotoExportItem> items;
    PhotoExportPreset preset;
    std::string templatePath;
    std::string viewerDisplay;
    std::string viewerView;
    std::string viewerLook;
    std::string date;
    int maxParallel = kDefaultMaxParallel;
    RenderLauncher launcher;
    bool started = false;
    bool finished = false;
    bool cancelled = false;
    bool stepQueued = false;
    std::vector<ItemStatus> status;
    std::vector<std::unique_ptr<ItemRun>> runs;
    int nextItem = 0;
    std::deque<std::shared_ptr<WriterRun>> queue;
    std::vector<std::shared_ptr<WriterRun>> active;
    std::set<std::string> planned;
    std::vector<ProcessHandlerPtr> retiredProcesses;
    std::vector<std::unique_ptr<PhotoScratchApp>> retiredApps;
    std::vector<Leftover> leftovers;
    QTimer grace;

    explicit Implementation(PhotoExportJob* owner)
        : q(owner)
    {
    }

    void queueStep()
    {
        if (!stepQueued) {
            stepQueued = true;
            QTimer::singleShot(0, q, &PhotoExportJob::step);
        }
    }

    // A process is only let go of once its signal has returned, and before the app that ran it.
    void dropRetired()
    {
        retiredProcesses.clear();
        retiredApps.clear();
        sweepLeftovers(false);
    }

    void setState(int index, ItemState state, const std::string& message = std::string())
    {
        status[index].state = state;
        status[index].message = message;
        Q_EMIT q->itemChanged(index);
    }

    void keepLeftover(const WriterRun& w)
    {
        if (!w.process) {
            return;
        }
        Leftover l;
        l.item = w.item;
        l.file = w.file;
        l.pid = w.process->startedProcessId();
        l.process = w.process;
        if (l.pid > 0) {
            leftovers.push_back(l);
        }
    }

    void sweepLeftovers(bool all);
    void prepare(int index);
    std::string attach(int index, ItemRun& run, const AppInstancePtr& app);
    void launch(const std::shared_ptr<WriterRun>& w);
    void writerFinished(WriterRun* w, int code);
    void finishItem(int index);
    void finishIfDone();
};

// A process killed mid-write leaves its temporary file, which can only go once the process is
// gone; all is for the job's end, when the processes are gone or about to be.
void
PhotoExportJob::Implementation::sweepLeftovers(bool all)
{
    std::vector<Leftover> waiting;
    for (const Leftover& l : leftovers) {
        if (!all && !l.process.expired()) {
            waiting.push_back(l);
            continue;
        }
        const std::vector<std::string> left = removeRenderTemporaries(l.file, l.pid);
        if (left.empty() || all) {
            continue;
        }
        std::string message = status[l.item].message;
        for (const std::string& file : left) {
            message += (message.empty() ? "" : "; ") + std::string("cannot remove the temporary file ") + file;
        }
        setState(l.item, status[l.item].state, message);
    }
    leftovers.swap(waiting);
}

void
PhotoExportJob::Implementation::prepare(int index)
{
    const PhotoExportItem& item = items[index];
    std::unique_ptr<ItemRun> run(new ItemRun);
    run->scratch.reset(new PhotoScratchApp);
    const AppInstancePtr app = run->scratch->app();
    if (!app) {
        setState(index, eItemFailed, "Cannot create a project for the export");

        return;
    }
    std::string error = loadItem(app, item, templatePath);
    run->scratch->restoreTopLevel();
    if (error.empty()) {
        run->frame = app->getProject()->currentFrame();
        error = attach(index, *run, app);
    }
    if (!error.empty()) {
        status[index].files.clear();
        status[index].kept.clear();
        status[index].warnings.clear();
        // Skipped items set their state in attach().
        if (status[index].state == eItemPending) {
            setState(index, eItemFailed, error);
        }
        retiredApps.push_back(std::move(run->scratch));

        return;
    }
    if (run->pending == 0) {
        retiredApps.push_back(std::move(run->scratch));
        if (status[index].files.empty() && !status[index].kept.empty()) {
            setState(index, eItemDone, "Every output already exists and was kept");
        } else {
            setState(index, eItemDone);
        }

        return;
    }
    runs[index] = std::move(run);
    setState(index, eItemRendering);
}

std::string
PhotoExportJob::Implementation::attach(int index, ItemRun& run, const AppInstancePtr& app)
{
    const PhotoExportItem& item = items[index];
    const ProjectPtr project = app->getProject();

    const std::string folderError = exportFolderError(preset.folderTemplate);
    if (!folderError.empty()) {
        return folderError;
    }
    std::set<std::string> present;
    for (const RenderOutputDescription& output : describeRenderOutputs(project)) {
        present.insert(output.purpose);
    }
    std::string skip;
    const std::vector<std::string> chosen = choosePurposes(present, preset, !item.takeFile.empty(), &skip);
    if (chosen.empty()) {
        setState(index, eItemSkipped, skip);

        return skip;
    }

    std::vector<std::pair<NodePtr, std::string>> outputs;
    for (const FolderGroups::value_type& group : groupByFolder(chosen, preset, item, date)) {
        RenderOutputOverrides overrides = itemOverrides(preset, group.first, item, date);
        if (overrides.viewTransform) {
            overrides.viewTransform->display = viewerDisplay;
            overrides.viewTransform->view = viewerView;
            overrides.viewTransform->look = viewerLook;
        }
        const RenderOutputAttachResult attached = attachOutputs(project, group.second, overrides);
        if (!attached.ok()) {
            return attached.error.empty() ? std::string("cannot attach the outputs") : attached.error;
        }
        for (std::size_t i = 0; i < attached.writers.size() && i < attached.files.size(); ++i) {
            outputs.push_back(std::make_pair(attached.writers[i], attached.files[i]));
        }
    }

    ItemStatus& st = status[index];
    std::vector<std::shared_ptr<WriterRun>> writers;
    for (const auto& output : outputs) {
        const std::string target = resolveTarget(output.second, preset.conflict, &planned);
        if (target.empty()) {
            st.kept.push_back(output.second);
            continue;
        }
        if (target != output.second) {
            retarget(output.first, target);
        }
        const QString folder = QFileInfo(fromStd(target)).absolutePath();
        if (!QDir().mkpath(folder)) {
            return "cannot create the folder " + folder.toStdString();
        }
        std::shared_ptr<WriterRun> w(new WriterRun);
        w->item = index;
        w->writer = output.first;
        w->effect = dynamic_cast<OutputEffectInstance*>(output.first->getEffectInstance().get());
        w->file = target;
        if (!w->effect) {
            return "the Write after a RenderOutput cannot render";
        }
        if (const NativeWrite* nativeWriter = dynamic_cast<const NativeWrite*>(w->effect)) {
            w->profileWarning = nativeWriter->embeddedProfile().warning;
        }
        writers.push_back(w);
    }
    queue.insert(queue.end(), writers.begin(), writers.end());
    run.pending = static_cast<int>(writers.size());
    run.planned = run.pending;

    return std::string();
}

void
PhotoExportJob::Implementation::launch(const std::shared_ptr<WriterRun>& w)
{
    ItemRun& run = *runs[w->item];
    const AppInstancePtr app = run.scratch->app();
    const QFileInfo before(fromStd(w->file));
    w->existed = before.exists();
    w->modifiedBefore = w->existed ? before.lastModified() : QDateTime();

    active.push_back(w);
    w->process = launcher(app, w->effect, run.frame);
    if (!w->process) {
        // Rendered in this process, or refused.
        writerFinished(w.get(), 0);

        return;
    }
    WriterRun* raw = w.get();
    QObject::connect(w->process.get(), &ProcessHandler::processFinished, q, [this, raw](int code) {
        writerFinished(raw, code);
    });
    QObject::connect(w->process.get(), &ProcessHandler::processFailedToStart, q, [this, raw]() {
        writerFinished(raw, kFailedToStart);
    });
    // Queued, because cancel() cancels this process again and its signal would re-enter it.
    QObject::connect(w->process.get(), &ProcessHandler::processCanceled, q, &PhotoExportJob::cancel, Qt::QueuedConnection);
    // QProcess::start() can fail before the connections above exist.
    if (w->process->failedToStart()) {
        writerFinished(raw, kFailedToStart);

        return;
    }
    Q_EMIT q->outputRenderStarted(w->item, w->effect, run.frame, w->process, fromStd(w->file));
}

void
PhotoExportJob::Implementation::writerFinished(WriterRun* w, int code)
{
    const auto it = std::find_if(active.begin(), active.end(), [w](const std::shared_ptr<WriterRun>& a) { return a.get() == w; });
    if (it == active.end()) {
        return;
    }
    const std::shared_ptr<WriterRun> done = *it;
    active.erase(it);
    ItemRun& run = *runs[done->item];

    const QFileInfo after(fromStd(done->file));
    const bool rewritten = after.exists() && (!done->existed || (after.lastModified() != done->modifiedBefore));
    if ((code == 0) && rewritten) {
        status[done->item].files.push_back(done->file);
        if (!done->profileWarning.empty()) {
            status[done->item].warnings.push_back(QFileInfo(fromStd(done->file)).fileName().toStdString() + ": " + done->profileWarning);
        }
        ++run.written;
    } else {
        keepLeftover(*done);
        if (!run.cancelled) {
            const bool failedToStart = code == kFailedToStart;
            std::string reason = failedToStart ? "the render process failed to start" : code == 2 ? "the render process crashed"
                                                                                                  : (code == 1 ? "the render failed" : "the output was not written");
            if (done->process && !failedToStart) {
                const std::string log = done->process->getProcessLog().trimmed().toStdString();
                const std::size_t lastLine = log.find_last_of('\n');
                if (!log.empty()) {
                    reason += " (" + (lastLine == std::string::npos ? log : log.substr(lastLine + 1)) + ")";
                }
            }
            run.errors.push_back(QFileInfo(fromStd(done->file)).fileName().toStdString() + ": " + reason);
        }
    }
    if (done->process) {
        QObject::disconnect(done->process.get(), nullptr, q, nullptr);
        if (run.scratch && run.scratch->app()) {
            run.scratch->app()->releaseRenderSaveFile(done->process->getProjectPath());
        }
        retiredProcesses.push_back(done->process);
        done->process.reset();
    }
    if (--run.pending == 0) {
        finishItem(done->item);
    }
    queueStep();
}

void
PhotoExportJob::Implementation::finishItem(int index)
{
    ItemRun& run = *runs[index];
    if (run.scratch) {
        retiredApps.push_back(std::move(run.scratch));
    }
    if (!run.errors.empty()) {
        std::string message;
        for (const std::string& e : run.errors) {
            message += (message.empty() ? "" : "; ") + e;
        }
        setState(index, eItemFailed, message);
    } else if (run.cancelled && (run.written < run.planned)) {
        setState(index, eItemCancelled, "Cancelled");
    } else {
        setState(index, eItemDone);
    }
}

void
PhotoExportJob::Implementation::finishIfDone()
{
    if (finished || (nextItem < static_cast<int>(items.size())) || !queue.empty() || !active.empty()) {
        return;
    }
    finished = true;
    grace.stop();
    queueStep();
    Q_EMIT q->finished();
}

namespace {
ProcessHandlerPtr
launchBackgroundRender(const AppInstancePtr& app,
                       OutputEffectInstance* writer,
                       int frame)
{
    std::list<AppInstance::RenderWork> works;
    works.push_back(AppInstance::RenderWork(writer, frame, frame, 1, false));
    app->startWritersRendering(eRenderModeBackground, works);

    return app->getRenderProcess(writer);
}
} // namespace

PhotoExportJob::PhotoExportJob(const std::vector<PhotoExportItem>& items, const PhotoExportPreset& preset, QObject* parent)
    : QObject(parent)
    , _imp(new Implementation(this))
{
    _imp->items = items;
    _imp->preset = preset;
    _imp->templatePath = appPTR->getCurrentSettings()->getPhotoDefaultTemplate();
    _imp->launcher = launchBackgroundRender;
    _imp->date = QDate::currentDate().toString(QStringLiteral("yyyyMMdd")).toStdString();
    _imp->status.resize(items.size());
    _imp->runs.resize(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        _imp->status[i].label = items[i].label;
    }
    _imp->grace.setSingleShot(true);
    QObject::connect(&_imp->grace, &QTimer::timeout, this, &PhotoExportJob::onCancelGraceOver);
}

PhotoExportJob::~PhotoExportJob()
{
    _imp->grace.stop();
    for (const std::shared_ptr<WriterRun>& w : _imp->active) {
        if (!w->process) {
            continue;
        }
        QObject::disconnect(w->process.get(), nullptr, this, nullptr);
        _imp->keepLeftover(*w);
        const std::unique_ptr<ItemRun>& run = _imp->runs[w->item];
        if (run && run->scratch && run->scratch->app()) {
            run->scratch->app()->releaseRenderSaveFile(w->process->getProjectPath());
        }
    }
    _imp->active.clear();
    _imp->queue.clear();
    _imp->retiredProcesses.clear();
    _imp->retiredApps.clear();
    _imp->runs.clear();
    _imp->sweepLeftovers(true);
}

void
PhotoExportJob::setDefaultTemplate(const std::string& templatePath)
{
    _imp->templatePath = templatePath;
}

void
PhotoExportJob::setViewerTransform(const std::string& display,
                                   const std::string& view,
                                   const std::string& look)
{
    _imp->viewerDisplay = display;
    _imp->viewerView = view;
    _imp->viewerLook = look;
}

void
PhotoExportJob::setMaxParallel(int count)
{
    _imp->maxParallel = std::max(1, count);
}

int
PhotoExportJob::maxParallel() const
{
    return _imp->maxParallel;
}

void
PhotoExportJob::setRenderLauncher(const RenderLauncher& launcher)
{
    _imp->launcher = launcher ? launcher : RenderLauncher(launchBackgroundRender);
}

void
PhotoExportJob::start()
{
    if (_imp->started) {
        return;
    }
    _imp->started = true;
    _imp->queueStep();
}

void
PhotoExportJob::cancel()
{
    if (!_imp->started || _imp->finished || _imp->cancelled) {
        return;
    }
    _imp->cancelled = true;
    const int count = static_cast<int>(_imp->items.size());
    for (int i = _imp->nextItem; i < count; ++i) {
        _imp->setState(i, eItemCancelled, "Cancelled");
    }
    _imp->nextItem = count;

    std::set<int> touched;
    for (const std::shared_ptr<WriterRun>& w : _imp->queue) {
        touched.insert(w->item);
        --_imp->runs[w->item]->pending;
    }
    _imp->queue.clear();
    for (const std::shared_ptr<WriterRun>& w : _imp->active) {
        touched.insert(w->item);
        _imp->runs[w->item]->scratch->app()->removeRenderFromQueue(w->effect);
        if (w->process) {
            w->process->onProcessCanceled();
        }
    }
    for (std::size_t i = 0; i < _imp->runs.size(); ++i) {
        if (_imp->runs[i]) {
            _imp->runs[i]->cancelled = true;
        }
    }
    for (int index : touched) {
        if (_imp->runs[index]->pending == 0) {
            _imp->finishItem(index);
        }
    }
    if (!_imp->active.empty()) {
        _imp->grace.start(kCancelGraceMs);
    }
    _imp->finishIfDone();
}

void
PhotoExportJob::onCancelGraceOver()
{
    // Dropping the scratch apps kills the processes that have not stopped by now.
    const std::vector<std::shared_ptr<WriterRun>> stuck = _imp->active;
    for (const std::shared_ptr<WriterRun>& w : stuck) {
        _imp->writerFinished(w.get(), 1);
    }
    _imp->finishIfDone();
}

void
PhotoExportJob::step()
{
    _imp->stepQueued = false;
    _imp->dropRetired();
    if (!_imp->started || _imp->finished) {
        return;
    }
    if (_imp->cancelled) {
        _imp->finishIfDone();

        return;
    }
    const int capacity = _imp->maxParallel;
    if (!_imp->queue.empty() && (static_cast<int>(_imp->active.size()) < capacity)) {
        const std::shared_ptr<WriterRun> w = _imp->queue.front();
        _imp->queue.pop_front();
        _imp->launch(w);
        _imp->queueStep();

        return;
    }
    if (_imp->queue.empty() && (static_cast<int>(_imp->active.size()) < capacity) && (_imp->nextItem < static_cast<int>(_imp->items.size()))) {
        _imp->prepare(_imp->nextItem++);
        _imp->queueStep();

        return;
    }
    _imp->finishIfDone();
}

bool
PhotoExportJob::isStarted() const
{
    return _imp->started;
}

bool
PhotoExportJob::isFinished() const
{
    return _imp->finished;
}

bool
PhotoExportJob::isCancelled() const
{
    return _imp->cancelled;
}

int
PhotoExportJob::itemCount() const
{
    return static_cast<int>(_imp->items.size());
}

const PhotoExportJob::ItemStatus&
PhotoExportJob::item(int index) const
{
    return _imp->status[index];
}

int
PhotoExportJob::itemsDone() const
{
    int done = 0;
    for (const ItemStatus& s : _imp->status) {
        if ((s.state != eItemPending) && (s.state != eItemRendering)) {
            ++done;
        }
    }

    return done;
}

std::vector<std::string>
PhotoExportJob::files() const
{
    std::vector<std::string> out;
    for (const ItemStatus& s : _imp->status) {
        out.insert(out.end(), s.files.begin(), s.files.end());
    }

    return out;
}

std::vector<std::string>
PhotoExportJob::errors() const
{
    std::vector<std::string> out;
    for (const ItemStatus& s : _imp->status) {
        if ((s.state == eItemFailed) || (s.state == eItemSkipped)) {
            out.push_back(s.label + ": " + s.message);
        }
    }

    return out;
}

std::vector<std::string>
PhotoExportJob::warnings() const
{
    std::vector<std::string> out;
    for (const ItemStatus& s : _imp->status) {
        for (const std::string& warning : s.warnings) {
            out.push_back(s.label + ": " + warning);
        }
    }

    return out;
}

NATRON_NAMESPACE_EXIT
