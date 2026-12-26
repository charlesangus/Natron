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

#ifndef Engine_OverlayPointMap_h
#define Engine_OverlayPointMap_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/RectD.h"
#include "Engine/Transform.h"
#include "Engine/ViewIdx.h"
#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Mapping overlay points through the nodes between the node that owns an overlay and the
 * node the viewer shows. All points are canonical coordinates.
 *
 * A forward map takes a point in an input's space to the node's output space, which is where an
 * upstream overlay must be drawn. An inverse map takes an output point back to the input, which is
 * what a pen event over the viewer needs.
 **/
namespace OverlayPointMap {
enum Direction {
    eDirectionForward,
    eDirectionInverse,
};

enum Result {
    eMapped,
    // The point is unchanged: the node does not move pixels between this input and its output.
    eIdentity,
    // The point has no image under this map (outside a lens domain, a singular matrix, a failed
    // numeric inverse). Polylines break there.
    eUnmappable,
    // The map depends on an image still being fetched; the node emits overlayMapChanged when it
    // is ready.
    ePending,
};

enum Kind {
    eKindNone,
    eKindMatrix,
    eKindNonLinear,
};

typedef std::function<Result(const Point& in, Point* out)> PointFn;

inline bool
isUsable(Result r)
{
    return (r == eMapped) || (r == eIdentity);
}

Direction opposite(Direction direction);

/**
 * @brief Applies a 3x3 homogeneous matrix. Unmappable where the point lands at infinity or the
 * result is not finite.
 **/
Result applyMatrix(const Transform::Matrix3x3& m, const Point& in, Point* out);

struct InvertOptions {
    int maxIterations = 20;
    // Convergence threshold on the residual |fn(p) - target|, in canonical units.
    double tolerance = 1e-6;
    // When Newton from the seed fails, the best point of a grid over this region at this step
    // seeds a second attempt. An empty region skips the fallback.
    RectD seedRegion;
    double seedStep = 0.;
};

/**
 * @brief The number of chain point evaluations (PreparedOverlayMapChain::mapPoint calls) this
 * thread has made; a caller reads it before and after its work on one thread for the difference.
 **/
unsigned long long threadEvaluations();

/**
 * @brief Finds p with fn(p) = target by damped Newton with a central-difference Jacobian, starting
 * at seed. Pending if fn is pending, unmappable when no attempt converges.
 **/
Result invertNumerically(const PointFn& fn, const Point& target, const Point& seed, Point* out, const InvertOptions& options = InvertOptions());

/**
 * @brief Row-major points over region from (x1, y1) to (x2, y2) inclusive, step apart, the last
 * row and column clamped onto the far edges.
 **/
std::vector<Point> sampleGrid(const RectD& region, double step);

/**
 * @brief Maps a polyline through fn into runs of mapped points, subdividing each segment until the
 * mapped midpoint lies within tolerancePx of the mapped chord, to a depth of 8. viewportScale is
 * screen pixels per canonical unit of the mapped space. A run ends at an unmappable sample.
 * Vertices that a chord through their neighbours passes within a sixteenth of the tolerance, as
 * scaled by the map's magnification across the chord, are not sampled, so a finely tessellated
 * curve costs what its shape needs.
 * seededFn receives the previous sample's mapped point as a seed for numeric inverses.
 **/
typedef std::function<Result(const Point& in, const Point& seed, Point* out)> SeededPointFn;

Result mapPolyline(const SeededPointFn& fn,
                   const std::vector<Point>& points,
                   bool closed,
                   double tolerancePx,
                   double viewportScale,
                   std::vector<std::vector<Point>>* runs);

/**
 * @brief A regular grid over region holding, at each cell, the value of the scattered sample that
 * fell nearest its centre, for seeding the numeric inverse of a map known only forward. fillHoles()
 * gives every empty cell its nearest filled neighbour's value.
 **/
class SeedGrid {
public:
    SeedGrid(const RectD& region, int nx, int ny);

    void add(const Point& at, const Point& value);

    // False when aborted, polled now and then, ended it early.
    bool fillHoles(const std::function<bool()>& aborted = std::function<bool()>());

    // The value of the cell under at, clamped onto the grid; false while the grid is empty.
    bool lookup(const Point& at, Point* value) const;

private:
    bool cellOf(const Point& at, bool clamp, int* i, int* j) const;

    RectD _region;
    int _nx;
    int _ny;
    std::vector<Point> _values;
    std::vector<double> _distances;
    bool _any = false;
};

/**
 * @brief One node's map between an input and its output, worked out for one time and view so that
 * mapping a point reads no knob and fetches nothing. Immutable once made, so any number of threads
 * map through it at once.
 **/
class PreparedLeg {
public:
    virtual ~PreparedLeg() { }

    /**
     * @brief The map mapOverlayPoint applies, with its results. On entry *out holds a seed for
     * numeric inverses.
     **/
    virtual Result map(Direction direction, const Point& in, Point* out) const = 0;

    /**
     * @brief False while the map waits on an image, or could not get one. Such a leg serves one
     * mapping and is prepared again for the next: the image arriving does not change the node's
     * hash, which keys prepared legs.
     **/
    virtual bool settled() const
    {
        return true;
    }

    // How the leg maps, for the overlay probe: "map" unless the node says otherwise.
    virtual const char* kind() const
    {
        return "map";
    }
};

typedef std::shared_ptr<const PreparedLeg> PreparedLegConstPtr;

typedef std::function<Result(Direction direction, const Point& in, Point* out)> LegFn;

/**
 * @brief A leg mapping through fn, which owns everything it reads and is safe to call from several
 * threads at once.
 **/
PreparedLegConstPtr makePreparedLeg(const LegFn& fn, bool settled = true, const char* kind = "map");

// A leg moving no point: every mapping is eIdentity.
PreparedLegConstPtr identityLeg();

// A leg answering result for every point, as a map that cannot be made answers.
PreparedLegConstPtr resultLeg(Result result, bool settled);

// A leg applying forward, or its inverse; unmappable both ways when forward is singular.
PreparedLegConstPtr matrixLeg(const Transform::Matrix3x3& forward);

struct Leg {
    EffectInstanceWPtr effect;
    int inputNb = 0;
    Direction direction = eDirectionForward;
    // With timed, the leg maps at time whatever time the chain is mapped at.
    bool timed = false;
    double time = 0.;
};

/**
 * @brief The legs of a chain prepared for one time and view. A leg whose node has no prepared form
 * calls the node per point. Immutable, so any number of threads map through it at once.
 **/
class PreparedOverlayMapChain {
public:
    /**
     * @brief As OverlayMapChain::mapPoint. With pendingLegs, a pending leg moves no point instead
     * of making the whole result pending, and sets *pendingLegs; an overlay then draws and takes
     * events through the legs that are ready.
     **/
    Result mapPoint(const Point& in, Point* out, std::vector<Point>* seeds = 0, bool* pendingLegs = 0) const;

    // As OverlayMapChain::mapPolyline, with pendingLegs as in mapPoint.
    Result mapPolyline(const std::vector<Point>& points,
                       bool closed,
                       double tolerancePx,
                       double viewportScale,
                       std::vector<std::vector<Point>>* runs,
                       bool* pendingLegs = 0) const;

    std::size_t legCount() const
    {
        return _steps.size();
    }

    // Whether every leg is settled, and so whether the chain may be kept for later mappings.
    bool settled() const;

private:
    friend class OverlayMapChain;

    struct Step {
        EffectInstanceWPtr effect;
        int inputNb = 0;
        Direction direction = eDirectionForward;
        double time = 0.;
        ViewIdx view;
        // Null where the node has no prepared form.
        PreparedLegConstPtr leg;
    };

    Result mapStep(const Step& step, const Point& in, const Point* seed, Point* out) const;

    std::vector<Step> _steps;
};

typedef std::shared_ptr<const PreparedOverlayMapChain> PreparedOverlayMapChainConstPtr;

// What one prepare() did, for the overlay probe.
struct PrepareStats {
    struct LegStat {
        std::string node;
        // The leg's PreparedLeg::kind().
        const char* kind = "map";
        // False when the leg came from the cache.
        bool fresh = false;
        bool settled = true;
        double ms = 0.;
    };

    // True when the whole chain came from the cache.
    bool chainCached = false;
    double totalMs = 0.;
    std::vector<LegStat> legs;
};

/**
 * @brief The legs between an overlay's node and the viewed node, applied in order. A forward chain
 * lists the nodes from upstream to downstream; an inverse chain lists them downstream first.
 **/
class OverlayMapChain {
public:
    OverlayMapChain();

    void append(const EffectInstancePtr& effect, int inputNb, Direction direction);

    // A leg that maps at time whatever time the chain is mapped at.
    void append(const EffectInstancePtr& effect, int inputNb, Direction direction, double time);

    const std::vector<Leg>& legs() const
    {
        return _legs;
    }

    bool empty() const
    {
        return _legs.empty();
    }

    // The same legs reversed and each leg's direction flipped. It shares this chain's prepared legs.
    OverlayMapChain inverted() const;

    /**
     * @brief Identifies the legs and what their maps are made from: each node's hash, which any
     * knob or upstream edit moves, its input, direction and own time. 0 when a node is gone.
     **/
    U64 hash() const;

    /**
     * @brief The legs prepared for time and view, kept while the hash and every leg's time stay
     * the same, and shared with the chains copied from this one. The first caller prepares them on
     * its thread while any other waits for them. A settled leg is also kept on its own, by its
     * node's hash, input and time, while the chain holds an unsettled one. Null when a node is
     * gone. stats, when given, says what was prepared and how long it took.
     **/
    PreparedOverlayMapChainConstPtr prepare(double time, ViewIdx view, PrepareStats* stats = 0) const;

    /**
     * @brief Called once another thread's prepare ends: with what it prepared when it prepared the
     * same chain at the same time and view (null when a node is gone), else with retry set, and the
     * caller should prepare again.
     **/
    typedef std::function<void(const PreparedOverlayMapChainConstPtr& prepared, bool retry)> PreparedFn;

    /**
     * @brief As prepare(), but where another thread is preparing, returns null at once with *deferred
     * set, and calls then from a pool job once that thread is done. A pool job uses it so that it
     * does not hold a pool thread while waiting: the leg being prepared may want every pool thread
     * for itself.
     **/
    PreparedOverlayMapChainConstPtr prepareOrDefer(double time,
                                                   ViewIdx view,
                                                   PrepareStats* stats,
                                                   const PreparedFn& then,
                                                   bool* deferred) const;

    /**
     * @brief The legs as last prepared for time and view, or null when they never were or the hash
     * or a leg's time moved since. With anyHash, the legs last prepared at time and view whatever
     * the hash was then. Prepares nothing and never waits for a thread preparing them, so the GUI
     * thread may call it. The chain may hold unsettled legs.
     **/
    PreparedOverlayMapChainConstPtr preparedIfReady(double time, ViewIdx view, bool anyHash = false) const;

    // The same nodes, inputs, directions and leg times as other, in the same order.
    bool sameLegs(const OverlayMapChain& other) const;

    /**
     * @brief Prepares the legs for time and view on the pool, unless they are prepared already or
     * a thread prepares this chain; preparedIfReady() then gives them.
     **/
    void prepareInBackground(double time, ViewIdx view) const;

    // A thread prepares this chain or one copied from it, or prepareInBackground() is about to.
    bool isPreparing() const;

    /**
     * @brief Folds in through every leg. A pending leg passes the point through unchanged so the
     * remaining legs still start their own fetches, and the whole result is pending; an
     * unmappable leg ends the fold. seeds, when given, holds one seed per leg and receives each
     * leg's output. Goes through prepare(), so a caller mapping many points prepares once and maps
     * through the result instead.
     **/
    Result mapPoint(double time, ViewIdx view, const Point& in, Point* out, std::vector<Point>* seeds = 0) const;

    Result mapPolyline(double time,
                       ViewIdx view,
                       const std::vector<Point>& points,
                       bool closed,
                       double tolerancePx,
                       double viewportScale,
                       std::vector<std::vector<Point>>* runs) const;

private:
    // The legs prepared at one time and view, in the order of the chain this one was inverted
    // from, if any, so that a chain and its inverse share them.
    struct PreparedCache {
        std::mutex mutex;
        // Under mutex: whether a thread prepares, so concurrent callers prepare once, and the
        // callers of prepareOrDefer waiting on it; prepared wakes the callers of prepare().
        bool preparing = false;
        bool backgroundQueued = false;
        std::condition_variable prepared;
        struct Waiter {
            U64 hash = 0;
            std::vector<double> times;
            int view = 0;
            int orientation = 0;
            PreparedFn then;
        };
        std::vector<Waiter> waiters;
        U64 hash = 0;
        std::vector<double> times;
        ViewIdx view;
        std::vector<PreparedLegConstPtr> legs;
        // Settled legs by position in appended order, kept when another leg is still unsettled so
        // that a leg waiting on its image does not make the others be prepared again.
        struct LegSlot {
            U64 hash = 0;
            double time = 0.;
            int view = -1;
            PreparedLegConstPtr leg;
        };
        std::vector<LegSlot> legSlots;
        // Per orientation: as appended, and inverted.
        PreparedOverlayMapChainConstPtr chains[2];
        // The last legs prepared while one was unsettled, which are never cached above.
        U64 unsettledHash = 0;
        std::vector<double> unsettledTimes;
        int unsettledView = -1;
        std::vector<PreparedLegConstPtr> unsettledLegs;
    };

    // The hash of the legs in their appended order and directions.
    U64 appendedHash() const;

    // The chain over legs, given in appended order with their times.
    PreparedOverlayMapChainConstPtr chainOf(const std::vector<PreparedLegConstPtr>& legs,
                                            const std::vector<double>& times,
                                            ViewIdx view) const;

    // Prepares the legs the cache lacks and caches the chain when settled. Null when a node is gone.
    PreparedOverlayMapChainConstPtr prepareLegs(ViewIdx view,
                                                U64 hash,
                                                const std::vector<double>& times,
                                                PrepareStats* stats) const;

    // prepare() when then is null, else prepareOrDefer().
    PreparedOverlayMapChainConstPtr prepareImpl(double time,
                                                ViewIdx view,
                                                PrepareStats* stats,
                                                const PreparedFn* then,
                                                bool* deferred) const;

    std::vector<Leg> _legs;
    // Whether _legs are the appended legs reversed and flipped.
    bool _inverted = false;
    std::shared_ptr<PreparedCache> _cache;
};

// How many legs OverlayMapChain::prepare has asked their nodes to prepare, for tests.
unsigned long long preparedLegCount();

/**
 * @brief Seeds for mapping a viewer point back through inverse, the inverted forward chain, to
 * near source, a point of the overlay's space: one per inverse leg, each the point that leg should
 * land on, from mapping source through forward leg by leg. Pending legs pass the point through.
 * False when source has no image through forward.
 **/
bool inverseSeedsFrom(const PreparedOverlayMapChain& forward, const Point& source, std::vector<Point>* inverseSeeds);

/**
 * @brief Maps target back through inverse once per seed set (as inverseSeedsFrom makes, or as a
 * previous call returned in seeds), plus once unseeded, and keeps the usable preimage nearest
 * reference when there is one, else the first. Where a warp folds, several preimages exist and
 * the seed picks which one a leg finds. Pending legs move no point and set *pendingLegs. On
 * success *seeds holds the chosen mapping's per-leg results, the seeds for the next event.
 **/
Result invertPoint(const PreparedOverlayMapChain& inverse,
                   const Point& target,
                   const std::vector<std::vector<Point>>& seedSets,
                   const Point* reference,
                   Point* out,
                   std::vector<Point>* seeds,
                   bool* pendingLegs);

/**
 * @brief The overlay space's canonical units per screen pixel along x and y at target, from
 * central differences of inverse over one screen pixel, which is pixelX by pixelY canonical
 * units of the viewed space: each is the reach along that axis of the preimage of a one-pixel
 * circle, so hit tolerances stay one pixel on screen however the chain stretches. A side that
 * does not map falls back to a one-sided difference. False when an axis has neither.
 **/
bool inversePixelScale(const PreparedOverlayMapChain& inverse,
                       const Point& target,
                       const std::vector<Point>& seeds,
                       double pixelX,
                       double pixelY,
                       double* scaleX,
                       double* scaleY);

/**
 * @brief A world-space point on the surfaces a surface leg maps onto, and where it lies on them:
 * the triangle of the leg's hierarchy and the weights of that triangle's second and third
 * corners, -1 when unknown.
 **/
struct SurfacePoint {
    double x = 0.;
    double y = 0.;
    double z = 0.;
    int triangle = -1;
    double u = 0.;
    double v = 0.;
};

// The world-space ray origin + t dir, t >= 0, or the whole line when line is set, as an
// orthographic camera sees along.
struct SurfaceRay {
    double origin[3] = { 0., 0., 0. };
    double dir[3] = { 0., 0., -1. };
    bool line = false;
};

/**
 * @brief A multi-valued leg from an image to the surfaces showing it, by projection or texture
 * coordinates, worked out for one time as PreparedLeg is. Immutable, so any number of threads
 * map through it at once.
 **/
class PreparedSurfaceLeg {
public:
    virtual ~PreparedSurfaceLeg() { }

    /**
     * @brief Every surface point showing the image's canonical point in, the one nearest the
     * projector first. Unmappable when it shows nowhere.
     **/
    virtual Result toSurface(const Point& in, std::vector<SurfacePoint>* out) const = 0;

    // The canonical image point a surface point shows.
    virtual Result fromSurface(const SurfacePoint& in, Point* out) const = 0;

    // The first point along ray where the leg's surfaces show the image.
    virtual Result pick(const SurfaceRay& ray, SurfacePoint* out) const = 0;

    // As PreparedLeg::settled().
    virtual bool settled() const
    {
        return true;
    }

    // Whether toSurface() gives a single point nearest a projector first; texture coordinates
    // show every point they repeat at alike.
    virtual bool firstIsNearest() const
    {
        return true;
    }
};

typedef std::shared_ptr<const PreparedSurfaceLeg> PreparedSurfaceLegConstPtr;

/**
 * @brief A leg from world space to a camera's 2D output, such as a render's, and back along the
 * camera's rays. Immutable.
 **/
class PreparedViewLeg {
public:
    virtual ~PreparedViewLeg() { }

    /**
     * @brief The canonical output point showing in; *hidden is whether other surfaces stand
     * between it and the camera.
     **/
    virtual Result project(const SurfacePoint& in, Point* out, bool* hidden) const = 0;

    // The camera's ray through the canonical output point in.
    virtual Result ray(const Point& in, SurfaceRay* out) const = 0;

    virtual bool settled() const
    {
        return true;
    }
};

typedef std::shared_ptr<const PreparedViewLeg> PreparedViewLegConstPtr;

// Legs answering result for every point.
PreparedSurfaceLegConstPtr resultSurfaceLeg(Result result, bool settled);
PreparedViewLegConstPtr resultViewLeg(Result result, bool settled);

// One image of an overlay point in a view. nearest: the surface point nearest the projector, or
// any when the surface leg has none (PreparedSurfaceLeg::firstIsNearest()).
struct ViewPoint {
    Point point;
    bool hidden = false;
    bool nearest = true;
};

/**
 * @brief An overlay mapped onto the surfaces its image is projected or textured onto, and from
 * them into a view's 2D output: before maps the overlay's space into the image the surface leg
 * reads, after maps the view's output into the viewed node's space. Immutable.
 **/
class PreparedSurfacePath {
public:
    // A 2D part of the path: through chain when set (and back through inverse), else matrix.
    struct Part {
        Transform::Matrix3x3 matrix;
        PreparedOverlayMapChainConstPtr chain;
        PreparedOverlayMapChainConstPtr inverse;
    };

    PreparedSurfacePath(const Part& before,
                        const PreparedSurfaceLegConstPtr& surface,
                        const PreparedViewLegConstPtr& view,
                        const Part& after);

    // Through before and the surface leg: the overlay point's world points.
    Result mapToSurface(const Point& in, std::vector<SurfacePoint>* out) const;

    // On through the view leg and after: every image of in in the viewed node's space.
    Result mapPoint(const Point& in, std::vector<ViewPoint>* out) const;

    // One surface point mapToSurface() gave, on through the view leg and after.
    Result viewPoint(const SurfacePoint& in, ViewPoint* out) const;

    // A viewed point back to the overlay's space, through the surface the view's ray meets first.
    Result invertPoint(const Point& target, Point* out) const;

    // A world ray, as a 3D view's pick ray, back to the overlay's space.
    Result invertRay(const SurfaceRay& ray, Point* out) const;

    bool hasView() const
    {
        return bool(_view);
    }

    // Whether every leg is settled, and so whether the path may be kept for later mappings.
    bool settled() const;

    // As PreparedSurfaceLeg::firstIsNearest() of the surface leg.
    bool firstIsNearest() const
    {
        return _surface->firstIsNearest();
    }

private:
    static Result applyForward(const Part& part, const Point& in, Point* out);
    static Result applyInverse(const Part& part, const Point& in, Point* out);

    Part _before;
    PreparedSurfaceLegConstPtr _surface;
    PreparedViewLegConstPtr _view;
    Part _after;
};

typedef std::shared_ptr<const PreparedSurfacePath> PreparedSurfacePathConstPtr;
} // namespace OverlayPointMap

NATRON_NAMESPACE_EXIT

#endif // Engine_OverlayPointMap_h
