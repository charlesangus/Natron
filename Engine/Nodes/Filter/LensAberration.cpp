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

#include "LensAberration.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <map>
#include <tuple>
#include <utility>

#include "Engine/MemoryInfo.h"

NATRON_NAMESPACE_ENTER

namespace {
double
finiteOr(double value,
         double fallback)
{
    return std::isfinite(value) ? value : fallback;
}

// Doubles compared by their bits, an order even NaNs keep.
uint64_t
bitsOf(double value)
{
    return std::bit_cast<uint64_t>(value);
}

// The aperture extras that shape a kernel, all 0 when there are none, as bokehApertureExtrasEqual()
// tells them apart.
std::array<uint64_t, 20>
apertureBits(const BokehShapeParams& s)
{
    std::array<uint64_t, 20> bits = {};
    if (!BokehKernel::hasApertureExtras(s)) {
        return bits;
    }
    const Optics::ApertureParams& a = s.aperture;
    const double values[18] = {
        a.irisSize,
        a.irisSoftness,
        a.gratingStrength,
        a.gratingDensity,
        a.gratingLength,
        a.gratingWidth,
        a.gratingSoftness,
        a.scratchesStrength,
        a.scratchesDensity,
        a.scratchesLength,
        a.scratchesWidth,
        a.scratchesRotation,
        a.scratchesRotationVariation,
        a.scratchesSoftness,
        a.dustStrength,
        a.dustDensity,
        a.dustRadius,
        a.dustSoftness,
    };
    for (int i = 0; i < 18; ++i) {
        bits[i] = bitsOf(values[i]);
    }
    const BokehApertureMap* map = s.activeMask();
    bits[18] = map ? map->hash : 0;
    bits[19] = map ? (uint64_t)(s.maskChannel + 1) : 0;

    return bits;
}

// A procedural kernel's front filter and the field position it is shifted by, all 0 with no filter.
std::array<uint64_t, 8>
filterBits(const BokehShapeParams& s)
{
    std::array<uint64_t, 8> bits = {};
    if (!s.frontFilter.active()) {
        return bits;
    }
    const std::array<uint64_t, 6> f = s.frontFilter.keyBits();
    std::copy(f.begin(), f.end(), bits.begin());
    bits[6] = bitsOf(s.filterSlopeX);
    bits[7] = bitsOf(s.filterSlopeY);

    return bits;
}

// A traced kernel's key besides its iris and radii, all 0 for any other kernel.
std::array<uint64_t, 31>
tracedBits(bool traced,
           const BokehRunCache::TracedKey& k)
{
    std::array<uint64_t, 31> bits = {};
    if (!traced) {
        return bits;
    }
    const BokehTracedParams& t = k.traced;
    const std::array<uint64_t, 6> filter = t.frontFilter.keyBits();
    bits = { k.table,
             (uint64_t)(int64_t)k.channel,
             bitsOf(k.u),
             bitsOf(k.rho),
             bitsOf(k.stopScale),
             bitsOf(k.lobeAngle),
             k.lobesFaceCenter ? 1u : 0u,
             bitsOf(k.lobeFrameRadius),
             bitsOf(t.character),
             bitsOf(t.clipSoftness),
             bitsOf(t.fieldX),
             bitsOf(t.fieldY),
             t.beyondFocus ? 1u : 0u,
             bitsOf(t.radiusAtInfinityX),
             bitsOf(t.radiusAtInfinityY),
             (uint64_t)(int64_t)t.maxHaloX,
             (uint64_t)(int64_t)t.maxHaloY,
             t.flipInternals ? 1u : 0u,
             filter[0], filter[1], filter[2], filter[3], filter[4], filter[5],
             bitsOf(t.chiefSlopeX),
             bitsOf(t.chiefSlopeY),
             bitsOf(k.phaseStrength),
             bitsOf(k.phaseSize),
             k.phaseHash,
             ((uint64_t)(uint32_t)k.phaseWidth << 32) | (uint32_t)k.phaseHeight,
             t.fastRounding ? 1u : 0u };

    return bits;
}
} // anonymous namespace

double
lensCellSizeFor(double baseCell,
                double radius)
{
    const double base = (std::isfinite(baseCell) && (baseCell >= 1.)) ? baseCell : kLensCellSize;
    const double ratio = radius * kLensCellRadiusFraction / base;
    // Past 2^16 base cells a side every format is one cell.
    const int octaves = (std::isfinite(ratio) && (ratio > 1.)) ? std::clamp((int)std::lround(std::log2(ratio)), 0, 16) : 0;

    return std::ldexp(base, octaves);
}

LensAberration::LensAberration(const LensAberrationParams& params,
                               const RectI& format,
                               double par,
                               double scaleX,
                               double scaleY)
{
    _par = (std::isfinite(par) && (par > 0.)) ? par : 1.;
    _scaleX = (std::isfinite(scaleX) && (scaleX > 0.)) ? scaleX : 1.;
    _scaleY = (std::isfinite(scaleY) && (scaleY > 0.)) ? scaleY : 1.;
    _centreX = ((double)format.x1 + (double)format.x2) / 2.;
    _centreY = ((double)format.y1 + (double)format.y2) / 2.;
    const double halfDiagonal = std::hypot(std::max(0, format.x2 - format.x1) * _par / 2., std::max(0, format.y2 - format.y1) / 2.);
    _halfDiagonal = (halfDiagonal > 0.) ? halfDiagonal : 1.;
    _amount = std::max(0., finiteOr(params.catEye, 0.));
    _start = std::clamp(finiteOr(params.catEyeStart, 0.), 0., 0.99);
    // Without a format no position is known, and every cell but the centre would be past the corners.
    _catEye = ((_amount > 0.) || params.perCell) && (halfDiagonal > 0.);
    _orientation = params.catEyeOrientation;
    _coverage = std::clamp(finiteOr(params.coverage, 1.), 0., 2.);
    _cellSize = (std::isfinite(params.cellSize) && (params.cellSize >= 1.)) ? params.cellSize : kLensCellSize;

    for (int c = 0; c < 3; ++c) {
        _scales[c] = params.channelScale(c);
    }
    _nGroups = 0;
    for (int c = 0; c < 3; ++c) {
        int g = 0;
        while ((g < _nGroups) && ((_groupScales[g] != _scales[c]) || params.perChannel)) {
            ++g;
        }
        if (g == _nGroups) {
            _groupScales[_nGroups++] = _scales[c];
        }
        _groupOfChannel[c] = g;
    }
    _groupOfOther = _groupOfChannel[1];
    if (params.otherGroup) {
        _groupOfOther = _nGroups;
        _groupScales[_nGroups++] = _scales[1];
    }
}

double
LensAberration::channelScale(int c) const
{
    return _scales[((c >= 0) && (c < 3)) ? c : 1];
}

double
LensAberration::maxScale() const
{
    return std::max(_scales[0], std::max(_scales[1], _scales[2]));
}

int
LensAberration::groupOf(int c) const
{
    return ((c >= 0) && (c < 3)) ? _groupOfChannel[c] : _groupOfOther;
}

unsigned
LensAberration::groupsOf(const int* channelBits,
                         int n) const
{
    unsigned bits = 0;
    for (int p = 0; p < n; ++p) {
        bits |= 1u << groupOf(channelBits[p]);
    }

    return bits;
}

double
LensAberration::groupScale(int group) const
{
    return _groupScales[std::clamp(group, 0, _nGroups - 1)];
}

int
LensAberration::columnStart(int i) const
{
    return (int)std::ceil((_centreX + (i - 0.5) * _cellSize) * _scaleX - 0.5);
}

int
LensAberration::rowStart(int j) const
{
    return (int)std::ceil((_centreY + (j - 0.5) * _cellSize) * _scaleY - 0.5);
}

int
LensAberration::cellColumn(int x) const
{
    // The estimate, then exact against columnStart(), which defines the cells.
    int i = (int)std::floor(((x + 0.5) / _scaleX - _centreX) / _cellSize + 0.5);
    while (columnStart(i + 1) <= x) {
        ++i;
    }
    while (columnStart(i) > x) {
        --i;
    }

    return i;
}

int
LensAberration::cellRow(int y) const
{
    int j = (int)std::floor(((y + 0.5) / _scaleY - _centreY) / _cellSize + 0.5);
    while (rowStart(j + 1) <= y) {
        ++j;
    }
    while (rowStart(j) > y) {
        --j;
    }

    return j;
}

void
LensAberration::gridPosition(int x,
                             int y,
                             double* fx,
                             double* fy) const
{
    *fx = ((x + 0.5) / _scaleX - _centreX) / _cellSize;
    *fy = ((y + 0.5) / _scaleY - _centreY) / _cellSize;
}

LensCells
LensAberration::cells(const RectI& window) const
{
    LensCells cells;
    if (!_catEye || (window.x1 >= window.x2) || (window.y1 >= window.y2)) {
        return cells;
    }
    cells.i1 = cellColumn(window.x1);
    cells.j1 = cellRow(window.y1);
    cells.columns = cellColumn(window.x2 - 1) - cells.i1 + 1;
    cells.rows = cellRow(window.y2 - 1) - cells.j1 + 1;

    return cells;
}

std::vector<LensBand>
LensAberration::bands(const RectI& window,
                      int minRows) const
{
    std::vector<LensBand> list;
    if ((window.x1 >= window.x2) || (window.y1 >= window.y2)) {
        return list;
    }
    if (!_catEye) {
        LensBand band;
        band.y1 = window.y1;
        band.y2 = window.y2;
        list.push_back(band);

        return list;
    }
    const LensCells all = cells(window);
    int j = all.j1;
    while (j < all.j1 + all.rows) {
        LensBand band;
        band.j1 = j;
        band.y1 = std::max(window.y1, rowStart(j));
        do {
            ++j;
        } while ((j < all.j1 + all.rows) && (std::min(window.y2, rowStart(j)) - band.y1 < minRows));
        band.j2 = j;
        band.y2 = std::min(window.y2, rowStart(j));
        list.push_back(band);
    }

    return list;
}

void
LensAberration::cellPosition(int i,
                             int j,
                             double* x,
                             double* y) const
{
    // The centre is the format's centre plus whole cells: in canonical units, i cells of
    // _cellSize full-resolution pixels of aspect par.
    double px = i * _cellSize * _par / _halfDiagonal;
    double py = j * _cellSize / _halfDiagonal;
    const double length = std::hypot(px, py);
    if (length > 1.) {
        px /= length;
        py /= length;
    }
    *x = px;
    *y = py;
}

BokehClip
LensAberration::clip(int i,
                     int j) const
{
    BokehClip clip;
    if (!_catEye || !(_amount > 0.) || ((i == 0) && (j == 0))) {
        return clip;
    }
    double px = 0.;
    double py = 0.;
    cellPosition(i, j, &px, &py);
    px *= _coverage;
    py *= _coverage;
    double amount = _amount;
    if (_start > 0.) {
        const double rho = std::hypot(px, py);
        if (rho <= _start) {
            return clip;
        }
        amount *= (rho - _start) / (1. - _start);
    }
    if (_orientation == CatEyeOrientation::Radial) {
        clip.offsetX = -amount * px;
        clip.offsetY = -amount * py;
    } else {
        clip.offsetX = amount * py;
        clip.offsetY = -amount * px;
    }
    clip.radius = 1.;

    return clip;
}

BokehShapeParams
LensAberration::cellShape(const BokehShapeParams& shape,
                          int i,
                          int j,
                          int group) const
{
    BokehShapeParams cell = shape;
    cell.clip = clip(i, j);
    cell.maskChannel = std::clamp(group, 0, 3);
    if (cell.frontFilter.active()) {
        double x = 0.;
        double y = 0.;
        cellPosition(i, j, &x, &y);
        cell.filterSlopeX = x * cell.frontFilter.cornerSlope;
        cell.filterSlopeY = y * cell.frontFilter.cornerSlope;
    }

    return cell;
}

bool
BokehRunCache::KeyLess::operator()(const Key& a,
                                   const Key& b) const
{
    const auto tie = [](const Key& k) {
        const BokehShapeParams& s = k.shape;

        return std::make_tuple((int)s.shape, s.blades, bitsOf(s.rotation), bitsOf(s.roundness), bitsOf(s.clip.offsetX), bitsOf(s.clip.offsetY), bitsOf(s.clip.radius),
                               bitsOf(s.innerSize), bitsOf(s.innerFeather), bitsOf(s.innerBrightness), s.catadioptric, bitsOf(s.catadioptricSize),
                               bitsOf(s.sphericalAberration), bitsOf(s.filterShape), apertureBits(s), filterBits(s), k.image, k.imageHash, k.imageWidth, k.imageHeight,
                               bitsOf(k.radiusX), bitsOf(k.radiusY), k.traced, k.dense, tracedBits(k.traced, k.tracedKey));
    };

    return tie(a) < tie(b);
}

std::size_t
BokehRunCache::entryBytes(const std::vector<BokehRun>& runs)
{
    return runs.size() * sizeof(BokehRun) + sizeof(Entry) + sizeof(Key);
}

std::size_t
BokehRunCache::entryBytes(const BokehDenseKernel& dense)
{
    return dense.weights.size() * sizeof(float) + sizeof(BokehDenseKernel) + sizeof(Entry) + sizeof(Key);
}

BokehRunCache::Value
BokehRunCache::lookup(const Key& key,
                      const std::function<Value()>& build,
                      const std::function<bool()>& cancelled)
{
    std::promise<Value> promise;
    std::shared_future<Value> pending;
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        const auto found = _index.find(key);
        if (found != _index.end()) {
            _entries.splice(_entries.begin(), _entries, found->second);

            return found->second->value;
        }
        const auto building = _building.find(key);
        if (building != _building.end()) {
            pending = building->second;
        } else {
            _building.emplace(key, promise.get_future().share());
        }
    }
    if (pending.valid()) {
        while (pending.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready) {
            if (cancelled && cancelled()) {
                return Value();
            }
        }

        return pending.get();
    }

    Value built;
    try {
        built = build();
    } catch (...) {
        {
            const std::lock_guard<std::mutex> lock(_mutex);
            _building.erase(key);
        }
        promise.set_exception(std::current_exception());
        throw;
    }
    ++_builds;
    const std::size_t bytes = built.dense ? entryBytes(*built.dense) : entryBytes(*built.runs);
    {
        // Out of the builds and into the entries at once, so that no request misses both.
        const std::lock_guard<std::mutex> lock(_mutex);
        _building.erase(key);
        if (bytes <= _budget) {
            while (!_entries.empty() && (_bytes + bytes > _budget)) {
                _bytes -= _entries.back().bytes;
                _index.erase(_entries.back().key);
                _entries.pop_back();
            }
            Entry entry;
            entry.key = key;
            entry.value = built;
            entry.bytes = bytes;
            _entries.push_front(entry);
            _index.emplace(key, _entries.begin());
            _bytes += bytes;
        }
    }
    promise.set_value(built);

    return built;
}

BokehRunCache::Runs
BokehRunCache::lookupRuns(const Key& key,
                          const std::function<std::vector<BokehRun>()>& build,
                          const std::function<bool()>& cancelled)
{
    const auto value = [&build]() {
        Value built;
        built.runs = std::make_shared<const std::vector<BokehRun>>(build());

        return built;
    };

    return lookup(key, value, cancelled).runs;
}

const std::shared_ptr<BokehRunCache>&
BokehRunCache::shared()
{
    static const std::shared_ptr<BokehRunCache> cache = std::make_shared<BokehRunCache>(std::max<std::size_t>(kDefaultBudget, (std::size_t)(getSystemTotalRAM() / 16)));

    return cache;
}

BokehRunCache::Runs
BokehRunCache::tracedRuns(const BokehShapeParams& shape,
                          double radiusX,
                          double radiusY,
                          const TracedKey& traced,
                          const std::function<std::vector<BokehRun>()>& build,
                          const std::function<bool()>& cancelled)
{
    Key key;
    key.shape = shape;
    key.radiusX = radiusX;
    key.radiusY = radiusY;
    key.traced = true;
    key.tracedKey = traced;

    return lookupRuns(key, build, cancelled);
}

BokehRunCache::Dense
BokehRunCache::tracedDense(const BokehShapeParams& shape,
                           double radiusX,
                           double radiusY,
                           const TracedKey& traced,
                           const std::function<BokehDenseKernel()>& build,
                           const std::function<bool()>& cancelled)
{
    Key key;
    key.shape = shape;
    key.radiusX = radiusX;
    key.radiusY = radiusY;
    key.traced = true;
    key.dense = true;
    key.tracedKey = traced;
    key.tracedKey.traced.fastRounding = false;

    const auto value = [&build]() {
        Value built;
        built.dense = std::make_shared<const BokehDenseKernel>(build());

        return built;
    };

    return lookup(key, value, cancelled).dense;
}

BokehRunCache::Runs
BokehRunCache::runs(const BokehShapeParams& shape,
                    double radiusX,
                    double radiusY)
{
    Key key;
    key.shape = shape;
    key.radiusX = radiusX;
    key.radiusY = radiusY;

    return lookupRuns(key, [&shape, radiusX, radiusY]() {
        return BokehKernel::gatherKernel(shape, radiusX, radiusY).runs();
    });
}

BokehRunCache::Runs
BokehRunCache::imageRuns(const float* values,
                         int width,
                         int height,
                         uint64_t hash,
                         double radiusX,
                         double radiusY,
                         const BokehClip& clip)
{
    Key key;
    key.shape.shape = BokehShape::Image;
    key.shape.clip = clip;
    key.image = true;
    key.imageHash = hash;
    key.imageWidth = width;
    key.imageHeight = height;
    key.radiusX = radiusX;
    key.radiusY = radiusY;

    return lookupRuns(key, [values, width, height, radiusX, radiusY, &clip]() {
        return BokehKernel::fromImage(values, width, height, radiusX, radiusY, nullptr, clip).runs();
    });
}

uint64_t
BokehRunCache::imageHash(const float* values,
                         int width,
                         int height)
{
    // FNV-1a over the size and the values' bits.
    uint64_t hash = 14695981039346656037ull;
    const auto mix = [&hash](uint32_t word) {
        for (int b = 0; b < 4; ++b) {
            hash ^= (word >> (8 * b)) & 0xffu;
            hash *= 1099511628211ull;
        }
    };
    mix((uint32_t)width);
    mix((uint32_t)height);
    const std::size_t count = (std::size_t)std::max(0, width) * (std::size_t)std::max(0, height);
    for (std::size_t i = 0; i < count; ++i) {
        mix(std::bit_cast<uint32_t>(values[i]));
    }

    return hash;
}

void
LensRunTally::add(std::size_t table,
                  const BokehRunCache::Runs& kernel)
{
    if (!kernel || kernel->empty()) {
        return;
    }
    const std::lock_guard<std::mutex> lock(_mutex);
    if (_stored.emplace(table, kernel.get()).second) {
        _bytes += (uint64_t)kernel->size() * 4 * sizeof(uint32_t);
        if (_bytes > _limit) {
            _over.store(true, std::memory_order_relaxed);
        }
    }
}

void
appendLensRunTable(const LensBandRuns& runs,
                   const LensBand& band,
                   std::vector<uint32_t>* words,
                   std::size_t* table)
{
    const std::size_t n = runs.size(band);
    const std::size_t stride = lensRunTableWords(runs);
    *table = words->size();
    words->resize(*table + stride * n, 0u);
    std::map<const std::vector<BokehRun>*, std::pair<uint32_t, uint32_t>> stored;
    for (std::size_t k = 0; k < n; ++k) {
        const BokehRunCache::Runs& kernel = runs.runs[k];
        if (!kernel || kernel->empty()) {
            continue;
        }
        std::map<const std::vector<BokehRun>*, std::pair<uint32_t, uint32_t>>::const_iterator found = stored.find(kernel.get());
        if (found == stored.end()) {
            const std::pair<uint32_t, uint32_t> entry((uint32_t)words->size(), (uint32_t)kernel->size());
            for (const BokehRun& run : *kernel) {
                words->push_back((uint32_t)run.dy);
                words->push_back((uint32_t)run.dx0);
                words->push_back((uint32_t)run.length);
                words->push_back(std::bit_cast<uint32_t>(run.weight));
            }
            found = stored.emplace(kernel.get(), entry).first;
        }
        uint32_t* const entry = words->data() + *table + stride * k;
        entry[0] = found->second.first;
        entry[1] = found->second.second;
        if (stride > 2) {
            const LensCellCentre& c = runs.centres[k];
            entry[2] = std::bit_cast<uint32_t>((float)c.x);
            entry[3] = std::bit_cast<uint32_t>((float)c.y);
            entry[4] = (uint32_t)c.loX;
            entry[5] = (uint32_t)c.hiX;
            entry[6] = (uint32_t)c.loY;
            entry[7] = (uint32_t)c.hiY;
        }
    }
}

LensCellCentre
lensCellCentre(const std::vector<BokehRun>& runs,
               int capX,
               int capY)
{
    LensCellCentre centre;
    double sum = 0.;
    double sumX = 0.;
    double sumY = 0.;
    int minX = 0;
    int maxX = 0;
    int minY = 0;
    int maxY = 0;
    bool any = false;
    for (const BokehRun& run : runs) {
        const double w = (double)run.weight * run.length;
        sum += w;
        sumX += w * (run.dx0 + 0.5 * (run.length - 1));
        sumY += w * run.dy;
        const int last = run.dx0 + run.length - 1;
        minX = any ? std::min(minX, run.dx0) : run.dx0;
        maxX = any ? std::max(maxX, last) : last;
        minY = any ? std::min(minY, run.dy) : run.dy;
        maxY = any ? std::max(maxY, run.dy) : run.dy;
        any = true;
    }
    if (!any || !(sum > 0.) || !std::isfinite(sum)) {
        return centre;
    }
    centre.x = sumX / sum;
    centre.y = sumY / sum;
    centre.loX = std::min(0, -capX - minX);
    centre.hiX = std::max(0, capX - maxX);
    centre.loY = std::min(0, -capY - minY);
    centre.hiY = std::max(0, capY - maxY);

    return centre;
}

LensBlendScratch::LensBlendScratch(std::size_t n)
    : acc(std::max<std::size_t>(1, n))
    , sum(std::max<std::size_t>(1, n))
    , gathered(std::max<std::size_t>(1, n))
    , weight(4 * std::max<std::size_t>(1, n))
    , key(4 * 3 * std::max<std::size_t>(1, n))
    , moveX(4 * std::max<std::size_t>(1, n))
{
}

namespace {

// The weight of the higher of two cells at a fraction t of the way between their centres: 0 up to
// the band around their common edge, 1 past it, linear across it.
double
bandWeight(double t)
{
    return std::clamp((t - 0.5) / kLensBlendBand + 0.5, 0., 1.);
}

} // anon namespace

void
lensBlendRow(const LensAberration& lens,
             const LensBandRuns& runs,
             const LensBand& band,
             int group,
             int originX,
             int originY,
             int y,
             int x1,
             int x2,
             LensBlendScratch* scratch,
             const LensBlendGather& gather,
             float* dst)
{
    const int n = x2 - x1;
    if (n <= 0) {
        return;
    }
    const int iLo = runs.cells.i1 - runs.margin;
    const int iHi = runs.cells.i1 + runs.cells.columns + runs.margin - 2;
    const int jLo = band.j1 - runs.margin;
    const int jHi = band.j2 + runs.margin - 2;
    double fx = 0.;
    double fy = 0.;
    lens.gridPosition(originX + x1, originY + y, &fx, &fy);
    const int j0 = std::clamp((int)std::floor(fy), jLo, jHi);
    const double ty = std::clamp(fy - j0, 0., 1.);
    const double by = bandWeight(ty);
    float* const weight = scratch->weight.data();
    int* const key = scratch->key.data();
    int* const moveX = scratch->moveX.data();
    for (int p = 0; p < n; ++p) {
        lens.gridPosition(originX + x1 + p, originY + y, &fx, &fy);
        const int i0 = std::clamp((int)std::floor(fx), iLo, iHi);
        const double tx = std::clamp(fx - i0, 0., 1.);
        const double bx = bandWeight(tx);
        const LensCellCentre* c[4];
        double sx = 0.;
        double sy = 0.;
        for (int q = 0; q < 4; ++q) {
            const int a = q & 1;
            const int b = q >> 1;
            c[q] = &runs.centres[runs.index(band, group, i0 + a, j0 + b)];
            const double w = (a ? tx : 1. - tx) * (b ? ty : 1. - ty);
            sx += w * c[q]->x;
            sy += w * c[q]->y;
        }
        for (int q = 0; q < 4; ++q) {
            const int a = q & 1;
            const int b = q >> 1;
            const double w = (a ? bx : 1. - bx) * (b ? by : 1. - by);
            weight[(std::size_t)q * n + p] = (float)w;
            int* const k = key + ((std::size_t)q * n + p) * 3;
            k[0] = i0 + a;
            k[1] = j0 + b;
            // Whole pixels, so that a moved kernel is the cell's own, bit for bit.
            k[2] = std::clamp((int)std::lround(sy - c[q]->y), c[q]->loY, c[q]->hiY);
            moveX[(std::size_t)q * n + p] = std::clamp((int)std::lround(sx - c[q]->x), c[q]->loX, c[q]->hiX);
        }
    }
    double* const sum = scratch->sum.data();
    float* const gathered = scratch->gathered.data();
    std::fill(sum, sum + n, 0.);
    for (int q = 0; q < 4; ++q) {
        const float* const w = weight + (std::size_t)q * n;
        const int* const k = key + (std::size_t)q * n * 3;
        int p = 0;
        while (p < n) {
            if (!(w[p] > 0.f)) {
                ++p;
                continue;
            }
            const int* const first = k + (std::size_t)p * 3;
            int e = p + 1;
            while ((e < n) && (w[e] > 0.f) && std::equal(first, first + 3, k + (std::size_t)e * 3)) {
                ++e;
            }
            gather(first[0], first[1], first[2], x1 + p, x1 + e, moveX + (std::size_t)q * n + p, gathered + p);
            for (int t = p; t < e; ++t) {
                sum[t] += (double)w[t] * gathered[t];
            }
            p = e;
        }
    }
    for (int p = 0; p < n; ++p) {
        dst[p] = (float)sum[p];
    }
} // lensBlendRow

RectI
lensBlendCellRect(const LensAberration& lens,
                  const LensBandRuns& runs,
                  const LensBand& band,
                  int i,
                  int j,
                  int originX,
                  int originY,
                  const RectI& area)
{
    if ((area.x1 >= area.x2) || (area.y1 >= area.y2)) {
        return RectI();
    }
    const int iLo = runs.cells.i1 - runs.margin;
    const int iHi = runs.cells.i1 + runs.cells.columns + runs.margin - 2;
    const int jLo = band.j1 - runs.margin;
    const int jHi = band.j2 + runs.margin - 2;
    // As lensBlendRow() picks them: the lower cell weighs 1 - b and the higher b.
    const auto reads = [](double f, int lo, int hi, int cell) {
        const int k0 = std::clamp((int)std::floor(f), lo, hi);
        const double b = bandWeight(std::clamp(f - k0, 0., 1.));

        return ((k0 == cell) && (b < 1.)) || ((k0 + 1 == cell) && (b > 0.));
    };
    double fx = 0.;
    double fy = 0.;
    int x1 = area.x2;
    int x2 = area.x1;
    for (int x = area.x1; x < area.x2; ++x) {
        lens.gridPosition(originX + x, originY + area.y1, &fx, &fy);
        if (reads(fx, iLo, iHi, i)) {
            x1 = std::min(x1, x);
            x2 = x + 1;
        }
    }
    int y1 = area.y2;
    int y2 = area.y1;
    for (int y = std::max(area.y1, band.y1 - originY); y < std::min(area.y2, band.y2 - originY); ++y) {
        lens.gridPosition(originX + area.x1, originY + y, &fx, &fy);
        if (reads(fy, jLo, jHi, j)) {
            y1 = std::min(y1, y);
            y2 = y + 1;
        }
    }
    if ((x1 >= x2) || (y1 >= y2)) {
        return RectI();
    }

    return RectI(x1, y1, x2, y2);
} // lensBlendCellRect

void
lensBlendGatherRow(const LensAberration& lens,
                   const LensBandRuns& runs,
                   const LensBand& band,
                   int group,
                   const double* tables,
                   int width,
                   int height,
                   int originX,
                   int originY,
                   int y,
                   int x1,
                   int x2,
                   EdgeMode edgeMode,
                   LensBlendScratch* scratch,
                   float* dst)
{
    const LensBlendGather gather = [&](int i, int j, int dy, int xa, int xb, const int* moveX, float* out) {
        bokehGatherRow(tables, width, height, runs.at(band, group, i, j), y - dy, xa, xb, edgeMode, scratch->acc.data(), out, moveX);
    };
    lensBlendRow(lens, runs, band, group, originX, originY, y, x1, x2, scratch, gather, dst);
}

void
appendLensCellMaps(const LensAberration& lens,
                   const LensCells& cells,
                   const RectI& output,
                   std::vector<uint32_t>* words,
                   std::size_t* columnMap,
                   std::size_t* rowMap)
{
    *columnMap = words->size();
    lens.forEachSegment(output.x1, output.x2, [&](int xa, int xb, int i) {
        words->insert(words->end(), (std::size_t)(xb - xa), (uint32_t)(i - cells.i1));
    });
    *rowMap = words->size();
    for (int y = output.y1; y < output.y2; ++y) {
        words->push_back((uint32_t)(lens.rowOf(y) - cells.j1));
    }
}

void
appendLensBlendMaps(const LensAberration& lens,
                    const LensCells& cells,
                    const RectI& output,
                    std::vector<uint32_t>* words,
                    std::size_t* columnMap,
                    std::size_t* rowMap)
{
    const int iLo = cells.i1 - 1;
    const int iHi = cells.i1 + cells.columns - 1;
    const int jLo = cells.j1 - 1;
    const int jHi = cells.j1 + cells.rows - 1;
    double fx = 0.;
    double fy = 0.;
    const auto append = [words](int k, double t) {
        words->push_back((uint32_t)k);
        words->push_back(std::bit_cast<uint32_t>((float)t));
        words->push_back(std::bit_cast<uint32_t>((float)bandWeight(t)));
    };
    *columnMap = words->size();
    for (int x = output.x1; x < output.x2; ++x) {
        lens.gridPosition(x, output.y1, &fx, &fy);
        const int i0 = std::clamp((int)std::floor(fx), iLo, iHi);
        append(i0 - iLo, std::clamp(fx - i0, 0., 1.));
    }
    *rowMap = words->size();
    for (int y = output.y1; y < output.y2; ++y) {
        lens.gridPosition(output.x1, y, &fx, &fy);
        const int j0 = std::clamp((int)std::floor(fy), jLo, jHi);
        append(j0 - jLo, std::clamp(fy - j0, 0., 1.));
    }
}

NATRON_NAMESPACE_EXIT
