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

#ifndef Engine_Nodes_Scene_GeoPaintMeshSource_h
#define Engine_Nodes_Scene_GeoPaintMeshSource_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Scene/PaintMeshSource.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A GeoDetail's polygons as paint meshes, read as GeoToUSD would write them and the scene
 * reader would read them back: one target per mesh prim GeoUsdConvert makes (its partitions by
 * `path` or `name`), named by that prim's path and in the stage's traversal order, each with only
 * the polygons the primitive group selects. Triangles, their order and face indices, points,
 * normals and st equal SceneRaster::triangulateMesh() on the converted prim. P is world space.
 *
 * st is the `uv` attribute's first two components, of the class GeoUsdConvert would export as
 * primvars:st: detail, else primitive, else point, else vertex. Occluders are every polygon of
 * the detail; polylines, points and packed primitives draw nothing. Named cameras are looked up
 * on the camera scene, which is composed when the source is created and held while it lives, so
 * the source is used and released on the thread that created it.
 **/
class GeoPaintMeshSource : public PaintMeshSource {
public:
    struct Data;

    /**
     * @brief The polygons of detail that group selects (read as primitives by geoSelectGroupAs(),
     * point, vertex and edge terms converted; blank selects every primitive), at frame of a project running
     * at fps. With stName empty there are no targets and no `uv` is needed; group then only
     * chooses what viewMeshes() draws. False, with *error set, when the pattern is malformed,
     * a selected primitive is not a polygon, the selected polygons have no usable `uv` (only when
     * stName is set), or the camera scene cannot be composed. *source is null for a null detail.
     **/
    static bool create(const GeoDetailConstPtr& detail,
                       const std::string& group,
                       const ScenePayload& cameraScene,
                       double frame,
                       double fps,
                       const PXR_NS::TfToken& stName,
                       std::shared_ptr<const GeoPaintMeshSource>* source,
                       std::string* error) WARN_UNUSED_RETURN;

    GeoPaintMeshSource(const std::shared_ptr<const Data>& data,
                       const std::vector<PXR_NS::SdfPath>& targets,
                       const PXR_NS::TfToken& stName,
                       PXR_NS::UsdTimeCode time);

    virtual ~GeoPaintMeshSource();

    const GeoDetailConstPtr& detail() const;

    // Whether the detail has a numeric `Cd` of three components, which cornerBase() reads.
    bool hasCd() const WARN_UNUSED_RETURN;

    /**
     * @brief `Cd` on triangle of target i at the point whose corner weights are weights[0..2]:
     * point and vertex `Cd` interpolated by the weights, primitive and detail `Cd` constant.
     * (0, 0, 0) without `Cd` or when the target cannot be read.
     **/
    PXR_NS::GfVec3f cornerBase(std::size_t i,
                               std::size_t triangle,
                               const float* weights) const WARN_UNUSED_RETURN;

    virtual PXR_NS::GfVec3f constantBaseOf(const PXR_NS::SdfPath& path) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool resolveCamera(const SceneRaster::CameraArgs& args,
                               PXR_NS::GfFrustum* frustum,
                               std::string* error) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual PXR_NS::UsdStageRefPtr cameraStage() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::shared_ptr<const PaintMeshSource> withTargets(const std::vector<PXR_NS::SdfPath>& targets,
                                                               const PXR_NS::TfToken& stName) const OVERRIDE FINAL WARN_UNUSED_RETURN;

protected:
    virtual bool readTarget(std::size_t i,
                            SceneRaster::TriangulatedMesh* mesh,
                            std::string* error) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool readOccluders(std::vector<SceneRaster::TriangulatedMesh>* meshes,
                               std::string* error) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool readViewMeshes(std::vector<SceneRaster::TriangulatedMesh>* meshes,
                                std::string* error) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    std::shared_ptr<const Data> _data;
    mutable std::mutex _cornersMutex;
    // Per target, per triangle of its mesh, the vertex offsets of the triangle's corners.
    mutable std::vector<std::shared_ptr<const std::vector<std::array<GeoOffset, 3>>>> _corners;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_GeoPaintMeshSource_h
