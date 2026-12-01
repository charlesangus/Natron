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

#ifndef Engine_Geo_GeoCurveArc_h
#define Engine_Geo_GeoCurveArc_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoBezier.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/** @brief A point on a curve, with the curve's own vertices that bound it. */
struct GeoCurveSample {
    std::array<double, 3> position = { 0., 0., 0. };
    // Unit tangent in the direction of travel; zero where the curve has no direction.
    std::array<double, 3> tangent = { 0., 0., 0. };
    // Vertex numbers within the primitive that bound the sample, and the weight of b.
    GeoOffset a = 0;
    GeoOffset b = 0;
    double t = 0.;
    // Arc length from the start as a fraction of the whole curve.
    double u = 0.;
};

/**
 * @brief Arc-length and parametric access to one polygon, polyline or Bezier curve primitive.
 *
 * The parameter u runs over [0, parameterEnd()]: segment (or span) floor(u), local parameter
 * u - floor(u). A polygon is a closed curve when @p closePolygons is set, with a segment from
 * its last vertex back to its first. Polylines and Bezier curves are closed as their
 * primitives say.
 **/
class GeoCurveArc {
public:
    GeoCurveArc(const GeoDetail& detail,
                GeoOffset primitive,
                bool closePolygons);
    ~GeoCurveArc();
    GeoCurveArc(const GeoCurveArc&) = delete;
    GeoCurveArc& operator=(const GeoCurveArc&) = delete;

    /** @brief False for a primitive that is not a curve or has less than two vertices. */
    bool valid() const
    {
        return _valid;
    }

    bool closed() const
    {
        return _closed;
    }

    /** @brief True when the end of the curve returns to its start: closed curves and polylines whose last vertex reuses their first point. */
    bool wraps() const
    {
        return _closed || _loops;
    }

    bool isBezier() const
    {
        return _bezier != nullptr;
    }

    double length() const
    {
        return _cumulative.empty() ? 0. : _cumulative.back();
    }

    double parameterEnd() const
    {
        return double(_segments);
    }

    /** @brief Arc length from the start to parameter @p u, which is clamped to the curve. */
    double lengthAtParameter(double u) const;

    /** @brief The parameter at arc length @p s, which is clamped to [0, length()]. */
    double parameterAtLength(double s) const;

    GeoCurveSample atParameter(double u) const;
    GeoCurveSample atLength(double s) const;

    /**
     * @brief Appends the parameters strictly between @p u0 and @p u1 where a polyline has a
     * vertex, or a Bezier curve's span has one of kGeoDefaultCurveLod equal parameter steps.
     **/
    void interiorBreaks(double u0,
                        double u1,
                        std::vector<double>& out) const;

    /**
     * @brief Samples at the curve's own points in order: the polyline vertices, or the Bezier
     * steps interiorBreaks() gives. A curve that wraps does not repeat its first sample, and
     * @p closed tells whether it wraps with at least three samples.
     **/
    std::vector<GeoCurveSample> vertexSamples(bool* closed) const;

private:
    void spanControls(std::size_t span,
                      std::array<GeoBezierPoint, kGeoBezierMaxOrder>& out) const;

    bool _valid = false;
    bool _closed = false;
    bool _loops = false;
    std::size_t _segments = 0;
    std::size_t _vertexCount = 0;
    std::vector<std::array<double, 3>> _positions;
    std::vector<double> _cumulative;
    std::unique_ptr<GeoBezierCurve> _bezier;
};

/** @brief The samples of one output polyline, cut from a primitive of the source detail. */
struct GeoSampledCurve {
    GeoOffset source = 0;
    // At least two samples.
    std::vector<GeoCurveSample> samples;
    // The last sample reuses the first one's point, which closes the loop.
    bool closed = false;
};

/** @brief Point attributes geoReplaceWithSampledPolylines() writes; an empty name writes nothing. */
struct GeoSampledAttributes {
    std::string curveU;
    std::string tangentU;
};

/**
 * @brief Appends one polyline per entry of @p curves through its samples and deletes the
 * primitives @p removed with the points only they use. Point, vertex and primitive attributes
 * of the new elements are interpolated between the source vertices that bound each sample
 * (integer, string and array attributes take the nearer one); the polyline keeps its
 * primitive's attributes and group membership, and groups of points and vertices follow the
 * nearer source element. Writes a float point attribute with each sample's u and a float
 * vector attribute with its tangent as @p attributes asks.
 **/
void geoReplaceWithSampledPolylines(GeoDetailBuilder& builder,
                                    std::span<const GeoSampledCurve> curves,
                                    std::span<const GeoOffset> removed,
                                    const GeoSampledAttributes& attributes);

/** @brief Two elements of one class of a detail and the weight of the second; a == b for a single element. */
struct GeoElementMix {
    GeoOffset a = 0;
    GeoOffset b = 0;
    double t = 0.;
};

/** @brief The points bounding @p sample on curve @p primitive of @p detail, with its weight. */
GeoElementMix geoSamplePointMix(const GeoDetail& detail,
                                GeoOffset primitive,
                                const GeoCurveSample& sample);

/** @brief The vertices bounding @p sample on curve @p primitive of @p detail, with its weight. */
GeoElementMix geoSampleVertexMix(const GeoDetail& detail,
                                 GeoOffset primitive,
                                 const GeoCurveSample& sample);

typedef std::vector<std::pair<const GeoAttribute*, GeoAttribute*>> GeoAttributePairs;

/**
 * @brief The attributes of class @p cls of @p from paired with the builder's attribute of the
 * same description, P and the curve intrinsics excepted. Names @p from shares with @p clashWith
 * are left out when it is given. One the builder lacks is created when @p addMissing is set;
 * otherwise, and when the builder's has another description, it is left out.
 **/
GeoAttributePairs geoCarriedAttributes(const GeoDetail& from,
                                       GeoDetailBuilder& builder,
                                       GeoAttribClassEnum cls,
                                       bool addMissing,
                                       const GeoDetail* clashWith = nullptr);

/**
 * @brief Copies the attributes and group membership of class @p cls of @p source element
 * pair.second to the builder's element pair.first, for every pair.
 **/
void geoCopyElements(GeoDetailBuilder& builder,
                     const GeoDetail& source,
                     GeoAttribClassEnum cls,
                     std::span<const std::pair<GeoOffset, GeoOffset>> pairs);

/** @brief Writes element @p destination of every pair from the mix: a copy for a single element, a blend otherwise. */
void geoCarryMix(const GeoAttributePairs& pairs,
                 std::size_t destination,
                 const GeoElementMix& mix);

/**
 * @brief Adds elements [@p first, @p first + @p count) of class @p cls to each group of @p from
 * that holds @p sourceElement, creating the group when the builder lacks it.
 **/
void geoCarryGroups(const GeoDetail& from,
                    GeoDetailBuilder& builder,
                    GeoAttribClassEnum cls,
                    GeoOffset sourceElement,
                    GeoOffset first,
                    GeoOffset count);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoCurveArc_h
