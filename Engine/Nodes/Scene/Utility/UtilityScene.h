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

#ifndef Engine_Nodes_Scene_Utility_UtilityScene_h
#define Engine_Nodes_Scene_Utility_UtilityScene_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range3d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/usd/sdf/path.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityCryptomatte.h"

NATRON_NAMESPACE_ENTER

struct UtilityMaterialDesc;
struct UtilityLightDesc;
class UtilityTexturePool;
class UtilityVolumeGridPool;
class UtilityVolumeShadowCache;

/**
 * @brief What the utility renderer draws, in plain arrays: one geometry record per mesh and one
 * instance per placement of it, and likewise the volumes with the fields they read. Hydra's prims fill
 * it in as they sync and a render reads a snapshot, rebuilding its own acceleration structures from the
 * version numbers. MT-safe.
 **/
class UtilityScene {
public:
    typedef std::uint64_t GeometryId;

    // Which element Geometry::colors holds one value for.
    enum ColorBinding {
        eColorBindingConstant,
        eColorBindingTriangle,
        eColorBindingVertex,
        eColorBindingCorner, // three per triangle, in triangle order
    };

    // What a geometry's points make: the corners of its triangles, or points drawn on their own, each
    // with its radius.
    enum GeometryKind {
        eGeometryTriangles,
        eGeometryPoints,
    };

    // A prim's motion within the shutter: its values at times relative to the frame, increasing,
    // at least two of them.
    struct PointMotion {
        std::vector<double> times;
        std::vector<PXR_NS::VtVec3fArray> points; // one per time, each as many as the geometry's points
        // Empty, or one per time, each as many as the geometry's normals; they move with the points.
        std::vector<PXR_NS::VtVec3fArray> normals;
        // Empty, or one per time, each as many as the geometry's radii.
        std::vector<PXR_NS::VtFloatArray> radii;
    };

    struct TransformMotion {
        std::vector<double> times;
        std::vector<std::vector<PXR_NS::GfMatrix4d>> transforms; // one per time, each one per instance
    };

    /**
     * @brief A transform as M = T * R * U on column vectors: an upper-triangular stretch U, then a rotation
     * R, then a translation T. Blending two moves translation and stretch linearly and rotation along the
     * shortest arc, which keeps a spinning object's size; Embree and the kernels blend the same parts.
     **/
    struct Decomposition {
        PXR_NS::GfVec3d translation = PXR_NS::GfVec3d(0.);
        // A unit quaternion as (r, i, j, k).
        PXR_NS::GfVec4d rotation = PXR_NS::GfVec4d(1., 0., 0., 0.);
        // U's upper triangle by rows: U00, U01, U02, U11, U12, U22.
        double stretch[6] = { 1., 0., 0., 1., 0., 1. };
    };
    struct Geometry {
        PXR_NS::SdfPath path;
        int primId = -1;
        GeometryKind kind = eGeometryTriangles;
        PXR_NS::VtVec3fArray points;
        PXR_NS::VtVec3iArray triangles;
        // A points geometry's radii, one for all of them or one per point by radiusBinding. A point whose
        // radius is not positive and finite is not traced.
        PXR_NS::VtFloatArray radii;
        ColorBinding radiusBinding = eColorBindingConstant;
        // The shading normals, bound like the colours; none for faceted shading.
        PXR_NS::VtVec3fArray normals;
        ColorBinding normalBinding = eColorBindingVertex;
        // Straight RGBA: displayColor with displayOpacity in alpha.
        PXR_NS::VtVec4fArray colors;
        ColorBinding colorBinding = eColorBindingConstant;
        // Whether the prim has each primvar; colors holds a stand-in for one it lacks, and a material's
        // primvar reader reads its own fallback there instead.
        bool hasDisplayColor = false;
        bool hasDisplayOpacity = false;
        // Empty when no material is bound.
        PXR_NS::SdfPath materialId;
        // The model root the prim belongs to, its asset at the CryptoAsset level.
        PXR_NS::SdfPath assetPath;
        // utilityCryptomatteHash() of path, materialId and assetPath, 0 for an empty one.
        std::uint32_t cryptoObject = 0;
        std::uint32_t cryptoMaterial = 0;
        std::uint32_t cryptoAsset = 0;
        // The bound material's texture coordinates, bound like the colours; hasSt is false when the
        // mesh has none of that name.
        PXR_NS::VtVec2fArray st;
        ColorBinding stBinding = eColorBindingConstant;
        bool hasSt = false;
        // The coordinates a UV unwrap lays the prim out by, bound like the colours; only the prim the
        // unwrap names pulls them, and hasUnwrapSt is false when it has none of that name.
        PXR_NS::VtVec2fArray unwrapSt;
        ColorBinding unwrapStBinding = eColorBindingConstant;
        bool hasUnwrapSt = false;
        // The values of the primvar a primvars:<name> AOV shows, bound like the colours; hasAovPrimvar is false,
        // and the AOV zero, when the prim has none of that name or no such AOV is bound.
        PXR_NS::VtVec3fArray aovPrimvar;
        ColorBinding aovPrimvarBinding = eColorBindingConstant;
        bool hasAovPrimvar = false;
        // The light- and shadow-link categories the prim belongs to, and those of its instancer.
        PXR_NS::TfTokenVector categories;
        // Each counts the changes to that part, so a render can tell a refit from a rebuild.
        std::uint64_t topologyVersion = 0;
        std::uint64_t pointsVersion = 0;
        std::uint64_t colorVersion = 0;
        std::uint64_t stVersion = 0;
        std::uint64_t normalsVersion = 0;
        std::uint64_t aovPrimvarVersion = 0;
        // Null for a geometry that does not deform within the shutter; points are at the frame.
        std::shared_ptr<const PointMotion> pointMotion;
        // In a snapshot at the shutter, for a deforming geometry, its points at each of the snapshot's
        // timeSteps, and its vertex normals at each when it has them; empty otherwise.
        std::vector<PXR_NS::VtVec3fArray> pointSteps;
        std::vector<PXR_NS::VtVec3fArray> normalSteps;
        // Likewise its radii at each time step, for a points geometry whose radii change within the shutter.
        std::vector<PXR_NS::VtFloatArray> radiusSteps;
    };

    struct Instance {
        GeometryId geometry = 0;
        int instanceIndex = 0;
        PXR_NS::GfMatrix4d transform = PXR_NS::GfMatrix4d(1.);
        // The link categories of this placement alone; the geometry's own apply to every placement.
        PXR_NS::TfTokenVector categories;
        // Null for an instance that does not move within the shutter; instanceIndex indexes its
        // transforms, and transform is at the frame.
        std::shared_ptr<const TransformMotion> motion;
        // In a snapshot at the shutter, for a moving instance, its transform at each of the snapshot's
        // timeSteps, each rotation on the near side of the one before; empty otherwise.
        std::vector<Decomposition> transformSteps;
    };

    typedef std::uint64_t VolumeId;

    // A field prim a volume reads a grid from, as its Hydra field Bprim was last synced.
    struct Field {
        PXR_NS::SdfPath path;
        // The field's prim type, openvdbAsset or field3dAsset.
        PXR_NS::TfToken primType;
        // The file at the synced time, resolved, or as authored when it does not resolve.
        std::string filePath;
        PXR_NS::TfToken fieldName;
        int fieldIndex = 0;
        PXR_NS::TfToken fieldDataType;
        // Counts the changes to the field, so a render can tell when to read its grid again.
        std::uint64_t version = 0;
    };

    // One field:<name> binding of a volume.
    struct VolumeField {
        PXR_NS::TfToken name;
        PXR_NS::SdfPath fieldId;
        PXR_NS::TfToken fieldPrimType;

        bool operator==(const VolumeField& other) const
        {
            return name == other.name && fieldId == other.fieldId && fieldPrimType == other.fieldPrimType;
        }
    };

    // A fog box's haze, from the FogBoxPrimvars.h primvars; present is false for any other volume.
    struct VolumeFog {
        bool present = false;
        float density = 1.f;
        float noiseAmplitude = 0.f;
        float noiseFrequency = 1.f;
        int noiseOctaves = 1;
        PXR_NS::GfVec3f noiseOffset = PXR_NS::GfVec3f(0.f);
        // In world units; 0 is the placed box's diagonal over USDFogBox::kAutoStepDivisions.
        float stepSize = 0.f;

        bool operator==(const VolumeFog& other) const
        {
            return present == other.present && density == other.density && noiseAmplitude == other.noiseAmplitude
                && noiseFrequency == other.noiseFrequency && noiseOctaves == other.noiseOctaves
                && noiseOffset == other.noiseOffset && stepSize == other.stepSize;
        }

        bool operator!=(const VolumeFog& other) const
        {
            return !(*this == other);
        }
    };

    // A volume prim. One with no fields is still drawn, as the box its extent bounds.
    struct Volume {
        PXR_NS::SdfPath path;
        int primId = -1;
        // By name, as Hydra lists the bindings.
        std::vector<VolumeField> fields;
        // In the prim's own space; empty when the prim has none.
        PXR_NS::GfRange3d extent;
        // Empty when no material is bound.
        PXR_NS::SdfPath materialId;
        PXR_NS::SdfPath assetPath;
        std::uint32_t cryptoObject = 0;
        std::uint32_t cryptoMaterial = 0;
        std::uint32_t cryptoAsset = 0;
        PXR_NS::TfTokenVector categories;
        VolumeFog fog;
        // Counts the changes to the volume's fields, extent, material, categories and fog.
        std::uint64_t version = 0;
        // Counts the changes to its placements.
        std::uint64_t placementVersion = 0;
    };

    struct VolumeInstance {
        VolumeId volume = 0;
        int instanceIndex = 0;
        PXR_NS::GfMatrix4d transform = PXR_NS::GfMatrix4d(1.);
        PXR_NS::TfTokenVector categories;
    };

    struct Stats {
        std::size_t geometryCount = 0;
        std::size_t instanceCount = 0;
        std::size_t triangleCount = 0;
        std::size_t pointCount = 0; // of points geometries alone
        std::size_t volumeCount = 0;
        // Placements of the volumes, as instanceCount for the geometries.
        std::size_t volumeInstanceCount = 0;
        std::size_t topologyBuilds = 0;
        std::size_t pointUpdates = 0;
        std::size_t colorUpdates = 0;
        // The mesh syncs and the material syncs that pulled a network, whether or not anything changed.
        std::size_t primSyncs = 0;
        std::size_t version = 0;
        // What the geometries' syncs could not do as asked, one line each.
        std::vector<std::string> warnings;
        // The geometries whose topology changes within the shutter, so they do not deform there.
        std::vector<PXR_NS::SdfPath> topologyVaryingPaths;
    };

    struct Snapshot {
        std::uint64_t version = 0;
        std::map<GeometryId, Geometry> geometries;
        std::vector<Instance> instances;
        // Every volume, and a placement for each of the included ones, as for geometries.
        std::map<VolumeId, Volume> volumes;
        std::vector<VolumeInstance> volumeInstances;
        std::map<PXR_NS::SdfPath, Field> fields;
        std::map<PXR_NS::SdfPath, std::shared_ptr<const UtilityMaterialDesc>> materials;
        std::map<PXR_NS::SdfPath, std::shared_ptr<const UtilityLightDesc>> lights;
        std::shared_ptr<UtilityTexturePool> textures;
        std::shared_ptr<UtilityVolumeGridPool> volumeGrids;
        std::shared_ptr<UtilityVolumeShadowCache> volumeShadows;
        // A snapshot at the shutter samples what moves at timeSteps times spread evenly from shutterOpen
        // to shutterClose, relative to the frame; one where nothing moves.
        int timeSteps = 1;
        double shutterOpen = 0.;
        double shutterClose = 0.;
    };

    UtilityScene();
    ~UtilityScene();

    GeometryId addGeometry(const PXR_NS::SdfPath& path,
                           int primId);
    void removeGeometry(GeometryId id);
    void setPrimId(GeometryId id,
                   int primId);
    void setTopology(GeometryId id,
                     const PXR_NS::VtVec3fArray& points,
                     const PXR_NS::VtVec3iArray& triangles);
    void setPoints(GeometryId id,
                   const PXR_NS::VtVec3fArray& points);
    // Makes the geometry a points geometry of these points and radii, bound constant or per point.
    void setPointTopology(GeometryId id,
                          const PXR_NS::VtVec3fArray& points,
                          ColorBinding radiusBinding,
                          const PXR_NS::VtFloatArray& radii);
    void setRadii(GeometryId id,
                  ColorBinding binding,
                  const PXR_NS::VtFloatArray& radii);
    void setNormals(GeometryId id,
                    ColorBinding binding,
                    const PXR_NS::VtVec3fArray& normals);
    // Replaces the geometry's warning; empty clears it.
    void setWarning(GeometryId id,
                    const std::string& warning);
    // Replaces the warning about the scene's subdivision surfaces as a whole; empty clears it.
    void setDicingWarning(const std::string& warning);
    void setColors(GeometryId id,
                   ColorBinding binding,
                   const PXR_NS::VtVec4fArray& colors,
                   bool hasDisplayColor = true,
                   bool hasDisplayOpacity = true);
    // One instance per transform, replacing the geometry's previous ones. categories, when not
    // empty, holds each instance's own link categories.
    void setInstances(GeometryId id,
                      const std::vector<PXR_NS::GfMatrix4d>& transforms,
                      const std::vector<PXR_NS::TfTokenVector>& categories = std::vector<PXR_NS::TfTokenVector>());
    void setMaterialId(GeometryId id,
                       const PXR_NS::SdfPath& materialId);
    void setAssetPath(GeometryId id,
                      const PXR_NS::SdfPath& assetPath);
    void setSt(GeometryId id,
               bool hasSt,
               ColorBinding binding,
               const PXR_NS::VtVec2fArray& st);
    void setUnwrapSt(GeometryId id,
                     bool hasSt,
                     ColorBinding binding,
                     const PXR_NS::VtVec2fArray& st);
    void setAovPrimvar(GeometryId id,
                       bool hasPrimvar,
                       ColorBinding binding,
                       const PXR_NS::VtVec3fArray& values);
    void setMaterial(const PXR_NS::SdfPath& path,
                     const std::shared_ptr<const UtilityMaterialDesc>& material);
    void removeMaterial(const PXR_NS::SdfPath& path);
    void setCategories(GeometryId id,
                       const PXR_NS::TfTokenVector& categories);
    void setLight(const PXR_NS::SdfPath& path,
                  const std::shared_ptr<const UtilityLightDesc>& light);
    void removeLight(const PXR_NS::SdfPath& path);
    // The camera that camera-space lights follow, as its view-to-world matrix.
    void setViewToWorld(const PXR_NS::GfMatrix4d& viewToWorld);
    void setRenderTag(GeometryId id,
                      const PXR_NS::TfToken& tag);
    // The render tags whose geometries contribute instances to snapshots and stats, all of them when
    // empty as for Hydra. An excluded geometry stays in snapshots, so showing it again builds nothing.
    void setRenderTags(const PXR_NS::TfTokenVector& tags);

    VolumeId addVolume(const PXR_NS::SdfPath& path,
                       int primId,
                       const PXR_NS::SdfPath& assetPath);
    void removeVolume(VolumeId id);
    void setVolumePrimId(VolumeId id,
                         int primId);
    void setVolumeFields(VolumeId id,
                         const std::vector<VolumeField>& fields);
    void setVolumeExtent(VolumeId id,
                         const PXR_NS::GfRange3d& extent);
    void setVolumeFog(VolumeId id,
                      const VolumeFog& fog);
    // As setInstances().
    void setVolumeInstances(VolumeId id,
                            const std::vector<PXR_NS::GfMatrix4d>& transforms,
                            const std::vector<PXR_NS::TfTokenVector>& categories = std::vector<PXR_NS::TfTokenVector>());
    void setVolumeMaterialId(VolumeId id,
                             const PXR_NS::SdfPath& materialId);
    void setVolumeCategories(VolumeId id,
                             const PXR_NS::TfTokenVector& categories);
    void setVolumeRenderTag(VolumeId id,
                            const PXR_NS::TfToken& tag);
    // Replaces the field at field.path, counting a change only when it differs.
    void setField(const Field& field);
    void removeField(const PXR_NS::SdfPath& path);

    // Counts a mesh or material sync, for stats.
    void countPrimSync();

    // Bumps on any change to the scene.
    std::uint64_t version() const;
    Stats stats() const;
    Snapshot snapshot() const;
    // The textures every snapshot's materials read from.
    const std::shared_ptr<UtilityTexturePool>& textures() const;
    // The grids every snapshot's volumes read.
    const std::shared_ptr<UtilityVolumeGridPool>& volumeGrids() const;
    // The transmittance grids every snapshot's volumes are lit through.
    const std::shared_ptr<UtilityVolumeShadowCache>& volumeShadows() const;
    // The material setMaterial() last gave path, null for none.
    std::shared_ptr<const UtilityMaterialDesc> material(const PXR_NS::SdfPath& path) const;
    /**
     * @brief What the scene draws other than as authored, one line per problem: the unsupported
     * materials bound to visible geometry, textured geometry without texture coordinates, textures
     * that could not be read, IES profiles that could not be parsed, visible volumes' fields that
     * are not OpenVDB, and the volume grids the last frame could not read or fit in its budget.
     **/
    std::vector<std::string> warnings() const;
    // The names of the included geometries at each Cryptomatte level: their paths, materials and assets.
    std::array<std::set<std::string>, kUtilityCryptomatteLevels> cryptomatteNames() const;

    // Null for none. The transform motion has a transform per instance setInstances() gave.
    void setPointMotion(GeometryId id,
                        const std::shared_ptr<const PointMotion>& motion);
    void setTransformMotion(GeometryId id,
                            const std::shared_ptr<const TransformMotion>& motion);
    // Whether the geometry's topology changes within the shutter, for stats to name it.
    void setTopologyVaries(GeometryId id,
                           bool varies);

    // Whether any of the snapshot's instances or geometries moves within the shutter.
    static bool moves(const Snapshot& snapshot);
    // A points geometry's radius of a point at one of its snapshot's time steps; 0 without radii.
    static float radiusAt(const Geometry& geometry,
                          std::size_t step,
                          std::size_t point);
    // Whether a points geometry draws a point as anything but a pixel: not when, at any of its time steps, its
    // centre is not finite or its radius is not finite and above 0.
    static bool pointDrawn(const Geometry& geometry,
                           std::size_t point);
    // Whether any of the snapshot's geometries is a points geometry with points.
    static bool hasPoints(const Snapshot& snapshot);

    /**
     * @brief The snapshot over the shutter from open to close, relative to the frame, in segments spans:
     * each moving instance's transform and each deforming geometry's points and normals at the
     * segments + 1 ends of the spans, sampled from their motion and held at the first or last sample
     * outside it. The tracers and kernels interpolate between those ends at each ray's time. A closed
     * shutter, or one over which nothing moves, gives the snapshot as it stands with one time step.
     * The version, and each deforming geometry's pointsVersion and normalsVersion, follow from the
     * scene's and the shutter's, so that the same shutter over the same scene builds nothing again.
     **/
    static Snapshot atShutter(const Snapshot& snapshot,
                              double open,
                              double close,
                              int segments);
    // As atShutter(), into out, polling stop for each geometry and instance and within large meshes.
    // Returns false when stop ended it, out then partly filled.
    static bool atShutter(const Snapshot& snapshot,
                          double open,
                          double close,
                          int segments,
                          const std::atomic<bool>& stop,
                          Snapshot* out);
    // The span a shutter-relative time in [0, 1] falls in among steps time steps, and how far into it.
    static void stepAt(double time,
                       int steps,
                       int* span,
                       double* fraction);
    static Decomposition decompose(const PXR_NS::GfMatrix4d& transform);
    static PXR_NS::GfMatrix4d compose(const Decomposition& decomposition);
    // Between a and b by u in [0, 1], with b's rotation taken on a's side.
    static Decomposition blend(const Decomposition& a,
                               const Decomposition& b,
                               double u);
    // An instance's transform at a shutter-relative time, from its steps, or its transform without any.
    static PXR_NS::GfMatrix4d transformAt(const Instance& instance,
                                          double time);
    // Between a and b by u in [0, 1], as blend() blends their decompositions.
    static PXR_NS::GfMatrix4d interpolate(const PXR_NS::GfMatrix4d& a,
                                          const PXR_NS::GfMatrix4d& b,
                                          double u);

private:
    struct Record {
        Geometry geometry;
        std::vector<PXR_NS::GfMatrix4d> transforms;
        std::vector<PXR_NS::TfTokenVector> instanceCategories;
        std::shared_ptr<const TransformMotion> transformMotion;
        PXR_NS::TfToken renderTag;
        std::string warning;
        bool topologyVaries = false;
    };

    struct VolumeRecord {
        Volume volume;
        std::vector<PXR_NS::GfMatrix4d> transforms;
        std::vector<PXR_NS::TfTokenVector> instanceCategories;
        PXR_NS::TfToken renderTag;
    };

    bool isIncluded(const Record& record) const;
    bool isIncluded(const PXR_NS::TfToken& renderTag) const;

    mutable std::mutex _mutex;
    std::string _dicingWarning;
    GeometryId _nextId = 1;
    std::map<GeometryId, Record> _records;
    VolumeId _nextVolumeId = 1;
    std::map<VolumeId, VolumeRecord> _volumes;
    std::map<PXR_NS::SdfPath, Field> _fields;
    PXR_NS::TfTokenVector _renderTags;
    std::map<PXR_NS::SdfPath, std::shared_ptr<const UtilityMaterialDesc>> _materials;
    std::map<PXR_NS::SdfPath, std::shared_ptr<const UtilityLightDesc>> _lights;
    std::shared_ptr<UtilityTexturePool> _textures;
    std::shared_ptr<UtilityVolumeGridPool> _volumeGrids;
    std::shared_ptr<UtilityVolumeShadowCache> _volumeShadows;
    PXR_NS::GfMatrix4d _viewToWorld = PXR_NS::GfMatrix4d(1.);
    std::uint64_t _version = 0;
    std::size_t _topologyBuilds = 0;
    std::size_t _pointUpdates = 0;
    std::size_t _colorUpdates = 0;
    std::atomic<std::size_t> _primSyncs { 0 };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityScene_h
