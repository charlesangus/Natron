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

#ifndef Engine_Nodes_Scene_StormLightUnitsFilter_h
#define Engine_Nodes_Scene_StormLightUnitsFilter_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <map>
#include <string>

#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/sceneIndex.h>

NATRON_NAMESPACE_ENTER

/**
 * @brief Gives Storm's sphere and cylinder lights the level and shaping UsdLux defines.
 *
 * Storm lights a normalized sphere as a point source of the light's intensity, which is four times
 * the radiance UsdLux gives it (intensity over the sphere's surface area). It takes a cylinder's
 * area as length × radius, half its broadside profile, and ignores the area of a normalized one,
 * which UsdLux spreads over the cylinder's side. It confines and focuses rect and disk lights only.
 *
 * While its engine's natron:matchLightLevels setting is on, the filter serves the intensity of a
 * normalized sphere light at a quarter, of a cylinder light at twice, or at 1/π while normalized, at
 * every time sample. It serves a sphere light with a cone angle of at most 90, or a focus over 0
 * and no cone angle, as a disk light of the same radius, whose level Storm computes alike and whose
 * cone and focus it applies. It dirties the intensity when normalize or radius change and re-adds a sphere light when
 * its cone angle or focus change, so an edit reaches Storm without a new engine. Other lights and
 * prims pass through untouched.
 **/
namespace StormLightUnitsFilter {
// Puts the filter on every Storm render index made from now on. Once per process; MT-safe.
void registerForStorm();

PXR_NS::HdSceneIndexBaseRefPtr New(const PXR_NS::HdSceneIndexBaseRefPtr& input,
                                   bool matchLightLevels = true);

const PXR_NS::TfToken& matchLightLevelsKey();

// The value of matchLightLevelsKey() in settings: true when it is missing or not a bool.
bool matchLightLevels(const std::map<std::string, PXR_NS::VtValue>& settings);

/**
 * @brief The filter of a Storm engine built on this thread while one lives starts with
 * matchLightLevels; one built with none starts on. bind() then ties that filter to the engine, for
 * setMatchLightLevels().
 **/
class EngineScope {
public:
    explicit EngineScope(bool matchLightLevels);
    ~EngineScope();
    EngineScope(const EngineScope&) = delete;
    EngineScope& operator=(const EngineScope&) = delete;

    bool getMatchLightLevels() const;

    void setFilter(const PXR_NS::HdSceneIndexBaseRefPtr& filter);

    void bind(const void* engine);

private:
    EngineScope* _previous;
    bool _matchLightLevels;
    PXR_NS::HdSceneIndexBaseRefPtr _filter;
};

/**
 * @brief Turns the correction of engine's filter on or off, dirtying the intensity of every sphere
 * and cylinder light and re-adding every shaped sphere light when that changes it. No-op for an
 * engine without one. Between renders, on the engine's thread.
 **/
void setMatchLightLevels(const void* engine,
                         bool matchLightLevels);
} // namespace StormLightUnitsFilter

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_StormLightUnitsFilter_h
