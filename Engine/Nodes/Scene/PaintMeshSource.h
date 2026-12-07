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

#ifndef Engine_Nodes_Scene_PaintMeshSource_h
#define Engine_Nodes_Scene_PaintMeshSource_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneRaster.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ScenePayload.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The meshes a texture is painted on, as data, whatever scene they come from: the targets
 * that take paint, each read with the texture coordinate primvar stName(), and the occluders that
 * hide paint from a camera. A target is named by a path, its identity, which need not be a prim.
 *
 * Each mesh is read once per source and kept. A source that reads a composed stage must be read on
 * the thread that opened it, which holds the stage's lease; what it has read is plain data any
 * thread may use.
 **/
class PaintMeshSource {
public:
    virtual ~PaintMeshSource();

    PaintMeshSource(const PaintMeshSource&) = delete;
    PaintMeshSource& operator=(const PaintMeshSource&) = delete;

    /**
     * @brief The meshes of input at time, as a texture paint node reads them: the targets are the
     * meshes pattern matches that carry the primvar stName, and fps maps time onto the scene's.
     * True with *source null when there is no input or its scene is empty. With stName empty
     * nothing is matched and targets() is empty; the pattern is then only read by viewMeshes().
     * False, with *error set, when the input cannot be evaluated or composed or the pattern is
     * invalid. An input of geometry is read by GeoPaintMeshSource, pattern being its primitive
     * group, with the scene of cameraInput, when there is one, as its camera scene; its errors.
     **/
    static bool open(const EffectInstancePtr& input,
                     double time,
                     ViewIdx view,
                     const std::string& pattern,
                     const PXR_NS::TfToken& stName,
                     double fps,
                     std::shared_ptr<const PaintMeshSource>* source,
                     std::string* error,
                     const EffectInstancePtr& cameraInput = EffectInstancePtr()) WARN_UNUSED_RETURN;

    const std::vector<PXR_NS::SdfPath>& targets() const;
    const PXR_NS::TfToken& stName() const;
    // The time of the source's scene the meshes are read at.
    PXR_NS::UsdTimeCode time() const;
    // Of the scene, the targets, stName() and time(): equal hashes read the same meshes.
    std::uint64_t hash() const;

    // Target i, read with stName(). False, with *error naming the mesh, when it cannot be read.
    bool triangulate(std::size_t i,
                     std::shared_ptr<const SceneRaster::TriangulatedMesh>* mesh,
                     std::string* error) const WARN_UNUSED_RETURN;

    /**
     * @brief Prepares *layout over target i as UVLayout::prepare() would over the target's prim,
     * args' primPath, stName and time being the source's: the size and tile are checked before
     * the mesh is read.
     **/
    bool prepareLayout(std::size_t i,
                       const SceneRaster::BakeArgs& args,
                       SceneRaster::UVLayout* layout,
                       std::string* error) const WARN_UNUSED_RETURN;

    /**
     * @brief Every mesh of the scene a camera sees, the targets among them under their own paths,
     * with no st: what hides paint from a camera.
     **/
    bool occluders(std::shared_ptr<const std::vector<SceneRaster::TriangulatedMesh>>* meshes,
                   std::string* error) const WARN_UNUSED_RETURN;

    /**
     * @brief What a session view draws: every mesh the camera sees at or under what the pattern
     * selects, with stName()'s st where it can be read; empty when the pattern selects nothing.
     * False, with *error set, when the pattern is invalid.
     **/
    bool viewMeshes(std::shared_ptr<const std::vector<SceneRaster::TriangulatedMesh>>* meshes,
                    std::string* error) const WARN_UNUSED_RETURN;

    // Inserts into *tiles every UDIM tile a target covers (SceneRaster::udimTiles); triangulate()'s errors.
    bool coveredTiles(std::set<int>* tiles,
                      std::string* error) const WARN_UNUSED_RETURN;

    // The colour a target shows before it is painted on.
    PXR_NS::GfVec3f constantBase(std::size_t i) const WARN_UNUSED_RETURN;

    // The colour the mesh at path, a target or a view mesh, shows before it is painted on.
    virtual PXR_NS::GfVec3f constantBaseOf(const PXR_NS::SdfPath& path) const WARN_UNUSED_RETURN = 0;

    /**
     * @brief The frustum SceneRaster::renderCamera() would draw args through on this source's
     * scene: args.frustum or the explicit camera as it is, or a camera of the scene by path. Its
     * errors.
     **/
    virtual bool resolveCamera(const SceneRaster::CameraArgs& args,
                               PXR_NS::GfFrustum* frustum,
                               std::string* error) const WARN_UNUSED_RETURN
        = 0;

    // The stage the source's cameras are found on; null when it has none.
    virtual PXR_NS::UsdStageRefPtr cameraStage() const WARN_UNUSED_RETURN;

    // Renders the textures the scene's materials generate live, for a bake at frame time.
    virtual void prepareLiveTextures(double time) const;

    // The same scene at the same time with targets, read with stName, in place of this source's.
    virtual std::shared_ptr<const PaintMeshSource> withTargets(const std::vector<PXR_NS::SdfPath>& targets,
                                                               const PXR_NS::TfToken& stName) const WARN_UNUSED_RETURN
        = 0;

protected:
    PaintMeshSource(const std::vector<PXR_NS::SdfPath>& targets,
                    const PXR_NS::TfToken& stName,
                    PXR_NS::UsdTimeCode time,
                    std::uint64_t sceneHash);

    virtual bool readTarget(std::size_t i,
                            SceneRaster::TriangulatedMesh* mesh,
                            std::string* error) const WARN_UNUSED_RETURN
        = 0;
    virtual bool readOccluders(std::vector<SceneRaster::TriangulatedMesh>* meshes,
                               std::string* error) const WARN_UNUSED_RETURN
        = 0;
    virtual bool readViewMeshes(std::vector<SceneRaster::TriangulatedMesh>* meshes,
                                std::string* error) const WARN_UNUSED_RETURN
        = 0;

    std::uint64_t sceneHash() const;

private:
    struct Imp;
    std::unique_ptr<Imp> _imp;
};

/**
 * @brief A composed stage's meshes: the targets are UsdGeomMeshes by prim path, the occluders
 * every drawn mesh (SceneRaster::drawnMeshes), and the constant base each mesh's
 * USDTexturePaintCache::meshBaseColor.
 **/
class UsdPaintMeshSource : public PaintMeshSource {
public:
    // What keeps an opened stage alive and composed for as long as the sources over it.
    struct Scene {
        ScenePayload payload;
        SceneQueryPool::Lease lease;
    };

    /**
     * @brief The meshes of stage at time: targets as given, and pattern selecting what
     * viewMeshes() draws. scene, when given, holds the stage; sceneHash names it in hash().
     **/
    UsdPaintMeshSource(const PXR_NS::UsdStageRefPtr& stage,
                       PXR_NS::UsdTimeCode time,
                       const std::vector<PXR_NS::SdfPath>& targets,
                       const PXR_NS::TfToken& stName,
                       const std::string& pattern = std::string(),
                       std::uint64_t sceneHash = 0,
                       const std::shared_ptr<Scene>& scene = std::shared_ptr<Scene>());

    /**
     * @brief The meshes of stage pattern matches with the primvar stName as the targets
     * (USDTexturePaintCache::matchedMeshes), or none when stName is empty. Its errors.
     **/
    static bool create(const PXR_NS::UsdStageRefPtr& stage,
                       PXR_NS::UsdTimeCode time,
                       const std::string& pattern,
                       const PXR_NS::TfToken& stName,
                       std::uint64_t sceneHash,
                       const std::shared_ptr<Scene>& scene,
                       std::shared_ptr<const PaintMeshSource>* source,
                       std::string* error) WARN_UNUSED_RETURN;

    virtual ~UsdPaintMeshSource();

    const PXR_NS::UsdStageRefPtr& stage() const;

    virtual PXR_NS::GfVec3f constantBaseOf(const PXR_NS::SdfPath& path) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool resolveCamera(const SceneRaster::CameraArgs& args,
                               PXR_NS::GfFrustum* frustum,
                               std::string* error) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual PXR_NS::UsdStageRefPtr cameraStage() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void prepareLiveTextures(double time) const OVERRIDE FINAL;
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
    // Declared first so that the stage is let go of before its lease.
    std::shared_ptr<Scene> _scene;
    PXR_NS::UsdStageRefPtr _stage;
    std::string _pattern;
    // What the pattern selected, when create() selected it already.
    std::shared_ptr<const std::vector<PXR_NS::SdfPath>> _selected;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_PaintMeshSource_h
