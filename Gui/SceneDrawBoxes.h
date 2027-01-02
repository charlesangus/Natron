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

#ifndef NATRON_GUI_SCENEDRAWBOXES_H
#define NATRON_GUI_SCENEDRAWBOXES_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include "Engine/Nodes/Scene/SceneDrawFilter.h"
#include "Engine/Nodes/Scene/SceneDrawStates.h"
#include "Engine/Nodes/Scene/SceneViewBudget.h"
#include "Global/GlobalDefines.h"

#ifdef emit
#define NATRON_SCENEDRAWBOXES_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/bboxCache.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#ifdef NATRON_SCENEDRAWBOXES_RESTORE_EMIT
#undef NATRON_SCENEDRAWBOXES_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_ENTER

class GeoUsdConvert;

/**
 * @brief The world bounds of the rows a draw filter boxes, computed on a thread of its own.
 *
 * A boxed row is one with a BBox rule, or a child without a rule of its own of a Pass Through row. A
 * Hide row has no box. Bounds come from UsdGeomBBoxCache with extentsHint, so an unloaded
 * payload whose model authors a hint has a box without its layers opening.
 *
 * The stage is read under the caller's lock in short holds: one ends when shouldYield says a writer
 * is waiting or after a few milliseconds, since a write waits for every reader. A change of rules or
 * of the stage drops the list in progress, so a list never mixes two of them; a change of time alone
 * lets it finish, and the next list takes the new time, so playback still sees boxes. A load or
 * unload alone drops nothing: the pass walks the stage again from the start, keeping what it read
 * of the prims the load left as they were, and answers the latest request it saw the stage for.
 *
 * A list is published whole. One that needs more than a hold goes out once early, the rows still
 * to come keeping their old box or showing as pending markers. Rows whose bounds cannot vary keep
 * their box over a time change, and every row keeps it over a rule change, so a frame change
 * recomputes only animated rows while the old boxes stay drawn.
 *
 * With counting on, the same thread also lists the units a polygon budget weighs: every gprim and
 * PointInstancer the rules draw, with its world box and the faces it draws, and every unloaded
 * payload among them, which draws nothing. Only the purposes shown count, and only they are bounded:
 * default geometry always, and proxy, render and guide each while shown. A PointInstancer is one unit carrying its prototypes'
 * boxes and counts and its instances' authored arrays, never a box per instance. The units are
 * published whole and apart from the boxes, after them, so counting never delays a box. A
 * PointInstancer's arrays are read under the lock and its world bound and face count are taken from
 * them after the walk, off the lock, a chunk of instances at a time so a dropped pass stops soon.
 *
 * A budget, once asked for, is solved on the same thread against the latest units that differ from
 * the current request by loads alone, and solved again with each new list of units until it is
 * cancelled; it is solved between the holds of a pass, so it never waits for the pass to end. A
 * request or a cancellation drops a solve still running: its result is never published.
 */
class SceneDrawBoxes {
public:
    enum KindEnum {
        eKindBox,
        // The row's payload is unloaded, and its box comes from an authored hint.
        eKindUnloaded,
        // No bounds without loading: min and max are both the row's origin.
        eKindMarker,
        // Not measured yet, at the row's origin.
        eKindPending
    };

    struct Box {
        PXR_NS::SdfPath path;
        PXR_NS::GfVec3f min;
        PXR_NS::GfVec3f max;
        KindEnum kind = eKindBox;
    };

    struct List {
        // Of the request it answers; requests are numbered from 1.
        U64 generation = 0;
        double time = 0.;
        // False while rows of a long pass are still pending.
        bool complete = true;
        std::vector<Box> boxes;
    };

    using ListPtr = std::shared_ptr<const List>;

    // The purposes drawn besides default geometry, as the viewer's render tags have them.
    struct Purposes {
        bool proxy = true;
        bool render = true;
        bool guide = true;

        bool operator==(const Purposes& other) const
        {
            return (proxy == other.proxy) && (render == other.render) && (guide == other.guide);
        }

        bool operator!=(const Purposes& other) const { return !(*this == other); }
    };

    // A null stage means there is no scene. loadVersion changes with every load or unload of the
    // stage, version with every other edit.
    using StageRead = std::function<void(const PXR_NS::UsdStageRefPtr& stage, U64 version, U64 loadVersion)>;
    // Calls read once, under the lock that keeps the stage from changing.
    using StageReader = std::function<void(const StageRead& read)>;
    // The rows to box on a stage under rules, called under the reader's lock.
    using RowLister = std::function<std::vector<PXR_NS::SdfPath>(const PXR_NS::UsdStageRefPtr& stage, const SceneDrawFilter::Rules& rules)>;

    // Geometry drawn beside the stage rather than from it, its prims at prefix; none without a
    // convert.
    struct NativeGeometry {
        std::shared_ptr<const GeoUsdConvert> convert;
        PXR_NS::SdfPath prefix;
    };

    // Called under the reader's lock, at the end of each units pass, with or without a stage.
    using NativeReader = std::function<NativeGeometry()>;

    using Prototype = SceneViewBudget::Prototype;
    using Instances = SceneViewBudget::Instances;
    using InstancesPtr = SceneViewBudget::InstancesPtr;
    // Its state is eStateDrawn, or eStateUnloaded for an unloaded payload.
    using Unit = SceneViewBudget::Unit;
    using Camera = SceneViewBudget::Camera;

    struct Units {
        // Of the request it answers, as List's.
        U64 generation = 0;
        // Bumped by a rules, stage or relist change, not by time.
        U64 contentGeneration = 0;
        // As generation, but for a change of what is loaded alone.
        U64 drawnGeneration = 0;
        double time = 0.;
        std::vector<Unit> units;
        // The last of units, the native reader's.
        std::size_t nativeCount = 0;
        // From the start of the pass to its publication, the waits for the stage's readers and
        // writers included; and of that, the time it held the stage.
        double countMs = 0.;
        double countReadMs = 0.;
    };

    using UnitsPtr = std::shared_ptr<const Units>;

    // The budget boxes of one prototype of one instancer, its instances drawn one box each.
    struct BudgetBoxGroup {
        PXR_NS::SdfPath instancer;
        PXR_NS::SdfPath prototype;
        std::vector<std::size_t> indices;
    };

    // The instances too small on screen at the solve's camera to draw apart, merged by where they
    // lie into one world box each, as they would cover about the same pixels.
    struct BudgetBoxCluster {
        // The first instance merged, which a click on the box picks.
        PXR_NS::SdfPath instancer;
        PXR_NS::SdfPath prototype;
        std::size_t instance = 0;
        std::size_t count = 0;
        // Its box's in BudgetBoxSet::rows.
        std::size_t row = 0;
    };

    enum BudgetBoxRangeEnum {
        eBudgetBoxRangeGprims,
        eBudgetBoxRangeClusters,
        eBudgetBoxRangeGroup
    };

    // Consecutive rows of one kind: the box min..max in each row's space, the unit cube or, for
    // markers, its origin.
    struct BudgetBoxRange {
        BudgetBoxRangeEnum kind = eBudgetBoxRangeGprims;
        std::size_t first = 0;
        std::size_t count = 0;
        PXR_NS::GfVec3f min { 0.f };
        PXR_NS::GfVec3f max { 0.f };
        // False for markers.
        bool bounded = true;
        // With eBudgetBoxRangeGroup, the group's index.
        std::size_t at = 0;
    };

    // Rows of a set the same, bit for bit, as rows of the set built before it, which a buffer
    // holding that set's rows can copy on the GPU instead of uploading again.
    struct BudgetBoxRowCopy {
        std::size_t from = 0;
        std::size_t to = 0;
        std::size_t count = 0;
    };

    struct BudgetBoxSet {
        // The gprims', world space; a marker for one without bounds.
        std::vector<Box> boxes;
        std::vector<BudgetBoxGroup> groups;
        std::vector<BudgetBoxCluster> clusters;
        // Twelve per box drawn, in the order of ranges, ready to upload: the rows of a linear map,
        // then a translation, row vectors on the left as instanceTransform() has them. Every row
        // maps the unit cube onto its world box, an instance's with its prototype's box folded in,
        // and a marker's linear rows are zero.
        std::vector<float> rows;
        std::vector<BudgetBoxRange> ranges;
        // The demoted and fractioned instances the groups and clusters stand for.
        std::size_t instanceCount = 0;
        // Which build made the set, none for 0, so that a cache can tell it from any other.
        U64 build = 0;
        // In order of to, none overlapping: the rows that are copiedFrom's rows, of the set of that
        // build.
        std::vector<BudgetBoxRowCopy> rowCopies;
        U64 copiedFrom = 0;

        bool empty() const { return ranges.empty(); }
    };

    /**
     * @brief What a budget box build keeps of each instancer for the next one. With the same
     * instances demoted and fractioned, and the same camera or one that clusters the instancer's
     * instances alike (none of them, or all at one cell level), an instancer's clusters and groups
     * are those of the last build, its rows copied from that build's set. One build at a time may
     * use it.
     */
    class BudgetBoxCache {
    public:
        BudgetBoxCache();
        ~BudgetBoxCache();
        BudgetBoxCache(const BudgetBoxCache&) = delete;
        BudgetBoxCache& operator=(const BudgetBoxCache&) = delete;

        void clear();
        // Instances the last build placed, and those whose place it took from here.
        std::size_t evaluated() const;
        std::size_t reused() const;
        // The same, in instancers.
        std::size_t unitsEvaluated() const;
        std::size_t unitsReused() const;

        struct Data;
        std::unique_ptr<Data> data;
    };

    struct Budget {
        // Of the requestBudget() it answers.
        U64 serial = 0;
        SceneViewBudget::Camera camera;
        SceneViewBudget::Settings settings;
        SceneViewBudget::Result result;
        SceneDrawFilter::Budget filter;
        // What it was solved against.
        UnitsPtr units;
        // Of the forced rows it was solved with.
        U64 forcedGeneration = 0;
        BudgetBoxSet budgetBoxSet;
        // Of solve() with budgetFrom(), and of building budgetBoxSet.
        double solveMs = 0.;
        double boxesMs = 0.;
        // Of the instancers building budgetBoxSet placed afresh, and of those it took from the cache.
        std::size_t boxUnitsPlaced = 0;
        std::size_t boxUnitsReused = 0;
        // Of the requestBudget() it answers, of the start of its solve, and of its boxes done.
        std::chrono::steady_clock::time_point requestedAt;
        std::chrono::steady_clock::time_point solveStartedAt;
        std::chrono::steady_clock::time_point publishedAt;
    };

    struct BudgetBoxHit {
        // The gprim's, or the prototype's for an instance.
        PXR_NS::SdfPath path;
        bool isInstance = false;
        PXR_NS::SdfPath instancer;
        std::size_t instance = 0;
        PXR_NS::GfVec3d point;
    };

    using BudgetPtr = std::shared_ptr<const Budget>;

    // Without a lister the rows are boxedRows(). The units count the native reader's partitions
    // as nativeUnits() gives them, after the stage's.
    SceneDrawBoxes(const StageReader& reader,
                   const std::function<bool()>& shouldYield,
                   const std::function<void()>& published,
                   const RowLister& lister = RowLister(),
                   const NativeReader& native = NativeReader());

    ~SceneDrawBoxes();

    void setRules(const SceneDrawFilter::Rules& rules);
    // All shown until set. A change recounts the units and bounds every box again.
    void setPurposes(const Purposes& purposes);
    // The rows whose units the budget leaves alone, as SceneDrawStates::forcedRows() gives them.
    using ForcedRowsPtr = std::shared_ptr<const SceneDrawStates::ForcedRows>;
    void setForcedRows(const ForcedRowsPtr& forced);
    void setTime(double time);
    // loadVersion changes with every load or unload, version with every other edit.
    void setStageVersion(U64 version, U64 loadVersion = 0);
    // Off by default. Turning it on starts a pass; turning it off drops the units.
    void setCounting(bool counting);
    // Kept for the passes that read it; a camera change alone starts no pass, as counts never
    // depend on it.
    void setCamera(const Camera& camera);
    Camera getCamera() const;

    /**
     * @brief Solves a budget for camera once the units are in, and again whenever they change, until
     * cancelBudget() or stopBudget(). Turns counting on. Returns the serial the result will carry.
     */
    U64 requestBudget(const Camera& camera,
                      const SceneViewBudget::Settings& settings);
    // Drops a solve under way or to come and holds the published budget, as during a camera move.
    void cancelBudget();
    // As cancelBudget(), and the published budget goes too.
    void stopBudget();
    // Null with none.
    BudgetPtr getBudget() const;
    // Whether a budget answering serial or a later request was published within timeout.
    bool waitForBudget(U64 serial,
                       std::chrono::milliseconds timeout) const;
    // The lister now gives other rows for the same stage and rules.
    void relist();

    ListPtr getList() const;
    // Null until counting has published.
    UnitsPtr getUnits() const;
    // The counts dropped before they published, as a change of the stage or rules made them stale.
    U64 getCountsDiscarded() const;
    // The units read from the stage rather than taken from those kept of an earlier pass.
    U64 getUnitsComputed() const;
    // The solves dropped once started, by a request or a cancellation since.
    U64 getSolvesDiscarded() const;

    // The latest request.
    U64 getGeneration() const;
    // As Units::contentGeneration, of the latest request.
    U64 getContentGeneration() const { return _contentGeneration; }
    // As Units::drawnGeneration, of the latest request.
    U64 getDrawnGeneration() const;

    // Whether a complete list answering generation or a later request was published within timeout.
    bool waitForList(U64 generation,
                     std::chrono::milliseconds timeout) const;
    // As waitForList(), for the units.
    bool waitForUnits(U64 generation,
                      std::chrono::milliseconds timeout) const;

    /**
     * @brief One unit per partition of convert the rules draw, at its path under prefix: its world
     * box from its detail, and its faces as gprimFaces() counts the prim it becomes, a packed
     * primitive counting its embedded detail's. A point instancer partition is one unit carrying
     * its instances as a stage PointInstancer's does, so the budget weighs each copy apart and
     * its world box and faces are its drawn instances'. False, with units partial, once
     * cancelled() is true.
     */
    static bool nativeUnits(const GeoUsdConvert& convert,
                            const PXR_NS::SdfPath& prefix,
                            const SceneDrawFilter::Rules& rules,
                            const std::function<bool()>& cancelled,
                            std::vector<Unit>* units);

    // Faces as the budget counts them for one gprim's own geometry at time: a mesh's faces, a
    // curve's segments, a point cloud's points, and Storm's tessellation for an implicit surface.
    static U64 gprimFaces(const PXR_NS::UsdPrim& prim,
                          double time);

    /**
     * @brief Has the worker put the rows of its latest list in nearFirst() order for this view, and
     * again for each list it publishes after; the order is published as getOrder(). Callers hand it
     * a view the camera has rested at, so a moving camera costs no sorting.
     */
    void setOrderView(const PXR_NS::GfMatrix4d& viewProjection,
                      int width,
                      int height);

    // Empty until setOrderView() has been called and a list published.
    SceneDrawFilter::Order getOrder() const;

    // Whether an order of the latest list for the latest view was published within timeout.
    bool waitForOrder(std::chrono::milliseconds timeout) const;

    /**
     * @brief The pixels of a width x height view a box covers, by the screen rectangle of its corners.
     * One reaching behind the eye covers the whole view, as it is around the eye or next to it; a
     * marker, a pending box and one wholly behind the eye or off the view cover nothing.
     */
    static double screenArea(const Box& box,
                             const PXR_NS::GfMatrix4d& viewProjection,
                             int width,
                             int height);

    // The paths of list's boxes, the one covering most of the view first, then the nearer.
    static std::vector<PXR_NS::SdfPath> nearFirst(const List& list,
                                                  const PXR_NS::GfMatrix4d& viewProjection,
                                                  int width,
                                                  int height);

    // The boxes of list whose row waits says has prims yet to come, in list's order.
    static List unadmitted(const List& list,
                           const std::function<bool(const PXR_NS::SdfPath&)>& waits);

    /**
     * @brief The index in list of the box or marker nearest the eye under pixel, -1 for none, and
     * the point hit. viewProjection maps world space to clip space as GfMatrix4d does, row vectors
     * on the left; pixel counts from the top left of a width x height view. A box is hit through its
     * volume, at its near face; one around the eye is never hit, or it would take every click that
     * hits nothing nearer. A marker is hit within markerPixels of its centre on screen, there.
     */
    static int pick(const List& list,
                    const PXR_NS::GfMatrix4d& viewProjection,
                    int width,
                    int height,
                    const PXR_NS::GfVec2d& pixel,
                    double markerPixels,
                    PXR_NS::GfVec3d* point);

    /**
     * @brief What draws in place of what result takes out of units: a demoted gprim, every drawn
     * gprim of a native instance the budget hides some of, and each demoted or fractioned-out
     * instance. Culled ones get none. An instance whose bounding sphere spans under
     * kBudgetClusterNdc of the camera's view, as clip space measures it, joins a cluster instead.
     * False, with budgetBoxSet partial, as soon as stale() is true. With a cache, the instancers
     * unchanged since the build that made previous are copied from previous. Every row with a
     * twin among previous's rows is in rowCopies, clusters and gprims' too: those are rebuilt each
     * time, a cell merging the instances of all the instancers reaching it, yet most come out the
     * same and stand for most of the rows of a far view.
     */
    static const double kBudgetClusterNdc;
    static bool buildBudgetBoxes(const SceneViewBudget::Result& result,
                                 const std::vector<Unit>& units,
                                 const Camera& camera,
                                 const std::function<bool()>& stale,
                                 BudgetBoxSet* budgetBoxSet,
                                 BudgetBoxCache* cache = nullptr,
                                 const BudgetBoxSet* previous = nullptr);

    // Whether set's row copies can come from drawn, the set whose rows the buffer copied from has.
    static bool rowCopiesFrom(const BudgetBoxSet& set,
                              const BudgetBoxSet* drawn);

    // Of rows rows, from row on, the next ones not among copies to upload: [*first, *end), with
    // *first == rows once none are left.
    static void nextRowsToUpload(const std::vector<BudgetBoxRowCopy>& copies,
                                 std::size_t row,
                                 std::size_t rows,
                                 std::size_t* first,
                                 std::size_t* end);

    // The budget boxes standing for boxes, each as a demoted gprim's.
    static BudgetBoxSet gprimBudgetBoxes(std::vector<Box>&& boxes);

    /**
     * @brief The boxes of what a load brought in under root: one per gprim, PointInstancer and
     * unloaded payload the units pass would find there under rules at time, world space, a marker
     * for one without bounds. None when the rules hide root, or once cancelled() is true. A
     * PointInstancer is bounded by its authored extent alone. Needs the stage read lock.
     */
    static std::vector<Box> loadedBoxes(const PXR_NS::UsdPrim& root,
                                        const SceneDrawFilter::Rules& rules,
                                        const Purposes& purposes,
                                        double time,
                                        const std::function<bool()>& cancelled);

    /**
     * @brief The budget box nearest the eye under pixel, as pick() finds a box or marker; with markers,
     * each is hit as a marker at its box's centre.
     */
    static bool pickBudgetBox(const BudgetBoxSet& budgetBoxSet,
                              const PXR_NS::GfMatrix4d& viewProjection,
                              int width,
                              int height,
                              const PXR_NS::GfVec2d& pixel,
                              double markerPixels,
                              bool markers,
                              BudgetBoxHit* hit);

    enum BudgetRowShowEnum {
        eBudgetRowOffView,
        eBudgetRowDot,
        eBudgetRowWhole
    };

    /**
     * @brief How the viewer's budget box shader draws one of BudgetBoxSet::rows, at row: not at all
     * when no part of it can be in the view, as a dot of about a pixel when its box spans under
     * kBudgetBoxDotPixels of a width x height view, and whole otherwise. A row with a zero linear
     * part, or any row with asMarker, is a marker at its box's centre, its arms reaching
     * markerPixels, and never a dot. The shader makes the same decision per vertex; this is it for
     * a caller without GL.
     */
    static const double kBudgetBoxDotPixels;
    static BudgetRowShowEnum budgetRowShow(const float* row,
                                           const PXR_NS::GfMatrix4d& viewProjection,
                                           int width,
                                           int height,
                                           double markerPixels,
                                           bool asMarker);

    // By path. A row the stage lacks, or one under a row that hides it, is left out.
    static std::vector<PXR_NS::SdfPath> boxedRows(const PXR_NS::UsdStageRefPtr& stage,
                                                  const SceneDrawFilter::Rules& rules);

    /**
     * @brief The rows a stand-in for the whole drawn scene boxes. With byModel, every model prim
     * (kind component, assembly or group, as UsdModelAPI has it) the rules leave drawn, a BBox or
     * Hide row ending its branch; models nest, and so do their boxes. Without byModel, or on a
     * stage with no model, every drawn row with a rule, and the rows boxedRows() gives; with no rule
     * either, the top-level prims but Hidden ones. Instance proxies are not looked into.
     */
    static std::vector<PXR_NS::SdfPath> standInRows(const PXR_NS::UsdStageRefPtr& stage,
                                                    const SceneDrawFilter::Rules& rules,
                                                    bool byModel);

private:
    struct Request {
        SceneDrawFilter::Rules rules;
        Purposes purposes;
        double time = 0.;
        U64 generation = 0;
        U64 contentGeneration = 0;
        U64 drawnGeneration = 0;
        // As contentGeneration, but for a load or unload alone.
        U64 editGeneration = 0;
        bool counting = false;
    };

    struct Entry {
        Box box;
        bool varying = false;
        double time = 0.;
    };

    struct UnitEntry {
        Unit unit;
        bool varying = false;
        double time = 0.;
        // A PointInstancer whose bound and faces settleInstances() has still to take.
        bool settle = false;
        // Whether the prim, and an instancer's prototypes, were loaded as of loadVersion: a load
        // changes nothing else of a unit it leaves loaded or unloaded.
        bool loaded = false;
        U64 loadVersion = 0;
    };

    void run();
    void compute(const Request& request);
    // False when the pass was dropped.
    bool computeBoxes(const Request& request);
    // Drops what was read of another stage, or of this one before an edit, and sets the bounds'
    // time; a load or unload drops the boxes and bounds alone, as they may enclose what it changed.
    // Needs the stage read lock.
    void syncStage(const PXR_NS::UsdStageRefPtr& stage,
                   U64 version,
                   U64 loadVersion,
                   const Purposes& purposes,
                   double time);
    // Under the stage read lock, for a pass that reads the stage as it is now: false when an edit
    // since request drops the pass; otherwise a request that differs from the latest by loads alone
    // becomes the latest.
    bool followLoads(Request* request);
    // Whether the walk of a unit entry read before the latest load must read it again.
    bool unitEntryLoadStale(const PXR_NS::UsdPrim& prim,
                            UnitEntry* entry) const;
    Entry computeEntry(const PXR_NS::UsdPrim& prim,
                       double time);
    void publish(const Request& request,
                 std::vector<Box>&& boxes,
                 bool complete);
    // False when the pass was dropped.
    bool countUnits(const Request& request);
    UnitEntry computeUnit(const PXR_NS::UsdPrim& prim,
                          const Purposes& purposes,
                          double time);
    // Needs the stage read lock.
    void readInstances(const PXR_NS::UsdGeomPointInstancer& instancer,
                       const Purposes& purposes,
                       double time,
                       UnitEntry* entry);
    // Off the lock, solving a budget that falls due between chunks. False when the pass was
    // dropped.
    bool settleInstances(const Request& request,
                         Unit* unit);
    // Whether a budget is due, under _mutex: requested, with units that differ from the current
    // request by loads alone, which the filter holds back until a budget with them in is applied.
    bool budgetDue() const;
    void solveBudget();
    // units' with each unit's exempt set from forced; units' own without forced rows. Kept until
    // either changes.
    const std::vector<Unit>& exemptUnits(const UnitsPtr& units, const ForcedRowsPtr& forced, U64 forcedGeneration);
    void publishUnits(const Request& request,
                      std::vector<Unit>&& units,
                      std::size_t nativeCount,
                      double countMs,
                      double countReadMs);

    SceneDrawBoxes(const SceneDrawBoxes&) = delete;
    SceneDrawBoxes& operator=(const SceneDrawBoxes&) = delete;

    const StageReader _reader;
    const std::function<bool()> _shouldYield;
    const std::function<void()> _published;
    const RowLister _lister;
    const NativeReader _native;

    mutable std::mutex _mutex;
    mutable std::condition_variable _changed;
    SceneDrawFilter::Rules _rules;
    Purposes _purposes;
    ForcedRowsPtr _forced;
    U64 _forcedGeneration = 0;
    double _time = 0.;
    U64 _stageVersion = 0;
    U64 _loadVersion = 0;
    bool _counting = false;
    Camera _camera;
    U64 _generation = 0;
    U64 _drawnGeneration = 0;
    U64 _taken = 0;
    bool _hasOrderView = false;
    PXR_NS::GfMatrix4d _orderViewProjection;
    int _orderWidth = 0;
    int _orderHeight = 0;
    // Counts changes of the list or the view; the order answers _orderMade of them.
    U64 _orderWanted = 0;
    U64 _orderMade = 0;
    SceneDrawFilter::Order _order;
    std::atomic<U64> _contentGeneration { 0 };
    std::atomic<U64> _editGeneration { 0 };
    std::atomic<U64> _countsDiscarded { 0 };
    std::atomic<U64> _solvesDiscarded { 0 };
    // The worker's alone.
    SceneViewBudget::Cache _solveCache;
    BudgetBoxCache _boxCache;
    std::atomic<U64> _unitsComputed { 0 };
    std::atomic<bool> _quit { false };
    ListPtr _list;
    UnitsPtr _units;
    U64 _budgetSerial = 0;
    bool _budgetPending = false;
    // Requested and neither cancelled nor stopped, so new units are solved again.
    bool _budgetLive = false;
    Camera _budgetCamera;
    SceneViewBudget::Settings _budgetSettings;
    std::chrono::steady_clock::time_point _budgetRequestedAt;
    BudgetPtr _budget;

    // The worker's own.
    std::unordered_map<PXR_NS::SdfPath, Entry, PXR_NS::SdfPath::Hash> _entries;
    // Kept for every unit read since the stage's last edit, so that rules bringing back what others
    // took away, and loads elsewhere, do not read it again.
    std::unordered_map<PXR_NS::SdfPath, UnitEntry, PXR_NS::SdfPath::Hash> _unitEntries;
    std::unique_ptr<PXR_NS::UsdGeomBBoxCache> _bboxCache;
    std::unordered_map<PXR_NS::SdfPath, bool, PXR_NS::SdfPath::Hash> _forcedPaths;
    U64 _forcedPathsGeneration = 0;
    UnitsPtr _exemptSource;
    std::vector<Unit> _exemptUnits;
    const void* _entriesStage = nullptr;
    U64 _entriesVersion = 0;
    U64 _entriesLoadVersion = 0;
    Purposes _entriesPurposes;
    // The units of the native geometry last counted, and what they were counted from.
    std::weak_ptr<const GeoUsdConvert> _nativeConvert;
    PXR_NS::SdfPath _nativePrefix;
    SceneDrawFilter::Rules _nativeRules;
    std::vector<Unit> _nativeUnits;

    std::thread _thread;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SCENEDRAWBOXES_H
