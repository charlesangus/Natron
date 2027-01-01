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

#include "GeoScatter.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/AbortableRenderInfo.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoBVH.h"
#include "Engine/Geo/GeoCurveArc.h"
#include "Engine/Geo/GeoGroup.h"
#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoSampler.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBSampler.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeColorSampler.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoNodeHandles.h"
#include "Engine/ParallelRenderArgs.h"

NATRON_NAMESPACE_ENTER

namespace {
typedef std::array<double, 3> Vec3;
typedef std::array<double, 2> Vec2;
typedef GeoSampleTriangle Triangle;

// The radius of a point's share of a hexagonal packing at density 1: half the spacing.
constexpr double kSurfaceRadius = 0.537;
constexpr double kCurveRadius = 0.5;
constexpr double kVolumeRadius = 0.561;
constexpr double kDamping = 0.25;
constexpr int kRejectionTries = 64;
constexpr int kCurveStepsPerSpan = 8;

constexpr std::uint64_t kStreamTotalCount = 0x546f74616c436e74ull;
constexpr std::uint64_t kStreamOrder = 0x4f72646572536864ull;
constexpr std::uint64_t kStreamTextureSpace = 0x5465787453706163ull;
constexpr std::uint64_t kStreamPlane = 0x506c616e6554696cull;
constexpr std::uint64_t kStreamVoxel = 0x566f78656c496e64ull;
// packTileKey's field widths.
constexpr long long kTileRange = 1ll << 19;
constexpr long long kPointsPerTile = 1ll << 22;
constexpr long long kAbortStride = 4096;

const char* const kAbortedMessage = "GeoScatter: aborted.";

Vec3
sub(const Vec3& a,
    const Vec3& b)
{
    return { a[0] - b[0], a[1] - b[1], a[2] - b[2] };
}

Vec3
cross(const Vec3& a,
      const Vec3& b)
{
    return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] };
}

double
dot(const Vec3& a,
    const Vec3& b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

double
length(const Vec3& a)
{
    return std::sqrt(dot(a, a));
}

double
cross2(const Vec2& a,
       const Vec2& b)
{
    return a[0] * b[1] - a[1] * b[0];
}

// The (u, v) of q on the quad a b c d parametrised bilinearly, a at (0, 0), b at (1, 0), c at
// (1, 1) and d at (0, 1), solved in the plane of the quad's Newell normal so a warped quad still
// gives an answer in [0, 1]^2.
std::array<double, 2>
inverseBilinear(const Vec3& a,
                const Vec3& b,
                const Vec3& c,
                const Vec3& d,
                const Vec3& q)
{
    const Vec3 corners[4] = { a, b, c, d };
    Vec3 n = { 0., 0., 0. };
    for (int i = 0; i < 4; ++i) {
        const Vec3& p0 = corners[i];
        const Vec3& p1 = corners[(i + 1) % 4];
        n[0] += (p0[1] - p1[1]) * (p0[2] + p1[2]);
        n[1] += (p0[2] - p1[2]) * (p0[0] + p1[0]);
        n[2] += (p0[0] - p1[0]) * (p0[1] + p1[1]);
    }
    const Vec3 helperAxis = (std::abs(n[0]) < std::abs(n[1]) && std::abs(n[0]) < std::abs(n[2])) ? Vec3 { 1., 0., 0. }
        : (std::abs(n[1]) < std::abs(n[2]))                                                      ? Vec3 { 0., 1., 0. }
                                                                                                 : Vec3 { 0., 0., 1. };
    const Vec3 s = cross(n, helperAxis);
    const Vec3 t = cross(n, s);
    auto project = [&](const Vec3& p) {
        const Vec3 r = sub(p, a);

        return std::array<double, 2> { dot(r, s), dot(r, t) };
    };
    const std::array<double, 2> pb = project(b);
    const std::array<double, 2> pc = project(c);
    const std::array<double, 2> pd = project(d);
    const std::array<double, 2> h = project(q);
    const std::array<double, 2> e = pb;
    const std::array<double, 2> f = pd;
    const std::array<double, 2> g = { pc[0] - pb[0] - pd[0], pc[1] - pb[1] - pd[1] };
    const double k2 = cross2(g, f);
    const double k1 = cross2(e, f) + cross2(h, g);
    const double k0 = cross2(h, e);
    auto uFor = [&](double v) {
        const double dx = e[0] + g[0] * v;
        const double dy = e[1] + g[1] * v;

        return std::abs(dx) > std::abs(dy) ? (h[0] - f[0] * v) / dx : (h[1] - f[1] * v) / dy;
    };
    auto clamped = [](double u,
                      double v) {
        return std::array<double, 2> { std::isfinite(u) ? std::clamp(u, 0., 1.) : 0., std::isfinite(v) ? std::clamp(v, 0., 1.) : 0. };
    };
    const double scale = std::max(std::abs(k1), std::max(std::abs(k0), 1e-300));
    if (std::abs(k2) <= 1e-12 * scale) {
        const double v = -k0 / k1;

        return clamped(uFor(v), v);
    }
    const double discriminant = std::sqrt(std::max(0., k1 * k1 - 4. * k0 * k2));
    const double v0 = (-k1 - discriminant) / (2. * k2);
    const double v1 = (-k1 + discriminant) / (2. * k2);
    const double u0 = uFor(v0);
    const double u1 = uFor(v1);
    auto outside = [](double u,
                      double v) {
        const double tolerance = 1e-9;

        return !std::isfinite(u) || !std::isfinite(v) || std::max(std::max(-u, u - 1.), std::max(-v, v - 1.)) > tolerance;
    };

    return (outside(u0, v0) && !outside(u1, v1)) ? clamped(u1, v1) : clamped(u0, v0);
} // inverseBilinear

// The closest point of the triangle to q, as barycentric weights (Ericson, Real-Time Collision Detection 5.1.5).
std::array<double, 3>
closestBarycentric(const Triangle& t,
                   const Vec3& q)
{
    const Vec3 ab = sub(t.p[1], t.p[0]);
    const Vec3 ac = sub(t.p[2], t.p[0]);
    const Vec3 ap = sub(q, t.p[0]);
    const double d1 = dot(ab, ap);
    const double d2 = dot(ac, ap);
    if ((d1 <= 0.) && (d2 <= 0.)) {
        return { 1., 0., 0. };
    }
    const Vec3 bp = sub(q, t.p[1]);
    const double d3 = dot(ab, bp);
    const double d4 = dot(ac, bp);
    if ((d3 >= 0.) && (d4 <= d3)) {
        return { 0., 1., 0. };
    }
    const double vc = d1 * d4 - d3 * d2;
    if ((vc <= 0.) && (d1 >= 0.) && (d3 <= 0.)) {
        const double v = d1 / (d1 - d3);

        return { 1. - v, v, 0. };
    }
    const Vec3 cp = sub(q, t.p[2]);
    const double d5 = dot(ab, cp);
    const double d6 = dot(ac, cp);
    if ((d6 >= 0.) && (d5 <= d6)) {
        return { 0., 0., 1. };
    }
    const double vb = d5 * d2 - d1 * d6;
    if ((vb <= 0.) && (d2 >= 0.) && (d6 <= 0.)) {
        const double w = d2 / (d2 - d6);

        return { 1. - w, 0., w };
    }
    const double va = d3 * d6 - d5 * d4;
    if ((va <= 0.) && ((d4 - d3) >= 0.) && ((d5 - d6) >= 0.)) {
        const double w = (d4 - d3) / ((d4 - d3) + (d5 - d6));

        return { 0., 1. - w, w };
    }
    const double denom = 1. / (va + vb + vc);
    const double v = vb * denom;
    const double w = vc * denom;

    return { 1. - v - w, v, w };
} // closestBarycentric

// mt19937_64's sequence is fixed by the standard, unlike the distributions, so the unit
// interval is derived by hand to keep points identical across standard libraries.
double
unitRandom(std::mt19937_64& rng)
{
    return (double)(rng() >> 11) * (1. / 9007199254740992.);
}

std::uint64_t
mix64(std::uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;

    return x ^ (x >> 31);
}

std::mt19937_64
makeStream(int globalSeed,
           std::uint64_t key)
{
    return std::mt19937_64(mix64(mix64((std::uint64_t)(std::int64_t)globalSeed) ^ key));
}

long long
stochasticRound(double expected,
                std::mt19937_64& rng)
{
    const double whole = std::floor(expected);
    const double fraction = expected - whole;

    return (long long)whole + ((unitRandom(rng) < fraction) ? 1 : 0);
}

bool
parseNumber(const std::string& text,
            double* value)
{
    const char* begin = text.c_str();
    char* end = nullptr;
    const double v = std::strtod(begin, &end);
    if (end == begin) {
        return false;
    }
    while ((*end == ' ') || (*end == '\t')) {
        ++end;
    }
    if (*end != '\0') {
        return false;
    }
    *value = v;

    return true;
}

double
readFirst(const GeoAttribute& attribute,
          std::size_t offset)
{
    std::array<double, 64> values {};
    const std::size_t n = (std::size_t)std::clamp(attribute.tupleSize(), 1, 64);
    geoReadNumeric(attribute, offset, std::span<double>(values.data(), n));

    return values[0];
}

const GeoAttribute*
findNumeric(const GeoDetail& input,
            const std::string& name,
            std::initializer_list<GeoAttribClassEnum> classes,
            int minimumTuple,
            GeoAttribClassEnum* cls)
{
    if (name.empty()) {
        return nullptr;
    }
    for (GeoAttribClassEnum c : classes) {
        const GeoAttribute* a = input.findAttribute(c, name);
        if (a && geoIsNumeric(*a) && (a->tupleSize() >= minimumTuple)) {
            *cls = c;

            return a;
        }
    }

    return nullptr;
}

std::size_t
classOffset(GeoAttribClassEnum cls,
            GeoOffset vertex,
            GeoOffset point,
            GeoOffset primitive)
{
    switch (cls) {
    case eGeoAttribClassVertex:
        return (std::size_t)vertex;
    case eGeoAttribClassPoint:
        return (std::size_t)point;
    case eGeoAttribClassPrimitive:
        return (std::size_t)primitive;
    default:
        return 0;
    }
}

// A number, or the name of a numeric primitive attribute.
struct PrimValue {
    double constant = 0.;
    const GeoAttribute* attribute = nullptr;

    double at(GeoOffset primitive) const
    {
        return attribute ? readFirst(*attribute, (std::size_t)primitive) : constant;
    }
};

bool
resolvePrimValue(const GeoDetail& input,
                 const std::string& text,
                 const char* knobLabel,
                 PrimValue* out,
                 std::string* error)
{
    if (parseNumber(text, &out->constant)) {
        return true;
    }
    GeoAttribClassEnum cls = eGeoAttribClassPrimitive;
    out->attribute = findNumeric(input, text, { eGeoAttribClassPrimitive }, 1, &cls);
    if (!out->attribute) {
        *error = std::string("GeoScatter: ") + knobLabel + " is neither a number nor a numeric primitive attribute: \"" + text + "\".";

        return false;
    }

    return true;
}

std::int64_t
packTileKey(long long ix,
            long long iz,
            long long point)
{
    const std::uint64_t x = (std::uint64_t)(ix + kTileRange) & 0xFFFFFull;
    const std::uint64_t z = (std::uint64_t)(iz + kTileRange) & 0xFFFFFull;
    const std::uint64_t k = (std::uint64_t)point & 0x3FFFFFull;

    return (std::int64_t)((x << 42) | (z << 22) | k);
}

double
minimumImage(double d,
             double period)
{
    return (period > 0.) ? d - period * std::round(d / period) : d;
}

/**
 * Pushes points closer than the sum of their radii apart, in the plane. A positive period
 * component wraps that coordinate into [lo, lo + period); otherwise it is clamped to [lo, hi].
 **/
void
relax2D(std::vector<Vec2>& points,
        const std::vector<double>& radii,
        int iterations,
        const Vec2& period,
        const Vec2& lo,
        const Vec2& hi,
        const std::function<bool()>& aborted)
{
    const std::size_t n = points.size();
    double maxRadius = 0.;
    for (double r : radii) {
        maxRadius = std::max(maxRadius, r);
    }
    if ((n < 2) || (iterations <= 0) || !(maxRadius > 0.)) {
        return;
    }
    const double cell = 2. * maxRadius;
    std::array<long long, 2> cells { 0, 0 };
    std::array<double, 2> cellSize { cell, cell };
    bool bruteForce = false;
    for (int k = 0; k < 2; ++k) {
        if (period[(std::size_t)k] > 0.) {
            cells[(std::size_t)k] = (long long)std::floor(period[(std::size_t)k] / cell);
            if (cells[(std::size_t)k] < 3) {
                bruteForce = true;
            } else {
                cellSize[(std::size_t)k] = period[(std::size_t)k] / (double)cells[(std::size_t)k];
            }
        }
    }
    auto cellOf = [&](const Vec2& p,
                      int k) {
        const long long c = (long long)std::floor((p[(std::size_t)k] - lo[(std::size_t)k]) / cellSize[(std::size_t)k]);
        if (cells[(std::size_t)k] > 0) {
            return ((c % cells[(std::size_t)k]) + cells[(std::size_t)k]) % cells[(std::size_t)k];
        }

        return c;
    };
    auto key = [](long long x,
                  long long y) {
        return (std::uint64_t)(x * 73856093ll) ^ (std::uint64_t)(y * 19349663ll);
    };
    std::vector<Vec2> moves(n);
    for (int it = 0; it < iterations; ++it) {
        if (aborted && aborted()) {
            return;
        }
        std::fill(moves.begin(), moves.end(), Vec2 { 0., 0. });
        auto interact = [&](std::size_t i,
                            std::size_t j) {
            const double dx = minimumImage(points[i][0] - points[j][0], period[0]);
            const double dy = minimumImage(points[i][1] - points[j][1], period[1]);
            const double d = std::sqrt(dx * dx + dy * dy);
            const double reach = radii[i] + radii[j];
            if ((d <= 0.) || (d >= reach)) {
                return;
            }
            const double push = 0.5 * (reach - d) / d;
            moves[i][0] += push * dx;
            moves[i][1] += push * dy;
        };
        if (bruteForce) {
            for (std::size_t i = 0; i < n; ++i) {
                for (std::size_t j = 0; j < n; ++j) {
                    if (i != j) {
                        interact(i, j);
                    }
                }
            }
        } else {
            std::unordered_map<std::uint64_t, std::vector<std::size_t>> grid;
            grid.reserve(n);
            for (std::size_t i = 0; i < n; ++i) {
                grid[key(cellOf(points[i], 0), cellOf(points[i], 1))].push_back(i);
            }
            for (std::size_t i = 0; i < n; ++i) {
                const long long cx = cellOf(points[i], 0);
                const long long cy = cellOf(points[i], 1);
                for (long long dx = -1; dx <= 1; ++dx) {
                    for (long long dy = -1; dy <= 1; ++dy) {
                        long long x = cx + dx;
                        long long y = cy + dy;
                        if (cells[0] > 0) {
                            x = (x + cells[0]) % cells[0];
                        }
                        if (cells[1] > 0) {
                            y = (y + cells[1]) % cells[1];
                        }
                        const auto found = grid.find(key(x, y));
                        if (found == grid.end()) {
                            continue;
                        }
                        for (std::size_t j : found->second) {
                            if (j != i) {
                                interact(i, j);
                            }
                        }
                    }
                }
            }
        }
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t k = 0; k < 2; ++k) {
                double v = points[i][k] + kDamping * moves[i][k];
                if (period[k] > 0.) {
                    v = lo[k] + (v - lo[k]) - period[k] * std::floor((v - lo[k]) / period[k]);
                } else {
                    v = std::clamp(v, lo[k], hi[k]);
                }
                points[i][k] = v;
            }
        }
    }
} // relax2D

struct PrimEntry {
    GeoOffset primitive = 0;
    GeoIndex index = 0;
    bool curve = false;
    bool volume = false;
    // The first triangle and the triangle count, or the curve or volume and 1.
    std::size_t first = 0;
    std::size_t count = 0;
    double measure = 0.;
    // The area or length weighted by the density attribute and the density texture.
    double weight = 0.;
    double expected = 0.;
    std::uint64_t seedKey = 0;
};

struct CurveEntry {
    std::unique_ptr<GeoCurveArc> arc;
    std::size_t prim = 0;
    // The weighted length from the start at increasing parameters.
    std::vector<double> parameters;
    std::vector<double> integral;
};

struct VolumeEntry {
    GeoVDBGridBaseConstPtr grid;
    std::unique_ptr<GeoVDBReader> reader;
    std::size_t prim = 0;
    GeoOffset vertex = 0;
    GeoOffset point = 0;
    // The axis along which Use Area For 2D Volumes takes the volume as flat, or -1.
    int flatAxis = -1;
    // The world volume, or area when flat, of one voxel; negative when the transform is not linear.
    double voxelMeasure = -1.;
    double attribute = 1.;
    // The positive field integrated over the active voxels and tiles.
    double integral = 0.;
    double independentScale = 0.;
    long long independentCount = 0;
};

struct Sample {
    bool curve = false;
    bool volume = false;
    // A triangle, a curve or a volume.
    std::size_t element = 0;
    // Barycentric weights on a triangle; the curve parameter in w[0] on a curve; the continuous
    // index-space position in a volume.
    std::array<double, 3> w { 1., 0., 0. };
    Vec3 p { 0., 0., 0. };
    bool havePosition = false;
    double density = 0.;
    double radius = 0.;
    // Set when the sample came from texture space.
    double densityUV = -1.;
    double radiusUV = -1.;
    std::int64_t key = 0;
};

struct CurvePoint {
    std::array<GeoOffset, 2> vertices { 0, 0 };
    std::array<GeoOffset, 2> points { 0, 0 };
    double t = 0.;
    Vec3 position { 0., 0., 0. };
};

class Scatter {
public:
    Scatter(const GeoDetail& input,
            const GeoScatterParams& params,
            const GeoImageSampler* texture,
            const std::function<bool()>& aborted)
        : _input(input)
        , _params(params)
        , _texture((texture && texture->valid()) ? texture : nullptr)
        , _aborted(aborted)
    {
    }

    bool prepare(std::string* error);
    bool generate(std::vector<Sample>& samples,
                  std::string* error,
                  std::string* warning);
    bool write(std::vector<Sample>& samples,
               GeoDetailBuilder& output,
               std::string* error) const;

private:
    bool generateSurface(std::vector<Sample>& samples,
                         std::string* error,
                         std::string* warning);
    bool generateTextureSpace(std::vector<Sample>& samples,
                              std::string* error,
                              std::string* warning);
    bool generateProjection(std::vector<Sample>& samples,
                            std::string* error,
                            std::string* warning);
    void relaxSurface(std::vector<Sample>& samples,
                      bool samePrimOnly) const;
    void relaxCurves(std::vector<Sample>& samples) const;
    void relaxVolumes(std::vector<Sample>& samples) const;
    void order(std::vector<Sample>& samples) const;
    bool generateVolume(const PrimEntry& prim,
                        long long count,
                        std::mt19937_64& rng,
                        std::vector<Sample>& samples) const;
    bool scatterIndependent(const PrimEntry& prim,
                            long long keep,
                            std::vector<Sample>* samples,
                            long long* made) const;
    double itemMeasure(const VolumeEntry& volume,
                       const openvdb::CoordBBox& box) const;
    double volumeValue(const VolumeEntry& volume,
                       const std::array<double, 3>& index) const;
    std::array<double, 3> placeInVoxel(const VolumeEntry& volume,
                                       const openvdb::Coord& voxel,
                                       std::mt19937_64& rng) const;
    Vec3 volumePosition(const VolumeEntry& volume,
                        const std::array<double, 3>& index) const;
    double volumeRadiusFor(double density,
                           bool flat,
                           double cap) const;
    bool voxelsIndependently() const
    {
        return _params.scatterOnVoxelsIndependently && (_params.generate == eGeoScatterGenerateByDensity);
    }

    double cornerDensity(GeoOffset vertex,
                         GeoOffset point,
                         GeoOffset primitive) const;
    Vec2 cornerUV(GeoOffset vertex,
                  GeoOffset point) const;
    Vec2 triangleUV(const Triangle& t,
                    const std::array<double, 3>& w) const;
    double textureAt(const Vec2& uv) const;
    double triangleValue(const Triangle& t,
                         const std::array<double, 3>& w) const;
    CurvePoint curvePoint(const CurveEntry& curve,
                          double u) const;
    double curveValue(const CurveEntry& curve,
                      double u) const;
    Vec3 triangleNormal(const Triangle& t,
                        const std::array<double, 3>& w) const;
    double uvArea(const Triangle& t) const;
    double radiusFor(double density,
                     bool curve,
                     double cap) const;
    double relaxCap(bool textureSpace) const;
    bool aborted() const
    {
        return _aborted && _aborted();
    }
    bool usesPrimitiveSeeds() const
    {
        return _params.usePrimitiveSeedAttribute && ((_params.generate == eGeoScatterGenerateByDensity) || (_params.generate == eGeoScatterGenerateCountPerPrimitive));
    }
    bool usesTexture() const
    {
        return _texture && (_params.generate == eGeoScatterGenerateByDensity);
    }

    const GeoDetail& _input;
    const GeoScatterParams& _params;
    const GeoImageSampler* _texture = nullptr;
    std::function<bool()> _aborted;
    double _textureMax = 0.;
    double _textureMean = 0.;
    GeoElementMask _selected;
    std::vector<Triangle> _triangles;
    std::vector<double> _triangleArea;
    std::vector<double> _triangleWeight;
    std::vector<double> _triangleMax;
    std::vector<std::size_t> _trianglePrim;
    std::vector<CurveEntry> _curves;
    std::vector<VolumeEntry> _volumes;
    int _skippedVolumes = 0;
    std::vector<PrimEntry> _prims;
    std::unordered_map<GeoOffset, std::size_t> _primOf;
    const GeoAttribute* _density = nullptr;
    GeoAttribClassEnum _densityClass = eGeoAttribClassPoint;
    const GeoAttribute* _uv = nullptr;
    GeoAttribClassEnum _uvClass = eGeoAttribClassVertex;
    const GeoAttribute* _normals = nullptr;
    GeoAttribClassEnum _normalClass = eGeoAttribClassVertex;
    double _halfDiagonal = 0.;
};

double
Scatter::cornerDensity(GeoOffset vertex,
                       GeoOffset point,
                       GeoOffset primitive) const
{
    if (!_density) {
        return 1.;
    }
    const double v = readFirst(*_density, classOffset(_densityClass, vertex, point, primitive));

    return (v > 0.) ? v : 0.;
}

Vec2
Scatter::cornerUV(GeoOffset vertex,
                  GeoOffset point) const
{
    if (!_uv) {
        return { 0., 0. };
    }
    std::array<double, 64> values {};
    const std::size_t n = (std::size_t)std::clamp(_uv->tupleSize(), 1, 64);
    geoReadNumeric(*_uv, (_uvClass == eGeoAttribClassVertex) ? (std::size_t)vertex : (std::size_t)point, std::span<double>(values.data(), n));

    return { values[0], values[1] };
}

Vec2
Scatter::triangleUV(const Triangle& t,
                    const std::array<double, 3>& w) const
{
    Vec2 uv { 0., 0. };
    for (std::size_t c = 0; c < 3; ++c) {
        const Vec2 corner = cornerUV(t.vertices[c], t.points[c]);
        uv[0] += w[c] * corner[0];
        uv[1] += w[c] * corner[1];
    }

    return uv;
}

double
Scatter::textureAt(const Vec2& uv) const
{
    if (!_texture) {
        return 1.;
    }
    // The texture repeats outside the unit square, as the copies of a tiled layout share it.
    auto wrap = [](double x) {
        return ((x < 0.) || (x > 1.)) ? x - std::floor(x) : x;
    };
    const double v = _texture->sample(wrap(uv[0]), wrap(uv[1]), 0);

    return (v > 0.) ? v : 0.;
}

double
Scatter::triangleValue(const Triangle& t,
                       const std::array<double, 3>& w) const
{
    double value = 1.;
    if (_density) {
        value = 0.;
        for (std::size_t c = 0; c < 3; ++c) {
            value += w[c] * cornerDensity(t.vertices[c], t.points[c], t.primitive);
        }
    }
    if (usesTexture()) {
        value *= textureAt(triangleUV(t, w));
    }

    return value;
}

CurvePoint
Scatter::curvePoint(const CurveEntry& curve,
                    double u) const
{
    const GeoCurveSample sample = curve.arc->atParameter(u);
    const GeoOffset primitive = _prims[curve.prim].primitive;
    const GeoVertexRange range = _input.primitiveVertices(primitive);
    CurvePoint out;
    out.vertices = { range.start + sample.a, range.start + sample.b };
    out.points = { _input.vertexPoint(out.vertices[0]), _input.vertexPoint(out.vertices[1]) };
    out.t = sample.t;
    out.position = sample.position;

    return out;
}

double
Scatter::curveValue(const CurveEntry& curve,
                    double u) const
{
    if (!_density && !usesTexture()) {
        return 1.;
    }
    const CurvePoint c = curvePoint(curve, u);
    const GeoOffset primitive = _prims[curve.prim].primitive;
    double value = 1.;
    if (_density) {
        value = (1. - c.t) * cornerDensity(c.vertices[0], c.points[0], primitive) + c.t * cornerDensity(c.vertices[1], c.points[1], primitive);
    }
    if (usesTexture()) {
        const Vec2 a = cornerUV(c.vertices[0], c.points[0]);
        const Vec2 b = cornerUV(c.vertices[1], c.points[1]);
        value *= textureAt({ (1. - c.t) * a[0] + c.t * b[0], (1. - c.t) * a[1] + c.t * b[1] });
    }

    return value;
}

Vec3
Scatter::triangleNormal(const Triangle& t,
                        const std::array<double, 3>& w) const
{
    if (_normals) {
        Vec3 n { 0., 0., 0. };
        for (std::size_t c = 0; c < 3; ++c) {
            std::array<double, 64> values {};
            const std::size_t count = (std::size_t)std::clamp(_normals->tupleSize(), 1, 64);
            geoReadNumeric(*_normals, (_normalClass == eGeoAttribClassVertex) ? (std::size_t)t.vertices[c] : (std::size_t)t.points[c],
                           std::span<double>(values.data(), count));
            for (std::size_t k = 0; k < 3; ++k) {
                n[k] += w[c] * values[k];
            }
        }
        const double l = length(n);
        if (l > 0.) {
            return { n[0] / l, n[1] / l, n[2] / l };
        }
    }
    const Vec3 n = cross(sub(t.p[1], t.p[0]), sub(t.p[2], t.p[0]));
    const double l = length(n);

    return (l > 0.) ? Vec3 { n[0] / l, n[1] / l, n[2] / l } : Vec3 { 0., 0., 0. };
}

double
Scatter::uvArea(const Triangle& t) const
{
    const Vec2 a = cornerUV(t.vertices[0], t.points[0]);
    const Vec2 b = cornerUV(t.vertices[1], t.points[1]);
    const Vec2 c = cornerUV(t.vertices[2], t.points[2]);

    return 0.5 * std::abs(cross2({ b[0] - a[0], b[1] - a[1] }, { c[0] - a[0], c[1] - a[1] }));
}

double
Scatter::relaxCap(bool textureSpace) const
{
    if (_params.useMaxRelaxRadius) {
        return std::max(0., _params.maxRelaxRadius);
    }

    return textureSpace ? 1. : _halfDiagonal;
}

double
Scatter::radiusFor(double density,
                   bool curve,
                   double cap) const
{
    if (!(_params.scaleRadiiBy > 0.)) {
        return 0.;
    }
    if (!(density > 0.)) {
        return cap;
    }
    const double r = _params.scaleRadiiBy * (curve ? kCurveRadius / density : kSurfaceRadius / std::sqrt(density));

    return std::min(r, cap);
}

double
voxelMeasureAt(const openvdb::math::Transform& transform,
               const openvdb::Vec3d& index,
               int flatAxis)
{
    const openvdb::Vec3d origin = transform.indexToWorld(index);
    std::array<openvdb::Vec3d, 3> edge;
    for (int a = 0; a < 3; ++a) {
        openvdb::Vec3d step = index;
        step[a] += 1.;
        edge[(std::size_t)a] = transform.indexToWorld(step) - origin;
    }
    if (flatAxis >= 0) {
        return edge[(std::size_t)((flatAxis + 1) % 3)].cross(edge[(std::size_t)((flatAxis + 2) % 3)]).length();
    }

    return std::abs(edge[0].dot(edge[1].cross(edge[2])));
}

// The voxel a fraction of the way through the box, x fastest.
openvdb::Coord
voxelAt(const openvdb::CoordBBox& box,
        double fraction)
{
    const openvdb::Coord dim = box.dim();
    const std::uint64_t cells = box.volume();
    const std::uint64_t n = std::min<std::uint64_t>(cells - 1, (std::uint64_t)(std::max(0., fraction) * (double)cells));
    const std::uint64_t dx = (std::uint64_t)dim.x();
    const std::uint64_t dy = (std::uint64_t)dim.y();

    return box.min().offsetBy((int)(n % dx), (int)((n / dx) % dy), (int)(n / (dx * dy)));
}

std::uint64_t
voxelKey(std::uint64_t seedKey,
         const openvdb::CoordBBox& box)
{
    std::uint64_t key = mix64(seedKey ^ kStreamVoxel);
    for (int a = 0; a < 3; ++a) {
        key = mix64(key ^ (std::uint64_t)(std::int64_t)box.min()[a]);
    }

    return mix64(key ^ (std::uint64_t)box.dim().x());
}

double
Scatter::itemMeasure(const VolumeEntry& volume,
                     const openvdb::CoordBBox& box) const
{
    const double voxels = (double)box.volume();
    if (volume.voxelMeasure >= 0.) {
        return voxels * volume.voxelMeasure;
    }

    return voxels * voxelMeasureAt(volume.grid->transform(), box.getCenter(), volume.flatAxis);
}

double
Scatter::volumeValue(const VolumeEntry& volume,
                     const std::array<double, 3>& index) const
{
    double field = 0.;
    volume.reader->sample(openvdb::Vec3d(index[0], index[1], index[2]), &field);

    return (field > 0.) ? volume.attribute * field : 0.;
}

std::array<double, 3>
Scatter::placeInVoxel(const VolumeEntry& volume,
                      const openvdb::Coord& voxel,
                      std::mt19937_64& rng) const
{
    // The trilinear field inside a voxel blends its 3x3x3 neighbourhood, so their largest value bounds it.
    double maximum = 0.;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                double value = 0.;
                volume.reader->at(voxel.offsetBy(dx, dy, dz), &value);
                maximum = std::max(maximum, value);
            }
        }
    }
    maximum *= volume.attribute;
    const std::array<double, 3> centre { (double)voxel.x(), (double)voxel.y(), (double)voxel.z() };
    std::array<double, 3> best = centre;
    double bestValue = -1.;
    for (int attempt = 0; attempt < kRejectionTries; ++attempt) {
        std::array<double, 3> p = centre;
        for (int a = 0; a < 3; ++a) {
            const double offset = unitRandom(rng) - 0.5;
            if (a != volume.flatAxis) {
                p[(std::size_t)a] += offset;
            }
        }
        if (!(maximum > 0.)) {
            return p;
        }
        const double value = volumeValue(volume, p);
        if (value > bestValue) {
            best = p;
            bestValue = value;
        }
        if (unitRandom(rng) * maximum < value) {
            return p;
        }
    }

    return best;
}

Vec3
Scatter::volumePosition(const VolumeEntry& volume,
                        const std::array<double, 3>& index) const
{
    const openvdb::Vec3d p = volume.reader->indexToWorld(openvdb::Vec3d(index[0], index[1], index[2]));

    return { p[0], p[1], p[2] };
}

double
Scatter::volumeRadiusFor(double density,
                         bool flat,
                         double cap) const
{
    if (!(_params.scaleRadiiBy > 0.)) {
        return 0.;
    }
    if (!(density > 0.)) {
        return cap;
    }
    const double r = _params.scaleRadiiBy * (flat ? kSurfaceRadius / std::sqrt(density) : kVolumeRadius / std::cbrt(density));

    return std::min(r, cap);
}

bool
Scatter::prepare(std::string* error)
{
    if (!geoSelectGroupAs(_input, _params.group, eGeoSelectionClassPrimitives, &_selected, error)) {
        return false;
    }
    const GeoScatterGenerateEnum mode = _params.generate;
    const bool projection = mode == eGeoScatterGenerateOnProjectionPlane;
    const bool textureSpace = mode == eGeoScatterGenerateInTextureSpace;

    const bool perPrimitive = mode == eGeoScatterGenerateCountPerPrimitive;
    if (_params.useDensityAttribute && !projection && !perPrimitive) {
        _density = findNumeric(_input, _params.densityAttribute,
                               { eGeoAttribClassVertex, eGeoAttribClassPoint, eGeoAttribClassPrimitive, eGeoAttribClassDetail }, 1, &_densityClass);
        if (!_density) {
            *error = "GeoScatter: the input has no numeric attribute \"" + _params.densityAttribute + "\" for Density Attribute.";

            return false;
        }
    }
    const bool needUV = textureSpace || usesTexture() || (_params.outputRadiusAndDensityInTextureSpace && !projection);
    if (needUV) {
        _uv = findNumeric(_input, _params.uvAttribute, { eGeoAttribClassVertex, eGeoAttribClassPoint }, 2, &_uvClass);
        if (!_uv) {
            *error = "GeoScatter: the input has no vertex or point attribute \"" + _params.uvAttribute + "\" for UV Attribute.";

            return false;
        }
    }
    if (!_params.useGeometricNormals) {
        _normals = findNumeric(_input, "N", { eGeoAttribClassVertex, eGeoAttribClassPoint }, 3, &_normalClass);
    }
    if (_texture) {
        double sum = 0.;
        for (float v : _texture->values) {
            const double value = (v > 0.f) ? (double)v : 0.;
            _textureMax = std::max(_textureMax, value);
            sum += value;
        }
        _textureMean = _texture->values.empty() ? 0. : sum / (double)_texture->values.size();
    }

    PrimValue seeds;
    const bool primSeeds = usesPrimitiveSeeds();
    if (primSeeds) {
        GeoAttribClassEnum cls = eGeoAttribClassPrimitive;
        seeds.attribute = findNumeric(_input, _params.primitiveSeedAttribute, { eGeoAttribClassPrimitive }, 1, &cls);
        if (!seeds.attribute) {
            *error = "GeoScatter: the input has no numeric primitive attribute \"" + _params.primitiveSeedAttribute + "\" for Primitive Seed Attribute.";

            return false;
        }
    }

    const GeoSurfaceSampler sampler(_input, &_selected);
    _triangles = sampler.triangles();
    _triangleArea = sampler.areas();
    Vec3 lo { std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() };
    Vec3 hi { -lo[0], -lo[1], -lo[2] };
    auto grow = [&lo, &hi](const Vec3& p) {
        for (std::size_t k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], p[k]);
            hi[k] = std::max(hi[k], p[k]);
        }
    };
    for (std::size_t i = 0; i < _triangles.size(); ++i) {
        const Triangle& t = _triangles[i];
        if (_prims.empty() || (_prims.back().curve) || (_prims.back().primitive != t.primitive)) {
            PrimEntry entry;
            entry.primitive = t.primitive;
            entry.index = t.primitiveIndex;
            entry.first = i;
            _primOf[t.primitive] = _prims.size();
            _prims.push_back(entry);
        }
        _prims.back().count += 1;
        _prims.back().measure += _triangleArea[i];
        _trianglePrim.push_back(_prims.size() - 1);
        for (const Vec3& p : t.p) {
            grow(p);
        }
    }
    if (!projection && !textureSpace) {
        _input.primitiveMap().forEachLive([&](GeoIndex index,
                                              GeoOffset primitive) {
            if (!_selected[(std::size_t)primitive]) {
                return;
            }
            const GeoPrimitiveTypeEnum type = _input.primitiveType(primitive);
            if ((type != eGeoPrimitivePolyline) && (type != eGeoPrimitiveBezierCurve)) {
                return;
            }
            std::unique_ptr<GeoCurveArc> arc = std::make_unique<GeoCurveArc>(_input, primitive, false);
            if (!arc->valid() || !(arc->length() > 0.)) {
                return;
            }
            PrimEntry entry;
            entry.primitive = primitive;
            entry.index = index;
            entry.curve = true;
            entry.first = _curves.size();
            entry.count = 1;
            entry.measure = arc->length();
            const GeoVertexRange range = _input.primitiveVertices(primitive);
            for (GeoOffset v = 0; v < range.count; ++v) {
                grow(_input.pointPosition(_input.vertexPoint(range.start + v)));
            }
            CurveEntry curve;
            curve.arc = std::move(arc);
            curve.prim = _prims.size();
            _primOf[primitive] = _prims.size();
            _prims.push_back(entry);
            _curves.push_back(std::move(curve));
        });
    }
    if (!projection && !textureSpace) {
        bool stopped = false;
        _input.primitiveMap().forEachLive([&](GeoIndex index,
                                              GeoOffset primitive) {
            if (stopped || !_selected[(std::size_t)primitive] || (_input.primitiveType(primitive) != eGeoPrimitiveVDB)) {
                return;
            }
            const GeoVDBGridBaseConstPtr& grid = geoVDBGrid(_input, primitive);
            if (!grid || !geoVDBIsFloatScalarGrid(*grid)) {
                ++_skippedVolumes;

                return;
            }
            VolumeEntry volume;
            volume.grid = grid;
            volume.reader = geoMakeVDBReader(*grid);
            volume.prim = _prims.size();
            const GeoVertexRange range = _input.primitiveVertices(primitive);
            volume.vertex = range.start;
            volume.point = _input.vertexPoint(range.start);
            if (_params.useAreaFor2DVolumes) {
                const openvdb::Coord dim = grid->evalActiveVoxelDim();
                for (int a = 0; (a < 3) && (volume.flatAxis < 0); ++a) {
                    if (dim[a] == 1) {
                        volume.flatAxis = a;
                    }
                }
            }
            if (grid->transform().isLinear()) {
                volume.voxelMeasure = voxelMeasureAt(grid->transform(), openvdb::Vec3d(0., 0., 0.), volume.flatAxis);
            }
            volume.attribute = cornerDensity(volume.vertex, volume.point, primitive);
            PrimEntry entry;
            entry.primitive = primitive;
            entry.index = index;
            entry.volume = true;
            entry.first = _volumes.size();
            entry.count = 1;
            long long visited = 0;
            geoVDBForEachActiveValue(*grid, [&](const openvdb::CoordBBox& box, double value) {
                if (((++visited % kAbortStride) == 0) && aborted()) {
                    stopped = true;

                    return false;
                }
                const double measure = itemMeasure(volume, box);
                entry.measure += measure;
                const double weight = value * measure;
                if ((value > 0.) && (weight > 0.)) {
                    volume.integral += weight;
                }

                return true;
            });
            entry.weight = volume.integral * volume.attribute;
            if (entry.measure > 0.) {
                const GeoBounds bounds = geoVDBBounds(_input, primitive);
                grow(bounds.min);
                grow(bounds.max);
            }
            _primOf[primitive] = _prims.size();
            _prims.push_back(entry);
            _volumes.push_back(std::move(volume));
        });
        if (stopped) {
            *error = kAbortedMessage;

            return false;
        }
    }
    _halfDiagonal = (lo[0] <= hi[0]) ? 0.5 * length(sub(hi, lo)) : 0.;

    // A fixed spread of points over a triangle averages a density texture across it.
    static const std::array<std::array<double, 3>, 10> kSpread = [] {
        std::array<std::array<double, 3>, 10> spread {};
        std::size_t n = 0;
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; i + j < 4; ++j) {
                const double a = ((double)i + 0.25) / 4.;
                const double b = ((double)j + 0.25) / 4.;
                spread[n++] = { 1. - a - b, a, b };
            }
        }

        return spread;
    }();
    _triangleWeight.resize(_triangles.size());
    _triangleMax.resize(_triangles.size());
    for (std::size_t i = 0; i < _triangles.size(); ++i) {
        const Triangle& t = _triangles[i];
        double mean = 1.;
        double maximum = 1.;
        if (_density) {
            mean = 0.;
            maximum = 0.;
            for (std::size_t c = 0; c < 3; ++c) {
                const double d = cornerDensity(t.vertices[c], t.points[c], t.primitive);
                mean += d / 3.;
                maximum = std::max(maximum, d);
            }
        }
        if (usesTexture()) {
            mean = 0.;
            for (const std::array<double, 3>& w : kSpread) {
                mean += triangleValue(t, w) / (double)kSpread.size();
            }
            maximum *= _textureMax;
        }
        _triangleWeight[i] = _triangleArea[i] * mean;
        _triangleMax[i] = maximum;
        _prims[_trianglePrim[i]].weight += _triangleWeight[i];
    }
    for (CurveEntry& curve : _curves) {
        const double end = curve.arc->parameterEnd();
        const int steps = std::max(1, (int)std::llround(end) * kCurveStepsPerSpan);
        curve.parameters.reserve((std::size_t)steps + 1);
        curve.integral.reserve((std::size_t)steps + 1);
        curve.parameters.push_back(0.);
        curve.integral.push_back(0.);
        double previous = 0.;
        for (int s = 1; s <= steps; ++s) {
            const double u = end * (double)s / (double)steps;
            const double at = curve.arc->lengthAtParameter(u);
            const double mid = end * ((double)s - 0.5) / (double)steps;
            curve.parameters.push_back(u);
            curve.integral.push_back(curve.integral.back() + (at - previous) * curveValue(curve, mid));
            previous = at;
        }
        _prims[curve.prim].weight = curve.integral.back();
    }
    for (PrimEntry& prim : _prims) {
        prim.seedKey = primSeeds ? (std::uint64_t)std::llround(seeds.at(prim.primitive)) : (std::uint64_t)prim.index;
    }

    return true;
} // Scatter::prepare

bool
Scatter::generate(std::vector<Sample>& samples,
                  std::string* error,
                  std::string* warning)
{
    switch (_params.generate) {
    case eGeoScatterGenerateInTextureSpace:
        return generateTextureSpace(samples, error, warning);
    case eGeoScatterGenerateOnProjectionPlane:
        return generateProjection(samples, error, warning);
    case eGeoScatterGenerateByDensity:
    case eGeoScatterGenerateCountPerPrimitive:
    default:
        return generateSurface(samples, error, warning);
    }
}

std::string
limitWarning(long long limit,
             long long wanted)
{
    return "Max Point Limit stopped the scatter at " + std::to_string(limit) + " points; it would have made " + std::to_string(wanted) + ".";
}

void
addWarning(std::string* warning,
           const std::string& text)
{
    if (warning) {
        *warning += (warning->empty() ? "" : " ") + text;
    }
}

bool
Scatter::generateSurface(std::vector<Sample>& samples,
                         std::string* error,
                         std::string* warning)
{
    const bool perPrimitive = _params.generate == eGeoScatterGenerateCountPerPrimitive;
    const bool force = !perPrimitive && _params.forceTotalCount && !voxelsIndependently();
    const std::size_t primCount = _prims.size();

    std::vector<double> factor(primCount, 1.);
    if (!perPrimitive && _params.overridePrimArea) {
        PrimValue area;
        if (!resolvePrimValue(_input, _params.primArea, "Prim Area", &area, error)) {
            return false;
        }
        for (std::size_t i = 0; i < primCount; ++i) {
            factor[i] = (_prims[i].measure > 0.) ? std::max(0., area.at(_prims[i].primitive)) / _prims[i].measure : 0.;
        }
    }
    PrimValue perPrimCount;
    if (perPrimitive && !resolvePrimValue(_input, _params.countPerPrimAttribute, "Count Per Prim Attribute", &perPrimCount, error)) {
        return false;
    }

    auto primStream = [this](std::size_t i) {
        return makeStream(_params.globalSeed, mix64(_prims[i].seedKey));
    };
    std::vector<long long> counts(primCount, 0);
    if (perPrimitive) {
        for (std::size_t i = 0; i < primCount; ++i) {
            const double v = perPrimCount.at(_prims[i].primitive);
            counts[i] = (v > 0.) ? std::llround(v) : 0;
            _prims[i].expected = (double)counts[i];
        }
    } else if (force) {
        std::vector<double> cumulative(primCount);
        double total = 0.;
        for (std::size_t i = 0; i < primCount; ++i) {
            total += _prims[i].weight * factor[i];
            cumulative[i] = total;
        }
        const long long wanted = std::max(0, _params.totalCount);
        if ((total > 0.) && (wanted > 0)) {
            for (std::size_t i = 0; i < primCount; ++i) {
                _prims[i].expected = (double)wanted * _prims[i].weight * factor[i] / total;
            }
            // Stratifying the weighted pick spreads the exact total more evenly than independent picks.
            std::mt19937_64 rng = makeStream(_params.globalSeed, kStreamTotalCount);
            for (long long k = 0; k < wanted; ++k) {
                const double pick = ((double)k + unitRandom(rng)) / (double)wanted * total;
                std::size_t i = (std::size_t)(std::upper_bound(cumulative.begin(), cumulative.end(), pick) - cumulative.begin());
                i = std::min(i, primCount - 1);
                while ((i > 0) && (_prims[i].weight * factor[i] <= 0.)) {
                    --i;
                }
                ++counts[i];
            }
        }
    } else {
        const double scale = std::max(0., _params.densityScale);
        for (std::size_t i = 0; i < primCount; ++i) {
            _prims[i].expected = scale * _prims[i].weight * factor[i];
            if (_prims[i].volume && voxelsIndependently()) {
                VolumeEntry& volume = _volumes[_prims[i].first];
                volume.independentScale = scale * factor[i];
                if (!scatterIndependent(_prims[i], 0, nullptr, &volume.independentCount)) {
                    *error = kAbortedMessage;

                    return false;
                }
                counts[i] = volume.independentCount;
                continue;
            }
            std::mt19937_64 rng = primStream(i);
            counts[i] = stochasticRound(_prims[i].expected, rng);
        }
    }

    long long total = 0;
    for (long long c : counts) {
        total += c;
    }
    const long long limit = std::max(0, _params.maxPointLimit);
    if (_params.useMaxPointLimit && (total > limit)) {
        if (warning) {
            *warning = limitWarning(limit, total);
        }
        const double ratio = (double)limit / (double)total;
        std::vector<std::pair<double, std::size_t>> remainders;
        long long kept = 0;
        for (std::size_t i = 0; i < primCount; ++i) {
            const double scaled = (double)counts[i] * ratio;
            const long long whole = (long long)std::floor(scaled);
            remainders.emplace_back(scaled - (double)whole, i);
            counts[i] = whole;
            kept += whole;
            _prims[i].expected *= ratio;
        }
        std::stable_sort(remainders.begin(), remainders.end(), [](const std::pair<double, std::size_t>& a, const std::pair<double, std::size_t>& b) {
            return a.first > b.first;
        });
        for (std::size_t r = 0; (r < remainders.size()) && (kept < limit); ++r, ++kept) {
            ++counts[remainders[r].second];
        }
        total = limit;
    }

    samples.reserve((std::size_t)total);
    for (std::size_t i = 0; i < primCount; ++i) {
        const long long count = counts[i];
        if (count <= 0) {
            continue;
        }
        if (aborted()) {
            *error = kAbortedMessage;

            return false;
        }
        const PrimEntry& prim = _prims[i];
        std::mt19937_64 rng = primStream(i);
        if (!force && !perPrimitive) {
            // The first draw of the stream decided the count.
            (void)unitRandom(rng);
        }
        if (prim.volume) {
            const bool made = voxelsIndependently() ? scatterIndependent(prim, count, &samples, nullptr) : generateVolume(prim, count, rng, samples);
            if (!made) {
                *error = kAbortedMessage;

                return false;
            }
            continue;
        }
        const bool weighted = prim.weight > 0.;
        const double perUnit = weighted ? prim.expected / prim.weight : 0.;
        if (prim.curve) {
            const CurveEntry& curve = _curves[prim.first];
            for (long long k = 0; k < count; ++k) {
                Sample s;
                s.curve = true;
                s.element = prim.first;
                const double pick = ((double)k + unitRandom(rng)) / (double)count;
                if (weighted) {
                    const double target = pick * curve.integral.back();
                    std::size_t j = (std::size_t)(std::upper_bound(curve.integral.begin(), curve.integral.end(), target) - curve.integral.begin());
                    j = std::clamp<std::size_t>(j, 1, curve.integral.size() - 1);
                    const double span = curve.integral[j] - curve.integral[j - 1];
                    const double f = (span > 0.) ? (target - curve.integral[j - 1]) / span : 0.;
                    s.w[0] = curve.parameters[j - 1] + f * (curve.parameters[j] - curve.parameters[j - 1]);
                } else {
                    s.w[0] = curve.arc->parameterAtLength(pick * curve.arc->length());
                }
                s.density = perUnit * curveValue(curve, s.w[0]);
                samples.push_back(s);
            }
            continue;
        }
        std::vector<double> cumulative(prim.count);
        double sum = 0.;
        for (std::size_t j = 0; j < prim.count; ++j) {
            sum += weighted ? _triangleWeight[prim.first + j] : _triangleArea[prim.first + j];
            cumulative[j] = sum;
        }
        for (long long k = 0; k < count; ++k) {
            const double pick = ((double)k + unitRandom(rng)) / (double)count * sum;
            std::size_t j = (std::size_t)(std::upper_bound(cumulative.begin(), cumulative.end(), pick) - cumulative.begin());
            j = std::min(j, prim.count - 1);
            const std::size_t triangle = prim.first + j;
            const Triangle& t = _triangles[triangle];
            const double maximum = _triangleMax[triangle];
            std::array<double, 3> best { 1. / 3., 1. / 3., 1. / 3. };
            double bestValue = -1.;
            for (int attempt = 0; attempt < kRejectionTries; ++attempt) {
                const double a = unitRandom(rng);
                const double b = unitRandom(rng);
                const std::array<double, 3> w = GeoSurfaceSampler::uniformBarycentric(a, b);
                if (!weighted || !(maximum > 0.) || (!_density && !usesTexture())) {
                    best = w;
                    break;
                }
                const double value = triangleValue(t, w);
                if (value > bestValue) {
                    best = w;
                    bestValue = value;
                }
                if (unitRandom(rng) * maximum < value) {
                    best = w;
                    break;
                }
            }
            Sample s;
            s.element = triangle;
            s.w = best;
            s.density = perUnit * triangleValue(t, best);
            samples.push_back(s);
        }
    }

    const double cap = relaxCap(false);
    auto primOf = [this](const Sample& s) -> const PrimEntry& {
        if (s.volume) {
            return _prims[_volumes[s.element].prim];
        }

        return s.curve ? _prims[_curves[s.element].prim] : _prims[_trianglePrim[s.element]];
    };
    // A point at a spot of zero density, which an exact count or the fallback of the rejection
    // tries can give, takes its primitive's mean density so it does not get the largest radius.
    auto radiusOf = [&](const Sample& s) {
        double density = s.density;
        if (!(density > 0.)) {
            const PrimEntry& prim = primOf(s);
            density = (prim.measure > 0.) ? prim.expected / prim.measure : std::numeric_limits<double>::infinity();
        }
        if (s.volume) {
            return volumeRadiusFor(density, _volumes[s.element].flatAxis >= 0, cap);
        }

        return radiusFor(density, s.curve, cap);
    };
    for (Sample& s : samples) {
        s.radius = radiusOf(s);
    }
    if (_params.relaxPoints && (_params.relaxIterations > 0)) {
        relaxSurface(samples, perPrimitive || usesPrimitiveSeeds());
        relaxCurves(samples);
        relaxVolumes(samples);
        if (aborted()) {
            *error = kAbortedMessage;

            return false;
        }
        for (Sample& s : samples) {
            const PrimEntry& prim = primOf(s);
            const double perUnit = (prim.weight > 0.) ? prim.expected / prim.weight : 0.;
            if (s.volume) {
                s.density = perUnit * volumeValue(_volumes[s.element], s.w);
            } else {
                s.density = perUnit * (s.curve ? curveValue(_curves[s.element], s.w[0]) : triangleValue(_triangles[s.element], s.w));
            }
            s.radius = radiusOf(s);
        }
    }
    order(samples);
    if (_skippedVolumes > 0) {
        addWarning(warning, std::to_string(_skippedVolumes) + " selected volume(s) hold neither float nor double values and got no points.");
    }

    return true;
} // Scatter::generateSurface

void
Scatter::relaxSurface(std::vector<Sample>& samples,
                      bool samePrimOnly) const
{
    std::vector<std::size_t> moving;
    double maxRadius = 0.;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        if (!samples[i].curve && !samples[i].volume && (samples[i].radius > 0.)) {
            moving.push_back(i);
            maxRadius = std::max(maxRadius, samples[i].radius);
        }
    }
    if ((moving.size() < 2) || !(maxRadius > 0.)) {
        return;
    }
    // Each triangle and the triangles sharing a corner with it: where a relaxed point may move to.
    std::unordered_map<GeoOffset, std::vector<std::size_t>> trianglesOfPoint;
    for (std::size_t i = 0; i < _triangles.size(); ++i) {
        for (GeoOffset p : _triangles[i].points) {
            std::vector<std::size_t>& list = trianglesOfPoint[p];
            if (list.empty() || (list.back() != i)) {
                list.push_back(i);
            }
        }
    }
    std::unordered_map<std::size_t, std::vector<std::size_t>> neighbours;
    auto neighboursOf = [&](std::size_t triangle) -> const std::vector<std::size_t>& {
        auto found = neighbours.find(triangle);
        if (found != neighbours.end()) {
            return found->second;
        }
        std::set<std::size_t> unique;
        for (GeoOffset p : _triangles[triangle].points) {
            for (std::size_t other : trianglesOfPoint[p]) {
                if ((other != triangle) && (!samePrimOnly || (_trianglePrim[other] == _trianglePrim[triangle]))) {
                    unique.insert(other);
                }
            }
        }

        return neighbours.emplace(triangle, std::vector<std::size_t>(unique.begin(), unique.end())).first->second;
    };

    const double inverseCell = 1. / (2. * maxRadius);
    auto cellOf = [inverseCell](const Vec3& p) {
        return std::array<std::int64_t, 3> { (std::int64_t)std::floor(p[0] * inverseCell),
                                             (std::int64_t)std::floor(p[1] * inverseCell),
                                             (std::int64_t)std::floor(p[2] * inverseCell) };
    };
    auto key = [](std::int64_t x,
                  std::int64_t y,
                  std::int64_t z) {
        return (std::uint64_t)(x * 73856093) ^ (std::uint64_t)(y * 19349663) ^ (std::uint64_t)(z * 83492791);
    };
    std::vector<Vec3> positions(moving.size());
    std::vector<Vec3> moves(moving.size());
    for (int it = 0; it < _params.relaxIterations; ++it) {
        if (aborted()) {
            return;
        }
        std::unordered_map<std::uint64_t, std::vector<std::size_t>> grid;
        grid.reserve(moving.size());
        for (std::size_t m = 0; m < moving.size(); ++m) {
            const Sample& s = samples[moving[m]];
            positions[m] = GeoSurfaceSampler::position(_triangles[s.element], s.w);
            const std::array<std::int64_t, 3> c = cellOf(positions[m]);
            grid[key(c[0], c[1], c[2])].push_back(m);
        }
        for (std::size_t m = 0; m < moving.size(); ++m) {
            const Sample& s = samples[moving[m]];
            Vec3 move = { 0., 0., 0. };
            const std::array<std::int64_t, 3> c = cellOf(positions[m]);
            for (std::int64_t dx = -1; dx <= 1; ++dx) {
                for (std::int64_t dy = -1; dy <= 1; ++dy) {
                    for (std::int64_t dz = -1; dz <= 1; ++dz) {
                        const auto found = grid.find(key(c[0] + dx, c[1] + dy, c[2] + dz));
                        if (found == grid.end()) {
                            continue;
                        }
                        for (std::size_t o : found->second) {
                            if (o == m) {
                                continue;
                            }
                            if (samePrimOnly && (_trianglePrim[samples[moving[o]].element] != _trianglePrim[s.element])) {
                                continue;
                            }
                            const Vec3 d = sub(positions[m], positions[o]);
                            const double distance = length(d);
                            const double reach = s.radius + samples[moving[o]].radius;
                            if ((distance <= 0.) || (distance >= reach)) {
                                continue;
                            }
                            const double push = 0.5 * (reach - distance) / distance;
                            for (std::size_t k = 0; k < 3; ++k) {
                                move[k] += push * d[k];
                            }
                        }
                    }
                }
            }
            const Vec3 n = triangleNormal(_triangles[s.element], s.w);
            const double along = dot(move, n);
            for (std::size_t k = 0; k < 3; ++k) {
                moves[m][k] = move[k] - along * n[k];
            }
        }
        for (std::size_t m = 0; m < moving.size(); ++m) {
            Sample& s = samples[moving[m]];
            const Vec3 target = { positions[m][0] + kDamping * moves[m][0], positions[m][1] + kDamping * moves[m][1],
                                  positions[m][2] + kDamping * moves[m][2] };
            std::size_t bestTriangle = s.element;
            std::array<double, 3> bestW = closestBarycentric(_triangles[s.element], target);
            const Vec3 onOwn = GeoSurfaceSampler::position(_triangles[s.element], bestW);
            double bestDistance = dot(sub(onOwn, target), sub(onOwn, target));
            for (std::size_t other : neighboursOf(s.element)) {
                const std::array<double, 3> w = closestBarycentric(_triangles[other], target);
                const Vec3 p = GeoSurfaceSampler::position(_triangles[other], w);
                const double distance = dot(sub(p, target), sub(p, target));
                if (distance < bestDistance) {
                    bestDistance = distance;
                    bestTriangle = other;
                    bestW = w;
                }
            }
            s.element = bestTriangle;
            s.w = bestW;
        }
    }
} // Scatter::relaxSurface

void
Scatter::relaxCurves(std::vector<Sample>& samples) const
{
    std::vector<std::vector<std::size_t>> onCurve(_curves.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        if (samples[i].curve && (samples[i].radius > 0.)) {
            onCurve[samples[i].element].push_back(i);
        }
    }
    for (std::size_t c = 0; c < _curves.size(); ++c) {
        std::vector<std::size_t>& members = onCurve[c];
        const std::size_t n = members.size();
        if (n < 2) {
            continue;
        }
        const GeoCurveArc& arc = *_curves[c].arc;
        const double total = arc.length();
        const bool wraps = arc.wraps();
        double maxRadius = 0.;
        std::vector<double> s(n);
        for (std::size_t i = 0; i < n; ++i) {
            s[i] = arc.lengthAtParameter(samples[members[i]].w[0]);
            maxRadius = std::max(maxRadius, samples[members[i]].radius);
        }
        std::vector<std::size_t> sorted(n);
        std::vector<double> moves(n);
        for (int it = 0; it < _params.relaxIterations; ++it) {
            for (std::size_t i = 0; i < n; ++i) {
                sorted[i] = i;
            }
            std::sort(sorted.begin(), sorted.end(), [&s](std::size_t a, std::size_t b) {
                return s[a] < s[b];
            });
            std::fill(moves.begin(), moves.end(), 0.);
            for (std::size_t a = 0; a < n; ++a) {
                const std::size_t i = sorted[a];
                const double ri = samples[members[i]].radius;
                for (std::size_t step = 1; step < n; ++step) {
                    const std::size_t b = a + step;
                    if ((b >= n) && !wraps) {
                        break;
                    }
                    const std::size_t j = sorted[b % n];
                    const double gap = s[j] - s[i] + ((b >= n) ? total : 0.);
                    if (gap >= ri + maxRadius) {
                        break;
                    }
                    const double reach = ri + samples[members[j]].radius;
                    if (gap < reach) {
                        const double push = 0.5 * (reach - gap);
                        moves[i] -= push;
                        moves[j] += push;
                    }
                }
            }
            for (std::size_t i = 0; i < n; ++i) {
                double v = s[i] + 2. * kDamping * moves[i];
                if (wraps && (total > 0.)) {
                    v -= total * std::floor(v / total);
                } else {
                    v = std::clamp(v, 0., total);
                }
                s[i] = v;
            }
        }
        for (std::size_t i = 0; i < n; ++i) {
            samples[members[i]].w[0] = arc.parameterAtLength(s[i]);
        }
    }
} // Scatter::relaxCurves

bool
Scatter::generateVolume(const PrimEntry& prim,
                        long long count,
                        std::mt19937_64& rng,
                        std::vector<Sample>& samples) const
{
    const VolumeEntry& volume = _volumes[prim.first];
    const double total = volume.integral;
    if ((count <= 0) || !(total > 0.)) {
        return true;
    }
    const double perUnit = (prim.weight > 0.) ? prim.expected / prim.weight : 0.;
    long long made = 0;
    double pick = unitRandom(rng) / (double)count * total;
    double reached = 0.;
    openvdb::CoordBBox lastBox;
    double lastStart = 0.;
    double lastWeight = 0.;
    auto place = [&](const openvdb::CoordBBox& box,
                     double fraction) {
        Sample s;
        s.volume = true;
        s.element = prim.first;
        s.w = placeInVoxel(volume, voxelAt(box, fraction), rng);
        s.density = perUnit * volumeValue(volume, s.w);
        samples.push_back(s);
        ++made;
        pick = ((double)made + unitRandom(rng)) / (double)count * total;
    };
    long long visited = 0;
    bool stopped = false;
    // The stratified picks rise, so one walk over the active values in the order prepare() summed
    // them places every point without a table per voxel.
    geoVDBForEachActiveValue(*volume.grid, [&](const openvdb::CoordBBox& box, double value) {
        if (((++visited % kAbortStride) == 0) && aborted()) {
            stopped = true;

            return false;
        }
        const double weight = value * itemMeasure(volume, box);
        if (!(value > 0.) || !(weight > 0.)) {
            return true;
        }
        const double start = reached;
        reached += weight;
        lastBox = box;
        lastStart = start;
        lastWeight = weight;
        while ((made < count) && (pick < reached)) {
            place(box, (pick - start) / weight);
        }

        return made < count;
    });
    if (stopped) {
        return false;
    }
    while ((made < count) && (lastWeight > 0.)) {
        place(lastBox, std::min(1., (pick - lastStart) / lastWeight));
    }

    return true;
} // Scatter::generateVolume

/**
 * Each active voxel or tile rounds its own expected count from a hash of its place and draws its
 * points from its own stream, so the points of one do not depend on any other. With @p samples
 * null it only counts them into *made; otherwise it keeps an even @p keep of the counted ones.
 **/
bool
Scatter::scatterIndependent(const PrimEntry& prim,
                            long long keep,
                            std::vector<Sample>* samples,
                            long long* made) const
{
    const VolumeEntry& volume = _volumes[prim.first];
    const double perUnit = (prim.weight > 0.) ? prim.expected / prim.weight : 0.;
    const std::uint64_t total = (std::uint64_t)std::max(0ll, volume.independentCount);
    const std::uint64_t kept = (std::uint64_t)std::max(0ll, keep);
    const std::uint64_t seed = mix64((std::uint64_t)(std::int64_t)_params.globalSeed);
    std::uint64_t index = 0;
    long long visited = 0;
    bool stopped = false;
    geoVDBForEachActiveValue(*volume.grid, [&](const openvdb::CoordBBox& box, double value) {
        if (((++visited % kAbortStride) == 0) && aborted()) {
            stopped = true;

            return false;
        }
        const double expected = volume.independentScale * volume.attribute * value * itemMeasure(volume, box);
        if (!(value > 0.) || !(expected > 0.)) {
            return true;
        }
        const std::uint64_t key = voxelKey(prim.seedKey, box);
        const double whole = std::floor(expected);
        const double u = (double)(mix64(key ^ seed) >> 11) * (1. / 9007199254740992.);
        const std::uint64_t n = (std::uint64_t)whole + ((u < expected - whole) ? 1 : 0);
        if (!samples) {
            index += n;

            return true;
        }
        std::mt19937_64 rng = makeStream(_params.globalSeed, key);
        for (std::uint64_t j = 0; j < n; ++j, ++index) {
            if ((kept < total) && ((unsigned __int128)(index + 1) * kept / total == (unsigned __int128)index * kept / total)) {
                continue;
            }
            const openvdb::Coord voxel = voxelAt(box, unitRandom(rng));
            Sample s;
            s.volume = true;
            s.element = prim.first;
            s.w = placeInVoxel(volume, voxel, rng);
            s.density = perUnit * volumeValue(volume, s.w);
            samples->push_back(s);
        }

        return true;
    });
    if (made) {
        *made = (long long)index;
    }

    return !stopped;
} // Scatter::scatterIndependent

void
Scatter::relaxVolumes(std::vector<Sample>& samples) const
{
    std::vector<std::vector<std::size_t>> inVolume(_volumes.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        if (samples[i].volume && (samples[i].radius > 0.)) {
            inVolume[samples[i].element].push_back(i);
        }
    }
    auto key = [](std::int64_t x,
                  std::int64_t y,
                  std::int64_t z) {
        return (std::uint64_t)(x * 73856093) ^ (std::uint64_t)(y * 19349663) ^ (std::uint64_t)(z * 83492791);
    };
    for (std::size_t v = 0; v < _volumes.size(); ++v) {
        const std::vector<std::size_t>& members = inVolume[v];
        if (members.size() < 2) {
            continue;
        }
        const VolumeEntry& volume = _volumes[v];
        double maxRadius = 0.;
        for (std::size_t i : members) {
            maxRadius = std::max(maxRadius, samples[i].radius);
        }
        const double inverseCell = 1. / (2. * maxRadius);
        auto cellOf = [inverseCell](const Vec3& p) {
            return std::array<std::int64_t, 3> { (std::int64_t)std::floor(p[0] * inverseCell),
                                                 (std::int64_t)std::floor(p[1] * inverseCell),
                                                 (std::int64_t)std::floor(p[2] * inverseCell) };
        };
        std::vector<Vec3> positions(members.size());
        std::vector<Vec3> moves(members.size());
        for (int it = 0; it < _params.relaxIterations; ++it) {
            if (aborted()) {
                return;
            }
            std::unordered_map<std::uint64_t, std::vector<std::size_t>> grid;
            grid.reserve(members.size());
            for (std::size_t m = 0; m < members.size(); ++m) {
                positions[m] = volumePosition(volume, samples[members[m]].w);
                const std::array<std::int64_t, 3> c = cellOf(positions[m]);
                grid[key(c[0], c[1], c[2])].push_back(m);
            }
            for (std::size_t m = 0; m < members.size(); ++m) {
                const double radius = samples[members[m]].radius;
                Vec3 move = { 0., 0., 0. };
                const std::array<std::int64_t, 3> c = cellOf(positions[m]);
                for (std::int64_t dx = -1; dx <= 1; ++dx) {
                    for (std::int64_t dy = -1; dy <= 1; ++dy) {
                        for (std::int64_t dz = -1; dz <= 1; ++dz) {
                            const auto found = grid.find(key(c[0] + dx, c[1] + dy, c[2] + dz));
                            if (found == grid.end()) {
                                continue;
                            }
                            for (std::size_t o : found->second) {
                                if (o == m) {
                                    continue;
                                }
                                const Vec3 d = sub(positions[m], positions[o]);
                                const double distance = length(d);
                                const double reach = radius + samples[members[o]].radius;
                                if ((distance <= 0.) || (distance >= reach)) {
                                    continue;
                                }
                                const double push = 0.5 * (reach - distance) / distance;
                                for (std::size_t k = 0; k < 3; ++k) {
                                    move[k] += push * d[k];
                                }
                            }
                        }
                    }
                }
                moves[m] = move;
            }
            for (std::size_t m = 0; m < members.size(); ++m) {
                Sample& s = samples[members[m]];
                const openvdb::Vec3d target(positions[m][0] + kDamping * moves[m][0], positions[m][1] + kDamping * moves[m][1],
                                            positions[m][2] + kDamping * moves[m][2]);
                const openvdb::Vec3d index = volume.reader->worldToIndex(target);
                std::array<double, 3> w { index[0], index[1], index[2] };
                if (volume.flatAxis >= 0) {
                    w[(std::size_t)volume.flatAxis] = s.w[(std::size_t)volume.flatAxis];
                }
                // A move that would leave the active voxels or the positive field is dropped.
                if (volume.reader->isActive(openvdb::Coord::round(openvdb::Vec3d(w[0], w[1], w[2]))) && (volumeValue(volume, w) > 0.)) {
                    s.w = w;
                }
            }
        }
    }
} // Scatter::relaxVolumes

void
Scatter::order(std::vector<Sample>& samples) const
{
    if (!_params.randomizePointOrder || (samples.size() < 2)) {
        return;
    }
    std::mt19937_64 rng = makeStream(_params.globalSeed, kStreamOrder);
    for (std::size_t i = samples.size() - 1; i > 0; --i) {
        const std::size_t j = std::min(i, (std::size_t)(unitRandom(rng) * (double)(i + 1)));
        std::swap(samples[i], samples[j]);
    }
}

bool
Scatter::generateTextureSpace(std::vector<Sample>& samples,
                              std::string* error,
                              std::string* warning)
{
    const double peak = _texture ? _textureMax : 1.;
    if (!(peak > 0.) || _triangles.empty()) {
        return true;
    }
    auto value = [this](const Vec2& uv) {
        if (!_texture) {
            return 1.;
        }
        const double v = _texture->sample(uv[0], uv[1], 0);

        return (v > 0.) ? v : 0.;
    };
    std::mt19937_64 rng = makeStream(_params.globalSeed, kStreamTextureSpace);
    std::vector<Vec2> points;
    const long long limit = std::max(0, _params.maxPointLimit);
    const double perUnit = std::max(0., _params.densityScale);
    // The density attribute varies per triangle, so points are drawn at its largest value and thinned
    // once they land on a triangle.
    double attributePeak = 1.;
    if (_density) {
        attributePeak = 0.;
        for (const Triangle& t : _triangles) {
            for (std::size_t c = 0; c < 3; ++c) {
                attributePeak = std::max(attributePeak, cornerDensity(t.vertices[c], t.points[c], t.primitive));
            }
        }
        if (!(attributePeak > 0.)) {
            return true;
        }
    }
    const double drawUnit = perUnit * attributePeak;
    const long long candidates = stochasticRound(drawUnit * peak, rng);
    for (long long k = 0; k < candidates; ++k) {
        if (((k % kAbortStride) == 0) && aborted()) {
            *error = kAbortedMessage;

            return false;
        }
        const Vec2 uv { unitRandom(rng), unitRandom(rng) };
        if (unitRandom(rng) * peak < value(uv)) {
            points.push_back(uv);
        }
    }
    std::mt19937_64 thinning = makeStream(_params.globalSeed, kStreamTextureSpace ^ kStreamOrder);
    std::vector<double> keep(points.size());
    for (double& k : keep) {
        k = unitRandom(thinning);
    }

    const double cap = relaxCap(true);
    std::vector<double> radii(points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        radii[i] = radiusFor(drawUnit * value(points[i]), false, cap);
    }
    // The unit square repeats on tiled uvs, so the relax wraps; clamping would pile points onto its
    // edges, where every tile seam would take each of them twice.
    if (_params.relaxPoints) {
        relax2D(points, radii, _params.relaxIterations, { 1., 1. }, { 0., 0. }, { 1., 1. }, _aborted);
    }

    // Every triangle's uv footprint, shifted by whole tiles into the unit square, in a grid over it.
    struct Footprint {
        std::size_t triangle;
        Vec2 offset;
    };
    std::vector<std::array<Vec2, 3>> uvs(_triangles.size());
    const long long side = std::clamp<long long>((long long)std::sqrt((double)_triangles.size()), 1, 1024);
    std::vector<std::vector<Footprint>> grid((std::size_t)(side * side));
    for (std::size_t i = 0; i < _triangles.size(); ++i) {
        const Triangle& t = _triangles[i];
        for (std::size_t c = 0; c < 3; ++c) {
            uvs[i][c] = cornerUV(t.vertices[c], t.points[c]);
        }
        const double area = cross2({ uvs[i][1][0] - uvs[i][0][0], uvs[i][1][1] - uvs[i][0][1] },
                                   { uvs[i][2][0] - uvs[i][0][0], uvs[i][2][1] - uvs[i][0][1] });
        if (!(std::abs(area) > 0.) || !std::isfinite(area)) {
            continue;
        }
        Vec2 lo { uvs[i][0][0], uvs[i][0][1] };
        Vec2 hi = lo;
        for (std::size_t c = 1; c < 3; ++c) {
            for (std::size_t k = 0; k < 2; ++k) {
                lo[k] = std::min(lo[k], uvs[i][c][k]);
                hi[k] = std::max(hi[k], uvs[i][c][k]);
            }
        }
        for (long long ox = (long long)std::floor(lo[0]); ox <= (long long)std::floor(hi[0]); ++ox) {
            for (long long oy = (long long)std::floor(lo[1]); oy <= (long long)std::floor(hi[1]); ++oy) {
                const long long x0 = std::clamp<long long>((long long)std::floor((lo[0] - (double)ox) * (double)side), 0, side - 1);
                const long long x1 = std::clamp<long long>((long long)std::floor((hi[0] - (double)ox) * (double)side), 0, side - 1);
                const long long y0 = std::clamp<long long>((long long)std::floor((lo[1] - (double)oy) * (double)side), 0, side - 1);
                const long long y1 = std::clamp<long long>((long long)std::floor((hi[1] - (double)oy) * (double)side), 0, side - 1);
                for (long long x = x0; x <= x1; ++x) {
                    for (long long y = y0; y <= y1; ++y) {
                        grid[(std::size_t)(y * side + x)].push_back({ i, { (double)ox, (double)oy } });
                    }
                }
            }
        }
    }
    // A uv point can land on several triangles, so the limit counts the samples, in the random
    // order the uv points were drawn in.
    const std::size_t keepAtMost = _params.useMaxPointLimit ? (std::size_t)limit : std::numeric_limits<std::size_t>::max();
    long long wanted = 0;
    const double tolerance = 1e-12;
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (((i % kAbortStride) == 0) && aborted()) {
            *error = kAbortedMessage;

            return false;
        }
        const Vec2& q = points[i];
        const long long x = std::clamp<long long>((long long)std::floor(q[0] * (double)side), 0, side - 1);
        const long long y = std::clamp<long long>((long long)std::floor(q[1] * (double)side), 0, side - 1);
        const double textureDensity = perUnit * value(q);
        for (const Footprint& f : grid[(std::size_t)(y * side + x)]) {
            const std::array<Vec2, 3>& uv = uvs[f.triangle];
            const Vec2 p { q[0] + f.offset[0], q[1] + f.offset[1] };
            const Vec2 e1 { uv[1][0] - uv[0][0], uv[1][1] - uv[0][1] };
            const Vec2 e2 { uv[2][0] - uv[0][0], uv[2][1] - uv[0][1] };
            const Vec2 r { p[0] - uv[0][0], p[1] - uv[0][1] };
            const double det = cross2(e1, e2);
            const double b1 = cross2(r, e2) / det;
            const double b2 = cross2(e1, r) / det;
            const double b0 = 1. - b1 - b2;
            if ((b0 < -tolerance) || (b1 < -tolerance) || (b2 < -tolerance)) {
                continue;
            }
            Sample s;
            s.element = f.triangle;
            s.w = { std::max(0., b0), std::max(0., b1), std::max(0., b2) };
            const double sum = s.w[0] + s.w[1] + s.w[2];
            for (double& w : s.w) {
                w /= sum;
            }
            double attribute = 1.;
            if (_density) {
                const Triangle& t = _triangles[f.triangle];
                attribute = 0.;
                for (std::size_t c = 0; c < 3; ++c) {
                    attribute += s.w[c] * cornerDensity(t.vertices[c], t.points[c], t.primitive);
                }
                if (!(keep[i] * attributePeak < attribute)) {
                    continue;
                }
            }
            const double densityUV = textureDensity * attribute;
            const double radiusUV = radiusFor(densityUV, false, cap);
            const double uvShare = std::abs(det) * 0.5;
            const double world = _triangleArea[f.triangle];
            s.densityUV = densityUV;
            s.radiusUV = radiusUV;
            s.density = (world > 0.) ? densityUV * uvShare / world : 0.;
            s.radius = (uvShare > 0.) ? radiusUV * std::sqrt(world / uvShare) : 0.;
            ++wanted;
            if (samples.size() < keepAtMost) {
                samples.push_back(s);
            }
        }
    }
    if ((long long)samples.size() < wanted) {
        addWarning(warning, limitWarning(limit, wanted));
    }
    order(samples);

    return true;
} // Scatter::generateTextureSpace

bool
Scatter::generateProjection(std::vector<Sample>& samples,
                            std::string* error,
                            std::string* warning)
{
    for (double s : _params.planeScale) {
        if (s == 0.) {
            *error = "GeoScatter: no component of Plane Scale can be 0.";

            return false;
        }
    }
    const GeoMatrix4 plane = geoScatterPlaneMatrix(_params);
    const std::optional<GeoMatrix4> inverse = geoMatrixInverse(plane);
    if (!inverse) {
        *error = "GeoScatter: the projection plane is degenerate.";

        return false;
    }
    const Vec3 ex { plane[0], plane[4], plane[8] };
    const Vec3 ey { plane[1], plane[5], plane[9] };
    const Vec3 ez { plane[2], plane[6], plane[10] };
    const double lx = length(ex);
    const double lz = length(ez);
    const double tileArea = length(cross(ex, ez));
    const double density = std::max(0., _params.densityScale);

    // One tile of points, relaxed with wrap-around so the pattern repeats without a seam.
    std::mt19937_64 rng = makeStream(_params.globalSeed, kStreamPlane);
    const double perTileWanted = density * tileArea;
    if (perTileWanted >= (double)kPointsPerTile) {
        *error = "GeoScatter: Density Scale times the tile area asks for " + std::to_string((long long)std::min(perTileWanted, 1e18)) + " points in one tile of the projection plane; a tile holds at most " + std::to_string(kPointsPerTile) + ". Lower Density Scale or Plane Scale.";

        return false;
    }
    const long long perTile = stochasticRound(perTileWanted, rng);
    std::vector<Vec2> pattern((std::size_t)std::max(0ll, perTile));
    for (Vec2& p : pattern) {
        p[0] = (unitRandom(rng) - 0.5) * lx;
        p[1] = (unitRandom(rng) - 0.5) * lz;
    }
    // Capped by the tile, never the surface, so that the pattern does not change with the surface.
    const double cap = _params.useMaxRelaxRadius ? std::max(0., _params.maxRelaxRadius) : 0.5 * std::sqrt(lx * lx + lz * lz);
    const double radius = radiusFor(density, false, cap);
    if (_params.relaxPoints) {
        relax2D(pattern, std::vector<double>(pattern.size(), radius), _params.relaxIterations, { lx, lz }, { -0.5 * lx, -0.5 * lz }, { 0.5 * lx, 0.5 * lz },
                _aborted);
    }
    if (aborted()) {
        *error = kAbortedMessage;

        return false;
    }
    if (pattern.empty() || _triangles.empty()) {
        return true;
    }

    Vec3 lo { std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity() };
    Vec3 hi { -lo[0], -lo[1], -lo[2] };
    GeoElementGroup surface;
    for (const PrimEntry& prim : _prims) {
        surface.add(prim.primitive);
    }
    for (const Triangle& t : _triangles) {
        for (const Vec3& p : t.p) {
            const Vec3 local = geoTransformPoint(*inverse, p);
            for (std::size_t k = 0; k < 3; ++k) {
                lo[k] = std::min(lo[k], local[k]);
                hi[k] = std::max(hi[k], local[k]);
            }
        }
    }
    for (double edge : { lo[0], hi[0], lo[2], hi[2] }) {
        const double tile = std::floor(edge + 0.5);
        if (!(tile >= (double)-kTileRange) || !(tile < (double)kTileRange)) {
            *error = "GeoScatter: the surface reaches past tile " + std::to_string(kTileRange) + " of the projection plane from its origin, beyond which point ids would repeat. Raise Plane Scale or move the plane.";

            return false;
        }
    }
    const long long ix0 = (long long)std::floor(lo[0] + 0.5);
    const long long ix1 = (long long)std::floor(hi[0] + 0.5);
    const long long iz0 = (long long)std::floor(lo[2] + 0.5);
    const long long iz1 = (long long)std::floor(hi[2] + 0.5);
    const double top = hi[1] + 1.;
    const Vec3 down { -ey[0], -ey[1], -ey[2] };
    const std::shared_ptr<const GeoBVH> bvh = _input.bvh();
    if (!bvh) {
        return true;
    }
    const long long limit = std::max(0, _params.maxPointLimit);
    const std::size_t keepAtMost = _params.useMaxPointLimit ? (std::size_t)limit : std::numeric_limits<std::size_t>::max();
    const std::uint64_t salt = mix64((std::uint64_t)(std::int64_t)_params.globalSeed ^ kStreamOrder);
    auto before = [salt](std::int64_t a,
                         std::int64_t b) {
        const std::uint64_t ha = mix64((std::uint64_t)a ^ salt);
        const std::uint64_t hb = mix64((std::uint64_t)b ^ salt);

        return (ha != hb) ? (ha < hb) : (a < b);
    };
    auto sampleBefore = [&before](const Sample& a,
                                  const Sample& b) {
        return before(a.key, b.key);
    };
    // Only the points the limit keeps are held, so memory stays bounded however many the plane
    // makes: the first made, or the first in randomized order, with samples a max-heap on that
    // order until the end.
    long long wanted = 0;
    long long cast = 0;
    for (long long ix = ix0; ix <= ix1; ++ix) {
        for (long long iz = iz0; iz <= iz1; ++iz) {
            for (std::size_t k = 0; k < pattern.size(); ++k) {
                if (((++cast % kAbortStride) == 0) && aborted()) {
                    *error = kAbortedMessage;

                    return false;
                }
                const double x = (double)ix + pattern[k][0] / lx;
                const double z = (double)iz + pattern[k][1] / lz;
                if ((x < lo[0]) || (x > hi[0]) || (z < lo[2]) || (z > hi[2])) {
                    continue;
                }
                const Vec3 origin = geoTransformPoint(plane, { x, top, z });
                const GeoBVH::Hit hit = bvh->intersect(origin, down, std::numeric_limits<double>::infinity(), &surface);
                if (hit.primitive < 0) {
                    continue;
                }
                const auto found = _primOf.find(_input.primitiveMap().offsetFromIndex(hit.primitive));
                if (found == _primOf.end()) {
                    continue;
                }
                const std::int64_t key = packTileKey(ix, iz, (long long)k);
                ++wanted;
                const bool full = samples.size() >= keepAtMost;
                if (full && (!_params.randomizePointOrder || samples.empty() || !before(key, samples.front().key))) {
                    continue;
                }
                const PrimEntry& prim = _prims[found->second];
                Sample s;
                s.havePosition = true;
                s.p = { origin[0] + hit.distance * down[0], origin[1] + hit.distance * down[1], origin[2] + hit.distance * down[2] };
                double bestDistance = std::numeric_limits<double>::infinity();
                for (std::size_t j = 0; j < prim.count; ++j) {
                    const Triangle& t = _triangles[prim.first + j];
                    const std::array<double, 3> w = closestBarycentric(t, s.p);
                    const Vec3 on = GeoSurfaceSampler::position(t, w);
                    const double d = dot(sub(on, s.p), sub(on, s.p));
                    if (d < bestDistance) {
                        bestDistance = d;
                        s.element = prim.first + j;
                        s.w = w;
                    }
                }
                s.density = density;
                s.radius = radius;
                s.key = key;
                if (!_params.randomizePointOrder) {
                    samples.push_back(s);
                } else if (!full) {
                    samples.push_back(s);
                    std::push_heap(samples.begin(), samples.end(), sampleBefore);
                } else {
                    std::pop_heap(samples.begin(), samples.end(), sampleBefore);
                    samples.back() = s;
                    std::push_heap(samples.begin(), samples.end(), sampleBefore);
                }
            }
        }
    }
    if (_params.randomizePointOrder) {
        std::sort_heap(samples.begin(), samples.end(), sampleBefore);
    }
    if ((long long)samples.size() < wanted) {
        addWarning(warning, limitWarning(limit, wanted));
    }

    return true;
} // Scatter::generateProjection

struct Transfer {
    const GeoAttribute* source = nullptr;
    GeoAttribClassEnum from = eGeoAttribClassPoint;
    GeoAttribute* destination = nullptr;
};

struct GroupTransfer {
    const GeoElementGroup* source = nullptr;
    GeoAttribClassEnum from = eGeoAttribClassPoint;
    GeoElementGroup* destination = nullptr;
};

bool
Scatter::write(std::vector<Sample>& samples,
               GeoDetailBuilder& output,
               std::string* /*error*/) const
{
    for (Sample& s : samples) {
        if (s.havePosition) {
            continue;
        }
        if (s.volume) {
            s.p = volumePosition(_volumes[s.element], s.w);
        } else {
            s.p = s.curve ? curvePoint(_curves[s.element], s.w[0]).position : GeoSurfaceSampler::position(_triangles[s.element], s.w);
        }
        s.havePosition = true;
    }

    std::set<std::string> reserved { GeoDetail::kPositionName };
    auto outputName = [&reserved](bool enabled,
                                  const std::string& name) {
        if (!enabled || name.empty() || (name == GeoDetail::kPositionName)) {
            return std::string();
        }
        reserved.insert(name);

        return name;
    };
    const std::string primNumName = outputName(_params.usePrimNumAttribute, _params.primNumAttribute);
    const std::string primUVWName = outputName(_params.usePrimUVWAttribute, _params.primUVWAttribute);
    const std::string densityName = outputName(_params.useOutputDensityAttribute, _params.outputDensityAttribute);
    const std::string radiusName = outputName(_params.useOutputRadiusAttribute, _params.outputRadiusAttribute);
    const std::string idName = outputName(_params.useOutputIDAttribute, _params.outputIDAttribute);
    const bool projection = _params.generate == eGeoScatterGenerateOnProjectionPlane;

    for (std::size_t i = 0, n = _input.attributeCount(eGeoAttribClassDetail); i < n; ++i) {
        const GeoAttribute& a = _input.attribute(eGeoAttribClassDetail, i);
        if (!_params.detailAsDetail.empty() && geoNameMatchesPattern(_params.detailAsDetail, a.desc().name)) {
            GeoAttribute& destination = output.addAttribute(eGeoAttribClassDetail, a.desc());
            geoCopyElement(destination, 0, a, 0);
        }
    }
    if (samples.empty()) {
        return true;
    }

    const GeoOffset first = output.appendPoints((GeoIndex)samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        output.setPointPosition(first + (GeoOffset)i, samples[i].p[0], samples[i].p[1], samples[i].p[2]);
    }

    auto addPointAttribute = [&output](const std::string& name,
                                       GeoStorageEnum storage,
                                       int tupleSize) -> GeoAttribute* {
        if (name.empty()) {
            return nullptr;
        }
        GeoAttributeDesc desc;
        desc.name = name;
        desc.storage = storage;
        desc.tupleSize = tupleSize;

        return &output.addAttribute(eGeoAttribClassPoint, desc);
    };
    GeoAttribute* primNum = addPointAttribute(primNumName, eGeoStorageInt32, 1);
    GeoAttribute* primUVW = addPointAttribute(primUVWName, eGeoStorageFloat32, 3);
    GeoAttribute* densityOut = addPointAttribute(densityName, eGeoStorageFloat32, 1);
    GeoAttribute* radiusOut = addPointAttribute(radiusName, eGeoStorageFloat32, 1);
    GeoAttribute* idOut = addPointAttribute(idName, projection ? eGeoStorageInt64 : eGeoStorageInt32, 1);

    std::vector<Transfer> transfers;
    std::set<std::string> taken = reserved;
    const std::pair<GeoAttribClassEnum, const std::string*> patterns[] = {
        { eGeoAttribClassVertex, &_params.vertexAttributes },
        { eGeoAttribClassPoint, &_params.pointAttributes },
        { eGeoAttribClassPrimitive, &_params.primitiveAttributes },
        { eGeoAttribClassDetail, &_params.detailAttributes },
    };
    for (const auto& [cls, pattern] : patterns) {
        if (pattern->empty()) {
            continue;
        }
        for (std::size_t i = 0, n = _input.attributeCount(cls); i < n; ++i) {
            const GeoAttribute& a = _input.attribute(cls, i);
            const std::string& name = a.desc().name;
            if (taken.count(name) || !geoNameMatchesPattern(*pattern, name)) {
                continue;
            }
            taken.insert(name);
            Transfer transfer;
            transfer.source = &a;
            transfer.from = cls;
            transfer.destination = &output.addAttribute(eGeoAttribClassPoint, a.desc());
            transfers.push_back(transfer);
        }
    }
    struct FieldTransfer {
        GeoAttribute* destination = nullptr;
        std::unique_ptr<GeoVDBReader> reader;
    };
    std::vector<FieldTransfer> fields;
    if (!_params.pointAttributes.empty()) {
        _input.primitiveMap().forEachLive([&](GeoIndex,
                                              GeoOffset primitive) {
            if (_input.primitiveType(primitive) != eGeoPrimitiveVDB) {
                return;
            }
            const GeoVDBGridBaseConstPtr& grid = geoVDBGrid(_input, primitive);
            const std::string name(geoVDBName(_input, primitive));
            if (!grid || !geoVDBIsFloatScalarGrid(*grid) || name.empty() || taken.count(name) || !geoNameMatchesPattern(_params.pointAttributes, name)) {
                return;
            }
            taken.insert(name);
            GeoAttributeDesc desc;
            desc.name = name;
            desc.storage = eGeoStorageFloat32;
            desc.tupleSize = 1;
            FieldTransfer field;
            field.destination = &output.addAttribute(eGeoAttribClassPoint, desc);
            field.reader = geoMakeVDBReader(*grid);
            fields.push_back(std::move(field));
        });
    }
    std::vector<GroupTransfer> groups;
    std::set<std::string> takenGroups;
    for (const auto& [cls, pattern] : patterns) {
        if (pattern->empty() || (cls == eGeoAttribClassDetail)) {
            continue;
        }
        for (const std::string& name : _input.groupNames(cls)) {
            if (takenGroups.count(name) || !geoNameMatchesPattern(*pattern, name)) {
                continue;
            }
            GroupTransfer group;
            group.source = _input.findGroup(cls, name);
            if (!group.source) {
                continue;
            }
            takenGroups.insert(name);
            group.from = cls;
            group.destination = &output.addGroup(eGeoAttribClassPoint, name);
            groups.push_back(group);
        }
    }

    for (std::size_t i = 0; i < samples.size(); ++i) {
        const Sample& s = samples[i];
        const std::size_t point = (std::size_t)(first + (GeoOffset)i);
        std::array<GeoOffset, 3> vertices { 0, 0, 0 };
        std::array<GeoOffset, 3> points { 0, 0, 0 };
        std::array<double, 3> weights { 1., 0., 0. };
        std::size_t corners = 3;
        GeoOffset primitive = 0;
        GeoIndex primitiveIndex = 0;
        std::array<float, 3> uvw { 0.f, 0.f, 0.f };
        double densityValue = s.density;
        double radiusValue = s.radius;
        if (s.curve) {
            const CurveEntry& curve = _curves[s.element];
            const PrimEntry& prim = _prims[curve.prim];
            const CurvePoint c = curvePoint(curve, s.w[0]);
            corners = 2;
            vertices = { c.vertices[0], c.vertices[1], 0 };
            points = { c.points[0], c.points[1], 0 };
            weights = { 1. - c.t, c.t, 0. };
            primitive = prim.primitive;
            primitiveIndex = prim.index;
            const double end = curve.arc->parameterEnd();
            uvw[0] = (float)((end > 0.) ? s.w[0] / end : 0.);
        } else if (s.volume) {
            const VolumeEntry& volume = _volumes[s.element];
            const PrimEntry& prim = _prims[volume.prim];
            corners = 1;
            vertices = { volume.vertex, 0, 0 };
            points = { volume.point, 0, 0 };
            weights = { 1., 0., 0. };
            primitive = prim.primitive;
            primitiveIndex = prim.index;
            uvw = { (float)s.w[0], (float)s.w[1], (float)s.w[2] };
        } else {
            const Triangle& t = _triangles[s.element];
            vertices = t.vertices;
            points = t.points;
            weights = s.w;
            primitive = t.primitive;
            primitiveIndex = t.primitiveIndex;
            if (primUVW) {
                // A triangle's uvw is barycentric and a quad's bilinear. Larger polygons keep the
                // fan triangle's barycentrics with its place in the fan as w.
                uvw = { (float)s.w[1], (float)s.w[2], (float)t.fanIndex };
                const GeoVertexRange range = _input.primitiveVertices(t.primitive);
                if (range.count == 3) {
                    uvw[2] = 0.f;
                } else if (range.count == 4) {
                    std::array<Vec3, 4> quad;
                    for (int c = 0; c < 4; ++c) {
                        quad[(std::size_t)c] = _input.pointPosition(_input.vertexPoint(range.start + c));
                    }
                    const std::array<double, 2> uv = inverseBilinear(quad[0], quad[1], quad[2], quad[3], GeoSurfaceSampler::position(t, s.w));
                    uvw = { (float)uv[0], (float)uv[1], 0.f };
                }
            }
            if (_params.outputRadiusAndDensityInTextureSpace && !projection) {
                if (s.densityUV >= 0.) {
                    densityValue = s.densityUV;
                    radiusValue = s.radiusUV;
                } else {
                    const double share = uvArea(t);
                    const double world = _triangleArea[s.element];
                    densityValue = (share > 0.) ? s.density * world / share : 0.;
                    radiusValue = (world > 0.) ? s.radius * std::sqrt(share / world) : 0.;
                }
            }
        }
        if (primNum) {
            primNum->set<std::int32_t>(point, (std::int32_t)primitiveIndex);
        }
        if (primUVW) {
            primUVW->setTuple<float>(point, std::span<const float>(uvw.data(), 3));
        }
        if (densityOut) {
            densityOut->set<float>(point, (float)densityValue);
        }
        if (radiusOut) {
            radiusOut->set<float>(point, (float)radiusValue);
        }
        if (idOut) {
            if (projection) {
                idOut->set<std::int64_t>(point, s.key);
            } else {
                idOut->set<std::int32_t>(point, (std::int32_t)i);
            }
        }
        for (const FieldTransfer& field : fields) {
            double value = 0.;
            field.reader->sampleWorld(openvdb::Vec3d(s.p[0], s.p[1], s.p[2]), &value);
            field.destination->set<float>(point, (float)value);
        }
        const std::span<const GeoOffset> vertexSpan(vertices.data(), corners);
        const std::span<const GeoOffset> pointSpan(points.data(), corners);
        const std::span<const double> weightSpan(weights.data(), corners);
        for (const Transfer& transfer : transfers) {
            switch (transfer.from) {
            case eGeoAttribClassVertex:
                geoBlendElement(*transfer.destination, point, *transfer.source, vertexSpan, weightSpan);
                break;
            case eGeoAttribClassPoint:
                geoBlendElement(*transfer.destination, point, *transfer.source, pointSpan, weightSpan);
                break;
            case eGeoAttribClassPrimitive:
                geoCopyElement(*transfer.destination, point, *transfer.source, (std::size_t)primitive);
                break;
            default:
                geoCopyElement(*transfer.destination, point, *transfer.source, 0);
                break;
            }
        }
        for (const GroupTransfer& group : groups) {
            bool member = false;
            if (group.from == eGeoAttribClassPrimitive) {
                member = group.source->contains(primitive);
            } else {
                double share = 0.;
                for (std::size_t c = 0; c < corners; ++c) {
                    if (group.source->contains((group.from == eGeoAttribClassVertex) ? vertices[c] : points[c])) {
                        share += weights[c];
                    }
                }
                member = share >= 0.5;
            }
            if (member) {
                group.destination->add((GeoOffset)point);
            }
        }
    }

    return true;
} // Scatter::write
} // anonymous namespace

GeoMatrix4
geoScatterPlaneMatrix(const GeoScatterParams& params)
{
    return geoComposeTransform(params.planeTranslate, params.planeRotate, params.planeScale, { 0., 0., 0. }, eGeoRotateOrderXYZ);
}

bool
scatterGeometry(const GeoDetail& input,
                const GeoScatterParams& params,
                const GeoImageSampler* densityTexture,
                GeoDetailBuilder& output,
                std::string* errorMessage,
                std::string* warning,
                const std::function<bool()>& aborted)
{
    if (warning) {
        warning->clear();
    }
    output.setPointPrecision64(input.pointPrecision64());
    Scatter scatter(input, params, densityTexture, aborted);
    std::vector<Sample> samples;
    std::string error;
    std::string note;
    if (!scatter.prepare(&error) || !scatter.generate(samples, &error, &note) || !scatter.write(samples, output, &error)) {
        if (errorMessage) {
            *errorMessage = error;
        }

        return false;
    }
    if (warning) {
        *warning = note;
    }

    return true;
}

GeoScatter::GeoScatter(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoScatter::~GeoScatter()
{
}

const NodeSpec*
GeoScatter::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoScatter::initializeKnobs()
{
    auto addBool = [this](const KnobPagePtr& page,
                          const QString& label,
                          const char* name,
                          const QString& toolTip,
                          bool value,
                          bool newLine) {
        KnobBoolPtr knob = createKnob<KnobBool>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(value);
        knob->setAnimationEnabled(false);
        knob->setAddNewLine(newLine);
        page->addKnob(knob);

        return knob;
    };
    auto addInt = [this](const KnobPagePtr& page,
                         const QString& label,
                         const char* name,
                         const QString& toolTip,
                         int value,
                         int minimum,
                         int displayMaximum) {
        KnobIntPtr knob = createKnob<KnobInt>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(value);
        knob->setMinimum(minimum);
        knob->setDisplayMinimum(std::max(minimum, 0));
        knob->setDisplayMaximum(displayMaximum);
        page->addKnob(knob);

        return knob;
    };
    auto addDouble = [this](const KnobPagePtr& page,
                            const QString& label,
                            const char* name,
                            const QString& toolTip,
                            double value,
                            double displayMaximum) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(value);
        knob->setMinimum(0.);
        knob->setDisplayMinimum(0.);
        knob->setDisplayMaximum(displayMaximum);
        page->addKnob(knob);

        return knob;
    };
    auto addString = [this](const KnobPagePtr& page,
                            const QString& label,
                            const char* name,
                            const QString& toolTip,
                            const char* value) {
        KnobStringPtr knob = createKnob<KnobString>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(value);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
    auto addVector = [this](const KnobPagePtr& page,
                            const QString& label,
                            const char* name,
                            const QString& toolTip,
                            double value) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label.toStdString(), 3);
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        for (int i = 0; i < 3; ++i) {
            knob->setDefaultValue(value, i);
        }
        page->addKnob(knob);

        return knob;
    };

    KnobPagePtr generation = createKnob<KnobPage>(tr("Generation").toStdString());
    _group.declare(this, generation, kGeoScatterParamGroup, nullptr, { { eGeoSelectionClassPrimitives }, eGeoSelectionClassPrimitives },
                   tr("The polygons, curves and volumes to scatter over."));

    KnobChoicePtr generate = createKnob<KnobChoice>(tr("Generate").toStdString());
    generate->setName(kGeoScatterParamGenerate);
    generate->setHintToolTip(tr("How points are placed.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("byDensity", tr("By Density").toStdString(),
                                       tr("Density Scale points per unit of area on polygons, per unit of length on curves and "
                                          "per unit of volume times the field value in float volumes, scaled by the Density "
                                          "Attribute and the Density Texture, or exactly Total Count points with Force Total Count.")
                                           .toStdString()));
        options.push_back(ChoiceOption("countPerPrimitive", tr("Count per Primitive").toStdString(),
                                       tr("Exactly Count Per Prim Attribute points on each primitive.").toStdString()));
        options.push_back(ChoiceOption("inTextureSpace", tr("In Texture Space").toStdString(),
                                       tr("Points spread over the unit square of the UV Attribute, then placed everywhere on the "
                                          "surface whose uv covers them, so a layout that repeats the square repeats the points.")
                                           .toStdString()));
        options.push_back(ChoiceOption("onProjectionPlane", tr("On Projection Plane").toStdString(),
                                       tr("Points spread over a tile of the projection plane that repeats across it, then dropped "
                                          "along the plane's -Y onto the topmost surface below. A point keeps its place and id when "
                                          "the surface moves, grows or loses faces elsewhere.")
                                           .toStdString()));
        generate->populateChoices(options);
    }
    generate->setDefaultValue((int)eGeoScatterGenerateByDensity);
    generate->setAnimationEnabled(false);
    generation->addKnob(generate);
    _generate = generate;

    _scatterOnVoxelsIndependently = addBool(generation, tr("Scatter On Voxels Independently"), kGeoScatterParamScatterOnVoxelsIndependently,
                                            tr("By Density, each voxel of a volume makes its own points, so changing the density in one place leaves "
                                               "the points elsewhere in the volume where they were, though point numbers change and relaxing still "
                                               "pushes nearby points. It cannot make an exact count, so Force Total Count is off with it."),
                                            false, true);
    _forceTotalCount = addBool(generation, tr("Force Total Count"), kGeoScatterParamForceTotalCount,
                               tr("Scatter exactly Total Count points, spread by the density, instead of Density Scale per unit."), true, false);
    _totalCount = addInt(generation, tr("Total Count"), kGeoScatterParamTotalCount, tr("The number of points Force Total Count scatters."),
                         5000, 0, 100000);
    _densityScale = addDouble(generation, tr("Density Scale"), kGeoScatterParamDensityScale,
                              tr("Points per unit of area on polygons, per unit of length on curves, per unit of volume at a "
                                 "field value of 1 in volumes, per unit of uv area In Texture Space and per unit of plane area On Projection Plane, before the Density Attribute and "
                                 "the Density Texture scale it."),
                              10., 1000.);
    _useDensityAttribute = addBool(generation, tr("Use Density Attribute"), kGeoScatterParamUseDensityAttribute,
                                   tr("Scales the density by an attribute of the input, By Density and In Texture Space."), false, false);
    _densityAttribute = addString(generation, tr("Density Attribute"), kGeoScatterParamDensityAttribute,
                                  tr("A numeric vertex, point, primitive or detail attribute, looked up in that order. Point and vertex "
                                     "values blend across each primitive; negative values count as 0."),
                                  "density");
    _overridePrimArea = addBool(generation, tr("Override Prim Area"), kGeoScatterParamOverridePrimArea,
                                tr("Uses Prim Area instead of each primitive's own area or length when working out how many points "
                                   "it gets."),
                                false, false);
    _primArea = addString(generation, tr("Prim Area"), kGeoScatterParamPrimArea,
                          tr("A number, or the name of a numeric primitive attribute holding each primitive's area."), "1");
    _useAreaFor2DVolumes = addBool(generation, tr("Use Area For 2D Volumes"), kGeoScatterParamUseAreaFor2DVolumes,
                                   tr("A volume whose active voxels are one voxel thick along an axis takes Density Scale per "
                                      "unit of area instead of volume, and its points stay on the middle of that layer."),
                                   false, true);

    KnobChoicePtr channel = createKnob<KnobChoice>(tr("Density Texture Channel").toStdString());
    channel->setName(kGeoScatterParamDensityTextureChannel);
    channel->setHintToolTip(tr("With an image on the Density Texture input, the channel that scales the density, read through the "
                               "UV Attribute.")
                                .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("luminance", tr("Luminance").toStdString(), tr("Rec. 709 luminance of red, green and blue.").toStdString()));
        options.push_back(ChoiceOption("red", tr("Red").toStdString(), ""));
        options.push_back(ChoiceOption("green", tr("Green").toStdString(), ""));
        options.push_back(ChoiceOption("blue", tr("Blue").toStdString(), ""));
        options.push_back(ChoiceOption("alpha", tr("Alpha").toStdString(), ""));
        channel->populateChoices(options);
    }
    channel->setDefaultValue((int)eGeoScatterTextureChannelLuminance);
    channel->setAnimationEnabled(false);
    generation->addKnob(channel);
    _densityTextureChannel = channel;

    _uvAttribute = addString(generation, tr("UV Attribute"), kGeoScatterParamUVAttribute,
                             tr("The vertex or point attribute holding texture coordinates, for the Density Texture, In Texture "
                                "Space and Output Radius And Density In Texture Space."),
                             "uv");
    _countPerPrimAttribute = addString(generation, tr("Count Per Prim Attribute"), kGeoScatterParamCountPerPrimAttribute,
                                       tr("A whole number, or the name of a numeric primitive attribute holding each primitive's count."),
                                       "10");
    _useMaxPointLimit = addBool(generation, tr("Use Max Point Limit"), kGeoScatterParamUseMaxPointLimit,
                                tr("Stops at Max Point Limit points, with a warning that tells how many there would have been."), true, false);
    _maxPointLimit = addInt(generation, tr("Max Point Limit"), kGeoScatterParamMaxPointLimit, tr("The most points the node makes."),
                            1000000, 0, 10000000);
    KnobIntPtr globalSeed = addInt(generation, tr("Global Seed"), kGeoScatterParamGlobalSeed,
                                   tr("Changes the random placement. The same seed always places the same points."), 0, INT_MIN, 100);
    globalSeed->setDisplayMinimum(0);
    _globalSeed = globalSeed;
    _usePrimitiveSeedAttribute = addBool(generation, tr("Use Primitive Seed Attribute"), kGeoScatterParamUsePrimitiveSeedAttribute,
                                         tr("Seeds each primitive from an attribute instead of its number, so a primitive keeps its "
                                            "points when others are added or removed. Relaxing then keeps each primitive's points on it."),
                                         false, false);
    _primitiveSeedAttribute = addString(generation, tr("Primitive Seed Attribute"), kGeoScatterParamPrimitiveSeedAttribute,
                                        tr("A numeric primitive attribute, mixed with Global Seed for each primitive."), "primseed");
    _randomizePointOrder = addBool(generation, tr("Randomize Point Order"), kGeoScatterParamRandomizePointOrder,
                                   tr("Shuffles the point numbers, so taking the first points thins the scatter evenly. Off, points "
                                      "come primitive by primitive, or tile by tile on the projection plane."),
                                   true, true);
    _planeTranslate = addVector(generation, tr("Plane Translate"), kGeoScatterParamPlaneTranslate,
                                tr("Where the projection plane's origin sits."), 0.);
    _planeRotate = addVector(generation, tr("Plane Rotate"), kGeoScatterParamPlaneRotate,
                             tr("How the projection plane turns, in degrees, X first. Unturned, it faces up and drops points down Y."), 0.);
    _planeScale = addVector(generation, tr("Plane Scale"), kGeoScatterParamPlaneScale,
                            tr("The size of one tile of the projection plane in X and Z. The tile's pattern repeats across the plane, "
                               "so a larger tile repeats less often. No component can be 0."),
                            10.);
    _showProjectionPlane = addBool(generation, tr("Show Projection Plane"), kGeoScatterParamShowProjectionPlane,
                                   tr("Draws one tile of the projection plane and its down direction in the viewer, with a handle "
                                      "that moves, turns and scales it."),
                                   false, true);

    KnobPagePtr relaxPage = createKnob<KnobPage>(tr("Relax").toStdString());
    _relaxPoints = addBool(relaxPage, tr("Relax Points"), kGeoScatterParamRelaxPoints,
                           tr("Pushes points closer than their radii apart, for an even spread that follows the density."), true, true);
    _relaxIterations = addInt(relaxPage, tr("Relax Iterations"), kGeoScatterParamRelaxIterations,
                              tr("How many times points are pushed apart. More is more even, and slower."), 10, 0, 100);
    _useGeometricNormals = addBool(relaxPage, tr("Use Geometric Normals"), kGeoScatterParamUseGeometricNormals,
                                   tr("Keeps relaxed points in the plane of their face. Off, they move in the plane across the "
                                      "input's N, where it has one."),
                                   true, true);
    _scaleRadiiBy = addDouble(relaxPage, tr("Scale Radii By"), kGeoScatterParamScaleRadiiBy,
                              tr("Scales each point's radius: 0.537 over the square root of the density on surfaces, 0.5 over the "
                                 "density on curves and 0.561 over its cube root in volumes. At 0 points do not move."),
                              1., 4.);
    _useMaxRelaxRadius = addBool(relaxPage, tr("Use Max Relax Radius"), kGeoScatterParamUseMaxRelaxRadius,
                                 tr("Caps the radius at Max Relax Radius. Off, the cap is half the diagonal of the input's bounding "
                                    "box, 1 In Texture Space, or half the diagonal of a tile On Projection Plane."),
                                 false, false);
    _maxRelaxRadius = addDouble(relaxPage, tr("Max Relax Radius"), kGeoScatterParamMaxRelaxRadius,
                                tr("The largest radius a point can have, where the density is low. In By Density mode relaxing can push points into regions of near-zero density, where their radius grows towards this maximum, so set the cap with that in mind."), 10., 100.);

    KnobPagePtr outputPage = createKnob<KnobPage>(tr("Output").toStdString());
    auto addOutput = [&](const QString& useLabel,
                         const char* useName,
                         const QString& label,
                         const char* name,
                         const QString& toolTip,
                         const char* value,
                         KnobBoolWPtr* toggle,
                         KnobStringWPtr* field) {
        *toggle = addBool(outputPage, useLabel, useName, toolTip, false, false);
        *field = addString(outputPage, label, name, toolTip, value);
    };
    addOutput(tr("Use Prim Num Attribute"), kGeoScatterParamUsePrimNumAttribute, tr("Prim Num Attribute"), kGeoScatterParamPrimNumAttribute,
              tr("Records on each point, as an integer, the number of the primitive it landed on."), "sourceprim", &_usePrimNumAttribute,
              &_primNumAttribute);
    addOutput(tr("Use Prim UVW Attribute"), kGeoScatterParamUsePrimUVWAttribute, tr("Prim UVW Attribute"), kGeoScatterParamPrimUVWAttribute,
              tr("Records on each point where on its primitive it landed: on a triangle the weights of its second and third corners, "
                 "on a quad its bilinear (u, v) from the first corner (u towards the second, v towards the fourth). On larger polygons, "
                 "the weights of the second and third corners of the fan triangle it landed on, and as third component which triangle "
                 "of the polygon that is, counting from the first corner round. On a curve, its parameter from 0 to 1. In a volume, "
                 "its position in voxels, voxel (i, j, k) centred on (i, j, k)."),
              "sourceprimuv", &_usePrimUVWAttribute, &_primUVWAttribute);
    addOutput(tr("Use Output Density Attribute"), kGeoScatterParamUseOutputDensityAttribute, tr("Output Density Attribute"),
              kGeoScatterParamOutputDensityAttribute,
              tr("Records the density where each point landed, in points per unit of area, of length on curves, or of volume in "
                 "volumes."),
              "density",
              &_useOutputDensityAttribute, &_outputDensityAttribute);
    addOutput(tr("Use Output Radius Attribute"), kGeoScatterParamUseOutputRadiusAttribute, tr("Output Radius Attribute"),
              kGeoScatterParamOutputRadiusAttribute,
              tr("Records each point's relax radius, the share of the surface it covers. As pscale, the viewer and GeoToUSD draw "
                 "each point this size."),
              "pscale", &_useOutputRadiusAttribute, &_outputRadiusAttribute);
    addOutput(tr("Use Output ID Attribute"), kGeoScatterParamUseOutputIDAttribute, tr("Output ID Attribute"), kGeoScatterParamOutputIDAttribute,
              tr("Records an integer id on each point: its number, or On Projection Plane a 64-bit key of its tile and its place in the "
                 "tile, which stays with the point when the surface changes."),
              "id", &_useOutputIDAttribute, &_outputIDAttribute);
    _outputRadiusAndDensityInTextureSpace = addBool(outputPage, tr("Output Radius And Density In Texture Space"), kGeoScatterParamOutputRadiusAndDensityInTextureSpace,
                                                    tr("Records density and radius in uv units, through the UV Attribute, instead of world units. Curves keep world units."),
                                                    false, true);

    KnobPagePtr attributes = createKnob<KnobPage>(tr("Attributes").toStdString());
    const QString patternHelp = tr(" A space-separated list of names and globs; a ^ in front removes what it matches. Groups of the "
                                   "class whose names match become point groups.");
    _pointAttributes = addString(attributes, tr("Point Attributes"), kGeoScatterParamPointAttributes,
                                 tr("Point attributes interpolated onto the points. A float volume whose name matches is sampled "
                                    "where each point lands, into a point attribute of that name.")
                                     + patternHelp,
                                 "");
    _vertexAttributes = addString(attributes, tr("Vertex Attributes"), kGeoScatterParamVertexAttributes,
                                  tr("Vertex attributes interpolated onto the points, ahead of point attributes of the same name.") + patternHelp,
                                  "");
    _primitiveAttributes = addString(attributes, tr("Primitive Attributes"), kGeoScatterParamPrimitiveAttributes,
                                     tr("Primitive attributes copied onto the points from the primitive each landed on.") + patternHelp, "");
    _detailAttributes = addString(attributes, tr("Detail Attributes"), kGeoScatterParamDetailAttributes,
                                  tr("Detail attributes copied onto every point. A space-separated list of names and globs; a ^ in "
                                     "front removes what it matches."),
                                  "");
    _detailAsDetail = addString(attributes, tr("Detail As Detail"), kGeoScatterParamDetailAsDetail,
                                tr("Detail attributes kept as detail attributes of the output. A space-separated list of names and "
                                   "globs; a ^ in front removes what it matches."),
                                "");

    updateEnabled();
} // GeoScatter::initializeKnobs

void
GeoScatter::updateEnabled()
{
    const KnobChoicePtr generate = _generate.lock();
    if (!generate) {
        return;
    }
    const int mode = generate->getValue();
    const bool byDensity = mode == (int)eGeoScatterGenerateByDensity;
    const bool perPrimitive = mode == (int)eGeoScatterGenerateCountPerPrimitive;
    const bool textureSpace = mode == (int)eGeoScatterGenerateInTextureSpace;
    const bool projection = mode == (int)eGeoScatterGenerateOnProjectionPlane;
    auto on = [](const KnobBoolWPtr& weak) {
        const KnobBoolPtr knob = weak.lock();

        return knob && knob->getValue();
    };
    auto enable = [](const KnobIPtr& knob,
                     bool enabled) {
        if (knob) {
            knob->setAllDimensionsEnabled(enabled);
        }
    };
    enable(_scatterOnVoxelsIndependently.lock(), byDensity);
    const bool forceAvailable = byDensity && !on(_scatterOnVoxelsIndependently);
    const bool force = forceAvailable && on(_forceTotalCount);
    enable(_forceTotalCount.lock(), forceAvailable);
    enable(_totalCount.lock(), force);
    enable(_densityScale.lock(), !force && !perPrimitive);
    const bool densityAttributeAvailable = byDensity || textureSpace;
    enable(_useDensityAttribute.lock(), densityAttributeAvailable);
    enable(_densityAttribute.lock(), densityAttributeAvailable && on(_useDensityAttribute));
    enable(_overridePrimArea.lock(), byDensity);
    enable(_primArea.lock(), byDensity && on(_overridePrimArea));
    enable(_useAreaFor2DVolumes.lock(), byDensity || perPrimitive);
    enable(_densityTextureChannel.lock(), byDensity || textureSpace);
    enable(_countPerPrimAttribute.lock(), perPrimitive);
    enable(_maxPointLimit.lock(), on(_useMaxPointLimit));
    enable(_usePrimitiveSeedAttribute.lock(), byDensity || perPrimitive);
    enable(_primitiveSeedAttribute.lock(), (byDensity || perPrimitive) && on(_usePrimitiveSeedAttribute));
    for (const KnobIPtr& knob : { KnobIPtr(_planeTranslate.lock()), KnobIPtr(_planeRotate.lock()), KnobIPtr(_planeScale.lock()),
                                  KnobIPtr(_showProjectionPlane.lock()) }) {
        if (knob) {
            knob->setSecret(!projection);
        }
    }
    const bool relax = on(_relaxPoints);
    enable(_relaxIterations.lock(), relax);
    enable(_useGeometricNormals.lock(), relax && !textureSpace && !projection);
    enable(_scaleRadiiBy.lock(), true);
    enable(_maxRelaxRadius.lock(), on(_useMaxRelaxRadius));
    enable(_primNumAttribute.lock(), on(_usePrimNumAttribute));
    enable(_primUVWAttribute.lock(), on(_usePrimUVWAttribute));
    enable(_outputDensityAttribute.lock(), on(_useOutputDensityAttribute));
    enable(_outputRadiusAttribute.lock(), on(_useOutputRadiusAttribute));
    enable(_outputIDAttribute.lock(), on(_useOutputIDAttribute));
    enable(_outputRadiusAndDensityInTextureSpace.lock(), !projection);
} // GeoScatter::updateEnabled

void
GeoScatter::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoScatter::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec /*view*/,
                        double /*time*/,
                        bool /*originatedFromMainThread*/)
{
    const KnobIPtr triggers[] = {
        _generate.lock(),
        _scatterOnVoxelsIndependently.lock(),
        _forceTotalCount.lock(),
        _useDensityAttribute.lock(),
        _overridePrimArea.lock(),
        _useMaxPointLimit.lock(),
        _usePrimitiveSeedAttribute.lock(),
        _relaxPoints.lock(),
        _useMaxRelaxRadius.lock(),
        _usePrimNumAttribute.lock(),
        _usePrimUVWAttribute.lock(),
        _useOutputDensityAttribute.lock(),
        _useOutputRadiusAttribute.lock(),
        _useOutputIDAttribute.lock(),
    };
    for (const KnobIPtr& trigger : triggers) {
        if (trigger && (trigger.get() == k)) {
            updateEnabled();

            return true;
        }
    }

    return false;
}

StatusEnum
GeoScatter::getPreferredMetadataAt(double /*time*/,
                                   ViewIdx /*view*/,
                                   NodeMetadata& metadata)
{
    // The density texture may change from frame to frame, and nothing else tells the geometry so.
    const KnobChoicePtr generate = _generate.lock();
    const int mode = generate ? generate->getValue() : (int)eGeoScatterGenerateByDensity;
    if (((mode == (int)eGeoScatterGenerateByDensity) || (mode == (int)eGeoScatterGenerateInTextureSpace)) && getInput(1)) {
        metadata.setIsFrameVarying(true);
    }

    return eStatusOK;
}

bool
GeoScatter::getGeoNodeHandles(double time,
                              std::vector<GeoNodeHandle>* handles) const
{
    const KnobChoicePtr generate = _generate.lock();
    const KnobBoolPtr show = _showProjectionPlane.lock();
    GeoTransformHandleKnobs knobs;
    knobs.translate = _planeTranslate.lock();
    knobs.rotate = _planeRotate.lock();
    knobs.scale = _planeScale.lock();
    if (!generate || !show || !knobs.translate || !knobs.rotate || !knobs.scale) {
        return false;
    }
    if ((generate->getValue() != (int)eGeoScatterGenerateOnProjectionPlane) || !show->getValueAtTime(time)) {
        return false;
    }
    GeoScatterParams params;
    for (int i = 0; i < 3; ++i) {
        params.planeTranslate[(std::size_t)i] = knobs.translate->getValueAtTime(time, i);
        params.planeRotate[(std::size_t)i] = knobs.rotate->getValueAtTime(time, i);
        params.planeScale[(std::size_t)i] = knobs.scale->getValueAtTime(time, i);
    }
    GeoNodeHandle handle = makeGeoTransformHandle(knobs, time, eGeoRotateOrderXYZ, false);
    const GeoMatrix4 plane = geoScatterPlaneMatrix(params);
    // One tile and a stroke down its -Y, the direction points drop.
    std::vector<GeoNodeHandle::Vec3> square;
    for (const std::array<double, 3>& corner : { std::array<double, 3> { -0.5, 0., -0.5 }, std::array<double, 3> { 0.5, 0., -0.5 },
                                                 std::array<double, 3> { 0.5, 0., 0.5 }, std::array<double, 3> { -0.5, 0., 0.5 },
                                                 std::array<double, 3> { -0.5, 0., -0.5 } }) {
        square.push_back(geoTransformPoint(plane, corner));
    }
    handle.outline.push_back(square);
    handle.outline.push_back({ geoTransformPoint(plane, { 0., 0., 0. }), geoTransformPoint(plane, { 0., -0.25, 0. }) });
    handles->push_back(handle);

    return true;
} // GeoScatter::getGeoNodeHandles

GeoScatterParams
GeoScatter::readParams(double time,
                       ViewSpec view) const
{
    GeoScatterParams p;
    auto toggle = [time, view](const KnobBoolWPtr& weak,
                               bool fallback) {
        const KnobBoolPtr knob = weak.lock();

        return knob ? knob->getValueAtTime(time, 0, view) : fallback;
    };
    auto integer = [time, view](const KnobIntWPtr& weak,
                                int fallback) {
        const KnobIntPtr knob = weak.lock();

        return knob ? knob->getValueAtTime(time, 0, view) : fallback;
    };
    auto number = [time, view](const KnobDoubleWPtr& weak,
                               double fallback) {
        const KnobDoublePtr knob = weak.lock();

        return knob ? knob->getValueAtTime(time, 0, view) : fallback;
    };
    auto text = [time, view](const KnobStringWPtr& weak,
                             const std::string& fallback) {
        const KnobStringPtr knob = weak.lock();

        return knob ? knob->getValueAtTime(time, 0, view) : fallback;
    };
    auto vector = [time, view](const KnobDoubleWPtr& weak,
                               std::array<double, 3>* out) {
        if (const KnobDoublePtr knob = weak.lock()) {
            for (int i = 0; i < 3; ++i) {
                (*out)[(std::size_t)i] = knob->getValueAtTime(time, i, view);
            }
        }
    };
    if (const KnobStringPtr group = _group.groupKnob()) {
        p.group = group->getValueAtTime(time, 0, view);
    }
    if (const KnobChoicePtr generate = _generate.lock()) {
        const int mode = generate->getValueAtTime(time, 0, view);
        p.generate = ((mode >= (int)eGeoScatterGenerateByDensity) && (mode <= (int)eGeoScatterGenerateOnProjectionPlane))
            ? (GeoScatterGenerateEnum)mode
            : eGeoScatterGenerateByDensity;
    }
    p.scatterOnVoxelsIndependently = toggle(_scatterOnVoxelsIndependently, p.scatterOnVoxelsIndependently);
    p.forceTotalCount = toggle(_forceTotalCount, p.forceTotalCount);
    p.totalCount = integer(_totalCount, p.totalCount);
    p.densityScale = number(_densityScale, p.densityScale);
    p.useDensityAttribute = toggle(_useDensityAttribute, p.useDensityAttribute);
    p.densityAttribute = text(_densityAttribute, p.densityAttribute);
    p.overridePrimArea = toggle(_overridePrimArea, p.overridePrimArea);
    p.primArea = text(_primArea, p.primArea);
    p.useAreaFor2DVolumes = toggle(_useAreaFor2DVolumes, p.useAreaFor2DVolumes);
    p.uvAttribute = text(_uvAttribute, p.uvAttribute);
    p.countPerPrimAttribute = text(_countPerPrimAttribute, p.countPerPrimAttribute);
    p.useMaxPointLimit = toggle(_useMaxPointLimit, p.useMaxPointLimit);
    p.maxPointLimit = integer(_maxPointLimit, p.maxPointLimit);
    p.globalSeed = integer(_globalSeed, p.globalSeed);
    p.usePrimitiveSeedAttribute = toggle(_usePrimitiveSeedAttribute, p.usePrimitiveSeedAttribute);
    p.primitiveSeedAttribute = text(_primitiveSeedAttribute, p.primitiveSeedAttribute);
    p.randomizePointOrder = toggle(_randomizePointOrder, p.randomizePointOrder);
    vector(_planeTranslate, &p.planeTranslate);
    vector(_planeRotate, &p.planeRotate);
    vector(_planeScale, &p.planeScale);
    p.relaxPoints = toggle(_relaxPoints, p.relaxPoints);
    p.relaxIterations = integer(_relaxIterations, p.relaxIterations);
    p.useGeometricNormals = toggle(_useGeometricNormals, p.useGeometricNormals);
    p.scaleRadiiBy = number(_scaleRadiiBy, p.scaleRadiiBy);
    p.useMaxRelaxRadius = toggle(_useMaxRelaxRadius, p.useMaxRelaxRadius);
    p.maxRelaxRadius = number(_maxRelaxRadius, p.maxRelaxRadius);
    p.usePrimNumAttribute = toggle(_usePrimNumAttribute, p.usePrimNumAttribute);
    p.primNumAttribute = text(_primNumAttribute, p.primNumAttribute);
    p.usePrimUVWAttribute = toggle(_usePrimUVWAttribute, p.usePrimUVWAttribute);
    p.primUVWAttribute = text(_primUVWAttribute, p.primUVWAttribute);
    p.useOutputDensityAttribute = toggle(_useOutputDensityAttribute, p.useOutputDensityAttribute);
    p.outputDensityAttribute = text(_outputDensityAttribute, p.outputDensityAttribute);
    p.useOutputRadiusAttribute = toggle(_useOutputRadiusAttribute, p.useOutputRadiusAttribute);
    p.outputRadiusAttribute = text(_outputRadiusAttribute, p.outputRadiusAttribute);
    p.useOutputIDAttribute = toggle(_useOutputIDAttribute, p.useOutputIDAttribute);
    p.outputIDAttribute = text(_outputIDAttribute, p.outputIDAttribute);
    p.outputRadiusAndDensityInTextureSpace = toggle(_outputRadiusAndDensityInTextureSpace, p.outputRadiusAndDensityInTextureSpace);
    p.pointAttributes = text(_pointAttributes, p.pointAttributes);
    p.vertexAttributes = text(_vertexAttributes, p.vertexAttributes);
    p.primitiveAttributes = text(_primitiveAttributes, p.primitiveAttributes);
    p.detailAttributes = text(_detailAttributes, p.detailAttributes);
    p.detailAsDetail = text(_detailAsDetail, p.detailAsDetail);

    return p;
} // GeoScatter::readParams

bool
GeoScatter::fetchTexture(double time,
                         ViewIdx view,
                         GeoImageSampler* texture,
                         std::string* errorMessage) const
{
    const EffectInstancePtr input = getInput(1);
    const NodePtr node = resolveDisabledNode(input ? input->getNode() : NodePtr(), time);
    if (!node) {
        return false;
    }
    const KnobChoicePtr channelKnob = _densityTextureChannel.lock();
    const int selected = channelKnob ? channelKnob->getValue() : 0;
    const GeoScatterTextureChannelEnum channel = ((selected >= 0) && (selected <= (int)eGeoScatterTextureChannelAlpha))
        ? (GeoScatterTextureChannelEnum)selected
        : eGeoScatterTextureChannelLuminance;
    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    const AbortableRenderInfoPtr abortInfo = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    // An error, not an empty one, so that an aborted render is not taken for one without an image.
    const std::string abortMessage = "GeoScatter: aborted.";
    if (abortInfo && abortInfo->isAborted()) {
        *errorMessage = abortMessage;

        return false;
    }
    GeoImageReducer reducer;
    reducer.channels = 1;
    reducer.reduce = [channel](const float* rgba,
                               std::size_t count,
                               float* out) {
        for (std::size_t i = 0; i < count; ++i) {
            const float* px = rgba + 4 * i;
            switch (channel) {
            case eGeoScatterTextureChannelRed:
                out[i] = px[0];
                break;
            case eGeoScatterTextureChannelGreen:
                out[i] = px[1];
                break;
            case eGeoScatterTextureChannelBlue:
                out[i] = px[2];
                break;
            case eGeoScatterTextureChannelAlpha:
                out[i] = px[3];
                break;
            case eGeoScatterTextureChannelLuminance:
            default:
                out[i] = 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
                break;
            }
        }
    };
    // A render resets the render state of the thread it runs on, and this one is in the middle
    // of the geometry render.
    const bool fetched = geoRunOnOwnThread([&](std::string* failure) {
        return geoRenderImage(node, time, view, ImageLayerDesc::getRGBAComponents(), "scatter by", texture, failure, abortInfo, &reducer);
    },
                                           errorMessage);
    if (!fetched && abortInfo && abortInfo->isAborted()) {
        *errorMessage = abortMessage;
    }

    return fetched;
} // GeoScatter::fetchTexture

StatusEnum
GeoScatter::renderGeometry(const GeoRenderActionArgs& args,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage)
{
    const GeoDetailConstPtr input = args.getInputDetail(0);
    if (!input) {
        if (errorMessage) {
            *errorMessage = tr("GeoScatter needs geometry on its Source input.").toStdString();
        }

        return eStatusFailed;
    }
    const GeoScatterParams params = readParams(args.time, args.view);
    GeoImageSampler texture;
    bool haveTexture = false;
    if (((params.generate == eGeoScatterGenerateByDensity) || (params.generate == eGeoScatterGenerateInTextureSpace)) && getInput(1)) {
        std::string error;
        haveTexture = fetchTexture(args.time, args.view, &texture, &error);
        if (!haveTexture && !error.empty()) {
            if (errorMessage) {
                *errorMessage = error;
            }

            return eStatusFailed;
        }
    }

    const ParallelRenderArgsPtr frameArgs = getFrameArgs();
    const AbortableRenderInfoPtr render = frameArgs ? frameArgs->abortInfo.lock() : AbortableRenderInfoPtr();
    std::function<bool()> aborted;
    if (render) {
        aborted = [render]() {
            return render->isAborted();
        };
    }
    GeoDetailBuilder builder;
    std::string error;
    std::string warning;
    if (!scatterGeometry(*input, params, haveTexture ? &texture : nullptr, builder, &error, &warning, aborted)) {
        clearPersistentMessage(false);
        if (errorMessage) {
            *errorMessage = error;
        }

        return eStatusFailed;
    }
    if (warning.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warning);
    }
    *outputDetail = std::make_shared<const GeoDetail>(builder.finish());

    return eStatusOK;
} // GeoScatter::renderGeometry

NATRON_NAMESPACE_EXIT
