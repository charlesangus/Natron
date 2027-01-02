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

#include "FileStampRegistry.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <random>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>

#include "Engine/ContentHasher.h"
#include "Engine/FileSystemModel.h"

NATRON_NAMESPACE_ENTER

namespace {
FileIdentity
statIdentity(const std::string& path)
{
    FileIdentity id;
    struct statx st;

    if (statx(AT_FDCWD, path.c_str(), 0, STATX_MTIME | STATX_SIZE | STATX_INO, &st) != 0) {
        return id;
    }
    id.exists = true;
    id.mtimeSec = (std::int64_t)st.stx_mtime.tv_sec;
    id.mtimeNsec = (std::int64_t)st.stx_mtime.tv_nsec;
    id.size = st.stx_size;
    id.inode = st.stx_ino;

    return id;
}

U64
computeStamp(const std::string& path,
             const FileIdentity& id)
{
    ContentHasher h;

    h.appendString(path);
    if (!id.exists) {
        h.appendBool(false);

        return h.finalize();
    }
    h.appendBool(true);
    h.appendI64(id.mtimeSec);
    h.appendI64(id.mtimeNsec);
    h.appendU64(id.size);
    h.appendU64(id.inode);

    return h.finalize();
}

std::string
parentDirectory(const std::string& path)
{
    const std::size_t slash = path.find_last_of('/');

    if (slash == std::string::npos) {
        return std::string();
    }
    if (slash == 0) {
        return std::string("/");
    }

    return path.substr(0, slash);
}

struct SequenceMember {
    int frame;
    int view;
    std::string path;
    FileIdentity identity;
};

std::vector<SequenceMember>
listSequence(const std::string& pattern,
             std::atomic<std::uint64_t>* diskAccesses)
{
    std::map<int, std::map<int, std::string>> sequence;
    std::vector<SequenceMember> members;

    diskAccesses->fetch_add(1, std::memory_order_relaxed);
    FileSystemModel::filesListFromPattern(pattern, &sequence);
    for (std::map<int, std::map<int, std::string>>::const_iterator frame = sequence.begin(); frame != sequence.end(); ++frame) {
        for (std::map<int, std::string>::const_iterator view = frame->second.begin(); view != frame->second.end(); ++view) {
            diskAccesses->fetch_add(1, std::memory_order_relaxed);
            SequenceMember member;
            member.frame = frame->first;
            member.view = view->first;
            member.path = view->second;
            member.identity = statIdentity(view->second);
            members.push_back(member);
        }
    }

    return members;
}

// Members are in frame then view order; each one's stamp is that of its recorded identity.
U64
computeSequenceStamp(const std::string& pattern,
                     const std::vector<SequenceMember>& members,
                     const std::vector<U64>& memberStamps)
{
    ContentHasher h;
    std::size_t frames = 0;

    for (std::size_t i = 0; i < members.size(); ++i) {
        if ((i == 0) || (members[i].frame != members[i - 1].frame)) {
            ++frames;
        }
    }
    h.appendString(pattern);
    h.appendU64(frames);
    for (std::size_t i = 0; i < members.size();) {
        std::size_t end = i;
        while ((end < members.size()) && (members[end].frame == members[i].frame)) {
            ++end;
        }
        h.appendI64(members[i].frame);
        h.appendU64(end - i);
        for (; i < end; ++i) {
            h.appendI64(members[i].view);
            h.appendU64(memberStamps[i]);
        }
    }

    return h.finalize();
}
} // namespace

FileStampRegistry&
FileStampRegistry::instance()
{
    static FileStampRegistry registry;

    return registry;
}

namespace {
std::atomic<U64> g_sessionStampForTesting(0);
} // anonymous namespace

void
FileStampRegistry::setSessionStampForTesting(U64 stamp)
{
    g_sessionStampForTesting.store(stamp, std::memory_order_relaxed);
}

U64
FileStampRegistry::sessionStamp()
{
    const U64 forTesting = g_sessionStampForTesting.load(std::memory_order_relaxed);
    if (forTesting) {
        return forTesting;
    }
    static const U64 stamp = [] {
        std::random_device device;
        ContentHasher h;
        h.appendU64(((U64)device() << 32) ^ (U64)device());
        h.appendU64((U64)std::chrono::steady_clock::now().time_since_epoch().count());
        h.appendU64((U64)std::chrono::system_clock::now().time_since_epoch().count());
        const U64 value = h.finalize();

        return value ? value : 1;
    }();

    return stamp;
}

FileStampRegistry::Entry
FileStampRegistry::entry(const std::string& path)
{
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> k(_mutex);
        std::map<std::string, Entry>::const_iterator it = _entries.find(path);
        if (it != _entries.end()) {
            return it->second;
        }
        generation = _generation;
    }

    // The stat runs unlocked so a slow filesystem does not serialize every other path.
    _diskAccesses.fetch_add(1, std::memory_order_relaxed);
    Entry entry;
    entry.identity = statIdentity(path);
    entry.stamp = computeStamp(path, entry.identity);
    {
        std::lock_guard<std::mutex> k(_mutex);
        if (generation == _generation) {
            // Another thread may have recorded it meanwhile; the first record is the one kept.
            return _entries.emplace(path, entry).first->second;
        }
    }

    return entry;
}

U64
FileStampRegistry::stamp(const std::string& path)
{
    return entry(path).stamp;
}

U64
FileStampRegistry::stamp(const std::string& path,
                         FileIdentity* identity)
{
    const Entry recorded = entry(path);

    if (identity) {
        *identity = recorded.identity;
    }

    return recorded.stamp;
}

bool
FileStampRegistry::recordedStamp(const std::string& path,
                                 U64* stamp)
{
    std::lock_guard<std::mutex> k(_mutex);
    const std::map<std::string, Entry>::const_iterator it = _entries.find(path);

    if (it == _entries.end()) {
        return false;
    }
    if (stamp) {
        *stamp = it->second.stamp;
    }

    return true;
}

FileIdentity
FileStampRegistry::identity(const std::string& path)
{
    return entry(path).identity;
}

bool
FileStampRegistry::matchesDisk(const std::string& path,
                               FileIdentity* recorded)
{
    const FileIdentity pinned = identity(path);

    if (recorded) {
        *recorded = pinned;
    }

    return statIdentity(path) == pinned;
}

FileIdentity
FileStampRegistry::statNow(const std::string& path)
{
    return statIdentity(path);
}

std::string
FileStampRegistry::changedOnDiskMessage(const std::string& path)
{
    return path + " changed on disk since it was loaded, Reload to read it";
}

FileStampRegistry::SequenceEntry
FileStampRegistry::sequenceEntry(const std::string& pattern)
{
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> k(_mutex);
        std::map<std::string, SequenceEntry>::const_iterator it = _sequences.find(pattern);
        if (it != _sequences.end()) {
            return it->second;
        }
        generation = _generation;
    }

    std::vector<SequenceMember> members = listSequence(pattern, &_diskAccesses);
    std::vector<U64> memberStamps(members.size());
    SequenceEntry entry;
    entry.directory = parentDirectory(pattern);
    {
        std::lock_guard<std::mutex> k(_mutex);
        const bool keep = (generation == _generation);
        for (std::size_t i = 0; i < members.size(); ++i) {
            Entry member;
            member.identity = members[i].identity;
            member.stamp = computeStamp(members[i].path, member.identity);
            if (keep) {
                // A member stamped on its own before keeps that record, so both stamps agree on it.
                const Entry& kept = _entries.emplace(members[i].path, member).first->second;
                members[i].identity = kept.identity;
                memberStamps[i] = kept.stamp;
            } else {
                memberStamps[i] = member.stamp;
            }
        }
        entry.stamp = computeSequenceStamp(pattern, members, memberStamps);
        std::shared_ptr<std::vector<SequenceFile>> files = std::make_shared<std::vector<SequenceFile>>();
        files->reserve(members.size());
        for (SequenceMember& member : members) {
            SequenceFile file;
            file.frame = member.frame;
            file.view = member.view;
            file.path = std::move(member.path);
            file.identity = member.identity;
            files->push_back(std::move(file));
        }
        entry.files = files;
        if (keep) {
            _sequences[pattern] = entry;
        }
    }

    return entry;
}

U64
FileStampRegistry::sequenceStamp(const std::string& pattern)
{
    return sequenceEntry(pattern).stamp;
}

std::shared_ptr<const std::vector<SequenceFile>>
FileStampRegistry::sequenceFiles(const std::string& pattern)
{
    return sequenceEntry(pattern).files;
}

void
FileStampRegistry::invalidate(const std::string& path)
{
    const std::string directory = parentDirectory(path);
    const bool isPattern = hasFramePattern(path);
    std::lock_guard<std::mutex> k(_mutex);

    ++_generation;
    _entries.erase(path);
    _sequences.erase(path);
    for (std::map<std::string, SequenceEntry>::iterator it = _sequences.begin(); it != _sequences.end();) {
        if (it->second.directory == directory) {
            it = _sequences.erase(it);
        } else {
            ++it;
        }
    }
    if (!isPattern) {
        return;
    }
    for (std::map<std::string, Entry>::iterator it = _entries.begin(); it != _entries.end();) {
        if (parentDirectory(it->first) == directory) {
            it = _entries.erase(it);
        } else {
            ++it;
        }
    }
}

void
FileStampRegistry::noteReload(const std::string& path)
{
    if (path.empty()) {
        return;
    }
    const std::string key = reloadKey(path);
    std::lock_guard<std::mutex> k(_mutex);

    ++_reloads[key];
    ++_reloadCount;
}

std::uint64_t
FileStampRegistry::reloadCount() const
{
    return _reloadCount.load();
}

std::uint64_t
FileStampRegistry::reloadGeneration(const std::string& path) const
{
    if (path.empty() || (_reloadCount.load() == 0)) {
        return 0;
    }
    const std::string key = reloadKey(path);
    std::lock_guard<std::mutex> k(_mutex);
    const std::map<std::string, std::uint64_t>::const_iterator it = _reloads.find(key);

    return (it != _reloads.end()) ? it->second : 0;
}

std::string
FileStampRegistry::reloadKey(const std::string& path)
{
    std::error_code error;
    std::filesystem::path absolute = std::filesystem::absolute(std::filesystem::path(path), error);
    if (error) {
        absolute = std::filesystem::path(path);
    }

    return absolute.lexically_normal().string();
}

void
FileStampRegistry::clearExcept(const std::vector<std::string>& keep)
{
    std::lock_guard<std::mutex> k(_mutex);

    ++_generation;
    const auto kept = [&keep](const std::string& path) {
        for (const std::string& keptPath : keep) {
            if (coversSameFiles(path, keptPath)) {
                return true;
            }
        }

        return false;
    };
    for (std::map<std::string, Entry>::iterator it = _entries.begin(); it != _entries.end();) {
        if (kept(it->first)) {
            ++it;
        } else {
            it = _entries.erase(it);
        }
    }
    for (std::map<std::string, SequenceEntry>::iterator it = _sequences.begin(); it != _sequences.end();) {
        if (kept(it->first)) {
            ++it;
        } else {
            it = _sequences.erase(it);
        }
    }
}

void
FileStampRegistry::recordedPaths(std::vector<std::string>* files,
                                 std::vector<std::pair<std::string, std::vector<std::string>>>* sequences) const
{
    std::lock_guard<std::mutex> k(_mutex);

    files->reserve(files->size() + _entries.size());
    for (const std::pair<const std::string, Entry>& entry : _entries) {
        files->push_back(entry.first);
    }
    sequences->reserve(sequences->size() + _sequences.size());
    for (const std::pair<const std::string, SequenceEntry>& entry : _sequences) {
        std::vector<std::string> members;
        if (entry.second.files) {
            members.reserve(entry.second.files->size());
            for (const SequenceFile& file : *entry.second.files) {
                members.push_back(file.path);
            }
        }
        sequences->emplace_back(entry.first, std::move(members));
    }
}

bool
FileStampRegistry::isRecordedAndStale(const std::string& path)
{
    if (path.empty()) {
        return false;
    }
    if (!hasFramePattern(path)) {
        FileIdentity recorded;
        {
            std::lock_guard<std::mutex> k(_mutex);
            const std::map<std::string, Entry>::const_iterator it = _entries.find(path);
            if (it == _entries.end()) {
                return false;
            }
            recorded = it->second.identity;
        }

        return statIdentity(path) != recorded;
    }

    const std::string directory = parentDirectory(path);
    std::shared_ptr<const std::vector<SequenceFile>> recorded;
    bool recordsDirectory = false;
    {
        std::lock_guard<std::mutex> k(_mutex);
        const std::map<std::string, SequenceEntry>::const_iterator it = _sequences.find(path);
        if (it != _sequences.end()) {
            recorded = it->second.files;
            recordsDirectory = true;
        }
        for (std::map<std::string, Entry>::const_iterator e = _entries.begin(); !recordsDirectory && (e != _entries.end()); ++e) {
            recordsDirectory = (parentDirectory(e->first) == directory);
        }
    }
    if (!recordsDirectory) {
        return false;
    }
    // Not counted by diskAccessCount(), which counts the accesses made to stamp files.
    std::atomic<std::uint64_t> scans { 0 };
    const std::vector<SequenceMember> members = listSequence(path, &scans);
    if (recorded) {
        if (recorded->size() != members.size()) {
            return true;
        }
        for (std::size_t i = 0; i < members.size(); ++i) {
            const SequenceFile& file = (*recorded)[i];
            if ((file.frame != members[i].frame) || (file.view != members[i].view) || (file.path != members[i].path) || (file.identity != members[i].identity)) {
                return true;
            }
        }
    }
    // A frame stamped on its own, by a reader of that one file, pins it as well.
    std::lock_guard<std::mutex> k(_mutex);
    for (const SequenceMember& member : members) {
        const std::map<std::string, Entry>::const_iterator it = _entries.find(member.path);
        if ((it != _entries.end()) && (it->second.identity != member.identity)) {
            return true;
        }
    }

    return false;
}

std::uint64_t
FileStampRegistry::diskAccessCount() const
{
    return _diskAccesses.load(std::memory_order_relaxed);
}

bool
FileStampRegistry::coversSameFiles(const std::string& a,
                                   const std::string& b)
{
    if (a == b) {
        return true;
    }

    return (hasFramePattern(a) || hasFramePattern(b)) && (parentDirectory(a) == parentDirectory(b));
}

bool
FileStampRegistry::hasFramePattern(const std::string& path)
{
    for (std::size_t i = 0; i < path.size(); ++i) {
        const char c = path[i];
        if (c == '#') {
            return true;
        }
        if (c != '%') {
            continue;
        }
        std::size_t j = i + 1;
        while ((j < path.size()) && (path[j] >= '0') && (path[j] <= '9')) {
            ++j;
        }
        if ((j < path.size()) && ((path[j] == 'd') || (path[j] == 'v') || (path[j] == 'V'))) {
            return true;
        }
    }

    return false;
}

NATRON_NAMESPACE_EXIT
