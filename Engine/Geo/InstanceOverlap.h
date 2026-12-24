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

#ifndef Engine_Geo_InstanceOverlap_h
#define Engine_Geo_InstanceOverlap_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Finds instances whose shapes overlap and either removes the losers or pushes instances
 * apart. Each instance is a prototype shape placed by a position and a linear map; the shapes of
 * every prototype are built once, when the InstanceOverlap is constructed, and run() may then be
 * called any number of times, from any number of threads, on different instance sets.
 *
 * Shapes:
 * - Oriented Box: the prototype bounds under the instance's linear map, tested by separating axes.
 * - Sphere: the prototype's bounding sphere (about the bounds centre, through its farthest point,
 *   or the bounds corners without points) scaled by the largest stretch of the linear map.
 * - Footprint: a circle in the plane normal to the up axis around the instance's shape centre,
 *   through the farthest projected point of the transformed prototype; height is ignored.
 * - Convex Hull: the convex hull of the prototype points (of the bounds corners without points),
 *   tested by GJK distance. A hull of more than kMaxHullVertices vertices is reduced to that many
 *   of its vertices, and the largest distance of a dropped vertex from the reduced hull is added
 *   to the distance threshold: an overlap is never missed, and hulls that come closer than that
 *   distance (under the instance's stretch) may count as overlapping. It is about two percent of
 *   the radius for a dense scanned rock and at most about five percent for a smooth round shape.
 *   Footprints use the reduced hull and distance too.
 *
 * Two instances overlap when their shapes come closer than the padding. Boxes, spheres and
 * footprints are grown by half the padding on every side for that; hulls compare their GJK
 * distance with it. Touching boxes, spheres and footprints do not overlap; touching hulls do.
 *
 * A prototype with empty or non-finite bounds, an instance whose prototype number is out of range,
 * whose linear map is all zero (a scale of 0) or holds a non-finite value, or whose position is
 * not finite never collides, never moves and is always kept.
 *
 * Broad phase bins the instances by size into levels a factor of two apart, each with its own
 * uniform grid, so a few large shapes among many small ones cost no more than their own
 * neighbours; the cost is near linear in the instance count for even densities whatever the
 * spread of sizes. Results depend only on the inputs and the seed, never on the number of threads.
 **/
class InstanceOverlap {
public:
    typedef std::array<double, 3> Vec3;
    // Row major, applied to column vectors: world = position + linear * local.
    typedef std::array<double, 9> Mat3;

    static constexpr std::size_t kMaxHullVertices = 128;

    enum class Shape {
        OrientedBox,
        Sphere,
        Footprint,
        ConvexHull,
    };

    enum class UpAxis {
        X,
        Y,
        Z,
    };

    enum class Mode {
        Remove,
        Push,
    };

    enum class Priority {
        // An order drawn from the seed.
        Random,
        // Smallest priority value first; NaN values come last.
        Ascending,
        // Largest priority value first; NaN values come last.
        Descending,
    };

    enum class LeftoverAction {
        Remove,
        Keep,
    };

    struct Prototype {
        // Empty when any component of boundsMin is above boundsMax.
        Vec3 boundsMin { 1., 1., 1. };
        Vec3 boundsMax { 0., 0., 0. };
        // Optional local points, used by Sphere, Footprint and Convex Hull; the bounds corners stand
        // in for them when there are none.
        std::vector<Vec3> points;

        /** @brief A prototype bounded by its finite points, which it keeps. */
        static Prototype fromPoints(std::vector<Vec3> points);
    };

    struct Instance {
        Vec3 position { 0., 0., 0. };
        Mat3 linear { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
        std::uint32_t prototype = 0;

        /**
         * @brief rotation(orient) * diag(scale * pscale), with orient stored x, y, z, w and
         * normalised first; a zero quaternion is the identity.
         **/
        static Instance fromOrientScale(const Vec3& position,
                                        const std::array<double, 4>& orient,
                                        const Vec3& scale,
                                        double pscale,
                                        std::uint32_t prototype);
    };

    struct SurfacePoint {
        Vec3 position { 0., 0., 0. };
        // Either sign; need not be normalised. Zero or non-finite when there is no surface there.
        Vec3 normal { 0., 0., 0. };
    };

    /**
     * @brief Moves a pushed instance's position back onto a surface: called with the instance
     * number and a position, returns the position to use and the surface normal there. Called
     * concurrently from several threads: once for every colliding instance at its input position
     * before the first Push iteration, where only the normal is used, then for the instances each
     * iteration moved.
     **/
    typedef std::function<SurfacePoint(std::size_t instance, const Vec3& position)> Reproject;

    struct Options {
        // World units.
        double padding = 0.;
        Mode mode = Mode::Remove;
        Priority priority = Priority::Random;
        // One per instance when priority is Ascending or Descending; unused for Random.
        std::span<const double> priorityValues;
        std::uint32_t seed = 0;
        int iterations = 10;
        LeftoverAction leftoverAction = LeftoverAction::Remove;
        // Optional; Push leaves instances where the separation put them without it.
        Reproject reproject;
        // World units. Push separates pairs this much beyond touching, and a pair overlapping by no
        // more than this after the last iteration is not a leftover.
        double tolerance = 1e-6;
        // 0 uses the current task's thread budget, or every thread of the global pool outside a task.
        int maxThreads = 0;
        // Optional; polled between batches of work, and run() returns early with aborted set.
        std::function<bool()> abortRequested;
    };

    struct Result {
        // One per instance: 1 when the instance is removed.
        std::vector<std::uint8_t> removed;
        // One per instance: 1 when Push moved the instance, removed or not.
        std::vector<std::uint8_t> moved;
        // One per instance: the input positions after Push and re-projection.
        std::vector<Vec3> positions;
        // Ascending numbers of the instances still overlapping another after the last Push
        // iteration, whether the Leftover Action removed them or kept them. Empty for Remove.
        std::vector<std::uint32_t> leftovers;
        int iterationsRun = 0;
        // How many pairs passed to the bounding-sphere test, a measure of the broad-phase cost.
        std::uint64_t pairsTested = 0;
        // When set, the other members hold no result.
        bool aborted = false;
    };

    InstanceOverlap(std::span<const Prototype> prototypes,
                    Shape shape = Shape::OrientedBox,
                    UpAxis upAxis = UpAxis::Y);
    ~InstanceOverlap();

    InstanceOverlap(const InstanceOverlap&) = delete;
    InstanceOverlap& operator=(const InstanceOverlap&) = delete;

    Shape shape() const
    {
        return _shape;
    }

    UpAxis upAxis() const
    {
        return _upAxis;
    }

    std::size_t prototypeCount() const;

    /**
     * @brief Remove keeps instances in priority order, dropping each one that overlaps an
     * instance already kept, so a removed instance always overlaps a kept one ahead of it.
     *
     * Push moves every overlapping pair apart along its contact normal by half the overlap each,
     * all pairs at once, then re-projects the moved instances, for at most Iterations rounds or
     * until nothing overlaps. Pairs whose centres coincide separate along a direction drawn from
     * the seed. With a reproject callback the separation of a pair stays in the plane normal to
     * the mean of the two instances' surface normals, and its length is what separates the pair
     * along that plane (see contact()); a pair where neither instance has a normal separates in 3D.
     * The instances still overlapping afterwards are the leftovers: Leftover Action Remove keeps
     * them by priority as Remove does, Keep keeps them all.
     *
     * Throws std::invalid_argument when priorityValues does not hold one value per instance for
     * an attribute priority, or when there are 2^32 or more instances.
     **/
    Result run(std::span<const Instance> instances,
               const Options& options) const;

    /** @brief Whether two instances overlap under @p padding. */
    bool overlaps(const Instance& a,
                  const Instance& b,
                  double padding = 0.) const;

    /**
     * @brief Whether two instances overlap under @p padding and, when they do, the unit
     * direction @p normal to move @p b along (and @p a against) and the total distance @p depth
     * that separates them. Boxes give the least separation over their separating axes; hulls the
     * least over their face normals and the centre-to-centre direction, which always separates
     * them but may exceed the least. Coincident centres separate along a direction drawn from
     * @p seed.
     *
     * A non-zero @p surfaceNormal keeps @p normal in the plane normal to it, and @p depth is then
     * the distance along @p normal that separates the pair: for boxes the least over the separating
     * axes of overlap / |axis component in the plane|, axes nearly parallel to the surface normal
     * left out; for spheres along the in-plane part of the centre offset; for hulls the least
     * translation within the plane, short of exact only where hulls fall back to face normals as
     * above. Footprints move along their circle plane, the step lifted into the surface plane so
     * that its part in the circle plane is the overlap, unless the surface is nearly vertical.
     **/
    bool contact(const Instance& a,
                 const Instance& b,
                 double padding,
                 Vec3& normal,
                 double& depth,
                 std::uint32_t seed = 0,
                 const Vec3& surfaceNormal = Vec3 { 0., 0., 0. }) const;

private:
    struct PrototypeShape;
    class Solver;

    Shape _shape;
    UpAxis _upAxis;
    std::vector<PrototypeShape> _prototypes;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_InstanceOverlap_h
