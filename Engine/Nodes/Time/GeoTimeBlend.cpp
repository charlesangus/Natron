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

#include "GeoTimeBlend.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Geo/GeoPage.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr std::size_t kComponentsPerAbortCheck = std::size_t(1) << 20;
constexpr std::size_t kRunsPerAbortCheck = std::size_t(1) << 16;

constexpr std::array<GeoAttribClassEnum, kGeoAttribClassCount> kAllClasses = {
    eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive, eGeoAttribClassDetail
};

bool
isAborted(const std::function<bool()>& aborted)
{
    return aborted && aborted();
}

bool
sameIndexMap(const GeoIndexMap& a,
             const GeoIndexMap& b,
             const std::function<bool()>& aborted)
{
    if (a.offsetSize() != b.offsetSize() || a.size() != b.size()) {
        return false;
    }
    if (a.size() == a.offsetSize()) {
        return true;
    }
    std::vector<std::array<GeoOffset, 2>> runs;
    a.forEachLiveRun([&](GeoIndex, GeoOffset offset, GeoOffset count) {
        runs.push_back({ offset, count });
    });
    std::size_t i = 0;
    bool same = true;
    b.forEachLiveRun([&](GeoIndex, GeoOffset offset, GeoOffset count) {
        if (!same) {
            return;
        }
        if (((i % kRunsPerAbortCheck) == 0) && isAborted(aborted)) {
            same = false;

            return;
        }
        same = i < runs.size() && runs[i][0] == offset && runs[i][1] == count;
        ++i;
    });

    return same && i == runs.size();
}

bool
sameAttributes(const GeoDetail& a,
               const GeoDetail& b,
               GeoAttribClassEnum cls)
{
    const std::size_t count = a.attributeCount(cls);
    if (count != b.attributeCount(cls)) {
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const GeoAttribute& attr = a.attribute(cls, i);
        const GeoAttribute* other = b.findAttribute(cls, attr.name());
        if (!other || !(other->desc() == attr.desc())) {
            return false;
        }
    }

    return true;
}

bool
isBlendable(const GeoAttribute& attr)
{
    return !attr.isArray() && (attr.storage() == eGeoStorageFloat32 || attr.storage() == eGeoStorageFloat64);
}

bool
samePage(const GeoAttribute& frame,
         const GeoAttribute& base,
         std::size_t pageIndex)
{
    const GeoPageConstPtr& basePage = base.values().page(pageIndex);
    const GeoPageConstPtr& page = frame.values().page(pageIndex);

    return (page == basePage)
        || (page->isConstant() && basePage->isConstant() && std::memcmp(page->data(), basePage->data(), page->elementBytes()) == 0);
}

template <typename Body>
bool
forEachPageChunk(const GeoAttribute& attr,
                 const std::vector<std::size_t>& pages,
                 const std::function<bool()>& aborted,
                 Body&& body)
{
    const std::size_t tupleSize = std::max<std::size_t>(1, static_cast<std::size_t>(attr.tupleSize()));
    std::size_t begin = 0;
    while (begin < pages.size()) {
        if (isAborted(aborted)) {
            return false;
        }
        std::size_t end = begin;
        std::size_t components = 0;
        do {
            components += attr.pageElementCount(pages[end]) * tupleSize;
            ++end;
        } while (end < pages.size() && components < kComponentsPerAbortCheck);
        geoParallelFor(end - begin, [&](std::size_t k) { body(pages[begin + k]); }, 2);
        begin = end;
    }

    return true;
}

// The weighted sum, over the frames added so far, of each frame's difference from the base frame,
// for the pages where some frame differs. Summing differences leaves every page a frame shares
// with the base at zero, so a page's sum is first allocated by the first frame differing on it.
struct AttributeSum {
    GeoAttribClassEnum cls = eGeoAttribClassPoint;
    const GeoAttribute* base = nullptr;
    std::vector<std::unique_ptr<double[]>> pages;
    bool any = false;
};

bool
isQuaternion(const GeoAttribute& attr)
{
    return attr.typeInfo() == eGeoTypeInfoQuaternion;
}

template <typename T>
void
addPage(AttributeSum& sum,
        const GeoAttribute& frame,
        double weight,
        std::size_t pageIndex)
{
    const GeoAttribute& base = *sum.base;
    const std::size_t n = base.pageElementCount(pageIndex);
    const std::size_t tupleSize = static_cast<std::size_t>(base.tupleSize());
    const bool quaternion = isQuaternion(base);
    const GeoPageView<T> baseView = base.pageView<T>(pageIndex);
    const GeoPageView<T> view = frame.pageView<T>(pageIndex);
    std::unique_ptr<double[]>& acc = sum.pages[pageIndex];
    if (!acc) {
        acc = std::make_unique<double[]>(n * tupleSize);
    }
    for (std::size_t e = 0; e < n; ++e) {
        const T* t = view.tuple(e);
        const T* b = baseView.tuple(e);
        double sign = 1.;
        // q and -q are the same rotation; averaging them unaligned can cancel to zero.
        if (quaternion) {
            double dot = 0.;
            for (std::size_t c = 0; c < tupleSize; ++c) {
                dot += double(t[c]) * double(b[c]);
            }
            if (dot < 0.) {
                sign = -1.;
            }
        }
        double* a = acc.get() + e * tupleSize;
        for (std::size_t c = 0; c < tupleSize; ++c) {
            a[c] += weight * (sign * double(t[c]) - double(b[c]));
        }
    }
}

template <typename T>
bool
addAttribute(AttributeSum& sum,
             const GeoAttribute& frame,
             double weight,
             const std::function<bool()>& aborted)
{
    const std::size_t pageCount = sum.base->pageCount();
    std::vector<std::size_t> changing;
    for (std::size_t p = 0; p < pageCount; ++p) {
        if (!samePage(frame, *sum.base, p)) {
            changing.push_back(p);
        }
    }
    if (changing.empty()) {
        return true;
    }
    sum.any = true;

    return forEachPageChunk(*sum.base, changing, aborted, [&](std::size_t p) { addPage<T>(sum, frame, weight, p); });
}

template <typename T>
void
writePage(AttributeSum& sum,
          double weightSum,
          GeoAttribute& out,
          std::size_t pageIndex)
{
    const GeoAttribute& base = *sum.base;
    const std::size_t n = base.pageElementCount(pageIndex);
    const std::size_t tupleSize = static_cast<std::size_t>(base.tupleSize());
    const bool unit = isQuaternion(base) || base.typeInfo() == eGeoTypeInfoNormal;
    const GeoPageView<T> baseView = base.pageView<T>(pageIndex);
    std::unique_ptr<double[]> acc = std::move(sum.pages[pageIndex]);
    const double inverse = 1. / weightSum;
    std::vector<double> mean(tupleSize);
    T* dst = out.pageForWriting<T>(pageIndex);
    for (std::size_t e = 0; e < n; ++e) {
        const T* b = baseView.tuple(e);
        const double* a = acc.get() + e * tupleSize;
        T* d = dst + e * tupleSize;
        double len2 = 0.;
        for (std::size_t c = 0; c < tupleSize; ++c) {
            mean[c] = double(b[c]) + a[c] * inverse;
            len2 += mean[c] * mean[c];
        }
        double scale = 1.;
        if (unit) {
            const double len = std::sqrt(len2);
            if (!(len > 0.) || !std::isfinite(len)) {
                std::copy_n(b, tupleSize, d);
                continue;
            }
            scale = 1. / len;
        }
        for (std::size_t c = 0; c < tupleSize; ++c) {
            d[c] = static_cast<T>(mean[c] * scale);
        }
    }
}

template <typename T>
bool
writeAttribute(AttributeSum& sum,
               double weightSum,
               GeoDetailBuilder& builder,
               const std::function<bool()>& aborted)
{
    std::vector<std::size_t> changed;
    for (std::size_t p = 0; p < sum.pages.size(); ++p) {
        if (sum.pages[p]) {
            changed.push_back(p);
        }
    }
    GeoAttribute* out = builder.attributeForWriting(sum.cls, sum.base->name());
    if (!out) {
        return false;
    }
    out->makePageTableUnique();

    return forEachPageChunk(*sum.base, changed, aborted, [&](std::size_t p) { writePage<T>(sum, weightSum, *out, p); });
}

} // anonymous namespace

struct GeoTimeBlendAccumulator::Imp {
    GeoDetailConstPtr base;
    double weightSum = 0.;
    bool blending = true;
    bool aborted = false;
    std::vector<AttributeSum> sums;
};

GeoTimeBlendAccumulator::GeoTimeBlendAccumulator(const GeoDetailConstPtr& base,
                                                 double baseWeight)
    : _imp(std::make_unique<Imp>())
{
    _imp->base = base;
    _imp->weightSum = std::max(0., baseWeight);
    if (!base) {
        _imp->blending = false;

        return;
    }
    for (GeoAttribClassEnum cls : kAllClasses) {
        const std::size_t count = base->attributeCount(cls);
        for (std::size_t i = 0; i < count; ++i) {
            const GeoAttribute& attr = base->attribute(cls, i);
            if (!isBlendable(attr)) {
                continue;
            }
            AttributeSum sum;
            sum.cls = cls;
            sum.base = &attr;
            sum.pages.resize(attr.pageCount());
            _imp->sums.push_back(std::move(sum));
        }
    }
}

GeoTimeBlendAccumulator::~GeoTimeBlendAccumulator()
{
}

bool
GeoTimeBlendAccumulator::add(const GeoDetail& frame,
                             double weight,
                             const std::function<bool()>& aborted)
{
    if (_imp->aborted) {
        return false;
    }
    if (!_imp->blending || !(weight > 0.)) {
        return true;
    }
    if (&frame == _imp->base.get()) {
        _imp->weightSum += weight;

        return true;
    }
    if (!geoTimeBlendCompatible(*_imp->base, frame, aborted)) {
        if (isAborted(aborted)) {
            _imp->aborted = true;

            return false;
        }
        _imp->blending = false;
        _imp->sums.clear();

        return true;
    }
    for (AttributeSum& sum : _imp->sums) {
        const GeoAttribute* source = frame.findAttribute(sum.cls, sum.base->name());
        const bool finished = sum.base->storage() == eGeoStorageFloat32
            ? addAttribute<float>(sum, *source, weight, aborted)
            : addAttribute<double>(sum, *source, weight, aborted);
        if (!finished) {
            _imp->aborted = true;
            _imp->sums.clear();

            return false;
        }
    }
    _imp->weightSum += weight;

    return true;
}

bool
GeoTimeBlendAccumulator::blending() const
{
    return _imp->blending;
}

GeoDetailConstPtr
GeoTimeBlendAccumulator::result(const std::function<bool()>& aborted)
{
    if (_imp->aborted) {
        return GeoDetailConstPtr();
    }
    bool any = false;
    for (const AttributeSum& sum : _imp->sums) {
        any = any || sum.any;
    }
    if (!_imp->blending || !any || !(_imp->weightSum > 0.)) {
        return _imp->base;
    }
    GeoDetailBuilder builder(*_imp->base);
    for (AttributeSum& sum : _imp->sums) {
        if (!sum.any) {
            continue;
        }
        const bool finished = sum.base->storage() == eGeoStorageFloat32
            ? writeAttribute<float>(sum, _imp->weightSum, builder, aborted)
            : writeAttribute<double>(sum, _imp->weightSum, builder, aborted);
        if (!finished) {
            _imp->aborted = true;
            _imp->sums.clear();

            return GeoDetailConstPtr();
        }
    }
    _imp->sums.clear();
    if (isAborted(aborted)) {
        _imp->aborted = true;

        return GeoDetailConstPtr();
    }

    return std::make_shared<const GeoDetail>(builder.finish());
}

bool
geoTimeBlendCompatible(const GeoDetail& a,
                       const GeoDetail& b,
                       const std::function<bool()>& aborted)
{
    if (!a.sharedGrids().empty() || !b.sharedGrids().empty()) {
        return false;
    }
    if (!sameIndexMap(a.pointMap(), b.pointMap(), aborted) || !sameIndexMap(a.vertexMap(), b.vertexMap(), aborted)
        || !sameIndexMap(a.primitiveMap(), b.primitiveMap(), aborted)) {
        return false;
    }
    for (GeoAttribClassEnum cls : kAllClasses) {
        if (!sameAttributes(a, b, cls)) {
            return false;
        }
    }

    return a.topology().sameLayout(b.topology(), aborted);
}

GeoDetailConstPtr
geoTimeBlend(std::span<const GeoTimeBlendFrame> frames,
             const std::function<bool()>& aborted)
{
    const GeoTimeBlendFrame* base = nullptr;
    for (const GeoTimeBlendFrame& frame : frames) {
        if (frame.detail && (frame.weight > 0.) && (!base || frame.weight > base->weight)) {
            base = &frame;
        }
    }
    if (!base) {
        return GeoDetailConstPtr();
    }
    GeoTimeBlendAccumulator accumulator(base->detail, base->weight);
    for (const GeoTimeBlendFrame& frame : frames) {
        if ((&frame == base) || !frame.detail) {
            continue;
        }
        if (isAborted(aborted) || !accumulator.add(*frame.detail, frame.weight, aborted)) {
            return GeoDetailConstPtr();
        }
        if (!accumulator.blending()) {
            break;
        }
    }

    return accumulator.result(aborted);
}

NATRON_NAMESPACE_EXIT
