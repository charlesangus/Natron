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

#include "PyroCheckpoint.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoAttribute.h"
#include "Engine/Geo/GeoFileFormat.h"
#include "Engine/Hash64.h"
#include "Engine/RenderContext.h"

NATRON_NAMESPACE_ENTER

namespace {

std::string
filePrefix(const PyroCheckpointSettings& settings)
{
    const std::string prefix = settings.baseName + ".v" + std::to_string(settings.version) + ".";

    return settings.series.empty() ? prefix : (prefix + settings.series + ".");
}

std::string
fileSuffix()
{
    return std::string(".") + kGeoFileExtension;
}

// The frame of a checkpoint file named @p name, false for any other file.
bool
frameOfName(const std::string& name,
            const std::string& prefix,
            const std::string& suffix,
            int* frame)
{
    if ((name.size() <= prefix.size() + suffix.size()) || (name.compare(0, prefix.size(), prefix) != 0)
        || (name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0)) {
        return false;
    }
    const std::string digits = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
    std::size_t first = (digits[0] == '-') ? 1 : 0;
    if ((first >= digits.size()) || (digits.size() - first > 10)) {
        return false;
    }
    for (std::size_t i = first; i < digits.size(); ++i) {
        if ((digits[i] < '0') || (digits[i] > '9')) {
            return false;
        }
    }
    const long long value = std::stoll(digits);
    if ((value < INT32_MIN) || (value > INT32_MAX)) {
        return false;
    }
    *frame = (int)value;

    return true;
}

// The checkpoint files of @p settings by frame; of two files naming one frame, the one
// pyroCheckpointPath() names wins, as it is the one written.
std::map<int, std::string>
checkpointFiles(const PyroCheckpointSettings& settings)
{
    std::map<int, std::string> files;
    std::error_code ec;
    std::filesystem::directory_iterator it(settings.folder, ec);
    if (ec) {
        return files;
    }
    const std::string prefix = filePrefix(settings);
    const std::string suffix = fileSuffix();
    for (; it != std::filesystem::directory_iterator(); it.increment(ec)) {
        if (ec) {
            break;
        }
        int frame = 0;
        if (!it->is_regular_file(ec) || !frameOfName(it->path().filename().string(), prefix, suffix, &frame)) {
            continue;
        }
        const std::string path = it->path().string();
        const auto found = files.find(frame);
        if ((found == files.end()) || (path == pyroCheckpointPath(settings, frame))) {
            files[frame] = path;
        }
    }

    return files;
}

bool
fail(std::string* error,
     const std::string& message)
{
    if (error) {
        *error = message;
    }

    return false;
}

const GeoAttribute*
detailAttribute(const GeoDetail& detail,
                const char* name,
                GeoStorageEnum storage,
                int tupleSize,
                bool isArray)
{
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassDetail, name);
    if (!attribute || (attribute->storage() != storage) || (attribute->desc().tupleSize != tupleSize) || (attribute->isArray() != isArray)) {
        return nullptr;
    }

    return attribute;
}

struct CheckpointStamps {
    int frame = 0;
    U64 solveHash = 0;
    const GeoAttribute* tiles = nullptr;
};

// The stamps of @p detail, read from @p path, false when they do not make it a checkpoint of this format.
bool
checkpointStamps(const GeoDetail& detail,
                 const std::string& path,
                 CheckpointStamps* stamps,
                 std::string* error)
{
    const GeoAttribute* format = detailAttribute(detail, kPyroCheckpointFormatAttr, eGeoStorageInt64, 1, false);
    const GeoAttribute* frame = detailAttribute(detail, kPyroCheckpointFrameAttr, eGeoStorageInt64, 1, false);
    const GeoAttribute* hash = detailAttribute(detail, kPyroCheckpointSolveHashAttr, eGeoStorageInt64, 1, false);
    const GeoAttribute* tiles = detailAttribute(detail, kPyroCheckpointTilesAttr, eGeoStorageInt32, 3, true);
    if (!format || !frame || !hash || !tiles) {
        return fail(error, path + " is not a simulation checkpoint");
    }
    if (format->get<std::int64_t>(0) != kPyroCheckpointFormat) {
        return fail(error, path + " is a checkpoint of another format");
    }
    stamps->frame = (int)frame->get<std::int64_t>(0);
    stamps->solveHash = static_cast<U64>(hash->get<std::int64_t>(0));
    stamps->tiles = tiles;

    return true;
}

// The frame and solve hash @p path is stamped with, reading nothing else of it.
bool
readStamps(const std::string& path,
           int* frame,
           U64* solveHash,
           std::string* error)
{
    try {
        const GeoDetail detail = geoFileReadDetailAttributes(path);
        CheckpointStamps read;
        if (!checkpointStamps(detail, path, &read, error)) {
            return false;
        }
        *frame = read.frame;
        *solveHash = read.solveHash;
    } catch (const std::exception& e) {
        return fail(error, e.what());
    }

    return true;
}

} // anonymous namespace

U64
pyroCheckpointIdentity(U64 solveHash,
                       U64 contextKey,
                       int view)
{
    const U64 mixed = mixRenderContextKey(solveHash, contextKey);
    if (view == 0) {
        return mixed;
    }
    Hash64 hash;
    hash.append(mixed);
    hash.append(view);
    hash.computeHash();

    return hash.value();
}

std::string
pyroCheckpointSeries(U64 contextKey,
                     int view)
{
    std::string series;
    if (view != 0) {
        series = "view" + std::to_string(view);
    }
    if (contextKey != 0) {
        char hex[17];
        std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(contextKey));
        series += (series.empty() ? "ctx" : "_ctx") + std::string(hex);
    }

    return series;
}

bool
pyroCheckpointsEnabled(const PyroCheckpointSettings& settings)
{
    return settings.save && !settings.folder.empty() && !settings.baseName.empty();
}

bool
pyroCheckpointDue(const PyroCheckpointSettings& settings,
                  int startFrame,
                  int frame)
{
    const int interval = std::max(1, settings.interval);

    return (frame >= startFrame) && (((frame - startFrame + 1) % interval) == 0);
}

std::string
pyroCheckpointPath(const PyroCheckpointSettings& settings,
                   int frame)
{
    char digits[16];
    std::snprintf(digits, sizeof(digits), "%04d", frame);

    return (std::filesystem::path(settings.folder) / (filePrefix(settings) + digits + fileSuffix())).string();
}

std::vector<int>
pyroCheckpointFrames(const PyroCheckpointSettings& settings)
{
    std::vector<int> frames;
    for (const std::pair<const int, std::string>& file : checkpointFiles(settings)) {
        frames.push_back(file.first);
    }

    return frames;
}

std::vector<SparseTileCoord>
pyroCheckpointTiles(const SparseTileField& field)
{
    return field.topology().coords();
}

PyroCheckpointWriteResult
pyroWriteCheckpoint(const PyroCheckpointSettings& settings,
                    int frame,
                    U64 solveHash,
                    const GeoDetail& solved,
                    const std::vector<SparseTileCoord>& tiles,
                    std::string* error,
                    const std::function<bool()>& aborted)
{
    std::error_code ec;
    std::filesystem::create_directories(settings.folder, ec);
    if (ec) {
        (void)fail(error, "cannot create the folder " + settings.folder + ": " + ec.message());

        return PyroCheckpointWriteResult::eFailed;
    }
    std::vector<std::int32_t> flat;
    flat.reserve(tiles.size() * 3);
    for (const SparseTileCoord& c : tiles) {
        flat.push_back(c.x);
        flat.push_back(c.y);
        flat.push_back(c.z);
    }
    try {
        GeoDetailBuilder builder(solved);
        builder.addAttribute(eGeoAttribClassDetail, GeoAttributeDesc { kPyroCheckpointFormatAttr, eGeoStorageInt64 }).set<std::int64_t>(0, kPyroCheckpointFormat);
        builder.addAttribute(eGeoAttribClassDetail, GeoAttributeDesc { kPyroCheckpointFrameAttr, eGeoStorageInt64 }).set<std::int64_t>(0, frame);
        builder.addAttribute(eGeoAttribClassDetail, GeoAttributeDesc { kPyroCheckpointSolveHashAttr, eGeoStorageInt64 })
            .set<std::int64_t>(0, static_cast<std::int64_t>(solveHash));
        GeoAttributeDesc tilesDesc { kPyroCheckpointTilesAttr, eGeoStorageInt32, 3 };
        tilesDesc.isArray = true;
        builder.addAttribute(eGeoAttribClassDetail, tilesDesc).setArray<std::int32_t>(0, std::span<const std::int32_t>(flat.data(), flat.size()));
        GeoFileWriteOptions options;
        options.aborted = aborted;
        geoFileWrite(builder.finish(), pyroCheckpointPath(settings, frame), options);
    } catch (const GeoFileAborted&) {
        return PyroCheckpointWriteResult::eAborted;
    } catch (const std::exception& e) {
        (void)fail(error, e.what());

        return PyroCheckpointWriteResult::eFailed;
    }

    return PyroCheckpointWriteResult::eWritten;
}

bool
pyroReadCheckpoint(const std::string& path,
                   PyroCheckpoint* checkpoint,
                   std::string* error,
                   const std::function<bool()>& aborted)
{
    try {
        GeoFileReadOptions options;
        options.aborted = aborted;
        GeoDetail read = geoFileRead(path, options);
        CheckpointStamps stamps;
        if (!checkpointStamps(read, path, &stamps, error)) {
            return false;
        }
        PyroCheckpoint out;
        out.path = path;
        out.frame = stamps.frame;
        out.solveHash = stamps.solveHash;
        std::vector<std::int32_t> flat;
        stamps.tiles->getArray<std::int32_t>(0, flat);
        out.tiles.reserve(flat.size() / 3);
        for (std::size_t i = 0; i + 2 < flat.size(); i += 3) {
            SparseTileCoord c;
            c.x = flat[i];
            c.y = flat[i + 1];
            c.z = flat[i + 2];
            out.tiles.push_back(c);
        }
        GeoDetailBuilder builder(std::move(read));
        for (const char* name : { kPyroCheckpointFormatAttr, kPyroCheckpointFrameAttr, kPyroCheckpointSolveHashAttr, kPyroCheckpointTilesAttr }) {
            (void)builder.removeAttribute(eGeoAttribClassDetail, name);
        }
        out.solved = std::make_shared<const GeoDetail>(builder.finish());
        *checkpoint = std::move(out);
    } catch (const std::exception& e) {
        return fail(error, e.what());
    }

    return true;
}

int
pyroPruneCheckpoints(const PyroCheckpointSettings& settings,
                     int newest)
{
    if (settings.trailLength <= 0) {
        return 0;
    }
    std::map<int, std::string> files = checkpointFiles(settings);
    files.erase(files.upper_bound(newest), files.end());
    int stale = (int)files.size() - settings.trailLength;
    int removed = 0;
    for (auto it = files.begin(); (stale > 0) && (it != files.end()); ++it, --stale) {
        std::error_code ec;
        if (std::filesystem::remove(it->second, ec)) {
            ++removed;
        }
    }

    return removed;
}

PyroCheckpointSearch
pyroFindCheckpoint(const PyroCheckpointSettings& settings,
                   int first,
                   int last,
                   U64 solveHash,
                   const std::function<bool()>& aborted)
{
    PyroCheckpointSearch search;
    const std::map<int, std::string> files = checkpointFiles(settings);
    for (auto it = files.rbegin(); it != files.rend(); ++it) {
        const int frame = it->first;
        if (frame > last) {
            continue;
        }
        if (frame < first) {
            break;
        }
        if (aborted && aborted()) {
            search.aborted = true;
            break;
        }
        const std::string& path = it->second;
        PyroCheckpoint checkpoint;
        std::string error;
        if (!pyroReadCheckpoint(path, &checkpoint, &error, aborted)) {
            if (aborted && aborted()) {
                search.aborted = true;
                break;
            }
            search.unreadable.push_back(error);
            continue;
        }
        if (checkpoint.frame != frame) {
            search.unreadable.push_back(path + " holds frame " + std::to_string(checkpoint.frame));
            continue;
        }
        if (checkpoint.solveHash != solveHash) {
            search.mismatched.push_back(frame);
            continue;
        }
        search.found = true;
        search.checkpoint = std::move(checkpoint);
        break;
    }

    return search;
}

std::vector<PyroCheckpointFile>
pyroListCheckpoints(const PyroCheckpointSettings& settings,
                    U64 identity,
                    const std::function<bool()>& aborted)
{
    std::vector<PyroCheckpointFile> listed;
    for (const std::pair<const int, std::string>& found : checkpointFiles(settings)) {
        if (aborted && aborted()) {
            break;
        }
        PyroCheckpointFile file;
        file.frame = found.first;
        file.path = found.second;
        std::error_code ec;
        const std::uintmax_t bytes = std::filesystem::file_size(file.path, ec);
        file.bytes = ec ? 0 : bytes;
        int frame = 0;
        U64 hash = 0;
        if (!readStamps(file.path, &frame, &hash, &file.error)) {
            file.state = PyroCheckpointFileState::eUnreadable;
        } else if (frame != file.frame) {
            file.state = PyroCheckpointFileState::eUnreadable;
            file.error = file.path + " holds frame " + std::to_string(frame);
        } else {
            file.state = (hash == identity) ? PyroCheckpointFileState::eMatching : PyroCheckpointFileState::eStale;
        }
        listed.push_back(std::move(file));
    }

    return listed;
}

std::string
pyroCheckpointStatus(const PyroCheckpointSettings& settings,
                     const PyroCheckpointWritten& last,
                     U64 identity,
                     const std::function<bool()>& aborted)
{
    std::string status;
    if (!settings.save) {
        status += "Save Checkpoints is off; ";
    }
    if (last.written) {
        status += "Last written: frame " + std::to_string(last.frame) + " \u2192 " + last.path;
    } else {
        status += "None written yet";
    }
    const std::vector<PyroCheckpointFile> files = settings.folder.empty() ? std::vector<PyroCheckpointFile>() : pyroListCheckpoints(settings, identity, aborted);
    if (files.empty()) {
        return status + "; none on disk";
    }
    std::vector<int> stale;
    std::vector<int> unreadable;
    for (const PyroCheckpointFile& file : files) {
        if (file.state == PyroCheckpointFileState::eStale) {
            stale.push_back(file.frame);
        } else if (file.state == PyroCheckpointFileState::eUnreadable) {
            unreadable.push_back(file.frame);
        }
    }
    const auto frameList = [](const std::vector<int>& frames) {
        std::string text;
        for (std::size_t i = 0; i < frames.size(); ++i) {
            text += (i ? ", " : "") + std::to_string(frames[i]);
        }

        return text;
    };
    const auto framesText = [&frameList](const std::vector<int>& frames) {
        return std::string(frames.size() == 1 ? "frame " : "frames ") + frameList(frames);
    };
    std::vector<int> all;
    for (const PyroCheckpointFile& file : files) {
        all.push_back(file.frame);
    }
    status += "; " + std::to_string(files.size()) + " on disk (frames " + frameList(all) + ")";
    if (stale.size() == files.size()) {
        return status + (files.size() == 1 ? ", stale: the solve changed since it was written" : ", stale: the solve changed since they were written");
    }
    if (!stale.empty()) {
        status += "; stale: " + framesText(stale);
    }
    if (!unreadable.empty()) {
        status += "; unreadable: " + framesText(unreadable);
    }

    return status;
}

NATRON_NAMESPACE_EXIT
