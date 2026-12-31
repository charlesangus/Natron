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

#include "SceneSchemas.h"

#include <filesystem>
#include <mutex>
#include <system_error>

#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

namespace {
const char* const kLensPluginName = "natronLens";
}

namespace SceneSchemas {
bool
registerSchemaPlugin(const std::string& directory,
                     const std::string& pluginName,
                     std::string* errorMessage)
{
    const std::filesystem::path plugInfo = std::filesystem::path(directory) / "plugInfo.json";
    std::error_code ec;
    std::string error;

    if (directory.empty() || !std::filesystem::is_regular_file(plugInfo, ec)) {
        error = "Lens distortion is unavailable: " + plugInfo.string() + " is missing from this installation";
    } else {
        PXR_NS::PlugRegistry::GetInstance().RegisterPlugins(directory);
        if (!PXR_NS::PlugRegistry::GetInstance().GetPluginWithName(pluginName)) {
            error = "Lens distortion is unavailable: OpenUSD did not register " + plugInfo.string();
        }
    }
    if (!error.empty() && errorMessage) {
        *errorMessage = error;
    }

    return error.empty();
}

bool
registerLensSchema(std::string* errorMessage)
{
    static std::once_flag once;
    static std::string error;

    std::call_once(once, []() {
        std::error_code ec;
        const std::filesystem::path exe = std::filesystem::read_symlink("/proc/self/exe", ec);
        const std::filesystem::path dir = ec ? std::filesystem::path() : (exe.parent_path() / ".." / "Resources" / "usd" / kLensPluginName).lexically_normal();
        registerSchemaPlugin(dir.string(), kLensPluginName, &error);
    });
    if (!error.empty() && errorMessage) {
        *errorMessage = error;
    }

    return error.empty();
}
} // namespace SceneSchemas

NATRON_NAMESPACE_EXIT
