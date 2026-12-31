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

#ifndef Engine_Nodes_Geometry_GeoSceneIndex_h
#define Engine_Nodes_Geometry_GeoSceneIndex_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>

#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/ScenePayload.h"

#ifdef emit
#define NATRON_GEOSCENEINDEX_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/tf/refPtr.h>
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/retainedSceneIndex.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/sceneIndexObserver.h>
#include <pxr/usd/sdf/path.h>
#ifdef NATRON_GEOSCENEINDEX_RESTORE_EMIT
#undef NATRON_GEOSCENEINDEX_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_ENTER

class GeoSceneIndex;
typedef PXR_NS::TfRefPtr<GeoSceneIndex> GeoSceneIndexRefPtr;

/**
 * @brief A Hydra scene index serving a GeoUsdConvert's meshes, curves, points and volumes directly,
 * with no Sdf layer or UsdStage in between.
 *
 * It holds the prims the convert's natrongeo layer would hold once composed and read by
 * UsdImaging: one mesh, basisCurves or points prim per partition at the convert's path, its
 * GeomSubsets as geomSubset child prims, and the shared ancestors as typeless prims. Each prim
 * sits at the convert's path under the prefix, and its primOrigin scenePath is the convert's path,
 * which is where the staged path reported it.
 *
 * A point instancer partition is a Hydra instancer: its instancerTopology lists the prototype
 * roots under its Prototypes child, with each prototype's instance indices taken from
 * protoIndices, and its positions, orientations and scales are the instance-rate primvars
 * hydra:instanceTranslations, hydra:instanceRotations and hydra:instanceScales, as UsdImaging
 * names them. Every prim inside a prototype carries instancedBy (the instancer and the prototype
 * root), and its xform starts afresh at the prototype root, since Hydra applies the instance and
 * instancer transforms on top. An instancer with no instances still has a topology.
 *
 * A VDB partition drawn as a volume (geoVDBVolumeDisplaysAsSurface() false) is a volume prim
 * whose volumeFieldBinding names each field by its field:<name> relationship, and an openvdbAsset
 * prim per grid at the convert's field path, whose volumeField holds the attributes the convert
 * gives the OpenVDBAsset prim, filePath resolved. A field whose file is absent or resolves to
 * nothing is not served, nor bound. Volumes drawn as isosurfaces are not served as volumes. A volume
 * inside a prototype is served under the prototype like its other prims, its fields with it, and
 * Storm draws it once per instance. One drawn as an isosurface is a typeless prim there, with the
 * primOrigin, instancedBy, xform, visibility and purpose of any prototype prim, so that a mesh
 * merged in at its path, the isosurface, is drawn once per instance too. A prototype's stand-ins
 * count its volumes by their grids' bounds.
 *
 * Native instances are served as UsdImaging's native instancing would draw them: the prim holding
 * them is an instancer whose prototypes are the roots under its class child, each instance adding
 * its local transform to the instance-rate primvar hydra:instanceTransforms and its index to the
 * referenced prototype's instanceIndices. The instance prims themselves are not served. Overrides
 * of packed USD serve no geometry.
 *
 * An instance draws as its level of detail asks: the viewportlod string of its packed primitive,
 * else primvars:viewportlod or model:drawMode on its instance prim, else on its prototype root.
 * full (or nothing) draws the prototype; points, box and centroid draw a stand-in prototype the
 * instancer lists after its real ones, a sibling of prototype proto_<k> named proto_<k>_points,
 * proto_<k>_box or proto_<k>_centroid. The points stand-in is a points prim of the prototype's
 * points, the box stand-in the linear curves a bounds draw mode outlines the prototype's bounds
 * with, and the centroid stand-in one point at the centre of those bounds. A hidden instance is in
 * no prototype's instance indices. A stand-in is served while an instance uses it. Instancers
 * inside a prototype only see levels of detail authored on prims, since their packed primitives
 * belong to the prototype's detail.
 *
 * The data is already flattened, since renderer plugins see it after UsdImaging's flattening:
 * xform carries the world matrix with resetXformStack, and visibility and purpose the inherited
 * values. Primvar values are the convert's own arrays, shared rather than copied. A prim's data
 * sources are built on its first GetPrim(), which builds its partition's values.
 *
 * update() swaps the served convert in one step and then sends the narrowest notices that turn
 * the previous prims into the new ones (see update()). It is commit(*prepare(next)): prepare()
 * builds the next prims and works out the notices, and commit() serves them and sends the notices.
 *
 * prepare() needs no viewer lock, so it may run while Hydra's sync threads call GetPrim(). It
 * reads @p next, which nobody else sees yet and which adoption alone mutates; the snapshot
 * served now, kept alive by its shared pointer, whose prims are written only before it is
 * published, except for the data source GetPrim() builds once, which prepare() never reads; the
 * served convert and the details behind both converts, whose const members are thread-safe; and
 * the prefix and timing callback, fixed before the first update. Hydra may build the served
 * convert's partition values meanwhile, which only moves the diff from a conservative whole-set
 * dirty to an exact one.
 *
 * commit() and update() need the stage lock held exclusively, where SceneDrawFilter's notices are
 * sent, between renders: Hydra must never see the served prims and the notices describing them
 * change during a sync, beforeAdding edits scenes Storm reads, and observers come and go under
 * that lock. Anything served between a prepare() and its commit() makes the preparation stale;
 * commit() then works the whole update out again under the lock.
 *
 * A material assignment (setMaterialBindings()) adds materialBindings, for all purposes and the
 * preview purpose, to the mesh prims it binds whole, and serves each of its subsets as a
 * geomSubset child of its mesh carrying the faces and the same bindings, as UsdImaging serves the
 * overs SceneDisplayBinding authors for the other delegates. It reaches only the mesh prims served
 * now, outside prototypes, and only faces they have: the rest waits for a commit() that serves
 * them. commit() resolves the assignment itself, so a preparation never goes stale over one.
 **/
class GeoSceneIndex final
    : public PXR_NS::HdSceneIndexBase {
public:
    /** @brief An empty scene index; @p prefix must be an absolute prim path or the root. */
    static GeoSceneIndexRefPtr New(const PXR_NS::SdfPath& prefix = PXR_NS::SdfPath::AbsoluteRootPath());

    ~GeoSceneIndex() override;

    /**
     * @brief While one lives, a render index built on the calling thread merges its scene index in
     * at its prefix, where SceneDrawFilter sits in the chain: ahead of the draw filter and of
     * whatever plugins follow it. Construct the engine while one is alive.
     * Armings nest; a null scene index arms nothing.
     **/
    class Arming {
    public:
        explicit Arming(const GeoSceneIndexRefPtr& sceneIndex);

        ~Arming();

        Arming(const Arming&) = delete;
        Arming& operator=(const Arming&) = delete;

        // The scene index the innermost Arming on this thread carries, null when none does.
        static GeoSceneIndexRefPtr current();

    private:
        Arming* _previous;
        GeoSceneIndexRefPtr _sceneIndex;
    };

    const PXR_NS::SdfPath& prefix() const
    {
        return _prefix;
    }

    /**
     * @brief Prims drawn over the served geometry, such as display guides, which a render index
     * built while this scene index is armed merges in at the root beside it. Edited by whoever owns
     * the prims, with the stage lock held exclusively.
     **/
    const PXR_NS::HdRetainedSceneIndexRefPtr& overlay() const
    {
        return _overlay;
    }

    /** @brief The convert served now, null when none is. */
    std::shared_ptr<const GeoUsdConvert> convert() const;

    /** @brief Where the prim for the convert's @p convertPath sits in this scene index. */
    PXR_NS::SdfPath indexPath(const PXR_NS::SdfPath& convertPath) const;

    /** @brief The index paths of the volume prims served now, in path order, without building them. */
    PXR_NS::SdfPathVector volumePaths() const;

    /** @brief The primOrigin container a prim standing for the convert's @p convertPath carries. */
    static PXR_NS::HdContainerDataSourceHandle primOriginSource(const PXR_NS::SdfPath& convertPath);

    /**
     * @brief The flattened world transform of the convert's prim at @p convertPath, as a served
     * prim's xform carries it, whether or not that prim is served.
     **/
    static PXR_NS::GfMatrix4d convertWorld(const GeoUsdConvert& convert,
                                           const PXR_NS::SdfPath& convertPath);

    /** @brief How an instance draws in the viewport: its prototype, or a stand-in, or nothing. */
    enum ViewportLodEnum {
        eViewportLodFull = 0,
        eViewportLodPoints,
        eViewportLodBox,
        eViewportLodCentroid,
        eViewportLodHidden,
    };

    /**
     * @brief Per instance of the convert's instancer or native-instances partition @p partition,
     * in protoIndices order, the level of detail it is served at: its prototype root's
     * primvars:viewportlod or model:drawMode, then a native instance prim's own, then the packed
     * primitive's viewportlod attribute. Empty when every instance is served in full. An instance
     * whose prototype has no root prim is served in full unless hidden.
     **/
    static std::vector<ViewportLodEnum> instanceViewportLods(const GeoUsdConvert& convert,
                                                             std::size_t partition);

    /**
     * @brief Serves @p next instead of the current convert. It first adopts the current convert's
     * unchanged partitions, so call it before any field query on @p next. Null serves nothing.
     * A convert with an input scene authors overrides relative to that scene rather than the
     * geometry itself, so it is a coding error and serves nothing. Partitions are only adopted, and
     * only skipped by signature, when both converts have the same options.
     *
     * Notices: a prim whose path is new, or whose type changed, is removed (if it was there) and
     * added again; so is everything under a removed prim, since Hydra drops the whole subtree. A
     * prim on the same path with the same type whose partition kept its signature, under the same
     * options, sends nothing.
     * Otherwise it is dirtied at the locators of what differs: primvars/<name> per primvar,
     * mesh/topology or basisCurves/topology for the topology, extent, geomSubset, volumeField for a
     * field's attributes, volumeFieldBinding when a volume's served fields or their names change, and xform,
     * visibility or purpose when the flattened value moved. An instancer is dirtied at
     * primvars/hydra:instance* for moved instances, instancerTopology/instanceIndices for new
     * protoIndices or levels of detail, and instancerTopology for a new prototype list, stand-ins
     * included; its prototypes and stand-ins, when built from the same details, send nothing, and a
     * stand-in of a changed prototype is dirtied whole. An identical detail sends nothing.
     *
     * @p beforeAdding, when given, is called with the prims about to be added (new or retyped),
     * before this index serves them or sends any notice. A scene merged with this one takes its own
     * prims off those paths there: a merge folds prims of different inputs at one path into a single
     * prim, so adding a volume where the overlay still holds a mesh retypes the mesh in place, and
     * removing the mesh afterwards removes and re-adds the volume.
     **/
    void update(std::shared_ptr<GeoUsdConvert> next,
                const std::function<void(const PXR_NS::HdSceneIndexObserver::AddedPrimEntries&)>& beforeAdding = {});

    /** @brief What prepare() worked out for one convert: the prims to serve and the notices. */
    struct Prepared;

    /**
     * @brief The first half of update(): adopts the served convert's unchanged partitions into
     * @p next, builds the prims that would serve it and the notices that would turn the served
     * prims into them, dirties included even while nothing observes. Serves nothing and sends
     * nothing. Any thread, with no lock held. As for update(), call it before any field query on
     * @p next, with @p next shared with no other thread: adoption mutates it.
     **/
    std::shared_ptr<const Prepared> prepare(std::shared_ptr<GeoUsdConvert> next) const;

    /**
     * @brief The second half of update(): serves what @p prepared holds and sends its notices, as
     * update() would have. When something else was served since @p prepared was made, it is
     * stale: the update to its convert is worked out again here, slowly, and staleCommitCount()
     * rises. Needs the stage lock held exclusively, like update().
     **/
    void commit(const Prepared& prepared,
                const std::function<void(const PXR_NS::HdSceneIndexObserver::AddedPrimEntries&)>& beforeAdding = {});

    /** @brief How many commit() calls found their preparation stale. Any thread. */
    std::size_t staleCommitCount() const;

    /**
     * @brief The prims served now, opaque. Holding it past an update() or commit() moves freeing
     * them off the stage lock those run under. Any thread.
     **/
    std::shared_ptr<const void> servedPrims() const;

    /**
     * @brief Serves @p assignment's bindings and subsets instead of the current ones; null serves
     * none. Needs the stage lock held exclusively, like commit(): the two must not run at once.
     *
     * Notices: a mesh whose binding changed is dirtied at materialBindings, and never removed or
     * added; a subset prim is added or removed as it comes and goes, and dirtied at geomSubset and
     * materialBindings when its faces or material change. commit() resolves the assignment
     * against each convert it serves and sends the same notices, adding a subset with its mesh.
     * Subset prims count in neither removedNoticeCount() nor addedNoticeCount().
     **/
    void setMaterialBindings(std::shared_ptr<const GeoMaterialAssignment> assignment);

    /** @brief The assignment setMaterialBindings() was last given, null for none. Any thread. */
    std::shared_ptr<const GeoMaterialAssignment> materialBindings() const;

    /**
     * @brief Moves the served geometry by the world-space @p delta, row vectors as GfMatrix4d
     * applies it: every prim outside a prototype that carries an xform, other than a typeless one,
     * serves its flattened world matrix times @p delta, with resetXformStack. Prims inside a
     * prototype follow their instancer. The delta is never baked into the built prims, so it
     * stays across update() and commit(), which serve their new prims moved and send the notices
     * they would send without it.
     *
     * Notices: setting a new delta, changing it or clearing it dirties each moved prim at xform
     * alone, and those dirties count in dirtyCounts().xform. Setting the delta served now sends
     * nothing. Needs the stage lock held exclusively, like update().
     **/
    void setPreviewTransform(const PXR_NS::GfMatrix4d& delta);
    void clearPreviewTransform();

    /** @brief Whether a preview transform is set. Any thread. */
    bool hasPreviewTransform() const;

    /** @brief The preview transform set now, the identity when none is. Any thread. */
    PXR_NS::GfMatrix4d previewTransform() const;

    /**
     * @brief How many prims update() has removed and added since this scene index was made,
     * whether sent as notices or, before anything observed it, left for the first observer to
     * find. Either rising once it is observed means Hydra rebuilt prims rather than editing them
     * in place.
     **/
    std::size_t removedNoticeCount() const;
    std::size_t addedNoticeCount() const;

    /**
     * @brief Prims update() has dirtied since this scene index was made and sent to an observer,
     * by what their locator set names. Dirties are only worked out while something observes.
     **/
    struct DirtyCounts {
        // The set is exactly primvars/points.
        std::size_t pointsOnly = 0;
        // The set is exactly primvars/points and extent, what a move past the old bounds sends.
        std::size_t pointsAndExtent = 0;
        // The set is exactly xform.
        std::size_t xform = 0;
        // The set holds mesh or basis curves topology.
        std::size_t topology = 0;
        // Any other set.
        std::size_t other = 0;
    };
    DirtyCounts dirtyCounts() const;

    /**
     * @brief How many times update() has swapped the served convert. Unlike the notice counts it
     * rises for an edit that moves no prim, such as a radius, so a reader that cached a measure
     * of the served geometry knows to take it again. Any thread.
     **/
    std::size_t generation() const;

    /**
     * @brief Receives how long each phase of update() took, in milliseconds, by phase name:
     * geoAdopt, geoSnapshot, geoValues and geoCompare from prepare(), geoSend and geoCommit (the
     * whole of serving something and sending its notices) from commit(). A stale commit reports
     * the prepare phases it works out again before its geoCommit, never inside it. Unset, update()
     * reads no clock.
     * Set it before the first update(); it is called on the thread of the call it times.
     **/
    using TimingCallback = std::function<void(const char* phase, double ms)>;
    void setTimingCallback(TimingCallback callback);

    PXR_NS::HdSceneIndexPrim GetPrim(const PXR_NS::SdfPath& primPath) const override;
    PXR_NS::SdfPathVector GetChildPrimPaths(const PXR_NS::SdfPath& primPath) const override;

private:
    struct Prim;
    struct Snapshot;
    struct Bindings;

    explicit GeoSceneIndex(const PXR_NS::SdfPath& prefix);

    std::shared_ptr<const Snapshot> snapshot() const;

    // The snapshot, the bindings resolved against it and, when @p preview is given, the preview
    // transform, read in one step.
    void served(std::shared_ptr<const Snapshot>* snapshot,
                std::shared_ptr<const Bindings>* bindings,
                std::shared_ptr<const PXR_NS::GfMatrix4d>* preview = nullptr) const;

    // @p assignment as @p snapshot serves it; null when it reaches no prim.
    std::shared_ptr<const Bindings> resolveBindings(const Snapshot& snapshot,
                                                    const GeoMaterialAssignment* assignment) const;

    // Adoption is skipped for a convert that has already answered field queries; dirties are
    // skipped when the caller will commit with nothing observing.
    std::shared_ptr<const Prepared> prepareFrom(std::shared_ptr<GeoUsdConvert> next,
                                                bool adopt,
                                                bool diffDirties) const;

    void servePreview(std::shared_ptr<const PXR_NS::GfMatrix4d> preview);

    void publish(const Prepared& prepared,
                 const std::function<void(const PXR_NS::HdSceneIndexObserver::AddedPrimEntries&)>& beforeAdding);

    static DirtyCounts classifyDirties(const PXR_NS::HdSceneIndexObserver::DirtiedPrimEntries& dirtied);

    PXR_NS::SdfPath _prefix;
    PXR_NS::HdRetainedSceneIndexRefPtr _overlay;
    mutable std::mutex _mutex;
    std::shared_ptr<const Snapshot> _snapshot;
    std::shared_ptr<const GeoMaterialAssignment> _assignment;
    std::shared_ptr<const Bindings> _bindings;
    std::shared_ptr<const PXR_NS::GfMatrix4d> _preview;
    std::atomic<std::size_t> _removedNotices { 0 };
    std::atomic<std::size_t> _addedNotices { 0 };
    std::atomic<std::size_t> _generation { 0 };
    std::atomic<std::size_t> _dirtyPointsOnly { 0 };
    std::atomic<std::size_t> _dirtyPointsAndExtent { 0 };
    std::atomic<std::size_t> _dirtyXform { 0 };
    std::atomic<std::size_t> _dirtyTopology { 0 };
    std::atomic<std::size_t> _dirtyOther { 0 };
    std::atomic<std::size_t> _staleCommits { 0 };
    TimingCallback _timing;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoSceneIndex_h
