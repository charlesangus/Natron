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

#include "GeoCopyToPoints.h"

#include <fnmatch.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;
typedef std::array<double, 9> Mat3;

Vec3
normalized(const Vec3& v)
{
    const double l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);

    return l > 0. ? Vec3 { v[0] / l, v[1] / l, v[2] / l } : v;
}

Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

Mat3
identity3()
{
    return { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
}

Mat3
multiply3(const Mat3& a,
          const Mat3& b)
{
    Mat3 out {};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
        }
    }

    return out;
}

Vec3
apply3(const Mat3& m,
       const Vec3& v)
{
    return { m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
             m[6] * v[0] + m[7] * v[1] + m[8] * v[2] };
}

// Quaternions are stored x, y, z, w.
Mat3
quaternionMatrix(const std::array<double, 4>& q)
{
    double x = q[0], y = q[1], z = q[2], w = q[3];
    const double l = std::sqrt(x * x + y * y + z * z + w * w);
    if (!(l > 0.)) {
        return identity3();
    }
    x /= l;
    y /= l;
    z /= l;
    w /= l;

    return { 1. - 2. * (y * y + z * z), 2. * (x * y - z * w), 2. * (x * z + y * w),
             2. * (x * y + z * w), 1. - 2. * (x * x + z * z), 2. * (y * z - x * w),
             2. * (x * z - y * w), 2. * (y * z + x * w), 1. - 2. * (x * x + y * y) };
}

// Columns are the copy's X, Y and Z axes: Z along the normal, Y as close to up as it can be.
Mat3
lookAlong(const Vec3& normal,
          const Vec3& up)
{
    const Vec3 z = normalized(normal);
    if ((z[0] == 0.) && (z[1] == 0.) && (z[2] == 0.)) {
        return identity3();
    }
    Vec3 x = cross(up, z);
    if ((x[0] * x[0] + x[1] * x[1] + x[2] * x[2]) < 1e-20) {
        x = cross(std::abs(z[0]) < 0.9 ? Vec3 { 1., 0., 0. } : Vec3 { 0., 1., 0. }, z);
    }
    x = normalized(x);
    const Vec3 y = cross(z, x);

    return { x[0], y[0], z[0], x[1], y[1], z[1], x[2], y[2], z[2] };
}

// The smallest rotation taking +Z to the normal.
Mat3
rotateZTo(const Vec3& normal)
{
    const Vec3 b = normalized(normal);
    if ((b[0] == 0.) && (b[1] == 0.) && (b[2] == 0.)) {
        return identity3();
    }
    const double c = b[2];
    if (c < -1. + 1e-12) {
        return { 1., 0., 0., 0., -1., 0., 0., 0., -1. };
    }
    const Vec3 v = { -b[1], b[0], 0. };
    const double k = 1. / (1. + c);

    return { 1. - k * v[1] * v[1], k * v[0] * v[1], v[1],
             k * v[0] * v[1], 1. - k * v[0] * v[0], -v[0],
             -v[1], v[0], 1. - k * (v[0] * v[0] + v[1] * v[1]) };
}

std::optional<Mat3>
inverse3(const Mat3& m)
{
    const double det = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
    if (std::abs(det) < 1e-300) {
        return std::nullopt;
    }
    const double inv = 1. / det;

    return Mat3 { (m[4] * m[8] - m[5] * m[7]) * inv, (m[2] * m[7] - m[1] * m[8]) * inv, (m[1] * m[5] - m[2] * m[4]) * inv,
                  (m[5] * m[6] - m[3] * m[8]) * inv, (m[0] * m[8] - m[2] * m[6]) * inv, (m[2] * m[3] - m[0] * m[5]) * inv,
                  (m[3] * m[7] - m[4] * m[6]) * inv, (m[1] * m[6] - m[0] * m[7]) * inv, (m[0] * m[4] - m[1] * m[3]) * inv };
}

Mat3
linearPart(const GeoMatrix4& m)
{
    return { m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10] };
}

GeoMatrix4
fromLinear(const Mat3& l,
           const Vec3& translation)
{
    return { l[0], l[1], l[2], translation[0], l[3], l[4], l[5], translation[1], l[6], l[7], l[8], translation[2], 0., 0., 0., 1. };
}

GeoMatrix4
translation(const Vec3& t)
{
    return fromLinear(identity3(), t);
}

const GeoAttribute*
numericPointAttribute(const GeoDetail& detail,
                      const char* name,
                      int minimumTuple)
{
    const GeoAttribute* a = detail.findAttribute(eGeoAttribClassPoint, name);

    return (a && geoIsNumeric(*a) && (a->tupleSize() >= minimumTuple)) ? a : nullptr;
}

bool
nonZero(const Vec3& v)
{
    return (v[0] != 0.) || (v[1] != 0.) || (v[2] != 0.);
}

// The instancing attributes of the target, looked up once.
struct TargetOrientation {
    const GeoAttribute* transform = nullptr;
    const GeoAttribute* orient = nullptr;
    const GeoAttribute* normal = nullptr;
    const GeoAttribute* velocity = nullptr;
    const GeoAttribute* up = nullptr;
    const GeoAttribute* pscale = nullptr;
    const GeoAttribute* scale = nullptr;
    const GeoAttribute* rot = nullptr;
    const GeoAttribute* trans = nullptr;
    const GeoAttribute* pivot = nullptr;

    explicit TargetOrientation(const GeoDetail& target)
    {
        transform = numericPointAttribute(target, "transform", 9);
        if (transform && (transform->tupleSize() != 9) && (transform->tupleSize() != 16)) {
            transform = nullptr;
        }
        orient = numericPointAttribute(target, "orient", 4);
        normal = numericPointAttribute(target, "N", 3);
        velocity = numericPointAttribute(target, "v", 3);
        up = numericPointAttribute(target, "up", 3);
        pscale = numericPointAttribute(target, "pscale", 1);
        scale = numericPointAttribute(target, "scale", 3);
        rot = numericPointAttribute(target, "rot", 4);
        trans = numericPointAttribute(target, "trans", 3);
        pivot = numericPointAttribute(target, "pivot", 3);
    }

    bool needsImplicitNormal() const
    {
        return !transform && !orient && !normal;
    }

    // Where the copy's local origin lands, and what it rotates around.
    Vec3 centre(const GeoDetail& target,
                GeoOffset point,
                bool useOrientations) const
    {
        Vec3 position = target.pointPosition(point);
        if (useOrientations && trans) {
            double t[GeoAttribute::kMaxTupleSize];
            geoReadNumeric(*trans, (std::size_t)point, std::span<double>(t, (std::size_t)trans->tupleSize()));
            position = { position[0] + t[0], position[1] + t[1], position[2] + t[2] };
        }

        return position;
    }

    GeoMatrix4 matrix(const GeoDetail& target,
                      GeoOffset point,
                      bool useOrientations,
                      const Vec3* implicitNormal) const
    {
        double buffer[16];
        auto read = [&buffer, point](const GeoAttribute* a) {
            geoReadNumeric(*a, (std::size_t)point, std::span<double>(buffer, (std::size_t)a->tupleSize()));
        };
        auto readVec3 = [&](const GeoAttribute* a) {
            read(a);

            return Vec3 { buffer[0], buffer[1], buffer[2] };
        };
        const Vec3 position = centre(target, point, useOrientations);
        if (!useOrientations) {
            return translation(position);
        }
        Mat3 linear;
        if (transform) {
            read(transform);
            // Stored for row vectors: transpose for column vectors. A 4x4's translation row is
            // not used, since P, trans and pivot alone place the copy.
            const int n = transform->tupleSize() == 16 ? 4 : 3;
            linear = { buffer[0], buffer[n], buffer[2 * n], buffer[1], buffer[n + 1], buffer[2 * n + 1], buffer[2], buffer[n + 2],
                       buffer[2 * n + 2] };
        } else {
            Mat3 align = identity3();
            if (orient) {
                read(orient);
                align = quaternionMatrix({ buffer[0], buffer[1], buffer[2], buffer[3] });
            } else {
                std::optional<Vec3> direction;
                if (normal) {
                    direction = readVec3(normal);
                } else if (implicitNormal && nonZero(*implicitNormal)) {
                    direction = *implicitNormal;
                } else if (velocity) {
                    direction = readVec3(velocity);
                }
                if (direction) {
                    const std::optional<Vec3> upVector = up ? std::optional<Vec3>(readVec3(up)) : std::nullopt;
                    align = (upVector && nonZero(*upVector)) ? lookAlong(*direction, *upVector) : rotateZTo(*direction);
                }
            }
            if (rot) {
                read(rot);
                align = multiply3(quaternionMatrix({ buffer[0], buffer[1], buffer[2], buffer[3] }), align);
            }
            Vec3 s = { 1., 1., 1. };
            if (scale) {
                s = readVec3(scale);
            }
            if (pscale) {
                read(pscale);
                s = { s[0] * buffer[0], s[1] * buffer[0], s[2] * buffer[0] };
            }
            linear = multiply3(align, Mat3 { s[0], 0., 0., 0., s[1], 0., 0., 0., s[2] });
        }
        GeoMatrix4 m = fromLinear(linear, position);
        if (pivot) {
            const Vec3 p = readVec3(pivot);
            m = geoMatrixMultiply(m, translation({ -p[0], -p[1], -p[2] }));
        }

        return m;
    } // matrix
};

// Per point offset: the normalized sum of the vertex normals on the point's vertices when the
// target has vertex N, else the area-weighted normals of the polygons around it; empty when the
// target has no primitives.
std::vector<Vec3>
implicitPointNormals(const GeoDetail& target)
{
    std::vector<Vec3> normals;
    if (target.primitiveCount() == 0) {
        return normals;
    }
    const GeoAttribute* vertexNormal = target.findAttribute(eGeoAttribClassVertex, "N");
    if (vertexNormal && (!geoIsNumeric(*vertexNormal) || (vertexNormal->tupleSize() < 3))) {
        vertexNormal = nullptr;
    }
    normals.assign((std::size_t)target.pointMap().offsetSize(), Vec3 { 0., 0., 0. });
    target.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        const GeoVertexRange range = target.primitiveVertices(primitive);
        if (vertexNormal) {
            double v[16];
            for (GeoOffset k = 0; k < range.count; ++k) {
                const GeoOffset vertex = range.start + k;
                geoReadNumeric(*vertexNormal, (std::size_t)vertex, std::span<double>(v, (std::size_t)vertexNormal->tupleSize()));
                Vec3& sum = normals[(std::size_t)target.vertexPoint(vertex)];
                sum = { sum[0] + v[0], sum[1] + v[1], sum[2] + v[2] };
            }

            return;
        }
        if ((target.primitiveType(primitive) != eGeoPrimitivePolygon) || (range.count < 3)) {
            return;
        }
        Vec3 n = { 0., 0., 0. };
        for (GeoOffset k = 0; k < range.count; ++k) {
            const Vec3 a = target.pointPosition(target.vertexPoint(range.start + k));
            const Vec3 b = target.pointPosition(target.vertexPoint(range.start + (k + 1) % range.count));
            n[0] += (a[1] - b[1]) * (a[2] + b[2]);
            n[1] += (a[2] - b[2]) * (a[0] + b[0]);
            n[2] += (a[0] - b[0]) * (a[1] + b[1]);
        }
        for (GeoOffset k = 0; k < range.count; ++k) {
            Vec3& sum = normals[(std::size_t)target.vertexPoint(range.start + k)];
            sum = { sum[0] + n[0], sum[1] + n[1], sum[2] + n[2] };
        }
    });
    for (Vec3& n : normals) {
        n = normalized(n);
    }

    return normals;
} // implicitPointNormals

enum PatternMatchEnum {
    ePatternMatchNone = 0,
    ePatternMatchSelected,
    ePatternMatchExcluded,
};

// What the last token of the pattern naming @p name says about it.
PatternMatchEnum
patternMatch(const std::string& name,
             const std::vector<std::string>& tokens)
{
    PatternMatchEnum match = ePatternMatchNone;
    for (const std::string& token : tokens) {
        if (!token.empty() && (token[0] == '^')) {
            if (fnmatch(token.c_str() + 1, name.c_str(), 0) == 0) {
                match = ePatternMatchExcluded;
            }
        } else if (fnmatch(token.c_str(), name.c_str(), 0) == 0) {
            match = ePatternMatchSelected;
        }
    }

    return match;
}

std::vector<std::string>
patternTokens(const std::string& pattern)
{
    std::string spaced = pattern;
    std::replace(spaced.begin(), spaced.end(), ',', ' ');
    std::istringstream stream(spaced);
    std::vector<std::string> tokens;
    std::string token;
    while (stream >> token) {
        tokens.push_back(token);
    }

    return tokens;
}

bool
isBlank(const std::string& text)
{
    return text.find_first_not_of(" \t\r\n") == std::string::npos;
}

bool
isPackedIntrinsic(const std::string& name)
{
    return (name == kGeoPackedXformAttr) || (name == kGeoPackedBoundsAttr) || (name == kGeoPackedDetailAttr) || (name == kGeoPackedUSDPathAttr) || (name == kGeoPackedUSDParentXformAttr) || (name == kGeoVDBGridAttr) || (name == kGeoVDBBoundsAttr);
}

bool
isMaterialAttribute(const std::string& name)
{
    return (name == "shop_materialpath") || (name == "usdmaterialpath") || (name == "material_override");
}

enum TransformKindEnum {
    eTransformNone = 0,
    eTransformPoint,
    eTransformVector,
    eTransformNormal,
};

TransformKindEnum
transformKind(const GeoAttribute& a)
{
    if (!geoIsNumeric(a) || (a.tupleSize() != 3) || (a.storage() == eGeoStorageInt32) || (a.storage() == eGeoStorageInt64)) {
        return eTransformNone;
    }
    switch (a.typeInfo()) {
    case eGeoTypeInfoPoint:
        return eTransformPoint;
    case eGeoTypeInfoVector:
        return eTransformVector;
    case eGeoTypeInfoNormal:
        return eTransformNormal;
    default:
        return eTransformNone;
    }
}

struct CopyTransform {
    GeoMatrix4 m;
    Mat3 linear;
    Mat3 normal;

    explicit CopyTransform(const GeoMatrix4& matrix)
        : m(matrix)
        , linear(linearPart(matrix))
        , normal(identity3())
    {
        if (const std::optional<Mat3> inv = inverse3(linear)) {
            const Mat3& i = *inv;
            normal = { i[0], i[3], i[6], i[1], i[4], i[7], i[2], i[5], i[8] };
        }
    }
};

struct MirroredAttribute {
    const GeoAttribute* source;
    GeoAttribute* destination;
    TransformKindEnum kind;
};

void
copyAttributes(const std::vector<MirroredAttribute>& attributes,
               std::size_t destination,
               std::size_t source,
               const CopyTransform& xform)
{
    for (const MirroredAttribute& a : attributes) {
        geoCopyElement(*a.destination, destination, *a.source, source);
        if (a.kind == eTransformNone) {
            continue;
        }
        double v[3];
        geoReadNumeric(*a.source, source, std::span<double>(v, 3));
        Vec3 out;
        switch (a.kind) {
        case eTransformPoint:
            out = geoTransformPoint(xform.m, { v[0], v[1], v[2] });
            break;
        case eTransformVector:
            out = apply3(xform.linear, { v[0], v[1], v[2] });
            break;
        case eTransformNormal: {
            const double length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            out = normalized(apply3(xform.normal, { v[0], v[1], v[2] }));
            out = { out[0] * length, out[1] * length, out[2] * length };
            break;
        }
        case eTransformNone:
            break;
        }
        geoWriteNumeric(*a.destination, destination, std::span<const double>(out.data(), 3));
    }
}

std::vector<MirroredAttribute>
mirror(const GeoDetail& source,
       GeoDetailBuilder& output,
       GeoAttribClassEnum cls,
       bool skipPackedIntrinsics)
{
    std::vector<MirroredAttribute> out;
    for (const auto& [from, to] : geoMirrorAttributes(source, output, cls)) {
        if (skipPackedIntrinsics && isPackedIntrinsic(from->name())) {
            continue;
        }
        out.push_back(MirroredAttribute { from, to, transformKind(*from) });
    }

    return out;
}

struct MirroredGroup {
    const GeoElementGroup* source;
    GeoElementGroup* destination;
};

std::vector<MirroredGroup>
mirrorGroups(const GeoDetail& source,
             GeoDetailBuilder& output,
             GeoAttribClassEnum cls)
{
    std::vector<MirroredGroup> out;
    for (const std::string& name : source.groupNames(cls)) {
        out.push_back(MirroredGroup { source.findGroup(cls, name), &output.addGroup(cls, name) });
    }

    return out;
}

void
copyGroups(const std::vector<MirroredGroup>& groups,
           GeoOffset destination,
           GeoOffset source)
{
    for (const MirroredGroup& g : groups) {
        if (g.source->contains(source)) {
            g.destination->add(destination);
        }
    }
}

// The source elements one copy takes, as masks over storage offsets: the primitives, and the
// points kept even when no kept primitive uses them.
struct SourcePart {
    GeoElementMask primitives;
    GeoElementMask points;
};

// The primitives every one of whose points the mask holds.
GeoElementMask
primitivesOnPoints(const GeoDetail& source,
                   const GeoElementMask& points)
{
    GeoElementMask primitives((std::size_t)source.primitiveMap().offsetSize(), 0);
    source.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        const GeoVertexRange range = source.primitiveVertices(primitive);
        bool all = range.count > 0;
        for (GeoOffset k = 0; all && (k < range.count); ++k) {
            all = points[(std::size_t)source.vertexPoint(range.start + k)] != 0;
        }
        primitives[(std::size_t)primitive] = all ? 1 : 0;
    });

    return primitives;
}

bool
selectSource(const GeoDetail& source,
             const std::string& group,
             GeoCopySourceGroupTypeEnum groupType,
             SourcePart* part,
             std::string* errorMessage)
{
    if (isBlank(group)) {
        part->primitives.assign((std::size_t)source.primitiveMap().offsetSize(), 1);
        part->points.assign((std::size_t)source.pointMap().offsetSize(), 1);

        return true;
    }
    GeoGroupTypeEnum type = groupType == eGeoCopySourceGroupTypePoints ? eGeoGroupTypePoints : eGeoGroupTypePrimitives;
    if (groupType == eGeoCopySourceGroupTypeGuess) {
        const GeoGroupTypeEnum allowed[] = { eGeoGroupTypePoints, eGeoGroupTypePrimitives };
        if (!geoGuessGroupType(source, group, allowed, eGeoGroupTypePrimitives, &type, errorMessage)) {
            return false;
        }
    }
    if (type == eGeoGroupTypePoints) {
        if (!geoSelectElements(source, eGeoAttribClassPoint, group, &part->points, errorMessage)) {
            return false;
        }
        part->primitives = primitivesOnPoints(source, part->points);

        return true;
    }
    part->points.assign((std::size_t)source.pointMap().offsetSize(), 0);

    return geoSelectElements(source, eGeoAttribClassPrimitive, group, &part->primitives, errorMessage);
}

GeoDetailConstPtr
extractPart(const GeoDetailConstPtr& source,
            const SourcePart& part)
{
    std::vector<GeoOffset> droppedPrimitives;
    source->primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        if (!part.primitives[std::size_t(primitive)]) {
            droppedPrimitives.push_back(primitive);
        }
    });
    std::vector<GeoOffset> droppedPoints;
    source->pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        if (!part.points[std::size_t(point)]) {
            droppedPoints.push_back(point);
        }
    });
    if (droppedPrimitives.empty() && droppedPoints.empty()) {
        return source;
    }
    GeoDetailBuilder builder(*source);
    builder.deletePrimitives(droppedPrimitives, false);
    builder.deletePoints(droppedPoints, eGeoPointDeleteKeepReferenced);

    return std::make_shared<const GeoDetail>(builder.finish());
}

// One copy's new elements, as offset ranges: the output starts empty and only grows.
struct CopyElements {
    GeoOffset pointBegin = 0, pointEnd = 0;
    GeoOffset vertexBegin = 0, vertexEnd = 0;
    GeoOffset primitiveBegin = 0, primitiveEnd = 0;

    GeoOffset begin(GeoAttribClassEnum cls) const
    {
        return cls == eGeoAttribClassPoint ? pointBegin : cls == eGeoAttribClassVertex ? vertexBegin
                                                                                       : primitiveBegin;
    }

    GeoOffset end(GeoAttribClassEnum cls) const
    {
        return cls == eGeoAttribClassPoint ? pointEnd : cls == eGeoAttribClassVertex ? vertexEnd
                                                                                     : primitiveEnd;
    }
};

// The part of the source one piece value selects, and what copying it needs.
struct Piece {
    GeoDetailConstPtr detail;
    std::vector<GeoOffset> sourcePoints;
    std::vector<GeoOffset> localPoint;
    std::vector<MirroredAttribute> attributes[3];
    std::vector<MirroredGroup> groups[3];
    GeoMatrix4 recentre = geoMatrixIdentity();

    bool empty() const
    {
        return (detail->pointCount() == 0) && (detail->primitiveCount() == 0);
    }
};

void
expandCopy(const Piece& piece,
           const CopyTransform& xform,
           GeoDetailBuilder& output)
{
    const GeoDetail& source = *piece.detail;
    const std::vector<GeoOffset>& sourcePoints = piece.sourcePoints;
    const std::vector<GeoOffset>& localPoint = piece.localPoint;
    const GeoOffset firstPoint = output.appendPoints((GeoIndex)sourcePoints.size());
    for (std::size_t i = 0; i < sourcePoints.size(); ++i) {
        const GeoOffset point = firstPoint + (GeoOffset)i;
        const Vec3 p = geoTransformPoint(xform.m, source.pointPosition(sourcePoints[i]));
        output.setPointPosition(point, p[0], p[1], p[2]);
        copyAttributes(piece.attributes[eGeoAttribClassPoint], (std::size_t)point, (std::size_t)sourcePoints[i], xform);
        copyGroups(piece.groups[eGeoAttribClassPoint], point, sourcePoints[i]);
    }

    std::vector<GeoOffset> batch;
    std::vector<std::int32_t> counts;
    std::vector<GeoOffset> corners;
    GeoPrimitiveTypeEnum batchType = eGeoPrimitivePolygon;
    auto finishPrimitive = [&](GeoOffset sourcePrimitive,
                               GeoOffset primitive) {
        copyAttributes(piece.attributes[eGeoAttribClassPrimitive], (std::size_t)primitive, (std::size_t)sourcePrimitive, xform);
        copyGroups(piece.groups[eGeoAttribClassPrimitive], primitive, sourcePrimitive);
        const GeoVertexRange from = source.primitiveVertices(sourcePrimitive);
        const GeoVertexRange to = output.detail().primitiveVertices(primitive);
        for (GeoOffset k = 0; k < std::min(from.count, to.count); ++k) {
            copyAttributes(piece.attributes[eGeoAttribClassVertex], (std::size_t)(to.start + k), (std::size_t)(from.start + k), xform);
            copyGroups(piece.groups[eGeoAttribClassVertex], to.start + k, from.start + k);
        }
    };
    auto flush = [&]() {
        if (batch.empty()) {
            return;
        }
        const GeoOffset first = output.appendPrimitives(batchType, counts, corners);
        for (std::size_t k = 0; k < batch.size(); ++k) {
            finishPrimitive(batch[k], first + (GeoOffset)k);
        }
        batch.clear();
        counts.clear();
        corners.clear();
    };
    source.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        const GeoPrimitiveTypeEnum type = source.primitiveType(primitive);
        const GeoVertexRange range = source.primitiveVertices(primitive);
        if (geoPrimitiveIsPacked(type)) {
            flush();
            const GeoOffset pivot = firstPoint + localPoint[(std::size_t)source.vertexPoint(range.start)];
            const GeoMatrix4 transform = geoMatrixMultiply(xform.m, geoPackedTransform(source, primitive));
            GeoOffset packed;
            if (type == eGeoPrimitivePackedGeometry) {
                packed = geoAppendPackedGeometry(output, pivot, geoPackedDetail(source, primitive), transform);
            } else {
                packed = geoAppendPackedUSD(output, pivot, geoPackedUSDPath(source, primitive), geoPackedUSDParentTransform(source, primitive),
                                            transform, geoPackedLocalBounds(source, primitive));
            }
            finishPrimitive(primitive, packed);

            return;
        }
        if (type == eGeoPrimitiveVDB) {
            flush();
            const GeoOffset pivot = firstPoint + localPoint[(std::size_t)source.vertexPoint(range.start)];
            const GeoOffset vdb = geoAppendVDB(output, pivot, geoVDB(source, primitive), geoVDBName(source, primitive));
            geoTransformVDB(output, vdb, xform.m);
            finishPrimitive(primitive, vdb);

            return;
        }
        if (!batch.empty() && (type != batchType)) {
            flush();
        }
        batchType = type;
        batch.push_back(primitive);
        counts.push_back((std::int32_t)range.count);
        for (GeoOffset k = 0; k < range.count; ++k) {
            corners.push_back(firstPoint + localPoint[(std::size_t)source.vertexPoint(range.start + k)]);
        }
    });
    flush();
} // expandCopy

enum PieceKindEnum {
    ePieceKindNone = 0,
    ePieceKindInteger,
    ePieceKindString,
};

PieceKindEnum
pieceKind(const GeoAttribute* a)
{
    if (!a || a->isArray()) {
        return ePieceKindNone;
    }
    switch (a->storage()) {
    case eGeoStorageInt32:
    case eGeoStorageInt64:
        return ePieceKindInteger;
    case eGeoStorageString:
        return ePieceKindString;
    case eGeoStorageFloat32:
    case eGeoStorageFloat64:
    case eGeoStorageDict:
        break;
    }

    return ePieceKindNone;
}

std::int64_t
integerValue(const GeoAttribute& a,
             GeoOffset offset)
{
    return a.storage() == eGeoStorageInt64 ? a.get<std::int64_t>((std::size_t)offset) : (std::int64_t)a.get<std::int32_t>((std::size_t)offset);
}

std::string
pieceKey(const GeoAttribute& a,
         GeoOffset offset)
{
    return a.storage() == eGeoStorageString ? std::string(a.getString((std::size_t)offset)) : std::to_string(integerValue(a, offset));
}

// How the source is split into pieces, and which piece each selected target point takes.
struct PieceMatching {
    const GeoAttribute* target = nullptr;
    const GeoAttribute* source = nullptr;
    GeoAttribClassEnum sourceClass = eGeoAttribClassPrimitive;
    // An integer on the target and no such attribute on the source: the value numbers the one
    // source primitive to copy.
    bool byPrimitiveNumber = false;
};

bool
pieceMatching(const GeoDetail& source,
              const GeoDetail& target,
              const std::string& name,
              PieceMatching* matching,
              std::string* errorMessage)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };
    matching->target = target.findAttribute(eGeoAttribClassPoint, name);
    const PieceKindEnum targetKind = pieceKind(matching->target);
    if (targetKind == ePieceKindNone) {
        return fail("The Target points have no integer or string attribute \"" + name + "\" to use as the Piece Attribute.");
    }
    matching->source = source.findAttribute(eGeoAttribClassPrimitive, name);
    matching->sourceClass = eGeoAttribClassPrimitive;
    if (!matching->source) {
        matching->source = source.findAttribute(eGeoAttribClassPoint, name);
        matching->sourceClass = eGeoAttribClassPoint;
    }
    if (!matching->source) {
        if (targetKind == ePieceKindInteger) {
            matching->byPrimitiveNumber = true;

            return true;
        }

        return fail("The Source has no primitive or point attribute \"" + name + "\" to match the Target's.");
    }
    if (pieceKind(matching->source) != targetKind) {
        return fail("The Piece Attribute \"" + name + "\" must be an integer on both inputs or a string on both.");
    }

    return true;
}

// The source part per piece value, given the part the source group selects.
std::map<std::string, SourcePart>
splitPieces(const GeoDetail& source,
            const SourcePart& selected,
            const PieceMatching& matching,
            const std::set<std::string>& wanted)
{
    std::map<std::string, SourcePart> parts;
    auto partFor = [&](const std::string& key) -> SourcePart* {
        if (!wanted.count(key)) {
            return nullptr;
        }
        auto it = parts.find(key);
        if (it == parts.end()) {
            SourcePart empty;
            empty.primitives.assign((std::size_t)source.primitiveMap().offsetSize(), 0);
            empty.points.assign((std::size_t)source.pointMap().offsetSize(), 0);
            it = parts.emplace(key, std::move(empty)).first;
        }

        return &it->second;
    };
    if (matching.byPrimitiveNumber) {
        for (const std::string& key : wanted) {
            const long long number = std::stoll(key);
            if ((number < 0) || (number >= (long long)source.primitiveCount())) {
                continue;
            }
            const GeoOffset primitive = source.primitiveMap().offsetFromIndex((GeoIndex)number);
            if (selected.primitives[(std::size_t)primitive]) {
                partFor(key)->primitives[(std::size_t)primitive] = 1;
            }
        }

        return parts;
    }
    if (matching.sourceClass == eGeoAttribClassPrimitive) {
        source.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
            if (!selected.primitives[(std::size_t)primitive]) {
                return;
            }
            if (SourcePart* part = partFor(pieceKey(*matching.source, primitive))) {
                part->primitives[(std::size_t)primitive] = 1;
            }
        });

        return parts;
    }
    std::vector<std::string> pointKeys((std::size_t)source.pointMap().offsetSize());
    source.pointMap().forEachLive([&](GeoIndex, GeoOffset point) {
        pointKeys[(std::size_t)point] = pieceKey(*matching.source, point);
        if (!selected.points[(std::size_t)point]) {
            return;
        }
        if (SourcePart* part = partFor(pointKeys[(std::size_t)point])) {
            part->points[(std::size_t)point] = 1;
        }
    });
    // A primitive belongs to a piece when all its points do.
    source.primitiveMap().forEachLive([&](GeoIndex, GeoOffset primitive) {
        if (!selected.primitives[(std::size_t)primitive]) {
            return;
        }
        const GeoVertexRange range = source.primitiveVertices(primitive);
        if (range.count == 0) {
            return;
        }
        const std::string& key = pointKeys[(std::size_t)source.vertexPoint(range.start)];
        for (GeoOffset k = 1; k < range.count; ++k) {
            if (pointKeys[(std::size_t)source.vertexPoint(range.start + k)] != key) {
                return;
            }
        }
        if (SourcePart* part = partFor(key)) {
            part->primitives[(std::size_t)primitive] = 1;
        }
    });

    return parts;
} // splitPieces

GeoAttribClassEnum
applyClass(GeoCopyApplyToEnum applyTo)
{
    return applyTo == eGeoCopyApplyToVertices ? eGeoAttribClassVertex : applyTo == eGeoCopyApplyToPrimitives ? eGeoAttribClassPrimitive
                                                                                                             : eGeoAttribClassPoint;
}

struct Application {
    GeoAttribClassEnum cls;
    GeoCopyApplyMethodEnum method;
};

struct CompiledRule {
    GeoAttribClassEnum cls;
    GeoCopyApplyMethodEnum method;
    std::vector<std::string> tokens;
};

// The last enabled rule selecting a name decides how it applies. Material paths go to
// primitives, and apply even when no rule selects them, unless a rule excludes them.
std::optional<Application>
resolveApplication(const std::string& name,
                   const std::vector<CompiledRule>& rules)
{
    const bool material = isMaterialAttribute(name);
    std::optional<Application> result;
    if (material) {
        result = Application { eGeoAttribClassPrimitive, eGeoCopyApplyMethodCopy };
    }
    for (const CompiledRule& rule : rules) {
        const PatternMatchEnum match = patternMatch(name, rule.tokens);
        if (match == ePatternMatchSelected) {
            result = Application { material ? eGeoAttribClassPrimitive : rule.cls, rule.method };
        } else if ((match == ePatternMatchExcluded) && material) {
            result.reset();
        }
    }
    if (result && (result->method == eGeoCopyApplyMethodNothing)) {
        result.reset();
    }

    return result;
}

double
combine(GeoCopyApplyMethodEnum method,
        double existing,
        double value)
{
    switch (method) {
    case eGeoCopyApplyMethodMultiply:
        return existing * value;
    case eGeoCopyApplyMethodAdd:
        return existing + value;
    case eGeoCopyApplyMethodSubtract:
        return existing - value;
    default:
        return value;
    }
}

void
applyAttribute(GeoDetailBuilder& output,
               const GeoAttribute& from,
               const Application& application,
               const std::vector<GeoOffset>& targetPoints,
               const std::vector<CopyElements>& elements)
{
    const GeoAttribClassEnum cls = application.cls;
    GeoAttribute* existing = output.attributeForWriting(cls, from.name());
    const bool numeric = geoIsNumeric(from);
    if ((application.method != eGeoCopyApplyMethodCopy) && numeric && existing && geoIsNumeric(*existing)) {
        const int n = existing->tupleSize();
        const int m = from.tupleSize();
        double values[GeoAttribute::kMaxTupleSize];
        double operand[GeoAttribute::kMaxTupleSize];
        for (std::size_t i = 0; i < targetPoints.size(); ++i) {
            geoReadNumeric(from, (std::size_t)targetPoints[i], std::span<double>(operand, (std::size_t)m));
            for (GeoOffset offset = elements[i].begin(cls); offset < elements[i].end(cls); ++offset) {
                geoReadNumeric(*existing, (std::size_t)offset, std::span<double>(values, (std::size_t)n));
                for (int k = 0; k < n; ++k) {
                    if ((m == 1) || (k < m)) {
                        values[k] = combine(application.method, values[k], operand[m == 1 ? 0 : k]);
                    }
                }
                geoWriteNumeric(*existing, (std::size_t)offset, std::span<const double>(values, (std::size_t)n));
            }
        }

        return;
    }
    // Without a value to combine with, multiplying and adding copy, and subtracting copies the
    // negated value, as from zero.
    const bool negate = numeric && (application.method == eGeoCopyApplyMethodSubtract);
    GeoAttribute& destination = output.addAttribute(cls, from.desc());
    double values[GeoAttribute::kMaxTupleSize];
    for (std::size_t i = 0; i < targetPoints.size(); ++i) {
        for (GeoOffset offset = elements[i].begin(cls); offset < elements[i].end(cls); ++offset) {
            geoCopyElement(destination, (std::size_t)offset, from, (std::size_t)targetPoints[i]);
            if (negate) {
                const std::span<double> v(values, (std::size_t)from.tupleSize());
                geoReadNumeric(destination, (std::size_t)offset, v);
                for (double& x : v) {
                    x = -x;
                }
                geoWriteNumeric(destination, (std::size_t)offset, std::span<const double>(v.data(), v.size()));
            }
        }
    }
} // applyAttribute

// Multiplying, adding and subtracting a group intersect, unite and subtract the memberships.
void
applyGroup(GeoDetailBuilder& output,
           const std::string& name,
           const GeoElementGroup& from,
           const Application& application,
           const std::vector<GeoOffset>& targetPoints,
           const std::vector<CopyElements>& elements)
{
    const GeoAttribClassEnum cls = application.cls;
    const bool existed = output.detail().findGroup(cls, name) != nullptr;
    GeoElementGroup& destination = output.addGroup(cls, name);
    for (std::size_t i = 0; i < targetPoints.size(); ++i) {
        const bool inTarget = from.contains(targetPoints[i]);
        for (GeoOffset offset = elements[i].begin(cls); offset < elements[i].end(cls); ++offset) {
            const bool member = existed && destination.contains(offset);
            bool result = inTarget;
            switch (application.method) {
            case eGeoCopyApplyMethodMultiply:
                result = existed ? (member && inTarget) : inTarget;
                break;
            case eGeoCopyApplyMethodAdd:
                result = existed ? (member || inTarget) : inTarget;
                break;
            case eGeoCopyApplyMethodSubtract:
                result = existed ? (member && !inTarget) : !inTarget;
                break;
            default:
                break;
            }
            destination.set(offset, result);
        }
    }
}

const GeoAttribute*
vectorPointAttribute(const GeoDetail& detail,
                     const char* name)
{
    const GeoAttribute* a = numericPointAttribute(detail, name, 3);

    return (a && (a->tupleSize() == 3)) ? a : nullptr;
}

const GeoAttributeDesc kVelocityDesc { "v", eGeoStorageFloat32, 3, eGeoTypeInfoVector, false };

GeoCopyApplyToEnum
applyToFromName(const std::string& name)
{
    return name == "vertices" ? eGeoCopyApplyToVertices : name == "primitives" ? eGeoCopyApplyToPrimitives
                                                                               : eGeoCopyApplyToPoints;
}

GeoCopyApplyMethodEnum
applyMethodFromName(const std::string& name)
{
    return name == "multiply" ? eGeoCopyApplyMethodMultiply
        : name == "add"       ? eGeoCopyApplyMethodAdd
        : name == "subtract"  ? eGeoCopyApplyMethodSubtract
        : name == "nothing"   ? eGeoCopyApplyMethodNothing
                              : eGeoCopyApplyMethodCopy;
}

const char* const kApplyToNames[] = { "points", "vertices", "primitives" };
const char* const kApplyMethodNames[] = { "copy", "multiply", "add", "subtract", "nothing" };
} // anonymous namespace

const char*
geoCopyDisplayAsName(GeoCopyDisplayAsEnum displayAs)
{
    switch (displayAs) {
    case eGeoCopyDisplayAsPoints:
        return "points";
    case eGeoCopyDisplayAsBox:
        return "box";
    case eGeoCopyDisplayAsCentroid:
        return "centroid";
    case eGeoCopyDisplayAsHidden:
        return "hidden";
    case eGeoCopyDisplayAsFull:
    default:
        return "full";
    }
}

std::vector<GeoCopyAttributeRule>
geoCopyDefaultAttributeRules()
{
    return { GeoCopyAttributeRule() };
}

std::list<std::vector<std::string>>
geoCopyAttributeRulesToTable(const std::vector<GeoCopyAttributeRule>& rules)
{
    std::list<std::vector<std::string>> table;
    for (const GeoCopyAttributeRule& rule : rules) {
        table.push_back({ rule.enabled ? "on" : "off", rule.attributes, kApplyToNames[(int)rule.applyTo], kApplyMethodNames[(int)rule.method] });
    }

    return table;
}

std::vector<GeoCopyAttributeRule>
geoCopyAttributeRulesFromTable(const std::list<std::vector<std::string>>& table)
{
    std::vector<GeoCopyAttributeRule> rules;
    for (const std::vector<std::string>& row : table) {
        GeoCopyAttributeRule rule;
        if (row.size() > (std::size_t)KnobAttributeRules::eColumnEnabled) {
            rule.enabled = row[KnobAttributeRules::eColumnEnabled] != "off";
        }
        if (row.size() > (std::size_t)KnobAttributeRules::eColumnAttributes) {
            rule.attributes = row[KnobAttributeRules::eColumnAttributes];
        }
        if (row.size() > (std::size_t)KnobAttributeRules::eColumnApplyTo) {
            rule.applyTo = applyToFromName(row[KnobAttributeRules::eColumnApplyTo]);
        }
        if (row.size() > (std::size_t)KnobAttributeRules::eColumnApplyMethod) {
            rule.method = applyMethodFromName(row[KnobAttributeRules::eColumnApplyMethod]);
        }
        rules.push_back(rule);
    }

    return rules;
}

GeoMatrix4
geoCopyPointTransform(const GeoDetail& target,
                      GeoOffset point,
                      bool useOrientations,
                      const std::array<double, 3>* implicitNormal)
{
    return TargetOrientation(target).matrix(target, point, useOrientations, implicitNormal);
}

bool
copyGeometryToPoints(const GeoDetailConstPtr& source,
                     const GeoDetail& target,
                     const GeoCopyToPointsParams& params,
                     GeoDetailBuilder& output,
                     std::string* errorMessage)
{
    SourcePart selected;
    GeoElementMask targetSelected;
    if (!selectSource(*source, params.sourceGroup, params.sourceGroupType, &selected, errorMessage) || !geoSelectElements(target, eGeoAttribClassPoint, params.targetGroup, &targetSelected, errorMessage)) {
        return false;
    }
    std::vector<GeoOffset> targetPoints;
    target.pointMap().forEachLive([&](GeoIndex,
                                      GeoOffset point) {
        if (targetSelected[std::size_t(point)]) {
            targetPoints.push_back(point);
        }
    });

    // The piece each target point takes; nullptr for none.
    std::map<std::string, Piece> pieces;
    std::vector<Piece*> pieceOf(targetPoints.size(), nullptr);
    if (params.usePieceAttribute) {
        PieceMatching matching;
        if (!pieceMatching(*source, target, params.pieceAttribute, &matching, errorMessage)) {
            return false;
        }
        std::vector<std::string> keys(targetPoints.size());
        std::set<std::string> wanted;
        for (std::size_t i = 0; i < targetPoints.size(); ++i) {
            keys[i] = pieceKey(*matching.target, targetPoints[i]);
            wanted.insert(keys[i]);
        }
        for (auto& [key, part] : splitPieces(*source, selected, matching, wanted)) {
            pieces[key].detail = extractPart(source, part);
        }
        for (std::size_t i = 0; i < targetPoints.size(); ++i) {
            const auto it = pieces.find(keys[i]);
            if ((it != pieces.end()) && !it->second.empty()) {
                pieceOf[i] = &it->second;
            }
        }
    } else {
        Piece& whole = pieces[std::string()];
        whole.detail = extractPart(source, selected);
        if (!whole.empty()) {
            std::fill(pieceOf.begin(), pieceOf.end(), &whole);
        }
    }

    const TargetOrientation orientation(target);
    std::vector<Vec3> implicitNormals;
    if (params.useTargetOrientations && params.useImplicitNormal && orientation.needsImplicitNormal()) {
        implicitNormals = implicitPointNormals(target);
    }
    std::vector<GeoMatrix4> transforms(targetPoints.size(), geoMatrixIdentity());
    std::vector<Vec3> centres(targetPoints.size());
    for (std::size_t i = 0; i < targetPoints.size(); ++i) {
        if (!pieceOf[i]) {
            continue;
        }
        const GeoOffset point = targetPoints[i];
        const Vec3* implicitNormal = implicitNormals.empty() ? nullptr : &implicitNormals[(std::size_t)point];
        transforms[i] = orientation.matrix(target, point, params.useTargetOrientations, implicitNormal);
        centres[i] = orientation.centre(target, point, params.useTargetOrientations);
    }
    const GeoAttribute* targetVelocity = vectorPointAttribute(target, "v");
    const GeoAttribute* targetAngular = vectorPointAttribute(target, "w");

    output.setPointPrecision64(source->pointPrecision64());
    auto offsetSizes = [&output]() {
        const GeoDetail& d = output.detail();

        return std::array<GeoOffset, 3> { d.pointMap().offsetSize(), d.vertexMap().offsetSize(),
                                          d.primitiveMap().offsetSize() };
    };
    std::vector<CopyElements> elements(targetPoints.size());
    if (params.packAndInstance) {
        for (auto& [key, piece] : pieces) {
            if ((params.pivot == eGeoCopyPivotCentroid) && !piece.empty()) {
                const GeoBounds bounds = geoDetailBounds(*piece.detail);
                piece.recentre = translation({ -0.5 * (bounds.min[0] + bounds.max[0]), -0.5 * (bounds.min[1] + bounds.max[1]),
                                               -0.5 * (bounds.min[2] + bounds.max[2]) });
            }
        }
        // Consecutive copies of one piece are appended together, keeping the target order.
        std::size_t runBegin = 0;
        while (runBegin < targetPoints.size()) {
            Piece* piece = pieceOf[runBegin];
            std::size_t runEnd = runBegin + 1;
            while ((runEnd < targetPoints.size()) && (pieceOf[runEnd] == piece)) {
                ++runEnd;
            }
            if (piece) {
                const std::size_t count = runEnd - runBegin;
                const GeoOffset firstPoint = output.appendPoints((GeoIndex)count);
                std::vector<GeoOffset> pivots(count);
                std::vector<GeoMatrix4> packedTransforms(count);
                for (std::size_t k = 0; k < count; ++k) {
                    pivots[k] = firstPoint + (GeoOffset)k;
                    const Vec3& p = centres[runBegin + k];
                    output.setPointPosition(pivots[k], p[0], p[1], p[2]);
                    packedTransforms[k] = geoMatrixMultiply(transforms[runBegin + k], piece->recentre);
                }
                const GeoOffset firstPrimitive = geoAppendPackedGeometries(output, pivots, piece->detail, packedTransforms);
                for (std::size_t k = 0; k < count; ++k) {
                    const GeoOffset primitive = firstPrimitive + (GeoOffset)k;
                    const GeoOffset vertex = output.detail().primitiveVertices(primitive).start;
                    elements[runBegin + k] = CopyElements { pivots[k], pivots[k] + 1, vertex, vertex + 1, primitive, primitive + 1 };
                }
            }
            runBegin = runEnd;
        }
        GeoAttribute& lod = output.addAttribute(eGeoAttribClassPrimitive, GeoAttributeDesc { kGeoViewportLodAttr, eGeoStorageString, 1, eGeoTypeInfoNone, false });
        const char* lodName = geoCopyDisplayAsName(params.displayAs);
        for (std::size_t i = 0; i < targetPoints.size(); ++i) {
            if (pieceOf[i]) {
                lod.setString((std::size_t)elements[i].primitiveBegin, lodName);
            }
        }
        for (const GeoAttribute* motion : { targetVelocity, targetAngular }) {
            if (!motion) {
                continue;
            }
            GeoAttribute& destination = output.addAttribute(eGeoAttribClassPrimitive, motion->desc());
            for (std::size_t i = 0; i < targetPoints.size(); ++i) {
                if (pieceOf[i]) {
                    geoCopyElement(destination, (std::size_t)elements[i].primitiveBegin, *motion, (std::size_t)targetPoints[i]);
                }
            }
        }
    } else {
        geoCopyDetailAttributes(*source, output);
        for (auto& [key, piece] : pieces) {
            const GeoDetail& src = *piece.detail;
            piece.attributes[eGeoAttribClassPoint] = mirror(src, output, eGeoAttribClassPoint, false);
            piece.attributes[eGeoAttribClassVertex] = mirror(src, output, eGeoAttribClassVertex, false);
            piece.attributes[eGeoAttribClassPrimitive] = mirror(src, output, eGeoAttribClassPrimitive, true);
            piece.groups[eGeoAttribClassPoint] = mirrorGroups(src, output, eGeoAttribClassPoint);
            piece.groups[eGeoAttribClassVertex] = mirrorGroups(src, output, eGeoAttribClassVertex);
            piece.groups[eGeoAttribClassPrimitive] = mirrorGroups(src, output, eGeoAttribClassPrimitive);
            piece.localPoint.assign((std::size_t)src.pointMap().offsetSize(), 0);
            src.pointMap().forEachLive([&piece](GeoIndex index,
                                                GeoOffset point) {
                piece.localPoint[(std::size_t)point] = (GeoOffset)index;
                piece.sourcePoints.push_back(point);
            });
        }
        GeoAttribute* velocity = nullptr;
        if (targetVelocity || targetAngular) {
            velocity = output.attributeForWriting(eGeoAttribClassPoint, "v");
            if (!velocity) {
                velocity = &output.addAttribute(eGeoAttribClassPoint, kVelocityDesc);
            } else if (!geoIsNumeric(*velocity) || (velocity->tupleSize() != 3)) {
                // Replacing the Source's own v would leave the copies writing to a removed attribute.
                velocity = nullptr;
            }
        }
        for (std::size_t i = 0; i < targetPoints.size(); ++i) {
            if (!pieceOf[i]) {
                continue;
            }
            const std::array<GeoOffset, 3> before = offsetSizes();
            expandCopy(*pieceOf[i], CopyTransform(transforms[i]), output);
            const std::array<GeoOffset, 3> after = offsetSizes();
            elements[i] = CopyElements { before[0], after[0], before[1], after[1], before[2], after[2] };
            if (!velocity) {
                continue;
            }
            // The copy moves with the point's v and spins with its w around its centre.
            double linear[3] = { 0., 0., 0. };
            double angular[3] = { 0., 0., 0. };
            if (targetVelocity) {
                geoReadNumeric(*targetVelocity, (std::size_t)targetPoints[i], std::span<double>(linear, 3));
            }
            if (targetAngular) {
                geoReadNumeric(*targetAngular, (std::size_t)targetPoints[i], std::span<double>(angular, 3));
            }
            const Vec3 w = { angular[0], angular[1], angular[2] };
            for (GeoOffset point = elements[i].pointBegin; point < elements[i].pointEnd; ++point) {
                const Vec3 p = output.detail().pointPosition(point);
                const Vec3 spin = cross(w, { p[0] - centres[i][0], p[1] - centres[i][1], p[2] - centres[i][2] });
                double v[3];
                geoReadNumeric(*velocity, (std::size_t)point, std::span<double>(v, 3));
                for (int k = 0; k < 3; ++k) {
                    v[k] += linear[k] + spin[k];
                }
                geoWriteNumeric(*velocity, (std::size_t)point, std::span<const double>(v, 3));
            }
        }
    }

    std::vector<CompiledRule> rules;
    for (const GeoCopyAttributeRule& rule : params.targetAttributes) {
        if (rule.enabled) {
            rules.push_back(CompiledRule { applyClass(rule.applyTo), rule.method, patternTokens(rule.attributes) });
        }
    }
    // A v or w of another shape is no motion and stays with the rules.
    auto handledAbove = [&params, targetVelocity, targetAngular](const std::string& name) {
        if (name == "v") {
            return (targetVelocity != nullptr) || (!params.packAndInstance && (targetAngular != nullptr));
        }

        return (name == "w") && params.packAndInstance && (targetAngular != nullptr);
    };
    for (std::size_t i = 0; i < target.attributeCount(eGeoAttribClassPoint); ++i) {
        const GeoAttribute& a = target.attribute(eGeoAttribClassPoint, i);
        if ((a.name() == GeoDetail::kPositionName) || isPackedIntrinsic(a.name()) || handledAbove(a.name())) {
            continue;
        }
        if (const std::optional<Application> application = resolveApplication(a.name(), rules)) {
            applyAttribute(output, a, *application, targetPoints, elements);
        }
    }
    for (const std::string& name : target.groupNames(eGeoAttribClassPoint)) {
        const GeoElementGroup* group = target.findGroup(eGeoAttribClassPoint, name);
        if (!group) {
            continue;
        }
        if (const std::optional<Application> application = resolveApplication(name, rules)) {
            applyGroup(output, name, *group, *application, targetPoints, elements);
        }
    }

    return true;
} // copyGeometryToPoints

GeoCopyToPoints::GeoCopyToPoints(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoCopyToPoints::~GeoCopyToPoints()
{
}

const NodeSpec*
GeoCopyToPoints::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoCopyToPoints::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());
    GeoAttribOps::GeoOpsKnobParent parent = page;

    auto createString = [this, &parent](const QString& label,
                                        const char* name,
                                        const QString& toolTip,
                                        const std::string& defaultValue) {
        KnobStringPtr knob = createKnob<KnobString>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        parent.addKnob(knob);

        return knob;
    };
    auto createToggle = [this, &parent](const QString& label,
                                        const char* name,
                                        const QString& toolTip,
                                        bool defaultValue) {
        KnobBoolPtr knob = createKnob<KnobBool>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        parent.addKnob(knob);

        return knob;
    };
    auto createChoice = [this, &parent](const QString& label,
                                        const char* name,
                                        const QString& toolTip,
                                        const std::vector<ChoiceOption>& options,
                                        int defaultValue) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->populateChoices(options);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        parent.addKnob(knob);

        return knob;
    };

    _sourceGroup = createString(tr("Source Group"), kGeoCopyToPointsParamSourceGroup,
                                tr("The part of the Source to copy: a group pattern (group names, globs, element numbers, "
                                   "@attr comparisons, ! and ^). Selected primitives bring the points they use; selected "
                                   "points bring the primitives all of whose points are selected. Empty copies all of it."),
                                std::string());
    _sourceGroupType = createChoice(
        tr("Source Group Type"), kGeoCopyToPointsParamSourceGroupType,
        tr("Whether the Source Group selects points or primitives."),
        { ChoiceOption("guess", tr("Guess From Group").toStdString(),
                       tr("Points or primitives, from the groups and attributes the pattern names; primitives when it "
                          "names neither.")
                           .toStdString()),
          ChoiceOption("points", tr("Points").toStdString(), tr("The pattern selects Source points.").toStdString()),
          ChoiceOption("primitives", tr("Primitives").toStdString(), tr("The pattern selects Source primitives.").toStdString()) },
        (int)eGeoCopySourceGroupTypeGuess);
    _targetGroup = createString(tr("Target Group"), kGeoCopyToPointsParamTargetGroup,
                                tr("The Target points to copy onto: a group pattern (group names, globs, element numbers, @attr comparisons, "
                                   "! and ^). Empty copies onto every point."),
                                std::string());

    GeoAttribOps::geoOpsAddSeparator(this, page, "pieceSeparator");
    _usePieceAttribute = createToggle(tr("Use Piece Attribute"), kGeoCopyToPointsParamUsePieceAttribute,
                                      tr("Copies onto each Target point only the piece of the Source whose Piece Attribute "
                                         "matches the point's, instead of the whole Source."),
                                      false);
    _pieceAttribute = createString(tr("Piece Attribute"), kGeoCopyToPointsParamPieceAttribute,
                                   tr("An integer or string attribute of the Target points naming the piece each one takes. "
                                      "The Source's pieces are its primitives with that primitive attribute, else its points "
                                      "with that point attribute and the primitives all of whose points share a value. With "
                                      "an integer and no such Source attribute, the value numbers the Source primitive to copy. "
                                      "A point whose value matches no piece gets no copy."),
                                   "variant");

    GeoAttribOps::geoOpsAddSeparator(this, page, "orientationSeparator");
    _useTargetOrientations = createToggle(tr("Use Target Orientations"), kGeoCopyToPointsParamUseTargetOrientations,
                                          tr("Orients, scales and offsets each copy from its point's transform, orient, N, "
                                             "v, up, rot, pscale, scale, trans and pivot attributes. A transform replaces "
                                             "orient, N, v, up, rot, scale and pscale. Off, copies are only moved to their "
                                             "points."),
                                          true);
    _useImplicitNormal = createToggle(tr("Use Implicit Normal"), kGeoCopyToPointsParamUseImplicitNormal,
                                      tr("When the Target points have no N, orient or transform, aims each copy's +Z along "
                                         "the Target's vertex normals at its point, else the normal of its surface there."),
                                      true);

    const KnobGroupPtr packingGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Packing"), "packing", false);
    parent = packingGroup;
    _packAndInstance = createToggle(tr("Pack And Instance"), kGeoCopyToPointsParamPackAndInstance,
                                    tr("Makes each copy one packed primitive, all copies of a piece sharing it instead of "
                                       "repeating it. Much lighter for many copies, but the copies cannot be edited one "
                                       "by one."),
                                    false);
    _pivot = createChoice(
        tr("Pivot"), kGeoCopyToPointsParamPivot, tr("With Pack And Instance: which point of the piece lands on each target point."),
        { ChoiceOption("origin", tr("Origin").toStdString(), tr("The piece's origin.").toStdString()),
          ChoiceOption("centroid", tr("Centroid").toStdString(), tr("The centre of the piece's bounding box.").toStdString()) },
        (int)eGeoCopyPivotCentroid);
    _displayAs = createChoice(
        tr("Display As"), kGeoCopyToPointsParamDisplayAs,
        tr("With Pack And Instance: how the viewer and USD scenes draw the packed copies. Rendering is unchanged."),
        { ChoiceOption("full", tr("Full Geometry").toStdString(), tr("The copies' geometry.").toStdString()),
          ChoiceOption("points", tr("Point Cloud").toStdString(), tr("The copies' points.").toStdString()),
          ChoiceOption("box", tr("Bounding Box").toStdString(), tr("Each copy's bounding box.").toStdString()),
          ChoiceOption("centroid", tr("Centroid").toStdString(), tr("A point at each copy's origin.").toStdString()),
          ChoiceOption("hidden", tr("Hidden").toStdString(), tr("Nothing.").toStdString()) },
        (int)eGeoCopyDisplayAsFull);

    const KnobGroupPtr attributesFromTargetGroup = GeoAttribOps::geoOpsAddGroup(this, page, tr("Attributes From Target"), "attributesFromTarget", true);
    parent = attributesFromTargetGroup;
    KnobButtonPtr reset = createKnob<KnobButton>(tr("Reset Attributes").toStdString());
    reset->setName(kGeoCopyToPointsParamResetAttributes);
    reset->setHintToolTip(tr("Replaces the Target Attributes rules with the default one.").toStdString());
    attributesFromTargetGroup->addKnob(reset);
    _resetAttributes = reset;

    KnobAttributeRulesPtr rules = createKnob<KnobAttributeRules>(tr("Target Attributes").toStdString());
    rules->setName(kGeoCopyToPointsParamTargetAttributes);
    rules->setHintToolTip(
        tr("How the Target point attributes and point groups reach the copies. Each enabled rule names attributes and "
           "groups (names separated by spaces or commas, * and ? wildcards, ^ leaves a name out), the elements of each copy "
           "they go to, and how they combine with what the copy already has: copy replaces it, multiply, add and subtract "
           "combine numbers component by component and intersect, unite or subtract groups, and nothing leaves it. The last "
           "rule naming an attribute decides. Material paths always go to primitives, unless a rule leaves them out. v and "
           "w are always applied: they set the copies' velocities.")
            .toStdString());
    rules->setDefaultValue(rules->encodeToKnobTableFormat(geoCopyAttributeRulesToTable(geoCopyDefaultAttributeRules())));
    rules->setAnimationEnabled(false);
    attributesFromTargetGroup->addKnob(rules);
    _targetAttributes = rules;

    updateEnabled();
} // GeoCopyToPoints::initializeKnobs

void
GeoCopyToPoints::updateEnabled()
{
    const KnobBoolPtr pack = _packAndInstance.lock();
    const KnobBoolPtr orientations = _useTargetOrientations.lock();
    const KnobBoolPtr usePiece = _usePieceAttribute.lock();
    const bool packed = pack && pack->getValue();
    if (const KnobChoicePtr pivot = _pivot.lock()) {
        pivot->setAllDimensionsEnabled(packed);
    }
    if (const KnobChoicePtr displayAs = _displayAs.lock()) {
        displayAs->setAllDimensionsEnabled(packed);
    }
    if (const KnobStringPtr piece = _pieceAttribute.lock()) {
        piece->setAllDimensionsEnabled(usePiece && usePiece->getValue());
    }
    if (const KnobBoolPtr implicit = _useImplicitNormal.lock()) {
        implicit->setAllDimensionsEnabled(orientations && orientations->getValue());
    }
}

void
GeoCopyToPoints::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoCopyToPoints::knobChanged(KnobI* k,
                             ValueChangedReasonEnum /*reason*/,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/)
{
    const KnobButtonPtr reset = _resetAttributes.lock();
    const KnobAttributeRulesPtr rules = _targetAttributes.lock();
    if (reset && rules && (k == reset.get())) {
        setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
        rules->setTable(geoCopyAttributeRulesToTable(geoCopyDefaultAttributeRules()));
        setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);

        return true;
    }
    const KnobBoolPtr pack = _packAndInstance.lock();
    const KnobBoolPtr orientations = _useTargetOrientations.lock();
    const KnobBoolPtr usePiece = _usePieceAttribute.lock();
    if ((pack && (k == pack.get())) || (orientations && (k == orientations.get())) || (usePiece && (k == usePiece.get()))) {
        updateEnabled();

        return true;
    }

    return false;
}

GeoCopyToPointsParams
GeoCopyToPoints::readParams(double time,
                            ViewSpec view) const
{
    GeoCopyToPointsParams p;
    auto text = [time, view](const KnobStringWPtr& weak,
                             const std::string& fallback) {
        const KnobStringPtr knob = weak.lock();

        return knob ? knob->getValueAtTime(time, 0, view) : fallback;
    };
    auto toggle = [time, view](const KnobBoolWPtr& weak,
                               bool fallback) {
        const KnobBoolPtr knob = weak.lock();

        return knob ? knob->getValueAtTime(time, 0, view) : fallback;
    };
    auto choice = [time, view](const KnobChoiceWPtr& weak,
                               int fallback,
                               int last) {
        const KnobChoicePtr knob = weak.lock();
        const int value = knob ? knob->getValueAtTime(time, 0, view) : fallback;

        return ((value >= 0) && (value <= last)) ? value : fallback;
    };
    p.sourceGroup = text(_sourceGroup, p.sourceGroup);
    p.sourceGroupType = (GeoCopySourceGroupTypeEnum)choice(_sourceGroupType, (int)p.sourceGroupType, (int)eGeoCopySourceGroupTypePrimitives);
    p.targetGroup = text(_targetGroup, p.targetGroup);
    p.usePieceAttribute = toggle(_usePieceAttribute, p.usePieceAttribute);
    p.pieceAttribute = text(_pieceAttribute, p.pieceAttribute);
    p.packAndInstance = toggle(_packAndInstance, p.packAndInstance);
    p.pivot = (GeoCopyPivotEnum)choice(_pivot, (int)p.pivot, (int)eGeoCopyPivotCentroid);
    p.displayAs = (GeoCopyDisplayAsEnum)choice(_displayAs, (int)p.displayAs, (int)eGeoCopyDisplayAsHidden);
    p.useTargetOrientations = toggle(_useTargetOrientations, p.useTargetOrientations);
    p.useImplicitNormal = toggle(_useImplicitNormal, p.useImplicitNormal);
    if (const KnobAttributeRulesPtr rules = _targetAttributes.lock()) {
        std::list<std::vector<std::string>> table;
        rules->getTable(&table);
        p.targetAttributes = geoCopyAttributeRulesFromTable(table);
    }

    return p;
}

StatusEnum
GeoCopyToPoints::renderGeometry(const GeoRenderActionArgs& args,
                                GeoDetailConstPtr* outputDetail,
                                std::string* errorMessage)
{
    const GeoDetailConstPtr source = args.getInputDetail(0);
    const GeoDetailConstPtr target = args.getInputDetail(1);
    if (!source || !target) {
        if (errorMessage) {
            *errorMessage = tr("GeoCopyToPoints needs geometry on both its Source and Target inputs.").toStdString();
        }

        return eStatusFailed;
    }
    const GeoCopyToPointsParams params = readParams(args.time, args.view);

    return renderGeometryGenerator([&source, &target, &params](GeoDetailBuilder& detail, std::string* error) {
        return copyGeometryToPoints(source, *target, params, detail, error) ? eStatusOK : eStatusFailed;
    },
                                   outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
