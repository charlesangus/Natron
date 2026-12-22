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

#ifndef Engine_Nodes_Scene_Utility_UtilityPrimvars_h
#define Engine_Nodes_Scene_Utility_UtilityPrimvars_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <memory>
#include <vector>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/usd/sdf/path.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityScene.h"

NATRON_NAMESPACE_ENTER

// A primvar value, one or an array, as floats; false for another type.
bool utilityConvertFloats(const PXR_NS::VtValue& value,
                          PXR_NS::VtFloatArray* out);
bool utilityConvertVec2fs(const PXR_NS::VtValue& value,
                          PXR_NS::VtVec2fArray* out);
bool utilityConvertVec3fs(const PXR_NS::VtValue& value,
                          PXR_NS::VtVec3fArray* out);
// A primvar for the primvars:<name> AOV: a scalar fills the first of the three floats and a vector of two to
// four its first three, the rest zero.
bool utilityConvertAovPrimvar(const PXR_NS::VtValue& value,
                              PXR_NS::VtVec3fArray* out);

// Whether the prim has a primvar of that name at any interpolation.
bool utilityHasPrimvar(PXR_NS::HdSceneDelegate* sceneDelegate,
                       const PXR_NS::SdfPath& id,
                       const PXR_NS::TfToken& name);

inline PXR_NS::GfVec4f
utilityStraightRGBA(const PXR_NS::GfVec3f& color,
                    float opacity)
{
    return PXR_NS::GfVec4f(color[0], color[1], color[2], opacity);
}

// The prim's data source in the terminal scene index, which can be asked about times other than the frame.
PXR_NS::HdContainerDataSourceHandle utilityPrimSource(PXR_NS::HdSceneDelegate* sceneDelegate,
                                                      const PXR_NS::SdfPath& id);

// The prim's asset at the CryptoAsset level: its innermost ancestor that is a USD model, or its top-level
// ancestor in a scene without models.
PXR_NS::SdfPath utilityAssetPath(PXR_NS::HdSceneDelegate* sceneDelegate,
                                 const PXR_NS::SdfPath& id);

bool utilitySamePointMotion(const std::shared_ptr<const UtilityScene::PointMotion>& a,
                            const std::shared_ptr<const UtilityScene::PointMotion>& b);
bool utilitySameTransformMotion(const std::shared_ptr<const UtilityScene::TransformMotion>& a,
                                const std::shared_ptr<const UtilityScene::TransformMotion>& b);

// The prim's light- and shadow-link categories and those of its outermost instancer, which has some when it is
// a point instancer. An instancer inside a prototype has a path no link can name, which "everything except the
// outer instance" matches, so its categories would light what the link excludes.
PXR_NS::TfTokenVector utilityPrimCategories(PXR_NS::HdSceneDelegate* sceneDelegate,
                                            const PXR_NS::SdfPath& id,
                                            const PXR_NS::SdfPath& instancerId);

/**
 * @brief Gives the scene the geometry's placements: the prim's transform alone, or under each of its
 * instancer's instances, with their categories, and their motion within the transform shutter when they
 * move. *held is the motion the last call gave the scene, kept so an unchanged one is not given again.
 * Returns the placements given.
 **/
std::vector<PXR_NS::GfMatrix4d> utilitySyncInstances(PXR_NS::HdSceneDelegate* sceneDelegate,
                                                     const PXR_NS::SdfPath& id,
                                                     const PXR_NS::SdfPath& instancerId,
                                                     const PXR_NS::GfMatrix4d& transform,
                                                     UtilityScene* scene,
                                                     UtilityScene::GeometryId geometry,
                                                     std::shared_ptr<const UtilityScene::TransformMotion>* held);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityPrimvars_h
