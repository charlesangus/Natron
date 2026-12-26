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

#include "PyroControlField.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>

NATRON_NAMESPACE_ENTER

PyroRemapTerms
pyroRemapTerms(const std::array<double, 2>& range)
{
    PyroRemapTerms t;
    t.low = static_cast<float>(range[0]);
    const double span = range[1] - range[0];
    if (span > 0.) {
        t.invRange = static_cast<float>(1. / span);
    } else {
        t.step = true;
        t.invRange = 0.f;
    }

    return t;
}

float
pyroRemapLinear(const PyroRemapTerms& terms,
                float value)
{
    if (terms.step) {
        return (value >= terms.low) ? 1.f : 0.f;
    }

    return std::clamp((value - terms.low) * terms.invRange, 0.f, 1.f);
}

float
pyroRampAt(const std::vector<float>& ramp,
           float t)
{
    const std::size_t n = ramp.size();
    if (n == 0) {
        return t;
    }
    if (n == 1) {
        return ramp[0];
    }
    const float x = std::clamp(t, 0.f, 1.f) * static_cast<float>(n - 1);
    const std::size_t i0 = std::min(static_cast<std::size_t>(std::floor(x)), n - 2);
    const float f = x - static_cast<float>(i0);

    return ramp[i0] * (1.f - f) + ramp[i0 + 1] * f;
}

PyroRemap::PyroRemap(const PyroRemapSettings& settings)
    : _terms(pyroRemapTerms(settings.range))
    , _useRamp(settings.remap && !settings.ramp.empty())
    , _ramp(settings.ramp)
{
}

float
PyroRemap::operator()(float value) const
{
    const float t = pyroRemapLinear(_terms, value);

    return _useRamp ? pyroRampAt(_ramp, t) : t;
}

const std::vector<float>&
PyroRemap::activeRamp() const
{
    static const std::vector<float> none;

    return _useRamp ? _ramp : none;
}

void
pyroValidateRemap(const PyroRemapSettings& settings,
                  const char* what)
{
    if (!std::isfinite(settings.range[0]) || !std::isfinite(settings.range[1])) {
        throw std::invalid_argument(std::string("pyro fields: the ") + what + " range must be finite");
    }
    for (float v : settings.ramp) {
        if (!std::isfinite(v)) {
            throw std::invalid_argument(std::string("pyro fields: the ") + what + " ramp must be finite");
        }
    }
}

void
pyroValidateBound(const PyroBoundSettings& settings,
                  const char* what)
{
    if ((settings.axis < 0) || (settings.axis > 2)) {
        throw std::invalid_argument(std::string("pyro fields: the ") + what + " direction must be X, Y or Z");
    }
    pyroValidateRemap(settings.remap, what);
}

PyroBoundTerms
pyroBoundTerms(const SparseTileField& field,
               const PyroBoundSettings& settings)
{
    PyroBoundTerms t;
    t.axis = std::clamp(settings.axis, 0, 2);
    t.origin = static_cast<float>(field.origin()[static_cast<std::size_t>(t.axis)]);
    t.voxelSize = static_cast<float>(field.voxelSize());
    t.remap = pyroRemapTerms(settings.remap.range);

    return t;
}

float
pyroBoundWeight(const PyroBoundTerms& terms,
                const std::vector<float>& ramp,
                int voxelIndexAlongAxis)
{
    return pyroBoundWeightAtIndex(terms, ramp, static_cast<float>(voxelIndexAlongAxis));
}

float
pyroBoundWeightAtIndex(const PyroBoundTerms& terms,
                       const std::vector<float>& ramp,
                       float indexAlongAxis)
{
    const float coordinate = terms.origin + indexAlongAxis * terms.voxelSize;

    return pyroRampAt(ramp, pyroRemapLinear(terms.remap, coordinate));
}

int
pyroVoxelIndexAlongAxis(const SparseTileCoord& tile,
                        std::size_t offset,
                        int axis)
{
    const int local[3] = { static_cast<int>(offset >> 6), static_cast<int>((offset >> 3) & 7u), static_cast<int>(offset & 7u) };
    const int coord[3] = { tile.x, tile.y, tile.z };
    const int a = std::clamp(axis, 0, 2);

    return coord[a] * kSparseTileDim + local[a];
}

int
pyroStencilIndex(const SparseTileField& field,
                 const PyroStencilSettings& settings)
{
    if (settings.field.empty()) {
        return -1;
    }

    return field.scalarFieldIndex(settings.field);
}

std::string
pyroStencilNote(const SparseTileField& field,
                const PyroStencilSettings& settings)
{
    if (settings.field.empty() || (field.scalarFieldIndex(settings.field) >= 0)) {
        return std::string();
    }
    if (field.vectorFieldIndex(settings.field) >= 0) {
        return "The stencil field " + settings.field + " is a vector field, not a scalar one, so the step runs everywhere.";
    }

    return "There is no stencil field named " + settings.field + ", so the step runs everywhere.";
}

void
pyroAppendNote(std::string& note,
               const std::string& sentence)
{
    if (sentence.empty()) {
        return;
    }
    if (!note.empty()) {
        note += ' ';
    }
    note += sentence;
}

PyroScalarRange
pyroScalarRange(const SparseTileField& field,
                int index,
                const std::atomic<bool>* cancelled)
{
    PyroScalarRange out;
    if ((index < 0) || (index >= field.scalarFieldCount()) || (field.tileCount() == 0)) {
        return out;
    }
    const std::size_t tiles = field.tileCount();
    std::vector<float> lows(tiles, std::numeric_limits<float>::infinity());
    std::vector<float> highs(tiles, -std::numeric_limits<float>::infinity());
    const float* data = field.scalarData(index);
    field.forEachTile([&](std::int32_t slot) {
        if (cancelled && cancelled->load(std::memory_order_relaxed)) {
            return;
        }
        const std::size_t s = static_cast<std::size_t>(slot);
        float lo = lows[s];
        float hi = highs[s];
        for (std::size_t i = s * kSparseTileVoxels; i < (s + 1) * kSparseTileVoxels; ++i) {
            const float v = data[i];
            if (std::isfinite(v)) {
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
        }
        lows[s] = lo;
        highs[s] = hi;
    });
    if (cancelled && cancelled->load(std::memory_order_relaxed)) {
        return out;
    }
    float lo = std::numeric_limits<float>::infinity();
    float hi = -std::numeric_limits<float>::infinity();
    for (std::size_t s = 0; s < tiles; ++s) {
        lo = std::min(lo, lows[s]);
        hi = std::max(hi, highs[s]);
    }
    if (lo <= hi) {
        out.found = true;
        out.min = lo;
        out.max = hi;
    }

    return out;
}

bool
pyroComputeRange(const SparseTileField& field,
                 const std::string& name,
                 std::array<double, 2>& range,
                 const std::atomic<bool>* cancelled)
{
    const PyroScalarRange r = pyroScalarRange(field, field.scalarFieldIndex(name), cancelled);
    if (!r.found) {
        return false;
    }
    range = { r.min, r.max };

    return true;
}

NATRON_NAMESPACE_EXIT
