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

#include "GeoAttribPaintOps.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <limits>

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Nodes/Geometry/GeoPaintMesh.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
constexpr std::size_t kAbortStride = 65536;
constexpr const char* kMaskPrefix = "__mask_";
constexpr const char* kStrokesHash = "__strokesHash";

double
blend(double out,
      double paint,
      GeoPaintModeEnum mode)
{
    switch (mode) {
    case eGeoPaintModeOver:

        return paint;
    case eGeoPaintModeAdd:

        return out + paint;
    case eGeoPaintModeMaximum:

        return std::max(out, paint);
    case eGeoPaintModeMinimum:

        return std::min(out, paint);
    case eGeoPaintModeMultiply:

        return out * paint;
    }

    return paint;
}

std::int32_t
blendInt(std::int32_t out,
         std::int32_t paint,
         GeoPaintModeEnum mode)
{
    std::int64_t r = paint;
    switch (mode) {
    case eGeoPaintModeOver:
        r = paint;
        break;
    case eGeoPaintModeAdd:
        r = (std::int64_t)out + paint;
        break;
    case eGeoPaintModeMaximum:
        r = std::max(out, paint);
        break;
    case eGeoPaintModeMinimum:
        r = std::min(out, paint);
        break;
    case eGeoPaintModeMultiply:
        r = (std::int64_t)out * paint;
        break;
    }

    return (std::int32_t)std::clamp<std::int64_t>(r, std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::max());
}

bool
applyInt(GeoPaintLayer* layer,
         const GeoPaintInput& input,
         const std::vector<float>& weights,
         const GeoPaintStroke& stroke,
         const std::function<bool()>& isAborted)
{
    if (stroke.operation == eGeoPaintStrokeSmooth) {
        return true;
    }
    const std::size_t count = std::min(weights.size(), layer->mask.size());
    for (std::size_t p = 0; p < count; ++p) {
        if (((p % kAbortStride) == 0) && isAborted()) {
            return false;
        }
        if (!(weights[p] >= 0.5f)) {
            continue;
        }
        if (stroke.operation == eGeoPaintStrokeErase) {
            layer->mask[p] = 0.f;
            continue;
        }
        const std::int32_t out = geoPaintCompositeInt(*layer, input, (GeoIndex)p);
        layer->ints[p] = blendInt(out, stroke.intValue, stroke.mode);
        layer->mask[p] = 1.f;
    }

    return true;
}
} // anonymous namespace

void
GeoPaintLayer::reset(GeoPaintAttribTypeEnum layerType,
                     GeoIndex pointCount)
{
    type = layerType;
    const std::size_t n = (std::size_t)std::max<GeoIndex>(pointCount, 0);
    values.clear();
    ints.clear();
    if (type == eGeoPaintAttribInteger) {
        ints.assign(n, 0);
    } else {
        values.assign(n * (std::size_t)tupleSize(), 0.f);
    }
    mask.assign(n, 0.f);
}

float
geoPaintComposite(const GeoPaintLayer& layer,
                  const GeoPaintInput& input,
                  GeoIndex point,
                  int component)
{
    const std::size_t i = (std::size_t)point * (std::size_t)layer.tupleSize() + (std::size_t)component;
    const float in = input.values[i];
    const float m = layer.mask[(std::size_t)point];

    return in + (layer.values[i] - in) * m;
}

std::int32_t
geoPaintCompositeInt(const GeoPaintLayer& layer,
                     const GeoPaintInput& input,
                     GeoIndex point)
{
    return (layer.mask[(std::size_t)point] >= 0.5f) ? layer.ints[(std::size_t)point] : input.ints[(std::size_t)point];
}

bool
geoPaintApplyStroke(GeoPaintLayer* layer,
                    const GeoPaintInput& input,
                    const std::vector<float>& weights,
                    const GeoPaintStroke& stroke,
                    const GeoPaintMesh& mesh,
                    const std::function<bool()>& aborted)
{
    const std::function<bool()> isAborted = [&aborted]() {
        return aborted && aborted();
    };
    if (layer->type == eGeoPaintAttribInteger) {
        return applyInt(layer, input, weights, stroke, isAborted);
    }

    const int tuple = layer->tupleSize();
    const std::size_t count = std::min(weights.size(), layer->mask.size());

    if (stroke.operation == eGeoPaintStrokeErase) {
        for (std::size_t p = 0; p < count; ++p) {
            if (((p % kAbortStride) == 0) && isAborted()) {
                return false;
            }
            const float w = std::clamp(weights[p], 0.f, 1.f);
            if (w > 0.f) {
                layer->mask[p] = (w >= 1.f) ? 0.f : layer->mask[p] * (1.f - w);
            }
        }

        return true;
    }

    // Smooth reads the composites before the stroke.
    std::vector<float> before;
    if (stroke.operation == eGeoPaintStrokeSmooth) {
        before.resize(layer->mask.size() * (std::size_t)tuple);
        for (std::size_t p = 0; p < layer->mask.size(); ++p) {
            if (((p % kAbortStride) == 0) && isAborted()) {
                return false;
            }
            for (int c = 0; c < tuple; ++c) {
                before[p * tuple + c] = geoPaintComposite(*layer, input, (GeoIndex)p, c);
            }
        }
    }

    std::vector<GeoIndex> nearby;
    for (std::size_t p = 0; p < count; ++p) {
        if (((p % kAbortStride) == 0) && isAborted()) {
            return false;
        }
        const double w = std::clamp((double)weights[p], 0., 1.);
        if (!(w > 0.)) {
            continue;
        }
        std::array<double, 3> target = { 0., 0., 0. };
        if (stroke.operation == eGeoPaintStrokeSmooth) {
            const std::vector<GeoIndex>* neighbours = nullptr;
            if ((p < mesh.pointNeighbours.size()) && !mesh.pointNeighbours[p].empty()) {
                neighbours = &mesh.pointNeighbours[p];
            } else if (mesh.points && (p < mesh.mesh.worldPoints.size())) {
                const PXR_NS::GfVec3f& pos = mesh.mesh.worldPoints[p];
                mesh.points->within({ (double)pos[0], (double)pos[1], (double)pos[2] }, stroke.radius, 0, nearby);
                nearby.erase(std::remove(nearby.begin(), nearby.end(), (GeoIndex)p), nearby.end());
                neighbours = &nearby;
            }
            if (!neighbours || neighbours->empty()) {
                continue;
            }
            for (GeoIndex n : *neighbours) {
                for (int c = 0; c < tuple; ++c) {
                    target[c] += before[(std::size_t)n * tuple + c];
                }
            }
            for (int c = 0; c < tuple; ++c) {
                target[c] /= (double)neighbours->size();
            }
        }

        const double m = layer->mask[p];
        const double mNew = m + w * (1. - m);
        for (int c = 0; c < tuple; ++c) {
            const std::size_t i = p * tuple + c;
            const double out = geoPaintComposite(*layer, input, (GeoIndex)p, c);
            const double t = (stroke.operation == eGeoPaintStrokeSmooth) ? target[c] : blend(out, stroke.value[c], stroke.mode);
            const double outNew = out + (t - out) * w;
            const double in = input.values[i];
            layer->values[i] = (float)((outNew - in * (1. - mNew)) / mNew);
        }
        layer->mask[p] = (float)mNew;
    }

    return true;
} // geoPaintApplyStroke

bool
geoPaintCacheToDetail(const GeoPaintCache& cache,
                      GeoDetail* detail,
                      std::string* error)
{
    error->clear();
    const std::size_t n = (std::size_t)std::max<GeoIndex>(cache.pointCount, 0);
    for (const auto& [name, layer] : cache.layers) {
        if (name.empty() || (name == "P") || (name.rfind(kMaskPrefix, 0) == 0) || (name == kStrokesHash)) {
            *error = "The paint cache cannot hold an attribute named \"" + name + "\".";

            return false;
        }
        const std::size_t valueCount = (layer.type == eGeoPaintAttribInteger) ? layer.ints.size() : layer.values.size() / (std::size_t)layer.tupleSize();
        if ((layer.mask.size() != n) || (valueCount != n) || ((layer.type != eGeoPaintAttribInteger) && (layer.values.size() != n * layer.tupleSize()))) {
            *error = "The paint of \"" + name + "\" does not match the point count.";

            return false;
        }
    }

    GeoDetailBuilder b;
    b.appendPoints((GeoIndex)n);
    for (const auto& [name, layer] : cache.layers) {
        GeoAttributeDesc desc;
        desc.name = name;
        if (layer.type == eGeoPaintAttribInteger) {
            desc.storage = eGeoStorageInt32;
            desc.tupleSize = 1;
        } else {
            desc.storage = eGeoStorageFloat32;
            desc.tupleSize = layer.tupleSize();
            desc.typeInfo = (layer.type == eGeoPaintAttribColor) ? eGeoTypeInfoColour : eGeoTypeInfoNone;
        }
        GeoAttribute& values = b.addAttribute(eGeoAttribClassPoint, desc);
        GeoAttributeDesc maskDesc;
        maskDesc.name = kMaskPrefix + name;
        maskDesc.storage = eGeoStorageFloat32;
        GeoAttribute& mask = b.addAttribute(eGeoAttribClassPoint, maskDesc);
        for (std::size_t p = 0; p < n; ++p) {
            if (layer.type == eGeoPaintAttribInteger) {
                values.set<std::int32_t>(p, layer.ints[p]);
            } else {
                values.setTuple<float>(p, std::span<const float>(layer.values.data() + p * desc.tupleSize, (std::size_t)desc.tupleSize));
            }
            mask.set<float>(p, layer.mask[p]);
        }
    }
    GeoAttributeDesc hashDesc;
    hashDesc.name = kStrokesHash;
    hashDesc.storage = eGeoStorageInt64;
    b.addAttribute(eGeoAttribClassDetail, hashDesc).set<std::int64_t>(0, (std::int64_t)cache.strokesHash);
    *detail = b.finish();

    return true;
} // geoPaintCacheToDetail

bool
geoPaintCacheFromDetail(const GeoDetail& detail,
                        GeoPaintCache* cache,
                        std::string* error)
{
    *cache = GeoPaintCache();
    error->clear();
    const GeoAttribute* hash = detail.findAttribute(eGeoAttribClassDetail, kStrokesHash);
    if (!hash || hash->isArray() || (hash->storage() != eGeoStorageInt64) || (hash->tupleSize() != 1)) {
        *error = "The paint cache lacks its stroke hash.";

        return false;
    }
    const std::vector<std::size_t> offsets = geoLiveOffsets(detail.pointMap());
    const std::size_t n = offsets.size();
    cache->pointCount = (GeoIndex)n;
    cache->strokesHash = (U64)hash->get<std::int64_t>(0);

    const std::string prefix = kMaskPrefix;
    for (std::size_t a = 0; a < detail.attributeCount(eGeoAttribClassPoint); ++a) {
        const std::string& maskName = detail.attribute(eGeoAttribClassPoint, a).name();
        if (maskName.rfind(prefix, 0) != 0) {
            continue;
        }
        const std::string name = maskName.substr(prefix.size());
        const GeoAttribute* mask = detail.findAttribute(eGeoAttribClassPoint, maskName);
        const GeoAttribute* values = detail.findAttribute(eGeoAttribClassPoint, name);
        if (!mask || mask->isArray() || (mask->storage() != eGeoStorageFloat32) || (mask->tupleSize() != 1) || !values || values->isArray()) {
            *error = "The paint cache holds an invalid layer \"" + name + "\".";
            *cache = GeoPaintCache();

            return false;
        }
        GeoPaintLayer layer;
        if ((values->storage() == eGeoStorageInt32) && (values->tupleSize() == 1)) {
            layer.reset(eGeoPaintAttribInteger, (GeoIndex)n);
        } else if ((values->storage() == eGeoStorageFloat32) && (values->tupleSize() == 3)) {
            layer.reset(eGeoPaintAttribColor, (GeoIndex)n);
        } else if ((values->storage() == eGeoStorageFloat32) && (values->tupleSize() == 1)) {
            layer.reset(eGeoPaintAttribFloat, (GeoIndex)n);
        } else {
            *error = "The paint cache holds a layer \"" + name + "\" of an unknown type.";
            *cache = GeoPaintCache();

            return false;
        }
        const int tuple = layer.tupleSize();
        for (std::size_t p = 0; p < n; ++p) {
            const std::size_t o = offsets[p];
            if (layer.type == eGeoPaintAttribInteger) {
                layer.ints[p] = values->get<std::int32_t>(o);
            } else {
                values->getTuple<float>(o, std::span<float>(layer.values.data() + p * tuple, (std::size_t)tuple));
            }
            layer.mask[p] = mask->get<float>(o);
        }
        cache->layers.emplace(name, std::move(layer));
    }

    return true;
} // geoPaintCacheFromDetail

bool
encodePaintCache(const GeoPaintCache& cache,
                 std::string* encoded,
                 std::string* error)
{
    encoded->clear();
    GeoDetail detail;
    if (!geoPaintCacheToDetail(cache, &detail, error)) {
        return false;
    }
    try {
        *encoded = geoPaintEncodeDetail(detail);
    } catch (const std::exception& e) {
        *error = e.what();

        return false;
    }

    return true;
}

bool
decodePaintCache(const std::string& encoded,
                 GeoPaintCache* cache,
                 std::string* error)
{
    *cache = GeoPaintCache();
    error->clear();
    if (encoded.empty()) {
        return true;
    }
    GeoDetail detail;
    if (!geoPaintDecodeDetail(encoded, &detail, error)) {
        return false;
    }

    return geoPaintCacheFromDetail(detail, cache, error);
}

NATRON_NAMESPACE_EXIT
