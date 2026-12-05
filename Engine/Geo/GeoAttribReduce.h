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

#ifndef Engine_Geo_GeoAttribReduce_h
#define Engine_Geo_GeoAttribReduce_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <limits>
#include <optional>
#include <span>
#include <string>

#include "Engine/Geo/GeoAttribute.h"

NATRON_NAMESPACE_ENTER

/** @brief The first kGeoPromoteMethodCount methods need no weights; the rest read them. */
enum GeoReduceMethodEnum {
    eGeoReduceMaximum = 0,
    eGeoReduceMinimum,
    eGeoReduceAverage,
    eGeoReduceMode,
    eGeoReduceMedian,
    eGeoReduceSum,
    eGeoReduceSumOfSquares,
    eGeoReduceRootMeanSquare,
    eGeoReduceFirstMatch,
    eGeoReduceLastMatch,
    eGeoReduceArrayOfAll,
    eGeoReduceUniqueValues,
    eGeoReduceWeightedAverage,
    eGeoReduceWeightedSum,
    eGeoReduceMinimumWeight,
    eGeoReduceMaximumWeight,
    eGeoReduceConcatenate,
    eGeoReduceConcatenateInWeightOrder,
};

inline constexpr int kGeoPromoteMethodCount = 12;
inline constexpr int kGeoReduceMethodCount = 18;

inline constexpr std::size_t kGeoReduceNoWinner = std::numeric_limits<std::size_t>::max();

const char* geoReduceMethodLabel(GeoReduceMethodEnum method);

/** @brief Whether the method has a winning source element: Maximum, Minimum, Mode, Median, First, Last and the two weight selections. */
bool geoReduceHasWinner(GeoReduceMethodEnum method);

/** @brief Whether the method reads weights. */
bool geoReduceUsesWeights(GeoReduceMethodEnum method);

/**
 * @brief The description a reduction of @p src produces, with @p src's name; nullopt with
 * @p error set when the method does not apply to the attribute.
 *
 * Numeric attributes take every method, per component. Average, Root Mean Square and the two
 * weighted sums and averages produce floats (32 bits from 32-bit sources, 64 otherwise); Sum,
 * Sum of Squares and the selections keep the source storage. Array of All, Unique Values and
 * both Concatenates produce an array attribute of the source storage.
 *
 * String attributes take only Mode, First Match, Last Match, Array of All and Unique Values.
 *
 * Dict attributes take the selections (Mode, First, Last, Minimum and Maximum Weight) and the
 * array methods as they are; every other method merges the dicts' keys, the later source in
 * the order the method reads them winning per key. Weighted methods and Concatenate read
 * index order, Concatenate in Weight Order reads weight order.
 *
 * Array attributes cannot be reduced.
 **/
std::optional<GeoAttributeDesc> geoReduceDesc(const GeoAttributeDesc& src,
                                              GeoReduceMethodEnum method,
                                              std::string* error);

/**
 * @brief Reduces the source elements @p sources of @p src, in the order given, into element
 * @p dstOffset of @p dst, which must hold geoReduceDesc()'s storage, tuple size and array flag.
 * @p weights is empty (every weight is 1) or holds one weight per source. No sources leave the
 * destination element untouched. Max, Min, Median and Mode choose per component, and their
 * winner is the one of the first component; ties go to the earliest source, Median takes the
 * lower middle value's source and a float Median of an even count is the mean of the middle two.
 * @p winner receives the winning source offset, or kGeoReduceNoWinner.
 * NaN sorts above every number; floats compare by bit pattern for Mode and Unique Values.
 * Int64 sources are reduced through 64-bit integers, so Sum wraps on overflow.
 * @return False with @p error set when the attribute and method do not fit.
 **/
bool geoReduceInto(const GeoAttribute& src,
                   std::span<const std::size_t> sources,
                   std::span<const double> weights,
                   GeoReduceMethodEnum method,
                   GeoAttribute& dst,
                   std::size_t dstOffset,
                   std::size_t* winner,
                   std::string* error);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoAttribReduce_h
