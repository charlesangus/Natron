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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "GeoAttribReduce.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <map>
#include <numeric>
#include <set>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

NATRON_NAMESPACE_ENTER

namespace {

constexpr const char* kMethodLabels[kGeoReduceMethodCount] = {
    "Maximum",
    "Minimum",
    "Average",
    "Mode",
    "Median",
    "Sum",
    "Sum of Squares",
    "Root Mean Square",
    "First Match",
    "Last Match",
    "Array of All",
    "Unique Values",
    "Weighted Average",
    "Weighted Sum",
    "Minimum Weight",
    "Maximum Weight",
    "Concatenate",
    "Concatenate in Weight Order",
};

bool
isIndexed(GeoStorageEnum storage)
{
    return storage == eGeoStorageString || storage == eGeoStorageDict;
}

bool
isFloatStorage(GeoStorageEnum storage)
{
    return storage == eGeoStorageFloat32 || storage == eGeoStorageFloat64;
}

bool
makesArray(GeoReduceMethodEnum m)
{
    return m == eGeoReduceArrayOfAll || m == eGeoReduceUniqueValues || m == eGeoReduceConcatenate || m == eGeoReduceConcatenateInWeightOrder;
}

bool
isRealMethod(GeoReduceMethodEnum m)
{
    return m == eGeoReduceAverage || m == eGeoReduceRootMeanSquare || m == eGeoReduceWeightedAverage || m == eGeoReduceWeightedSum;
}

bool
isDictSelection(GeoReduceMethodEnum m)
{
    return m == eGeoReduceMode || m == eGeoReduceFirstMatch || m == eGeoReduceLastMatch || m == eGeoReduceMinimumWeight || m == eGeoReduceMaximumWeight;
}

template <typename T>
bool
lessTotal(T a,
          T b)
{
    if constexpr (std::is_floating_point_v<T>) {
        if (std::isnan(a)) {
            return false;
        }
        if (std::isnan(b)) {
            return true;
        }
    }

    return a < b;
}

template <typename T>
std::uint64_t
keyOf(T v)
{
    if constexpr (std::is_floating_point_v<T>) {
        return std::bit_cast<std::uint64_t>(static_cast<double>(v));
    } else {
        return std::bit_cast<std::uint64_t>(static_cast<std::int64_t>(v));
    }
}

template <typename T>
T
readComponent(const GeoAttribute& a,
              std::size_t offset,
              int component)
{
    switch (a.storage()) {
    case eGeoStorageInt32:
    case eGeoStorageString:
    case eGeoStorageDict:
        return static_cast<T>(a.get<std::int32_t>(offset, component));
    case eGeoStorageInt64:
        return static_cast<T>(a.get<std::int64_t>(offset, component));
    case eGeoStorageFloat32:
        return static_cast<T>(a.get<float>(offset, component));
    case eGeoStorageFloat64:
        return static_cast<T>(a.get<double>(offset, component));
    }

    return T {};
}

template <typename V>
void
writeTuple(const GeoAttribute& src,
           GeoAttribute& dst,
           std::size_t offset,
           const std::vector<V>& v)
{
    switch (dst.storage()) {
    case eGeoStorageInt32: {
        const std::vector<std::int32_t> t(v.begin(), v.end());
        dst.setTuple<std::int32_t>(offset, t);
        break;
    }
    case eGeoStorageInt64: {
        const std::vector<std::int64_t> t(v.begin(), v.end());
        dst.setTuple<std::int64_t>(offset, t);
        break;
    }
    case eGeoStorageFloat32: {
        const std::vector<float> t(v.begin(), v.end());
        dst.setTuple<float>(offset, t);
        break;
    }
    case eGeoStorageFloat64: {
        const std::vector<double> t(v.begin(), v.end());
        dst.setTuple<double>(offset, t);
        break;
    }
    case eGeoStorageString:
        for (std::size_t c = 0; c < v.size(); ++c) {
            dst.setString(offset, src.stringTable().at(static_cast<std::int32_t>(v[c])), int(c));
        }
        break;
    case eGeoStorageDict:
        for (std::size_t c = 0; c < v.size(); ++c) {
            dst.setDict(offset, src.dictTable().at(static_cast<std::int32_t>(v[c])), int(c));
        }
        break;
    }
}

template <typename V>
void
writeFlat(const GeoAttribute& src,
          GeoAttribute& dst,
          std::size_t offset,
          const std::vector<V>& v)
{
    switch (dst.storage()) {
    case eGeoStorageInt32: {
        const std::vector<std::int32_t> t(v.begin(), v.end());
        dst.setArray<std::int32_t>(offset, t);
        break;
    }
    case eGeoStorageInt64: {
        const std::vector<std::int64_t> t(v.begin(), v.end());
        dst.setArray<std::int64_t>(offset, t);
        break;
    }
    case eGeoStorageFloat32: {
        const std::vector<float> t(v.begin(), v.end());
        dst.setArray<float>(offset, t);
        break;
    }
    case eGeoStorageFloat64: {
        const std::vector<double> t(v.begin(), v.end());
        dst.setArray<double>(offset, t);
        break;
    }
    case eGeoStorageString: {
        std::vector<std::string> t;
        t.reserve(v.size());
        for (const V x : v) {
            t.push_back(src.stringTable().at(static_cast<std::int32_t>(x)));
        }
        dst.setStringArray(offset, t);
        break;
    }
    case eGeoStorageDict: {
        std::vector<GeoDictConstPtr> t;
        t.reserve(v.size());
        for (const V x : v) {
            t.push_back(src.dictTable().at(static_cast<std::int32_t>(x)));
        }
        dst.setDictArray(offset, t);
        break;
    }
    }
}

std::vector<std::size_t>
weightOrder(const std::vector<double>& w)
{
    std::vector<std::size_t> order(w.size());
    std::iota(order.begin(), order.end(), std::size_t(0));
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return lessTotal(w[a], w[b]);
    });

    return order;
}

template <typename T>
bool
reduceNumeric(const GeoAttribute& src,
              std::span<const std::size_t> sources,
              const std::vector<double>& w,
              GeoReduceMethodEnum method,
              GeoAttribute& dst,
              std::size_t dstOffset,
              std::size_t* winnerPos)
{
    const std::size_t n = sources.size();
    const int ts = src.tupleSize();
    const std::size_t tsCount = static_cast<std::size_t>(ts);
    std::vector<std::vector<T>> cols(tsCount, std::vector<T>(n));
    for (std::size_t c = 0; c < tsCount; ++c) {
        for (std::size_t i = 0; i < n; ++i) {
            cols[c][i] = readComponent<T>(src, sources[i], int(c));
        }
    }

    if (makesArray(method)) {
        std::vector<std::size_t> order(n);
        std::iota(order.begin(), order.end(), std::size_t(0));
        if (method == eGeoReduceConcatenateInWeightOrder) {
            order = weightOrder(w);
        }
        std::vector<T> flat;
        std::set<std::vector<std::uint64_t>> seen;
        for (const std::size_t i : order) {
            if (method == eGeoReduceUniqueValues) {
                std::vector<std::uint64_t> key(tsCount);
                for (std::size_t c = 0; c < tsCount; ++c) {
                    key[c] = keyOf(cols[c][i]);
                }
                if (!seen.insert(std::move(key)).second) {
                    continue;
                }
            }
            for (std::size_t c = 0; c < tsCount; ++c) {
                flat.push_back(cols[c][i]);
            }
        }
        writeFlat(src, dst, dstOffset, flat);

        return true;
    }

    std::vector<T> same(tsCount, T {});
    std::vector<double> real(tsCount, 0.);
    std::size_t winner = kGeoReduceNoWinner;
    double weightSum = 0.;
    for (const double x : w) {
        weightSum += x;
    }

    for (std::size_t c = 0; c < tsCount; ++c) {
        const std::vector<T>& v = cols[c];
        std::size_t pick = kGeoReduceNoWinner;
        switch (method) {
        case eGeoReduceMaximum:
        case eGeoReduceMinimum: {
            pick = 0;
            for (std::size_t i = 1; i < n; ++i) {
                const bool better = method == eGeoReduceMaximum ? lessTotal(v[pick], v[i]) : lessTotal(v[i], v[pick]);
                if (better) {
                    pick = i;
                }
            }
            same[c] = v[pick];
            break;
        }
        case eGeoReduceMedian: {
            std::vector<std::size_t> order(n);
            std::iota(order.begin(), order.end(), std::size_t(0));
            std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
                return lessTotal(v[a], v[b]);
            });
            const std::size_t lo = (n - 1) / 2;
            const std::size_t hi = n / 2;
            pick = order[lo];
            same[c] = v[order[lo]];
            if constexpr (std::is_floating_point_v<T>) {
                if (lo != hi) {
                    same[c] = (v[order[lo]] + v[order[hi]]) / 2;
                }
            }
            break;
        }
        case eGeoReduceMode: {
            std::unordered_map<std::uint64_t, std::pair<std::size_t, std::size_t>> counts;
            for (std::size_t i = 0; i < n; ++i) {
                auto it = counts.try_emplace(keyOf(v[i]), std::size_t(0), i).first;
                ++it->second.first;
            }
            std::size_t bestCount = 0;
            for (const auto& entry : counts) {
                const std::size_t count = entry.second.first;
                const std::size_t first = entry.second.second;
                if (count > bestCount || (count == bestCount && first < pick)) {
                    bestCount = count;
                    pick = first;
                }
            }
            same[c] = v[pick];
            break;
        }
        case eGeoReduceFirstMatch:
            pick = 0;
            same[c] = v[0];
            break;
        case eGeoReduceLastMatch:
            pick = n - 1;
            same[c] = v[n - 1];
            break;
        case eGeoReduceMinimumWeight:
        case eGeoReduceMaximumWeight: {
            pick = 0;
            for (std::size_t i = 1; i < n; ++i) {
                const bool better = method == eGeoReduceMaximumWeight ? lessTotal(w[pick], w[i]) : lessTotal(w[i], w[pick]);
                if (better) {
                    pick = i;
                }
            }
            same[c] = v[pick];
            break;
        }
        case eGeoReduceSum:
        case eGeoReduceSumOfSquares: {
            if constexpr (std::is_floating_point_v<T>) {
                T total = 0;
                for (std::size_t i = 0; i < n; ++i) {
                    total += method == eGeoReduceSum ? v[i] : v[i] * v[i];
                }
                same[c] = total;
            } else {
                std::uint64_t total = 0;
                for (std::size_t i = 0; i < n; ++i) {
                    const std::uint64_t x = std::bit_cast<std::uint64_t>(v[i]);
                    total += method == eGeoReduceSum ? x : x * x;
                }
                same[c] = std::bit_cast<T>(total);
            }
            break;
        }
        case eGeoReduceAverage:
        case eGeoReduceRootMeanSquare: {
            double total = 0.;
            for (std::size_t i = 0; i < n; ++i) {
                const double x = static_cast<double>(v[i]);
                total += method == eGeoReduceAverage ? x : x * x;
            }
            total /= double(n);
            real[c] = method == eGeoReduceAverage ? total : std::sqrt(total);
            break;
        }
        case eGeoReduceWeightedAverage:
        case eGeoReduceWeightedSum: {
            double total = 0.;
            for (std::size_t i = 0; i < n; ++i) {
                total += static_cast<double>(v[i]) * w[i];
            }
            if (method == eGeoReduceWeightedAverage) {
                total = weightSum != 0. ? total / weightSum : 0.;
            }
            real[c] = total;
            break;
        }
        default:
            break;
        }
        if (c == 0) {
            winner = pick;
        }
    }

    if (isRealMethod(method)) {
        writeTuple(src, dst, dstOffset, real);
    } else {
        writeTuple(src, dst, dstOffset, same);
    }
    if (winnerPos && winner != kGeoReduceNoWinner) {
        *winnerPos = winner;
    }

    return true;
}

void
reduceDicts(const GeoAttribute& src,
            std::span<const std::size_t> sources,
            const std::vector<double>& w,
            GeoReduceMethodEnum method,
            GeoAttribute& dst,
            std::size_t dstOffset)
{
    std::vector<std::size_t> order(sources.size());
    std::iota(order.begin(), order.end(), std::size_t(0));
    if (method == eGeoReduceConcatenateInWeightOrder) {
        order = weightOrder(w);
    }
    for (int c = 0; c < src.tupleSize(); ++c) {
        std::map<std::string, GeoDictValue> merged;
        for (const std::size_t i : order) {
            const GeoDictConstPtr d = src.getDict(sources[i], c);
            for (const GeoDict::Entry& e : d->entries()) {
                auto it = merged.find(e.first);
                if (it == merged.end()) {
                    merged.emplace(e.first, e.second);
                } else {
                    it->second = e.second;
                }
            }
        }
        std::vector<GeoDict::Entry> entries(merged.begin(), merged.end());
        dst.setDict(dstOffset, GeoDict::make(std::move(entries)), c);
    }
}
} // anonymous namespace

const char*
geoReduceMethodLabel(GeoReduceMethodEnum method)
{
    const int i = static_cast<int>(method);

    return i >= 0 && i < kGeoReduceMethodCount ? kMethodLabels[i] : "";
}

bool
geoReduceHasWinner(GeoReduceMethodEnum method)
{
    switch (method) {
    case eGeoReduceMaximum:
    case eGeoReduceMinimum:
    case eGeoReduceMode:
    case eGeoReduceMedian:
    case eGeoReduceFirstMatch:
    case eGeoReduceLastMatch:
    case eGeoReduceMinimumWeight:
    case eGeoReduceMaximumWeight:
        return true;
    default:
        return false;
    }
}

bool
geoReduceUsesWeights(GeoReduceMethodEnum method)
{
    return method >= eGeoReduceWeightedAverage && method != eGeoReduceConcatenate;
}

std::optional<GeoAttributeDesc>
geoReduceDesc(const GeoAttributeDesc& src,
              GeoReduceMethodEnum method,
              std::string* error)
{
    const auto fail = [&](const std::string& why) -> std::optional<GeoAttributeDesc> {
        if (error) {
            *error = "Attribute '" + src.name + "': " + why;
        }

        return std::nullopt;
    };
    if (src.isArray) {
        return fail("array attributes cannot be reduced");
    }
    if (src.storage == eGeoStorageString && method != eGeoReduceMode && method != eGeoReduceFirstMatch && method != eGeoReduceLastMatch && method != eGeoReduceArrayOfAll && method != eGeoReduceUniqueValues) {
        return fail(std::string("string attributes do not support ") + geoReduceMethodLabel(method));
    }
    GeoAttributeDesc out = src;
    if (makesArray(method)) {
        if (src.storage == eGeoStorageDict && (method == eGeoReduceConcatenate || method == eGeoReduceConcatenateInWeightOrder)) {
            out.isArray = false;
        } else {
            out.isArray = true;
        }
    } else if (isRealMethod(method) && !isIndexed(src.storage)) {
        out.storage = (src.storage == eGeoStorageInt32 || src.storage == eGeoStorageFloat32) ? eGeoStorageFloat32 : eGeoStorageFloat64;
    }

    return out;
}

bool
geoReduceInto(const GeoAttribute& src,
              std::span<const std::size_t> sources,
              std::span<const double> weights,
              GeoReduceMethodEnum method,
              GeoAttribute& dst,
              std::size_t dstOffset,
              std::size_t* winner,
              std::string* error)
{
    if (winner) {
        *winner = kGeoReduceNoWinner;
    }
    const std::optional<GeoAttributeDesc> want = geoReduceDesc(src.desc(), method, error);
    if (!want) {
        return false;
    }
    if (dst.storage() != want->storage || dst.tupleSize() != want->tupleSize || dst.isArray() != want->isArray) {
        if (error) {
            *error = "Attribute '" + src.name() + "': the destination does not hold the reduction's storage";
        }

        return false;
    }
    if (!weights.empty() && weights.size() != sources.size()) {
        if (error) {
            *error = "Attribute '" + src.name() + "': one weight is needed per source element";
        }

        return false;
    }
    if (sources.empty()) {
        return true;
    }
    const std::vector<double> w = weights.empty() ? std::vector<double>(sources.size(), 1.) : std::vector<double>(weights.begin(), weights.end());

    std::size_t pos = kGeoReduceNoWinner;
    const bool dictArray = method == eGeoReduceArrayOfAll || method == eGeoReduceUniqueValues;
    if (src.storage() == eGeoStorageDict && !isDictSelection(method) && !dictArray) {
        reduceDicts(src, sources, w, method, dst, dstOffset);

        return true;
    }
    if (isFloatStorage(src.storage())) {
        reduceNumeric<double>(src, sources, w, method, dst, dstOffset, &pos);
    } else {
        reduceNumeric<std::int64_t>(src, sources, w, method, dst, dstOffset, &pos);
    }
    if (winner && pos != kGeoReduceNoWinner) {
        *winner = sources[pos];
    }

    return true;
}

NATRON_NAMESPACE_EXIT
