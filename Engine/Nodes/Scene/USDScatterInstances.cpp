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

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include "USDScatterInstances.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <QCoreApplication>
#include <QRegularExpression>
#include <QString>

#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/quath.h>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/FrustumCullTest.h"
#include "Engine/Geo/GeoImageSampler.h"
#include "Engine/Geo/GeoSampler.h"
#include "Engine/GeoDetail.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/Nodes/Geometry/GeoAttribFromMap.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoScatter.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Scene/GeoCameraProjection.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SceneRayCaster.h"
#include "Engine/ParallelRenderArgs.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef PXR_NS::GfVec3d Vec3;

const U64 kMeshFilterKey = 0x534354524d455348ULL;
const U64 kInstancerFilterKey = 0x5343545250494e53ULL;
const U64 kObjectsFilterKey = 0x534354524f424a53ULL;
const U64 kPrototypeFilterKey = 0x5343545250524f54ULL;

const char* const kCameraUVAttribute = "scatterCameraUV";

// Each random draw of an instance has its own channel, so changing one control never reshuffles
// the draws of another.
enum RandomChannelEnum : U64 {
    eRandomKeep = 1,
    eRandomGroup,
    eRandomPrototype,
    eRandomBlend,
    eRandomTilt,
    eRandomTurn,
    eRandomSpin,
    eRandomScale,
    eRandomPeak,
    eRandomAmbientOcclusion,
    eRandomPrimvar = 0x1000,
};

U64
mixBits(U64 x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;

    return x ^ (x >> 31);
}

// A uniform draw in [0, 1) that depends only on the instance id, the seed and the channel.
double
random01(std::int64_t id,
         int seed,
         U64 channel)
{
    const U64 h = mixBits(mixBits(mixBits((U64)id) ^ (U64)(std::uint32_t)seed) ^ channel);

    return (double)(h >> 11) * (1. / 9007199254740992.);
}

// Which map a Texture Map value names: "Input N" in any case and spacing names input N, anything
// else the file at exactly that path.
std::string
mapKey(const std::string& value)
{
    const QString text = QString::fromStdString(value).trimmed();
    static const QRegularExpression inputPattern(QString::fromUtf8("^input\\s*(\\d+)$"), QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = inputPattern.match(text);
    if (match.hasMatch()) {
        return "input:" + std::to_string(match.captured(1).toInt());
    }

    return "file:" + text.toStdString();
}

double
clamp01(double v)
{
    return std::min(1., std::max(0., v));
}

Vec3
axisVector(int axis)
{
    Vec3 v(0., 0., 0.);
    v[axis % 3] = 1.;

    return v;
}

void
orthonormalBasis(const Vec3& n,
                 Vec3* t1,
                 Vec3* t2)
{
    const Vec3 helper = (std::fabs(n[0]) < 0.9) ? Vec3(1., 0., 0.) : Vec3(0., 1., 0.);
    *t1 = PXR_NS::GfCross(n, helper).GetNormalized();
    *t2 = PXR_NS::GfCross(n, *t1);
}

// Where a scattered point lies on the source meshes: the primitive and the prim uvw that
// scatterGeometry() outputs, or a face centre.
struct SurfacePoint {
    GeoOffset primitive = GeoIndexMap::kInvalidOffset;
    std::array<double, 3> uvw { 0., 0., 0. };
    bool centroid = false;
};

struct CornerWeights {
    std::vector<GeoOffset> vertices;
    std::vector<double> weights;
};

bool
cornerWeights(const GeoDetail& detail,
              const SurfacePoint& s,
              CornerWeights* out)
{
    out->vertices.clear();
    out->weights.clear();
    if ((s.primitive < 0) || (s.primitive >= detail.primitiveMap().offsetSize()) || !detail.primitiveMap().isLive(s.primitive)
        || (detail.primitiveType(s.primitive) != eGeoPrimitivePolygon)) {
        return false;
    }
    const GeoVertexRange range = detail.primitiveVertices(s.primitive);
    const std::size_t n = (std::size_t)range.count;
    if (n < 3) {
        return false;
    }
    const double u = s.uvw[0];
    const double v = s.uvw[1];
    if (s.centroid) {
        for (std::size_t c = 0; c < n; ++c) {
            out->vertices.push_back(range.start + (GeoOffset)c);
            out->weights.push_back(1. / (double)n);
        }

        return true;
    }
    if (n == 3) {
        out->vertices = { range.start, range.start + 1, range.start + 2 };
        out->weights = { 1. - u - v, u, v };

        return true;
    }
    if (n == 4) {
        out->vertices = { range.start, range.start + 1, range.start + 2, range.start + 3 };
        out->weights = { (1. - u) * (1. - v), u * (1. - v), u * v, (1. - u) * v };

        return true;
    }
    std::vector<GeoSampleVec3> corners(n);
    for (std::size_t c = 0; c < n; ++c) {
        corners[c] = detail.pointPosition(detail.vertexPoint(range.start + (GeoOffset)c));
    }
    const std::vector<std::array<std::size_t, 3>> triangles = geoPolygonTriangles(std::span<const GeoSampleVec3>(corners.data(), corners.size()));
    const long t = std::lround(s.uvw[2]);
    if ((t < 0) || ((std::size_t)t >= triangles.size())) {
        return false;
    }
    const std::array<std::size_t, 3>& tri = triangles[(std::size_t)t];
    out->vertices = { range.start + (GeoOffset)tri[0], range.start + (GeoOffset)tri[1], range.start + (GeoOffset)tri[2] };
    out->weights = { 1. - u - v, u, v };

    return true;
}

Vec3
evaluatePosition(const GeoDetail& detail,
                 const CornerWeights& w)
{
    Vec3 p(0., 0., 0.);
    for (std::size_t i = 0; i < w.vertices.size(); ++i) {
        const std::array<double, 3> q = detail.pointPosition(detail.vertexPoint(w.vertices[i]));
        p += Vec3(q[0], q[1], q[2]) * w.weights[i];
    }

    return p;
}

// The first numeric attribute named name, looked up as the vertex, point, primitive and detail
// attribute in turn, at the surface point, with up to components values.
bool
evaluateAttribute(const GeoDetail& detail,
                  const std::string& name,
                  const SurfacePoint& s,
                  const CornerWeights& w,
                  int components,
                  std::vector<double>* out)
{
    if (name.empty()) {
        return false;
    }
    out->assign((std::size_t)components, 0.);
    const GeoAttribClassEnum classes[] = { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive, eGeoAttribClassDetail };
    for (GeoAttribClassEnum cls : classes) {
        const GeoAttribute* attribute = detail.findAttribute(cls, name);
        if (!attribute || !geoIsNumeric(*attribute)) {
            continue;
        }
        const int size = attribute->tupleSize();
        std::vector<double> value((std::size_t)size, 0.);
        const int used = std::min(size, components);
        const auto accumulate = [&](GeoOffset offset,
                                    double weight) {
            geoReadNumeric(*attribute, (std::size_t)offset, std::span<double>(value.data(), value.size()));
            for (int c = 0; c < used; ++c) {
                (*out)[(std::size_t)c] += weight * value[(std::size_t)c];
            }
        };
        if (cls == eGeoAttribClassVertex) {
            for (std::size_t i = 0; i < w.vertices.size(); ++i) {
                accumulate(w.vertices[i], w.weights[i]);
            }
        } else if (cls == eGeoAttribClassPoint) {
            for (std::size_t i = 0; i < w.vertices.size(); ++i) {
                accumulate(detail.vertexPoint(w.vertices[i]), w.weights[i]);
            }
        } else if (cls == eGeoAttribClassPrimitive) {
            accumulate(s.primitive, 1.);
        } else {
            accumulate(0, 1.);
        }

        return true;
    }

    return false;
}

Vec3
evaluateNormal(const GeoDetail& detail,
               const SurfacePoint& s,
               const CornerWeights& w)
{
    std::vector<double> n;
    if (evaluateAttribute(detail, "N", s, w, 3, &n)) {
        const Vec3 v(n[0], n[1], n[2]);
        if (v.GetLength() > 1e-12) {
            return v.GetNormalized();
        }
    }
    // A mesh without normals is faceted: the Newell normal of the face.
    const GeoVertexRange range = detail.primitiveVertices(s.primitive);
    Vec3 sum(0., 0., 0.);
    for (GeoOffset c = 0; c < range.count; ++c) {
        const std::array<double, 3> a = detail.pointPosition(detail.vertexPoint(range.start + c));
        const std::array<double, 3> b = detail.pointPosition(detail.vertexPoint(range.start + (c + 1) % range.count));
        sum[0] += (a[1] - b[1]) * (a[2] + b[2]);
        sum[1] += (a[2] - b[2]) * (a[0] + b[0]);
        sum[2] += (a[0] - b[0]) * (a[1] + b[1]);
    }

    return (sum.GetLength() > 1e-12) ? sum.GetNormalized() : Vec3(0., 1., 0.);
}

// The matched meshes read into one world-space detail, and which primitives each one gave.
struct MeshSet {
    GeoDetail detail;
    std::vector<PXR_NS::SdfPath> prims;
    std::vector<GeoOffset> primitiveEnd;
    std::vector<PXR_NS::GfMatrix4d> world;

    std::size_t sourceOf(GeoOffset primitive) const
    {
        const auto it = std::upper_bound(primitiveEnd.begin(), primitiveEnd.end(), primitive);

        return std::min((std::size_t)(it - primitiveEnd.begin()), prims.empty() ? 0 : prims.size() - 1);
    }
};

GeoUsdReadOptions
meshReadOptions()
{
    GeoUsdReadOptions options;
    options.translateStToUv = false;

    return options;
}

bool
readMeshes(const PXR_NS::UsdStageRefPtr& stage,
           const std::vector<PXR_NS::SdfPath>& paths,
           PXR_NS::UsdTimeCode time,
           MeshSet* out,
           std::vector<std::string>* warnings,
           std::string* errorMessage,
           const std::function<bool()>& aborted)
{
    GeoUsdReadOptions options = meshReadOptions();
    std::vector<PXR_NS::UsdPrim> prims;
    std::vector<std::map<std::string, GeoUsdReadClass>> perPrimClasses;
    for (const PXR_NS::SdfPath& path : paths) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim || !prim.IsA<PXR_NS::UsdGeomMesh>()) {
            continue;
        }
        prims.push_back(prim);
        if (std::optional<std::map<std::string, GeoUsdReadClass>> classes = geoUsdReadClasses(prim, time, options)) {
            perPrimClasses.push_back(std::move(*classes));
        }
    }
    const std::map<std::string, GeoAttribClassEnum> attributeClasses = geoUsdCombineReadClasses(perPrimClasses, options);
    options.attributeClasses = &attributeClasses;
    PXR_NS::UsdGeomXformCache xforms(time);
    GeoDetailBuilder builder;
    const GeoVDBAbortFunc readAborted = [&aborted]() { return aborted && aborted(); };
    for (const PXR_NS::UsdPrim& prim : prims) {
        if (aborted && aborted()) {
            *errorMessage = "aborted";

            return false;
        }
        const PXR_NS::GfMatrix4d world = xforms.GetLocalToWorldTransform(prim);
        std::string readError;
        if (!geoUsdReadPrim(prim, time, &world, options, builder, warnings, &readError, readAborted)) {
            if (aborted && aborted()) {
                *errorMessage = "aborted";

                return false;
            }
            warnings->push_back(prim.GetPath().GetString() + ": " + readError);
            continue;
        }
        out->prims.push_back(prim.GetPath());
        out->primitiveEnd.push_back(builder.detail().primitiveMap().offsetSize());
        out->world.push_back(world);
    }
    out->detail = builder.finish();

    return true;
}

// Whether the world transforms of prims, or with deforming any of their attributes, might change
// over time.
bool
mightVary(const PXR_NS::UsdStageRefPtr& stage,
          const std::vector<PXR_NS::SdfPath>& prims,
          PXR_NS::UsdTimeCode time,
          bool deforming)
{
    PXR_NS::UsdGeomXformCache xforms(time);
    for (const PXR_NS::SdfPath& path : prims) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        for (PXR_NS::UsdPrim p = prim; p && !p.IsPseudoRoot(); p = p.GetParent()) {
            if (xforms.TransformMightBeTimeVarying(p)) {
                return true;
            }
        }
        if (deforming && prim) {
            for (const PXR_NS::UsdAttribute& attribute : prim.GetAttributes()) {
                if (attribute.ValueMightBeTimeVarying()) {
                    return true;
                }
            }
        }
    }

    return false;
}

bool
sameTopology(const MeshSet& a,
             const MeshSet& b)
{
    return (a.prims == b.prims) && (a.primitiveEnd == b.primitiveEnd) && (a.detail.pointCount() == b.detail.pointCount())
        && (a.detail.vertexCount() == b.detail.vertexCount());
}

// 4x4 row-vector product of a point, with the divide by w.
std::array<double, 3>
transformPoint(const std::array<double, 16>& m,
               const std::array<double, 3>& p)
{
    std::array<double, 4> r { 0., 0., 0., 0. };
    for (int c = 0; c < 4; ++c) {
        r[(std::size_t)c] = p[0] * m[(std::size_t)c] + p[1] * m[(std::size_t)(4 + c)] + p[2] * m[(std::size_t)(8 + c)] + m[(std::size_t)(12 + c)];
    }
    const double w = (std::fabs(r[3]) > 1e-300) ? r[3] : 1e-300;

    return { r[0] / w, r[1] / w, r[2] / w };
}

PXR_NS::GfMatrix4d
toGf(const std::array<double, 16>& m)
{
    return PXR_NS::GfMatrix4d(m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15]);
}

// Nearby points by a uniform grid of the given cell size.
class PointGrid {
public:
    PointGrid(const std::vector<Vec3>& points,
              double cell)
        : _points(points)
        , _cell(std::max(cell, 1e-9))
    {
        for (std::size_t i = 0; i < _points.size(); ++i) {
            _cells[key(cellOf(_points[i]))].push_back(i);
        }
    }

    template <typename F>
    void forEachNear(const Vec3& p,
                     F&& f) const
    {
        const std::array<long long, 3> c = cellOf(p);
        for (long long dx = -1; dx <= 1; ++dx) {
            for (long long dy = -1; dy <= 1; ++dy) {
                for (long long dz = -1; dz <= 1; ++dz) {
                    const auto it = _cells.find(key({ c[0] + dx, c[1] + dy, c[2] + dz }));
                    if (it == _cells.end()) {
                        continue;
                    }
                    for (std::size_t i : it->second) {
                        f(i);
                    }
                }
            }
        }
    }

private:
    std::array<long long, 3> cellOf(const Vec3& p) const
    {
        return { (long long)std::floor(p[0] / _cell), (long long)std::floor(p[1] / _cell), (long long)std::floor(p[2] / _cell) };
    }

    static U64 key(const std::array<long long, 3>& c)
    {
        return mixBits((U64)c[0] ^ mixBits((U64)c[1] ^ mixBits((U64)c[2])));
    }

    const std::vector<Vec3>& _points;
    double _cell;
    std::unordered_map<U64, std::vector<std::size_t>> _cells;
};

// The mask value of a distance: 0 within inner, rising to 1 over falloff beyond it.
double
distanceMask(double distance,
             double inner,
             double falloff)
{
    if (distance <= inner) {
        return 0.;
    }
    if (falloff <= 0.) {
        return 1.;
    }

    return clamp01((distance - inner) / falloff);
}

double
boxDistance(const PXR_NS::GfRange3d& box,
            const Vec3& p)
{
    double sq = 0.;
    for (int a = 0; a < 3; ++a) {
        const double d = std::max(box.GetMin()[a] - p[a], std::max(0., p[a] - box.GetMax()[a]));
        sq += d * d;
    }

    return std::sqrt(sq);
}

struct TransformControls {
    int upAxis = 1;
    double surfaceBlend = 0.;
    double surfaceBlendVariation = 0.;
    double spreadAngle = 0.;
    double spin = 0.;
    double spinVariation = 0.;
    double spinIncrements = 0.;
    bool scaleFromScatter = false;
    double scale = 1.;
    double scaleVariation = 0.;
    double peakOffset = 0.;
    double peakVariation = 0.;
};

// What is drawn or looked up once per instance and kept at every frame.
struct InstanceDraw {
    double blend = 0.5;
    double tilt = 0.;
    double turn = 0.;
    double spin = 0.5;
    double scale = 0.5;
    double peak = 0.5;
    double spinMap = 1.;
    double scaleMap = 1.;
    double peakMap = 1.;
    double pscale = 1.;
};

void
placeInstance(const Vec3& position,
              const Vec3& normal,
              const std::optional<Vec3>& direction,
              const TransformControls& k,
              const InstanceDraw& d,
              PXR_NS::GfVec3f* outPosition,
              PXR_NS::GfQuath* outOrientation,
              PXR_NS::GfVec3f* outScale)
{
    const Vec3 up = axisVector(k.upAxis);
    const Vec3 n = (normal.GetLength() > 1e-12) ? normal.GetNormalized() : up;
    const double blend = clamp01(k.surfaceBlend + k.surfaceBlendVariation * (2. * d.blend - 1.));
    Vec3 u = up * (1. - blend) + n * blend;
    u = (u.GetLength() > 1e-9) ? u.GetNormalized() : n;
    if (k.spreadAngle > 0.) {
        const double cosSpread = std::cos(std::min(180., k.spreadAngle) * M_PI / 180.);
        const double cosTilt = 1. - d.tilt * (1. - cosSpread);
        const double sinTilt = std::sqrt(std::max(0., 1. - cosTilt * cosTilt));
        const double phi = 2. * M_PI * d.turn;
        Vec3 t1, t2;
        orthonormalBasis(u, &t1, &t2);
        u = (u * cosTilt + (t1 * std::cos(phi) + t2 * std::sin(phi)) * sinTilt).GetNormalized();
    }

    Vec3 f = direction ? *direction : axisVector(k.upAxis + 1);
    f -= u * PXR_NS::GfDot(f, u);
    if (f.GetLength() < 1e-6) {
        f = axisVector(k.upAxis + 2);
        f -= u * PXR_NS::GfDot(f, u);
    }
    if (f.GetLength() < 1e-6) {
        Vec3 t2;
        orthonormalBasis(u, &f, &t2);
    }
    f.Normalize();
    double spin = (k.spin + k.spinVariation * (2. * d.spin - 1.)) * d.spinMap;
    if (k.spinIncrements > 0.) {
        spin = std::round(spin / k.spinIncrements) * k.spinIncrements;
    }
    const double radians = spin * M_PI / 180.;
    f = f * std::cos(radians) + PXR_NS::GfCross(u, f) * std::sin(radians);
    f.Normalize();
    const Vec3 third = PXR_NS::GfCross(u, f);

    // Row-vector rotation taking the prototype's up axis to u and its facing axis to f.
    PXR_NS::GfMatrix4d rotation(1.);
    rotation.SetRow(k.upAxis, PXR_NS::GfVec4d(u[0], u[1], u[2], 0.));
    rotation.SetRow((k.upAxis + 1) % 3, PXR_NS::GfVec4d(f[0], f[1], f[2], 0.));
    rotation.SetRow((k.upAxis + 2) % 3, PXR_NS::GfVec4d(third[0], third[1], third[2], 0.));
    *outOrientation = PXR_NS::GfQuath(rotation.ExtractRotationQuat().GetNormalized());

    double s = k.scale * (1. + k.scaleVariation * (2. * d.scale - 1.)) * d.scaleMap;
    if (k.scaleFromScatter) {
        s *= d.pscale;
    }
    s = std::max(0., s);
    *outScale = PXR_NS::GfVec3f((float)s, (float)s, (float)s);
    const double peak = (k.peakOffset + k.peakVariation * (2. * d.peak - 1.)) * d.peakMap;
    const Vec3 p = position + u * peak;
    *outPosition = PXR_NS::GfVec3f((float)p[0], (float)p[1], (float)p[2]);
}

struct RandomPrimvarValues {
    PXR_NS::TfToken name;
    int type = 0;
    PXR_NS::VtFloatArray floats;
    PXR_NS::VtIntArray ints;
    PXR_NS::VtVec3fArray vectors;
};

// Everything the node's layer authors.
struct ScatterResult {
    PXR_NS::SdfPath primPath;
    PXR_NS::SdfPath instancerPath;
    PXR_NS::SdfPathVector prototypes;
    PXR_NS::VtIntArray protoIndices;
    PXR_NS::VtInt64Array ids;
    PXR_NS::VtIntArray idPrimvar;
    PXR_NS::VtIntArray protoGroups;
    std::vector<double> frames;
    std::vector<PXR_NS::VtVec3fArray> positions;
    std::vector<PXR_NS::VtQuathArray> orientations;
    std::vector<PXR_NS::VtVec3fArray> scales;
    // Empty, or one extent per sample.
    std::vector<PXR_NS::VtVec3fArray> extents;
    std::vector<RandomPrimvarValues> randomPrimvars;
    bool bindMaterial = false;
    std::string materialPath;
    PXR_NS::TfToken purpose;
    PXR_NS::TfToken strength;
};

template <typename ARRAY>
void
appendArray(ContentHasher* facts,
            const ARRAY& values)
{
    facts->appendU64(values.size());
    if (!values.empty()) {
        facts->appendBytes(values.cdata(), values.size() * sizeof(typename ARRAY::value_type));
    }
}

void
appendResultFacts(const ScatterResult& r,
                  ContentHasher* facts)
{
    facts->appendString(r.primPath.GetString());
    facts->appendU64(r.prototypes.size());
    for (const PXR_NS::SdfPath& p : r.prototypes) {
        facts->appendString(p.GetString());
    }
    appendArray(facts, r.protoIndices);
    appendArray(facts, r.ids);
    appendArray(facts, r.protoGroups);
    facts->appendU64(r.frames.size());
    for (double frame : r.frames) {
        facts->appendDouble(frame);
    }
    for (std::size_t s = 0; s < r.positions.size(); ++s) {
        appendArray(facts, r.positions[s]);
        appendArray(facts, r.orientations[s]);
        appendArray(facts, r.scales[s]);
    }
    facts->appendU64(r.extents.size());
    for (const PXR_NS::VtVec3fArray& extent : r.extents) {
        appendArray(facts, extent);
    }
    facts->appendU64(r.randomPrimvars.size());
    for (const RandomPrimvarValues& v : r.randomPrimvars) {
        facts->appendString(v.name.GetString());
        facts->appendU64((U64)v.type);
        appendArray(facts, v.floats);
        appendArray(facts, v.ints);
        appendArray(facts, v.vectors);
    }
    facts->appendBool(r.bindMaterial);
    facts->appendString(r.materialPath);
    facts->appendString(r.purpose.GetString());
    facts->appendString(r.strength.GetString());
}

// Leaves out the samples that equal the samples on both sides, which interpolation gives back
// anyway, and every sample but the first when none changes, which is then the default.
void
dropHeldSamples(ScatterResult* r)
{
    const std::size_t n = r->frames.size();
    if ((n < 2) || (r->positions.size() != n) || (r->orientations.size() != n) || (r->scales.size() != n)) {
        return;
    }
    const auto same = [r](std::size_t a,
                          std::size_t b) {
        return (r->positions[a] == r->positions[b]) && (r->orientations[a] == r->orientations[b]) && (r->scales[a] == r->scales[b]);
    };
    bool constant = true;
    for (std::size_t s = 1; s < n && constant; ++s) {
        constant = same(s, s - 1);
    }
    std::vector<std::size_t> keep;
    if (constant) {
        r->frames.clear();
        keep.push_back(0);
    } else {
        for (std::size_t s = 0; s < n; ++s) {
            if ((s == 0) || (s == n - 1) || !same(s, s - 1) || !same(s, s + 1)) {
                keep.push_back(s);
            }
        }
        std::vector<double> frames;
        for (std::size_t s : keep) {
            frames.push_back(r->frames[s]);
        }
        r->frames = std::move(frames);
    }
    std::vector<PXR_NS::VtVec3fArray> positions, scales;
    std::vector<PXR_NS::VtQuathArray> orientations;
    for (std::size_t s : keep) {
        positions.push_back(r->positions[s]);
        orientations.push_back(r->orientations[s]);
        scales.push_back(r->scales[s]);
    }
    r->positions = std::move(positions);
    r->orientations = std::move(orientations);
    r->scales = std::move(scales);
}

// The bound of the instances in the instancer's space, from each prototype's bound under its own
// transform at time, as USD composes them. False when no instance has a bound.
bool
instancesExtent(const PXR_NS::UsdStageRefPtr& stage,
                const PXR_NS::SdfPathVector& prototypes,
                PXR_NS::UsdTimeCode time,
                const PXR_NS::VtIntArray& protoIndices,
                const PXR_NS::VtVec3fArray& positions,
                const PXR_NS::VtQuathArray& orientations,
                const PXR_NS::VtVec3fArray& scales,
                const std::function<bool()>& aborted,
                PXR_NS::VtVec3fArray* extent)
{
    PXR_NS::UsdGeomBBoxCache boxes(time, { PXR_NS::UsdGeomTokens->default_, PXR_NS::UsdGeomTokens->proxy, PXR_NS::UsdGeomTokens->render });
    PXR_NS::UsdGeomXformCache xforms(time);
    std::vector<PXR_NS::GfRange3d> bounds(prototypes.size());
    for (std::size_t k = 0; k < prototypes.size(); ++k) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(prototypes[k]);
        if (!prim) {
            continue;
        }
        PXR_NS::GfBBox3d box = boxes.ComputeUntransformedBound(prim);
        bool resets = false;
        box.Transform(xforms.GetLocalTransformation(prim, &resets));
        bounds[k] = box.ComputeAlignedRange();
    }
    const std::size_t count = std::min({ protoIndices.size(), positions.size(), orientations.size(), scales.size() });
    PXR_NS::GfRange3d total;
    for (std::size_t i = 0; i < count; ++i) {
        if (((i & 65535) == 0) && aborted && aborted()) {
            return false;
        }
        const int index = protoIndices[i];
        if ((index < 0) || ((std::size_t)index >= bounds.size()) || bounds[(std::size_t)index].IsEmpty()) {
            continue;
        }
        const PXR_NS::GfRange3d& b = bounds[(std::size_t)index];
        const Vec3 centre = b.GetMidpoint();
        const Vec3 half = b.GetSize() * 0.5;
        PXR_NS::GfMatrix4d rotation(1.);
        // A half quaternion is off unit length by up to ~1e-3, and SetRotate assumes a unit one.
        rotation.SetRotate(PXR_NS::GfQuatd(orientations[i]).GetNormalized());
        Vec3 c(positions[i]);
        Vec3 h(0., 0., 0.);
        for (int a = 0; a < 3; ++a) {
            for (int j = 0; j < 3; ++j) {
                const double l = (double)scales[i][a] * rotation[a][j];
                c[j] += centre[a] * l;
                h[j] += half[a] * std::fabs(l);
            }
        }
        total.UnionWith(PXR_NS::GfRange3d(c - h, c + h));
    }
    if (total.IsEmpty()) {
        return false;
    }
    *extent = PXR_NS::VtVec3fArray { PXR_NS::GfVec3f(total.GetMin()), PXR_NS::GfVec3f(total.GetMax()) };

    return true;
}

template <typename VALUE>
bool
authorSamples(const PXR_NS::UsdAttribute& attribute,
              const std::vector<VALUE>& samples,
              const std::vector<double>& frames,
              const SceneLayerEdit& edit)
{
    if (!attribute || samples.empty()) {
        return false;
    }
    if (frames.empty()) {
        return attribute.Set(samples.front());
    }
    for (std::size_t s = 0; s < frames.size(); ++s) {
        if (!attribute.Set(samples[std::min(s, samples.size() - 1)], SceneNodeAuthoring::frameToTimeCode(edit, frames[s]))) {
            return false;
        }
    }

    return true;
}

bool
authorResult(const ScatterResult& r,
             const SceneLayerEdit& edit,
             std::string* error)
{
    PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
    if (!stage) {
        if (error->empty()) {
            *error = "USD could not open the node's layer.";
        }

        return false;
    }
    if (!PXR_NS::UsdGeomXform::Define(stage, r.primPath)) {
        *error = "USD could not define the Xform " + r.primPath.GetString() + ".";

        return false;
    }
    const PXR_NS::UsdGeomPointInstancer instancer = PXR_NS::UsdGeomPointInstancer::Define(stage, r.instancerPath);
    if (!instancer) {
        *error = "USD could not define the point instancer " + r.instancerPath.GetString() + ".";

        return false;
    }
    bool ok = instancer.CreatePrototypesRel().SetTargets(r.prototypes);
    ok = ok && instancer.CreateProtoIndicesAttr().Set(r.protoIndices);
    ok = ok && instancer.CreateIdsAttr().Set(r.ids);
    ok = ok && authorSamples(instancer.CreatePositionsAttr(), r.positions, r.frames, edit);
    ok = ok && authorSamples(instancer.CreateOrientationsAttr(), r.orientations, r.frames, edit);
    ok = ok && authorSamples(instancer.CreateScalesAttr(), r.scales, r.frames, edit);
    if (ok && !r.extents.empty()) {
        ok = authorSamples(instancer.CreateExtentAttr(), r.extents, r.frames, edit);
    }
    const PXR_NS::UsdGeomPrimvarsAPI primvars(instancer.GetPrim());
    const auto intPrimvar = [&](const char* name,
                                const PXR_NS::VtIntArray& values) {
        const PXR_NS::UsdGeomPrimvar primvar = primvars.CreatePrimvar(PXR_NS::TfToken(name), PXR_NS::SdfValueTypeNames->IntArray, PXR_NS::UsdGeomTokens->vertex);

        return primvar && primvar.Set(values);
    };
    ok = ok && intPrimvar("id", r.idPrimvar);
    ok = ok && intPrimvar("protoid", r.protoIndices);
    ok = ok && intPrimvar("protogroup", r.protoGroups);
    for (const RandomPrimvarValues& v : r.randomPrimvars) {
        if (!ok) {
            break;
        }
        PXR_NS::SdfValueTypeName type = PXR_NS::SdfValueTypeNames->FloatArray;
        if (v.type == (int)eUSDScatterInstancesRandomPrimvarInt) {
            type = PXR_NS::SdfValueTypeNames->IntArray;
        } else if (v.type == (int)eUSDScatterInstancesRandomPrimvarColor) {
            type = PXR_NS::SdfValueTypeNames->Color3fArray;
        } else if (v.type == (int)eUSDScatterInstancesRandomPrimvarVector) {
            type = PXR_NS::SdfValueTypeNames->Vector3fArray;
        }
        const PXR_NS::UsdGeomPrimvar primvar = primvars.CreatePrimvar(v.name, type, PXR_NS::UsdGeomTokens->vertex);
        if (!primvar) {
            *error = "USD could not author the primvar " + v.name.GetString() + ".";

            return false;
        }
        if (v.type == (int)eUSDScatterInstancesRandomPrimvarFloat) {
            ok = primvar.Set(v.floats);
        } else if (v.type == (int)eUSDScatterInstancesRandomPrimvarInt) {
            ok = primvar.Set(v.ints);
        } else {
            ok = primvar.Set(v.vectors);
        }
    }
    if (!ok) {
        *error = "USD could not author the point instancer " + r.instancerPath.GetString() + ".";

        return false;
    }
    if (r.bindMaterial && !SceneNodeAuthoring::authorMaterialBinding(instancer.GetPrim(), r.materialPath, error, r.purpose, r.strength)) {
        return false;
    }

    return true;
} // authorResult
} // anonymous namespace

PrimPatternCache*
USDScatterInstances::protoGroupMatches(int block)
{
    std::lock_guard<std::mutex> lock(_protoGroupMatchesMutex);
    while ((int)_protoGroupMatches.size() < block) {
        _protoGroupMatches.emplace_back();
    }

    return &_protoGroupMatches[(std::size_t)(block - 1)];
}

bool
USDScatterInstances::fetchMap(const std::string& value,
                              const std::string& knobLabel,
                              double time,
                              ViewIdx view,
                              GeoImageSampler* map,
                              std::string* errorMessage) const
{
    const QString text = QString::fromStdString(value).trimmed();
    if (text.isEmpty()) {
        *errorMessage = tr("%1 is empty: give it an image file or \"Input 2\", \"Input 3\" or \"Input 4\".").arg(QString::fromStdString(knobLabel)).toStdString();

        return false;
    }
    static const QRegularExpression inputPattern(QString::fromUtf8("^input\\s*(\\d+)$"), QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch match = inputPattern.match(text);
    if (match.hasMatch()) {
        const int inputNb = match.captured(1).toInt();
        if ((inputNb < kUSDScatterInstancesInputDensityMap) || (inputNb > kUSDScatterInstancesInputPeakMap)) {
            *errorMessage = tr("%1 names input %2, but only inputs 2 (Density Map), 3 (Scale Map) and 4 (Peak Map) hold images.")
                                .arg(QString::fromStdString(knobLabel))
                                .arg(inputNb)
                                .toStdString();

            return false;
        }
        const QString inputLabel = QString::fromUtf8(kInputs[inputNb].label);
        const EffectInstancePtr input = getInput(inputNb);
        const NodePtr node = resolveDisabledNode(input ? input->getNode() : NodePtr(), time);
        if (!node) {
            *errorMessage = tr("%1 reads input %2 (%3), which is not connected.").arg(QString::fromStdString(knobLabel)).arg(inputNb).arg(inputLabel).toStdString();

            return false;
        }
        const ParallelRenderArgsPtr frameArgs = getFrameArgs();
        const AbortableRenderInfoPtr abortInfo = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
        const std::string abortMessage = "USDScatterInstances: aborted.";
        if (abortInfo && abortInfo->isAborted()) {
            *errorMessage = abortMessage;

            return false;
        }
        GeoImageReducer reducer;
        reducer.channels = 1;
        reducer.reduce = [](const float* rgba,
                            std::size_t count,
                            float* out) {
            for (std::size_t i = 0; i < count; ++i) {
                const float* px = rgba + 4 * i;
                out[i] = 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
            }
        };
        // A render resets the render state of the thread it runs on, and this one is in the
        // middle of the scene render.
        const bool fetched = geoRunOnOwnThread([&](std::string* failure) {
            return geoRenderImage(node, time, view, ImageLayerDesc::getRGBAComponents(), "scatter by", map, failure, abortInfo, &reducer);
        },
                                               errorMessage);
        if (!fetched && abortInfo && abortInfo->isAborted()) {
            *errorMessage = abortMessage;
        }

        return fetched;
    }

    GeoAttribFromMapTexture texture;
    std::string readError;
    if (!geoAttribFromMapReadFile(text.toStdString(), std::string(), &texture, &readError)) {
        *errorMessage = tr("%1 could not read %2: %3").arg(QString::fromStdString(knobLabel)).arg(text).arg(QString::fromStdString(readError)).toStdString();

        return false;
    }
    const GeoImageSampler& image = texture.image;
    *map = GeoImageSampler();
    map->width = image.width;
    map->height = image.height;
    map->channels = 1;
    map->originX = image.originX;
    map->originY = image.originY;
    map->pixelAspect = image.pixelAspect;
    map->values.resize((std::size_t)image.width * (std::size_t)image.height);
    const auto channel = [&](int x,
                             int y,
                             int role) {
        const int c = texture.channelOf[(std::size_t)role];

        return ((c >= 0) && (c < image.channels)) ? image.at(x, y, c) : 0.f;
    };
    const bool grey = (texture.channelOf[1] < 0) && (texture.channelOf[2] < 0);
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            const float lum = grey ? channel(x, y, 0) : (0.2126f * channel(x, y, 0) + 0.7152f * channel(x, y, 1) + 0.0722f * channel(x, y, 2));
            map->values[(std::size_t)y * (std::size_t)image.width + (std::size_t)x] = lum;
        }
    }

    return true;
} // USDScatterInstances::fetchMap

StatusEnum
USDScatterInstances::renderScene(const SceneRenderActionArgs& args,
                                 ScenePayload* outputScene,
                                 std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(kUSDScatterInstancesInputScene);
    const std::function<bool()> isAborted = [this]() { return aborted(); };
    const auto fail = [this, errorMessage]() {
        if (!aborted()) {
            setPersistentMessage(eMessageTypeError, *errorMessage);
        }

        return eStatusFailed;
    };
    QStringList warnings;

    PXR_NS::SdfPath primPath;
    if (!SceneNodeAuthoring::getPrimPath(_primPath.lock(), &primPath, errorMessage)) {
        return fail();
    }
    const PXR_NS::SdfPath instancerPath = primPath.AppendChild(PXR_NS::TfToken("pointinstancer"));
    const std::string prototypesRoot = getPrototypesRoot();
    if (!PXR_NS::SdfPath::IsValidPathString(prototypesRoot) || !PXR_NS::SdfPath(prototypesRoot).IsAbsolutePath()) {
        *errorMessage = tr("Prototypes Root %1 is not an absolute prim path.").arg(QString::fromStdString(prototypesRoot)).toStdString();

        return fail();
    }

    const std::string meshPattern = _primPattern.getExpression();
    const bool pointsMask = boolValue(kUSDScatterInstancesParamEnablePointsMask);
    const bool objectsMask = boolValue(kUSDScatterInstancesParamEnableObjectsMask);
    const std::string pointsPattern = _pointsMaskPrims.getExpression();
    const std::string objectsPattern = _objectsMaskPrims.getExpression();
    if (!PrimSelector::validate(meshPattern, errorMessage) || (pointsMask && !PrimSelector::validate(pointsPattern, errorMessage))
        || (objectsMask && !PrimSelector::validate(objectsPattern, errorMessage))) {
        return fail();
    }

    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return eStatusFailed;
    }
    const double fps = layerKey.framesPerSecond;
    SceneLayerEdit range;
    range.firstFrame = layerKey.firstFrame;
    range.lastFrame = layerKey.lastFrame;
    std::vector<double> sampleFrames = SceneNodeAuthoring::getSampleFrames(range);
    const double frame0 = sampleFrames.empty() ? args.time : sampleFrames.front();
    const int animation = intValue(kUSDScatterInstancesParamAnimation);
    if (animation == (int)eUSDScatterInstancesAnimationNone) {
        sampleFrames.clear();
    }

    ScenePayload base = upstream;
    U64 graftFacts = 0;
    bool grafted = false;
    const ScenePayload prototypesInput = args.getInputScene(kUSDScatterInstancesInputPrototypes);
    if (boolValue(kUSDScatterInstancesParamAddPrototypesFromSecondInput) && !prototypesInput.isEmpty()) {
        SceneMaterialGraft graft;
        if (!SceneNodeAuthoring::graftMaterialInput(prototypesInput, args.getInputContext(kUSDScatterInstancesInputPrototypes), prototypesRoot,
                                                    getScriptName_mt_safe(), getNode(), &_graftMemo, &graft, errorMessage)) {
            return fail();
        }
        for (const SceneLayerEntry& entry : SceneOps::getLayers(graft.payload)) {
            base = SceneOps::appendEntry(base, entry);
        }
        graftFacts = graft.factsDigest;
        grafted = true;
        if (!graft.unmappedLinks.empty()) {
            QString warning = tr("These relationship targets and connections of the prototypes lie under no root prim of the "
                                 "Prototypes input, so the grafted properties are authored without them:");
            for (const SceneUnmappedLink& link : graft.unmappedLinks) {
                warning += QLatin1Char('\n') + tr("%1 -> %2").arg(QString::fromStdString(link.propertyPath)).arg(QString::fromStdString(link.targetPath));
            }
            warnings.push_back(warning);
        }
    }

    // The camera, read before any stage is borrowed here: cameraMatrices() borrows its own.
    const bool cameraMask = boolValue(kUSDScatterInstancesParamEnableCameraMask);
    const bool cameraProjection = (intValue(kUSDScatterInstancesParamTexCoordSource) == (int)eUSDScatterInstancesTexCoordCameraProjection);
    std::array<double, 16> cameraToWorld {};
    std::array<double, 16> cameraToFrame {};
    if (cameraMask || cameraProjection) {
        if (!boolValue(kUSDScatterInstancesParamEnableCamera)) {
            *errorMessage = (cameraMask ? tr("The camera mask needs Enable Camera on.") : tr("Camera Projection texture coordinates need Enable Camera on.")).toStdString();

            return fail();
        }
        const std::string cameraPath = stringValue(kUSDScatterInstancesParamCameraPath);
        if (args.context.reach) {
            args.context.reach->add(std::vector<std::string>(1, cameraPath.empty() ? std::string("/") : cameraPath));
        }
        std::string usedPath;
        if (!GeoCameraProjection::cameraMatrices(upstream, cameraPath, frame0, fps, getFormatAspect(), 0, &cameraToWorld, &cameraToFrame,
                                                 &usedPath, errorMessage, args.context.loadSet, isAborted)) {
            return fail();
        }
    }

    // Rendering a map while holding a lease could need the same stage again.
    const int pointCountMethod = intValue(kUSDScatterInstancesParamPointCountMethod);
    const int protoGroupMethod = intValue(kUSDScatterInstancesParamProtoGroupMethod);
    std::map<std::string, std::shared_ptr<GeoImageSampler>> fetched;
    const auto useMap = [&](bool enabled,
                            const char* knobName,
                            std::shared_ptr<GeoImageSampler>* out) {
        out->reset();
        if (!enabled) {
            return true;
        }
        const KnobIPtr knob = knobNamed(knobName);
        const std::string value = stringValue(knobName);
        const std::string key = mapKey(value);
        const auto it = fetched.find(key);
        if (it != fetched.end()) {
            *out = it->second;

            return true;
        }
        std::shared_ptr<GeoImageSampler> map = std::make_shared<GeoImageSampler>();
        if (!fetchMap(value, knob ? knob->getLabel() : std::string(knobName), frame0, args.view, map.get(), errorMessage)) {
            return false;
        }
        fetched[key] = map;
        *out = map;

        return true;
    };
    std::shared_ptr<GeoImageSampler> countMap, facesMap, spinMap, scaleMap, peakMap, groupMap;
    if (!useMap((pointCountMethod == (int)eUSDScatterInstancesPointCountNumber) && boolValue(kUSDScatterInstancesParamEnableScatterCountMap),
                kUSDScatterInstancesParamScatterCountMap, &countMap)
        || ((pointCountMethod == (int)eUSDScatterInstancesPointCountDensity) && boolValue(kUSDScatterInstancesParamEnableScatterDensityMap)
            && !useMap(true, kUSDScatterInstancesParamScatterDensityMap, &countMap))
        || !useMap((pointCountMethod == (int)eUSDScatterInstancesPointCountFaceCentroids) && boolValue(kUSDScatterInstancesParamEnableScatterFacesMap),
                   kUSDScatterInstancesParamScatterFacesMap, &facesMap)
        || !useMap(boolValue(kUSDScatterInstancesParamEnableSpinMap), kUSDScatterInstancesParamSpinMap, &spinMap)
        || !useMap(boolValue(kUSDScatterInstancesParamEnableScaleMap), kUSDScatterInstancesParamScaleMap, &scaleMap)
        || !useMap(boolValue(kUSDScatterInstancesParamEnablePeakMap), kUSDScatterInstancesParamPeakMap, &peakMap)
        || !useMap(protoGroupMethod == (int)eUSDScatterInstancesProtoGroupTextureMaps, kUSDScatterInstancesParamProtoGroupMap, &groupMap)) {
        return fail();
    }
    const bool needUV = countMap || facesMap || spinMap || scaleMap || peakMap || groupMap
        || ((pointCountMethod == (int)eUSDScatterInstancesPointCountDensity) && boolValue(kUSDScatterInstancesParamScatterInTextureSpace));

    const auto match = [&](PrimPatternCache* cache,
                           const std::string& pattern,
                           U64 filterKey,
                           const SceneNodeAuthoring::PatternFilter& filter,
                           std::vector<PXR_NS::SdfPath>* paths,
                           const QString& what) {
        paths->clear();
        if (upstream.isEmpty() || PrimSelector::isBlank(pattern)) {
            return true;
        }
        SceneQueryPool::Lease lease;
        SceneNodeAuthoring::PatternMatches found;
        if (!SceneNodeAuthoring::matchPattern(cache, upstream, pattern, args.context, filterKey, filter, &lease, &found, errorMessage)) {
            return false;
        }
        if (found.paths.empty()) {
            warnings.push_back(QString::fromStdString(SceneNodeAuthoring::describeNoMatch(pattern, found, what.toStdString())));
        }
        *paths = found.paths;

        return true;
    };
    std::vector<PXR_NS::SdfPath> meshPaths, pointsPaths, objectsPaths;
    if (!match(&_meshMatches, meshPattern, kMeshFilterKey, [](const PXR_NS::UsdPrim& prim) { return prim.IsA<PXR_NS::UsdGeomMesh>(); }, &meshPaths, tr("the point instancer is empty")) || (pointsMask && !match(&_pointsMatches, pointsPattern, kInstancerFilterKey, [](const PXR_NS::UsdPrim& prim) { return prim.IsA<PXR_NS::UsdGeomPointInstancer>(); }, &pointsPaths, tr("the points mask removes nothing"))) || (objectsMask && !match(&_objectsMatches, objectsPattern, kObjectsFilterKey, [](const PXR_NS::UsdPrim& prim) { return prim.IsA<PXR_NS::UsdGeomMesh>(); }, &objectsPaths, tr("the objects mask removes nothing")))) {
        return fail();
    }
    if (PrimSelector::isBlank(meshPattern)) {
        warnings.push_back(tr("Prim Pattern is empty, so the point instancer is empty."));
    }

    ScatterResult result;
    result.primPath = primPath;
    result.instancerPath = instancerPath;
    result.frames = sampleFrames;

    struct Group {
        std::vector<int> prototypes;
        double weight = 1.;
    };
    std::vector<Group> groups;
    std::map<PXR_NS::SdfPath, int> prototypeIndex;
    const auto addPrototype = [&](const PXR_NS::SdfPath& path) {
        const auto it = prototypeIndex.find(path);
        if (it != prototypeIndex.end()) {
            return it->second;
        }
        const int index = (int)result.prototypes.size();
        result.prototypes.push_back(path);
        prototypeIndex[path] = index;

        return index;
    };
    const std::string everyPrototype = (prototypesRoot == "/") ? std::string("/*") : (prototypesRoot + "/*");
    SceneQueryPool::Lease lease;
    for (int block = 1; block <= _protoGroups.getBlockCount(); ++block) {
        Group group;
        const KnobStringPtr patternKnob = _protoGroups.getKnob<KnobString>(block, kUSDScatterInstancesProtoGroupEntryPrimPattern);
        const KnobDoublePtr weightKnob = _protoGroups.getKnob<KnobDouble>(block, kUSDScatterInstancesProtoGroupEntryWeight);
        std::string pattern = patternKnob ? QString::fromStdString(patternKnob->getValue()).trimmed().toStdString() : std::string();
        if (pattern.empty()) {
            pattern = everyPrototype;
        }
        group.weight = weightKnob ? std::max(0., weightKnob->getValueAtTime(frame0)) : 1.;
        SceneNodeAuthoring::PatternMatches found;
        if (!SceneNodeAuthoring::matchPattern(protoGroupMatches(block), base, pattern, args.context, kPrototypeFilterKey,
                                              SceneNodeAuthoring::PatternFilter(), &lease, &found, errorMessage)) {
            return fail();
        }
        for (const PXR_NS::SdfPath& path : found.paths) {
            if ((path == primPath) || (path == instancerPath) || primPath.HasPrefix(path)) {
                continue;
            }
            group.prototypes.push_back(addPrototype(path));
        }
        groups.push_back(group);
    }

    if (!lease.isValid()) {
        lease = SceneQueryPool::instance().borrow(base, args.context.loadSet, errorMessage, isAborted);
    }
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        if (lease.wasAborted()) {
            return eStatusFailed;
        }
        if (errorMessage->empty()) {
            *errorMessage = tr("USD could not compose the input scene.").toStdString();
        }

        return fail();
    }
    const PXR_NS::UsdTimeCode time0(SceneOps::frameToTimeCode(base, frame0, fps));

    std::vector<std::string> readWarnings;
    MeshSet reference;
    if (!readMeshes(stage, meshPaths, time0, &reference, &readWarnings, errorMessage, isAborted)) {
        return fail();
    }
    const GeoDetail& detail0 = reference.detail;
    if (!sampleFrames.empty() && !mightVary(stage, reference.prims, time0, animation == (int)eUSDScatterInstancesAnimationDeforming)) {
        sampleFrames.clear();
        result.frames.clear();
    }
    const GeoUsdReadOptions readOptions = meshReadOptions();
    const auto primvarName = [&](const char* knobName) {
        const std::string name = stringValue(knobName);

        return name.empty() ? std::string() : geoUsdPrimvarAttributeName(name, readOptions);
    };
    std::string uvName = cameraProjection ? std::string(kCameraUVAttribute) : primvarName(kUSDScatterInstancesParamTexCoordPrimvar);

    // Deforming meshes are scattered at rest so the points keep their place on the surface as it
    // deforms.
    const std::string restName = primvarName(kUSDScatterInstancesParamRestPrimvar);
    const GeoAttribute* rest = ((animation == (int)eUSDScatterInstancesAnimationDeforming) && !restName.empty())
        ? detail0.findAttribute(eGeoAttribClassPoint, restName)
        : nullptr;
    const bool useRest = rest && geoIsNumeric(*rest) && (rest->tupleSize() >= 3);
    GeoDetail scatterSource = detail0;
    if (useRest || cameraProjection) {
        GeoDetailBuilder builder(detail0);
        GeoAttribute* uv = nullptr;
        if (cameraProjection) {
            GeoAttributeDesc desc;
            desc.name = kCameraUVAttribute;
            desc.storage = eGeoStorageFloat32;
            desc.tupleSize = 2;
            desc.typeInfo = eGeoTypeInfoTextureCoord;
            uv = &builder.addAttribute(eGeoAttribClassPoint, desc);
        }
        std::array<double, 16> worldToCamera {};
        if (cameraProjection) {
            const PXR_NS::GfMatrix4d inverse = toGf(cameraToWorld).GetInverse();
            for (int i = 0; i < 16; ++i) {
                worldToCamera[(std::size_t)i] = inverse.data()[i];
            }
        }
        const GeoOffset pointEnd = detail0.pointMap().offsetSize();
        std::vector<double> value(3, 0.);
        for (GeoOffset point = 0; point < pointEnd; ++point) {
            if (!detail0.pointMap().isLive(point)) {
                continue;
            }
            if (uv) {
                const std::array<double, 3> frame = transformPoint(cameraToFrame, transformPoint(worldToCamera, detail0.pointPosition(point)));
                const float st[2] = { (float)frame[0], (float)frame[1] };
                uv->setTuple<float>((std::size_t)point, std::span<const float>(st, 2));
            }
            if (useRest) {
                value.assign((std::size_t)rest->tupleSize(), 0.);
                geoReadNumeric(*rest, (std::size_t)point, std::span<double>(value.data(), value.size()));
                builder.setPointPosition(point, value[0], value[1], value[2]);
            }
        }
        scatterSource = builder.finish();
    }
    if (needUV && !uvName.empty() && !scatterSource.findAttribute(eGeoAttribClassVertex, uvName) && !scatterSource.findAttribute(eGeoAttribClassPoint, uvName)
        && (scatterSource.primitiveCount() > 0)) {
        *errorMessage = tr("The texture maps need the meshes' TexCoord Primvar %1, which they do not have.")
                            .arg(QString::fromStdString(stringValue(kUSDScatterInstancesParamTexCoordPrimvar)))
                            .toStdString();

        return fail();
    }

    // The corner weights are taken on scatterSource, the geometry the uvw refers to: an n-gon's
    // triangulation depends on its corner positions, and the rest and deformed corners can
    // triangulate differently. The topology is shared, so the same weights hold on every frame.
    struct Sample {
        SurfacePoint surface;
        CornerWeights weights;
        std::int64_t id = 0;
        double pscale = 1.;
    };
    std::vector<Sample> samples;
    const int scatterSeed = intValue(kUSDScatterInstancesParamScatterSeed);
    const int maxPointLimit = intValue(kUSDScatterInstancesParamMaxPointLimit);
    std::vector<double> value;
    const auto sampleMap = [&](const std::shared_ptr<GeoImageSampler>& map,
                               const GeoDetail& on,
                               const SurfacePoint& s,
                               const CornerWeights& w,
                               double fallback) {
        if (!map || !map->valid() || !evaluateAttribute(on, uvName, s, w, 2, &value)) {
            return fallback;
        }

        return map->sample(value[0], value[1]);
    };
    if (scatterSource.primitiveCount() > 0) {
        if (pointCountMethod == (int)eUSDScatterInstancesPointCountFaceCentroids) {
            const std::string facesPrimvar = boolValue(kUSDScatterInstancesParamEnableScatterFacesPrimvar) ? primvarName(kUSDScatterInstancesParamScatterFacesPrimvar) : std::string();
            for (GeoIndex i = 0; i < scatterSource.primitiveCount(); ++i) {
                if (((i & 4095) == 0) && aborted()) {
                    return eStatusFailed;
                }
                if ((maxPointLimit >= 0) && ((int)samples.size() >= maxPointLimit)) {
                    warnings.push_back(tr("Max Point Limit cut the number of instances to %1.").arg(maxPointLimit));
                    break;
                }
                Sample sample;
                sample.surface.primitive = scatterSource.primitiveMap().offsetFromIndex(i);
                sample.surface.centroid = true;
                sample.id = (std::int64_t)i;
                if (!cornerWeights(scatterSource, sample.surface, &sample.weights)) {
                    continue;
                }
                if (facesMap && (sampleMap(facesMap, scatterSource, sample.surface, sample.weights, 1.) < 0.5)) {
                    continue;
                }
                if (!facesPrimvar.empty() && evaluateAttribute(scatterSource, facesPrimvar, sample.surface, sample.weights, 1, &value) && (value[0] < 0.5)) {
                    continue;
                }
                samples.push_back(sample);
            }
        } else {
            GeoScatterParams params;
            const bool density = (pointCountMethod == (int)eUSDScatterInstancesPointCountDensity);
            params.generate = (density && boolValue(kUSDScatterInstancesParamScatterInTextureSpace)) ? eGeoScatterGenerateInTextureSpace : eGeoScatterGenerateByDensity;
            params.forceTotalCount = !density;
            params.totalCount = std::max(0, intValue(kUSDScatterInstancesParamScatterCount));
            params.densityScale = std::max(0., doubleValue(kUSDScatterInstancesParamScatterDensity, frame0));
            const char* primvarToggle = density ? kUSDScatterInstancesParamEnableScatterDensityPrimvar : kUSDScatterInstancesParamEnableScatterCountPrimvar;
            const char* primvarKnob = density ? kUSDScatterInstancesParamScatterDensityPrimvar : kUSDScatterInstancesParamScatterCountPrimvar;
            params.useDensityAttribute = boolValue(primvarToggle) && !stringValue(primvarKnob).empty();
            params.densityAttribute = primvarName(primvarKnob);
            params.uvAttribute = uvName;
            params.useMaxPointLimit = true;
            params.maxPointLimit = std::max(0, maxPointLimit);
            params.globalSeed = scatterSeed;
            params.randomizePointOrder = false;
            params.relaxIterations = std::max(0, intValue(kUSDScatterInstancesParamRelaxIterations));
            params.relaxPoints = params.relaxIterations > 0;
            params.usePrimNumAttribute = true;
            params.usePrimUVWAttribute = true;
            params.useOutputRadiusAttribute = true;
            params.useOutputIDAttribute = true;
            GeoDetailBuilder points;
            std::string scatterWarning;
            if (!scatterGeometry(scatterSource, params, countMap.get(), points, errorMessage, &scatterWarning, isAborted)) {
                return fail();
            }
            if (!scatterWarning.empty()) {
                warnings.push_back(QString::fromStdString(scatterWarning));
            }
            const GeoDetail out = points.finish();
            const GeoAttribute* primNum = out.findAttribute(eGeoAttribClassPoint, params.primNumAttribute);
            const GeoAttribute* primUVW = out.findAttribute(eGeoAttribClassPoint, params.primUVWAttribute);
            const GeoAttribute* radius = out.findAttribute(eGeoAttribClassPoint, params.outputRadiusAttribute);
            const GeoAttribute* id = out.findAttribute(eGeoAttribClassPoint, params.outputIDAttribute);
            if (!primNum || !primUVW) {
                *errorMessage = tr("The scatter gave no source primitives.").toStdString();

                return fail();
            }
            std::vector<double> uvw(3, 0.);
            std::vector<double> one(1, 0.);
            for (GeoIndex i = 0; i < out.pointCount(); ++i) {
                const std::size_t point = (std::size_t)out.pointMap().offsetFromIndex(i);
                Sample sample;
                geoReadNumeric(*primNum, point, std::span<double>(one.data(), 1));
                const GeoIndex primitiveIndex = (GeoIndex)std::llround(one[0]);
                if ((primitiveIndex < 0) || (primitiveIndex >= scatterSource.primitiveCount())) {
                    continue;
                }
                sample.surface.primitive = scatterSource.primitiveMap().offsetFromIndex(primitiveIndex);
                geoReadNumeric(*primUVW, point, std::span<double>(uvw.data(), 3));
                sample.surface.uvw = { uvw[0], uvw[1], uvw[2] };
                if (radius) {
                    geoReadNumeric(*radius, point, std::span<double>(one.data(), 1));
                    sample.pscale = one[0];
                }
                if (id) {
                    geoReadNumeric(*id, point, std::span<double>(one.data(), 1));
                    sample.id = (std::int64_t)std::llround(one[0]);
                } else {
                    sample.id = (std::int64_t)i;
                }
                if (!cornerWeights(scatterSource, sample.surface, &sample.weights)) {
                    continue;
                }
                samples.push_back(std::move(sample));
            }
        }
    }

    struct Placed {
        Sample sample;
        Vec3 position;
        Vec3 normal;
    };
    std::vector<Placed> placed;
    placed.reserve(samples.size());
    for (Sample& s : samples) {
        const Vec3 position = evaluatePosition(detail0, s.weights);
        const Vec3 normal = evaluateNormal(detail0, s.surface, s.weights);
        placed.push_back(Placed { std::move(s), position, normal });
    }

    const int upAxis = std::min(2, std::max(0, intValue(kUSDScatterInstancesParamUpAxis)));
    const Vec3 worldUp = axisVector(upAxis);
    const bool slopeMask = boolValue(kUSDScatterInstancesParamUpAxisDirection);
    const bool aoMask = boolValue(kUSDScatterInstancesParamAmbientOcclusion);
    const bool castShadows = slopeMask && boolValue(kUSDScatterInstancesParamCastShadows);
    std::shared_ptr<const SceneRayCaster> rays;
    SceneRayCaster::Filter everything;
    if (grafted) {
        everything.exclude.push_back(PXR_NS::SdfPath(prototypesRoot));
    }
    SceneRayCaster::Filter targets;
    targets.include = meshPaths;
    SceneRayCaster::Filter objects;
    objects.include = objectsPaths;
    if ((aoMask || castShadows || (objectsMask && !objectsPaths.empty())) && !placed.empty()) {
        rays = SceneRayCaster::get(stage, time0, eSceneCollisionPurposeDefault);
    }
    std::optional<FrustumCullTest> frustum;
    if (cameraMask) {
        FrustumCullParams params;
        params.padding = doubleValue(kUSDScatterInstancesParamCameraMaskPadding, frame0);
        frustum = FrustumCullTest::create(cameraToWorld, cameraToFrame, params);
        if (!frustum) {
            *errorMessage = tr("The camera has a singular transform.").toStdString();

            return fail();
        }
    }
    const Vec3 cameraPosition(cameraToWorld[12], cameraToWorld[13], cameraToWorld[14]);
    const double cameraNear = (cameraMask && boolValue(kUSDScatterInstancesParamEnableCameraMaskNear))
        ? std::max(0., doubleValue(kUSDScatterInstancesParamCameraMaskNear, frame0))
        : 0.;
    const double cameraFar = (cameraMask && boolValue(kUSDScatterInstancesParamEnableCameraMaskFar))
        ? doubleValue(kUSDScatterInstancesParamCameraMaskFar, frame0)
        : HUGE_VAL;
    std::vector<Vec3> maskPoints;
    std::vector<double> maskRadii;
    const double pointsRadius = std::max(0., doubleValue(kUSDScatterInstancesParamPointsMaskRadius, frame0));
    const double pointsFalloff = std::max(0., doubleValue(kUSDScatterInstancesParamPointsMaskFalloff, frame0));
    if (pointsMask) {
        const bool useScales = boolValue(kUSDScatterInstancesParamPointsMaskUseScales);
        PXR_NS::UsdGeomXformCache xforms(time0);
        for (const PXR_NS::SdfPath& path : pointsPaths) {
            const PXR_NS::UsdGeomPointInstancer other(stage->GetPrimAtPath(path));
            if (!other) {
                continue;
            }
            PXR_NS::VtVec3fArray positions;
            PXR_NS::VtVec3fArray scales;
            other.GetPositionsAttr().Get(&positions, time0);
            other.GetScalesAttr().Get(&scales, time0);
            const std::vector<bool> visible = other.ComputeMaskAtTime(time0);
            const PXR_NS::GfMatrix4d world = xforms.GetLocalToWorldTransform(other.GetPrim());
            for (std::size_t i = 0; i < positions.size(); ++i) {
                if ((i < visible.size()) && !visible[i]) {
                    continue;
                }
                maskPoints.push_back(world.Transform(Vec3(positions[i])));
                double r = pointsRadius;
                if (useScales && (i < scales.size())) {
                    r *= std::max(scales[i][0], std::max(scales[i][1], scales[i][2]));
                }
                maskRadii.push_back(r);
            }
        }
    }
    double maxMaskRadius = 0.;
    for (double r : maskRadii) {
        maxMaskRadius = std::max(maxMaskRadius, r);
    }
    const PointGrid maskGrid(maskPoints, maxMaskRadius + pointsFalloff);
    std::vector<PXR_NS::GfRange3d> objectBoxes;
    const bool objectsBoxOnly = boolValue(kUSDScatterInstancesParamObjectsMaskBoundingBox);
    if (objectsMask && objectsBoxOnly) {
        PXR_NS::UsdGeomBBoxCache boxes(time0, { PXR_NS::UsdGeomTokens->default_, PXR_NS::UsdGeomTokens->render });
        for (const PXR_NS::SdfPath& path : objectsPaths) {
            objectBoxes.push_back(boxes.ComputeWorldBound(stage->GetPrimAtPath(path)).ComputeAlignedRange());
        }
    }
    const double maxAngle = doubleValue(kUSDScatterInstancesParamMaxAngle, frame0);
    const bool reverse = boolValue(kUSDScatterInstancesParamReverseDirection);
    const bool invertSlope = boolValue(kUSDScatterInstancesParamInvertDirection);
    const double aoDistance = std::max(0., doubleValue(kUSDScatterInstancesParamMaxRayDistance, frame0));
    const double aoMin = doubleValue(kUSDScatterInstancesParamInputMin, frame0);
    const double aoMax = doubleValue(kUSDScatterInstancesParamInputMax, frame0);
    const int aoRays = std::max(1, intValue(kUSDScatterInstancesParamOcclusionRays));
    const bool invertAO = boolValue(kUSDScatterInstancesParamInvertOcclusion);
    const bool invertCamera = boolValue(kUSDScatterInstancesParamInvertCameraMask);
    const bool invertPoints = boolValue(kUSDScatterInstancesParamInvertPointsMask);
    const double objectsOffset = std::max(0., doubleValue(kUSDScatterInstancesParamObjectsMaskOffset, frame0));
    const double objectsFalloff = std::max(0., doubleValue(kUSDScatterInstancesParamObjectsMaskFalloff, frame0));
    const bool invertObjects = boolValue(kUSDScatterInstancesParamInvertObjectsMask);
    const double cosMaxAngle = std::cos(std::min(180., std::max(0., maxAngle)) * M_PI / 180.);

    std::vector<Placed> kept;
    kept.reserve(placed.size());
    for (const Placed& p : placed) {
        if (aborted()) {
            return eStatusFailed;
        }
        const double epsilon = 1e-4 * std::max(1., p.position.GetLength());
        double mask = 1.;
        if (slopeMask) {
            const Vec3 up = reverse ? -worldUp : worldUp;
            double m = (PXR_NS::GfDot(p.normal, up) >= cosMaxAngle - 1e-12) ? 1. : 0.;
            if ((m > 0.) && castShadows && rays) {
                SceneRayCaster::Ray ray;
                ray.origin = p.position + up * epsilon;
                ray.direction = up;
                if (rays->intersect(ray, targets).isHit()) {
                    m = 0.;
                }
            }
            mask *= invertSlope ? 1. - m : m;
        }
        if (aoMask && rays && (mask > 0.)) {
            Vec3 t1, t2;
            orthonormalBasis(p.normal, &t1, &t2);
            int hits = 0;
            for (int r = 0; r < aoRays; ++r) {
                const double r1 = random01(p.sample.id, scatterSeed, eRandomAmbientOcclusion + 2 * (U64)r);
                const double r2 = random01(p.sample.id, scatterSeed, eRandomAmbientOcclusion + 2 * (U64)r + 1);
                const double sinTheta = std::sqrt(r1);
                const double cosTheta = std::sqrt(std::max(0., 1. - r1));
                const double phi = 2. * M_PI * r2;
                SceneRayCaster::Ray ray;
                ray.origin = p.position + p.normal * epsilon;
                ray.direction = (t1 * (std::cos(phi) * sinTheta) + t2 * (std::sin(phi) * sinTheta) + p.normal * cosTheta).GetNormalized();
                ray.maxDistance = aoDistance;
                if (rays->intersect(ray, everything).isHit()) {
                    ++hits;
                }
            }
            const double occlusion = (double)hits / (double)aoRays;
            const double m = (aoMax > aoMin) ? clamp01((occlusion - aoMin) / (aoMax - aoMin)) : ((occlusion >= aoMin) ? 1. : 0.);
            mask *= invertAO ? 1. - m : m;
        }
        if (frustum) {
            const double distance = (p.position - cameraPosition).GetLength();
            const bool seen = !frustum->culled({ p.position[0], p.position[1], p.position[2] }) && (distance >= cameraNear) && (distance <= cameraFar);
            const double m = seen ? 1. : 0.;
            mask *= invertCamera ? 1. - m : m;
        }
        if (pointsMask) {
            double m = 1.;
            maskGrid.forEachNear(p.position, [&](std::size_t i) {
                m = std::min(m, distanceMask((maskPoints[i] - p.position).GetLength(), maskRadii[i], pointsFalloff));
            });
            mask *= invertPoints ? 1. - m : m;
        }
        if (objectsMask) {
            double m = 1.;
            if (objectsBoxOnly) {
                for (const PXR_NS::GfRange3d& box : objectBoxes) {
                    m = std::min(m, distanceMask(boxDistance(box, p.position), objectsOffset, objectsFalloff));
                }
            } else if (rays && !objectsPaths.empty()) {
                const SceneRayCaster::Hit hit = rays->closestPoint(p.position, objectsOffset + objectsFalloff + epsilon, objects);
                if (hit.isHit()) {
                    const Vec3 away = p.position - hit.point;
                    // A point behind the nearest surface is inside the mesh.
                    const bool inside = PXR_NS::GfDot(away, hit.geometricNormal) < 0.;
                    m = distanceMask(inside ? 0. : hit.distance, objectsOffset, objectsFalloff);
                }
            }
            mask *= invertObjects ? 1. - m : m;
        }
        if ((mask >= 1.) || ((mask > 0.) && (random01(p.sample.id, scatterSeed, eRandomKeep) < mask))) {
            kept.push_back(p);
        }
    }

    double totalWeight = 0.;
    for (const Group& group : groups) {
        if (!group.prototypes.empty()) {
            totalWeight += group.weight;
        }
    }
    if (result.prototypes.empty() && !kept.empty()) {
        warnings.push_back(tr("No prototype group holds a prim, so the point instancer has no prototypes and no instances."));
    }
    const std::string groupPrimvar = primvarName(kUSDScatterInstancesParamProtoGroupPrimvar);

    TransformControls controls;
    controls.upAxis = upAxis;
    controls.surfaceBlend = doubleValue(kUSDScatterInstancesParamSurfaceBlend, frame0);
    controls.surfaceBlendVariation = doubleValue(kUSDScatterInstancesParamSurfaceBlendVariation, frame0);
    controls.spreadAngle = doubleValue(kUSDScatterInstancesParamSpreadAngle, frame0);
    controls.spin = doubleValue(kUSDScatterInstancesParamSpin, frame0);
    controls.spinVariation = doubleValue(kUSDScatterInstancesParamSpinVariation, frame0);
    controls.spinIncrements = doubleValue(kUSDScatterInstancesParamSpinIncrements, frame0);
    controls.scaleFromScatter = boolValue(kUSDScatterInstancesParamScaleFromScatter);
    controls.scale = doubleValue(kUSDScatterInstancesParamScale, frame0);
    controls.scaleVariation = doubleValue(kUSDScatterInstancesParamScaleVariation, frame0);
    controls.peakOffset = doubleValue(kUSDScatterInstancesParamPeakOffset, frame0);
    controls.peakVariation = doubleValue(kUSDScatterInstancesParamPeakVariation, frame0);
    const int alignmentSeed = intValue(kUSDScatterInstancesParamAlignmentSeed);
    const std::string directionPrimvar = boolValue(kUSDScatterInstancesParamEnableDirectionPrimvar) ? primvarName(kUSDScatterInstancesParamDirectionPrimvar) : std::string();

    std::vector<InstanceDraw> draws;
    draws.reserve(kept.size());
    const std::size_t sampleCount = std::max<std::size_t>(1, sampleFrames.size());
    result.positions.assign(sampleCount, PXR_NS::VtVec3fArray());
    result.orientations.assign(sampleCount, PXR_NS::VtQuathArray());
    result.scales.assign(sampleCount, PXR_NS::VtVec3fArray());
    const auto direction = [&](const GeoDetail& on,
                               const SurfacePoint& s,
                               const CornerWeights& w) {
        std::optional<Vec3> d;
        if (!directionPrimvar.empty() && evaluateAttribute(on, directionPrimvar, s, w, 3, &value)) {
            const Vec3 v(value[0], value[1], value[2]);
            if (v.GetLength() > 1e-12) {
                d = v.GetNormalized();
            }
        }

        return d;
    };
    std::vector<const Placed*> instances;
    instances.reserve(kept.size());
    std::size_t unassigned = 0;
    for (const Placed& p : kept) {
        const std::int64_t id = p.sample.id;
        const CornerWeights& weights = p.sample.weights;
        int group = -1;
        if (protoGroupMethod == (int)eUSDScatterInstancesProtoGroupWeights) {
            if (totalWeight > 0.) {
                double pick = random01(id, scatterSeed, eRandomGroup) * totalWeight;
                for (std::size_t g = 0; g < groups.size(); ++g) {
                    if (groups[g].prototypes.empty() || (groups[g].weight <= 0.)) {
                        continue;
                    }
                    group = (int)g;
                    if (pick < groups[g].weight) {
                        break;
                    }
                    pick -= groups[g].weight;
                }
            }
        } else if (!groups.empty()) {
            double number = 0.;
            if (protoGroupMethod == (int)eUSDScatterInstancesProtoGroupTextureMaps) {
                number = sampleMap(groupMap, scatterSource, p.sample.surface, weights, 0.);
            } else if (evaluateAttribute(detail0, groupPrimvar, p.sample.surface, weights, 1, &value)) {
                number = value[0];
            }
            group = std::min((int)groups.size() - 1, std::max(0, (int)std::lround(number)));
        }
        // An instance without a prototype would index past the prototypes, which makes the whole
        // point instancer invalid.
        if ((group < 0) || groups[(std::size_t)group].prototypes.empty()) {
            ++unassigned;
            continue;
        }
        const std::vector<int>& members = groups[(std::size_t)group].prototypes;
        const std::size_t pick = std::min(members.size() - 1, (std::size_t)(random01(id, scatterSeed, eRandomPrototype) * (double)members.size()));
        const int prototype = members[pick];

        InstanceDraw draw;
        draw.blend = random01(id, alignmentSeed, eRandomBlend);
        draw.tilt = random01(id, alignmentSeed, eRandomTilt);
        draw.turn = random01(id, alignmentSeed, eRandomTurn);
        draw.spin = random01(id, alignmentSeed, eRandomSpin);
        draw.scale = random01(id, alignmentSeed, eRandomScale);
        draw.peak = random01(id, alignmentSeed, eRandomPeak);
        draw.spinMap = sampleMap(spinMap, scatterSource, p.sample.surface, weights, 1.);
        draw.scaleMap = sampleMap(scaleMap, scatterSource, p.sample.surface, weights, 1.);
        draw.peakMap = sampleMap(peakMap, scatterSource, p.sample.surface, weights, 1.);
        draw.pscale = p.sample.pscale;
        draws.push_back(draw);
        instances.push_back(&p);

        PXR_NS::GfVec3f position, scale;
        PXR_NS::GfQuath orientation;
        placeInstance(p.position, p.normal, direction(detail0, p.sample.surface, weights), controls, draw, &position, &orientation, &scale);
        result.positions[0].push_back(position);
        result.orientations[0].push_back(orientation);
        result.scales[0].push_back(scale);
        result.protoIndices.push_back(prototype);
        result.protoGroups.push_back(group);
        result.ids.push_back(id);
        result.idPrimvar.push_back((int)id);
    }
    if ((unassigned > 0) && !result.prototypes.empty()) {
        warnings.push_back(tr("%1 instances fell in prototype groups that hold no prim, or that have no weight, and were left out.").arg((qulonglong)unassigned));
    }

    bool fellBackToRigid = false;
    for (std::size_t f = 1; f < sampleFrames.size(); ++f) {
        if (aborted()) {
            return eStatusFailed;
        }
        const PXR_NS::UsdTimeCode time(SceneOps::frameToTimeCode(base, sampleFrames[f], fps));
        MeshSet current;
        bool deform = (animation == (int)eUSDScatterInstancesAnimationDeforming);
        if (deform) {
            std::vector<std::string> ignored;
            if (!readMeshes(stage, meshPaths, time, &current, &ignored, errorMessage, isAborted)) {
                return fail();
            }
            if (!sameTopology(reference, current)) {
                deform = false;
                fellBackToRigid = true;
            }
        }
        PXR_NS::UsdGeomXformCache xforms(time);
        std::vector<PXR_NS::GfMatrix4d> deltas(reference.prims.size());
        if (!deform) {
            for (std::size_t m = 0; m < reference.prims.size(); ++m) {
                deltas[m] = reference.world[m].GetInverse() * xforms.GetLocalToWorldTransform(stage->GetPrimAtPath(reference.prims[m]));
            }
        }
        PXR_NS::VtVec3fArray& positions = result.positions[f];
        PXR_NS::VtQuathArray& orientations = result.orientations[f];
        PXR_NS::VtVec3fArray& scales = result.scales[f];
        for (std::size_t i = 0; i < instances.size(); ++i) {
            const Placed& p = *instances[i];
            const CornerWeights& weights = p.sample.weights;
            const InstanceDraw& draw = draws[i];
            PXR_NS::GfVec3f position, scale;
            PXR_NS::GfQuath orientation;
            if (deform) {
                placeInstance(evaluatePosition(current.detail, weights), evaluateNormal(current.detail, p.sample.surface, weights),
                              direction(current.detail, p.sample.surface, weights), controls, draw, &position, &orientation, &scale);
            } else {
                const std::size_t source = reference.sourceOf(p.sample.surface.primitive);
                const PXR_NS::GfMatrix4d delta = deltas.empty() ? PXR_NS::GfMatrix4d(1.) : deltas[source];
                position = PXR_NS::GfVec3f(delta.Transform(Vec3(result.positions[0][i])));
                PXR_NS::GfMatrix4d rotation(1.);
                // A half quaternion is off unit length by up to ~1e-3, and SetRotate assumes a unit one.
                rotation.SetRotate(PXR_NS::GfQuatd(result.orientations[0][i]).GetNormalized());
                PXR_NS::GfMatrix4d turn = delta.RemoveScaleShear();
                turn.SetTranslateOnly(Vec3(0., 0., 0.));
                orientation = PXR_NS::GfQuath((rotation * turn).ExtractRotationQuat().GetNormalized());
                // Each of the instance's own axes is stretched by the delta as the mesh is.
                scale = result.scales[0][i];
                for (int axis = 0; axis < 3; ++axis) {
                    const PXR_NS::GfVec4d row = rotation.GetRow(axis);
                    const Vec3 stretched = delta.TransformDir(Vec3(row[0], row[1], row[2]));
                    scale[axis] = (float)((double)scale[axis] * stretched.GetLength());
                }
            }
            positions.push_back(position);
            orientations.push_back(orientation);
            scales.push_back(scale);
        }
    }
    if (fellBackToRigid) {
        warnings.push_back(tr("The meshes change topology over the frame range, so the instances follow their transforms only."));
    }
    dropHeldSamples(&result);
    if (!result.ids.empty()) {
        for (std::size_t s = 0; s < result.positions.size(); ++s) {
            const PXR_NS::UsdTimeCode time = result.frames.empty() ? time0 : PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(base, result.frames[s], fps));
            PXR_NS::VtVec3fArray extent;
            if (!instancesExtent(stage, result.prototypes, time, result.protoIndices, result.positions[s], result.orientations[s], result.scales[s], isAborted, &extent)) {
                if (aborted()) {
                    return eStatusFailed;
                }
                result.extents.clear();
                break;
            }
            result.extents.push_back(extent);
        }
    }

    const int primvarSeed = intValue(kUSDScatterInstancesParamPrimvarSeed);
    for (int block = 1; block <= _randomPrimvars.getBlockCount(); ++block) {
        const KnobStringPtr nameKnob = _randomPrimvars.getKnob<KnobString>(block, kUSDScatterInstancesRandomPrimvarEntryName);
        const KnobChoicePtr typeKnob = _randomPrimvars.getKnob<KnobChoice>(block, kUSDScatterInstancesRandomPrimvarEntryType);
        const KnobDoublePtr minKnob = _randomPrimvars.getKnob<KnobDouble>(block, kUSDScatterInstancesRandomPrimvarEntryMin);
        const KnobDoublePtr maxKnob = _randomPrimvars.getKnob<KnobDouble>(block, kUSDScatterInstancesRandomPrimvarEntryMax);
        const std::string name = nameKnob ? QString::fromStdString(nameKnob->getValue()).trimmed().toStdString() : std::string();
        if (name.empty() || !typeKnob || !minKnob || !maxKnob) {
            continue;
        }
        if (!PXR_NS::TfIsValidIdentifier(name) || (name == "id") || (name == "protoid") || (name == "protogroup")) {
            *errorMessage = tr("Random primvar %1 is named %2, which is not a valid name or is taken by a built-in primvar.")
                                .arg(block)
                                .arg(QString::fromStdString(name))
                                .toStdString();

            return fail();
        }
        RandomPrimvarValues values;
        values.name = PXR_NS::TfToken(name);
        values.type = typeKnob->getValue();
        double lo[3], hi[3];
        for (int c = 0; c < 3; ++c) {
            lo[c] = minKnob->getValueAtTime(frame0, c);
            hi[c] = maxKnob->getValueAtTime(frame0, c);
        }
        for (std::size_t i = 0; i < result.ids.size(); ++i) {
            const std::int64_t id = result.ids[i];
            const U64 channel = eRandomPrimvar + 4 * (U64)block;
            if (values.type == (int)eUSDScatterInstancesRandomPrimvarFloat) {
                values.floats.push_back((float)(lo[0] + (hi[0] - lo[0]) * random01(id, primvarSeed, channel)));
            } else if (values.type == (int)eUSDScatterInstancesRandomPrimvarInt) {
                const long first = std::lround(std::min(lo[0], hi[0]));
                const long last = std::lround(std::max(lo[0], hi[0]));
                const long span = last - first + 1;
                values.ints.push_back((int)(first + std::min(span - 1, (long)(random01(id, primvarSeed, channel) * (double)span))));
            } else {
                PXR_NS::GfVec3f v;
                for (int c = 0; c < 3; ++c) {
                    v[c] = (float)(lo[c] + (hi[c] - lo[c]) * random01(id, primvarSeed, channel + (U64)c));
                }
                values.vectors.push_back(v);
            }
        }
        result.randomPrimvars.push_back(std::move(values));
    }

    result.bindMaterial = boolValue(kUSDScatterInstancesParamAssignMaterial);
    if (result.bindMaterial) {
        result.materialPath = stringValue(kUSDScatterInstancesParamMaterialPath);
        if (result.materialPath.empty()) {
            *errorMessage = tr("Assign Material is on but Material Path is empty.").toStdString();

            return fail();
        }
        const int purpose = intValue(kUSDScatterInstancesParamMaterialPurpose);
        result.purpose = (purpose == (int)eUSDScatterInstancesMaterialPurposeFull)
            ? PXR_NS::UsdShadeTokens->full
            : ((purpose == (int)eUSDScatterInstancesMaterialPurposePreview) ? PXR_NS::UsdShadeTokens->preview : PXR_NS::UsdShadeTokens->allPurpose);
        result.strength = (intValue(kUSDScatterInstancesParamMaterialStrength) == (int)eUSDScatterInstancesMaterialStrengthStronger)
            ? PXR_NS::UsdShadeTokens->strongerThanDescendants
            : PXR_NS::UsdShadeTokens->weakerThanDescendants;
    }
    for (const std::string& w : readWarnings) {
        warnings.push_back(QString::fromStdString(w));
    }
    lease = SceneQueryPool::Lease();

    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(base, &facts);
    facts.appendU64(graftFacts);
    appendResultFacts(result, &facts);

    const std::shared_ptr<const ScatterResult> authored = std::make_shared<const ScatterResult>(std::move(result));
    SceneLayerMemo::AuthorFunc author = [authored](const SceneLayerEdit& edit,
                                                   std::string* error) {
        return authorResult(*authored, edit, error);
    };
    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = !authored->frames.empty();
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    if (!emitSceneLayer(base, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (warnings.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    }

    return eStatusOK;
} // USDScatterInstances::renderScene

NATRON_NAMESPACE_EXIT
