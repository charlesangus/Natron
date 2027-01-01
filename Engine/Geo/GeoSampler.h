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

#ifndef Engine_Geo_GeoSampler_h
#define Engine_Geo_GeoSampler_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <span>
#include <vector>

#include "Global/GlobalDefines.h"

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

typedef std::array<double, 3> GeoSampleVec3;

/**
 * @brief The triangles covering a polygon, as corner indices into @p corners turning the way the
 * polygon does: a fan from the first corner when the polygon is convex, otherwise geoEarClip() on
 * the polygon's plane, so concave polygons and polygons with holes bridged in by zero-width cuts
 * are covered exactly once. The same corners always give the same triangles.
 **/
std::vector<std::array<std::size_t, 3>> geoPolygonTriangles(std::span<const GeoSampleVec3> corners);

/**
 * @brief A triangle of a polygon's triangulation (geoPolygonTriangles()), its corners in the order
 * the polygon turns.
 **/
struct GeoSampleTriangle {
    GeoOffset primitive = 0;
    GeoIndex primitiveIndex = 0;
    // The triangle's place in its polygon's triangulation.
    int triangleIndex = 0;
    std::array<GeoOffset, 3> vertices {};
    std::array<GeoOffset, 3> points {};
    std::array<GeoSampleVec3, 3> p {};
};

/** @brief A segment of a polyline, from vertices[0] to vertices[1]. */
struct GeoSampleSegment {
    GeoOffset primitive = 0;
    GeoIndex primitiveIndex = 0;
    // The segment's place along its polyline.
    int segmentIndex = 0;
    std::array<GeoOffset, 2> vertices {};
    std::array<GeoOffset, 2> points {};
    std::array<GeoSampleVec3, 2> p {};
};

/**
 * @brief Picks among elements in proportion to their weights: element i owns the interval of
 * [0, total()) from the sum of the weights before it to that sum plus its own.
 **/
class GeoWeightedPick {
public:
    /** @brief Replaces the weights; a weight that is not positive counts as 0. */
    void assign(std::span<const double> weights);

    double total() const
    {
        return _total;
    }

    bool empty() const
    {
        return !(_total > 0.);
    }

    /** @brief The element owning pick, a value in [0, total()); the last element for pick >= total(). */
    std::size_t find(double pick) const WARN_UNUSED_RETURN;

private:
    std::vector<double> _cumulative;
    double _total = 0.;
};

/**
 * @brief Samples the surface of the live polygons of a detail, area-weighted by default. Polygons
 * are split into triangles by geoPolygonTriangles(); triangles with no area are left out.
 **/
class GeoSurfaceSampler {
public:
    /** @brief The polygons whose primitive offset is set in selected, or every polygon when it is null. */
    GeoSurfaceSampler(const GeoDetail& detail,
                      const GeoElementMask* selected);

    const std::vector<GeoSampleTriangle>& triangles() const
    {
        return _triangles;
    }

    /** @brief The area of each triangle, in triangles() order. */
    const std::vector<double>& areas() const
    {
        return _areas;
    }

    /** @brief The total area, or the total weighted area after setWeights(). */
    double total() const
    {
        return _pick.total();
    }

    bool empty() const
    {
        return _pick.empty();
    }

    /** @brief Picks triangles by area times weights[i] instead of by area. weights has one entry per triangle. */
    void setWeights(std::span<const double> weights);

    /** @brief The triangle owning pick, a value in [0, total()). */
    std::size_t triangleAt(double pick) const WARN_UNUSED_RETURN
    {
        return _pick.find(pick);
    }

    /** @brief Barycentric weights uniform over a triangle, from two numbers uniform in [0, 1). */
    static std::array<double, 3> uniformBarycentric(double u,
                                                    double v) WARN_UNUSED_RETURN;

    static GeoSampleVec3 position(const GeoSampleTriangle& t,
                                  const std::array<double, 3>& w) WARN_UNUSED_RETURN;

private:
    std::vector<GeoSampleTriangle> _triangles;
    std::vector<double> _areas;
    GeoWeightedPick _pick;
};

/**
 * @brief Samples the live polylines of a detail, length-weighted by default. Segments of no
 * length are left out.
 **/
class GeoCurveSampler {
public:
    /** @brief The polylines whose primitive offset is set in selected, or every polyline when it is null. */
    GeoCurveSampler(const GeoDetail& detail,
                    const GeoElementMask* selected);

    const std::vector<GeoSampleSegment>& segments() const
    {
        return _segments;
    }

    /** @brief The length of each segment, in segments() order. */
    const std::vector<double>& lengths() const
    {
        return _lengths;
    }

    /** @brief The total length, or the total weighted length after setWeights(). */
    double total() const
    {
        return _pick.total();
    }

    bool empty() const
    {
        return _pick.empty();
    }

    /** @brief Picks segments by length times weights[i] instead of by length. weights has one entry per segment. */
    void setWeights(std::span<const double> weights);

    /** @brief The segment owning pick, a value in [0, total()). */
    std::size_t segmentAt(double pick) const WARN_UNUSED_RETURN
    {
        return _pick.find(pick);
    }

    /** @brief The point at t in [0, 1] along s, from its first vertex to its second. */
    static GeoSampleVec3 position(const GeoSampleSegment& s,
                                  double t) WARN_UNUSED_RETURN;

private:
    std::vector<GeoSampleSegment> _segments;
    std::vector<double> _lengths;
    GeoWeightedPick _pick;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoSampler_h
