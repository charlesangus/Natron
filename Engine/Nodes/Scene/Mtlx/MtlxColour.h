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

#ifndef Engine_Nodes_Scene_Mtlx_MtlxColour_h
#define Engine_Nodes_Scene_Mtlx_MtlxColour_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <map>
#include <memory>
#include <mutex>
#include <string>

#include <OpenColorIO/OpenColorIO.h>

NATRON_NAMESPACE_ENTER

/**
 * @brief Converts MaterialX colour values into a working space of one OCIO config. The config and the
 * working space are constructor inputs, never read from a global, so each render instance builds its
 * own and a cache of translations keys on cacheKey(). Safe to call from several threads.
 *
 * A MaterialX colour-space name is resolved against the config as: the name itself or one of its
 * aliases (the built-in configs alias srgb_texture, lin_rec709, acescg, g22_rec709, lin_displayp3 and
 * the other MaterialX names), else the first of a short list of names older ACES configs use for it.
 **/
class MtlxColour {
public:
    MtlxColour(OCIO_NAMESPACE::ConstConfigRcPtr config, const std::string& workingSpace);

    /**
     * @brief An instance for config and workingSpace, the same one as the last call's when both are
     * the same, so its converters are made once rather than for every render. A null
     * config gives an invalid instance, which converts nothing and fails every tagged colour with error() == "no OCIO config".
     * MT-safe.
     **/
    static std::shared_ptr<const MtlxColour> shared(const OCIO_NAMESPACE::ConstConfigRcPtr& config,
                                                    const std::string& workingSpace);

    /**
     * @brief False when the config is null or does not know the working space; error() says why and
     * every conversion then fails.
     **/
    bool valid() const
    {
        return _error.empty();
    }

    const std::string& error() const
    {
        return _error;
    }

    /**
     * @brief The config's own name for the working space.
     **/
    const std::string& workingSpace() const
    {
        return _workingSpace;
    }

    /**
     * @brief Identifies the config and the working space: two instances with equal keys convert alike.
     **/
    const std::string& cacheKey() const
    {
        return _cacheKey;
    }

    /**
     * @brief The config's name for a MaterialX colour space, or an empty string when the config has none.
     * When OCIO throws, the text goes to *error if given.
     **/
    std::string resolve(const std::string& materialXName, std::string* error = nullptr) const;

    /**
     * @brief Converts rgb, three floats, from the named MaterialX colour space into the working space.
     * An empty name is already the working space and leaves rgb alone. Returns false, with an error
     * naming the space, and leaves rgb untouched when the config cannot resolve the name.
     **/
    bool toWorking(const std::string& materialXName, float* rgb, std::string* error) const;

private:
    OCIO_NAMESPACE::ConstConfigRcPtr _config;
    std::string _workingSpace;
    std::string _cacheKey;
    std::string _error;
    mutable std::mutex _mutex;
    mutable std::map<std::string, OCIO_NAMESPACE::ConstCPUProcessorRcPtr> _processors;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Mtlx_MtlxColour_h
