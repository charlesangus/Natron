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

#include "SceneArrange.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <random>

NATRON_NAMESPACE_ENTER

namespace SceneArrange {
namespace {
    Matrix
    identity()
    {
        return Matrix { { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1. } };
    }

    Matrix
    translation(double x,
                double y,
                double z)
    {
        Matrix m = identity();
        m[12] = x;
        m[13] = y;
        m[14] = z;

        return m;
    }

    Matrix
    translationOnAxis(int axis,
                      double amount)
    {
        Matrix m = identity();
        m[12 + axis] = amount;

        return m;
    }

    Matrix
    multiply(const Matrix& a,
             const Matrix& b)
    {
        Matrix r;
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                double sum = 0.;
                for (int k = 0; k < 4; ++k) {
                    sum += a[i * 4 + k] * b[k * 4 + j];
                }
                r[i * 4 + j] = sum;
            }
        }

        return r;
    }

    Matrix
    rotationOnAxis(int axis,
                   double radians)
    {
        const double c = std::cos(radians);
        const double s = std::sin(radians);
        Matrix m = identity();
        if (axis == 0) {
            m[5] = c;
            m[6] = s;
            m[9] = -s;
            m[10] = c;
        } else if (axis == 1) {
            m[0] = c;
            m[2] = -s;
            m[8] = s;
            m[10] = c;
        } else {
            m[0] = c;
            m[1] = s;
            m[4] = -s;
            m[5] = c;
        }

        return m;
    }

    double
    centre(const Item& item,
           int axis)
    {
        return 0.5 * (item.boundsMin[axis] + item.boundsMax[axis]);
    }

    double
    edgeValue(double lo,
              double hi,
              AlignEdgeEnum edge)
    {
        return (edge == eAlignMin) ? lo : ((edge == eAlignMax) ? hi : 0.5 * (lo + hi));
    }

    // Uniform in [0, 1) from the top 53 bits, as distributions are not specified to match across
    // standard libraries.
    double
    nextUnit(std::mt19937_64& rng)
    {
        return static_cast<double>(rng() >> 11) * (1. / 9007199254740992.);
    }

    double
    nextSigned(std::mt19937_64& rng,
               double range)
    {
        return (2. * nextUnit(rng) - 1.) * range;
    }
} // namespace

std::uint64_t
hashKey(const std::string& key)
{
    std::uint64_t hash = 14695981039346656037ULL;
    for (std::size_t i = 0; i < key.size(); ++i) {
        hash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(key[i]));
        hash *= 1099511628211ULL;
    }

    return hash;
}

std::vector<Matrix>
align(const std::vector<Item>& items,
      int axis,
      AlignEdgeEnum edge,
      ReferenceEnum reference)
{
    std::vector<Matrix> deltas(items.size(), identity());
    if (items.empty() || (axis < 0) || (axis > 2)) {
        return deltas;
    }

    double lo = items.back().boundsMin[axis];
    double hi = items.back().boundsMax[axis];
    if (reference == eReferenceSelectionBounds) {
        for (std::size_t i = 0; i < items.size(); ++i) {
            lo = std::min(lo, items[i].boundsMin[axis]);
            hi = std::max(hi, items[i].boundsMax[axis]);
        }
    }
    const double target = edgeValue(lo, hi, edge);
    for (std::size_t i = 0; i < items.size(); ++i) {
        const double current = edgeValue(items[i].boundsMin[axis], items[i].boundsMax[axis], edge);
        deltas[i] = translationOnAxis(axis, target - current);
    }

    return deltas;
}

std::vector<Matrix>
distribute(const std::vector<Item>& items,
           int axis,
           DistributeByEnum by)
{
    std::vector<Matrix> deltas(items.size(), identity());
    if ((items.size() < 3) || (axis < 0) || (axis > 2)) {
        return deltas;
    }

    std::vector<std::size_t> order(items.size());
    std::iota(order.begin(), order.end(), static_cast<std::size_t>(0));
    std::stable_sort(order.begin(), order.end(), [&items, axis](std::size_t a, std::size_t b) {
        return centre(items[a], axis) < centre(items[b], axis);
    });

    const std::size_t n = order.size();
    const Item& first = items[order.front()];
    const Item& last = items[order.back()];
    if (by == eDistributeCentres) {
        const double c0 = centre(first, axis);
        const double step = (centre(last, axis) - c0) / static_cast<double>(n - 1);
        for (std::size_t k = 1; k + 1 < n; ++k) {
            const Item& item = items[order[k]];
            deltas[order[k]] = translationOnAxis(axis, c0 + step * static_cast<double>(k) - centre(item, axis));
        }
    } else {
        double inner = 0.;
        for (std::size_t k = 1; k + 1 < n; ++k) {
            const Item& item = items[order[k]];
            inner += item.boundsMax[axis] - item.boundsMin[axis];
        }
        const double span = last.boundsMin[axis] - first.boundsMax[axis];
        const double gap = (span - inner) / static_cast<double>(n - 1);
        double cursor = first.boundsMax[axis] + gap;
        for (std::size_t k = 1; k + 1 < n; ++k) {
            const Item& item = items[order[k]];
            deltas[order[k]] = translationOnAxis(axis, cursor - item.boundsMin[axis]);
            cursor += (item.boundsMax[axis] - item.boundsMin[axis]) + gap;
        }
    }

    return deltas;
}

std::vector<Matrix>
randomize(const std::vector<Item>& items,
          const Command& command)
{
    const double kDegToRad = 3.14159265358979323846 / 180.;
    std::vector<Matrix> deltas;
    deltas.reserve(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        const Item& item = items[i];
        const std::uint64_t hash = hashKey(item.key);
        std::mt19937_64 rng(hash ^ (command.seed + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2)));

        // Every value is drawn whatever the ranges, so changing one range leaves the others' rolls alone.
        double move[3];
        double turn[3];
        for (int a = 0; a < 3; ++a) {
            move[a] = nextSigned(rng, command.translateRange[a]);
        }
        for (int a = 0; a < 3; ++a) {
            const bool used = !command.upAxisOnly || (a == command.upAxis);
            turn[a] = nextSigned(rng, used ? command.rotateRange[a] : 0.) * kDegToRad;
        }
        const double scale = command.scaleMin + nextUnit(rng) * (command.scaleMax - command.scaleMin);

        const double cx = centre(item, 0);
        const double cy = centre(item, 1);
        const double cz = centre(item, 2);
        Matrix local = identity();
        local[0] = scale;
        local[5] = scale;
        local[10] = scale;
        local = multiply(local, rotationOnAxis(0, turn[0]));
        local = multiply(local, rotationOnAxis(1, turn[1]));
        local = multiply(local, rotationOnAxis(2, turn[2]));

        Matrix delta = multiply(translation(-cx, -cy, -cz), local);
        delta = multiply(delta, translation(cx + move[0], cy + move[1], cz + move[2]));
        deltas.push_back(delta);
    }

    return deltas;
}

std::vector<Matrix>
arrange(const std::vector<Item>& items,
        const Command& command)
{
    switch (command.kind) {
    case eKindAlign:
        return align(items, command.axis, command.edge, command.reference);
    case eKindDistribute:
        return distribute(items, command.axis, command.distributeBy);
    case eKindRandomize:
        return randomize(items, command);
    }

    return std::vector<Matrix>(items.size(), identity());
}
} // namespace SceneArrange

NATRON_NAMESPACE_EXIT
