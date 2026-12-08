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

#ifndef Engine_Geo_GeoExtrudeSpine_h
#define Engine_Geo_GeoExtrudeSpine_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/** @brief Three unit axes, X, Y and Z, making a right-handed frame. */
typedef std::array<std::array<double, 3>, 3> GeoExtrudeAxes;

/**
 * @brief A path an extrusion follows, measured by arc length: positions, unit tangents and
 * optional per-point values are looked up by the fraction of the length from the start.
 **/
class GeoExtrudeSpine {
public:
    typedef std::array<double, 3> Vec3;

    GeoExtrudeSpine() = default;

    /** @brief The cubic Hermite curve from @p p0, leaving along @p t0, to @p p1, arriving along @p t1. */
    static GeoExtrudeSpine hermite(const Vec3& p0,
                                   const Vec3& t0,
                                   const Vec3& p1,
                                   const Vec3& t1);

    /**
     * @brief The polyline through @p points. @p channels holds values per point, interpolated along
     * the segments; a channel shorter than @p points reads as 0. Repeated consecutive points are
     * dropped.
     **/
    static GeoExtrudeSpine polyline(const std::vector<Vec3>& points,
                                    const std::vector<std::vector<double>>& channels = {});

    double length() const
    {
        return _length;
    }

    /** @brief True when the path has no length to follow. */
    bool isDegenerate() const;

    Vec3 position(double fraction) const;

    /** @brief The unit direction of travel; at a polyline's points, the average of its two segments. */
    Vec3 tangent(double fraction) const;

    /** @brief Channel @p channel at @p fraction; 0 for a channel the path does not have. */
    double channel(std::size_t channel,
                   double fraction) const;

    std::size_t channelCount() const
    {
        return _channels.size();
    }

    /**
     * @brief The fractions of the length at which rows 0 to @p divisions sit: equal steps of arc
     * length, or with @p curvatureSensitive equal steps of arc length weighted by how much the path
     * turns, so rows crowd where it bends.
     **/
    std::vector<double> rowFractions(int divisions,
                                     bool curvatureSensitive) const;

private:
    /** @brief The sample segment holding @p fraction and how far along it, 0 to 1. */
    std::pair<std::size_t, double> locate(double fraction) const;

    std::vector<Vec3> _points;
    std::vector<Vec3> _tangents;
    std::vector<double> _arc;
    std::vector<double> _parameter;
    std::vector<std::vector<double>> _channels;
    bool _hermite = false;
    std::array<Vec3, 4> _hermiteControls = {};
    double _length = 0.;
};

/** @brief @p axes turned by the smallest rotation taking unit @p from onto unit @p to. */
GeoExtrudeAxes geoExtrudeAlign(const GeoExtrudeAxes& axes,
                               const std::array<double, 3>& from,
                               const std::array<double, 3>& to);

/**
 * @brief Carries @p start along @p direction without twisting it: the axes at each of
 * @p fractions (ascending, from 0), each turned from the one before by the smallest rotations
 * between directions @p substeps apart. @p startDirection is the direction @p start already
 * follows; the first axes are @p start aligned from it onto direction(fractions[0]).
 **/
std::vector<GeoExtrudeAxes> geoExtrudeTransportAxes(const std::function<std::array<double, 3>(double)>& direction,
                                                    const GeoExtrudeAxes& start,
                                                    const std::array<double, 3>& startDirection,
                                                    const std::vector<double>& fractions,
                                                    int substeps);

/**
 * @brief Component @p component of a numeric, non-array attribute at @p offset as a double.
 * False for string, dictionary and array attributes and for a component past the tuple.
 **/
bool geoExtrudeNumericValue(const GeoAttribute& attribute,
                            std::size_t offset,
                            int component,
                            double* value);

/**
 * @brief The curve of the first live primitive of @p detail, a polyline or polygon of two or more
 * points, followed from its first vertex, or from its last with @p reverse. Each name of
 * @p channelNames that is a numeric point attribute becomes a channel of its first component; for
 * one that is not, @p found holds false and its channel is empty. False when there is no such
 * primitive or its points are all in one place.
 **/
bool geoExtrudeSpineFromCurve(const GeoDetail& detail,
                              bool reverse,
                              const std::vector<std::string>& channelNames,
                              std::vector<std::array<double, 3>>* points,
                              std::vector<std::vector<double>>* channels,
                              std::vector<bool>* found);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoExtrudeSpine_h
