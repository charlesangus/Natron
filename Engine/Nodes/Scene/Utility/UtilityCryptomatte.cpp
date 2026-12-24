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

#include "UtilityCryptomatte.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <pxr/base/vt/value.h>

#include "Engine/Nodes/Keyer/CryptomatteSupport.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/Utility/UtilityKernels.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderBuffer.h"
#include "Engine/Nodes/Scene/Utility/Wavefront.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
const UtilityAov kLevelAovs[kUtilityCryptomatteLevels] = { UtilityAov::CryptoObject, UtilityAov::CryptoMaterial, UtilityAov::CryptoAsset };

void
appendJsonString(const std::string& text,
                 std::string* json)
{
    json->push_back('"');
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            json->push_back('\\');
            json->push_back(c);
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char escaped[8];

            std::snprintf(escaped, sizeof(escaped), "\\u%04x", static_cast<unsigned int>(static_cast<unsigned char>(c)));
            json->append(escaped);
        } else {
            json->push_back(c);
        }
    }
    json->push_back('"');
}

float
slotWeight(std::uint32_t bits)
{
    float weight;

    std::memcpy(&weight, &bits, sizeof(weight));

    return weight;
}
} // anon namespace

std::uint32_t
utilityCryptomatteHash(const std::string& name)
{
    return CryptomatteSupport::hashName(name);
}

bool
utilityCryptomatteLevel(UtilityAov aov,
                        std::size_t* level)
{
    for (std::size_t i = 0; i < kUtilityCryptomatteLevels; ++i) {
        if (kLevelAovs[i] == aov) {
            *level = i;

            return true;
        }
    }

    return false;
}

std::string
utilityCryptomatteManifest(const std::set<std::string>& names)
{
    std::string json = "{";

    for (const std::string& name : names) {
        if (json.size() > 1) {
            json.push_back(',');
        }
        appendJsonString(name, &json);
        json.push_back(':');
        appendJsonString(CryptomatteSupport::formatHash(utilityCryptomatteHash(name)), &json);
    }
    json.push_back('}');

    return json;
}

VtDictionary
utilityCryptomatteMetadata(const std::string& levelName,
                           const std::set<std::string>& names)
{
    VtDictionary metadata;

    metadata["name"] = VtValue(levelName);
    metadata["hash"] = VtValue(std::string("MurmurHash3_32"));
    metadata["conversion"] = VtValue(std::string("uint32_to_float32"));
    metadata["manifest"] = VtValue(utilityCryptomatteManifest(names));

    return metadata;
}

UtilityCryptomatte::UtilityCryptomatte(std::uint32_t depth)
    : _depth(std::max<std::uint32_t>(1, depth))
{
}

std::uint32_t
UtilityCryptomatte::slotCount() const
{
    return 2 * _depth;
}

void
UtilityCryptomatte::bind(std::size_t level,
                         UtilityRenderBuffer* buffer,
                         unsigned int layer)
{
    Level& at = _levels[level];

    at.layers.emplace_back(buffer, layer);
    at.width = std::max(at.width, buffer->GetWidth());
    at.height = std::max(at.height, buffer->GetHeight());

    const std::size_t pixels = static_cast<std::size_t>(at.width) * at.height;

    at.slotTable.assign(pixels * slotCount() * kKernelCryptomatteSlotWords, 0u);
    at.totals.assign(pixels, 0.f);
}

bool
UtilityCryptomatte::bound() const
{
    for (const Level& level : _levels) {
        if (!level.layers.empty()) {
            return true;
        }
    }

    return false;
}

void
UtilityCryptomatte::gather(const WavefrontTile& tile)
{
    const std::size_t count = static_cast<std::size_t>(std::max(0, tile.rect.width)) * static_cast<std::size_t>(std::max(0, tile.rect.height));

    if (count == 0 || !tile.hitGeometry) {
        return;
    }

    std::vector<float> ones;
    const float* weights = tile.weight;

    if (!weights) {
        ones.assign(count, 1.f);
        weights = ones.data();
    }
    for (std::size_t level = 0; level < kUtilityCryptomatteLevels; ++level) {
        Level& at = _levels[level];
        const std::uint32_t* ids = static_cast<const std::uint32_t*>(tile.plane(kLevelAovs[level]));

        if (!ids || at.totals.empty()) {
            continue;
        }

        KernelCryptomatteParams params {};

        params.count = static_cast<std::uint32_t>(count);
        params.tileX = static_cast<std::uint32_t>(tile.rect.x);
        params.tileY = static_cast<std::uint32_t>(tile.rect.y);
        params.tileWidth = static_cast<std::uint32_t>(tile.rect.width);
        params.filmWidth = at.width;
        params.filmHeight = at.height;
        params.slotCount = slotCount();
        runCryptomatteKernel(params, tile.hitGeometry, weights, ids, at.slotTable.data(), at.totals.data());
    }
}

std::vector<std::pair<std::uint32_t, float>>
UtilityCryptomatte::ranks(std::size_t level,
                          unsigned int x,
                          unsigned int y) const
{
    const Level& at = _levels[level];
    std::vector<std::pair<std::uint32_t, float>> ranked;

    if (x >= at.width || y >= at.height) {
        return ranked;
    }

    const std::size_t pixel = static_cast<std::size_t>(y) * at.width + x;
    const std::uint32_t* held = at.slotTable.data() + pixel * slotCount() * kKernelCryptomatteSlotWords;
    const float total = at.totals[pixel];

    for (std::uint32_t slot = 0; slot < slotCount(); ++slot) {
        const std::uint32_t* words = held + slot * kKernelCryptomatteSlotWords;

        if (words[0] != 0) {
            ranked.emplace_back(words[0], std::max(0.f, slotWeight(words[1]) - slotWeight(words[2])));
        }
    }
    std::sort(ranked.begin(), ranked.end(), [](const std::pair<std::uint32_t, float>& a, const std::pair<std::uint32_t, float>& b) {
        return (a.second != b.second) ? (a.second > b.second) : (a.first < b.first);
    });
    if (ranked.size() > _depth) {
        ranked.resize(_depth);
    }
    for (std::pair<std::uint32_t, float>& rank : ranked) {
        rank.second = (total > 0.f) ? rank.second / total : 0.f;
    }

    return ranked;
}

void
UtilityCryptomatte::resolve()
{
    for (std::size_t level = 0; level < kUtilityCryptomatteLevels; ++level) {
        const Level& at = _levels[level];

        if (at.layers.empty()) {
            continue;
        }
        for (const std::pair<UtilityRenderBuffer*, unsigned int>& layer : at.layers) {
            layer.first->ensureHost();
        }
        for (unsigned int y = 0; y < at.height; ++y) {
            for (unsigned int x = 0; x < at.width; ++x) {
                const std::vector<std::pair<std::uint32_t, float>> ranked = ranks(level, x, y);

                for (const std::pair<UtilityRenderBuffer*, unsigned int>& layer : at.layers) {
                    float pixel[4] = { 0.f, 0.f, 0.f, 0.f };

                    for (std::size_t pair = 0; pair < 2; ++pair) {
                        const std::size_t rank = 2 * static_cast<std::size_t>(layer.second) + pair;

                        if (rank < ranked.size()) {
                            pixel[2 * pair] = CryptomatteSupport::hashToFloat(ranked[rank].first);
                            pixel[2 * pair + 1] = ranked[rank].second;
                        }
                    }
                    layer.first->setPixel(x, y, pixel, 4);
                }
            }
        }
    }
}

void
UtilityCryptomatte::reset()
{
    for (Level& level : _levels) {
        std::fill(level.slotTable.begin(), level.slotTable.end(), 0u);
        std::fill(level.totals.begin(), level.totals.end(), 0.f);
    }
}

NATRON_NAMESPACE_EXIT
