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

#ifndef Engine_Nodes_Scene_MaterialBakeMaps_h
#define Engine_Nodes_Scene_MaterialBakeMaps_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Nodes/Scene/MaterialBake.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The surface maps MaterialBake computes from the meshes themselves: ambient occlusion
 * traced on the CPU, and normal maps that carry a material's normal input into a shading frame.
 **/
namespace MaterialBakeMaps {
// The meshes ambient occlusion rays can be blocked by, ready to trace.
class OcclusionScene {
public:
    OcclusionScene();
    ~OcclusionScene();

    /**
     * @brief Takes in every mesh stage draws at time, and each of meshes it does not; with the Self
     * scope only meshes. False with
     * *error set when a mesh cannot be read or traced, and with *error empty once cancelled returns
     * true.
     **/
    bool build(const PXR_NS::UsdStageRefPtr& stage,
               const std::vector<PXR_NS::SdfPath>& meshes,
               PXR_NS::UsdTimeCode time,
               MaterialBake::OcclusionScopeEnum scope,
               const std::function<bool()>& cancelled,
               std::string* error) WARN_UNUSED_RETURN;

    struct Implementation;
    const Implementation& implementation() const
    {
        return *_imp;
    }

private:
    std::unique_ptr<Implementation> _imp;
};

struct MeshMapsArgs {
    PXR_NS::UsdStageRefPtr stage;
    PXR_NS::SdfPath mesh;
    PXR_NS::TfToken stName = PXR_NS::TfToken("st");
    PXR_NS::UsdTimeCode time = PXR_NS::UsdTimeCode::Default();
    int udimTile = 1001;
    int size = 0;
    // Null bakes no ambient occlusion.
    const OcclusionScene* occlusion = nullptr;
    int occlusionSamples = 64;
    double occlusionDistance = 10.;
    MaterialBake::OcclusionScopeEnum occlusionScope = MaterialBake::eOcclusionScopeScene;
    MaterialBake::NormalSpaceEnum normalSpace = MaterialBake::eNormalSpaceTangent;
    // Checked per row; true stops the bake.
    std::function<bool()> cancelled;
};

/**
 * @brief For each texel of the tile args.mesh's UV layout covers: writes its ambient occlusion into
 * *occlusion when args.occlusion is set, and turns the normal input's vector in *normal, when not
 * null, into its map in args.normalSpace; both hold args.size * args.size RGBA texels. Sets
 * (*covered)[t] to 1 for each texel t it writes. False with *error set on failure, and with *error
 * empty once args.cancelled returns true.
 **/
bool bakeMeshMaps(const MeshMapsArgs& args,
                  std::vector<float>* occlusion,
                  std::vector<float>* normal,
                  std::vector<std::uint8_t>* covered,
                  std::string* error) WARN_UNUSED_RETURN;
} // namespace MaterialBakeMaps

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_MaterialBakeMaps_h
