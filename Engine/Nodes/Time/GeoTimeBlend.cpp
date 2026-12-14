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

constexpr std::size_t kPagesPerAbortCheck = 64;

constexpr std::array<GeoAttribClassEnum, kGeoAttribClassCount> kAllClasses = {
    eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive, eGeoAttribClassDetail
};

bool
sameIndexMap(const GeoIndexMap& a,
             const GeoIndexMap& b)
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
pageSharedByAll(const std::vector<const GeoAttribute*>& sources,
                const GeoAttribute& base,
                std::size_t pageIndex)
{
    const GeoPageConstPtr& basePage = base.values().page(pageIndex);
    for (const GeoAttribute* source : sources) {
        const GeoPageConstPtr& page = source->values().page(pageIndex);
        if (page == basePage) {
            continue;
        }
        if (page->isConstant() && basePage->isConstant()
            && std::memcmp(page->data(), basePage->data(), page->elementBytes()) == 0) {
            continue;
        }

        return false;
    }

    return true;
}

template <typename T>
void
blendPage(const std::vector<const GeoAttribute*>& sources,
          const std::vector<double>& weights,
          const GeoAttribute& base,
          GeoAttribute& out,
          std::size_t pageIndex)
{
    const std::size_t n = base.pageElementCount(pageIndex);
    const std::size_t tupleSize = static_cast<std::size_t>(base.tupleSize());
    const GeoTypeInfoEnum typeInfo = base.typeInfo();
    const bool quaternion = typeInfo == eGeoTypeInfoQuaternion;
    const bool unit = quaternion || typeInfo == eGeoTypeInfoNormal;
    const GeoPageView<T> baseView = base.pageView<T>(pageIndex);

    std::vector<double> acc(n * tupleSize, 0.);
    for (std::size_t f = 0; f < sources.size(); ++f) {
        const GeoPageView<T> view = sources[f]->pageView<T>(pageIndex);
        const double w = weights[f];
        for (std::size_t e = 0; e < n; ++e) {
            const T* t = view.tuple(e);
            double we = w;
            // q and -q are the same rotation; averaging them unaligned can cancel to zero.
            if (quaternion) {
                const T* b = baseView.tuple(e);
                double dot = 0.;
                for (std::size_t c = 0; c < tupleSize; ++c) {
                    dot += double(t[c]) * double(b[c]);
                }
                if (dot < 0.) {
                    we = -w;
                }
            }
            double* a = acc.data() + e * tupleSize;
            for (std::size_t c = 0; c < tupleSize; ++c) {
                a[c] += we * double(t[c]);
            }
        }
    }

    T* dst = out.pageForWriting<T>(pageIndex);
    for (std::size_t e = 0; e < n; ++e) {
        const double* a = acc.data() + e * tupleSize;
        T* d = dst + e * tupleSize;
        double scale = 1.;
        if (unit) {
            double len2 = 0.;
            for (std::size_t c = 0; c < tupleSize; ++c) {
                len2 += a[c] * a[c];
            }
            const double len = std::sqrt(len2);
            if (!(len > 0.) || !std::isfinite(len)) {
                const T* b = baseView.tuple(e);
                std::copy_n(b, tupleSize, d);
                continue;
            }
            scale = 1. / len;
        }
        for (std::size_t c = 0; c < tupleSize; ++c) {
            d[c] = static_cast<T>(a[c] * scale);
        }
    }
}

template <typename T>
bool
blendAttribute(GeoDetailBuilder& builder,
               GeoAttribClassEnum cls,
               const GeoAttribute& base,
               const std::vector<const GeoAttribute*>& sources,
               const std::vector<double>& weights,
               const std::function<bool()>& aborted,
               bool* changed)
{
    GeoAttribute* out = nullptr;
    const std::size_t pages = base.pageCount();
    std::vector<std::size_t> changing;
    for (std::size_t chunk = 0; chunk < pages; chunk += kPagesPerAbortCheck) {
        if (aborted && aborted()) {
            return false;
        }
        const std::size_t chunkEnd = std::min(pages, chunk + kPagesPerAbortCheck);
        changing.clear();
        for (std::size_t p = chunk; p < chunkEnd; ++p) {
            if (!pageSharedByAll(sources, base, p)) {
                changing.push_back(p);
            }
        }
        if (changing.empty()) {
            continue;
        }
        if (!out) {
            out = builder.attributeForWriting(cls, base.name());
        }
        out->makePageTableUnique();
        geoParallelFor(changing.size(), [&](std::size_t k) { blendPage<T>(sources, weights, base, *out, changing[k]); }, 2);
        *changed = true;
    }

    return true;
}

} // anonymous namespace

bool
geoTimeBlendCompatible(const GeoDetail& a,
                       const GeoDetail& b)
{
    if (!a.sharedGrids().empty() || !b.sharedGrids().empty()) {
        return false;
    }
    if (!sameIndexMap(a.pointMap(), b.pointMap()) || !sameIndexMap(a.vertexMap(), b.vertexMap())
        || !sameIndexMap(a.primitiveMap(), b.primitiveMap())) {
        return false;
    }
    for (GeoAttribClassEnum cls : kAllClasses) {
        if (!sameAttributes(a, b, cls)) {
            return false;
        }
    }

    return a.topology().sameLayout(b.topology());
}

GeoDetailConstPtr
geoTimeBlend(std::span<const GeoTimeBlendFrame> frames,
             const std::function<bool()>& aborted)
{
    std::vector<const GeoTimeBlendFrame*> used;
    used.reserve(frames.size());
    const GeoTimeBlendFrame* base = nullptr;
    for (const GeoTimeBlendFrame& frame : frames) {
        if (!frame.detail || !(frame.weight > 0.)) {
            continue;
        }
        used.push_back(&frame);
        if (!base || frame.weight > base->weight) {
            base = &frame;
        }
    }
    if (!base) {
        return GeoDetailConstPtr();
    }
    if (used.size() == 1) {
        return base->detail;
    }

    double weightSum = 0.;
    for (const GeoTimeBlendFrame* frame : used) {
        if (aborted && aborted()) {
            return GeoDetailConstPtr();
        }
        if (frame->detail != base->detail && !geoTimeBlendCompatible(*base->detail, *frame->detail)) {
            return base->detail;
        }
        weightSum += frame->weight;
    }
    std::vector<double> weights;
    weights.reserve(used.size());
    for (const GeoTimeBlendFrame* frame : used) {
        weights.push_back(frame->weight / weightSum);
    }

    const GeoDetail& baseDetail = *base->detail;
    GeoDetailBuilder builder(baseDetail);
    bool changed = false;
    std::vector<const GeoAttribute*> sources(used.size());
    for (GeoAttribClassEnum cls : kAllClasses) {
        const std::size_t count = baseDetail.attributeCount(cls);
        for (std::size_t i = 0; i < count; ++i) {
            const GeoAttribute& attr = baseDetail.attribute(cls, i);
            if (!isBlendable(attr)) {
                continue;
            }
            for (std::size_t f = 0; f < used.size(); ++f) {
                sources[f] = used[f]->detail->findAttribute(cls, attr.name());
            }
            const bool finished = attr.storage() == eGeoStorageFloat32
                ? blendAttribute<float>(builder, cls, attr, sources, weights, aborted, &changed)
                : blendAttribute<double>(builder, cls, attr, sources, weights, aborted, &changed);
            if (!finished) {
                return GeoDetailConstPtr();
            }
        }
    }
    if (!changed) {
        return base->detail;
    }
    if (aborted && aborted()) {
        return GeoDetailConstPtr();
    }

    return std::make_shared<const GeoDetail>(builder.finish());
}

NATRON_NAMESPACE_EXIT
