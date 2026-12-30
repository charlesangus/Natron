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

#ifndef Engine_Nodes_Scene_StormVolumeDefaultMaterial_h
#define Engine_Nodes_Scene_StormVolumeDefaultMaterial_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/usd/sdf/path.h>

NATRON_NAMESPACE_ENTER

/**
 * @brief Gives Storm's volumes that no material is bound to a light grey smoke look.
 *
 * Storm draws an unbound volume with its fallback volume shader, which has no emission and a low
 * albedo, so it is close to black and all but invisible on the viewer's dark background. This
 * filter binds each such volume to one of three Natron materials that the filter itself holds, all
 * natronVolume.glslfx, the shader USDVolumeMaterial gives Storm, with a 0.8 grey colour and
 * density 1 but for the third, lit as any other Storm volume material is. getMaterialPath() has no emission.
 * getEmissionMaterialPath() also glows, strength 1, coloured through USDVolumeMaterial's default
 * fire ramp by the field it emits from; a volume is bound to it when chooseEmissionField() finds
 * one. The field readers read the field bindings getFieldAlias() and getEmissionFieldAlias(),
 * which the filter adds to each such volume aimed at the fields chosen, so the materials serve
 * every volume whatever its fields are named. The materials and the bindings exist only in
 * Storm's render index: the stage, USDWrite and the other renderers never see them. A volume none
 * of whose fields chooseField() takes but with a field chooseEmissionField() finds, a fire of
 * flames alone, is bound to getFireOnlyMaterialPath(), the emission material at density 0, so it
 * glows without a smoke. A volume with neither keeps Storm's fallback; so does one whose only
 * fields are level sets.
 **/
namespace StormVolumeDefaultMaterial {
struct Field {
    // The name the volume binds the field under, the <name> of its field:<name> relationship.
    PXR_NS::TfToken name;
    // The field's fieldDataType, empty where it is not authored.
    PXR_NS::TfToken dataType;
    // Whether the grid the field reads is a level set (SDF) by its class in the OpenVDB file;
    // false when the file cannot be read. Hydra's volume field schema carries no class.
    bool isLevelSet = false;
};

/**
 * Returns the name of the field the default material reads, never a level set, whose values are
 * signed distances rather than densities: the field named density when there is one, else the
 * first scalar floating-point field (half, float or double), else the first field with no data
 * type authored, empty if none of these. A field named like one chooseEmissionField() takes is
 * passed over unless takeEmissionNames. First is in the order USD lists a prim's properties,
 * dictionary order of the names, which is the order a volume's field relationships come in; the
 * order the grids have in their files is not known to Hydra.
 **/
PXR_NS::TfToken chooseField(const std::vector<Field>& fields,
                            bool takeEmissionNames = false);

/**
 * Returns the name of the field the emission material glows by, empty for none: the first field,
 * by priority of name, named emission, flame, flames or fire, ignoring case, that is
 * neither densityField, the field chooseField() picked, nor a level set, and whose data type is a
 * scalar floating-point one or not authored. Among fields of one name, the first in fields.
 **/
PXR_NS::TfToken chooseEmissionField(const std::vector<Field>& fields,
                                    const PXR_NS::TfToken& densityField);

const PXR_NS::SdfPath& getMaterialPath();

const PXR_NS::SdfPath& getEmissionMaterialPath();

const PXR_NS::SdfPath& getFireOnlyMaterialPath();

const PXR_NS::TfToken& getFieldAlias();

const PXR_NS::TfToken& getEmissionFieldAlias();

// Puts the filter on every Storm render index made from now on. Once per process; MT-safe.
void registerForStorm();

// The input itself when the installation lacks natronVolume.glslfx.
PXR_NS::HdSceneIndexBaseRefPtr New(const PXR_NS::HdSceneIndexBaseRefPtr& input);
} // namespace StormVolumeDefaultMaterial

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_StormVolumeDefaultMaterial_h
