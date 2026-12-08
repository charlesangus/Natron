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

#include "GeoEdit.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <exception>
#include <limits>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoConnectivity.h"
#include "Engine/Geo/GeoGroupOps.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPointTree.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoNormals.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"

NATRON_NAMESPACE_ENTER

namespace {

const char kNormalName[] = "N";
const char kUpName[] = "up";
const char kFormatVersion[] = "1";

void
appendNumber(std::string* out,
             double value)
{
    char buffer[64];
    const std::to_chars_result r = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out->append(buffer, r.ptr);
}

void
appendNumber(std::string* out,
             GeoIndex value)
{
    char buffer[32];
    const std::to_chars_result r = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out->append(buffer, r.ptr);
}

std::vector<std::string_view>
splitOn(std::string_view s,
        char separator)
{
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (start <= s.size()) {
        const std::size_t end = s.find(separator, start);
        const std::size_t stop = (end == std::string_view::npos) ? s.size() : end;
        parts.push_back(s.substr(start, stop - start));
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }

    return parts;
}

// The space-separated words of a record, empty words dropped.
std::vector<std::string_view>
words(std::string_view record)
{
    std::vector<std::string_view> out;
    for (std::string_view w : splitOn(record, ' ')) {
        if (!w.empty()) {
            out.push_back(w);
        }
    }

    return out;
}

template <typename T>
bool
parseNumber(std::string_view s,
            T* value)
{
    const char* end = s.data() + s.size();
    const std::from_chars_result r = std::from_chars(s.data(), end, *value);

    return (r.ec == std::errc()) && (r.ptr == end);
}

bool
isUsableVector(const GeoAttribute* attribute)
{
    return attribute && !attribute->isArray() && (attribute->tupleSize() >= 3)
        && ((attribute->storage() == eGeoStorageFloat32) || (attribute->storage() == eGeoStorageFloat64));
}

GeoMatrix4
translation(const std::array<double, 3>& delta)
{
    GeoMatrix4 m = geoMatrixIdentity();
    m[3] = delta[0];
    m[7] = delta[1];
    m[11] = delta[2];

    return m;
}

std::vector<GeoIndex>
sortedUnique(std::vector<GeoIndex> v)
{
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());

    return v;
}

typedef std::array<double, 3> Vec3;

// Below this length a summed direction is taken to cancel out.
const double kDegenerateLength = 1e-9;

Vec3
sub(const Vec3& a,
    const Vec3& b)
{
    return Vec3 { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

double
dot(const Vec3& a,
    const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return Vec3 { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

void
addScaled(Vec3* a,
          const Vec3& b,
          double s)
{
    for (int c = 0; c < 3; ++c) {
        (*a)[c] += b[c] * s;
    }
}

bool
normalize(Vec3* v)
{
    const double length = std::sqrt(dot(*v, *v));
    if (!(length > kDegenerateLength)) {
        return false;
    }
    for (double& c : *v) {
        c /= length;
    }

    return true;
}

// @p v without its part along the unit vector @p axis, normalized; false when nothing is left.
bool
perpendicular(const Vec3& v,
              const Vec3& axis,
              Vec3* out)
{
    *out = v;
    addScaled(out, axis, -dot(v, axis));

    return normalize(out);
}

double
readComponent(const GeoAttribute& attribute,
              GeoOffset offset,
              int component)
{
    return (attribute.storage() == eGeoStorageFloat64) ? attribute.get<double>(std::size_t(offset), component)
                                                       : double(attribute.get<float>(std::size_t(offset), component));
}

// Unit point normals, worked out per point asked for: N on points, or what GeoNormals computes
// for points from the polygons; zero for a point with none.
class PointNormals {
public:
    explicit PointNormals(const GeoDetail& detail)
        : _detail(detail)
        , _n(detail.findAttribute(eGeoAttribClassPoint, kNormalName))
    {
        if (!isUsableVector(_n)) {
            _n = nullptr;
            _reverse = detail.reverseTopology();
        }
    }

    Vec3 at(GeoOffset point) const
    {
        Vec3 v { 0., 0., 0. };
        if ((point < 0) || (std::size_t(point) >= _detail.elementOffsetSize(eGeoAttribClassPoint))) {
            return v;
        }
        if (_n) {
            v = Vec3 { readComponent(*_n, point, 0), readComponent(*_n, point, 1), readComponent(*_n, point, 2) };
        } else {
            // Summed in GeoNormals' order, polygons by number, so the result matches it exactly.
            std::vector<std::pair<GeoIndex, GeoOffset>> vertices;
            for (GeoOffset vertex : _reverse->pointVertices(point)) {
                vertices.emplace_back(_detail.primitiveMap().indexFromOffset(_detail.vertexPrimitive(vertex)), vertex);
            }
            std::sort(vertices.begin(), vertices.end());
            Vec3 sum { 0., 0., 0. };
            for (const auto& [index, vertex] : vertices) {
                const Vec3 area = GeoNormals::polygonAreaNormal(_detail, _detail.vertexPrimitive(vertex));
                for (std::size_t k = 0; k < 3; ++k) {
                    sum[k] += area[k];
                }
            }
            const double length = std::sqrt(dot(sum, sum));
            if (!(length > 0.)) {
                return v;
            }
            // GeoNormals stores N in single precision.
            for (std::size_t k = 0; k < 3; ++k) {
                v[k] = double(float(sum[k] / length));
            }
        }

        return normalize(&v) ? v : Vec3 { 0., 0., 0. };
    }

private:
    const GeoDetail& _detail;
    const GeoAttribute* _n;
    std::shared_ptr<const GeoReverseTopology> _reverse;
};

// Unit up vectors from an up attribute on points or primitives, each class standing in for the
// other by summing over the elements it touches; zero where there is none.
class UpVectors {
public:
    explicit UpVectors(const GeoDetail& detail)
        : _detail(detail)
        , _point(detail.findAttribute(eGeoAttribClassPoint, kUpName))
        , _primitive(detail.findAttribute(eGeoAttribClassPrimitive, kUpName))
    {
        if (!isUsableVector(_point)) {
            _point = nullptr;
        }
        if (!isUsableVector(_primitive)) {
            _primitive = nullptr;
        }
        if (!_point && _primitive) {
            _reverse = detail.reverseTopology();
        }
    }

    bool any() const
    {
        return _point || _primitive;
    }

    Vec3 atPoint(GeoOffset point) const
    {
        if ((point < 0) || (std::size_t(point) >= _detail.elementOffsetSize(eGeoAttribClassPoint))) {
            return Vec3 { 0., 0., 0. };
        }
        if (_point) {
            return read(*_point, point);
        }
        Vec3 sum { 0., 0., 0. };
        if (_reverse) {
            for (GeoOffset vertex : _reverse->pointVertices(point)) {
                addScaled(&sum, read(*_primitive, _detail.vertexPrimitive(vertex)), 1.);
            }
        }

        return normalize(&sum) ? sum : Vec3 { 0., 0., 0. };
    }

    Vec3 atPrimitive(GeoOffset primitive) const
    {
        if (_primitive) {
            return read(*_primitive, primitive);
        }
        Vec3 sum { 0., 0., 0. };
        if (_point) {
            const GeoVertexRange vertices = _detail.primitiveVertices(primitive);
            for (GeoOffset v = 0; v < vertices.count; ++v) {
                addScaled(&sum, read(*_point, _detail.vertexPoint(vertices.start + v)), 1.);
            }
        }

        return normalize(&sum) ? sum : Vec3 { 0., 0., 0. };
    }

private:
    static Vec3 read(const GeoAttribute& attribute,
                     GeoOffset offset)
    {
        Vec3 v { readComponent(attribute, offset, 0), readComponent(attribute, offset, 1), readComponent(attribute, offset, 2) };

        return normalize(&v) ? v : Vec3 { 0., 0., 0. };
    }

    const GeoDetail& _detail;
    const GeoAttribute* _point;
    const GeoAttribute* _primitive;
    std::shared_ptr<const GeoReverseTopology> _reverse;
};

GeoOffset
packedPivot(const GeoDetail& detail,
            GeoOffset primitive)
{
    const GeoVertexRange vertices = detail.primitiveVertices(primitive);

    return (vertices.count > 0) ? detail.vertexPoint(vertices.start) : GeoOffset(-1);
}

// One picked element: the points it drags, or a packed primitive, with its orientation.
struct Component {
    std::vector<GeoOffset> points;
    GeoOffset packed = -1;
    // A point the element owns, naming its connected piece.
    GeoOffset anchor = -1;
    Vec3 normal { 0., 0., 0. };
    Vec3 tangent { 0., 0., 0. };
    Vec3 up { 0., 0., 0. };
};

std::vector<Component>
pickedComponents(const GeoDetail& detail,
                 const GeoComponentSelection& selection,
                 const PointNormals* normals,
                 const UpVectors* ups)
{
    std::vector<Component> out;
    const GeoIndexMap& pointMap = detail.pointMap();
    auto pointOffset = [&](GeoIndex index) {
        return ((index >= 0) && (index < detail.pointCount())) ? pointMap.offsetFromIndex(index) : GeoOffset(-1);
    };
    auto normalOf = [&](GeoOffset o) {
        return normals ? normals->at(o) : Vec3 { 0., 0., 0. };
    };
    auto upOf = [&](GeoOffset o) {
        return ups ? ups->atPoint(o) : Vec3 { 0., 0., 0. };
    };
    switch (selection.type) {
    case eGeoComponentObjects:
        break;
    case eGeoComponentPoints:
        for (GeoIndex point : selection.elements) {
            const GeoOffset o = pointOffset(point);
            if (o >= 0) {
                Component c;
                c.points.push_back(o);
                c.anchor = o;
                c.normal = normalOf(o);
                c.up = upOf(o);
                out.push_back(std::move(c));
            }
        }
        break;
    case eGeoComponentEdges:
        for (const GeoEdge& edge : selection.edges) {
            const GeoOffset a = pointOffset(edge.p0);
            const GeoOffset b = pointOffset(edge.p1);
            if ((a < 0) || (b < 0)) {
                continue;
            }
            Component c;
            c.points = { a, b };
            c.anchor = a;
            c.normal = normalOf(a);
            addScaled(&c.normal, normalOf(b), 1.);
            c.up = upOf(a);
            addScaled(&c.up, upOf(b), 1.);
            c.tangent = sub(detail.pointPosition(b), detail.pointPosition(a));
            out.push_back(std::move(c));
        }
        break;
    case eGeoComponentPrimitives: {
        const GeoIndexMap& primitives = detail.primitiveMap();
        for (GeoIndex primitive : selection.elements) {
            const GeoOffset o = ((primitive >= 0) && (primitive < detail.primitiveCount())) ? primitives.offsetFromIndex(primitive) : GeoOffset(-1);
            if (o < 0) {
                continue;
            }
            Component c;
            if (ups) {
                c.up = ups->atPrimitive(o);
            }
            if (geoPrimitiveIsPacked(detail.primitiveType(o))) {
                const GeoMatrix4 m = geoPackedTransform(detail, o);
                c.packed = o;
                c.anchor = packedPivot(detail, o);
                c.normal = Vec3 { m[2], m[6], m[10] };
                c.tangent = Vec3 { m[0], m[4], m[8] };
                out.push_back(std::move(c));
                continue;
            }
            const GeoVertexRange vertices = detail.primitiveVertices(o);
            for (GeoOffset v = 0; v < vertices.count; ++v) {
                c.points.push_back(detail.vertexPoint(vertices.start + v));
            }
            if (c.points.empty()) {
                continue;
            }
            c.anchor = c.points.front();
            if (normals) {
                c.normal = GeoNormals::polygonAreaNormal(detail, o);
                if (!normalize(&c.normal)) {
                    for (GeoOffset p : c.points) {
                        addScaled(&c.normal, normalOf(p), 1.);
                    }
                }
            }
            if (c.points.size() >= 2) {
                c.tangent = sub(detail.pointPosition(c.points[1]), detail.pointPosition(c.points[0]));
            }
            out.push_back(std::move(c));
        }
        break;
    }
    }

    return out;
} // pickedComponents

// Positions spanning the components: their points, and the corners of packed primitives' bounds.
std::vector<Vec3>
spannedPositions(const GeoDetail& detail,
                 const std::vector<GeoOffset>& points,
                 const std::vector<GeoOffset>& packed)
{
    std::vector<Vec3> out;
    out.reserve(points.size() + packed.size() * 8);
    for (GeoOffset o : points) {
        out.push_back(detail.pointPosition(o));
    }
    for (GeoOffset o : packed) {
        const GeoBounds b = geoPackedWorldBounds(detail, o);
        for (int corner = 0; corner < 8; ++corner) {
            out.push_back(Vec3 { (corner & 1) ? b.max[0] : b.min[0], (corner & 2) ? b.max[1] : b.min[1], (corner & 4) ? b.max[2] : b.min[2] });
        }
    }

    return out;
}

Vec3
boxCentre(const std::vector<Vec3>& positions)
{
    Vec3 lo = positions.front();
    Vec3 hi = positions.front();
    for (const Vec3& p : positions) {
        for (int c = 0; c < 3; ++c) {
            lo[c] = std::min(lo[c], p[c]);
            hi[c] = std::max(hi[c], p[c]);
        }
    }

    return Vec3 { (lo[0] + hi[0]) * 0.5, (lo[1] + hi[1]) * 0.5, (lo[2] + hi[2]) * 0.5 };
}

// Eigenvectors of the symmetric @p a by cyclic Jacobi rotations, as the columns of @p vectors.
void
symmetricEigen(std::array<std::array<double, 3>, 3> a,
               Vec3* values,
               std::array<std::array<double, 3>, 3>* vectors)
{
    std::array<std::array<double, 3>, 3>& v = *vectors;
    v = { { { 1., 0., 0. }, { 0., 1., 0. }, { 0., 0., 1. } } };
    for (int sweep = 0; sweep < 50; ++sweep) {
        const double off = a[0][1] * a[0][1] + a[0][2] * a[0][2] + a[1][2] * a[1][2];
        if (!(off > 1e-30)) {
            break;
        }
        for (int p = 0; p < 2; ++p) {
            for (int q = p + 1; q < 3; ++q) {
                if (a[p][q] == 0.) {
                    continue;
                }
                const double theta = (a[q][q] - a[p][p]) / (2. * a[p][q]);
                const double t = ((theta >= 0.) ? 1. : -1.) / (std::abs(theta) + std::sqrt(theta * theta + 1.));
                const double cs = 1. / std::sqrt(t * t + 1.);
                const double sn = t * cs;
                for (int k = 0; k < 3; ++k) {
                    const double akp = a[k][p];
                    const double akq = a[k][q];
                    a[k][p] = cs * akp - sn * akq;
                    a[k][q] = sn * akp + cs * akq;
                }
                for (int k = 0; k < 3; ++k) {
                    const double apk = a[p][k];
                    const double aqk = a[q][k];
                    a[p][k] = cs * apk - sn * aqk;
                    a[q][k] = sn * apk + cs * aqk;
                }
                for (int k = 0; k < 3; ++k) {
                    const double vkp = v[k][p];
                    const double vkq = v[k][q];
                    v[k][p] = cs * vkp - sn * vkq;
                    v[k][q] = sn * vkp + cs * vkq;
                }
            }
        }
    }
    *values = Vec3 { a[0][0], a[1][1], a[2][2] };
}

// The principal axes of @p positions, longest spread first, and the centre of the box they span
// along them; false when the positions all coincide.
bool
orientedBox(const std::vector<Vec3>& positions,
            GeoEditFrame* frame)
{
    Vec3 mean { 0., 0., 0. };
    for (const Vec3& p : positions) {
        addScaled(&mean, p, 1. / double(positions.size()));
    }
    std::array<std::array<double, 3>, 3> covariance {};
    for (const Vec3& p : positions) {
        const Vec3 d = sub(p, mean);
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                covariance[r][c] += d[r] * d[c];
            }
        }
    }
    Vec3 values;
    std::array<std::array<double, 3>, 3> vectors;
    symmetricEigen(covariance, &values, &vectors);
    std::array<int, 3> order { 0, 1, 2 };
    std::sort(order.begin(), order.end(), [&values](int a, int b) { return values[a] > values[b]; });
    if (!(values[order[0]] > kDegenerateLength * kDegenerateLength)) {
        return false;
    }
    Vec3 x { vectors[0][order[0]], vectors[1][order[0]], vectors[2][order[0]] };
    Vec3 y { vectors[0][order[1]], vectors[1][order[1]], vectors[2][order[1]] };
    if (!normalize(&x) || !perpendicular(y, x, &y)) {
        return false;
    }
    frame->axes = { x, y, cross(x, y) };
    Vec3 lo { 0., 0., 0. };
    Vec3 hi { 0., 0., 0. };
    for (std::size_t i = 0; i < positions.size(); ++i) {
        const Vec3 d = sub(positions[i], mean);
        for (int k = 0; k < 3; ++k) {
            const double s = dot(d, frame->axes[k]);
            lo[k] = (i == 0) ? s : std::min(lo[k], s);
            hi[k] = (i == 0) ? s : std::max(hi[k], s);
        }
    }
    frame->origin = mean;
    for (int k = 0; k < 3; ++k) {
        addScaled(&frame->origin, frame->axes[k], (lo[k] + hi[k]) * 0.5);
    }

    return true;
} // orientedBox

// Of the world axes, the one furthest from the unit @p z; the first of those at the same angle.
Vec3
furthestWorldAxis(const Vec3& z)
{
    int axis = 0;
    for (int i = 1; i < 3; ++i) {
        if (std::abs(z[i]) < std::abs(z[axis])) {
            axis = i;
        }
    }
    Vec3 out { 0., 0., 0. };
    out[axis] = 1.;

    return out;
}

// Axes with the summed component normals as Z; false when they cancel out.
bool
normalAxes(const std::vector<const Component*>& components,
           GeoEditFrameMethodEnum method,
           GeoEditFrame* frame)
{
    Vec3 z { 0., 0., 0. };
    std::size_t count = 0;
    for (const Component* c : components) {
        Vec3 n = c->normal;
        if (normalize(&n)) {
            addScaled(&z, n, 1.);
            ++count;
        }
    }
    // Normals around a closed shape cancel up to rounding, which would give an arbitrary axis.
    if ((std::sqrt(dot(z, z)) < 1e-6 * double(count)) || !normalize(&z)) {
        return false;
    }
    Vec3 up { 0., 0., 0. };
    for (const Component* c : components) {
        addScaled(&up, c->up, 1.);
    }
    Vec3 x;
    Vec3 y;
    if (perpendicular(up, z, &y)) {
        x = cross(y, z);
    } else if (method == eGeoEditFrameMethodNormal) {
        if (!perpendicular(Vec3 { 0., 1., 0. }, z, &y) && !perpendicular(Vec3 { 0., 0., -1. }, z, &y)) {
            return false;
        }
        x = cross(y, z);
    } else {
        // Tangents are directions without a sense, so each is flipped to agree with the first.
        Vec3 sum { 0., 0., 0. };
        std::optional<Vec3> first;
        for (const Component* c : components) {
            Vec3 t;
            if (!perpendicular(c->tangent, z, &t)) {
                continue;
            }
            if (!first) {
                first = t;
            }
            addScaled(&sum, t, (dot(t, *first) < 0.) ? -1. : 1.);
        }
        if (!perpendicular(sum, z, &x) && !perpendicular(furthestWorldAxis(z), z, &x)) {
            return false;
        }
        y = cross(z, x);
    }
    frame->axes = { x, y, z };

    return true;
}

// The frame @p method gives @p members, which span @p positions; false when none can be found.
bool
frameOf(const std::vector<Vec3>& positions,
        const std::vector<const Component*>& members,
        GeoEditFrameMethodEnum method,
        GeoEditFrame* frame)
{
    frame->origin = boxCentre(positions);

    return (method == eGeoEditFrameMethodOrientedBoundingBox) ? orientedBox(positions, frame) : normalAxes(members, method, frame);
}

// The lead's first element's point, naming the connected piece the handle follows; -1 for none.
GeoOffset
leadAnchor(const GeoDetail& detail,
           const GeoComponentSelection* lead)
{
    if (!lead || (lead->type == eGeoComponentObjects)) {
        return -1;
    }
    GeoComponentSelection first;
    first.type = lead->type;
    if (!lead->edges.empty()) {
        first.edges.push_back(lead->edges.front());
    }
    if (!lead->elements.empty()) {
        first.elements.push_back(lead->elements.front());
    }
    const std::vector<Component> components = pickedComponents(detail, first, nullptr, nullptr);

    return components.empty() ? GeoOffset(-1) : components.front().anchor;
}
} // anonymous namespace

bool
GeoEditData::matches(const GeoDetail& detail) const
{
    return empty() || ((detail.pointCount() == pointCount) && (detail.primitiveCount() == primitiveCount));
}

std::string
GeoEditData::encode() const
{
    if (empty()) {
        return std::string();
    }
    std::string out = kFormatVersion;
    out += ';';
    appendNumber(&out, pointCount);
    out += ' ';
    appendNumber(&out, primitiveCount);
    for (const auto& [point, offset] : pointOffsets) {
        out += ";p ";
        appendNumber(&out, point);
        for (double v : offset) {
            out += ' ';
            appendNumber(&out, v);
        }
    }
    for (const auto& [primitive, m] : primitiveTransforms) {
        out += ";x ";
        appendNumber(&out, primitive);
        for (double v : m) {
            out += ' ';
            appendNumber(&out, v);
        }
    }

    return out;
}

bool
GeoEditData::decode(const std::string& text,
                    GeoEditData* data,
                    std::string* error)
{
    *data = GeoEditData();
    if (std::all_of(text.begin(), text.end(), [](char c) { return c == ' '; })) {
        return true;
    }
    auto fail = [&](const std::string& why) {
        if (error) {
            *error = why;
        }
        *data = GeoEditData();

        return false;
    };
    const std::vector<std::string_view> records = splitOn(text, ';');
    if ((records.size() < 2) || (words(records[0]).size() != 1) || (words(records[0])[0] != kFormatVersion)) {
        return fail("The edits are in an unknown format.");
    }
    const std::vector<std::string_view> counts = words(records[1]);
    if ((counts.size() != 2) || !parseNumber(counts[0], &data->pointCount) || !parseNumber(counts[1], &data->primitiveCount)
        || (data->pointCount < 0) || (data->primitiveCount < 0)) {
        return fail("The edits have malformed point and primitive counts.");
    }
    for (std::size_t r = 2; r < records.size(); ++r) {
        const std::vector<std::string_view> w = words(records[r]);
        GeoIndex number = -1;
        if ((w.size() < 2) || !parseNumber(w[1], &number) || (number < 0)) {
            return fail("An edit names no element.");
        }
        if ((w[0] == "p") && (w.size() == 5)) {
            std::array<double, 3> offset;
            for (int c = 0; c < 3; ++c) {
                if (!parseNumber(w[2 + c], &offset[c])) {
                    return fail("A point edit has a malformed offset.");
                }
            }
            data->pointOffsets[number] = offset;
        } else if ((w[0] == "x") && (w.size() == 18)) {
            GeoMatrix4 m;
            for (int c = 0; c < 16; ++c) {
                if (!parseNumber(w[2 + c], &m[c])) {
                    return fail("A primitive edit has a malformed transform.");
                }
            }
            data->primitiveTransforms[number] = m;
        } else {
            return fail("An edit is neither a point offset nor a primitive transform.");
        }
    }

    return true;
} // GeoEditData::decode

bool
GeoEdit::apply(GeoDetailBuilder& builder,
               const GeoEditData& data,
               std::string* warning)
{
    if (data.empty()) {
        return true;
    }
    const GeoDetail& detail = builder.detail();
    if (!data.matches(detail)) {
        if (warning) {
            *warning = tr("The edits were made on %1 points and %2 primitives, but the input has %3 points and %4 primitives: "
                          "they are not applied. Connect the input they were made on, or clear the edits.")
                           .arg(data.pointCount)
                           .arg(data.primitiveCount)
                           .arg(detail.pointCount())
                           .arg(detail.primitiveCount())
                           .toStdString();
        }

        return false;
    }

    std::vector<std::pair<GeoOffset, std::array<double, 3>>> positions;
    positions.reserve(data.pointOffsets.size());
    for (const auto& [point, offset] : data.pointOffsets) {
        const GeoOffset o = detail.pointMap().offsetFromIndex(point);
        if (o < 0) {
            continue;
        }
        const std::array<double, 3> p = detail.pointPosition(o);
        positions.emplace_back(o, std::array<double, 3> { p[0] + offset[0], p[1] + offset[1], p[2] + offset[2] });
    }
    std::vector<std::pair<GeoOffset, GeoMatrix4>> packed;
    for (const auto& [primitive, m] : data.primitiveTransforms) {
        const GeoOffset o = detail.primitiveMap().offsetFromIndex(primitive);
        if ((o >= 0) && geoPrimitiveIsPacked(detail.primitiveType(o))) {
            packed.emplace_back(o, geoMatrixMultiply(m, geoPackedTransform(detail, o)));
        }
    }

    GeoAttribClassEnum normalClass = eGeoAttribClassPoint;
    bool hasNormal = false;
    for (GeoAttribClassEnum cls : { eGeoAttribClassPoint, eGeoAttribClassVertex, eGeoAttribClassPrimitive }) {
        if (isUsableVector(detail.findAttribute(cls, kNormalName))) {
            normalClass = cls;
            hasNormal = true;
            break;
        }
    }

    for (const auto& [point, p] : positions) {
        builder.setPointPosition(point, p[0], p[1], p[2]);
    }
    for (const auto& [primitive, m] : packed) {
        geoSetPackedTransform(builder, primitive, m);
    }

    // Packed primitives contribute no normals, so only point edits can change them.
    if (hasNormal && !positions.empty()) {
        GeoNormalsParams normals;
        normals.target = (normalClass == eGeoAttribClassVertex) ? eGeoNormalsTargetVertices
            : (normalClass == eGeoAttribClassPrimitive)         ? eGeoNormalsTargetPrimitives
                                                                : eGeoNormalsTargetPoints;
        std::string ignored;
        GeoNormals::computeNormals(builder, normals, &ignored);
    }

    return true;
} // GeoEdit::apply

GeoEditTargets
GeoEdit::targets(const GeoDetail& detail,
                 const GeoComponentSelection& selection)
{
    GeoEditTargets out;
    const GeoIndex pointCount = detail.pointCount();
    switch (selection.type) {
    case eGeoComponentObjects:
        break;
    case eGeoComponentPoints:
        for (GeoIndex point : selection.elements) {
            if ((point >= 0) && (point < pointCount)) {
                out.points.push_back(point);
            }
        }
        break;
    case eGeoComponentEdges:
        for (const GeoEdge& edge : selection.edges) {
            for (GeoIndex point : { edge.p0, edge.p1 }) {
                if ((point >= 0) && (point < pointCount)) {
                    out.points.push_back(point);
                }
            }
        }
        break;
    case eGeoComponentPrimitives: {
        const GeoIndexMap& primitives = detail.primitiveMap();
        GeoElementMask unpacked(std::size_t(std::max<GeoOffset>(0, primitives.offsetSize())), 0);
        for (GeoIndex primitive : selection.elements) {
            const GeoOffset o = (primitive >= 0) ? primitives.offsetFromIndex(primitive) : GeoOffset(-1);
            if ((o < 0) || (std::size_t(o) >= unpacked.size())) {
                continue;
            }
            if (geoPrimitiveIsPacked(detail.primitiveType(o))) {
                out.packedPrimitives.push_back(primitive);
            } else {
                unpacked[std::size_t(o)] = 1;
            }
        }
        for (GeoOffset point : geoMaskedOffsets(geoPromotePrimitivesToPoints(detail, unpacked))) {
            out.points.push_back(detail.pointMap().indexFromOffset(point));
        }
        break;
    }
    }
    out.points = sortedUnique(std::move(out.points));
    out.packedPrimitives = sortedUnique(std::move(out.packedPrimitives));

    return out;
} // GeoEdit::targets

bool
GeoEdit::centre(const GeoDetail& detail,
                const GeoEditTargets& targets,
                std::array<double, 3>* centre)
{
    std::array<double, 3> sum = { 0., 0., 0. };
    std::size_t count = 0;
    for (GeoIndex point : targets.points) {
        const GeoOffset o = detail.pointMap().offsetFromIndex(point);
        if (o < 0) {
            continue;
        }
        const std::array<double, 3> p = detail.pointPosition(o);
        for (int c = 0; c < 3; ++c) {
            sum[c] += p[c];
        }
        ++count;
    }
    for (GeoIndex primitive : targets.packedPrimitives) {
        const GeoOffset o = detail.primitiveMap().offsetFromIndex(primitive);
        if ((o < 0) || !geoPrimitiveIsPacked(detail.primitiveType(o))) {
            continue;
        }
        const GeoBounds b = geoPackedWorldBounds(detail, o);
        for (int c = 0; c < 3; ++c) {
            sum[c] += (b.min[c] + b.max[c]) * 0.5;
        }
        ++count;
    }
    if (count == 0) {
        return false;
    }
    for (int c = 0; c < 3; ++c) {
        (*centre)[c] = sum[c] / double(count);
    }

    return true;
}

void
GeoEdit::translate(GeoEditData* data,
                   const GeoDetail& detail,
                   const GeoEditTargets& targets,
                   const std::array<double, 3>& delta)
{
    data->pointCount = detail.pointCount();
    data->primitiveCount = detail.primitiveCount();
    for (GeoIndex point : targets.points) {
        std::array<double, 3>& offset = data->pointOffsets.try_emplace(point, std::array<double, 3> { 0., 0., 0. }).first->second;
        addScaled(&offset, delta, 1.);
    }
    const GeoMatrix4 t = translation(delta);
    for (GeoIndex primitive : targets.packedPrimitives) {
        GeoMatrix4& m = data->primitiveTransforms.try_emplace(primitive, geoMatrixIdentity()).first->second;
        m = geoMatrixMultiply(t, m);
    }
}

GeoMatrix4
GeoEditFrame::matrix() const
{
    GeoMatrix4 m = geoMatrixIdentity();
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            m[r * 4 + c] = axes[c][r];
        }
        m[r * 4 + 3] = origin[r];
    }

    return m;
}

void
GeoEdit::transform(GeoEditData* data,
                   const GeoDetail& detail,
                   const GeoEditTargets& targets,
                   const GeoMatrix4& delta)
{
    data->pointCount = detail.pointCount();
    data->primitiveCount = detail.primitiveCount();
    for (std::size_t i = 0; i < targets.points.size(); ++i) {
        const GeoOffset o = detail.pointMap().offsetFromIndex(targets.points[i]);
        if (o < 0) {
            continue;
        }
        const double w = targets.weight(i);
        const Vec3 p = detail.pointPosition(o);
        const Vec3 moved = sub(geoTransformPoint(delta, p), p);
        std::array<double, 3>& offset = data->pointOffsets.try_emplace(targets.points[i], std::array<double, 3> { 0., 0., 0. }).first->second;
        addScaled(&offset, moved, w);
    }
    for (GeoIndex primitive : targets.packedPrimitives) {
        GeoMatrix4& m = data->primitiveTransforms.try_emplace(primitive, geoMatrixIdentity()).first->second;
        m = geoMatrixMultiply(delta, m);
    }
}

std::vector<GeoEditIsland>
GeoEdit::islands(const GeoDetail& detail,
                 const GeoComponentSelection& selection,
                 const GeoEditOptions& options,
                 const GeoComponentSelection* lead)
{
    const bool local = (options.space != eGeoEditSpaceGlobal);
    const bool byConnectivity = (options.space == eGeoEditSpaceLocalFrameByConnectivity);
    const bool needsNormals = local && (options.frameMethod != eGeoEditFrameMethodOrientedBoundingBox);
    std::optional<PointNormals> normals;
    std::optional<UpVectors> ups;
    if (needsNormals) {
        normals.emplace(detail);
        ups.emplace(detail);
    }
    const std::vector<Component> components = pickedComponents(detail, selection, normals ? &*normals : nullptr, (ups && ups->any()) ? &*ups : nullptr);

    GeoConnectivity connectivity;
    if (byConnectivity) {
        connectivity = geoPointConnectivity(detail);
    }
    auto pieceOf = [&connectivity, byConnectivity](GeoOffset point) {
        if (!byConnectivity || (point < 0) || (std::size_t(point) >= connectivity.labels.size())) {
            return std::int32_t(0);
        }

        return connectivity.labels[std::size_t(point)];
    };
    std::map<std::int32_t, std::vector<const Component*>> pieces;
    for (const Component& c : components) {
        pieces[pieceOf(c.anchor)].push_back(&c);
    }

    std::vector<GeoEditIsland> out;
    const std::int32_t leadPiece = pieceOf(leadAnchor(detail, lead));
    for (const auto& [piece, members] : pieces) {
        std::vector<GeoOffset> points;
        std::vector<GeoOffset> packed;
        for (const Component* c : members) {
            points.insert(points.end(), c->points.begin(), c->points.end());
            if (c->packed >= 0) {
                packed.push_back(c->packed);
            }
        }
        std::sort(points.begin(), points.end());
        points.erase(std::unique(points.begin(), points.end()), points.end());
        std::sort(packed.begin(), packed.end());
        packed.erase(std::unique(packed.begin(), packed.end()), packed.end());

        GeoEditIsland island;
        for (GeoOffset o : points) {
            island.targets.points.push_back(detail.pointMap().indexFromOffset(o));
        }
        for (GeoOffset o : packed) {
            island.targets.packedPrimitives.push_back(detail.primitiveMap().indexFromOffset(o));
        }
        island.targets.points = sortedUnique(std::move(island.targets.points));
        if (island.targets.empty()) {
            continue;
        }
        if (!local) {
            GeoEdit::centre(detail, island.targets, &island.frame.origin);
        } else {
            const std::vector<Vec3> positions = spannedPositions(detail, points, packed);
            if (!frameOf(positions, members, options.frameMethod, &island.frame)) {
                island.frame.origin = boxCentre(positions);
                island.frame.axes = GeoEditFrame().axes;
            }
        }
        if (piece == leadPiece) {
            out.insert(out.begin(), std::move(island));
        } else {
            out.push_back(std::move(island));
        }
    }

    if (!(options.softRadius > 0.) || out.empty()) {
        return out;
    }
    const GeoIndexMap& pointMap = detail.pointMap();
    std::vector<char> selected(detail.elementOffsetSize(eGeoAttribClassPoint), 0);
    for (const GeoEditIsland& island : out) {
        for (GeoIndex point : island.targets.points) {
            selected[std::size_t(pointMap.offsetFromIndex(point))] = 1;
        }
    }
    // A point within reach of several islands follows the one holding its nearest selected point.
    const double unreached = std::numeric_limits<double>::infinity();
    std::vector<double> reachDistance(selected.size(), unreached);
    std::vector<std::size_t> reachIsland(selected.size(), 0);
    const std::shared_ptr<const GeoPointTree> tree = detail.pointTree();
    std::vector<GeoIndex> found;
    for (std::size_t i = 0; i < out.size(); ++i) {
        for (GeoIndex point : out[i].targets.points) {
            const Vec3 p = detail.pointPosition(pointMap.offsetFromIndex(point));
            tree->within(p, options.softRadius, 0, found);
            for (GeoIndex near : found) {
                const GeoOffset o = pointMap.offsetFromIndex(near);
                if ((o < 0) || selected[std::size_t(o)]) {
                    continue;
                }
                const Vec3 d = sub(detail.pointPosition(o), p);
                const double distance = std::sqrt(dot(d, d));
                if (distance < reachDistance[std::size_t(o)]) {
                    reachDistance[std::size_t(o)] = distance;
                    reachIsland[std::size_t(o)] = i;
                }
            }
        }
    }
    for (GeoEditIsland& island : out) {
        island.targets.pointWeights.assign(island.targets.points.size(), 1.);
    }
    pointMap.forEachLive([&](GeoIndex point, GeoOffset o) {
        if (reachDistance[std::size_t(o)] == unreached) {
            return;
        }
        const double weight = falloffWeight(options.falloff, reachDistance[std::size_t(o)] / options.softRadius);
        // The tree's reach includes the radius itself, where the weight is 0.
        if (weight > 0.) {
            GeoEditTargets& targets = out[reachIsland[std::size_t(o)]].targets;
            targets.points.push_back(point);
            targets.pointWeights.push_back(weight);
        }
    });

    return out;
} // GeoEdit::islands

bool
GeoEdit::localFrame(const GeoDetail& detail,
                    const GeoComponentSelection& selection,
                    GeoEditFrameMethodEnum method,
                    GeoEditFrame* frame)
{
    *frame = GeoEditFrame();
    std::optional<PointNormals> normals;
    std::optional<UpVectors> ups;
    if (method != eGeoEditFrameMethodOrientedBoundingBox) {
        normals.emplace(detail);
        ups.emplace(detail);
    }
    const std::vector<Component> components = pickedComponents(detail, selection, normals ? &*normals : nullptr, (ups && ups->any()) ? &*ups : nullptr);
    std::vector<const Component*> members;
    std::vector<GeoOffset> points;
    std::vector<GeoOffset> packed;
    for (const Component& c : components) {
        members.push_back(&c);
        points.insert(points.end(), c.points.begin(), c.points.end());
        if (c.packed >= 0) {
            packed.push_back(c.packed);
        }
    }
    std::sort(points.begin(), points.end());
    points.erase(std::unique(points.begin(), points.end()), points.end());
    const std::vector<Vec3> positions = spannedPositions(detail, points, packed);
    if (positions.empty() || !frameOf(positions, members, method, frame)) {
        *frame = GeoEditFrame();

        return false;
    }

    return true;
}

void
GeoEdit::transformIslands(GeoEditData* data,
                          const GeoDetail& detail,
                          const std::vector<GeoEditIsland>& islands,
                          const GeoEditFrame& handleFrame,
                          const GeoMatrix4& worldDelta)
{
    const GeoMatrix4 handle = handleFrame.matrix();
    const std::optional<GeoMatrix4> handleInverse = geoMatrixInverse(handle);
    if (!handleInverse) {
        return;
    }
    const GeoMatrix4 change = geoMatrixMultiply(*handleInverse, geoMatrixMultiply(worldDelta, handle));
    for (const GeoEditIsland& island : islands) {
        if (island.frame == handleFrame) {
            transform(data, detail, island.targets, worldDelta);
            continue;
        }
        const GeoMatrix4 frame = island.frame.matrix();
        const std::optional<GeoMatrix4> frameInverse = geoMatrixInverse(frame);
        if (frameInverse) {
            transform(data, detail, island.targets, geoMatrixMultiply(frame, geoMatrixMultiply(change, *frameInverse)));
        }
    }
}

std::vector<std::array<double, 3>>
GeoEdit::peakNormals(const GeoDetail& detail,
                     const GeoEditTargets& targets)
{
    const PointNormals normals(detail);
    std::vector<std::array<double, 3>> out;
    out.reserve(targets.points.size());
    for (GeoIndex point : targets.points) {
        const bool known = (point >= 0) && (point < detail.pointCount());
        out.push_back(known ? normals.at(detail.pointMap().offsetFromIndex(point)) : Vec3 { 0., 0., 0. });
    }

    return out;
}

void
GeoEdit::peak(GeoEditData* data,
              const GeoDetail& detail,
              const GeoEditTargets& targets,
              const std::vector<std::array<double, 3>>& normals,
              double amount)
{
    data->pointCount = detail.pointCount();
    data->primitiveCount = detail.primitiveCount();
    for (std::size_t i = 0; (i < targets.points.size()) && (i < normals.size()); ++i) {
        const Vec3& n = normals[i];
        if (dot(n, n) == 0.) {
            continue;
        }
        std::array<double, 3>& offset = data->pointOffsets.try_emplace(targets.points[i], std::array<double, 3> { 0., 0., 0. }).first->second;
        addScaled(&offset, n, targets.weight(i) * amount);
    }
}

double
GeoEdit::falloffWeight(GeoEditFalloffEnum falloff,
                       double t)
{
    t = std::clamp(t, 0., 1.);
    switch (falloff) {
    case eGeoEditFalloffLinear:
        return 1. - t;
    case eGeoEditFalloffQuadratic:
        return 1. - t * t;
    case eGeoEditFalloffCubic:
        return 1. - t * t * (3. - 2. * t);
    case eGeoEditFalloffMetaball: {
        const double u = 1. - t * t;

        return u * u * u;
    }
    }

    return 1. - t;
}

GeoEdit::GeoEdit(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoEdit::~GeoEdit()
{
}

const NodeSpec*
GeoEdit::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

KnobStringPtr
GeoEdit::getEditsKnob() const
{
    return _edits.lock();
}

GeoEditOptions
GeoEdit::getOptions() const
{
    GeoEditOptions options;
    if (const KnobChoicePtr k = _transformSpace.lock()) {
        options.space = GeoEditSpaceEnum(std::clamp(k->getValue(), int(eGeoEditSpaceGlobal), int(eGeoEditSpaceLocalFrameByConnectivity)));
    }
    if (const KnobChoicePtr k = _localFrameMethod.lock()) {
        options.frameMethod = GeoEditFrameMethodEnum(std::clamp(k->getValue(), int(eGeoEditFrameMethodComponent), int(eGeoEditFrameMethodOrientedBoundingBox)));
    }
    if (const KnobDoublePtr k = _softRadius.lock()) {
        options.softRadius = std::max(0., k->getValue());
    }
    if (const KnobChoicePtr k = _falloff.lock()) {
        options.falloff = GeoEditFalloffEnum(std::clamp(k->getValue(), int(eGeoEditFalloffLinear), int(eGeoEditFalloffMetaball)));
    }

    return options;
}

std::vector<KnobIPtr>
GeoEdit::getOptionKnobs() const
{
    std::vector<KnobIPtr> out;
    for (const KnobIPtr& k : { KnobIPtr(_transformSpace.lock()), KnobIPtr(_localFrameMethod.lock()), KnobIPtr(_softRadius.lock()), KnobIPtr(_falloff.lock()) }) {
        if (k) {
            out.push_back(k);
        }
    }

    return out;
}

void
GeoEdit::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    // Written by drags in the 3D view, which keep it consistent with the input; typing into it
    // could only break that.
    KnobStringPtr edits = createKnob<KnobString>(tr("Edits").toStdString());
    edits->setName(kGeoEditParamEdits);
    edits->setHintToolTip(tr("The point offsets and packed primitive transforms dragged in the 3D view, with the input's "
                             "point and primitive counts they were made on.")
                              .toStdString());
    edits->setAnimationEnabled(false);
    edits->setSecret(true);
    page->addKnob(edits);
    _edits = edits;

    KnobButtonPtr clear = createKnob<KnobButton>(tr("Clear Edits").toStdString());
    clear->setName(kGeoEditParamClearEdits);
    clear->setHintToolTip(tr("Removes every edit, so the input passes through unchanged.").toStdString());
    page->addKnob(clear);
    _clearEdits = clear;

    // The options only shape the next drag in the 3D view, so changing one renders nothing.
    KnobChoicePtr space = createKnob<KnobChoice>(tr("Transform Space").toStdString());
    space->setName(kGeoEditParamTransformSpace);
    space->setHintToolTip(tr("The frame the handles move the picked elements in.\n"
                             "Global: the world axes, at the centre of the picked elements.\n"
                             "Local Frame: one frame for all the picked elements, from Local Frame Method.\n"
                             "Local Frame by Connectivity: one frame per connected piece the picked elements are on, "
                             "each piece taking the same change in its own frame. The handles follow the piece picked last.\n"
                             "The 3D view's Space menu shows and sets this choice while this node is edited there: "
                             "World is Global and Local is Local Frame. Local Frame by Connectivity shows as Local, and "
                             "choosing Local keeps it.")
                              .toStdString());
    {
        std::vector<ChoiceOption> choices;
        choices.push_back(ChoiceOption("global", tr("Global").toStdString(), ""));
        choices.push_back(ChoiceOption("localFrame", tr("Local Frame").toStdString(), ""));
        choices.push_back(ChoiceOption("localFrameByConnectivity", tr("Local Frame by Connectivity").toStdString(), ""));
        space->populateChoices(choices);
    }
    space->setDefaultValue(int(eGeoEditSpaceGlobal));
    space->setAnimationEnabled(false);
    space->setEvaluateOnChange(false);
    space->setInViewerContextLabel(tr("Transform Space"));
    page->addKnob(space);
    addKnobToViewerUI(space);
    _transformSpace = space;

    KnobChoicePtr method = createKnob<KnobChoice>(tr("Local Frame Method").toStdString());
    method->setName(kGeoEditParamLocalFrameMethod);
    method->setHintToolTip(tr("How a local frame is oriented. Its origin is the centre of the box around the elements.\n"
                              "Component: Z along the elements' mean normal, X along their mean edge direction, or for points "
                              "the world axis furthest from Z.\n"
                              "Normal: Z along the elements' mean normal, Y turned towards the world up axis.\n"
                              "With an up attribute on points or primitives, Component and Normal turn Y towards the elements' mean up.\n"
                              "Oriented Bounding Box: the axes of the tightest box around the elements, longest first, "
                              "centred on that box.\n"
                              "A frame that cannot be found, such as for a single point without a normal, uses the world axes.")
                               .toStdString());
    {
        std::vector<ChoiceOption> choices;
        choices.push_back(ChoiceOption("component", tr("Component").toStdString(), ""));
        choices.push_back(ChoiceOption("normal", tr("Normal").toStdString(), ""));
        choices.push_back(ChoiceOption("orientedBoundingBox", tr("Oriented Bounding Box").toStdString(), ""));
        method->populateChoices(choices);
    }
    method->setDefaultValue(int(eGeoEditFrameMethodComponent));
    method->setAnimationEnabled(false);
    method->setEvaluateOnChange(false);
    method->setInViewerContextLabel(tr("Local Frame Method"));
    page->addKnob(method);
    addKnobToViewerUI(method);
    _localFrameMethod = method;

    KnobDoublePtr radius = createKnob<KnobDouble>(tr("Soft Radius").toStdString());
    radius->setName(kGeoEditParamSoftRadius);
    radius->setHintToolTip(tr("Points within this distance of a picked point also move, by less the farther they are, "
                              "following Falloff. Distance is measured straight through space. 0 moves only the picked elements.")
                               .toStdString());
    radius->setDefaultValue(0.);
    radius->setMinimum(0.);
    radius->setDisplayMinimum(0.);
    radius->setDisplayMaximum(10.);
    radius->setAnimationEnabled(false);
    radius->setEvaluateOnChange(false);
    radius->setInViewerContextLabel(tr("Soft Radius"));
    page->addKnob(radius);
    addKnobToViewerUI(radius);
    _softRadius = radius;

    KnobChoicePtr falloff = createKnob<KnobChoice>(tr("Falloff").toStdString());
    falloff->setName(kGeoEditParamFalloff);
    falloff->setHintToolTip(tr("How much of a move a point within Soft Radius takes, from all of it at a picked point to "
                               "none at the radius.\n"
                               "Linear: falls evenly with distance.\n"
                               "Quadratic: falls slowly, so distant points move more than with Cubic.\n"
                               "Cubic: eases in and out, so distant points move less than with Quadratic.\n"
                               "Metaball: a smooth bump, falling quickest of all.")
                                .toStdString());
    {
        std::vector<ChoiceOption> choices;
        choices.push_back(ChoiceOption("linear", tr("Linear").toStdString(), ""));
        choices.push_back(ChoiceOption("quadratic", tr("Quadratic").toStdString(), ""));
        choices.push_back(ChoiceOption("cubic", tr("Cubic").toStdString(), ""));
        choices.push_back(ChoiceOption("metaball", tr("Metaball").toStdString(), ""));
        falloff->populateChoices(choices);
    }
    falloff->setDefaultValue(int(eGeoEditFalloffLinear));
    falloff->setAnimationEnabled(false);
    falloff->setEvaluateOnChange(false);
    falloff->setInViewerContextLabel(tr("Falloff"));
    page->addKnob(falloff);
    addKnobToViewerUI(falloff);
    _falloff = falloff;
}

bool
GeoEdit::knobChanged(KnobI* k,
                     ValueChangedReasonEnum /*reason*/,
                     ViewSpec /*view*/,
                     double /*time*/,
                     bool /*originatedFromMainThread*/)
{
    const KnobButtonPtr button = _clearEdits.lock();
    const KnobStringPtr edits = _edits.lock();
    if (!button || !edits || (k != button.get())) {
        return false;
    }
    if (!edits->getValue().empty()) {
        setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
        edits->setValueFromPlugin(std::string(), ViewSpec::all(), 0);
        setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);
    }

    return true;
}

StatusEnum
GeoEdit::renderGeometry(const GeoRenderActionArgs& args,
                        GeoDetailConstPtr* outputDetail,
                        std::string* errorMessage)
{
    const KnobStringPtr knob = _edits.lock();
    GeoEditData data;
    std::string decodeError;
    if (knob && !GeoEditData::decode(knob->getValueAtTime(args.time, 0, args.view), &data, &decodeError)) {
        if (errorMessage) {
            *errorMessage = decodeError;
        }
        clearPersistentMessage(false);

        return eStatusFailed;
    }
    std::string warning;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&data, &warning](GeoDetailBuilder& detail, std::string* error) {
        try {
            apply(detail, data, &warning);

            return eStatusOK;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
    if (status == eStatusOK) {
        if (warning.empty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, warning);
        }
    }

    return status;
}

NATRON_NAMESPACE_EXIT
