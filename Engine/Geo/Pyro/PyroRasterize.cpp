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

#include "PyroRasterize.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Geo/GeoGroupSelection.h"
#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPage.h"

NATRON_NAMESPACE_ENTER

namespace {

// The Gaussian is exp(-k s^2) over the unit radius s, shifted and rescaled to reach 0 at s = 1.
constexpr double kGaussianFalloff = 4.;
constexpr std::size_t kLeafBatch = 4096;
constexpr std::size_t kRowBatch = 16384;

typedef openvdb::FloatTree::LeafNodeType FloatLeaf;
typedef openvdb::Vec3fTree::LeafNodeType VecLeaf;
constexpr int kLeafDim = int(FloatLeaf::DIM);
constexpr std::size_t kLeafVoxels = std::size_t(FloatLeaf::SIZE);

double
numericComponent(const GeoAttribute& a,
                 std::size_t offset,
                 int component)
{
    switch (a.storage()) {
    case eGeoStorageFloat32:
        return double(a.get<float>(offset, component));
    case eGeoStorageFloat64:
        return a.get<double>(offset, component);
    case eGeoStorageInt32:
        return double(a.get<std::int32_t>(offset, component));
    case eGeoStorageInt64:
        return double(a.get<std::int64_t>(offset, component));
    case eGeoStorageString:
    case eGeoStorageDict:
        break;
    }

    return 0.;
}

bool
isNumeric(const GeoAttribute* a,
          int minimumTupleSize)
{
    return a && !a->isArray() && (a->storage() != eGeoStorageString) && (a->storage() != eGeoStorageDict)
        && (a->tupleSize() >= minimumTupleSize);
}

bool
isFloat(const GeoAttribute& a)
{
    return !a.isArray() && ((a.storage() == eGeoStorageFloat32) || (a.storage() == eGeoStorageFloat64));
}

double
gaussianProfile(double s2)
{
    const double tail = std::exp(-kGaussianFalloff);

    return (std::exp(-kGaussianFalloff * s2) - tail) / (1. - tail);
}

double
cubicBSpline(double t)
{
    t = std::abs(t);
    if (t < 1.) {
        return 2. / 3. - t * t + 0.5 * t * t * t;
    }
    if (t < 2.) {
        const double u = 2. - t;

        return u * u * u / 6.;
    }

    return 0.;
}

std::uint64_t
mix64(std::uint64_t x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;

    return x ^ (x >> 31);
}

/** In (0, 1], from the voxel and the sample only. */
double
voxelSampleRandom(const openvdb::Coord& ijk,
                  std::size_t sample)
{
    std::uint64_t h = mix64(std::uint64_t(sample));
    h = mix64(h ^ std::uint64_t(std::uint32_t(ijk.x())));
    h = mix64(h ^ std::uint64_t(std::uint32_t(ijk.y())));
    h = mix64(h ^ std::uint64_t(std::uint32_t(ijk.z())));

    return double((h >> 11) + 1) * (1. / 9007199254740992.);
}

/** One splat of a point: the point itself, or one of its velocity blur copies. */
struct Sample {
    // Index space, where voxel centres are the integers.
    std::array<double, 3> q {};
    // Index units.
    double radius = 0.;
    // Multiplies the filter profile to give the weight w.
    double scale = 0.;
    std::size_t row = 0;
    bool nearestOnly = false;
    openvdb::Coord lo;
    openvdb::Coord hi;
};

struct Volume {
    std::string name;
    const GeoAttribute* attribute = nullptr;
    int components = 1;
    PyroRasterizeMethodEnum method = ePyroRasterizeMethodWeightedAverage;
    // components values per row.
    std::vector<float> values;
    // Per row: whether the row feeds this volume. Empty when every row does.
    std::vector<char> uses;
    openvdb::VecType vectorType = openvdb::VEC_INVARIANT;
    // Index among the volumes of the same component count.
    std::size_t slot = 0;
};

openvdb::VecType
vectorTypeOf(const std::string& name,
             GeoTypeInfoEnum typeInfo)
{
    if (name == "v") {
        return openvdb::VEC_CONTRAVARIANT_RELATIVE;
    }
    switch (typeInfo) {
    case eGeoTypeInfoVector:
        return openvdb::VEC_CONTRAVARIANT_RELATIVE;
    case eGeoTypeInfoNormal:
        return openvdb::VEC_COVARIANT_NORMALIZE;
    case eGeoTypeInfoPoint:
        return openvdb::VEC_CONTRAVARIANT_ABSOLUTE;
    default:
        return openvdb::VEC_INVARIANT;
    }
}

/** The profile of @p s at voxel @p ijk, before the sample's scale. */
double
profileAt(const Sample& s,
          PyroRasterizeFilterEnum filter,
          const openvdb::Coord& ijk)
{
    if (s.nearestOnly) {
        return ijk == s.lo ? 1. : 0.;
    }
    const double dx = double(ijk.x()) - s.q[0];
    const double dy = double(ijk.y()) - s.q[1];
    const double dz = double(ijk.z()) - s.q[2];
    if (filter == ePyroRasterizeFilterCubicSpline) {
        return cubicBSpline(dx) * cubicBSpline(dy) * cubicBSpline(dz);
    }
    const double s2 = (dx * dx + dy * dy + dz * dz) / (s.radius * s.radius);
    if (!(s2 < 1.)) {
        return 0.;
    }

    return filter == ePyroRasterizeFilterBox ? 1. : gaussianProfile(s2);
}

int
floorToInt(double v)
{
    return int(std::floor(v));
}

void
setFootprint(Sample& s,
             PyroRasterizeFilterEnum filter)
{
    if (filter == ePyroRasterizeFilterCubicSpline) {
        const openvdb::Coord base(floorToInt(s.q[0]), floorToInt(s.q[1]), floorToInt(s.q[2]));
        s.lo = base.offsetBy(-1);
        s.hi = base.offsetBy(2);

        return;
    }
    s.lo = openvdb::Coord(int(std::ceil(s.q[0] - s.radius)), int(std::ceil(s.q[1] - s.radius)), int(std::ceil(s.q[2] - s.radius)));
    s.hi = openvdb::Coord(floorToInt(s.q[0] + s.radius), floorToInt(s.q[1] + s.radius), floorToInt(s.q[2] + s.radius));
}

void
setNearestOnly(Sample& s)
{
    s.nearestOnly = true;
    s.lo = openvdb::Coord(int(std::lround(s.q[0])), int(std::lround(s.q[1])), int(std::lround(s.q[2])));
    s.hi = s.lo;
}

/**
 * The sum of profileAt() over the Box or Gaussian footprint of @p s, in time proportional to its
 * area rather than its volume: the voxels of one z column inside the sphere form one run, found
 * with the same test profileAt() makes, and the Gaussian's exponential factors per axis, so a
 * run's sum comes from prefix sums along z.
 **/
double
footprintTotal(const Sample& s,
               PyroRasterizeFilterEnum filter)
{
    if ((s.lo.x() > s.hi.x()) || (s.lo.y() > s.hi.y()) || (s.lo.z() > s.hi.z())) {
        return 0.;
    }
    const double r2 = s.radius * s.radius;
    const bool gaussian = filter == ePyroRasterizeFilterGaussian;
    const auto axisFactors = [&](int lo, int hi, double q) {
        std::vector<double> f(std::size_t(hi - lo + 1), 1.);
        if (gaussian) {
            for (int i = lo; i <= hi; ++i) {
                const double d = double(i) - q;
                f[std::size_t(i - lo)] = std::exp(-kGaussianFalloff * d * d / r2);
            }
        }

        return f;
    };
    const std::vector<double> fx = axisFactors(s.lo.x(), s.hi.x(), s.q[0]);
    const std::vector<double> fy = axisFactors(s.lo.y(), s.hi.y(), s.q[1]);
    const std::vector<double> fz = axisFactors(s.lo.z(), s.hi.z(), s.q[2]);
    std::vector<double> prefix(fz.size() + 1, 0.);
    for (std::size_t i = 0; i < fz.size(); ++i) {
        prefix[i + 1] = prefix[i] + fz[i];
    }
    const int nearestZ = std::min(s.hi.z(), std::max(s.lo.z(), int(std::lround(s.q[2]))));
    const double tail = std::exp(-kGaussianFalloff);
    double total = 0.;
    for (int x = s.lo.x(); x <= s.hi.x(); ++x) {
        const double dx = double(x) - s.q[0];
        for (int y = s.lo.y(); y <= s.hi.y(); ++y) {
            const double dy = double(y) - s.q[1];
            const double dxy2 = dx * dx + dy * dy;
            const auto inside = [&](int z) {
                const double dz = double(z) - s.q[2];

                return (dxy2 + dz * dz) / r2 < 1.;
            };
            if (!inside(nearestZ)) {
                continue;
            }
            const double half = std::sqrt(std::max(0., r2 - dxy2));
            int z0 = std::min(nearestZ, std::max(s.lo.z(), int(std::ceil(s.q[2] - half))));
            int z1 = std::max(nearestZ, std::min(s.hi.z(), floorToInt(s.q[2] + half)));
            while (z0 > s.lo.z() && inside(z0 - 1)) {
                --z0;
            }
            while (z0 < nearestZ && !inside(z0)) {
                ++z0;
            }
            while (z1 < s.hi.z() && inside(z1 + 1)) {
                ++z1;
            }
            while (z1 > nearestZ && !inside(z1)) {
                --z1;
            }
            const double count = double(z1 - z0 + 1);
            if (!gaussian) {
                total += count;
                continue;
            }
            const double run = prefix[std::size_t(z1 - s.lo.z() + 1)] - prefix[std::size_t(z0 - s.lo.z())];
            total += (fx[std::size_t(x - s.lo.x())] * fy[std::size_t(y - s.lo.y())] * run - tail * count) / (1. - tail);
        }
    }

    return total;
}

int
leafOrigin(int v)
{
    return v & ~(kLeafDim - 1);
}

struct LeafRef {
    openvdb::Coord origin;
    std::size_t sample = 0;
};

bool
leafRefLess(const LeafRef& a,
            const LeafRef& b)
{
    if (a.origin != b.origin) {
        return a.origin < b.origin;
    }

    return a.sample < b.sample;
}

struct LeafRange {
    openvdb::Coord origin;
    std::size_t begin = 0;
    std::size_t end = 0;
};

struct Accumulator {
    std::vector<double> sum;
    std::vector<double> weight;
    std::vector<double> best;
    std::vector<char> touched;

    void reset(int components)
    {
        sum.assign(kLeafVoxels * std::size_t(components), 0.);
        weight.assign(kLeafVoxels, 0.);
        best.assign(kLeafVoxels, -std::numeric_limits<double>::infinity());
        touched.assign(kLeafVoxels, 0);
    }
};

struct SplatInputs {
    PyroRasterizeFilterEnum filter = ePyroRasterizeFilterGaussian;
    const std::vector<Sample>* samples = nullptr;
    const std::vector<LeafRef>* refs = nullptr;
    const std::vector<double>* coverage = nullptr;
    const std::vector<Volume>* volumes = nullptr;
};

void
accumulate(const Volume& v,
           Accumulator& acc,
           std::size_t voxel,
           const float* a,
           double c,
           double w,
           const openvdb::Coord& ijk,
           std::size_t sample)
{
    double* sum = &acc.sum[voxel * std::size_t(v.components)];
    switch (v.method) {
    case ePyroRasterizeMethodWeightedAverage:
    case ePyroRasterizeMethodCoveredAverage:
        for (int k = 0; k < v.components; ++k) {
            sum[k] += c * w * double(a[k]);
        }
        acc.weight[voxel] += c * w;
        break;
    case ePyroRasterizeMethodAccumulated:
        for (int k = 0; k < v.components; ++k) {
            sum[k] += w * double(a[k]);
        }
        break;
    case ePyroRasterizeMethodStochastic:
        if (c * w > 0.) {
            const double key = std::log(voxelSampleRandom(ijk, sample)) / (c * w);
            if (key > acc.best[voxel]) {
                acc.best[voxel] = key;
                for (int k = 0; k < v.components; ++k) {
                    sum[k] = double(a[k]);
                }
            }
        }
        break;
    case ePyroRasterizeMethodMaximum:
        for (int k = 0; k < v.components; ++k) {
            sum[k] = acc.touched[voxel] ? std::max(sum[k], double(a[k])) : double(a[k]);
        }
        break;
    }
    acc.touched[voxel] = 1;
}

double
finalValue(const Volume& v,
           const Accumulator& acc,
           std::size_t voxel,
           int component)
{
    const double sum = acc.sum[voxel * std::size_t(v.components) + std::size_t(component)];
    const double weight = acc.weight[voxel];
    switch (v.method) {
    case ePyroRasterizeMethodWeightedAverage:
        return weight > 0. ? sum / weight : 0.;
    case ePyroRasterizeMethodCoveredAverage:
        return weight > 0. ? sum / weight * std::min(1., weight) : 0.;
    case ePyroRasterizeMethodAccumulated:
    case ePyroRasterizeMethodStochastic:
    case ePyroRasterizeMethodMaximum:
        break;
    }

    return sum;
}

/** Fills the leaves at @p range.origin of every volume a sample touches there, null elsewhere. */
void
splatLeaf(const SplatInputs& in,
          const LeafRange& range,
          std::unique_ptr<FloatLeaf>* floatLeaves,
          std::unique_ptr<VecLeaf>* vecLeaves)
{
    const std::vector<Volume>& volumes = *in.volumes;
    std::vector<Accumulator> acc(volumes.size());
    for (std::size_t i = 0; i < volumes.size(); ++i) {
        acc[i].reset(volumes[i].components);
    }
    const openvdb::Coord& o = range.origin;
    for (std::size_t r = range.begin; r < range.end; ++r) {
        const std::size_t sampleIndex = (*in.refs)[r].sample;
        const Sample& s = (*in.samples)[sampleIndex];
        const double c = (*in.coverage)[s.row];
        const int x0 = std::max(s.lo.x(), o.x());
        const int x1 = std::min(s.hi.x(), o.x() + kLeafDim - 1);
        const int y0 = std::max(s.lo.y(), o.y());
        const int y1 = std::min(s.hi.y(), o.y() + kLeafDim - 1);
        const int z0 = std::max(s.lo.z(), o.z());
        const int z1 = std::min(s.hi.z(), o.z() + kLeafDim - 1);
        for (int x = x0; x <= x1; ++x) {
            for (int y = y0; y <= y1; ++y) {
                for (int z = z0; z <= z1; ++z) {
                    const openvdb::Coord ijk(x, y, z);
                    const double w = profileAt(s, in.filter, ijk) * s.scale;
                    if (!(w > 0.)) {
                        continue;
                    }
                    const std::size_t voxel = std::size_t(FloatLeaf::coordToOffset(ijk));
                    for (std::size_t i = 0; i < volumes.size(); ++i) {
                        const Volume& v = volumes[i];
                        if (!v.uses.empty() && !v.uses[s.row]) {
                            continue;
                        }
                        accumulate(v, acc[i], voxel, &v.values[s.row * std::size_t(v.components)], c, w, ijk, sampleIndex);
                    }
                }
            }
        }
    }
    for (std::size_t i = 0; i < volumes.size(); ++i) {
        const Volume& v = volumes[i];
        const Accumulator& a = acc[i];
        if (std::find(a.touched.begin(), a.touched.end(), char(1)) == a.touched.end()) {
            continue;
        }
        if (v.components == 1) {
            std::unique_ptr<FloatLeaf> leaf(new FloatLeaf(o, 0.f, false));
            for (std::size_t voxel = 0; voxel < kLeafVoxels; ++voxel) {
                if (a.touched[voxel]) {
                    leaf->setValueOn(openvdb::Index(voxel), float(finalValue(v, a, voxel, 0)));
                }
            }
            floatLeaves[v.slot] = std::move(leaf);
        } else {
            std::unique_ptr<VecLeaf> leaf(new VecLeaf(o, openvdb::Vec3f(0.f, 0.f, 0.f), false));
            for (std::size_t voxel = 0; voxel < kLeafVoxels; ++voxel) {
                if (a.touched[voxel]) {
                    leaf->setValueOn(openvdb::Index(voxel),
                                     openvdb::Vec3f(float(finalValue(v, a, voxel, 0)),
                                                    float(finalValue(v, a, voxel, 1)),
                                                    float(finalValue(v, a, voxel, 2))));
                }
            }
            vecLeaves[v.slot] = std::move(leaf);
        }
    }
}

bool
fail(std::string* error,
     const std::string& message)
{
    if (error) {
        *error = message;
    }

    return false;
}

bool
stopped(const GeoVDBAbortFunc& aborted,
        std::string* error)
{
    if (aborted && aborted()) {
        return !fail(error, "aborted");
    }

    return false;
}

} // anonymous namespace

double
pyroRasterizeFilterVolume(PyroRasterizeFilterEnum filter,
                          double radius)
{
    const double r3 = radius * radius * radius;
    switch (filter) {
    case ePyroRasterizeFilterBox:
        return 4. / 3. * M_PI * r3;
    case ePyroRasterizeFilterGaussian: {
        const double k = kGaussianFalloff;
        const double tail = std::exp(-k);
        const double moment = std::sqrt(M_PI) * std::erf(std::sqrt(k)) / (4. * k * std::sqrt(k)) - tail / (2. * k);

        return 4. * M_PI * r3 * (moment - tail / 3.) / (1. - tail);
    }
    case ePyroRasterizeFilterCubicSpline:
        return r3 / 8.;
    }

    return 0.;
}

PyroRasterizeMethodEnum
pyroRasterizeMethodFor(const PyroRasterizeParams& params,
                       std::string_view name)
{
    if (name == params.coverageAttribute) {
        return ePyroRasterizeMethodAccumulated;
    }
    for (const PyroRasterizeRule& rule : params.rules) {
        if (geoNameMatchesPattern(rule.attributes, name)) {
            return rule.method;
        }
    }

    return params.normalizeByClampedCoverage ? ePyroRasterizeMethodCoveredAverage : ePyroRasterizeMethodWeightedAverage;
}

bool
pyroRasterize(const GeoDetail& source,
              const PyroRasterizeParams& params,
              GeoVDBConvertResult* result,
              std::string* error,
              const GeoVDBAbortFunc& aborted)
{
    const double h = params.voxelSize;
    if (!std::isfinite(h) || !(h > 0.)) {
        return fail(error, "The voxel size must be a positive number.");
    }
    geoInitializeOpenVDB();

    GeoElementMask mask;
    if (!geoSelectGroupAs(source, params.group, eGeoSelectionClassPoints, &mask, error)) {
        return false;
    }
    std::vector<GeoOffset> rows;
    source.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
        if ((std::size_t(point) < mask.size()) && mask[std::size_t(point)]) {
            rows.push_back(point);
        }
    });

    std::vector<std::string> notes;
    std::map<std::string, const GeoAttribute*> matched;
    const std::size_t attributeCount = source.attributeCount(eGeoAttribClassPoint);
    for (std::size_t i = 0; i < attributeCount; ++i) {
        const GeoAttribute& a = source.attribute(eGeoAttribClassPoint, i);
        if ((a.name() == GeoDetail::kPositionName) || !geoNameMatchesPattern(params.attributes, a.name())) {
            continue;
        }
        if (!isFloat(a) || ((a.tupleSize() != 1) && (a.tupleSize() != 3))) {
            notes.push_back("Attribute " + a.name() + " was skipped: only float attributes of one or three components "
                                                      "become volumes.");
            continue;
        }
        matched.emplace(a.name(), &a);
    }
    if (matched.empty()) {
        notes.push_back("No float point attribute matches Attributes, so no volume was made.");
    }

    const GeoAttribute* pscale = source.findAttribute(eGeoAttribClassPoint, "pscale");
    if (!isNumeric(pscale, 1)) {
        pscale = nullptr;
    }
    const GeoAttribute* coverageAttr = source.findAttribute(eGeoAttribClassPoint, params.coverageAttribute);
    if (!isNumeric(coverageAttr, 1)) {
        coverageAttr = nullptr;
    }
    const GeoAttribute* velocity = source.findAttribute(eGeoAttribClassPoint, "v");
    if (!isNumeric(velocity, 3)) {
        velocity = nullptr;
    }
    const GeoAttribute* sourceAttr = nullptr;
    if (params.useSourceAttribute) {
        sourceAttr = source.findAttribute(eGeoAttribClassPoint, params.sourceAttribute);
        if (sourceAttr && (sourceAttr->isArray() || (sourceAttr->storage() != eGeoStorageString))) {
            sourceAttr = nullptr;
        }
        if (!sourceAttr) {
            notes.push_back("The points have no string attribute " + params.sourceAttribute
                            + ", so every point feeds every volume.");
        }
    }
    const bool blur = params.velocityBlur && velocity;
    if (params.velocityBlur && !velocity) {
        notes.push_back("Velocity Blur is on but the points have no v, so they are not blurred.");
    }

    const std::size_t rowCount = rows.size();
    std::vector<double> coverage(rowCount, params.coverageScale);
    std::vector<Volume> volumes;
    std::size_t floatCount = 0;
    std::size_t vecCount = 0;
    for (const auto& [name, attr] : matched) {
        Volume v;
        v.name = name;
        v.attribute = attr;
        v.components = attr->tupleSize();
        v.values.resize(rowCount * std::size_t(v.components));
        if (sourceAttr) {
            v.uses.resize(rowCount);
        }
        v.method = pyroRasterizeMethodFor(params, name);
        v.vectorType = vectorTypeOf(name, attr->typeInfo());
        v.slot = v.components == 1 ? floatCount++ : vecCount++;
        volumes.push_back(std::move(v));
    }

    geoParallelFor(rowCount, [&](std::size_t r) {
        const std::size_t offset = std::size_t(rows[r]);
        if (coverageAttr) {
            coverage[r] = numericComponent(*coverageAttr, offset, 0) * params.coverageScale;
        }
        std::string_view sourceValue;
        if (sourceAttr) {
            sourceValue = sourceAttr->getString(offset);
        }
        for (Volume& v : volumes) {
            const GeoAttribute& a = *v.attribute;
            const double scale = v.name == params.coverageAttribute ? params.coverageScale : 1.;
            for (int k = 0; k < v.components; ++k) {
                v.values[r * std::size_t(v.components) + std::size_t(k)] = float(numericComponent(a, offset, k) * scale);
            }
            if (sourceAttr) {
                v.uses[r] = geoNameMatchesPattern(sourceValue, v.name) ? 1 : 0;
            }
        }
    });
    if (stopped(aborted, error)) {
        return false;
    }

    const int blurSamples = blur ? std::max(1, params.blurSamples) : 1;
    const double fps = params.framesPerSecond > 0. ? params.framesPerSecond : 1.;
    const double t0 = params.shutter * (params.shutterOffset - 1.) * 0.5 / fps;
    const double t1 = params.shutter * (params.shutterOffset + 1.) * 0.5 / fps;
    const PyroRasterizeFilterEnum filter = params.filter;
    std::vector<Sample> samples(rowCount * std::size_t(blurSamples));
    const auto prepare = [&](std::size_t r) {
        const GeoOffset point = rows[r];
        const std::array<double, 3> p = source.pointPosition(point);
        const double radius = std::abs((pscale ? numericComponent(*pscale, std::size_t(point), 0) : 1.) * params.particleScale);
        std::array<double, 3> vel { 0., 0., 0. };
        if (blur) {
            for (int k = 0; k < 3; ++k) {
                vel[std::size_t(k)] = numericComponent(*velocity, std::size_t(point), k);
            }
        }
        const double share = 1. / double(blurSamples);
        for (int b = 0; b < blurSamples; ++b) {
            const double t = blurSamples == 1 ? (blur ? 0.5 * (t0 + t1) : 0.) : t0 + (t1 - t0) * double(b) / double(blurSamples - 1);
            Sample& s = samples[r * std::size_t(blurSamples) + std::size_t(b)];
            s.row = r;
            for (int k = 0; k < 3; ++k) {
                s.q[std::size_t(k)] = (p[std::size_t(k)] + vel[std::size_t(k)] * t) / h;
            }
            if (filter == ePyroRasterizeFilterCubicSpline) {
                s.radius = 2.;
                s.scale = share;
                setFootprint(s, filter);
                continue;
            }
            s.radius = std::max(radius, params.minimumFilterSize * h) / h;
            if (!(radius > 0.) || !(s.radius > 0.)) {
                continue;
            }
            setFootprint(s, filter);
            double total = footprintTotal(s, filter);
            if (!(total > 0.)) {
                setNearestOnly(s);
                total = 1.;
            }
            s.scale = share * pyroRasterizeFilterVolume(filter, radius) / (h * h * h * total);
        }
    };
    for (std::size_t first = 0; first < rowCount; first += kRowBatch) {
        geoParallelFor(std::min(kRowBatch, rowCount - first), [&](std::size_t i) { prepare(first + i); });
        if (stopped(aborted, error)) {
            return false;
        }
    }

    std::vector<std::size_t> live;
    live.reserve(samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        if (samples[i].scale > 0.) {
            live.push_back(i);
        }
    }
    std::vector<std::size_t> firstRef(live.size() + 1, 0);
    geoParallelFor(live.size(), [&](std::size_t i) {
        const Sample& s = samples[live[i]];
        std::size_t n = 1;
        for (int k = 0; k < 3; ++k) {
            n *= std::size_t((leafOrigin(s.hi[std::size_t(k)]) - leafOrigin(s.lo[std::size_t(k)])) / kLeafDim + 1);
        }
        firstRef[i + 1] = n;
    });
    for (std::size_t i = 0; i < live.size(); ++i) {
        firstRef[i + 1] += firstRef[i];
    }
    std::vector<LeafRef> refs(firstRef.back());
    geoParallelFor(live.size(), [&](std::size_t i) {
        const Sample& s = samples[live[i]];
        std::size_t out = firstRef[i];
        for (int x = leafOrigin(s.lo.x()); x <= leafOrigin(s.hi.x()); x += kLeafDim) {
            for (int y = leafOrigin(s.lo.y()); y <= leafOrigin(s.hi.y()); y += kLeafDim) {
                for (int z = leafOrigin(s.lo.z()); z <= leafOrigin(s.hi.z()); z += kLeafDim) {
                    refs[out++] = LeafRef { openvdb::Coord(x, y, z), live[i] };
                }
            }
        }
    });
    std::sort(refs.begin(), refs.end(), leafRefLess);
    std::vector<LeafRange> leaves;
    for (std::size_t i = 0; i < refs.size();) {
        LeafRange range;
        range.origin = refs[i].origin;
        range.begin = i;
        while ((i < refs.size()) && (refs[i].origin == range.origin)) {
            ++i;
        }
        range.end = i;
        leaves.push_back(range);
    }
    if (stopped(aborted, error)) {
        return false;
    }

    std::vector<openvdb::FloatGrid::Ptr> floatGrids;
    std::vector<openvdb::Vec3fGrid::Ptr> vecGrids;
    for (std::size_t i = 0; i < floatCount; ++i) {
        floatGrids.push_back(openvdb::FloatGrid::create(0.f));
    }
    for (std::size_t i = 0; i < vecCount; ++i) {
        vecGrids.push_back(openvdb::Vec3fGrid::create(openvdb::Vec3f(0.f, 0.f, 0.f)));
    }

    SplatInputs in;
    in.filter = filter;
    in.samples = &samples;
    in.refs = &refs;
    in.coverage = &coverage;
    in.volumes = &volumes;
    if (!volumes.empty()) {
        for (std::size_t first = 0; first < leaves.size(); first += kLeafBatch) {
            const std::size_t count = std::min(kLeafBatch, leaves.size() - first);
            std::vector<std::unique_ptr<FloatLeaf>> floatLeaves(count * floatCount);
            std::vector<std::unique_ptr<VecLeaf>> vecLeaves(count * vecCount);
            geoParallelFor(count, [&](std::size_t i) { splatLeaf(in, leaves[first + i], floatLeaves.data() + i * floatCount, vecLeaves.data() + i * vecCount); }, 2);
            for (std::size_t i = 0; i < count; ++i) {
                for (std::size_t g = 0; g < floatCount; ++g) {
                    if (std::unique_ptr<FloatLeaf>& leaf = floatLeaves[i * floatCount + g]) {
                        floatGrids[g]->tree().addLeaf(leaf.release());
                    }
                }
                for (std::size_t g = 0; g < vecCount; ++g) {
                    if (std::unique_ptr<VecLeaf>& leaf = vecLeaves[i * vecCount + g]) {
                        vecGrids[g]->tree().addLeaf(leaf.release());
                    }
                }
            }
            if (stopped(aborted, error)) {
                return false;
            }
        }
    }

    result->grids.clear();
    std::ostringstream summary;
    summary << rowCount << " points";
    if (blur) {
        summary << " in " << blurSamples << " blur samples each";
    }
    summary << " made " << volumes.size() << (volumes.size() == 1 ? " volume." : " volumes.");
    result->notes.push_back(summary.str());
    result->notes.insert(result->notes.end(), notes.begin(), notes.end());
    for (const Volume& v : volumes) {
        openvdb::GridBase::Ptr grid;
        if (v.components == 1) {
            const openvdb::FloatGrid::Ptr& g = floatGrids[v.slot];
            g->setGridClass(geoNameMatchesPattern(params.visibleVolumes, v.name) ? openvdb::GRID_FOG_VOLUME : openvdb::GRID_UNKNOWN);
            grid = g;
        } else {
            const openvdb::Vec3fGrid::Ptr& g = vecGrids[v.slot];
            g->setGridClass(openvdb::GRID_UNKNOWN);
            g->setVectorType(v.vectorType);
            grid = g;
        }
        grid->setName(v.name);
        grid->setTransform(openvdb::math::Transform::createLinearTransform(h));
        result->notes.push_back(geoVDBMemoryNote(v.name, *grid));
        result->grids.push_back(GeoVDBConvertGrid { v.name, grid });
    }

    return true;
}

NATRON_NAMESPACE_EXIT
