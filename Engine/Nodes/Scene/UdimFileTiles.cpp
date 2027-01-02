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

#include "UdimFileTiles.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#ifdef emit
#define NATRON_UDIMFILETILES_RESTORE_EMIT
#undef emit
#endif
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usdShade/udimUtils.h>
#ifdef NATRON_UDIMFILETILES_RESTORE_EMIT
#undef NATRON_UDIMFILETILES_RESTORE_EMIT
#define emit
#endif

#include "Engine/Nodes/Scene/LiveTextureStore.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kFirstUdimTile = 1001;

// The tile a file name stands for when it is the pattern's name with four digits for the token,
// 0 otherwise.
int
tileOfName(const std::string& name,
           const std::string& before,
           const std::string& after)
{
    const std::size_t digits = 4;

    if ((name.size() != before.size() + digits + after.size()) || (name.compare(0, before.size(), before) != 0)
        || (name.compare(before.size() + digits, after.size(), after) != 0)) {
        return 0;
    }
    int tile = 0;
    for (std::size_t i = before.size(); i < before.size() + digits; ++i) {
        if (!std::isdigit((unsigned char)name[i])) {
            return 0;
        }
        tile = tile * 10 + (name[i] - '0');
    }

    return tile;
}

// The tiles above LiveTextureSource::kLastUsdUdimTile with a file in the directory of pattern.
std::vector<int>
tilesBeyondUsd(const std::string& pattern)
{
    std::vector<int> beyond;
    const std::string token(kLiveTextureUdimToken);
    const std::size_t slash = pattern.rfind('/');
    const std::size_t at = pattern.rfind(token);

    if ((slash == std::string::npos) || (at == std::string::npos) || (at < slash) || (pattern.find(token) != at)) {
        return beyond;
    }
    const std::string directory = pattern.substr(0, std::max<std::size_t>(slash, 1));
    const std::string before = pattern.substr(slash + 1, at - slash - 1);
    const std::string after = pattern.substr(at + token.size());
    std::error_code error;
    std::filesystem::directory_iterator it(directory, error);
    if (error) {
        return beyond;
    }
    std::filesystem::directory_iterator end;
    for (; it != end; it.increment(error)) {
        if (error) {
            break;
        }
        const int tile = tileOfName(it->path().filename().string(), before, after);
        if ((tile > LiveTextureSource::kLastUsdUdimTile) && !it->is_directory(error)) {
            beyond.push_back(tile);
        }
    }
    std::sort(beyond.begin(), beyond.end());

    return beyond;
}

// path anchored as the asset resolver would look for it, for when no tile of it resolved: next to
// anchor, or in the working directory with no anchor on disk. A URI is left as it is.
std::string
anchorPath(const std::string& path,
           const PXR_NS::SdfLayerHandle& anchor)
{
    const std::size_t colon = path.find(':');
    const bool uri = (colon != std::string::npos) && (colon > 1) && (colon < path.find('/'));
    const std::filesystem::path relative(path);

    if (uri || !relative.is_relative()) {
        return path;
    }
    const std::string layerPath = anchor ? anchor->GetRealPath() : std::string();
    std::filesystem::path base;
    if (!layerPath.empty()) {
        base = std::filesystem::path(layerPath).parent_path();
    } else {
        std::error_code error;
        base = std::filesystem::current_path(error);
        if (error) {
            return path;
        }
    }

    return (base / relative).lexically_normal().string();
}

// The pattern of path where USD found tile's file resolved: the resolved file with the token back
// in place of the tile.
std::string
resolvedPattern(const std::string& path,
                const std::string& resolved)
{
    const std::string token(kLiveTextureUdimToken);
    const std::size_t at = path.find(token);
    const std::size_t digits = 4;
    const std::string suffix = (at == std::string::npos) ? std::string() : path.substr(at + token.size());

    if ((at == std::string::npos) || (resolved.size() < suffix.size() + digits)
        || (resolved.compare(resolved.size() - suffix.size(), suffix.size(), suffix) != 0)) {
        return std::string();
    }

    return resolved.substr(0, resolved.size() - suffix.size() - digits) + token + suffix;
}
// The directory whose entries are the tiles of path, or the directories holding them when the token
// is in a directory's name.
std::string
tileDirectory(const std::string& path,
              const PXR_NS::SdfLayerHandle& anchor)
{
    const std::string anchored = anchorPath(path, anchor);
    const std::size_t at = anchored.find(kLiveTextureUdimToken);
    const std::size_t slash = (at == std::string::npos) ? std::string::npos : anchored.rfind('/', at);

    if (slash == std::string::npos) {
        return std::string();
    }

    return anchored.substr(0, std::max<std::size_t>(slash, 1));
}

// When directory last changed, or the earliest time for one that cannot be read.
std::filesystem::file_time_type
lastChanged(const std::string& directory)
{
    std::error_code error;
    const std::filesystem::file_time_type changed = directory.empty() ? std::filesystem::file_time_type::min() : std::filesystem::last_write_time(directory, error);

    return error ? std::filesystem::file_time_type::min() : changed;
}

// Whether a listing read with the directory changed at stamp still holds. A file system keeping
// coarse times can show the same time after another file comes in within it, so a recent time
// proves nothing.
bool
settled(std::filesystem::file_time_type stamp)
{
    const std::chrono::seconds coarsest(2);

    return (stamp == std::filesystem::file_time_type::min()) || (std::filesystem::file_time_type::clock::now() - stamp > coarsest);
}
} // anonymous namespace

UdimFileTiles
UdimFileTilesCache::get(const std::string& path,
                        const PXR_NS::SdfLayerHandle& anchor)
{
    if (path.empty() || !PXR_NS::UsdShadeUdimUtils::IsUdimIdentifier(path)) {
        return UdimFileTiles();
    }
    const std::string key = (anchor ? anchor->GetIdentifier() : std::string()) + '\n' + path;
    const std::filesystem::file_time_type stamp = lastChanged(tileDirectory(path, anchor));
    {
        std::lock_guard<std::mutex> lock(_mutex);
        const std::map<std::string, Entry>::const_iterator found = _entries.find(key);
        if ((found != _entries.end()) && (found->second.stamp == stamp) && settled(stamp)) {
            return found->second.tiles;
        }
    }
    // Outside the lock: other materials' listings must not wait on this one's disk reads.
    UdimFileTiles tiles = listUdimFileTiles(path, anchor);
    std::lock_guard<std::mutex> lock(_mutex);
    _entries[key] = Entry { tiles, stamp };

    return tiles;
}

void
UdimFileTilesCache::clear()
{
    std::lock_guard<std::mutex> lock(_mutex);

    _entries.clear();
}

std::vector<int>
UdimFileTiles::laidOut() const
{
    std::vector<int> tiles;

    tiles.reserve(found.size() + gaps.size());
    std::merge(found.begin(), found.end(), gaps.begin(), gaps.end(), std::back_inserter(tiles));

    return tiles;
}

UdimFileTiles
listUdimFileTiles(const std::string& path,
                  const PXR_NS::SdfLayerHandle& anchor)
{
    UdimFileTiles tiles;

    if (path.empty() || !PXR_NS::UsdShadeUdimUtils::IsUdimIdentifier(path)) {
        return tiles;
    }
    std::map<int, std::string> resolvedTiles;
    for (const PXR_NS::UsdShadeUdimUtils::ResolvedPathAndTile& resolved : PXR_NS::UsdShadeUdimUtils::ResolveUdimTilePaths(path, anchor)) {
        const int tile = std::atoi(resolved.second.c_str());
        if ((tile >= kFirstUdimTile) && (tile <= LiveTextureSource::kLastUsdUdimTile)) {
            resolvedTiles.emplace(tile, resolved.first);
        }
    }
    for (const std::pair<const int, std::string>& resolved : resolvedTiles) {
        tiles.found.push_back(resolved.first);
        tiles.files.push_back(resolved.second);
    }
    const std::string lowestPath = resolvedTiles.empty() ? std::string() : resolvedTiles.begin()->second;
    if (!tiles.found.empty()) {
        std::vector<int>::const_iterator next = tiles.found.begin();
        for (int tile = kFirstUdimTile; tile < tiles.found.back(); ++tile) {
            if (*next == tile) {
                ++next;
            } else {
                tiles.gaps.push_back(tile);
            }
        }
    }
    const std::string found = lowestPath.empty() ? std::string() : resolvedPattern(path, lowestPath);
    tiles.beyond = tilesBeyondUsd(found.empty() ? anchorPath(path, anchor) : found);

    return tiles;
}

std::string
joinUdimTiles(const std::vector<int>& tiles)
{
    std::string text;

    for (int tile : tiles) {
        text += (text.empty() ? "" : ", ") + std::to_string(tile);
    }

    return text;
}

NATRON_NAMESPACE_EXIT
