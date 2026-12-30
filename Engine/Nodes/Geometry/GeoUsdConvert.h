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
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoPacked.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A primitive string attribute, a point one for points prims, holding the path of the USD
 * prim the geometry was read from. Unlike the path attributes, which may be rewritten to move the
 * geometry, it keeps naming the source. Geometry carrying it overrides that prim when the input
 * scene still holds it; geometry without it only ever defines new prims. Not exported.
 **/
inline constexpr const char* kGeoUsdSourcePathAttr = "usdsourcepath";

/**
 * @brief A primitive string attribute, a point one for points prims, holding the path of the
 * selected prim the geometry was read beneath: the root whose frame the points are expressed in.
 * Not exported.
 **/
inline constexpr const char* kGeoUsdRootPathAttr = "usdrootpath";

/**
 * @brief A primitive matrix attribute, a point one for points prims, holding the transform from
 * the space of the prim the geometry was read from to the detail's space: what was baked into the
 * points. Together with kGeoUsdRootXformAttr it records where the prim was, so it carries no type
 * info and geometry transforms leave it as it is. Not exported.
 **/
inline constexpr const char* kGeoUsdXformAttr = "usdxform";

/**
 * @brief A primitive matrix attribute, a point one for points prims, holding the transform from
 * the detail's space to world space when the geometry was read. kGeoUsdXformAttr times it is the
 * source prim's local-to-world transform. Not exported.
 **/
inline constexpr const char* kGeoUsdRootXformAttr = "usdrootxform";

/**
 * @brief A primitive string attribute, a point one for points prims, naming the material bound
 * to the prim, or to the GeomSubset the primitive belongs to, when it was read. On the VDB
 * primitives of a volume it names the volume's material. Not exported as a primvar.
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

/**
 * @brief A primitive string attribute on VDB primitives read from a USD volume: the field
 * relationship the grid came through, without its namespace. An override of that volume authors
 * the same field again rather than adding one beside it. Not exported.
 **/
inline constexpr const char* kGeoUsdFieldAttr = "usdField";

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

/** @brief What happens to geometry that names the prim it was read from (kGeoUsdSourcePathAttr). */
enum GeoUsdModeEnum {
    // Geometry at its source prim's path, where the input scene holds that prim or there is no
    // input scene, is an over of it, whatever options.otherPrimitives says.
    eGeoUsdModeEditSourcePrims = 0,
    // Every partition is a def or an over by options.otherPrimitives.
    eGeoUsdModeCreatePrims,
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
    // Cubic Bezier BasisCurves, open and periodic.
    eGeoUsdPrimBezierCurves,
    eGeoUsdPrimBezierCurvesClosed,
    eGeoUsdPrimPoints,
    eGeoUsdPrimInstancer,
    eGeoUsdPrimNativeInstances,
    // An over on a packed USD primitive's source path, carrying its local transform.
    eGeoUsdPrimOverride,
    // An Xform made from one packed primitive, its contents beneath (eGeoUsdPackedCreateXforms).
    eGeoUsdPrimXform,
    // A prim of the type a loose point's kGeoUsdPrimTypeAttr names, carrying the point's transform.
    eGeoUsdPrimTyped,
    // A UsdVolVolume of VDB primitives, one OpenVDBAsset field child per grid.
    eGeoUsdPrimVolume,
};

/** @brief What the stage the converted layer will be composed over holds at one prim. */
struct GeoUsdInputPrim {
    PXR_NS::TfToken typeName;
    // Row-vector USD matrices: the prim's local-to-world and parent-to-world transforms.
    PXR_NS::GfMatrix4d world { 1. };
    PXR_NS::GfMatrix4d parentWorld { 1. };
    bool resetsXformStack = false;
    // Attribute values at the conversion's time, primvars flattened, inherited ones included;
    // "<primvar>:indices" is present when the primvar is indexed. Only captured for prims the
    // detail itself names.
    std::unordered_map<PXR_NS::TfToken, PXR_NS::VtValue, PXR_NS::TfToken::HashFunctor> values;
    // Among the values, the interpolation of each primvar, and of the normals and widths.
    std::unordered_map<PXR_NS::TfToken, PXR_NS::TfToken, PXR_NS::TfToken::HashFunctor> interpolations;
    // Among the values, the primvars that only an ancestor authors.
    std::unordered_set<PXR_NS::TfToken, PXR_NS::TfToken::HashFunctor> inherited;
    // The prim's attributes other than primvars that hold an authored value, captured or not.
    std::unordered_set<PXR_NS::TfToken, PXR_NS::TfToken::HashFunctor> authored;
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
    // A volume's OpenVDB field relationships, namespace stripped, and the field prims they target.
    std::vector<std::pair<PXR_NS::TfToken, PXR_NS::SdfPath>> fields;
    // Of the properties geoUsdCaptureInputScene() was asked to capture for blocking, those the
    // prim authors a value for itself, with how they are declared.
    struct BlockableProperty {
        PXR_NS::SdfValueTypeName typeName;
        PXR_NS::SdfVariability variability = PXR_NS::SdfVariabilityVarying;
        bool custom = false;
        // Whether the property is a primvar with authored indices, at any time.
        bool indexed = false;
    };
    std::unordered_map<PXR_NS::TfToken, BlockableProperty, PXR_NS::TfToken::HashFunctor> blockable;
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
};

typedef std::shared_ptr<const GeoUsdInputScene> GeoUsdInputSceneConstPtr;

/** @brief Attribute defaults keyed by property path. */
typedef std::unordered_map<PXR_NS::SdfPath, PXR_NS::VtValue, PXR_NS::SdfPath::Hash> GeoUsdValueMap;

struct GeoUsdConvertOptions {
    // The path prefix: unpathed primitives and relative path values go under this prim.
    PXR_NS::SdfPath rootPath { "/geo" };
    // The string attributes naming each primitive's prim, in order; the first non-empty one wins.
    std::vector<std::string> pathAttributes { "path", "name" };
    // When set, absolute path values go under rootPath too.
    bool prefixAbsolutePaths = false;
    GeoUsdPackedModeEnum packedMode = eGeoUsdPackedPointInstancer;
    GeoUsdModeEnum mode = eGeoUsdModeEditSourcePrims;
    GeoUsdOtherPrimitivesEnum otherPrimitives = eGeoUsdOtherDefine;
    // Off, every prim shows the detail's positions exactly as they are: kGeoUsdXformAttr and
    // kGeoUsdRootXformAttr are ignored and nothing is placed relative to the input's prims, so
    // adjustTransformsForInputHierarchy has no effect. Only a conversion that writes geometry back
    // into a scene turns it on, putting geometry read from USD back where it was read from; one
    // that shows a detail leaves it off.
    bool placeAtSource = false;
    // When set, the intermediate prims a conversion creates are overs, so that its leaf prims
    // only show where the input already holds their ancestors.
    bool defineOnlyLeafPrimitives = false;
    GeoUsdPackedUsdEnum packedUsdPrimitives = eGeoUsdPackedUsdOverlayTransforms;
    // The type of the intermediate prims a conversion defines that the input does not hold;
    // empty for typeless prims.
    PXR_NS::TfToken parentPrimitiveType { "Xform" };
    GeoUsdKindAuthoringEnum kindAuthoring = eGeoUsdKindNone;
    // With placeAtSource in eGeoUsdModeCreatePrims, values in the detail's space that do not go
    // back to their source prim (geometry without kGeoUsdSourcePathAttr, packed transforms) are
    // written relative to the input's prims above them, so the composed result lands where the
    // detail puts it; otherwise they are written as they are.
    bool adjustTransformsForInputHierarchy = true;
    // Transforms are authored as XformCommonAPI translate, rotateXYZ and scale ops rather than
    // one matrix op; a transform that shears, which those ops cannot hold, stays a matrix.
    bool useXformCommonAPI = false;
    // Sorted prim paths whose transform is written as a matrix op even with useXformCommonAPI:
    // the prims, and native instances, that shear on any frame of a time-sampled range, so that
    // every frame authors the same ops.
    std::vector<PXR_NS::SdfPath> matrixTransforms;
    // Sorted property paths (points, normals, other vectors, and xformOpOrder for a packed USD
    // primitive's transform) written even when they match the input within rounding: those some frame of a
    // time-sampled range writes, so that every frame writes them.
    std::vector<PXR_NS::SdfPath> keptValues;
    // With mode eGeoUsdModeEditSourcePrims, the prims kGeoUsdReadPrimsAttr lists that no geometry
    // still comes back to are deactivated: those the input holds, or with placeAtSource and no
    // input scene, all of them.
    bool deactivateRemovedPrimitives = true;
    // With mode eGeoUsdModeEditSourcePrims and an input scene, the attributes
    // kGeoUsdReadAttributesAttr lists that no class of the detail holds any more, and that
    // `attributes` matches, are blocked on each prim geometry goes back to that authors them:
    // a primvar's indices too.
    bool blockRemovedAttributes = true;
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
    // For the converter of one point instancer prototype: the viewport display its instances
    // ask for (a kGeoViewportLodAttr value), authored on the prototype's root; empty for none.
    std::string prototypeViewportLod;
    // Where VDB primitives' grids are written; empty for geoVDBCacheDirectory().
    std::string volumeDirectory;
    // Asked while volume files are hashed and written during construction; a volume whose file
    // the abort stopped is left without one. Cleared once construction is done, since it is the
    // building render's.
    GeoVDBAbortFunc aborted;
};

/**
 * @brief The prim paths a conversion of @p detail would touch, and the packed USD source paths
 * among them. pathsFromUsd[i] is nonzero when geometry read from USD (kGeoUsdSourcePathAttr)
 * names paths[i].
 **/
struct GeoUsdDetailPaths {
    std::vector<PXR_NS::SdfPath> paths;
    std::vector<char> pathsFromUsd;
    std::vector<PXR_NS::SdfPath> sourcePaths;
    // The prims kGeoUsdMaterialPathAttr names, when options.bindMaterials is set.
    std::vector<PXR_NS::SdfPath> materialTargets;
    // The prims new geometry may be named beneath with a suffix: the root and the parents of paths.
    std::vector<PXR_NS::SdfPath> siblingParents;
    // The prims kGeoUsdReadPrimsAttr lists that paths does not, when removed prims are deactivated.
    std::vector<PXR_NS::SdfPath> readPrims;
    // The USD properties of the removed attributes options.blockRemovedAttributes blocks, sorted.
    std::vector<PXR_NS::TfToken> removedAttributes;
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
 * with what they resolve to as a binding, and the children's names of @p siblingParents. Of
 * @p blockable (GeoUsdDetailPaths::removedAttributes), the properties each prim of @p paths
 * authors a value for are captured as GeoUsdInputPrim::blockable.
 **/
GeoUsdInputSceneConstPtr geoUsdCaptureInputScene(const PXR_NS::UsdStageRefPtr& stage,
                                                 PXR_NS::UsdTimeCode time,
                                                 const std::vector<PXR_NS::SdfPath>& paths,
                                                 const std::vector<PXR_NS::SdfPath>& transformOnly,
                                                 const std::vector<PXR_NS::SdfPath>& materialTargets = std::vector<PXR_NS::SdfPath>(),
                                                 const std::vector<PXR_NS::SdfPath>& siblingParents = std::vector<PXR_NS::SdfPath>(),
                                                 const std::vector<PXR_NS::TfToken>& blockable = std::vector<PXR_NS::TfToken>());

/**
 * @brief The translation between a GeoDetail and USD scene description.
 *
 * The detail is partitioned into USD prims by the path attributes (options.pathAttributes,
 * `path` then `name`): each primitive takes the first one with a non-empty value. Components are
 * made valid identifiers (invalid characters become `_`); a relative value goes under the read
 * root when kGeoUsdRootPathAttr names a single one (beside it when that root is a gprim), under
 * the root path otherwise, and an absolute one under the root path too with
 * options.prefixAbsolutePaths. Primitives with no value go in one prim per type under the root
 * (mesh_0, curves_0, points_0, instancer_0). Primitives of incompatible types sharing a path
 * become siblings suffixed _0, _1 in first-use order, skipping names the input already holds,
 * with a warning; primitives of one type sharing a path are one prim. Polygons become a UsdGeomMesh,
 * polylines a linear UsdGeomBasisCurves (one USD point per vertex, since curves cannot share
 * points), unconnected points a UsdGeomPoints, placed by their own path attributes when they have
 * them. Packed USD primitives become an over on their source path carrying xformOp:transform, or
 * nothing (options.packedUsdPrimitives); the over's transform is the packed transform relative to
 * the recorded parent transform, both in the detail's space, and is left out when it matches the
 * input's local transform. Packed geometry becomes a UsdGeomPointInstancer, native
 * instances, an Xform per primitive or unpacked geometry, by mode. Inside packed geometry every
 * path value, absolute ones included, lies under its prototype, and packed USD primitives are not
 * exported. A point instancer cannot hold
 * shear, so packed geometry whose transform shears becomes native instances instead, with a
 * warning. Each primitive (each point of a points prim) is carried into its prim's space on its
 * own: geometry whose kGeoUsdSourcePathAttr is the prim's path by the inverse of its
 * kGeoUsdXformAttr, which undoes what the read baked in; geometry moved to another path by its
 * kGeoUsdRootXformAttr into world space and then relative to the world transform the prim gets
 * (unchanged in eGeoUsdModeEditSourcePrims without an input scene, which does not tell that
 * transform); geometry without a source, in eGeoUsdModeCreatePrims with
 * options.adjustTransformsForInputHierarchy, from the frame of the read root its path lies under
 * (world space under none) relative to that world transform (newGeometryPlacements()), and
 * unchanged otherwise, so that in eGeoUsdModeEditSourcePrims it picks up the transforms of the
 * prims it is composed under. Packed geometry without a source follows the same frames. Normal
 * attributes follow by the inverse transpose, vector attributes by the matrix.
 * With options.mode eGeoUsdModeEditSourcePrims, a mesh, curves or points partition holding
 * geometry read from the prim at its path is an over of that prim, and the prims
 * kGeoUsdReadPrimsAttr lists that no geometry goes back to are deactivated
 * (options.deactivateRemovedPrimitives); both when the input holds the prim, or whatever the prim
 * without an input scene, the result then being meant to compose over the scene the geometry was
 * read from. In eGeoUsdModeCreatePrims without an input scene, such a partition is defined and
 * carries its source's world transform as one matrix op. Such an over of a prim the input holds
 * also blocks the attributes read from it that are gone (options.blockRemovedAttributes).
 *
 * Meshes, curves and points are defs, or overs by options.otherPrimitives; intermediate prims
 * are defs of options.parentPrimitiveType where the input lacks them, typeless defs where it holds
 * them, and overs above overs or with options.defineOnlyLeafPrimitives. With options.placeAtSource
 * in eGeoUsdModeEditSourcePrims, the intermediate prims the input holds, or without an input
 * scene those the detail records reading from (source paths, read roots, the read prims list,
 * packed USD paths, and their ancestors), are overs with no type or transform, so the scene keeps
 * its own opinions on them. options.kindAuthoring
 * sets kinds on the intermediate prims defined where the input lacks them. A partition of the
 * input's type at a prim the input holds carries only the values that differ from the input's:
 * points, normals and other vectors when some element is further from the input's than 16 * FLT_EPSILON times
 * the larger of its two magnitudes, extent with the points, topology in full when it differs. A
 * defined partition read from a prim the input no longer holds goes under the root path, with a warning (geoUsdPlacedPath()); an
 * overlaid partition on a prim the input lacks is listed by overlaysWithoutPrim().
 *
 * VDB primitives sharing a path (the `name` attribute names their grids, never their prim)
 * gather into one UsdVolVolume, unpathed ones into volume_0 under the root. In primitive order, a
 * field name already in the current volume starts the next one: the volumes of one path are the
 * siblings <name>_0, <name>_1 (volume_0, volume_1 under the root when unpathed), noted in
 * volumeNotes(). Each grid
 * becomes an OpenVDBAsset child prim named after its field, the grid's name, else the field it
 * was read through, else "field", bound by a field:<name> relationship. All of a volume's grids
 * are written, in primitive order, to one content-addressed file under the volume directory
 * (geoEnsureVDBFile()), which every field's filePath names. The file stores each grid under, and
 * its field's fieldName names it by, the grid's name, else the field it was read through, else
 * "field"; fieldIndex tells same-named grids of the file apart and is 0 for the others. Last
 * in the file, no field binding it, comes geoVDBOnesGrid() of the volume's grids, stored as
 * kGeoVDBOnesGridName, which MoonRay binds as the emission of a Blackbody material. Grids
 * are carried into the volume prim's space as points are into a mesh's, a copy sharing the tree
 * whenever that changes the grid's transform, so a volume read from USD goes back un-baked like
 * any other gprim. Packed geometry holding volumes becomes a point
 * instancer as any other, so a volume copied by packed primitives is one prototype and one file
 * however many copies there are.
 *
 * Attribute classes map detail -> constant, primitive -> uniform, point -> vertex and
 * vertex -> faceVarying, and names map P -> points, N -> normals, uv -> primvars:st (with
 * options.translateUvToSt), Cd -> primvars:displayColor, pscale -> widths (points and curves;
 * pscale is a radius and widths a diameter, so widths are twice pscale, and halved when read
 * back), the rest to primvars:<name>, or to custom attributes <name> (options.customAttributes).
 * `path`, `name`, kGeoUsdSourcePathAttr, kGeoUsdRootPathAttr, kGeoUsdXformAttr,
 * kGeoUsdRootXformAttr, kGeoUsdMaterialPathAttr, kGeoUsdReadPrimsAttr, kGeoUsdReadAttributesAttr
 * and the packed intrinsics are not exported. Primitive groups matching options.subsetGroups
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

    /**
     * @brief The sorted property paths options.keptValues describes that this conversion writes:
     * the points, normals, other vectors and packed transforms that differ from the input's on this frame, or
     * that options.keptValues forces.
     **/
    const std::vector<PXR_NS::SdfPath>& keptValues() const
    {
        return _keptValues;
    }

    /**
     * @brief The prims of geometry carrying no kGeoUsdSourcePathAttr, each with the root it is
     * placed in the frame of; an empty root means world space. Empty when geometry is edited in
     * place (eGeoUsdModeEditSourcePrims with placeAtSource), where such geometry is written as it is.
     **/
    const std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>>& newGeometryPlacements() const
    {
        return _placements;
    }

    /** @brief The sorted source prims deactivated because no geometry comes back to them. */
    const std::vector<PXR_NS::SdfPath>& deactivatedPrims() const
    {
        return _deactivated;
    }

    /** @brief The prims holding packed geometry written as native instances for its shear. */
    const std::vector<PXR_NS::SdfPath>& shearedInstances() const
    {
        return _shearedInstances;
    }

    /** @brief The sorted paths of the GeomSubsets options.subsetAttributes makes. */
    std::vector<PXR_NS::SdfPath> attributeSubsetPaths() const;
    /** @brief The paths whose grids make several volumes, and the fields renamed for an input's field prims. */
    const std::vector<std::string>& volumeNotes() const
    {
        return _volumeNotes;
    }

    /** @brief The grids whose file could not be written, so their fields have none. */
    const std::vector<std::string>& volumeWriteFailures() const
    {
        return _volumeWriteFailures;
    }

    std::size_t partitionCount() const;
    const PXR_NS::SdfPath& partitionPath(std::size_t partition) const;
    GeoUsdPrimKindEnum partitionKind(std::size_t partition) const;

    /** @brief Whether the partition's prim is an over rather than a def. */
    bool isPartitionOverlay(std::size_t partition) const;

    /** @brief The offsets of the primitives the partition's prim is made of, in prim order. */
    const std::vector<std::size_t>& partitionPrimitives(std::size_t partition) const;

    /** @brief The offsets of the points no primitive uses that a points partition is made of; empty for the other kinds. */
    const std::vector<std::size_t>& partitionPoints(std::size_t partition) const;

    /**
     * @brief How far, at most, a points or curves partition draws beyond its positions, so that
     * its served extent lies within its positions padded by it: geoUsdWidthPadding() of its widths. 0 for the other kinds and without
     * widths. Builds the partition's values when its widths come from the detail. Any thread.
     **/
    float partitionWidthPadding(std::size_t partition) const;

    /**
     * @brief The converts of the prototypes of a partition holding packed geometry, one per
     * distinct packed detail, in the order the instancer lists them; empty for the other kinds.
     * Their specs sit at their paths in this convert.
     **/
    const std::vector<std::shared_ptr<const GeoUsdConvert>>& partitionPrototypes(std::size_t partition) const;

    /**
     * @brief The partition's attribute defaults that are built from the detail, keyed by property
     * path, built on first use. Static defaults (subdivisionScheme, a points prim's fallback
     * widths, ...) are not in it; field() answers those. The arrays are shared, never copied, by
     * whoever holds them.
     **/
    std::shared_ptr<const GeoUsdValueMap> partitionValues(std::size_t partition) const;

    /**
     * @brief Per-element values of @p cls, one per live element in dense order, laid out in the
     * partition prim's element order with the interpolation its primvars of that class take: point
     * as vertex, primitive as uniform, vertex as faceVarying on a mesh and vertex on curves, detail
     * as constant. Empty interpolation when the class has no primvar on the partition's kind (vertex
     * and primitive on points) or the kind takes none (volumes, instancers, packed prims). An
     * element past the end of @p values reads black. Any thread.
     **/
    struct ElementValues {
        PXR_NS::VtVec3fArray values;
        PXR_NS::TfToken interpolation;
    };
    ElementValues partitionElementValues(std::size_t partition, GeoAttribClassEnum cls, std::span<const PXR_NS::GfVec3f> values) const;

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
     * Of a mesh, curves or points partition not placed at its source that differs but has the
     * same elements and topology, the next build reuses the arrays whose sources are unchanged,
     * so a moved mesh rebuilds only its points and extent. Numeric attribute pages are compared
     * byte for byte; string, dictionary and array attributes and groups by content hash.
     **/
    std::size_t adoptUnchangedPartitions(const GeoUsdConvert& previous);

    /**
     * @brief The partition whose values and structure the spec at @p path depends on, -1 for
     * the shared ancestors (root, intermediate prims) and absent paths.
     **/
    int specPartition(const PXR_NS::SdfPath& path) const;

    /**
     * @brief The convert that builds the spec at @p path: this one, or for a spec inside a packed
     * prototype the prototype's own convert, through every level of nesting; null when absent.
     * Its specPartition() and partitionKind() say what the spec is made from.
     **/
    const GeoUsdConvert* specOwner(const PXR_NS::SdfPath& path) const;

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
    struct PartitionPages;
    struct SpecEntry;
    struct PropertyPlan;

    GeoUsdConvert(GeoDetailConstPtr detail,
                  GeoUsdConvertOptions options,
                  bool nested);

    void build(bool nested);
    // Whether options.matrixTransforms lists path.
    bool forcedMatrix(const PXR_NS::SdfPath& path) const;
    // Whether options.keptValues lists the property.
    bool forcedValue(const PXR_NS::SdfPath& primPath,
                     const PXR_NS::TfToken& name) const;
    // Whether the partition's own prim is defined, in eGeoUsdModeCreatePrims without an input to
    // compose over, at the source prim its geometry was read from: it then carries that prim's
    // world transform itself.
    bool placesOwnSource(const Partition& partition) const;
    // Whether geometry goes back into the scene it was read from as overs (placeAtSource in
    // eGeoUsdModeEditSourcePrims), the scene's prims keeping their own opinions.
    bool editsInPlace() const;
    // Whether geometry without a source is carried from its read root's frame relative to the
    // input's prims (eGeoUsdModeCreatePrims with adjustTransformsForInputHierarchy).
    bool placesUnsourced() const;
    // Whether the scene the result is composed over holds the prim: the input scene's when there is
    // one, else what the detail recorded about the scene it was read from.
    bool inSourceScene(const PXR_NS::SdfPath& path) const;
    // The world transform of the first element that goes back to the prim it was read from,
    // its kGeoUsdXformAttr times its kGeoUsdRootXformAttr.
    PXR_NS::GfMatrix4d sourceWorld(const Partition& partition) const;
    // Deactivates the prims of @p readPrims that the input holds and no partition goes back to.
    void deactivateRemoved(const std::vector<std::string>& readPrims);
    SpecEntry& ensurePrim(const PXR_NS::SdfPath& path,
                          PXR_NS::SdfSpecifier specifier,
                          const PXR_NS::TfToken& typeName);
    SpecEntry& addProperty(const PXR_NS::SdfPath& primPath,
                           const PropertyPlan& plan);
    // A spec no path holds, for what ensurePrim() and addProperty() refuse; replaced at each call.
    SpecEntry& scratchSpec();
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
    void planRemovedAttributeBlocks(Partition& partition);
    // Whether any element of the numeric attribute holds other than its default, cached per attribute.
    bool setSomewhere(const GeoAttribute& attribute);
    void addPartitionSpecs(std::size_t index);
    void addViewportLod(const PXR_NS::SdfPath& primPath,
                        const std::string& lod,
                        std::int32_t partition);
    const GeoUsdInputPrim* inputPrim(const PXR_NS::SdfPath& path) const;
    PXR_NS::GfMatrix4d frameOf(const PXR_NS::SdfPath& path) const;
    PXR_NS::GfMatrix4d overrideParent(const Partition& partition) const;
    PXR_NS::GfMatrix4d adjustedFrame(const PXR_NS::SdfPath& path) const;
    PXR_NS::GfMatrix4d localParent(const Partition& partition) const;
    PXR_NS::GfMatrix4d transformOnlyValue(const Partition& partition) const;
    PXR_NS::GfMatrix4d ownTransform(const Partition& partition) const;
    // The row-vector matrix carrying the detail-space values of the element at offset of class cls,
    // one behind the partition, into the space of the partition's prim.
    PXR_NS::GfMatrix4d toPrimSpace(const Partition& partition,
                                   GeoAttribClassEnum cls,
                                   std::size_t offset) const;
    PXR_NS::SdfSpecifier parentSpecifier(PXR_NS::SdfSpecifier childSpecifier,
                                         const PXR_NS::SdfPath& parent) const;
    void authorKinds();
    void finishSpecs();
    const SpecEntry* findEntry(const PXR_NS::SdfPath& path) const;
    const GeoUsdConvert* delegateFor(const SpecEntry& entry) const;
    // With magnitudes, the length of each element of points, normals and other vectors as the
    // detail holds them, before they are carried into the prim's space, by property name.
    void buildValues(const Partition& partition,
                     GeoUsdValueMap& values,
                     std::unordered_map<PXR_NS::TfToken, std::vector<double>, PXR_NS::TfToken::HashFunctor>* magnitudes = nullptr) const;
    U64 computeSignature(const Partition& partition) const;
    // The signature without the content of the pages, groups and detail attributes it reads.
    U64 structureSignature(const Partition& partition) const;
    std::shared_ptr<const PartitionPages> partitionPages(const Partition& partition) const;
    // Whether every page, group and detail attribute the partition reads holds what @p old's did
    // in @p previous, given equal structure signatures.
    bool samePagedInputs(const GeoUsdConvert& previous,
                         const Partition& old,
                         const Partition& partition) const;
    // Fills partition.carried with old's values that a rebuild would produce unchanged.
    void carryUnchangedValues(const GeoUsdConvert& previous,
                              const Partition& old,
                              const GeoUsdValueMap& oldValues,
                              const Partition& partition) const;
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
    std::vector<PXR_NS::SdfPath> _keptValues;
    std::unordered_map<const GeoAttribute*, bool> _setSomewhere;
    std::vector<std::pair<PXR_NS::SdfPath, PXR_NS::SdfPath>> _placements;
    std::vector<PXR_NS::SdfPath> _deactivated;
    std::set<PXR_NS::SdfPath> _recordedPrims;
    std::vector<PXR_NS::TfToken> _removedAttributes;
    std::vector<std::string> _volumeNotes;
    std::vector<std::string> _volumeWriteFailures;
    std::vector<std::unique_ptr<Partition>> _partitions;
    std::unordered_map<PXR_NS::SdfPath, SpecEntry, PXR_NS::SdfPath::Hash> _specs;
    PXR_NS::SdfPath _topPath;
    std::unique_ptr<SpecEntry> _scratch;
};

/**
 * @brief The options.matrixTransforms under which the converts of one time-sampled range author
 * the same transform ops on every frame: every path any of them writes as a matrix, sorted.
 **/
std::vector<PXR_NS::SdfPath> geoUsdRangeMatrixTransforms(const std::vector<const GeoUsdConvert*>& converts);

/**
 * @brief The options.keptValues under which the converts of one time-sampled range write the
 * same points, normals, other vectors and packed transforms on every frame: every one any of them keeps, sorted.
 **/
std::vector<PXR_NS::SdfPath> geoUsdRangeKeptValues(const std::vector<const GeoUsdConvert*>& converts);

/**
 * @brief Half the widest of @p widths, a float array: how far points or curves of those widths
 * reach beyond their positions, as UsdGeom's ComputeExtent pads them. 0 for anything else.
 **/
float geoUsdWidthPadding(const PXR_NS::VtValue& widths);

/**
 * @brief How far each point of a points or curves prim reaches beyond its position, as
 * UsdGeomPoints::ComputeExtent and UsdGeomCurves::ComputeExtent pad it: a points prim with one
 * width per point pads each point by its own half width, anything else pads every point by
 * geoUsdWidthPadding() of its widths. The served extent, the authored extent and the viewer's
 * framing bounds all pad by it.
 **/
class GeoUsdPointPadding {
public:
    /** @brief For @p pointCount points of a points prim when @p points, of a curves prim otherwise, with @p widths, a float array. */
    GeoUsdPointPadding(const PXR_NS::VtValue& widths,
                       bool points,
                       std::size_t pointCount);

    /** @brief Whether every point pads by uniform(). */
    bool isUniform() const
    {
        return _widths.empty();
    }

    /** @brief The padding of every point when isUniform(), else the widest. */
    float uniform() const
    {
        return _uniform;
    }

    /** @brief The padding of point @p point, below the point count. */
    float operator()(std::size_t point) const
    {
        return _widths.empty() ? _uniform : 0.5f * _widths[point];
    }

private:
    PXR_NS::VtFloatArray _widths;
    float _uniform;
};

/** @brief GeoMatrix4 (column vectors) as a GfMatrix4d (row vectors), and back. */
PXR_NS::GfMatrix4d geoUsdMatrix(const GeoMatrix4& m);

/**
 * @brief Ensures the file of every volume of @p detail and of the packed geometry in it is in
 * place as GeoUsdConvert writes it, under @p options' volume directory: marks a file found as
 * used, and writes one that is gone, such as after the disk cache was cleared or evicted it. Grids
 * going back to their own source prim are un-baked as GeoUsdConvert does; any other grid is taken
 * as already in its prim's space, which the output's hierarchy can make untrue. Asks
 * @p aborted between and within files (geoEnsureVDBFile()) and returns false once it says so; a
 * write that fails is left for GeoUsdConvert to report.
 **/
bool geoUsdEnsureVolumeFiles(const GeoDetail& detail,
                             const GeoUsdConvertOptions& options,
                             const GeoVDBAbortFunc& aborted);
GeoMatrix4 geoMatrixFromUsd(const PXR_NS::GfMatrix4d& m);

/**
 * @brief The detail with every packed geometry primitive replaced by its contents, transformed
 * by its local transform, recursively; a VDB primitive's grid takes the transform on top of its
 * own and keeps its name. Unpacked primitives take the packed primitive's primitive attributes
 * and primitive groups. Packed USD primitives inside packed geometry are dropped with a warning.
 **/
GeoDetail geoUnpackPackedGeometry(const GeoDetail& source,
                                  std::vector<std::string>* warnings);

/**
 * @brief Appends a UsdGeomMesh, UsdGeomBasisCurves, UsdGeomPoints or UsdVolVolume prim to @p builder at
 * @p time, the inverse of GeoUsdConvert's mapping, and sets each new primitive's `path` to the
 * prim path, or for a points prim, which has no primitives, each new point's `path`, and records
 * kGeoUsdSourcePathAttr, kGeoUsdRootPathAttr, kGeoUsdXformAttr and kGeoUsdRootXformAttr on them
 * as constant pages. With @p worldTransform, positions are baked into that space, and normal and
 * vector attributes too, normals by its inverse transpose and renormalised; it is what
 * kGeoUsdXformAttr records, the identity without it.
 * GeomSubsets of faces become primitive groups and bool primvars become groups. A volume's
 * OpenVDBAsset fields with a file become VDB primitives named after the field's grid, their grids
 * read from the files; other fields are skipped with a warning. An attribute that exists in
 * the builder with another description is skipped with a warning. Returns false with
 * *errorMessage set for another prim type or inconsistent topology, leaving the builder as it
 * was. @p aborted is asked before each volume field's grid is read; once it says so, the read
 * fails the same way.
 **/
bool geoUsdReadPrim(const PXR_NS::UsdPrim& prim,
                    PXR_NS::UsdTimeCode time,
                    const PXR_NS::GfMatrix4d* worldTransform,
                    GeoDetailBuilder& builder,
                    std::vector<std::string>* warnings,
                    std::string* errorMessage,
                    const GeoVDBAbortFunc& aborted = GeoVDBAbortFunc());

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
    // Written as kGeoUsdRootPathAttr; empty writes the prim's own path.
    std::string rootPath;
    // Written as kGeoUsdRootXformAttr; without it, whatever makes kGeoUsdXformAttr times it the
    // prim's local-to-world transform.
    const PXR_NS::GfMatrix4d* rootXform = nullptr;
    // Writes kGeoUsdMaterialPathAttr from the prim's resolved binding, and per GeomSubset.
    bool importMaterialPath = false;
    // Where constant values go (constant primvars, normals and widths, and custom attributes
    // whose element count fits no class): the detail, or a copy on every primitive, point or
    // vertex of the prim. A points prim, which has neither primitives nor vertices, takes them on
    // its points.
    GeoAttribClassEnum constantClass = eGeoAttribClassDetail;
    // Constants read into the detail whatever constantClass says, by attribute name, bool values
    // aside (geoUsdConstantStaysOnDetail()).
    const std::set<std::string>* detailConstants = nullptr;
    // The class an attribute is read into whatever its interpolation on this prim says, by
    // attribute name (geoUsdCombineReadClasses()); it overrides constantClass and detailConstants.
    // Point and primitive values bound for vertices are copied to every corner. A points prim,
    // which has neither vertices nor primitives, keeps its values on its points.
    const std::map<std::string, GeoAttribClassEnum>* attributeClasses = nullptr;
    // Gets "<property> <attribute>" for each USD property whose value was written into an
    // attribute or group, and not skipped with a warning.
    std::set<std::string>* readAttributes = nullptr;
};

/** @brief The class geoUsdReadPrim() reads one attribute of one prim into on its own. */
struct GeoUsdReadClass {
    // The detail for a constant, which constantClass may still promote.
    GeoAttribClassEnum cls = eGeoAttribClassDetail;
    // Read from a points prim, which has neither vertices nor primitives.
    bool points = false;
    // The prim reads several properties into this name at different classes; cls is the finest.
    bool mixed = false;
    // The USD properties read into the attribute ("normals", "primvars:st").
    std::set<std::string> properties;
};

/**
 * @brief The attributes geoUsdReadPrim() reads from @p prim under @p options, bool primvars
 * aside, keyed by the names they are read into, with the class each would go to; only custom
 * attributes are read, to count their elements. std::nullopt when geoUsdReadPrim() would skip
 * the prim or reads a volume.
 **/
std::optional<std::map<std::string, GeoUsdReadClass>> geoUsdReadClasses(const PXR_NS::UsdPrim& prim,
                                                                        PXR_NS::UsdTimeCode time,
                                                                        const GeoUsdReadOptions& options);

/**
 * @brief One class for each attribute name the prims of @p perPrim read into different classes,
 * for GeoUsdReadOptions::attributeClasses. Vertices when any prim reads it to vertices, or some
 * to points and others to primitives; otherwise the one varying class, which constants join.
 * A name constant everywhere follows options.constantClass and options.detailConstants. A name
 * that would land on primitives while a points prim holds it on its points goes to vertices, so
 * that no primitive is left with the points' defaults on its own points. Names every prim reads
 * into one class are left out.
 **/
std::map<std::string, GeoAttribClassEnum> geoUsdCombineReadClasses(const std::vector<std::map<std::string, GeoUsdReadClass>>& perPrim,
                                                                   const GeoUsdReadOptions& options);

/**
 * @brief The kGeoUsdReadAttributesAttr entries of what geoUsdReadClasses() found on @p perPrim:
 * one "<property> <attribute>" per USD property and the attribute it is read into, sorted and
 * without repeats.
 **/
std::vector<std::string> geoUsdReadAttributeRecord(const std::vector<std::map<std::string, GeoUsdReadClass>>& perPrim);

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
                    std::string* errorMessage,
                    const GeoVDBAbortFunc& aborted = GeoVDBAbortFunc());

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
