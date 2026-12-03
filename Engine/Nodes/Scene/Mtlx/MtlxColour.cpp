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

#include "MtlxColour.h"

#include <exception>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

NATRON_NAMESPACE_ENTER

namespace {

struct LegacyNames {
    const char* materialX;
    const char* candidates[4];
};

// Only reached by configs that do not alias the MaterialX names, such as the ACES 1.x ones.
const LegacyNames kLegacyNames[] = {
    { "srgb_texture", { "sRGB - Texture", "Utility - sRGB - Texture", "sRGB", nullptr } },
    { "lin_rec709", { "Linear Rec.709 (sRGB)", "Utility - Linear - Rec.709", "Utility - Linear - sRGB", nullptr } },
    { "acescg", { "ACEScg", "ACES - ACEScg", "lin_ap1", nullptr } },
    { "lin_ap1", { "ACEScg", "ACES - ACEScg", nullptr, nullptr } },
    { "g22_rec709", { "Gamma 2.2 Encoded Rec.709", "Utility - Gamma 2.2 - Rec.709 - Texture", nullptr, nullptr } },
    { "g22_ap1", { "Gamma 2.2 Encoded AP1", "Utility - Gamma 2.2 - AP1 - Texture", nullptr, nullptr } },
    { "lin_displayp3", { "Linear P3-D65", "Utility - Linear - P3-D65", nullptr, nullptr } },
    { "srgb_displayp3", { "sRGB Encoded P3-D65", "Utility - sRGB - P3-D65 - Texture", nullptr, nullptr } },
};

} // namespace

MtlxColour::MtlxColour(OCIO_NAMESPACE::ConstConfigRcPtr config, const std::string& workingSpace)
    : _config(std::move(config))
    , _workingSpace(workingSpace)
{
    if (!_config) {
        _error = "no OCIO config";
        _cacheKey = "no OCIO config";
        return;
    }
    try {
        _cacheKey = std::string(_config->getCacheID()) + '\n' + workingSpace;
    } catch (const std::exception& e) {
        _error = std::string("OCIO config: ") + e.what();
        _cacheKey = "invalid OCIO config";
        return;
    }
    const std::string name = resolve(workingSpace);
    if (name.empty()) {
        _error = "the OCIO config has no working colour space '" + workingSpace + "'";
        return;
    }
    _workingSpace = name;
}

std::shared_ptr<const MtlxColour>
MtlxColour::shared(const OCIO_NAMESPACE::ConstConfigRcPtr& config,
                   const std::string& workingSpace)
{
    struct Cached {
        // Held, the config cannot be freed and its address taken by another one.
        OCIO_NAMESPACE::ConstConfigRcPtr config;
        std::string workingSpace;
        std::shared_ptr<const MtlxColour> colour;
    };
    constexpr std::size_t kKept = 4;
    static std::mutex mutex;
    static std::vector<Cached> cached;
    std::lock_guard<std::mutex> lock(mutex);
    for (const Cached& entry : cached) {
        if ((entry.config == config) && (entry.workingSpace == workingSpace)) {
            return entry.colour;
        }
    }
    if (cached.size() >= kKept) {
        cached.erase(cached.begin());
    }
    cached.push_back(Cached { config, workingSpace, std::make_shared<const MtlxColour>(config, workingSpace) });

    return cached.back().colour;
}

std::string
MtlxColour::resolve(const std::string& materialXName, std::string* error) const
{
    if (!_config || materialXName.empty()) {
        return std::string();
    }
    try {
        OCIO_NAMESPACE::ConstColorSpaceRcPtr space = _config->getColorSpace(materialXName.c_str());
        if (space) {
            return space->getName();
        }
        for (const LegacyNames& entry : kLegacyNames) {
            if (materialXName != entry.materialX) {
                continue;
            }
            for (const char* candidate : entry.candidates) {
                if (!candidate) {
                    break;
                }
                space = _config->getColorSpace(candidate);
                if (space) {
                    return space->getName();
                }
            }
        }
    } catch (const std::exception& e) {
        if (error) {
            *error = e.what();
        }
    }
    return std::string();
}

bool
MtlxColour::toWorking(const std::string& materialXName, float* rgb, std::string* error) const
{
    if (!valid()) {
        *error = _error;
        return false;
    }
    if (materialXName.empty()) {
        return true;
    }
    std::string cause;
    const std::string source = resolve(materialXName, &cause);
    if (source.empty()) {
        *error = "colour space '" + materialXName + (cause.empty() ? std::string("' is not in the OCIO config") : "' cannot be looked up in the OCIO config: " + cause);
        return false;
    }
    if (source == _workingSpace) {
        return true;
    }
    OCIO_NAMESPACE::ConstCPUProcessorRcPtr cpu;
    try {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            auto it = _processors.find(source);
            if (it == _processors.end()) {
                it = _processors.emplace(source, _config->getProcessor(source.c_str(), _workingSpace.c_str())->getDefaultCPUProcessor()).first;
            }
            cpu = it->second;
        }
        cpu->applyRGB(rgb);
    } catch (const std::exception& e) {
        *error = "colour space '" + materialXName + "' cannot be converted to '" + _workingSpace + "': " + e.what();
        return false;
    }
    return true;
}

NATRON_NAMESPACE_EXIT
