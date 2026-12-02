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

#ifndef Engine_Nodes_Geometry_GeoUsdConvert_h
#define Engine_Nodes_Geometry_GeoUsdConvert_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A detail int attribute, nonzero when the detail's points are in world space rather than
 * in the space of the prims they came from: each prim's points are then written relative to
 * that prim's world transform. Not exported.
 **/
inline constexpr const char* kGeoUsdWorldSpaceAttr = "usdWorldSpace";

/**
 * @brief A primitive int attribute, and a point one for points prims, nonzero on geometry read
 * from a USD prim at its `path`: such geometry overrides that prim when the input scene still
 * holds it. Geometry without it only ever defines new prims. Not exported.
 **/
inline constexpr const char* kGeoUsdSourceAttr = "usdSource";

/**
 * @brief A primitive string attribute, a point one for points prims, holding the path of the USD
 * prim the geometry was read from. Unlike the path attributes, which may be rewritten to move the
 * geometry, it keeps naming the source, so that GeoUsdConvertOptions::editInPlace can place a
 * relative path beside it. Not exported.
 **/
inline constexpr const char* kGeoUsdSourcePathAttr = "usdsourcepath";

/**
 * @brief A primitive matrix attribute, a point one for points prims, holding the local-to-world
 * transform of the prim the geometry was read from. It records where the prim was, so it carries
 * no type info and geometry transforms leave it as it is. Not exported.
 **/
inline constexpr const char* kGeoUsdXformAttr = "usdxform";

/**
 * @brief A primitive string attribute, a point one for points prims, naming the material bound
 * to the prim, or to the GeomSubset the primitive belongs to, when it was read. Not exported as a
 * primvar.
 **/
inline constexpr const char* kGeoUsdMaterialPathAttr = "usdmaterialpath";

/**
 * @brief Primitive string attributes (point ones for points prims) naming a file, and a prim in
 * it, that a Material is referenced from beneath the partition and bound, where
 * kGeoUsdMaterialPathAttr is empty. Not exported as primvars.
 **/
inline constexpr const char* kGeoUsdMaterialRefFileAttr = "usdmaterialreffile";
inline constexpr const char* kGeoUsdMaterialRefPrimAttr = "usdmaterialrefprim";

/**
 * @brief A primitive int attribute, a point one for points prims, 0 on geometry read from an
 * inactive prim and 1 on the rest, present once an inactive prim has been read. Not exported
 * as a primvar.
 **/
inline constexpr const char* kGeoUsdActiveAttr = "usdactive";

/**
 * @brief A primitive string attribute, "invisible" on a point instance its instancer hides by
 * id and "inherited" on the rest, present once a hidden instance has been read.
 **/
inline constexpr const char* kGeoUsdVisibilityAttr = "usdvisibility";

/**
 * @brief Primitive attributes (point ones for points) that author prim metadata and properties
 * on the prim the element lands in, and are never exported as primvars. Where the values of one
 * prim differ, the first element with a value wins and the converter warns.
 * kGeoUsdPurposeAttr is default, render, proxy or guide; kGeoUsdKindAttr a model kind;
 * kGeoUsdInheritsAttr and kGeoUsdSpecializesAttr and kGeoUsdApiSchemasAttr space or comma
 * separated lists of prim paths and of applied API schema names. A point with a path and a
 * non-empty kGeoUsdPrimTypeAttr becomes a prim of that type carrying the point's transform.
 * Where packed geometry goes: kGeoUsdInstancerPathAttr, on a packed primitive, names the prim it
 * is written at, and kGeoUsdPrototypesPathAttr the prim holding the prototypes of its instancer.
 **/
inline constexpr const char* kGeoUsdPurposeAttr = "usdpurpose";
inline constexpr const char* kGeoUsdKindAttr = "usdkind";
inline constexpr const char* kGeoUsdInheritsAttr = "usdinherits";
inline constexpr const char* kGeoUsdSpecializesAttr = "usdspecializes";
inline constexpr const char* kGeoUsdPrimTypeAttr = "usdprimtype";
inline constexpr const char* kGeoUsdApiSchemasAttr = "usdapischemas";
inline constexpr const char* kGeoUsdInstancerPathAttr = "usdinstancerpath";
inline constexpr const char* kGeoUsdPrototypesPathAttr = "usdprototypespath";

/** @brief How packed geometry primitives become USD prims. */
enum GeoUsdPackedModeEnum {
    eGeoUsdPackedPointInstancer = 0,
    eGeoUsdPackedNativeInstances,
    eGeoUsdPackedUnpack,
    // One Xform per packed primitive carrying its transform, its contents converted beneath.
    eGeoUsdPackedCreateXforms,
};

/** @brief How meshes, curves and points (everything but packed primitives) are authored. */
enum GeoUsdOtherPrimitivesEnum {
    // A def at each path: a prim the input holds there is redefined by it.
    eGeoUsdOtherDefine = 0,
    // An over carrying the full data, which only shows where a weaker layer defines the prim.
    eGeoUsdOtherOverlay,
    // An over carrying the prim's transform only.
    eGeoUsdOtherOverlayTransforms,
};

/** @brief How the topology properties (face and curve vertex counts, face vertex indices) are authored. */
enum GeoUsdTopologyEnum {
    // Time sampled with the other values.
    eGeoUsdTopologyAnimated = 0,
    // Authored once, as a default, from the first time authored.
    eGeoUsdTopologyStatic,
    // Not authored: the prim keeps whatever topology the input composes.
    eGeoUsdTopologyNone,
};

/** @brief What packed USD primitives become. */
enum GeoUsdPackedUsdEnum {
    eGeoUsdPackedUsdIgnore = 0,
    // An over on the source prim carrying its transform.
    eGeoUsdPackedUsdOverlayTransforms,
    // The over also carries the primitive's point and primitive attributes as constant primvars.
    eGeoUsdPackedUsdOverlayTransformsAndAttributes,
};

/** @brief Which kinds the intermediate prims a conversion defines get. */
enum GeoUsdKindAuthoringEnum {
    eGeoUsdKindNone = 0,
    // The topmost defined intermediate prims are components; the others get no kind.
    eGeoUsdKindOneComponent,
    // Intermediate prims with no intermediate prim below are components, the others groups.
    eGeoUsdKindNestedGroupsAndComponents,
    // As nested groups and components, with the topmost intermediate prims assemblies.
    eGeoUsdKindNestedAssemblyGroupsAndComponents,
};

/** @brief The USD prim one partition of a detail becomes. */
enum GeoUsdPrimKindEnum {
    eGeoUsdPrimMesh = 0,
    eGeoUsdPrimCurves,
    eGeoUsdPrimPoints,
    eGeoUsdPrimInstancer,
    eGeoUsdPrimNativeInstances,
    // An over on a packed USD primitive's source path, carrying its local transform.
    eGeoUsdPrimOverride,
    // An Xform made from one packed primitive, its contents beneath (eGeoUsdPackedCreateXforms).
    eGeoUsdPrimXform,
    // A prim of the type a loose point's kGeoUsdPrimTypeAttr names, carrying the point's transform.
    eGeoUsdPrimTyped,
};

/** @brief What the stage the converted layer will be composed over holds at one prim. */
struct GeoUsdInputPrim {
    PXR_NS::TfToken typeName;
    // Row-vector USD matrices: the prim's local-to-world and parent-to-world transforms.
    PXR_NS::GfMatrix4d world { 1. };
    PXR_NS::GfMatrix4d parentWorld { 1. };
    bool resetsXformStack = false;
    // For an instance or an instance proxy, the instance at or above it that is not itself read
    // through a prototype: the only one an over composes on, so the one an edit has to go to.
    // Empty elsewhere.
    PXR_NS::SdfPath instance;
    // Attribute values at the conversion's time, primvars flattened; "<primvar>:indices" is
    // present when the primvar is indexed. Only captured for prims the detail itself names.
    std::unordered_map<PXR_NS::TfToken, PXR_NS::VtValue, PXR_NS::TfToken::HashFunctor> values;
    // Among the values, the primvars, normals and widths with constant interpolation.
    std::unordered_set<PXR_NS::TfToken, PXR_NS::TfToken::HashFunctor> constants;
    // Only set for the prims named as material targets: whether the prim is a Material, and the
    // Material it resolves to when it has a binding of its own.
    bool isMaterial = false;
    PXR_NS::SdfPath boundMaterial;
    // For the gprims the detail names: the Material bound to the prim, and each materialBind
    // GeomSubset whose faces resolve to a Material, so that per-face bindings read back from this
    // prim are recognised when they are written again.
    struct MaterialSubset {
        PXR_NS::TfToken name;
        PXR_NS::SdfPath material;
        std::vector<int> indices;
    };
    PXR_NS::SdfPath primMaterial;
    std::vector<MaterialSubset> materialSubsets;
    U64 hash = 0;
};

/** @brief The input stage's prims at a detail's paths and their ancestors; absent prims are not listed. */
struct GeoUsdInputScene {
    std::unordered_map<PXR_NS::SdfPath, GeoUsdInputPrim, PXR_NS::SdfPath::Hash> prims;
    // The names of all the children, active or not, of the prims new geometry may be named
    // beneath, so that a suffixed name never lands on a prim the detail does not name.
    std::unordered_map<PXR_NS::SdfPath, std::unordered_set<PXR_NS::TfToken, PXR_NS::TfToken::HashFunctor>, PXR_NS::SdfPath::Hash> children;
    U64 hash = 0;

    const GeoUsdInputPrim* find(const PXR_NS::SdfPath& path) const
    {
        const auto it = prims.find(path);

        return it == prims.end() ? nullptr : &it->second;
    }

    /** @brief Whether the stage holds a prim at @p path, as far as was captured. */
    bool holds(const PXR_NS::SdfPath& path) const
    {
        if (find(path)) {
            return true;
        }
        const auto it = children.find(path.GetParentPath());

        return (it != children.end()) && (it->second.count(path.GetNameToken()) > 0);
    }

    /** @brief Whether the prim at @p path is read through the prototype of an instance above it. */
    bool isInstanceProxy(const PXR_NS::SdfPath& path) const
    {
        const GeoUsdInputPrim* prim = find(path);

        return prim && !prim->instance.IsEmpty() && (prim->instance != path);
    }
};

typedef std::shared_ptr<const GeoUsdInputScene> GeoUsdInputSceneConstPtr;

struct GeoUsdConvertOptions {
    // The path prefix: unpathed primitives and relative path values go under this prim.
    PXR_NS::SdfPath rootPath { "/geo" };
    // The string attributes naming each primitive's prim, in order; the first non-empty one wins.
    std::vector<std::string> pathAttributes { "path", "name" };
    // When set, absolute path values go under rootPath too.
    bool prefixAbsolutePaths = false;
    GeoUsdPackedModeEnum packedMode = eGeoUsdPackedPointInstancer;
    GeoUsdOtherPrimitivesEnum otherPrimitives = eGeoUsdOtherDefine;
    // When set, the intermediate prims a conversion creates are overs, so that its leaf prims
    // only show where the input already holds their ancestors.
    bool defineOnlyLeafPrimitives = false;
    GeoUsdPackedUsdEnum packedUsdPrimitives = eGeoUsdPackedUsdOverlayTransforms;
    // The type of the intermediate prims a conversion defines that the input does not hold;
    // empty for typeless prims.
    PXR_NS::TfToken parentPrimitiveType { "Xform" };
    GeoUsdKindAuthoringEnum kindAuthoring = eGeoUsdKindNone;
    // When set, values in the detail's space (world-space points, packed transforms) are written
    // relative to the input's prims above them, so the composed result lands where the detail
    // puts it; otherwise they are written as they are.
    bool adjustTransformsForInputHierarchy = true;
    // Transforms are authored as XformCommonAPI translate, rotateXYZ and scale ops rather than
    // one matrix op; a transform that shears, which those ops cannot hold, stays a matrix.
    bool useXformCommonAPI = false;
    // Sorted prim paths whose transform is written as a matrix op even with useXformCommonAPI:
    // the prims, and native instances, that shear on any frame of a time-sampled range, so that
    // every frame authors the same ops.
    std::vector<PXR_NS::SdfPath> matrixTransforms;
    // Meshes get the catmullClark subdivision scheme instead of none. With subdivisionGroup set,
    // only polygons in a primitive group it matches (a geoNameMatchesPattern() pattern) do, and
    // the others become a sibling mesh. A mesh the input scene already gives another subdivision
    // scheme keeps it.
    bool polygonsAsSubdivision = false;
    std::string subdivisionGroup;
    // Each polygon's vertices (and faceVarying values) are written in reverse order, with a
    // leftHanded orientation, so the faces keep facing the same way.
    bool reversePolygons = false;
    // When set, UsdGeomPoints and UsdGeomBasisCurves that carry no pscale get defaultPointWidth;
    // USD's own fallback is 1.0.
    bool setMissingWidths = true;
    double defaultPointWidth = 0.01;
    // The layer's defaultPrim is the first component of rootPath, when the conversion writes it.
    bool setDefaultPrim = false;
    GeoUsdTopologyEnum topology = eGeoUsdTopologyAnimated;
    // Binds the Materials that kGeoUsdMaterialPathAttr, kGeoUsdMaterialRefFileAttr and
    // kGeoUsdMaterialRefPrimAttr name.
    bool bindMaterials = true;
    // Space-separated globs over attribute names, '^' removing (geoNameMatchesPattern()). Only
    // the attributes that match `attributes` are authored; a pattern that leaves out P leaves the
    // points unauthored. The others change how a matching attribute is authored: as an indexed
    // primvar, as bools (numeric, one component), as asset paths (string), as a relationship to
    // the prims its string values name, or as a default value instead of time samples.
    std::string attributes = "*";
    std::string indexedAttributes;
    std::string booleanAttributes;
    std::string assetPathAttributes;
    std::string relationshipAttributes;
    std::string setDefaultValueAttributes;
    // Matching attributes are written as constant primvars holding one element, the first value.
    std::string constantAttributes;
    // Matching attributes are written as constant primvars holding the first value as a scalar,
    // not as a one-element array.
    std::string singleValueAttributes;
    // Matching string or integer primitive attributes of a mesh split its faces into one
    // GeomSubset per distinct value, in a family named after the attribute. Integer values, and
    // string values with prefixSubsets, are prefixed with the attribute name.
    std::string subsetAttributes;
    bool prefixSubsets = false;
    // The primitive groups of a mesh that become GeomSubsets named after the group.
    std::string subsetGroups = "*";
    // Matching attributes are written as custom attributes named after them, not as primvars.
    std::string customAttributes;
    // A float uv attribute is written as primvars:st; otherwise as primvars:uv.
    bool translateUvToSt = true;
    // The stage the conversion is composed over, read for placement and transforms.
    GeoUsdInputSceneConstPtr inputScene;
    // Edits the input's prims where they are and adds new geometry beside them, whatever
    // otherPrimitives says for the edits: a relative path value resolves against the parent of
    // the element's kGeoUsdSourcePathAttr prim (rootPath without one); a partition on an input
    // prim of its own type overlays it; one on an input prim of another type becomes a defined
    // sibling suffixed _0, _1; one the input lacks is defined.
    bool editInPlace = false;
};

/**
 * @brief The prim paths a conversion of @p detail would touch, and the packed USD source paths
 * among them. pathsFromUsd[i] is nonzero when geometry read from USD (kGeoUsdSourceAttr) names
 * paths[i].
 **/
struct GeoUsdDetailPaths {
    std::vector<PXR_NS::SdfPath> paths;
    std::vector<char> pathsFromUsd;
    std::vector<PXR_NS::SdfPath> sourcePaths;
    // The prims kGeoUsdMaterialPathAttr names, when options.bindMaterials is set.
    std::vector<PXR_NS::SdfPath> materialTargets;
    // With options.editInPlace, the prims new geometry may be named beneath with a suffix: the
    // root, the parents of the source prims of unpathed elements, and the parents of paths.
    std::vector<PXR_NS::SdfPath> siblingParents;
};
GeoUsdDetailPaths geoUsdDetailPaths(const GeoDetail& detail,
                                    const GeoUsdConvertOptions& options);

/** @brief Why geoUsdPlacedPath() moved a path, if it did. */
enum GeoUsdPlacementEnum {
    eGeoUsdPlacedAsRequested = 0,
    // Geometry read from USD whose prim the input scene no longer holds.
    eGeoUsdPlacedSourceGone,
};

/**
 * @brief Where a defined partition that asks for @p requested is authored: @p requested itself,
 * unless @p scene is given, @p requested lies outside @p root and the geometry was read from USD
 * (@p fromUsd) but its prim is gone; then the same path under @p root, so that the geometry does
 * not bring back a prim a node upstream removed. Overlaid partitions stay where they ask to be.
 **/
PXR_NS::SdfPath geoUsdPlacedPath(const PXR_NS::SdfPath& requested,
                                 const PXR_NS::SdfPath& root,
                                 const GeoUsdInputScene* scene,
                                 bool fromUsd,
                                 GeoUsdPlacementEnum* placement = nullptr);

/**
 * @brief Captures @p stage at @p paths and all their ancestors at @p time. Values are read for
 * @p paths only, minus @p transformOnly. The prims of @p materialTargets that exist are captured
 * with what they resolve to as a binding, and the children's names of @p siblingParents.
 **/
GeoUsdInputSceneConstPtr geoUsdCaptureInputScene(const PXR_NS::UsdStageRefPtr& stage,
                                                 PXR_NS::UsdTimeCode time,
                                                 const std::vector<PXR_NS::SdfPath>& paths,
                                                 const std::vector<PXR_NS::SdfPath>& transformOnly,
                                                 const std::vector<PXR_NS::SdfPath>& materialTargets = std::vector<PXR_NS::SdfPath>(),
                                                 const std::vector<PXR_NS::SdfPath>& siblingParents = std::vector<PXR_NS::SdfPath>());

/**
 * @brief The translation between a GeoDetail and USD scene description.
 *
 * The detail is partitioned into USD prims by the path attributes (options.pathAttributes,
 * `path` then `name`): each primitive takes the first one with a non-empty value. Components are
 * made valid identifiers (invalid characters become `_`); a relative value goes under the root
 * path, and an absolute one too with options.prefixAbsolutePaths. Primitives with no value go in
 * one prim per type under the root (mesh_0, curves_0, points_0, instancer_0). Primitives of
 * incompatible types sharing a path become siblings suffixed _0, _1 in first-use order, with a
 * warning; primitives of one type sharing a path are one prim. Polygons become a UsdGeomMesh,
 * polylines a linear UsdGeomBasisCurves (one USD point per vertex, since curves cannot share
 * points), unconnected points a UsdGeomPoints, placed by their own path attributes when they have
 * them. Packed USD primitives become an over on their source path carrying xformOp:transform, or
 * nothing (options.packedUsdPrimitives); packed geometry becomes a UsdGeomPointInstancer, native
 * instances, an Xform per primitive or unpacked geometry, by mode. A point instancer cannot hold
 * shear, so packed geometry whose transform shears becomes native instances instead, with a
 * warning. Packed transforms are in the detail's space, which is world space. Points are in the
 * space of their prim when read from USD, or in world space when the detail says so
 * (kGeoUsdWorldSpaceAttr) or the geometry was not read from USD; normal and vector attributes
 * follow world-space points into prim space. With options.adjustTransformsForInputHierarchy,
 * world-space values are written relative to the world transform the input gives the prim they
 * land under, so the composed result keeps the detail's positions.
 *
 * Meshes, curves and points are defs, or overs by options.otherPrimitives; intermediate prims
 * are defs of options.parentPrimitiveType where the input lacks them, typeless defs where it holds
 * them, and overs above overs or with options.defineOnlyLeafPrimitives. options.kindAuthoring
 * sets kinds on the intermediate prims defined where the input lacks them. A partition of the
 * input's type at a prim the input holds carries points plus the values that differ from the
 * input's; topology only when it differs, in full. A defined partition read from a prim the
 * input no longer holds goes under the root path, with a warning (geoUsdPlacedPath()); an
 * overlaid partition on a prim the input lacks is listed by overlaysWithoutPrim().
 *
 * Attribute classes map detail -> constant, primitive -> uniform, point -> vertex and
 * vertex -> faceVarying, and names map P -> points, N -> normals, uv -> primvars:st (with
 * options.translateUvToSt), Cd -> primvars:displayColor, pscale -> widths (points and curves),
 * the rest to primvars:<name>, or to custom attributes <name> (options.customAttributes).
 * `path`, `name`, kGeoUsdXformAttr, kGeoUsdMaterialPathAttr and the packed intrinsics are not
 * exported. Primitive groups matching options.subsetGroups
 * become UsdGeomSubsets on meshes and bool uniform primvars on curves; point groups become bool
 * vertex primvars; vertex and edge groups are dropped with a warning, as are array attributes.
 *
 * The spec structure (paths, types, field names) is built on construction. Attribute values
 * are built per partition on the first field query that needs one, and kept until the object
 * dies or is adopted by a successor through adoptUnchangedPartitions(). Const members are
 * thread-safe.
 **/
class GeoUsdConvert {
public:
    GeoUsdConvert(GeoDetailConstPtr detail,
                  GeoUsdConvertOptions options);
    ~GeoUsdConvert();

    GeoUsdConvert(const GeoUsdConvert&) = delete;
    GeoUsdConvert& operator=(const GeoUsdConvert&) = delete;

    /** @brief The converted detail: the input, or its unpacked copy in eGeoUsdPackedUnpack. */
    const GeoDetailConstPtr& detail() const
    {
        return _detail;
    }

    const GeoUsdConvertOptions& options() const
    {
        return _options;
    }

    const std::vector<std::string>& warnings() const
    {
        return _warnings;
    }

    /** @brief The overlaid partitions on paths the input scene does not hold: they compose to nothing. */
    const std::vector<PXR_NS::SdfPath>& overlaysWithoutPrim() const
    {
        return _overlaysWithoutPrim;
    }

    /**
     * @brief With options.editInPlace, the instance proxies whose packed USD primitive moved
     * nothing but their transform, paired with the instance that transform was put on instead.
     **/
    const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& instanceProxyEdits() const
    {
        return _instanceProxyEdits;
    }

    /**
     * @brief With options.editInPlace, the instance proxies, and the paths beneath instances,
     * whose geometry is not written because an over there would not compose.
     **/
    const std::vector<PXR_NS::SdfPath>& untouchedInstanceProxies() const
    {
        return _untouchedInstanceProxies;
    }

    /**
     * @brief The partitions on prims the input holds whose topology differs from the input's while
     * the topology is not authored (eGeoUsdTopologyNone): their counts no longer match the points.
     **/
    const std::vector<PXR_NS::SdfPath>& droppedTopology() const
    {
        return _droppedTopology;
    }

    /**
     * @brief The sorted prim paths, own prims and native instances, whose transform is a matrix op
     * although options.useXformCommonAPI is set: for their shear, or by options.matrixTransforms.
     **/
    const std::vector<PXR_NS::SdfPath>& matrixTransforms() const
    {
        return _matrixTransforms;
    }

    /** @brief The prims holding packed geometry written as native instances for its shear. */
    const std::vector<PXR_NS::SdfPath>& shearedInstances() const
    {
        return _shearedInstances;
    }

    /** @brief The sorted paths of the GeomSubsets options.subsetAttributes makes. */
    std::vector<PXR_NS::SdfPath> attributeSubsetPaths() const;

    std::size_t partitionCount() const;
    const PXR_NS::SdfPath& partitionPath(std::size_t partition) const;

    /**
     * @brief The partitionPath()s a conversion of @p detail under @p options would have, found
     * without planning or authoring any prim.
     **/
    static std::vector<PXR_NS::SdfPath> partitionPaths(GeoDetailConstPtr detail,
                                                       GeoUsdConvertOptions options);
    GeoUsdPrimKindEnum partitionKind(std::size_t partition) const;

    /** @brief Whether the partition's prim is an over rather than a def. */
    bool isPartitionOverlay(std::size_t partition) const;

    /** @brief The offsets of the primitives the partition's prim is made of, in prim order. */
    const std::vector<std::size_t>& partitionPrimitives(std::size_t partition) const;

    /** @brief Whether the partition's attribute values have been built or adopted. */
    bool isPartitionBuilt(std::size_t partition) const;

    /**
     * @brief Hash of everything the partition's specs and values are built from: its primitive
     * list, attribute descriptions, the pages of attributes and topology columns it touches,
     * groups, whole string attributes, and its prototypes' content hashes. Computed once.
     **/
    U64 partitionSignature(std::size_t partition) const;

    /**
     * @brief Takes the built values of every partition of @p previous with the same path, kind
     * and signature. Call before any field query on this object. Returns how many it took.
     **/
    std::size_t adoptUnchangedPartitions(const GeoUsdConvert& previous);

    /**
     * @brief The partition whose values and structure the spec at @p path depends on, -1 for
     * the shared ancestors (root, intermediate prims) and absent paths.
     **/
    int specPartition(const PXR_NS::SdfPath& path) const;

    bool hasSpec(const PXR_NS::SdfPath& path) const;

    /** @brief SdfSpecTypeUnknown when absent. */
    PXR_NS::SdfSpecType specType(const PXR_NS::SdfPath& path) const;

    /** @brief The field's value; builds the owning partition's values when the field is a default. */
    bool field(const PXR_NS::SdfPath& path,
               const PXR_NS::TfToken& fieldName,
               PXR_NS::VtValue* value) const;

    std::vector<PXR_NS::TfToken> fieldNames(const PXR_NS::SdfPath& path) const;

    /** @brief Every spec, parents before children, properties before child prims; stops on false. */
    void visitSpecs(const std::function<bool(const PXR_NS::SdfPath&)>& visitor) const;

    /**
     * @brief Writes every spec and field into @p layer. Attribute values go in as time samples
     * at @p time unless it is the default time code or the attribute is uniform. The values read
     * back from the layer equal field()'s, field by field.
     **/
    bool author(const PXR_NS::SdfLayerHandle& layer,
                PXR_NS::UsdTimeCode time,
                std::string* errorMessage) const;

    /** @brief author() for the one spec at @p path, whose parent prims are created when absent. */
    bool authorSpec(const PXR_NS::SdfLayerHandle& layer,
                    const PXR_NS::SdfPath& path,
                    PXR_NS::UsdTimeCode time,
                    std::string* errorMessage) const;

private:
    struct Partition;
    struct SpecEntry;
    struct PropertyPlan;

    // With pathsOnly, stops once every partition has its final path.
    GeoUsdConvert(GeoDetailConstPtr detail,
                  GeoUsdConvertOptions options,
                  bool nested,
                  bool pathsOnly = false);

    void build(bool nested);
    // Whether options.matrixTransforms lists path.
    bool forcedMatrix(const PXR_NS::SdfPath& path) const;
    SpecEntry& ensurePrim(const PXR_NS::SdfPath& path,
                          PXR_NS::SdfSpecifier specifier,
                          const PXR_NS::TfToken& typeName);
    SpecEntry& addProperty(const PXR_NS::SdfPath& primPath,
                           const PropertyPlan& plan);
    void planProperties(Partition& partition);
    // The child names already used beneath the partition's prim: its group subsets, and the
    // prims of other partitions or prototypes below it.
    std::set<PXR_NS::TfToken> usedChildNames(const Partition& partition) const;
    void planAttributeSubsets(Partition& partition);
    void authorAttributeSubsets(Partition& partition,
                                std::size_t index);
    void planMaterials(Partition& partition);
    void authorMaterials(Partition& partition,
                         std::size_t index);
    void planPrimState(Partition& partition);
    void authorPrimState(Partition& partition,
                         std::size_t index);
    void trimInputOverrides(Partition& partition);
    void addPartitionSpecs(std::size_t index);
    const GeoUsdInputPrim* inputPrim(const PXR_NS::SdfPath& path) const;
    PXR_NS::GfMatrix4d frameOf(const PXR_NS::SdfPath& path) const;
    PXR_NS::GfMatrix4d overrideParent(const Partition& partition) const;
    PXR_NS::GfMatrix4d adjustedFrame(const PXR_NS::SdfPath& path) const;
    PXR_NS::GfMatrix4d localParent(const Partition& partition) const;
    PXR_NS::GfMatrix4d transformOnlyValue(const Partition& partition) const;
    PXR_NS::GfMatrix4d ownTransform(const Partition& partition) const;
    PXR_NS::SdfSpecifier parentSpecifier(PXR_NS::SdfSpecifier childSpecifier) const;
    void authorKinds();
    void finishSpecs();
    const SpecEntry* findEntry(const PXR_NS::SdfPath& path) const;
    const GeoUsdConvert* delegateFor(const SpecEntry& entry) const;
    std::shared_ptr<const std::unordered_map<PXR_NS::SdfPath, PXR_NS::VtValue, PXR_NS::SdfPath::Hash>> partitionValues(std::size_t partition) const;
    void buildValues(const Partition& partition,
                     std::unordered_map<PXR_NS::SdfPath, PXR_NS::VtValue, PXR_NS::SdfPath::Hash>& values) const;
    U64 computeSignature(const Partition& partition) const;
    void visitPrim(const PXR_NS::SdfPath& path,
                   const std::function<bool(const PXR_NS::SdfPath&)>& visitor,
                   bool* stop) const;

    GeoDetailConstPtr _detail;
    GeoUsdConvertOptions _options;
    std::vector<std::string> _warnings;
    std::vector<PXR_NS::SdfPath> _shearedInstances;
    std::vector<PXR_NS::SdfPath> _matrixTransforms;
    std::vector<PXR_NS::SdfPath> _overlaysWithoutPrim;
    std::vector<PXR_NS::SdfPath> _droppedTopology;
    std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>> _instanceProxyEdits;
    std::vector<PXR_NS::SdfPath> _untouchedInstanceProxies;
    std::vector<std::unique_ptr<Partition>> _partitions;
    std::unordered_map<PXR_NS::SdfPath, SpecEntry, PXR_NS::SdfPath::Hash> _specs;
    PXR_NS::SdfPath _topPath;
    bool _pathsOnly = false;
};

/**
 * @brief The options.matrixTransforms under which the converts of one time-sampled range author
 * the same transform ops on every frame: every path any of them writes as a matrix, sorted.
 **/
std::vector<PXR_NS::SdfPath> geoUsdRangeMatrixTransforms(const std::vector<const GeoUsdConvert*>& converts);

/** @brief GeoMatrix4 (column vectors) as a GfMatrix4d (row vectors), and back. */
PXR_NS::GfMatrix4d geoUsdMatrix(const GeoMatrix4& m);
GeoMatrix4 geoMatrixFromUsd(const PXR_NS::GfMatrix4d& m);

/**
 * @brief The detail with every packed geometry primitive replaced by its contents, transformed
 * by its local transform, recursively. Unpacked primitives take the packed primitive's
 * primitive attributes and primitive groups. Packed USD primitives inside packed geometry are
 * dropped with a warning.
 **/
GeoDetail geoUnpackPackedGeometry(const GeoDetail& source,
                                  std::vector<std::string>* warnings);

/**
 * @brief Appends a UsdGeomMesh, UsdGeomBasisCurves or UsdGeomPoints prim to @p builder at
 * @p time, the inverse of GeoUsdConvert's mapping, and sets each new primitive's `path` to the
 * prim path, or for a points prim, which has no primitives, each new point's `path`, and marks
 * them with kGeoUsdSourceAttr. With @p worldTransform, positions are baked into that space, and
 * normal and vector attributes too, normals by its inverse transpose and renormalised.
 * GeomSubsets of faces become primitive groups and bool primvars become groups. An attribute that exists in
 * the builder with another description is skipped with a warning. Returns false with
 * *errorMessage set for another prim type or inconsistent topology, leaving the builder as it
 * was.
 **/
bool geoUsdReadPrim(const PXR_NS::UsdPrim& prim,
                    PXR_NS::UsdTimeCode time,
                    const PXR_NS::GfMatrix4d* worldTransform,
                    GeoDetailBuilder& builder,
                    std::vector<std::string>* warnings,
                    std::string* errorMessage);

/** @brief What geoUsdReadPrim() reads besides topology and points, and under which names. */
struct GeoUsdReadOptions {
    // The string attribute, on primitives or on a points prim's points, holding the prim path;
    // empty writes none.
    std::string pathAttribute { "path" };
    // The same for the prim's name.
    std::string nameAttribute;
    // Space-separated globs over USD primvar names, '^' removing (geoNameMatchesPattern()).
    std::string importPrimvars { "*" };
    // Adds the constant primvars the prim inherits from its ancestors, filtered the same way.
    bool importInheritedPrimvars = false;
    // Globs over custom attributes that are not primvars; each is read into the class its
    // element count fits: points, then vertices, then primitives, else the detail.
    std::string importAttributes;
    // Globs over primvar names read without type info, so geometry transforms leave them alone.
    std::string nonTransformingPrimvars;
    bool translateStToUv = true;
    // When set, written as kGeoUsdXformAttr.
    const PXR_NS::GfMatrix4d* usdXform = nullptr;
    // Writes kGeoUsdMaterialPathAttr from the prim's resolved binding, and per GeomSubset.
    bool importMaterialPath = false;
    bool writeSourcePath = false;
    // Where constant values go (constant primvars, normals and widths, and custom attributes
    // whose element count fits no class): the detail, or a copy on every primitive, point or
    // vertex of the prim. A points prim, which has neither primitives nor vertices, takes them on
    // its points.
    GeoAttribClassEnum constantClass = eGeoAttribClassDetail;
    // Constants read into the detail whatever constantClass says, by attribute name, bool values
    // aside (geoUsdConstantStaysOnDetail()).
    const std::set<std::string>* detailConstants = nullptr;
};

/** @brief The geometry attribute name a primvar is read under: st may become uv, displayColor becomes Cd. */
std::string geoUsdPrimvarAttributeName(const std::string& usdName,
                                       const GeoUsdReadOptions& options);

/**
 * @brief Whether the constant @p name of @p typeName is read into the detail by
 * GeoUsdReadOptions::detailConstants, whatever constantClass says; never for a bool, which is read
 * as a group.
 **/
bool geoUsdConstantStaysOnDetail(const std::string& name,
                                 const PXR_NS::SdfValueTypeName& typeName,
                                 const GeoUsdReadOptions& options);

/**
 * @brief The constant values geoUsdReadPrim() reads from @p prim under @p options, keyed by the
 * attribute names they are read into, so that callers can tell which constants every prim
 * shares before reading any. With @p worldTransform, direction values are given as carried into
 * world space. std::nullopt when geoUsdReadPrim() would skip the prim.
 **/
std::optional<std::map<std::string, PXR_NS::VtValue>> geoUsdReadConstants(const PXR_NS::UsdPrim& prim,
                                                                          PXR_NS::UsdTimeCode time,
                                                                          const PXR_NS::GfMatrix4d* worldTransform,
                                                                          const GeoUsdReadOptions& options);

/**
 * @brief The names present in every map of @p perPrim with the same value in each; empty when
 * @p perPrim is.
 **/
std::set<std::string> geoUsdSharedConstants(const std::vector<std::map<std::string, PXR_NS::VtValue>>& perPrim);

/**
 * @brief geoUsdReadPrim() under @p options; the overload above reads with the defaults. Geometry
 * read from an inactive prim gets kGeoUsdActiveAttr = 0.
 **/
bool geoUsdReadPrim(const PXR_NS::UsdPrim& prim,
                    PXR_NS::UsdTimeCode time,
                    const PXR_NS::GfMatrix4d* worldTransform,
                    const GeoUsdReadOptions& options,
                    GeoDetailBuilder& builder,
                    std::vector<std::string>* warnings,
                    std::string* errorMessage);

/**
 * @brief Writes a USD value of type @p typeName into the attribute @p name of class @p cls, one
 * element per offset (only the first for the detail class), the way geoUsdReadPrim() reads a
 * primvar: bool values become a group, strings and tokens a string attribute, uv widens to three
 * components. With @p nonTransforming the attribute carries no type info. Mismatched counts,
 * unsupported types and an attribute already there with another description are skipped with a
 * warning prefixed by @p context. With @p broadcast, the value's first element is written to every
 * offset, the way a constant is promoted to a class with many elements.
 **/
void geoUsdReadValue(GeoDetailBuilder& builder,
                     GeoAttribClassEnum cls,
                     const std::string& name,
                     const PXR_NS::SdfValueTypeName& typeName,
                     int elementSize,
                     const PXR_NS::VtValue& value,
                     const std::vector<std::size_t>& offsets,
                     bool nonTransforming,
                     const std::string& context,
                     std::vector<std::string>* warnings,
                     bool broadcast = false);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoUsdConvert_h
