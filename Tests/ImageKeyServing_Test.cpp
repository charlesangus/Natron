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

#include "Global/Macros.h"

#include <cstddef>
#include <vector>

#include <gtest/gtest.h>

#include "Engine/ImageKey.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_USING

namespace {

const U64 kNodeHash = 0x5eed;

ImageKey
requestKey(bool fullScale)
{
    return ImageKey(nullptr, kNodeHash, false /*frameVaryingOrAnimated*/, 1., ViewIdx(0), false /*draftMode*/, fullScale);
}

ImageKey
entryKey(bool fullScale,
         unsigned int mipmapLevel)
{
    return requestKey(fullScale).forEntry(mipmapLevel, ImageLayerDesc::getRGBAComponents(), eImageBitDepthFloat);
}

std::vector<ImageKey>
servingKeys(const ImageKey& request,
            unsigned int coarsestMipmapLevel,
            unsigned int finestMipmapLevel)
{
    std::vector<ImageKey> visited;

    request.forEachServingKey(coarsestMipmapLevel, finestMipmapLevel, ImageLayerDesc::getRGBAComponents(), eImageBitDepthFloat, [&visited](const ImageKey& candidate) {
        visited.push_back(candidate);

        return false;
    });

    return visited;
}

// The position of key in visited, or -1.
int
indexOf(const std::vector<ImageKey>& visited,
        const ImageKey& key)
{
    for (std::size_t i = 0; i < visited.size(); ++i) {
        if (visited[i] == key) {
            return (int)i;
        }
    }

    return -1;
}

} // namespace

TEST(ImageKeyServingTest, UnflaggedRequestFindsFinerFullScaleEntry)
{
    const std::vector<ImageKey> visited = servingKeys(requestKey(false), 2, 0);

    const int fullScaleLevel0 = indexOf(visited, entryKey(true, 0));
    const int ownLevel0 = indexOf(visited, entryKey(false, 0));
    EXPECT_NE(-1, fullScaleLevel0) << "a level-2 request skips the level-0 entry of a full-scale render";
    EXPECT_NE(-1, ownLevel0);
    EXPECT_LT(ownLevel0, fullScaleLevel0) << "the exact flag must be tried before the full-scale one";
    EXPECT_NE(-1, indexOf(visited, entryKey(true, 1)));
    EXPECT_EQ(-1, indexOf(visited, entryKey(true, 2))) << "at its own level a request keeps to its exact key";
    EXPECT_LT(indexOf(visited, entryKey(false, 2)), indexOf(visited, entryKey(false, 1)));
    EXPECT_LT(indexOf(visited, entryKey(true, 1)), ownLevel0) << "a coarser level must still come before a finer one";
}

TEST(ImageKeyServingTest, FullScaleRequestKeepsItsFlag)
{
    const std::vector<ImageKey> visited = servingKeys(requestKey(true), 2, 0);

    for (unsigned int level = 0; level <= 2; ++level) {
        EXPECT_NE(-1, indexOf(visited, entryKey(true, level))) << level;
        EXPECT_EQ(-1, indexOf(visited, entryKey(false, level))) << level;
    }
}

TEST(ImageKeyServingTest, NoCoarserEntryServes)
{
    const std::vector<ImageKey> fullScale = servingKeys(requestKey(true), 0, 0);

    EXPECT_NE(-1, indexOf(fullScale, entryKey(true, 0)));
    for (unsigned int level = 1; level <= 2; ++level) {
        EXPECT_EQ(-1, indexOf(fullScale, entryKey(true, level))) << level;
        EXPECT_EQ(-1, indexOf(fullScale, entryKey(false, level))) << level;
    }

    const std::vector<ImageKey> unflagged = servingKeys(requestKey(false), 0, 0);
    EXPECT_NE(-1, indexOf(unflagged, entryKey(false, 0)));
    EXPECT_EQ(-1, indexOf(unflagged, entryKey(true, 0))) << "a level-0 request without the flag keeps to its exact key";
}

TEST(ImageKeyServingTest, FlagStaysInTheExactKey)
{
    EXPECT_FALSE(entryKey(true, 0) == entryKey(false, 0));
    EXPECT_NE(entryKey(true, 0).getHash(), entryKey(false, 0).getHash());
}
