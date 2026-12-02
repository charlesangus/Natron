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

#include "GeoAttribPaintStroke.h"

#include <cmath>
#include <exception>
#include <span>

#include <QByteArray>

#define XXH_INLINE_ALL
#include "xxhash.h"

#include "Engine/Geo/GeoFileFormat.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Nodes/Geometry/GeoAttribPaintBrush.h"
#include "Engine/Nodes/Geometry/GeoPaintMesh.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
// Primitive attributes, one per stroke field.
constexpr const char* kOperation = "operation";
constexpr const char* kAttribute = "attribute";
constexpr const char* kAttribType = "attribType";
constexpr const char* kValue = "value";
constexpr const char* kIntValue = "intValue";
constexpr const char* kMode = "mode";
constexpr const char* kShape = "shape";
constexpr const char* kRadius = "radius";
constexpr const char* kSpraySize = "spraySize";
constexpr const char* kOpacity = "opacity";
constexpr const char* kSoftEdge = "softEdge";
constexpr const char* kConnectedOnly = "connectedOnly";
constexpr const char* kFrontFaceOnly = "frontFaceOnly";
constexpr const char* kVisibleOnly = "visibleOnly";
constexpr const char* kVisibilityBias = "visibilityBias";
constexpr const char* kOpacityPressure = "opacityPressure";
constexpr const char* kRadiusPressure = "radiusPressure";
constexpr const char* kGroup = "group";
constexpr const char* kMirror = "mirror";
constexpr const char* kMirrorOrigin = "mirrorOrigin";
constexpr const char* kMirrorDirection = "mirrorDirection";

// Point attributes, one per sample field; P is the hit position.
constexpr const char* kCameraToWorld = "cameraToWorld";
// viewHeight, aspect, nearClip, farClip.
constexpr const char* kLens = "lens";
constexpr const char* kOrthographic = "orthographic";
constexpr const char* kViewSize = "viewSize";
constexpr const char* kScreen = "screen";
constexpr const char* kPressure = "pressure";
constexpr const char* kHasHit = "hasHit";
constexpr const char* kHitNormal = "hitNormal";
constexpr const char* kPrimitive = "primitive";
constexpr const char* kPrimitiveVertexCount = "primitiveVertexCount";
constexpr const char* kPrimitiveTriangle = "primitiveTriangle";
constexpr const char* kBarycentrics = "barycentrics";
constexpr const char* kPoint = "point";
constexpr const char* kHasUv = "hasUv";
constexpr const char* kUv = "uv";

GeoAttribute&
addAttribute(GeoDetailBuilder& b,
             GeoAttribClassEnum cls,
             const char* name,
             GeoStorageEnum storage,
             int tupleSize = 1)
{
    GeoAttributeDesc desc;
    desc.name = name;
    desc.storage = storage;
    desc.tupleSize = tupleSize;

    return b.addAttribute(cls, desc);
}

template <std::size_t N>
void
setDoubles(GeoAttribute& a,
           std::size_t offset,
           const std::array<double, N>& values)
{
    a.setTuple<double>(offset, std::span<const double>(values.data(), N));
}

template <std::size_t N>
std::array<double, N>
getDoubles(const GeoAttribute& a,
           std::size_t offset)
{
    std::array<double, N> values;
    a.getTuple<double>(offset, std::span<double>(values.data(), N));

    return values;
}

// The attribute when the detail has it with this storage and tuple size; null with *error set otherwise.
const GeoAttribute*
requireAttribute(const GeoDetail& detail,
                 GeoAttribClassEnum cls,
                 const char* name,
                 GeoStorageEnum storage,
                 int tupleSize,
                 std::string* error)
{
    const GeoAttribute* a = detail.findAttribute(cls, name);
    if (!a || a->isArray() || (a->storage() != storage) || (a->tupleSize() != tupleSize)) {
        *error = std::string("The stroke history lacks a valid \"") + name + "\" attribute.";

        return nullptr;
    }

    return a;
}

bool
validEnum(std::int32_t value,
          std::int32_t count)
{
    return (value >= 0) && (value < count);
}

void
clearHit(GeoPaintSample* sample)
{
    sample->hasHit = false;
    sample->hitPosition = { 0., 0., 0. };
    sample->hitNormal = { 0., 0., 0. };
    sample->primitive = -1;
    sample->primitiveVertexCount = 0;
    sample->primitiveTriangle = 0;
    sample->barycentrics = { 0., 0., 0. };
    sample->point = -1;
    sample->hasUv = false;
    sample->uv = { 0., 0. };
}
} // anonymous namespace

bool
GeoPaintSample::operator==(const GeoPaintSample& other) const
{
    for (int i = 0; i < 16; ++i) {
        if (camera.cameraToWorld[i] != other.camera.cameraToWorld[i]) {
            return false;
        }
    }

    return (camera.viewHeight == other.camera.viewHeight) && (camera.aspect == other.camera.aspect) && (camera.orthographic == other.camera.orthographic) && (camera.nearClip == other.camera.nearClip) && (camera.farClip == other.camera.farClip) && (viewWidth == other.viewWidth) && (viewHeight == other.viewHeight) && (u == other.u) && (v == other.v) && (pressure == other.pressure) && (hasHit == other.hasHit) && (hitPosition == other.hitPosition) && (hitNormal == other.hitNormal) && (primitive == other.primitive) && (primitiveVertexCount == other.primitiveVertexCount) && (primitiveTriangle == other.primitiveTriangle) && (barycentrics == other.barycentrics) && (point == other.point) && (hasUv == other.hasUv) && (uv == other.uv);
}

GeoDetail
geoPaintStrokesToDetail(const std::vector<GeoPaintStroke>& strokes)
{
    GeoDetailBuilder b;
    b.setPointPrecision64(true);

    std::size_t sampleCount = 0;
    for (const GeoPaintStroke& stroke : strokes) {
        sampleCount += stroke.samples.size();
    }
    const GeoOffset firstPoint = b.appendPoints((GeoIndex)sampleCount);
    std::vector<GeoOffset> primitives;
    primitives.reserve(strokes.size());
    GeoOffset next = firstPoint;
    for (const GeoPaintStroke& stroke : strokes) {
        std::vector<GeoOffset> points(stroke.samples.size());
        for (GeoOffset& p : points) {
            p = next++;
        }
        primitives.push_back(b.appendPrimitive(eGeoPrimitivePolyline, std::span<const GeoOffset>(points.data(), points.size())));
    }

    GeoAttribute& operation = addAttribute(b, eGeoAttribClassPrimitive, kOperation, eGeoStorageInt32);
    GeoAttribute& attribute = addAttribute(b, eGeoAttribClassPrimitive, kAttribute, eGeoStorageString);
    GeoAttribute& attribType = addAttribute(b, eGeoAttribClassPrimitive, kAttribType, eGeoStorageInt32);
    GeoAttribute& value = addAttribute(b, eGeoAttribClassPrimitive, kValue, eGeoStorageFloat64, 3);
    GeoAttribute& intValue = addAttribute(b, eGeoAttribClassPrimitive, kIntValue, eGeoStorageInt32);
    GeoAttribute& mode = addAttribute(b, eGeoAttribClassPrimitive, kMode, eGeoStorageInt32);
    GeoAttribute& shape = addAttribute(b, eGeoAttribClassPrimitive, kShape, eGeoStorageInt32);
    GeoAttribute& radius = addAttribute(b, eGeoAttribClassPrimitive, kRadius, eGeoStorageFloat64);
    GeoAttribute& spraySize = addAttribute(b, eGeoAttribClassPrimitive, kSpraySize, eGeoStorageFloat64);
    GeoAttribute& opacity = addAttribute(b, eGeoAttribClassPrimitive, kOpacity, eGeoStorageFloat64);
    GeoAttribute& softEdge = addAttribute(b, eGeoAttribClassPrimitive, kSoftEdge, eGeoStorageFloat64);
    GeoAttribute& connectedOnly = addAttribute(b, eGeoAttribClassPrimitive, kConnectedOnly, eGeoStorageInt32);
    GeoAttribute& frontFaceOnly = addAttribute(b, eGeoAttribClassPrimitive, kFrontFaceOnly, eGeoStorageInt32);
    GeoAttribute& visibleOnly = addAttribute(b, eGeoAttribClassPrimitive, kVisibleOnly, eGeoStorageInt32);
    GeoAttribute& visibilityBias = addAttribute(b, eGeoAttribClassPrimitive, kVisibilityBias, eGeoStorageFloat64);
    GeoAttribute& opacityPressure = addAttribute(b, eGeoAttribClassPrimitive, kOpacityPressure, eGeoStorageFloat64);
    GeoAttribute& radiusPressure = addAttribute(b, eGeoAttribClassPrimitive, kRadiusPressure, eGeoStorageFloat64);
    GeoAttribute& group = addAttribute(b, eGeoAttribClassPrimitive, kGroup, eGeoStorageString);
    GeoAttribute& mirror = addAttribute(b, eGeoAttribClassPrimitive, kMirror, eGeoStorageInt32);
    GeoAttribute& mirrorOrigin = addAttribute(b, eGeoAttribClassPrimitive, kMirrorOrigin, eGeoStorageFloat64, 3);
    GeoAttribute& mirrorDirection = addAttribute(b, eGeoAttribClassPrimitive, kMirrorDirection, eGeoStorageFloat64, 3);

    GeoAttribute& cameraToWorld = addAttribute(b, eGeoAttribClassPoint, kCameraToWorld, eGeoStorageFloat64, 16);
    GeoAttribute& lens = addAttribute(b, eGeoAttribClassPoint, kLens, eGeoStorageFloat64, 4);
    GeoAttribute& orthographic = addAttribute(b, eGeoAttribClassPoint, kOrthographic, eGeoStorageInt32);
    GeoAttribute& viewSize = addAttribute(b, eGeoAttribClassPoint, kViewSize, eGeoStorageInt32, 2);
    GeoAttribute& screen = addAttribute(b, eGeoAttribClassPoint, kScreen, eGeoStorageFloat64, 2);
    GeoAttribute& pressure = addAttribute(b, eGeoAttribClassPoint, kPressure, eGeoStorageFloat64);
    GeoAttribute& hasHit = addAttribute(b, eGeoAttribClassPoint, kHasHit, eGeoStorageInt32);
    GeoAttribute& hitNormal = addAttribute(b, eGeoAttribClassPoint, kHitNormal, eGeoStorageFloat64, 3);
    GeoAttribute& primitive = addAttribute(b, eGeoAttribClassPoint, kPrimitive, eGeoStorageInt64);
    GeoAttribute& primitiveVertexCount = addAttribute(b, eGeoAttribClassPoint, kPrimitiveVertexCount, eGeoStorageInt32);
    GeoAttribute& primitiveTriangle = addAttribute(b, eGeoAttribClassPoint, kPrimitiveTriangle, eGeoStorageInt32);
    GeoAttribute& barycentrics = addAttribute(b, eGeoAttribClassPoint, kBarycentrics, eGeoStorageFloat64, 3);
    GeoAttribute& point = addAttribute(b, eGeoAttribClassPoint, kPoint, eGeoStorageInt64);
    GeoAttribute& hasUv = addAttribute(b, eGeoAttribClassPoint, kHasUv, eGeoStorageInt32);
    GeoAttribute& uv = addAttribute(b, eGeoAttribClassPoint, kUv, eGeoStorageFloat64, 2);

    next = firstPoint;
    for (std::size_t s = 0; s < strokes.size(); ++s) {
        const GeoPaintStroke& stroke = strokes[s];
        const std::size_t prim = (std::size_t)primitives[s];
        operation.set<std::int32_t>(prim, (std::int32_t)stroke.operation);
        attribute.setString(prim, stroke.attribute);
        attribType.set<std::int32_t>(prim, (std::int32_t)stroke.attribType);
        setDoubles(value, prim, stroke.value);
        intValue.set<std::int32_t>(prim, stroke.intValue);
        mode.set<std::int32_t>(prim, (std::int32_t)stroke.mode);
        shape.set<std::int32_t>(prim, (std::int32_t)stroke.shape);
        radius.set<double>(prim, stroke.radius);
        spraySize.set<double>(prim, stroke.spraySize);
        opacity.set<double>(prim, stroke.opacity);
        softEdge.set<double>(prim, stroke.softEdge);
        connectedOnly.set<std::int32_t>(prim, stroke.connectedOnly ? 1 : 0);
        frontFaceOnly.set<std::int32_t>(prim, stroke.frontFaceOnly ? 1 : 0);
        visibleOnly.set<std::int32_t>(prim, stroke.visibleOnly ? 1 : 0);
        visibilityBias.set<double>(prim, stroke.visibilityBias);
        opacityPressure.set<double>(prim, stroke.opacityPressure);
        radiusPressure.set<double>(prim, stroke.radiusPressure);
        group.setString(prim, stroke.group);
        mirror.set<std::int32_t>(prim, stroke.mirror ? 1 : 0);
        setDoubles(mirrorOrigin, prim, stroke.mirrorOrigin);
        setDoubles(mirrorDirection, prim, stroke.mirrorDirection);

        for (const GeoPaintSample& sample : stroke.samples) {
            const GeoOffset p = next++;
            const std::size_t o = (std::size_t)p;
            b.setPointPosition(p, sample.hitPosition[0], sample.hitPosition[1], sample.hitPosition[2]);
            cameraToWorld.setTuple<double>(o, std::span<const double>(sample.camera.cameraToWorld, 16));
            setDoubles(lens, o, std::array<double, 4> { sample.camera.viewHeight, sample.camera.aspect, sample.camera.nearClip, sample.camera.farClip });
            orthographic.set<std::int32_t>(o, sample.camera.orthographic ? 1 : 0);
            const std::int32_t size[2] = { sample.viewWidth, sample.viewHeight };
            viewSize.setTuple<std::int32_t>(o, std::span<const std::int32_t>(size, 2));
            setDoubles(screen, o, std::array<double, 2> { sample.u, sample.v });
            pressure.set<double>(o, sample.pressure);
            hasHit.set<std::int32_t>(o, sample.hasHit ? 1 : 0);
            setDoubles(hitNormal, o, sample.hitNormal);
            primitive.set<std::int64_t>(o, (std::int64_t)sample.primitive);
            primitiveVertexCount.set<std::int32_t>(o, sample.primitiveVertexCount);
            primitiveTriangle.set<std::int32_t>(o, sample.primitiveTriangle);
            setDoubles(barycentrics, o, sample.barycentrics);
            point.set<std::int64_t>(o, (std::int64_t)sample.point);
            hasUv.set<std::int32_t>(o, sample.hasUv ? 1 : 0);
            setDoubles(uv, o, sample.uv);
        }
    }

    return b.finish();
} // geoPaintStrokesToDetail

bool
geoPaintStrokesFromDetail(const GeoDetail& detail,
                          std::vector<GeoPaintStroke>* strokes,
                          std::string* error)
{
    strokes->clear();
    error->clear();

    const GeoAttribClassEnum prim = eGeoAttribClassPrimitive;
    const GeoAttribClassEnum pt = eGeoAttribClassPoint;
    const GeoAttribute* operation = requireAttribute(detail, prim, kOperation, eGeoStorageInt32, 1, error);
    const GeoAttribute* attribute = operation ? requireAttribute(detail, prim, kAttribute, eGeoStorageString, 1, error) : nullptr;
    const GeoAttribute* attribType = attribute ? requireAttribute(detail, prim, kAttribType, eGeoStorageInt32, 1, error) : nullptr;
    const GeoAttribute* value = attribType ? requireAttribute(detail, prim, kValue, eGeoStorageFloat64, 3, error) : nullptr;
    const GeoAttribute* intValue = value ? requireAttribute(detail, prim, kIntValue, eGeoStorageInt32, 1, error) : nullptr;
    const GeoAttribute* mode = intValue ? requireAttribute(detail, prim, kMode, eGeoStorageInt32, 1, error) : nullptr;
    const GeoAttribute* shape = mode ? requireAttribute(detail, prim, kShape, eGeoStorageInt32, 1, error) : nullptr;
    const GeoAttribute* radius = shape ? requireAttribute(detail, prim, kRadius, eGeoStorageFloat64, 1, error) : nullptr;
    const GeoAttribute* spraySize = radius ? requireAttribute(detail, prim, kSpraySize, eGeoStorageFloat64, 1, error) : nullptr;
    const GeoAttribute* opacity = spraySize ? requireAttribute(detail, prim, kOpacity, eGeoStorageFloat64, 1, error) : nullptr;
    const GeoAttribute* softEdge = opacity ? requireAttribute(detail, prim, kSoftEdge, eGeoStorageFloat64, 1, error) : nullptr;
    const GeoAttribute* connectedOnly = softEdge ? requireAttribute(detail, prim, kConnectedOnly, eGeoStorageInt32, 1, error) : nullptr;
    const GeoAttribute* frontFaceOnly = connectedOnly ? requireAttribute(detail, prim, kFrontFaceOnly, eGeoStorageInt32, 1, error) : nullptr;
    const GeoAttribute* visibleOnly = frontFaceOnly ? requireAttribute(detail, prim, kVisibleOnly, eGeoStorageInt32, 1, error) : nullptr;
    const GeoAttribute* visibilityBias = visibleOnly ? requireAttribute(detail, prim, kVisibilityBias, eGeoStorageFloat64, 1, error) : nullptr;
    const GeoAttribute* opacityPressure = visibilityBias ? requireAttribute(detail, prim, kOpacityPressure, eGeoStorageFloat64, 1, error) : nullptr;
    const GeoAttribute* radiusPressure = opacityPressure ? requireAttribute(detail, prim, kRadiusPressure, eGeoStorageFloat64, 1, error) : nullptr;
    const GeoAttribute* group = radiusPressure ? requireAttribute(detail, prim, kGroup, eGeoStorageString, 1, error) : nullptr;
    const GeoAttribute* mirror = group ? requireAttribute(detail, prim, kMirror, eGeoStorageInt32, 1, error) : nullptr;
    const GeoAttribute* mirrorOrigin = mirror ? requireAttribute(detail, prim, kMirrorOrigin, eGeoStorageFloat64, 3, error) : nullptr;
    const GeoAttribute* mirrorDirection = mirrorOrigin ? requireAttribute(detail, prim, kMirrorDirection, eGeoStorageFloat64, 3, error) : nullptr;
    const GeoAttribute* cameraToWorld = mirrorDirection ? requireAttribute(detail, pt, kCameraToWorld, eGeoStorageFloat64, 16, error) : nullptr;
    const GeoAttribute* lens = cameraToWorld ? requireAttribute(detail, pt, kLens, eGeoStorageFloat64, 4, error) : nullptr;
    const GeoAttribute* orthographic = lens ? requireAttribute(detail, pt, kOrthographic, eGeoStorageInt32, 1, error) : nullptr;
    const GeoAttribute* viewSize = orthographic ? requireAttribute(detail, pt, kViewSize, eGeoStorageInt32, 2, error) : nullptr;
    const GeoAttribute* screen = viewSize ? requireAttribute(detail, pt, kScreen, eGeoStorageFloat64, 2, error) : nullptr;
    const GeoAttribute* pressure = screen ? requireAttribute(detail, pt, kPressure, eGeoStorageFloat64, 1, error) : nullptr;
    const GeoAttribute* hasHit = pressure ? requireAttribute(detail, pt, kHasHit, eGeoStorageInt32, 1, error) : nullptr;
    const GeoAttribute* hitNormal = hasHit ? requireAttribute(detail, pt, kHitNormal, eGeoStorageFloat64, 3, error) : nullptr;
    const GeoAttribute* primitive = hitNormal ? requireAttribute(detail, pt, kPrimitive, eGeoStorageInt64, 1, error) : nullptr;
    const GeoAttribute* primitiveVertexCount = primitive ? requireAttribute(detail, pt, kPrimitiveVertexCount, eGeoStorageInt32, 1, error) : nullptr;
    const GeoAttribute* primitiveTriangle = primitiveVertexCount ? requireAttribute(detail, pt, kPrimitiveTriangle, eGeoStorageInt32, 1, error) : nullptr;
    const GeoAttribute* barycentrics = primitiveTriangle ? requireAttribute(detail, pt, kBarycentrics, eGeoStorageFloat64, 3, error) : nullptr;
    const GeoAttribute* point = barycentrics ? requireAttribute(detail, pt, kPoint, eGeoStorageInt64, 1, error) : nullptr;
    const GeoAttribute* hasUv = point ? requireAttribute(detail, pt, kHasUv, eGeoStorageInt32, 1, error) : nullptr;
    const GeoAttribute* uv = hasUv ? requireAttribute(detail, pt, kUv, eGeoStorageFloat64, 2, error) : nullptr;
    if (!uv) {
        return false;
    }

    const std::vector<std::size_t> primitiveOffsets = geoLiveOffsets(detail.primitiveMap());
    strokes->reserve(primitiveOffsets.size());
    for (std::size_t primOffset : primitiveOffsets) {
        const GeoOffset po = (GeoOffset)primOffset;
        if (detail.primitiveType(po) != eGeoPrimitivePolyline) {
            *error = "The stroke history holds a primitive that is not a stroke.";
            strokes->clear();

            return false;
        }
        GeoPaintStroke stroke;
        const std::int32_t op = operation->get<std::int32_t>(primOffset);
        const std::int32_t type = attribType->get<std::int32_t>(primOffset);
        const std::int32_t m = mode->get<std::int32_t>(primOffset);
        const std::int32_t sh = shape->get<std::int32_t>(primOffset);
        if (!validEnum(op, eGeoPaintStrokeErase + 1) || !validEnum(type, eGeoPaintAttribInteger + 1) || !validEnum(m, eGeoPaintModeMultiply + 1) || !validEnum(sh, eGeoPaintShapeNearestPoint + 1)) {
            *error = "The stroke history holds a stroke with an unknown operation, attribute type, mode or shape.";
            strokes->clear();

            return false;
        }
        stroke.operation = (GeoPaintStrokeOperationEnum)op;
        stroke.attribute = std::string(attribute->getString(primOffset));
        stroke.attribType = (GeoPaintAttribTypeEnum)type;
        stroke.value = getDoubles<3>(*value, primOffset);
        stroke.intValue = intValue->get<std::int32_t>(primOffset);
        stroke.mode = (GeoPaintModeEnum)m;
        stroke.shape = (GeoPaintShapeEnum)sh;
        stroke.radius = radius->get<double>(primOffset);
        stroke.spraySize = spraySize->get<double>(primOffset);
        stroke.opacity = opacity->get<double>(primOffset);
        stroke.softEdge = softEdge->get<double>(primOffset);
        stroke.connectedOnly = connectedOnly->get<std::int32_t>(primOffset) != 0;
        stroke.frontFaceOnly = frontFaceOnly->get<std::int32_t>(primOffset) != 0;
        stroke.visibleOnly = visibleOnly->get<std::int32_t>(primOffset) != 0;
        stroke.visibilityBias = visibilityBias->get<double>(primOffset);
        stroke.opacityPressure = opacityPressure->get<double>(primOffset);
        stroke.radiusPressure = radiusPressure->get<double>(primOffset);
        stroke.group = std::string(group->getString(primOffset));
        stroke.mirror = mirror->get<std::int32_t>(primOffset) != 0;
        stroke.mirrorOrigin = getDoubles<3>(*mirrorOrigin, primOffset);
        stroke.mirrorDirection = getDoubles<3>(*mirrorDirection, primOffset);

        const GeoVertexRange range = detail.primitiveVertices(po);
        stroke.samples.resize((std::size_t)range.count);
        for (GeoOffset k = 0; k < range.count; ++k) {
            const GeoOffset p = detail.vertexPoint(range.start + k);
            const std::size_t o = (std::size_t)p;
            GeoPaintSample& sample = stroke.samples[(std::size_t)k];
            cameraToWorld->getTuple<double>(o, std::span<double>(sample.camera.cameraToWorld, 16));
            const std::array<double, 4> l = getDoubles<4>(*lens, o);
            sample.camera.viewHeight = l[0];
            sample.camera.aspect = l[1];
            sample.camera.nearClip = l[2];
            sample.camera.farClip = l[3];
            sample.camera.orthographic = orthographic->get<std::int32_t>(o) != 0;
            sample.viewWidth = viewSize->get<std::int32_t>(o, 0);
            sample.viewHeight = viewSize->get<std::int32_t>(o, 1);
            const std::array<double, 2> s = getDoubles<2>(*screen, o);
            sample.u = s[0];
            sample.v = s[1];
            sample.pressure = pressure->get<double>(o);
            sample.hasHit = hasHit->get<std::int32_t>(o) != 0;
            sample.hitPosition = detail.pointPosition(p);
            sample.hitNormal = getDoubles<3>(*hitNormal, o);
            sample.primitive = (GeoIndex)primitive->get<std::int64_t>(o);
            sample.primitiveVertexCount = primitiveVertexCount->get<std::int32_t>(o);
            sample.primitiveTriangle = primitiveTriangle->get<std::int32_t>(o);
            sample.barycentrics = getDoubles<3>(*barycentrics, o);
            sample.point = (GeoIndex)point->get<std::int64_t>(o);
            sample.hasUv = hasUv->get<std::int32_t>(o) != 0;
            sample.uv = getDoubles<2>(*uv, o);
        }
        strokes->push_back(std::move(stroke));
    }

    return true;
} // geoPaintStrokesFromDetail

std::string
geoPaintEncodeDetail(const GeoDetail& detail)
{
    GeoFileWriteOptions options;
    options.durable = false;
    const std::vector<unsigned char> bytes = geoFileEncode(detail, options);
    const QByteArray base64 = QByteArray::fromRawData(reinterpret_cast<const char*>(bytes.data()), (qsizetype)bytes.size()).toBase64();

    return std::string(base64.constData(), (std::size_t)base64.size());
}

bool
geoPaintDecodeDetail(const std::string& encoded,
                     GeoDetail* detail,
                     std::string* error)
{
    const QByteArray::FromBase64Result decoded = QByteArray::fromBase64Encoding(QByteArray(encoded.data(), (qsizetype)encoded.size()), QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) {
        *error = "The encoded geometry is not valid base64.";

        return false;
    }
    try {
        *detail = geoFileDecode(std::span<const unsigned char>(reinterpret_cast<const unsigned char*>(decoded.decoded.constData()),
                                                               (std::size_t)decoded.decoded.size()),
                                "encoded geometry");
    } catch (const std::exception& e) {
        *error = e.what();

        return false;
    }

    return true;
}

std::string
encodeStrokes(const std::vector<GeoPaintStroke>& strokes)
{
    if (strokes.empty()) {
        return std::string();
    }

    return geoPaintEncodeDetail(geoPaintStrokesToDetail(strokes));
}

bool
decodeStrokes(const std::string& encoded,
              std::vector<GeoPaintStroke>* strokes,
              std::string* error)
{
    strokes->clear();
    error->clear();
    if (encoded.empty()) {
        return true;
    }
    GeoDetail detail;
    if (!geoPaintDecodeDetail(encoded, &detail, error)) {
        return false;
    }

    return geoPaintStrokesFromDetail(detail, strokes, error);
}

U64
strokesHash(const std::string& encoded)
{
    if (encoded.empty()) {
        return 0;
    }

    return (U64)XXH64(encoded.data(), encoded.size(), 0);
}

void
geoPaintSetTriangleHit(const GeoPaintMesh& mesh,
                       std::int64_t triangle,
                       const std::array<double, 3>& barycentrics,
                       GeoPaintSample* sample)
{
    clearHit(sample);
    const std::size_t t = (std::size_t)triangle;
    const SceneRaster::TriangulatedMesh& m = mesh.mesh;
    GfVec3d position(0.);
    for (int k = 0; k < 3; ++k) {
        position += GfVec3d(m.worldPoints[(std::size_t)m.triangles[t][k]]) * barycentrics[k];
    }
    const GfVec3f& normal = m.normals[t];
    const GeoIndex primitive = mesh.trianglePrimitive[t];
    sample->hasHit = true;
    sample->hitPosition = { position[0], position[1], position[2] };
    sample->hitNormal = { (double)normal[0], (double)normal[1], (double)normal[2] };
    sample->primitive = primitive;
    sample->primitiveVertexCount = mesh.primitiveVertexCount[(std::size_t)primitive];
    sample->primitiveTriangle = mesh.triangleInPrimitive[t];
    sample->barycentrics = barycentrics;
    if ((m.hasSt.size() > t) && m.hasSt[t]) {
        GfVec2d st(0.);
        for (int k = 0; k < 3; ++k) {
            st += GfVec2d(m.st[3 * t + k]) * barycentrics[k];
        }
        sample->hasUv = true;
        sample->uv = { st[0], st[1] };
    }
}

bool
geoPaintRaycast(const GeoPaintMesh& mesh,
                GeoPaintSample* sample)
{
    clearHit(sample);
    GfFrustum frustum;
    if (!mesh.index || !geoPaintFrustum(sample->camera, &frustum)) {
        return false;
    }
    PaintMeshIndex::Hit hit;
    if (!mesh.index->raycast(frustum, sample->u, sample->v, &hit) || (hit.triangle < 0) || ((std::size_t)hit.triangle >= mesh.trianglePrimitive.size())) {
        return false;
    }
    geoPaintSetTriangleHit(mesh, hit.triangle, { (double)hit.barycentrics[0], (double)hit.barycentrics[1], (double)hit.barycentrics[2] }, sample);
    sample->hitPosition = { (double)hit.position[0], (double)hit.position[1], (double)hit.position[2] };

    return true;
}

bool
geoPaintPlaceSample(const GeoDetail& detail,
                    const GeoPaintMesh& mesh,
                    GeoPaintRecacheEnum method,
                    const GeoPaintSample& recorded,
                    GeoPaintSample* placed,
                    double spraySize)
{
    *placed = recorded;
    if (!recorded.hasHit) {
        return true;
    }
    switch (method) {
    case eGeoPaintRecacheOriginalValues:

        return true;
    case eGeoPaintRecacheReSendRays:
        if (geoPaintRaycast(mesh, placed)) {
            return true;
        }

        return geoPaintHitFallback(detail, mesh, recorded.camera, recorded.u, recorded.v, spraySize, placed);
    case eGeoPaintRecachePrimitiveUV: {
        if (recorded.primitive < 0) {
            if ((recorded.point < 0) || (recorded.point >= mesh.pointCount())) {
                return false;
            }
            clearHit(placed);
            const std::size_t point = (std::size_t)recorded.point;
            const GfVec3f& normal = mesh.pointNormals[point];
            placed->hasHit = true;
            placed->point = recorded.point;
            placed->hitPosition = detail.pointPosition(mesh.pointOffsets[point]);
            placed->hitNormal = { (double)normal[0], (double)normal[1], (double)normal[2] };

            return true;
        }
        if (((std::size_t)recorded.primitive >= mesh.primitiveVertexCount.size()) || (mesh.primitiveVertexCount[(std::size_t)recorded.primitive] != recorded.primitiveVertexCount)) {
            return false;
        }
        const std::int64_t triangle = mesh.triangleOf(recorded.primitive, recorded.primitiveTriangle);
        if (triangle < 0) {
            return false;
        }
        geoPaintSetTriangleHit(mesh, triangle, recorded.barycentrics, placed);

        return true;
    }
    case eGeoPaintRecacheTextureUV: {
        if (!recorded.hasUv) {
            return false;
        }
        std::int64_t triangle = -1;
        std::array<double, 3> barycentrics;
        if (!geoPaintMeshFindUv(mesh, recorded.uv[0], recorded.uv[1], &triangle, &barycentrics)) {
            return false;
        }
        geoPaintSetTriangleHit(mesh, triangle, barycentrics, placed);

        return true;
    }
    }

    return false;
} // geoPaintPlaceSample

NATRON_NAMESPACE_EXIT
