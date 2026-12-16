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

#include "Engine/Geo/GeoAttribRamp.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <span>

NATRON_NAMESPACE_ENTER

namespace {
struct RampKey {
    float r, g, b;
};

constexpr RampKey kInfraRed[] = {
    { 0.f, 0.f, 0.f },
    { 0.25f, 0.f, 0.45f },
    { 0.75f, 0.08f, 0.25f },
    { 1.f, 0.5f, 0.f },
    { 1.f, 0.9f, 0.2f },
    { 1.f, 1.f, 1.f },
};
constexpr RampKey kViridis[] = {
    { 0.267f, 0.005f, 0.329f },
    { 0.230f, 0.322f, 0.546f },
    { 0.128f, 0.567f, 0.551f },
    { 0.370f, 0.789f, 0.383f },
    { 0.993f, 0.906f, 0.144f },
};
constexpr RampKey kGrey[] = { { 0.f, 0.f, 0.f }, { 1.f, 1.f, 1.f } };
constexpr RampKey kBlueWhiteRed[] = { { 0.f, 0.f, 1.f }, { 1.f, 1.f, 1.f }, { 1.f, 0.f, 0.f } };

template <std::size_t N>
GeoColour3
evalKeys(const RampKey (&keys)[N], double t)
{
    const double x = t * static_cast<double>(N - 1);
    const std::size_t i = std::min(static_cast<std::size_t>(x), N - 2);
    const float f = static_cast<float>(x - static_cast<double>(i));
    const RampKey& a = keys[i];
    const RampKey& b = keys[i + 1];
    return GeoColour3 { a.r + (b.r - a.r) * f, a.g + (b.g - a.g) * f, a.b + (b.b - a.b) * f };
}

const GeoAttribClassEnum kAutoOrder[] = {
    eGeoAttribClassPoint,
    eGeoAttribClassVertex,
    eGeoAttribClassPrimitive,
    eGeoAttribClassDetail,
};

bool
resolveAttribute(const GeoDetail& detail,
                 const GeoVisualiser& v,
                 GeoAttribClassEnum& cls,
                 const GeoAttribute*& attr)
{
    attr = nullptr;
    if (v.attributeClass == eGeoVisualiserClassAuto) {
        for (GeoAttribClassEnum c : kAutoOrder) {
            if ((attr = detail.findAttribute(c, v.attribute))) {
                cls = c;
                return true;
            }
        }
        return false;
    }
    switch (v.attributeClass) {
    case eGeoVisualiserClassPoint:
        cls = eGeoAttribClassPoint;
        break;
    case eGeoVisualiserClassVertex:
        cls = eGeoAttribClassVertex;
        break;
    case eGeoVisualiserClassPrimitive:
        cls = eGeoAttribClassPrimitive;
        break;
    default:
        cls = eGeoAttribClassDetail;
        break;
    }
    attr = detail.findAttribute(cls, v.attribute);

    return attr != nullptr;
}

template <typename T>
void
readTuple(const GeoAttribute& a,
          std::size_t offset,
          double* out)
{
    T buf[GeoAttribute::kMaxTupleSize];
    const int n = a.tupleSize();
    a.getTuple<T>(offset, std::span<T>(buf, static_cast<std::size_t>(n)));
    for (int i = 0; i < n; ++i) {
        out[i] = static_cast<double>(buf[i]);
    }
}

void
readElement(const GeoAttribute& a,
            std::size_t offset,
            double* out)
{
    switch (a.storage()) {
    case eGeoStorageInt32:
        readTuple<std::int32_t>(a, offset, out);
        break;
    case eGeoStorageInt64:
        readTuple<std::int64_t>(a, offset, out);
        break;
    case eGeoStorageFloat32:
        readTuple<float>(a, offset, out);
        break;
    default:
        readTuple<double>(a, offset, out);
        break;
    }
}

double
reduceElement(const double* v,
              int n,
              GeoVisualiserReductionEnum reduction)
{
    if (n == 1) {
        return v[0];
    }
    switch (reduction) {
    case eGeoVisualiserReductionComponentX:
        return v[0];
    case eGeoVisualiserReductionComponentY:
        return n > 1 ? v[1] : 0.;
    case eGeoVisualiserReductionComponentZ:
        return n > 2 ? v[2] : 0.;
    case eGeoVisualiserReductionComponentSum: {
        double s = 0.;
        for (int i = 0; i < n; ++i) {
            s += v[i];
        }
        return s;
    }
    default: {
        double s = 0.;
        for (int i = 0; i < n; ++i) {
            s += v[i] * v[i];
        }
        return std::sqrt(s);
    }
    }
}

// f(page, firstIndex, firstOffset, count) for every run of live elements; the detail class is one element.
template <typename F>
void
forEachRun(const GeoIndexMap* map,
           std::size_t pageCount,
           F&& f)
{
    geoParallelFor(pageCount, [&](std::size_t p) {
        if (!map) {
            f(p, GeoIndex(0), GeoOffset(0), GeoOffset(1));
            return;
        }
        map->forEachLiveRunInPage(static_cast<GeoOffset>(p), [&](GeoIndex index, GeoOffset offset, GeoOffset count) {
            f(p, index, offset, count);
        }); }, 1);
}
} // namespace

GeoColour3
geoVisualiserRampColour(GeoVisualiserRampEnum ramp,
                        double t)
{
    t = std::isnan(t) ? 0. : std::clamp(t, 0., 1.);
    switch (ramp) {
    case eGeoVisualiserRampViridis:
        return evalKeys(kViridis, t);
    case eGeoVisualiserRampGrey:
        return evalKeys(kGrey, t);
    case eGeoVisualiserRampBlueWhiteRed:
        return evalKeys(kBlueWhiteRed, t);
    default:
        return evalKeys(kInfraRed, t);
    }
}

GeoAttribRampResult
geoAttribRamp(const GeoDetail& detail,
              const GeoVisualiser& visualiser)
{
    GeoAttribRampResult result;
    GeoAttribClassEnum cls = eGeoAttribClassPoint;
    const GeoAttribute* attr = nullptr;
    if (!resolveAttribute(detail, visualiser, cls, attr)) {
        result.error = "Attribute '" + visualiser.attribute + "' not found";

        return result;
    }
    if (attr->storage() == eGeoStorageString || attr->storage() == eGeoStorageDict || attr->isArray()) {
        result.error = "Attribute '" + visualiser.attribute + "' is not numeric";

        return result;
    }
    result.elementClass = cls;

    const GeoIndexMap* map = cls == eGeoAttribClassDetail ? nullptr : &detail.indexMap(cls);
    const std::size_t pageCount = map ? static_cast<std::size_t>(map->pageCount()) : 1;
    const std::size_t count = map ? static_cast<std::size_t>(map->size()) : 1;
    const int n = attr->tupleSize();
    result.colours.resize(count);
    GeoColour3* out = result.colours.data();

    if (visualiser.colourMode == eGeoVisualiserColourAsIs) {
        forEachRun(map, pageCount, [&](std::size_t, GeoIndex index, GeoOffset offset, GeoOffset runCount) {
            double v[GeoAttribute::kMaxTupleSize];
            for (GeoOffset k = 0; k < runCount; ++k) {
                readElement(*attr, static_cast<std::size_t>(offset + k), v);
                const float r = static_cast<float>(v[0]);
                out[index + k] = n >= 3 ? GeoColour3 { r, static_cast<float>(v[1]), static_cast<float>(v[2]) }
                                        : (n == 2 ? GeoColour3 { r, static_cast<float>(v[1]), 0.f } : GeoColour3 { r, r, r });
            }
        });

        return result;
    }

    const GeoVisualiserReductionEnum reduction = visualiser.reduction;
    double lo = 0.;
    double hi = 1.;
    if (visualiser.rangeMode == eGeoVisualiserRangeAuto) {
        std::vector<double> pageMin(pageCount, std::numeric_limits<double>::infinity());
        std::vector<double> pageMax(pageCount, -std::numeric_limits<double>::infinity());
        forEachRun(map, pageCount, [&](std::size_t page, GeoIndex, GeoOffset offset, GeoOffset runCount) {
            double v[GeoAttribute::kMaxTupleSize];
            double mn = pageMin[page];
            double mx = pageMax[page];
            for (GeoOffset k = 0; k < runCount; ++k) {
                readElement(*attr, static_cast<std::size_t>(offset + k), v);
                const double x = reduceElement(v, n, reduction);
                if (x < mn) {
                    mn = x;
                }
                if (x > mx) {
                    mx = x;
                }
            }
            pageMin[page] = mn;
            pageMax[page] = mx;
        });
        lo = *std::min_element(pageMin.begin(), pageMin.end());
        hi = *std::max_element(pageMax.begin(), pageMax.end());
        if (lo > hi) {
            lo = hi = 0.;
        }
    } else if (visualiser.rangeMode == eGeoVisualiserRangeMinMax) {
        lo = visualiser.rangeMin;
        hi = visualiser.rangeMax;
    } else {
        lo = visualiser.rangeCentre - visualiser.rangeWidth * 0.5;
        hi = visualiser.rangeCentre + visualiser.rangeWidth * 0.5;
    }
    result.hasRange = true;
    result.rangeMin = lo;
    result.rangeMax = hi;

    const double width = hi - lo;
    const GeoVisualiserOutsideEnum outside = visualiser.outside;
    const GeoVisualiserRampEnum ramp = visualiser.ramp;
    const GeoColour3 black { 0.f, 0.f, 0.f };
    forEachRun(map, pageCount, [&](std::size_t, GeoIndex index, GeoOffset offset, GeoOffset runCount) {
        double v[GeoAttribute::kMaxTupleSize];
        for (GeoOffset k = 0; k < runCount; ++k) {
            readElement(*attr, static_cast<std::size_t>(offset + k), v);
            const double x = reduceElement(v, n, reduction);
            GeoColour3 c = black;
            if (width == 0.) {
                c = geoVisualiserRampColour(ramp, 0.5);
            } else if (!std::isnan(x)) {
                double t = (x - lo) / width;
                if (t < 0. || t > 1.) {
                    if (outside == eGeoVisualiserOutsideRollCyclically) {
                        t -= std::floor(t);
                        c = geoVisualiserRampColour(ramp, t);
                    } else if (outside == eGeoVisualiserOutsideClamp) {
                        c = geoVisualiserRampColour(ramp, t);
                    }
                } else {
                    c = geoVisualiserRampColour(ramp, t);
                }
            }
            out[index + k] = c;
        }
    });

    return result;
}

NATRON_NAMESPACE_EXIT
