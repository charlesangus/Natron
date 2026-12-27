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

#ifndef Engine_Nodes_Scene_SceneLightAuthoring_h
#define Engine_Nodes_Scene_SceneLightAuthoring_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/SceneLightKnobs.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;

namespace SceneLightAuthoring {
// The knob's value at a frame, as the type of the attribute it is authored to.
std::function<float(double)> floatAt(const KnobDoublePtr& knob);
std::function<bool(double)> boolAt(const KnobBoolPtr& knob);
std::function<PXR_NS::GfVec3f(double)> colorAt(const KnobColorPtr& knob);

/**
 * @brief SceneNodeAuthoring::resolveRelationshipTargets() with each path that is on stage but fails
 * accepts skipped. *skippedCount and *firstSkipped report what was left out.
 **/
bool resolveRelTargets(const PXR_NS::UsdStageRefPtr& stage,
                       const std::string& expression,
                       const std::function<bool(const PXR_NS::UsdPrim&)>& accepts,
                       std::vector<PXR_NS::SdfPath>* targets,
                       std::size_t* skippedCount,
                       std::string* firstSkipped,
                       bool* matchedOnStage,
                       std::string* errorMessage);

// The Light Group knob's value without its line breaks; empty for no group.
std::string getLightGroup(const SceneLightKnobs& knobs);

/**
 * @brief The light filters the Filters expression names on stage, a plain path as given. *warning
 * names what Filters matched that is no light filter, or that it matched none; it is cleared
 * otherwise. inputsHoldFilters: whether the node adds light filters of its own after these, so that
 * matching none does not leave the light without any. Returns false with *errorMessage set when the
 * expression does not parse.
 **/
bool resolveLightFilters(const SceneLightKnobs& knobs,
                         const PXR_NS::UsdStageRefPtr& stage,
                         bool inputsHoldFilters,
                         std::vector<PXR_NS::SdfPath>* filters,
                         std::string* warning,
                         std::string* errorMessage);

/**
 * @brief authorLightInputs() with the light filters already resolved, as filters.
 **/
bool authorLightInputs(const SceneLightKnobs& knobs,
                       const PXR_NS::UsdPrim& prim,
                       const SceneLayerEdit& edit,
                       const std::vector<PXR_NS::SdfPath>& filters,
                       bool shapeable,
                       std::string* errorMessage);

/**
 * @brief Authors knobs onto prim, which already has or will be given the LightAPI: the light
 * group, the LightAPI inputs, the light filters, ShapingAPI when shapeable and Enable Shaping is
 * on, and ShadowAPI with each shadow input whose toggle is on. The Filters expression is matched
 * against filterStage; extraFilters, such as those grafted from a node's Filter inputs, follow its
 * matches, each listed once. *warning names what Filters matched that is no light filter, or that
 * it matched none; it is cleared otherwise. Returns false with *errorMessage set when an input
 * cannot be authored or Filters does not parse.
 **/
bool authorLightInputs(const SceneLightKnobs& knobs,
                       const PXR_NS::UsdPrim& prim,
                       const SceneLayerEdit& edit,
                       const PXR_NS::UsdStageRefPtr& filterStage,
                       const std::vector<std::string>& extraFilters,
                       bool shapeable,
                       std::string* warning,
                       std::string* errorMessage);

/**
 * @brief The warning for an IES profile that does not resolve here, empty when shaping is off,
 * not shapeable, names no profile or resolves. Meant to be checked on every evaluation, as the
 * file can appear or vanish while the authored layer stays the same.
 **/
std::string describeUnresolvedIES(const SceneLightKnobs& knobs,
                                  bool shapeable);
} // namespace SceneLightAuthoring

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneLightAuthoring_h
