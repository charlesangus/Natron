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

#ifndef Engine_Nodes_Scene_DelegateSupport_h
#define Engine_Nodes_Scene_DelegateSupport_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include <pxr/base/vt/dictionary.h>

#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

namespace VolumeFields {
struct Grid;
}

struct MtlxMaterialReport;

/**
 * @brief What of a stage a render delegate cannot render. Hydra drops a prim of a type its
 * delegate does not make, and a delegate renders a material it cannot build with its fallback,
 * both without a word; these name them for the node's warning.
 **/
namespace DelegateSupport {
struct Support {
    // The delegate's sprim, rprim and bprim types; empty when it could not be made, which checks
    // nothing.
    PXR_NS::TfTokenVector primTypes;
    // The material render contexts the delegate asks for; the universal one is always taken.
    PXR_NS::TfTokenVector materialRenderContexts;
    PXR_NS::TfToken materialBindingPurpose;
    // Types a scene index registered for the delegate makes meshes of before it sees them.
    PXR_NS::TfTokenVector tessellated;
    // Whether the delegate builds a node of a shader id; every id when unset.
    std::function<bool(const PXR_NS::TfToken&)> takesShader;
    // The delegate's aovNames render stat; empty when it publishes none.
    std::vector<std::string> publishedAovs;
};

// The types, contexts and binding purpose of a delegate of rendererId made with no settings, for
// a delegate that starts no render on being made.
Support probe(const std::string& rendererId) WARN_UNUSED_RETURN;

// The AOV names of an aovNames render stat, held as tokens or strings; empty when stats has none.
std::vector<std::string> publishedAovs(const PXR_NS::VtDictionary& stats) WARN_UNUSED_RETURN;

/**
 * @brief The AOV names a render through rendererId can ask for: its delegate's aovNames stat when
 * it publishes one, else the names Natron knows it renders. Empty for a delegate that publishes
 * none and that Natron knows nothing of, which is never made for this. Safe from any thread.
 **/
std::vector<std::string> availableAovs(const std::string& rendererId) WARN_UNUSED_RETURN;

// Has availableAovs(rendererId) give aovs; an empty list gives the delegate's own back.
void setAvailableAovsForTests(const std::string& rendererId,
                              const std::vector<std::string>& aovs);

/**
 * @brief The node's warning about what rendererName cannot render of stage, one line per kind:
 * per Hydra prim type it does not make, per shader id it does not build, and for materials with
 * neither a surface nor a volume in its render contexts, each line naming the kind and its prims.
 * Empty when it renders everything.
 **/
std::string warningText(const PXR_NS::UsdStageRefPtr& stage,
                        const Support& support,
                        const std::string& rendererName) WARN_UNUSED_RETURN;

// What a delegate takes of a volume's fields beyond OpenVDB files.
struct VolumeLimits {
    // All of a volume's fields must come from one file.
    bool singleFile = false;
    // The field names it renders; every name when empty.
    PXR_NS::TfTokenVector fieldNames;

    static VolumeLimits moonRay() WARN_UNUSED_RETURN;
};

/**
 * @brief The stage's UsdVolVolume prims, found once per stage edit so a change of time alone does
 * not walk the stage again. No walk at all when no layer the stage composes authors a prim of a
 * Volume type. A volume in an instancing prototype is found once, by the path of its first
 * instance's proxy. Partial once cancel is set, for the caller to drop.
 **/
std::vector<PXR_NS::SdfPath> volumePrims(const PXR_NS::UsdStageRefPtr& stage,
                                         const std::atomic<bool>* cancel = nullptr) WARN_UNUSED_RETURN;

/**
 * @brief What of volumes' fields at time a delegate with limits cannot render, a line per problem,
 * naming each volume and field: field prims or files missing, unreadable files, grids not in their
 * file and fields outside limits. Each distinct file is read once, and only its grids' metadata.
 * Partial once cancel is set, for the caller to drop.
 **/
std::string volumeWarningText(const PXR_NS::UsdStageRefPtr& stage,
                              const std::vector<PXR_NS::SdfPath>& volumes,
                              PXR_NS::UsdTimeCode time,
                              const VolumeLimits& limits,
                              const std::string& rendererName,
                              const std::atomic<bool>* cancel = nullptr) WARN_UNUSED_RETURN;

/**
 * @brief The bytes of the dense texture Storm loads grid into before it downsamples it: one texel
 * per voxel of the box around the active voxels, of the grid's own value type. 0 for a value type
 * Storm does not load, which it leaves unrendered rather than downsampled, and when the file
 * records no bounds.
 **/
double stormTextureBytes(const VolumeFields::Grid& grid) WARN_UNUSED_RETURN;

/**
 * @brief The line telling the artist which of volumes' fields a delegate that downsamples its
 * field textures shows at a lower resolution: those whose dense size, estimated from their grids'
 * metadata, is over limitMegabytes or the field prim's own textureMemory. Empty when none is.
 * Partial once cancel is set, for the caller to drop.
 **/
std::string downsampleText(const PXR_NS::UsdStageRefPtr& stage,
                           const std::vector<PXR_NS::SdfPath>& volumes,
                           PXR_NS::UsdTimeCode time,
                           double limitMegabytes,
                           const std::string& rendererName,
                           const std::atomic<bool>* cancel = nullptr) WARN_UNUSED_RETURN;

// Whether line is one volumeWarningText() writes, of any renderer.
bool isVolumeWarningLine(const std::string& line) WARN_UNUSED_RETURN;

/**
 * @brief The node's warning about the MaterialX nodes rendererName cannot translate, which make
 * their materials render its fallback: one line per nodedef, or per reason where no nodedef is to
 * blame, naming the materials. Empty when every material translates.
 **/
std::string mtlxWarningText(const std::vector<MtlxMaterialReport>& reports,
                            const std::string& rendererName) WARN_UNUSED_RETURN;

/**
 * @brief The node's information about the MaterialX inputs rendererName only approximates: one
 * line per nodedef input, naming the materials. Empty when none is.
 **/
std::string mtlxInfoText(const std::vector<MtlxMaterialReport>& reports,
                         const std::string& rendererName) WARN_UNUSED_RETURN;
} // namespace DelegateSupport

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_DelegateSupport_h
