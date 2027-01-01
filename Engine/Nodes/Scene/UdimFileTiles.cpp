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
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <string>
#include <system_error>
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
} // anonymous namespace

std::vector<int>
UdimFileTiles::laidOut() const
{
    std::vector<int> tiles;

    tiles.reserve(found.size() + gaps.size());
    std::merge(found.begin(), found.end(), gaps.begin(), gaps.end(), std::back_inserter(tiles));

    return tiles;
}

UdimFileTiles
listUdimFileTiles(const std::string& path)
{
    UdimFileTiles tiles;

    // With no layer to anchor it, a relative path would be looked up from the working directory.
    if (path.empty() || (path[0] != '/') || !PXR_NS::UsdShadeUdimUtils::IsUdimIdentifier(path)) {
        return tiles;
    }
    for (const PXR_NS::UsdShadeUdimUtils::ResolvedPathAndTile& resolved : PXR_NS::UsdShadeUdimUtils::ResolveUdimTilePaths(path, PXR_NS::SdfLayerHandle())) {
        const int tile = std::atoi(resolved.second.c_str());
        if ((tile >= kFirstUdimTile) && (tile <= LiveTextureSource::kLastUsdUdimTile)) {
            tiles.found.push_back(tile);
        }
    }
    std::sort(tiles.found.begin(), tiles.found.end());
    tiles.found.erase(std::unique(tiles.found.begin(), tiles.found.end()), tiles.found.end());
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
    tiles.beyond = tilesBeyondUsd(path);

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
