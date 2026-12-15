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

#ifndef Engine_Geo_GeoParticleCdf_h
#define Engine_Geo_GeoParticleCdf_h

#include "Global/Macros.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Picks among elements in proportion to their weights, in 64-bit fixed point, so a GPU
 * search over cumulative() reproduces every pick exactly with 64-bit integers and no float64.
 * Element i owns [cumulative()[i - 1], cumulative()[i]) of [0, total()). A positive finite weight
 * owns at least one unit; any other weight owns none and is never picked.
 **/
class GeoParticleCdf {
public:
    // Leaves headroom for the unit every positive weight is rounded up to, so the total never
    // wraps however many elements there are.
    static constexpr int kTotalBits = 62;

    void assign(std::span<const double> weights)
    {
        _cumulative.assign(weights.size(), 0);
        _total = 0;
        double largest = 0.;
        for (double w : weights) {
            if (counts(w)) {
                largest = std::max(largest, w);
            }
        }
        if (!(largest > 0.)) {
            return;
        }
        // Dividing by the largest first keeps the sum finite for weights near the double maximum.
        double sum = 0.;
        for (double w : weights) {
            if (counts(w)) {
                sum += w / largest;
            }
        }
        const double scale = std::ldexp(1., kTotalBits) / sum;
        std::uint64_t running = 0;
        for (std::size_t i = 0; i < weights.size(); ++i) {
            const double w = weights[i];
            if (counts(w)) {
                running += std::max<std::uint64_t>(1, (std::uint64_t)std::floor((w / largest) * scale));
            }
            _cumulative[i] = running;
        }
        _total = running;
    }

    std::uint64_t total() const
    {
        return _total;
    }

    bool empty() const
    {
        return _total == 0;
    }

    std::size_t size() const
    {
        return _cumulative.size();
    }

    const std::vector<std::uint64_t>& cumulative() const
    {
        return _cumulative;
    }

    std::uint64_t weightOf(std::size_t i) const
    {
        return _cumulative[i] - ((i == 0) ? 0 : _cumulative[i - 1]);
    }

    /** @brief The element owning target, in [0, total()): the first whose cumulative weight exceeds it. 0 when empty. */
    std::size_t find(std::uint64_t target) const
    {
        if (_cumulative.empty()) {
            return 0;
        }
        const std::size_t i = (std::size_t)(std::upper_bound(_cumulative.begin(), _cumulative.end(), target) - _cumulative.begin());

        return std::min(i, _cumulative.size() - 1);
    }

    /** @brief The element the uniform 64-bit number @p uniform picks. Not empty() is required. */
    std::size_t pick(std::uint64_t uniform) const
    {
        return find(mulHigh(uniform, _total));
    }

    /**
     * @brief pick(), with *rest set to a uniform 64-bit number spread over the picked element's
     * share of @p uniform, for a second pick inside the element that keeps the first's
     * stratification. Not empty() is required.
     **/
    std::size_t pick(std::uint64_t uniform,
                     std::uint64_t* rest) const
    {
        const unsigned __int128 product = (unsigned __int128)uniform * _total;
        const std::uint64_t high = (std::uint64_t)(product >> 64);
        const std::uint64_t low = (std::uint64_t)product;
        const std::size_t k = find(high);
        const std::uint64_t start = (k == 0) ? 0 : _cumulative[k - 1];
        // high - start is below the weight, which is below 2^63 (kTotalBits), so the quotient fits
        // in 64 bits and a GPU reaches it by a 64-step restoring division without overflow.
        *rest = (std::uint64_t)((((unsigned __int128)(high - start) << 64) | low) / weightOf(k));

        return k;
    }

    /** @brief The high 64 bits of the 128-bit product of @p a and @p b. */
    static std::uint64_t mulHigh(std::uint64_t a,
                                 std::uint64_t b)
    {
        return (std::uint64_t)(((unsigned __int128)a * b) >> 64);
    }

    /**
     * @brief The uniform 64-bit number of the @p index-th of @p count strata, placed in it by the
     * random @p bits: floor((index * 2^64 + bits) / count), for index < count. With count below 2^32
     * a GPU gets the same value from two 64-by-32-bit divisions, one per 32-bit half of bits.
     **/
    static std::uint64_t stratified(std::uint64_t index,
                                    std::uint64_t count,
                                    std::uint64_t bits)
    {
        return (std::uint64_t)((((unsigned __int128)index << 64) | bits) / count);
    }

private:
    static bool counts(double w)
    {
        return (w > 0.) && std::isfinite(w);
    }

    std::vector<std::uint64_t> _cumulative;
    std::uint64_t _total = 0;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_GeoParticleCdf_h
