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

#ifndef Engine_Nodes_Scene_Utility_UtilityMesh_h
#define Engine_Nodes_Scene_Utility_UtilityMesh_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <functional>
#include <memory>
#include <vector>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/vt/array.h>
#include <pxr/imaging/hd/mesh.h>
#include <pxr/imaging/hd/meshTopology.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityDicing.h"
#include "Engine/Nodes/Scene/Utility/UtilityScene.h"
#include "Engine/Nodes/Scene/Utility/UtilitySubdiv.h"

NATRON_NAMESPACE_ENTER

class UtilityRenderParam;
struct UtilityMaterialDesc;
struct UtilityTextureAsset;

// A triangle mesh's shading inputs at one time, its normals and coordinates bound like UtilityScene's colours.
struct UtilityTangentSource {
    PXR_NS::VtVec3fArray points;
    PXR_NS::VtVec3iArray triangles;
    // Empty for faceted shading, the triangles' own normals then standing in.
    PXR_NS::VtVec3fArray normals;
    UtilityScene::ColorBinding normalBinding = UtilityScene::eColorBindingVertex;
    PXR_NS::VtVec2fArray st;
    UtilityScene::ColorBinding stBinding = UtilityScene::eColorBindingVertex;
};

/**
 * @brief Whether count values cover what binding indexes them with on triangles.
 **/
bool utilityValuesFitBinding(UtilityScene::ColorBinding binding, std::size_t count, const PXR_NS::VtVec3iArray& triangles);

/**
 * @brief The MikkTSpace tangent at each corner of source's triangles, three per triangle in triangle order:
 * xyz the unit tangent along +u and w the bitangent sign, the bitangent being w * cross(N, T). A corner
 * MikkTSpace finds no frame for has w 0. Empty without coordinates, when the normals or coordinates do
 * not cover their binding, or when a triangle indexes past the points.
 **/
PXR_NS::VtVec4fArray utilityMikkTangents(const UtilityTangentSource& source);

/**
 * @brief A mesh prim's contribution to the UtilityScene: triangulated with holes and orientation
 * applied, with triangles that cannot be hit removed. While subdivision surfaces are on, a mesh whose
 * scheme is not none syncs only its limit surfaces: the render pass dices them for its camera before
 * each frame, and only then does the scene get the mesh's triangles, its points carried to the limit
 * surface.
 **/
class UtilityMesh : public PXR_NS::HdMesh {
public:
    explicit UtilityMesh(const PXR_NS::SdfPath& id);
    virtual ~UtilityMesh();

    virtual PXR_NS::HdDirtyBits GetInitialDirtyBitsMask() const OVERRIDE;
    virtual void Sync(PXR_NS::HdSceneDelegate* sceneDelegate,
                      PXR_NS::HdRenderParam* renderParam,
                      PXR_NS::HdDirtyBits* dirtyBits,
                      const PXR_NS::TfToken& reprToken) OVERRIDE;
    virtual void Finalize(PXR_NS::HdRenderParam* renderParam) OVERRIDE;
    virtual void UpdateRenderTag(PXR_NS::HdSceneDelegate* delegate,
                                 PXR_NS::HdRenderParam* renderParam) OVERRIDE;

    /**
     * @brief Resolves what the bound material displaces the mesh by, loading its displacement texture, before
     * the rates are measured. A change from what the scene's dicing was displaced by makes dice() evaluate the
     * surfaces and displace them again without dicing them again. False when stopped.
     **/
    bool syncDisplacement(PXR_NS::HdRenderParam* renderParam);
    // Whether a sync changed what dice() makes or what the rates it is given depend on.
    bool dicePending() const;
    // Per cage edge, the segments the mesh is diced into, the finest over its shutter samples and
    // instances; empty when it does not subdivide or when stopped. camera may be null, for Object space.
    std::vector<int> dicingRates(const UtilityDicingCamera* camera,
                                 UtilityDicingSettings settings,
                                 const UtilitySubdivSurfaces::StopCheck& stopped = UtilitySubdivSurfaces::StopCheck()) const;
    std::size_t estimateTriangles(const std::vector<int>& rates) const;
    // Whether dice() at rates would change what the scene holds.
    bool diceChanges(const std::vector<int>& rates) const;
    /**
     * @brief Hands the scene the mesh diced at rates, dicing again only when they or the surfaces changed.
     * False when stopped, leaving the mesh and the scene with the previous dicing whole. Rates the
     * surfaces cannot be diced at leave the cage in the scene, with a warning, until the rates change.
     **/
    bool dice(PXR_NS::HdSceneDelegate* sceneDelegate,
              PXR_NS::HdRenderParam* renderParam,
              const std::vector<int>& rates);

protected:
    virtual PXR_NS::HdDirtyBits _PropagateDirtyBits(PXR_NS::HdDirtyBits bits) const OVERRIDE;
    virtual void _InitRepr(const PXR_NS::TfToken& reprToken,
                           PXR_NS::HdDirtyBits* dirtyBits) OVERRIDE;

private:
    // Scene changes held back until the work making them can no longer be stopped.
    typedef std::vector<std::function<void(UtilityScene*)>> SceneEdits;

    bool pullPoints(PXR_NS::HdSceneDelegate* sceneDelegate,
                    PXR_NS::HdDirtyBits dirtyBits);
    std::shared_ptr<UtilityScene::PointMotion> samplePointMotion(PXR_NS::HdSceneDelegate* sceneDelegate);
    // False when stopped; *changed tells whether the surviving list differs from the last one.
    bool filterTriangles(const UtilitySubdivSurfaces::StopCheck& stopped,
                         bool* changed);
    // Stopped leaves the mesh as it was, for its sync to be run again.
    enum class SubdivSync {
        Unchanged,
        Changed,
        Stopped,
    };

    SubdivSync syncSurfaces(PXR_NS::HdSceneDelegate* sceneDelegate,
                            UtilityRenderParam* param,
                            bool subdivides,
                            bool topologyChanged,
                            const UtilitySubdivSurfaces::StopCheck& stopped);
    // The refined motion of _coarseMotion on tessellation; false when stopped.
    bool evaluateMotion(const UtilitySubdivTessellation& tessellation,
                        const UtilitySubdivSurfaces::StopCheck& stopped,
                        std::shared_ptr<const UtilityScene::PointMotion>* motion) const;
    struct Displacement {
        // Null without a material in the scene at the mesh's binding.
        std::shared_ptr<const UtilityMaterialDesc> material;
        // The displacement texture's asset; null without one, or when it could not be read.
        std::shared_ptr<const UtilityTextureAsset> asset;
        // utilityDisplacementBound() of the material's displacement.
        float bound = 0.f;
    };

    // Whether a and b move the surface alike: both not at all, by one constant, or by one texture ref read
    // through one asset.
    static bool sameDisplacement(const Displacement& a,
                                 const Displacement& b);
    // Moves a tessellation's evaluated points, normals and motion by _displacement; false, leaving them, when
    // stopped.
    bool displace(PXR_NS::HdSceneDelegate* sceneDelegate,
                  const UtilitySubdivTessellation& tessellation,
                  const UtilitySubdivSurfaces::StopCheck& stopped,
                  PXR_NS::VtVec3fArray* points,
                  PXR_NS::VtVec3fArray* normals,
                  std::shared_ptr<const UtilityScene::PointMotion>* motion) const;
    const PXR_NS::VtVec3fArray& scenePoints() const;
    // These, like syncMaterial and syncAovPrimvar, add their scene changes to edits, and return false
    // when stopped.
    bool syncColors(PXR_NS::HdSceneDelegate* sceneDelegate,
                    SceneEdits* edits,
                    const UtilitySubdivSurfaces::StopCheck& stopped);
    bool syncNormals(PXR_NS::HdSceneDelegate* sceneDelegate,
                     SceneEdits* edits,
                     const UtilitySubdivSurfaces::StopCheck& stopped);
    void syncInstances(PXR_NS::HdSceneDelegate* sceneDelegate,
                       UtilityScene* scene);
    // The primvar the bound material reads its texture coordinates from.
    PXR_NS::TfToken stPrimvarName(PXR_NS::HdSceneDelegate* sceneDelegate) const;
    // The primvar a uvUnwrap render lays this prim out by, empty when it bakes another prim or none.
    PXR_NS::TfToken unwrapPrimvarName(PXR_NS::HdSceneDelegate* sceneDelegate) const;
    struct Coordinates {
        bool found = false;
        UtilityScene::ColorBinding binding = UtilityScene::eColorBindingConstant;
        PXR_NS::VtVec2fArray values;
    };
    // A primvar's coordinates, bound like the colours; false when stopped.
    bool pullCoordinates(PXR_NS::HdSceneDelegate* sceneDelegate,
                         const PXR_NS::TfToken& name,
                         const UtilitySubdivSurfaces::StopCheck& stopped,
                         Coordinates* out) const;
    // The texture coordinates of that primvar, and of the unwrap's.
    bool syncMaterial(PXR_NS::HdSceneDelegate* sceneDelegate,
                      SceneEdits* edits,
                      const UtilitySubdivSurfaces::StopCheck& stopped);
    // The values of the named primvar for the primvars:<name> AOV, none when the prim lacks it; false when stopped.
    // A scalar fills the first of the AOV's three channels and a vector of two to four its first three, the rest zero.
    bool syncAovPrimvar(PXR_NS::HdSceneDelegate* sceneDelegate,
                        SceneEdits* edits,
                        const PXR_NS::TfToken& name,
                        const UtilitySubdivSurfaces::StopCheck& stopped);

    UtilityScene::GeometryId _geometry = 0;
    PXR_NS::GfMatrix4d _transform = PXR_NS::GfMatrix4d(1.);
    PXR_NS::HdMeshTopology _topology;
    PXR_NS::VtVec3fArray _points;
    bool _pointsComputed = false;
    // The cage's points within the shutter, which a refinement carries to its own.
    std::shared_ptr<const UtilityScene::PointMotion> _coarseMotion;
    // Whether the points and topology are the shutter's middle rather than the frame's.
    bool _midShutter = false;
    // Whether the scene holds what the last sync made of the prim, so a sync pulling the same content can leave it be.
    bool _contentSynced = false;
    std::shared_ptr<const UtilityScene::TransformMotion> _transformMotion;
    // Everything the triangulation gave, then what is left for the scene and where each came from.
    PXR_NS::VtVec3iArray _allTriangles;
    PXR_NS::VtIntArray _allParams;
    PXR_NS::VtVec3iArray _triangles;
    std::vector<int> _kept;
    // Whether subdivision surfaces were asked for when the surfaces were last synced.
    bool _subdivides = false;
    // The limit surfaces the render pass dices, null for a mesh rendered as its cage.
    UtilitySubdivSurfacesPtr _surfaces;
    // The mesh's own scale on the Dicing Rate.
    float _dicingMultiplier = 1.f;
    // DicePending bits.
    unsigned _dicePending = 0;
    // The dicing in use, null for the cage, the rates it was made at and what it made of _points.
    UtilitySubdivTessellationPtr _subdiv;
    std::vector<int> _edgeRates;
    // Whether the surfaces could not be diced at _edgeRates, the cage standing in for them.
    bool _cageFallback = false;
    std::shared_ptr<const UtilityScene::PointMotion> _refinedMotion;
    // Each instance's transform at the frame, which Pixel space dicing measures through.
    std::vector<PXR_NS::GfMatrix4d> _instanceTransforms;
    PXR_NS::TfTokenVector _faceVaryingNames;
    std::vector<PXR_NS::VtIntArray> _faceVaryingIndices;
    // The primvars _surfaces carry a channel for: _faceVaryingNames, or none when they were built without them.
    PXR_NS::TfTokenVector _channelNames;
    // The primvar the render's primvars:<name> AOV shows, as the render param named it when the prim last synced.
    PXR_NS::TfToken _aovPrimvar;
    // The limit surface's points, displaced when the material displaces them.
    PXR_NS::VtVec3fArray _refinedPoints;
    // The normals of _refinedPoints: the limit normals, or those of the displaced surface; empty without a
    // smooth refinement.
    PXR_NS::VtVec3fArray _normals;
    // What the bound material displaces the mesh by, as syncDisplacement() last found it, and what the dicing
    // the scene holds was displaced by.
    Displacement _displacement;
    Displacement _displaced;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityMesh_h
