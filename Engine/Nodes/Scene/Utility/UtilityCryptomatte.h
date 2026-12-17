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

#ifndef Engine_Nodes_Scene_Utility_UtilityCryptomatte_h
#define Engine_Nodes_Scene_Utility_UtilityCryptomatte_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <pxr/base/vt/dictionary.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityAovs.h"

NATRON_NAMESPACE_ENTER

class UtilityRenderBuffer;
struct WavefrontTile;

// The Cryptomatte levels, in the order of their UtilityAov entries.
const std::size_t kUtilityCryptomatteLevels = 3;

// The id of a name at every Cryptomatte level, CryptomatteSupport::hashName() of it; never 0.
std::uint32_t utilityCryptomatteHash(const std::string& name) WARN_UNUSED_RETURN;

// Whether aov is a Cryptomatte level, and which; level is left as it is when it is not.
bool utilityCryptomatteLevel(UtilityAov aov,
                             std::size_t* level) WARN_UNUSED_RETURN;

// A level's manifest: a JSON object mapping each of names to its hash as eight lowercase hex digits.
std::string utilityCryptomatteManifest(const std::set<std::string>& names) WARN_UNUSED_RETURN;

/**
 * @brief What a Cryptomatte layer of the level named levelName, such as CryptoObject, publishes as its
 * aovMetadata: its name, its hash, how its ids are stored and the manifest of names.
 **/
PXR_NS::VtDictionary utilityCryptomatteMetadata(const std::string& levelName,
                                                const std::set<std::string>& names) WARN_UNUSED_RETURN;

/**
 * @brief Ranks the ids a film's samples hit at each bound Cryptomatte level into the level's layers: each pixel
 * keeps the depth ids of the most filter weight, as (id, coverage) pairs, coverage being that weight over that
 * of all its samples, misses included; layer n holds ranks 2n and 2n + 1. A pixel tracks 2 × depth ids, so any id
 * that gathered more than a 2 × depth-th of the pixel's weight is ranked whatever the order of its samples.
 **/
class UtilityCryptomatte {
public:
    explicit UtilityCryptomatte(std::uint32_t depth);

    // Has buffer show layer of level, and sizes the level's table to the largest of its buffers.
    void bind(std::size_t level,
              UtilityRenderBuffer* buffer,
              unsigned int layer);
    bool bound() const WARN_UNUSED_RETURN;

    // MT-safe for tiles that do not overlap.
    void gather(const WavefrontTile& tile);

    // Writes every pixel's ranks into the bound buffers, ready for their publishPass().
    void resolve();

    // Forgets every sample gathered.
    void reset();

    // The ranks of the pixel at (x, y) of level, heaviest first, as (id, coverage) pairs; for tests.
    std::vector<std::pair<std::uint32_t, float>> ranks(std::size_t level,
                                                       unsigned int x,
                                                       unsigned int y) const WARN_UNUSED_RETURN;

private:
    struct Level {
        std::vector<std::pair<UtilityRenderBuffer*, unsigned int>> layers;
        unsigned int width = 0;
        unsigned int height = 0;
        // Per pixel, slotCount() slots of kKernelCryptomatteSlotWords words, as Kernels/Cryptomatte.slang keeps them.
        std::vector<std::uint32_t> slotTable;
        // Per pixel, the weight of all its samples.
        std::vector<float> totals;
    };

    std::uint32_t slotCount() const;

    const std::uint32_t _depth;
    std::array<Level, kUtilityCryptomatteLevels> _levels;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityCryptomatte_h
