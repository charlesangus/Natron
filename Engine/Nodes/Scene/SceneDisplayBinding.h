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

#ifndef Engine_Nodes_Scene_SceneDisplayBinding_h
#define Engine_Nodes_Scene_SceneDisplayBinding_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/SceneDisplaySource.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"
#include "Global/GlobalDefines.h"

// The root prim the viewer's binding layer defines its materials under, hidden and never authored
// into the graph.
#define kSceneDisplayBindingRootPath "/__NatronViewerPreview"

NATRON_NAMESPACE_ENTER

/**
 * @brief Shows an image node's own output on the meshes of the scene a viewer displays for it
 * (SceneDisplaySource::bindOutput), from a layer private to that viewer.
 *
 * apply() composes the scene on a SceneQueryPool stage with the evaluation's load set, so meshes
 * inside payloads the viewer has not loaded are never matched, nor loaded to match them. It
 * defines a UsdPreviewSurface material at kSceneDisplayBindingRootPath/<source> whose UsdUVTexture
 * nodes read the source's output as natron:// live textures (UDIM sets when the output declares
 * tiles) through a UsdPrimvarReader_float2 of the binding's UV primvar, and binds it, for every
 * purpose and strongerThanDescendants, to each matched mesh and its materialBind GeomSubsets. The
 * meshes' own materials are overridden on purpose: the paint is what the view is for. A binding
 * an ancestor makes strongerThanDescendants still wins, as USD resolves it, and is reported.
 *
 * A binding with a primitive group binds on the scene's native geometry instead: each mesh prim
 * whose polygons the group all selects is bound as a whole, and a mesh prim it selects some
 * polygons of gets a materialBind GeomSubset of those faces, bound the same way. A conversion's
 * partitions say which prim and face each primitive is. The layer then holds the material only,
 * and the bindings go on the payload as a GeoMaterialAssignment, whose overs the delegates that
 * draw the composed stage stack after the geometry layer (SceneOps::withGeometryLayer).
 *
 * The layer is memoized on the scene's stack hash, the load set, the binding and the live
 * sources' versions, a few at once, so re-evaluating an unchanged scene authors nothing. Free of
 * pxr types so a viewer can hold one. MT-safe.
 **/
class SceneDisplayBinding {
public:
    enum ResultEnum {
        // The layer is on top of the scene.
        eResultBound = 0,
        // Nothing to bind: the scene is returned as it is, and the messages say why.
        eResultUnbound,
        eResultAborted,
        // The scene is returned as it is, and the messages hold the error.
        eResultFailed
    };

    SceneDisplayBinding();
    ~SceneDisplayBinding();

    SceneDisplayBinding(const SceneDisplayBinding&) = delete;
    SceneDisplayBinding& operator=(const SceneDisplayBinding&) = delete;

    /**
     * @brief Sets *payload to base with the binding layer of source's output on top, or to base
     * itself when nothing is bound. consumer is the node the live textures' render failures warn
     * on, and time the frame the messages describe. *messages receives what the 3D view's HUD
     * shows: why nothing is bound, the prims an ancestor's binding keeps, and the live textures'
     * own warnings. The pattern's reach is added to context.reach, so a load set change that can
     * match more meshes re-evaluates. aborted is polled between steps; once it returns true apply
     * returns eResultAborted at once. geometryDetail, when set, is the detail the viewer geometry
     * layer of base shows once it is refreshed, which its conversion may not hold yet: a binding
     * with a primitive group is made on it rather than on what the layer holds.
     **/
    ResultEnum apply(const ScenePayload& base,
                     const EffectInstance& source,
                     const EffectInstance& consumer,
                     const OutputBinding& binding,
                     const SceneEvaluationContext& context,
                     double time,
                     const std::function<bool()>& aborted,
                     ScenePayload* payload,
                     std::vector<std::string>* messages,
                     const GeoDetailConstPtr& geometryDetail = GeoDetailConstPtr());

    // How many layers apply() has authored.
    U64 getAuthorCount() const;

    // How many primitive group assignments, with their overs layers, apply() has authored.
    U64 getAssignmentAuthorCount() const;

    // How many geometry details apply() has converted to select a primitive group's targets.
    U64 getGeometryConvertCount() const;

    // The material apply() defines for source.
    static std::string getMaterialPath(const EffectInstance& source);

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneDisplayBinding_h
