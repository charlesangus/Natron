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

#include "PhotoImport.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <map>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>

#include <sys/stat.h>

#include "Engine/Nodes/IO/OiioReadSupport.h"
#include "Engine/Nodes/IO/RawExtensions.h"
#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoMetadata.h"
#include "Engine/Photo/PhotoTakes.h"

NATRON_NAMESPACE_ENTER

namespace fs = std::filesystem;

namespace {

const char* const kDateFields[] = { "{YYYY}", "{YY}", "{MM}", "{DD}" };

struct Source {
    std::string folder;
    std::string filename;

    bool operator<(const Source& other) const
    {
        return folder != other.folder ? folder < other.folder : filename < other.filename;
    }
    bool operator==(const Source& other) const { return folder == other.folder && filename == other.filename; }
};

std::string
lowerExtension(const std::string& filename)
{
    const size_t dot = filename.find_last_of('.');
    if (dot == std::string::npos || dot == 0) {
        return std::string();
    }
    std::string ext = filename.substr(dot + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return ext;
}

bool
isHidden(const fs::path& path)
{
    const std::string name = path.filename().string();
    return !name.empty() && name[0] == '.';
}

/// Gathers the supported files of the sources as (canonical folder, name) pairs.
class Collector {
public:
    Collector(const std::set<std::string>& extensions, std::vector<std::string>& problems, std::vector<Source>* projectFiles = nullptr,
              std::set<std::string>* listedFolders = nullptr, std::vector<std::string>* unlisted = nullptr)
        : _extensions(extensions)
        , _problems(problems)
        , _projectFiles(projectFiles)
        , _listedFolders(listedFolders)
        , _unlisted(unlisted)
    {
    }

    void addSource(const std::string& source, bool recursive)
    {
        std::error_code ec;
        const fs::path path = fs::absolute(fs::path(source), ec);
        if (ec || !fs::exists(path, ec)) {
            _problems.push_back(source + ": not found");
            return;
        }
        if (!fs::is_directory(path, ec)) {
            if (!addFile(path)) {
                _problems.push_back(source + ": not a supported image");
            }
            return;
        }
        if (_listedFolders) {
            walkListed(path, recursive, source);
            return;
        }
        if (recursive) {
            fs::recursive_directory_iterator it(path, fs::directory_options::skip_permission_denied, ec);
            for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (isHidden(it->path())) {
                    if (it->is_directory(ec)) {
                        it.disable_recursion_pending();
                    }
                    continue;
                }
                if (it->is_regular_file(ec)) {
                    addFile(it->path());
                }
            }
        } else {
            fs::directory_iterator it(path, fs::directory_options::skip_permission_denied, ec);
            for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
                if (!isHidden(it->path()) && it->is_regular_file(ec)) {
                    addFile(it->path());
                }
            }
        }
        if (ec) {
            _problems.push_back(source + ": " + ec.message());
        }
    }

    std::vector<Source> take()
    {
        std::sort(_sources.begin(), _sources.end());
        _sources.erase(std::unique(_sources.begin(), _sources.end()), _sources.end());
        return std::move(_sources);
    }

private:
    // Unlike the skipping iterators, this knows exactly which directories were listed to the end, so a caller can tell
    // "no files here" from "could not look".
    void walkListed(const fs::path& root, bool recursive, const std::string& source)
    {
        std::vector<fs::path> pending { root };
        while (!pending.empty()) {
            const fs::path dir = pending.back();
            pending.pop_back();
            std::error_code ec;
            std::vector<fs::path> subdirs;
            fs::directory_iterator it(dir, ec);
            for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
                if (isHidden(it->path())) {
                    continue;
                }
                std::error_code tec;
                const fs::file_status status = it->symlink_status(tec);
                if (tec) {
                    continue;
                }
                if (fs::is_directory(status)) {
                    if (recursive) {
                        subdirs.push_back(it->path());
                    }
                } else if (it->is_regular_file(tec)) {
                    addFile(it->path());
                }
            }
            if (ec) {
                const std::string message = dir.string() + ": " + ec.message();
                if (dir == root) {
                    _problems.push_back(source + ": " + ec.message());
                } else {
                    _unlisted->push_back(message);
                }
                continue;
            }
            std::error_code cec;
            const fs::path canonical = fs::canonical(dir, cec);
            if (!cec) {
                _listedFolders->insert(canonical.string());
            }
            pending.insert(pending.end(), subdirs.begin(), subdirs.end());
        }
    }

    bool addFile(const fs::path& file)
    {
        const std::string filename = file.filename().string();
        const std::string extension = lowerExtension(filename);
        const bool projectFile = _projectFiles && extension == "ntpz";
        if (!projectFile && !_extensions.count(extension)) {
            return false;
        }
        const std::string parent = file.parent_path().string();
        auto it = _canonicalFolders.find(parent);
        if (it == _canonicalFolders.end()) {
            std::error_code ec;
            const fs::path canonical = fs::canonical(file.parent_path(), ec);
            it = _canonicalFolders.emplace(parent, ec ? std::string() : canonical.string()).first;
        }
        if (it->second.empty()) {
            _problems.push_back(file.string() + ": cannot resolve its folder");
            return true;
        }
        (projectFile ? *_projectFiles : _sources).push_back(Source { it->second, filename });
        return true;
    }

    const std::set<std::string>& _extensions;
    std::vector<std::string>& _problems;
    std::map<std::string, std::string> _canonicalFolders;
    std::vector<Source> _sources;
    std::vector<Source>* _projectFiles;
    std::set<std::string>* _listedFolders;
    std::vector<std::string>* _unlisted;
};

/// The file names in folder that end like a take project file.
std::set<std::string>
takeFilesIn(const fs::path& folder)
{
    static const std::string kSuffix = ".ntpz";
    std::set<std::string> names;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (name.size() > kSuffix.size() && name.compare(name.size() - kSuffix.size(), kSuffix.size(), kSuffix) == 0) {
            names.insert(name);
        }
    }

    return names;
}

bool
claimedByTake(const std::set<std::string>& takeFiles, const std::string& imageName)
{
    const std::string prefix = imageName + ".";
    for (auto it = takeFiles.lower_bound(prefix); it != takeFiles.end() && it->compare(0, prefix.size(), prefix) == 0; ++it) {
        TakeName parsed;
        if (TakeName::parse(*it, { imageName }, &parsed)) {
            return true;
        }
    }

    return false;
}

/// Copies source into folder under its own name or the first free name with a _N suffix, and
/// its sidecar alongside under the matching name. A name that a sidecar or a take project file in
/// takeFiles (folder's, from takeFilesIn) already belongs to is not free. *created lists every
/// file made, kept even on failure so the caller can delete them.
std::string
copyWithFreeName(const fs::path& source, const fs::path& folder, const std::set<std::string>& takeFiles, std::string* newName, std::vector<std::string>* created)
{
    const std::string filename = source.filename().string();
    const size_t dot = filename.find_last_of('.');
    const std::string stem = (dot == std::string::npos || dot == 0) ? filename : filename.substr(0, dot);
    const std::string ext = (dot == std::string::npos || dot == 0) ? std::string() : filename.substr(dot);
    const std::string sourceSidecar = PhotoMetadata::sidecarPath(source.string());
    std::error_code ec;
    const bool hasSidecar = fs::exists(fs::path(sourceSidecar), ec);

    for (unsigned n = 0;; ++n) {
        const std::string name = n == 0 ? filename : stem + "_" + std::to_string(n) + ext;
        const fs::path target = folder / name;
        const std::string targetSidecar = PhotoMetadata::sidecarPath(target.string());
        // A leftover sidecar or take would otherwise be adopted by an unrelated image.
        if (fs::exists(fs::path(targetSidecar), ec) || claimedByTake(takeFiles, name)) {
            continue;
        }
        if (!fs::copy_file(source, target, fs::copy_options::none, ec)) {
            if (ec == std::errc::file_exists) {
                continue;
            }
            return "cannot copy to " + target.string() + ": " + ec.message();
        }
        created->push_back(target.string());
        if (hasSidecar) {
            if (!fs::copy_file(fs::path(sourceSidecar), fs::path(targetSidecar), fs::copy_options::none, ec)) {
                return "cannot copy sidecar to " + targetSidecar + ": " + ec.message();
            }
            created->push_back(targetSidecar);
        }
        *newName = name;
        return std::string();
    }
}

void
removeFiles(const std::vector<std::string>& paths)
{
    std::error_code ec;
    for (const std::string& path : paths) {
        fs::remove(fs::path(path), ec);
    }
}

bool
isDigits(const std::string& s, size_t pos, size_t count)
{
    for (size_t i = pos; i < pos + count; ++i) {
        if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i]))) {
            return false;
        }
    }
    return true;
}

void
replaceAll(std::string& s, const std::string& from, const std::string& to)
{
    for (size_t pos = s.find(from); pos != std::string::npos; pos = s.find(from, pos + to.size())) {
        s.replace(pos, from.size(), to);
    }
}

} // namespace

PhotoImport::PhotoImport(PhotoCatalog& catalog, PhotoImportOptions options)
    : _catalog(catalog)
    , _options(std::move(options))
{
}

PhotoImport::~PhotoImport()
{
    cancel();
    if (_thread.joinable()) {
        _thread.join();
    }
}

std::vector<std::string>
PhotoImport::supportedExtensions()
{
    std::set<std::string> all(OiioReadSupport::readableExtensions().begin(), OiioReadSupport::readableExtensions().end());
    for (std::string_view raw : RawExtensions::kExtensions) {
        all.insert(std::string(raw));
    }
    return std::vector<std::string>(all.begin(), all.end());
}

std::string
PhotoImport::listImageFiles(const std::string& folder, bool recursive, std::vector<std::pair<std::string, std::string>>* files,
                            std::vector<std::pair<std::string, std::string>>* projectFiles, std::set<std::string>* listedFolders,
                            std::vector<std::string>* unlisted)
{
    files->clear();
    std::vector<Source> projects;
    const std::vector<std::string> extensionList = supportedExtensions();
    const std::set<std::string> extensions(extensionList.begin(), extensionList.end());
    std::vector<std::string> problems;
    Collector collector(extensions, problems, projectFiles ? &projects : nullptr, listedFolders, unlisted);
    collector.addSource(folder, recursive);
    for (const Source& source : collector.take()) {
        files->emplace_back(source.folder, source.filename);
    }
    if (projectFiles) {
        projectFiles->clear();
        for (const Source& source : projects) {
            projectFiles->emplace_back(source.folder, source.filename);
        }
    }
    return problems.empty() ? std::string() : problems.front();
}

std::string
PhotoImport::checkDateTemplate(const std::string& dateTemplate)
{
    for (size_t pos = 0; pos < dateTemplate.size(); ++pos) {
        if (dateTemplate[pos] == '}') {
            return "Unmatched } in folder template " + dateTemplate;
        }
        if (dateTemplate[pos] != '{') {
            continue;
        }
        const size_t end = dateTemplate.find('}', pos);
        if (end == std::string::npos) {
            return "Unmatched { in folder template " + dateTemplate;
        }
        const std::string field = dateTemplate.substr(pos, end - pos + 1);
        if (std::find(std::begin(kDateFields), std::end(kDateFields), field) == std::end(kDateFields)) {
            return "Unknown field " + field + " in folder template " + dateTemplate + "; use {YYYY}, {YY}, {MM} or {DD}";
        }
        pos = end;
    }
    const fs::path path(dateTemplate);
    if (path.is_absolute()) {
        return "Folder template " + dateTemplate + " must be relative to the destination";
    }
    for (const fs::path& part : path) {
        if (part == "..") {
            return "Folder template " + dateTemplate + " must stay inside the destination";
        }
    }
    return std::string();
}

std::string
PhotoImport::expandDateTemplate(const std::string& dateTemplate, const std::string& captureTime, std::time_t fallbackTime)
{
    std::string year, month, day;
    if (isDigits(captureTime, 0, 4) && captureTime.size() >= 10 && captureTime[4] == '-' && isDigits(captureTime, 5, 2)
        && captureTime[7] == '-' && isDigits(captureTime, 8, 2)) {
        year = captureTime.substr(0, 4);
        month = captureTime.substr(5, 2);
        day = captureTime.substr(8, 2);
    } else {
        struct tm local {};
        localtime_r(&fallbackTime, &local);
        char buf[16];
        std::snprintf(buf, sizeof(buf), "%04d", local.tm_year + 1900);
        year = buf;
        std::snprintf(buf, sizeof(buf), "%02d", local.tm_mon + 1);
        month = buf;
        std::snprintf(buf, sizeof(buf), "%02d", local.tm_mday);
        day = buf;
    }
    std::string out = dateTemplate;
    replaceAll(out, "{YYYY}", year);
    replaceAll(out, "{YY}", year.substr(2));
    replaceAll(out, "{MM}", month);
    replaceAll(out, "{DD}", day);
    return out;
}

namespace {

bool
isInside(const fs::path& path, const fs::path& root)
{
    const fs::path relative = path.lexically_relative(root);
    return !relative.empty() && *relative.begin() != "..";
}

} // namespace

bool
PhotoImport::stopRequested() const
{
    return _cancel.load() || _catalog.shuttingDown();
}

PhotoImportResult
PhotoImport::run(const ProgressCallback& progress)
{
    PhotoCatalog::ImportLease lease(_catalog);
    if (!lease.ok()) {
        PhotoImportResult result;
        result.error = PhotoCatalog::busyError();
        return result;
    }
    return runLeased(progress);
}

PhotoImportResult
PhotoImport::runLeased(const ProgressCallback& progress)
{
    PhotoImportResult result;
    if (!_catalog.isOpen()) {
        result.error = "Photo catalog is not open";
        return result;
    }

    const bool copy = _options.mode == PhotoImportOptions::Mode::eCopy;
    fs::path destination;
    if (copy) {
        if (_options.destination.empty()) {
            result.error = "No destination folder to copy the images into";
            return result;
        }
        result.error = checkDateTemplate(_options.dateTemplate);
        if (!result.error.empty()) {
            return result;
        }
        std::error_code ec;
        fs::create_directories(fs::path(_options.destination), ec);
        destination = fs::canonical(fs::path(_options.destination), ec);
        if (ec) {
            result.error = "Cannot use destination folder " + _options.destination + ": " + ec.message();
            return result;
        }
    }

    const std::vector<std::string> extensionList = supportedExtensions();
    const std::set<std::string> extensions(extensionList.begin(), extensionList.end());
    Collector collector(extensions, result.problems);
    for (const std::string& source : _options.sources) {
        collector.addSource(source, _options.recursive);
    }
    const std::vector<Source> sources = collector.take();
    result.found = sources.size();

    PhotoImportProgress status;
    status.total = sources.size();
    if (progress && !progress(status)) {
        cancel();
    }

    PhotoCatalog::ImageWriter writer(_catalog, true);
    if (!writer.error().empty()) {
        result.error = writer.error();
        return result;
    }

    const int batchSize = std::max(1, _options.batchSize);
    int inBatch = 0;
    std::size_t addedInBatch = 0;
    std::vector<std::string> batchCopies;
    std::map<std::string, std::string> canonicalTargets;
    std::map<std::string, std::set<std::string>> targetTakeFiles;
    std::set<std::string> imageFolders;

    auto failBatch = [&](const std::string& error) {
        writer.rollback();
        removeFiles(batchCopies);
        batchCopies.clear();
        result.added -= addedInBatch;
        status.added = result.added;
        result.error = error;
    };

    for (const Source& source : sources) {
        if (stopRequested()) {
            result.cancelled = true;
            break;
        }
        if (!writer.inTransaction()) {
            const std::string error = writer.begin();
            if (!error.empty()) {
                result.error = error;
                break;
            }
        }

        const std::string path = (fs::path(source.folder) / source.filename).string();
        std::string error;
        bool present = false;
        if (!copy) {
            error = writer.contains(source.folder, source.filename, &present);
            if (!error.empty()) {
                failBatch(error);
                break;
            }
        }

        struct stat st;
        if (present) {
            ++result.alreadyInCatalog;
            imageFolders.insert(source.folder);
        } else if (::stat(path.c_str(), &st) != 0) {
            result.problems.push_back(path + ": cannot read the file");
        } else {
            const PhotoMetadata metadata = PhotoMetadata::read(path);
            if (!metadata.ok()) {
                result.problems.push_back(path + ": " + metadata.error);
            }
            if (!metadata.warning.empty()) {
                result.problems.push_back(path + ": " + metadata.warning);
            }
            // An image exiv2 cannot open still has its sidecar applied.
            const bool haveMetadata = metadata.ok() || metadata.sidecarParsed;
            const std::string captureTime = haveMetadata ? metadata.captureTime : std::string();

            PhotoCatalog::ImageRecord record;
            record.folder = source.folder;
            record.filename = source.filename;
            record.fileSize = st.st_size;
            record.mtime = PhotoCatalog::modificationTime(path);
            record.originalFilename = source.filename;
            record.originalMtime = record.mtime;
            record.metadata = haveMetadata ? &metadata : nullptr;
            std::string imagePath = path;
            bool usable = true;

            if (copy) {
                bool duplicate = false;
                error = writer.containsDuplicate(source.filename, record.fileSize, captureTime, record.originalMtime, &duplicate);
                if (!error.empty()) {
                    failBatch(error);
                    break;
                }
                if (duplicate) {
                    usable = false;
                    ++result.skippedDuplicates;
                    ++status.skippedDuplicates;
                }
            }

            if (copy && usable) {
                const std::string relative = expandDateTemplate(_options.dateTemplate, captureTime, st.st_mtime);
                auto target = canonicalTargets.find(relative);
                if (target == canonicalTargets.end()) {
                    std::error_code ec;
                    const fs::path folder = destination / relative;
                    // weakly_canonical resolves a symlink among the existing components before anything is
                    // created through it; the final canonical check covers what creation itself resolved.
                    std::string resolved;
                    const fs::path planned = fs::weakly_canonical(folder, ec);
                    if (!ec && isInside(planned, destination)) {
                        fs::create_directories(folder, ec);
                        const fs::path canonical = fs::canonical(folder, ec);
                        if (!ec && isInside(canonical, destination)) {
                            resolved = canonical.string();
                        }
                    }
                    target = canonicalTargets.emplace(relative, resolved).first;
                }
                std::vector<std::string> created;
                std::string newName;
                std::string copyError;
                if (target->second.empty()) {
                    copyError = "cannot create " + (destination / relative).string() + " inside the destination";
                } else {
                    auto takeFiles = targetTakeFiles.find(target->second);
                    if (takeFiles == targetTakeFiles.end()) {
                        takeFiles = targetTakeFiles.emplace(target->second, takeFilesIn(fs::path(target->second))).first;
                    }
                    copyError = copyWithFreeName(fs::path(path), fs::path(target->second), takeFiles->second, &newName, &created);
                }
                if (copyError.empty()) {
                    batchCopies.insert(batchCopies.end(), created.begin(), created.end());
                    record.folder = target->second;
                    record.filename = newName;
                    imagePath = (fs::path(record.folder) / newName).string();
                    struct stat copied;
                    if (::stat(imagePath.c_str(), &copied) == 0) {
                        record.fileSize = copied.st_size;
                    }
                    record.mtime = PhotoCatalog::modificationTime(imagePath);
                } else {
                    removeFiles(created);
                    result.problems.push_back(path + ": " + copyError);
                    usable = false;
                }
            }

            if (usable) {
                if (metadata.sidecarParsed) {
                    record.sidecarMtimeRead = PhotoCatalog::modificationTime(PhotoMetadata::sidecarPath(imagePath));
                }
                bool inserted = false;
                error = writer.insert(record, &inserted);
                if (!error.empty()) {
                    failBatch(error);
                    break;
                }
                if (inserted) {
                    ++result.added;
                    ++addedInBatch;
                } else {
                    ++result.alreadyInCatalog;
                }
                imageFolders.insert(record.folder);
            }
        }

        ++inBatch;
        ++status.done;
        status.added = result.added;
        status.currentPath = path;
        if (progress && !progress(status)) {
            cancel();
        }
        if (inBatch >= batchSize) {
            error = writer.commit();
            if (!error.empty()) {
                failBatch(error);
                break;
            }
            inBatch = 0;
            addedInBatch = 0;
            batchCopies.clear();
        }
    }

    if (result.error.empty()) {
        const std::string error = writer.commit();
        if (!error.empty()) {
            failBatch(error);
        }
    }
    if (result.error.empty() && _options.syncTakes && !imageFolders.empty()) {
        PhotoCatalog::RescanResult takes;
        const std::string error = _catalog.syncFolderTakes(imageFolders, takes);
        result.problems.insert(result.problems.end(), takes.problems.begin(), takes.problems.end());
        if (!error.empty()) {
            result.problems.push_back(error);
        }
    }
    return result;
}

bool
PhotoImport::start(const ProgressCallback& progress)
{
    if (_thread.joinable()) {
        return false;
    }
    _thread = std::thread([this, progress]() { _threadResult = run(progress); });
    return true;
}

PhotoImportResult
PhotoImport::wait()
{
    if (_thread.joinable()) {
        _thread.join();
    }
    return std::move(_threadResult);
}

NATRON_NAMESPACE_EXIT
