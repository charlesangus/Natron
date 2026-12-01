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

#include "GeoPointDeform.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/Geo/GeoPage.h"
#include "Engine/Geo/GeoPointTree.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"

NATRON_NAMESPACE_ENTER

namespace {
using GeoAttribOps::Vec3;

// Row-major.
typedef std::array<double, 9> Mat3;
// w, x, y, z.
typedef std::array<double, 4> Quat;

constexpr double kInfinity = std::numeric_limits<double>::infinity();
// A local frame needs at least this many neighbours to fix a rotation.
constexpr int kFrameNeighbours = 3;

Mat3
identity3()
{
    return { 1., 0., 0., 0., 1., 0., 0., 0., 1. };
}

Vec3
apply3(const Mat3& m,
       const Vec3& v)
{
    return { m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[3] * v[0] + m[4] * v[1] + m[5] * v[2], m[6] * v[0] + m[7] * v[1] + m[8] * v[2] };
}

double
determinant3(const Mat3& m)
{
    return m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
}

bool
inverse3(const Mat3& m,
         Mat3* out)
{
    const double det = determinant3(m);
    if (!(std::abs(det) > 0.) || !std::isfinite(det)) {
        return false;
    }
    const double s = 1. / det;
    *out = { (m[4] * m[8] - m[5] * m[7]) * s, (m[2] * m[7] - m[1] * m[8]) * s, (m[1] * m[5] - m[2] * m[4]) * s,
             (m[5] * m[6] - m[3] * m[8]) * s, (m[0] * m[8] - m[2] * m[6]) * s, (m[2] * m[3] - m[0] * m[5]) * s,
             (m[3] * m[7] - m[4] * m[6]) * s, (m[1] * m[6] - m[0] * m[7]) * s, (m[0] * m[4] - m[1] * m[3]) * s };

    return true;
}

Mat3
multiply3(const Mat3& a,
          const Mat3& b)
{
    Mat3 out;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            double s = 0.;
            for (int k = 0; k < 3; ++k) {
                s += a[(std::size_t)(r * 3 + k)] * b[(std::size_t)(k * 3 + c)];
            }
            out[(std::size_t)(r * 3 + c)] = s;
        }
    }

    return out;
}

Mat3
transpose3(const Mat3& m)
{
    return { m[0], m[3], m[6], m[1], m[4], m[7], m[2], m[5], m[8] };
}

Mat3
quaternionMatrix(const Quat& q)
{
    const double w = q[0], x = q[1], y = q[2], z = q[3];

    return { 1. - 2. * (y * y + z * z), 2. * (x * y - z * w), 2. * (x * z + y * w),
             2. * (x * y + z * w), 1. - 2. * (x * x + z * z), 2. * (y * z - x * w),
             2. * (x * z - y * w), 2. * (y * z + x * w), 1. - 2. * (x * x + y * y) };
}

Quat
quaternionMultiply(const Quat& a,
                   const Quat& b)
{
    return { a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3],
             a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2],
             a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1],
             a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0] };
}

bool
normalizeQuat(Quat& q)
{
    const double l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(l > 0.) || !std::isfinite(l)) {
        return false;
    }
    for (double& c : q) {
        c /= l;
    }

    return true;
}

// The eigenvector of the largest eigenvalue of a symmetric 4x4 matrix, by cyclic Jacobi rotations.
Quat
largestEigenvector(std::array<double, 16> a)
{
    std::array<double, 16> v = { 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1., 0., 0., 0., 0., 1. };
    for (int sweep = 0; sweep < 64; ++sweep) {
        double off = 0.;
        double diagonal = 0.;
        for (int p = 0; p < 4; ++p) {
            diagonal += std::abs(a[(std::size_t)(p * 4 + p)]);
            for (int q = p + 1; q < 4; ++q) {
                off += std::abs(a[(std::size_t)(p * 4 + q)]);
            }
        }
        if (off <= 1e-15 * diagonal || off == 0.) {
            break;
        }
        for (int p = 0; p < 4; ++p) {
            for (int q = p + 1; q < 4; ++q) {
                const double apq = a[(std::size_t)(p * 4 + q)];
                if (apq == 0.) {
                    continue;
                }
                const double app = a[(std::size_t)(p * 4 + p)];
                const double aqq = a[(std::size_t)(q * 4 + q)];
                const double theta = (aqq - app) / (2. * apq);
                const double t = (theta >= 0. ? 1. : -1.) / (std::abs(theta) + std::sqrt(theta * theta + 1.));
                const double c = 1. / std::sqrt(t * t + 1.);
                const double s = t * c;
                for (int k = 0; k < 4; ++k) {
                    const double akp = a[(std::size_t)(k * 4 + p)];
                    const double akq = a[(std::size_t)(k * 4 + q)];
                    a[(std::size_t)(k * 4 + p)] = c * akp - s * akq;
                    a[(std::size_t)(k * 4 + q)] = s * akp + c * akq;
                }
                for (int k = 0; k < 4; ++k) {
                    const double apk = a[(std::size_t)(p * 4 + k)];
                    const double aqk = a[(std::size_t)(q * 4 + k)];
                    a[(std::size_t)(p * 4 + k)] = c * apk - s * aqk;
                    a[(std::size_t)(q * 4 + k)] = s * apk + c * aqk;
                }
                for (int k = 0; k < 4; ++k) {
                    const double vkp = v[(std::size_t)(k * 4 + p)];
                    const double vkq = v[(std::size_t)(k * 4 + q)];
                    v[(std::size_t)(k * 4 + p)] = c * vkp - s * vkq;
                    v[(std::size_t)(k * 4 + q)] = s * vkp + c * vkq;
                }
            }
        }
    }
    int best = 0;
    for (int i = 1; i < 4; ++i) {
        if (a[(std::size_t)(i * 4 + i)] > a[(std::size_t)(best * 4 + best)]) {
            best = i;
        }
    }
    Quat q = { v[(std::size_t)best], v[(std::size_t)(4 + best)], v[(std::size_t)(8 + best)], v[(std::size_t)(12 + best)] };
    if (!normalizeQuat(q)) {
        return { 1., 0., 0., 0. };
    }
    for (double c : q) {
        if (c != 0.) {
            if (c < 0.) {
                for (double& d : q) {
                    d = -d;
                }
            }
            break;
        }
    }

    return q;
}

// The rotation best carrying the rest offsets onto the deformed ones (Horn's closed form).
Quat
bestRotation(const Mat3& s)
{
    const double sxx = s[0], sxy = s[1], sxz = s[2];
    const double syx = s[3], syy = s[4], syz = s[5];
    const double szx = s[6], szy = s[7], szz = s[8];
    const std::array<double, 16> n = {
        sxx + syy + szz,
        syz - szy,
        szx - sxz,
        sxy - syx,
        syz - szy,
        sxx - syy - szz,
        sxy + syx,
        szx + sxz,
        szx - sxz,
        sxy + syx,
        -sxx + syy - szz,
        syz + szy,
        sxy - syx,
        szx + sxz,
        syz + szy,
        -sxx - syy + szz,
    };

    return largestEigenvector(n);
}

struct LocalTransform {
    Mat3 position = identity3();
    Mat3 normal = identity3();
    Quat rotation = { 1., 0., 0., 0. };
};

LocalTransform
localTransform(std::size_t restPoint,
               std::span<const GeoIndex> neighbours,
               const std::vector<Vec3>& rest,
               const std::vector<Vec3>& deformed,
               bool rigid)
{
    Mat3 cross = { 0., 0., 0., 0., 0., 0., 0., 0., 0. };
    Mat3 spread = cross;
    const Vec3& r0 = rest[restPoint];
    const Vec3& d0 = deformed[restPoint];
    for (GeoIndex n : neighbours) {
        const Vec3& r = rest[(std::size_t)n];
        const Vec3& d = deformed[(std::size_t)n];
        const Vec3 a = { r[0] - r0[0], r[1] - r0[1], r[2] - r0[2] };
        const Vec3 b = { d[0] - d0[0], d[1] - d0[1], d[2] - d0[2] };
        for (std::size_t i = 0; i < 3; ++i) {
            for (std::size_t j = 0; j < 3; ++j) {
                cross[i * 3 + j] += a[i] * b[j];
                spread[i * 3 + j] += a[i] * a[j];
            }
        }
    }
    LocalTransform t;
    t.rotation = bestRotation(cross);
    t.position = quaternionMatrix(t.rotation);
    t.normal = t.position;
    if (rigid) {
        return t;
    }
    const double trace = spread[0] + spread[4] + spread[8];
    Mat3 spreadInverse;
    if (!(trace > 0.) || !(determinant3(spread) > 1e-12 * trace * trace * trace) || !inverse3(spread, &spreadInverse)) {
        return t;
    }
    // cross holds a b^T summed; the linear map taking a to b is (sum b a^T)(sum a a^T)^-1.
    const Mat3 linear = multiply3(transpose3(cross), spreadInverse);
    Mat3 linearInverse;
    if (!inverse3(linear, &linearInverse)) {
        return t;
    }
    t.position = linear;
    t.normal = transpose3(linearInverse);

    return t;
}

struct PieceKeys {
    bool used = false;
    std::vector<std::string> geometry;
    std::vector<std::string> rest;
};

bool
readPieceKeys(const GeoDetail& detail,
              const std::string& name,
              const char* inputLabel,
              std::vector<std::string>* out,
              std::string* error)
{
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, name);
    if (!attribute) {
        *error = "GeoPointDeform's piece attribute '" + name + "' is not a point attribute of the " + inputLabel + ".";

        return false;
    }
    if (attribute->desc().isArray || attribute->tupleSize() != 1) {
        *error = "GeoPointDeform's piece attribute '" + name + "' must have one component and not be an array.";

        return false;
    }
    out->assign(detail.elementOffsetSize(eGeoAttribClassPoint), std::string());
    if (attribute->desc().storage == eGeoStorageString) {
        for (std::size_t offset = 0; offset < out->size(); ++offset) {
            (*out)[offset] = std::string(attribute->getString(offset));
        }

        return true;
    }
    if (!GeoAttribOps::requireNumeric(*attribute, error)) {
        return false;
    }
    std::vector<double> values;
    GeoAttribOps::readAll(*attribute, values);
    for (std::size_t offset = 0; offset < out->size() && offset < values.size(); ++offset) {
        (*out)[offset] = std::to_string(std::llround(values[offset]));
    }

    return true;
}

std::vector<Vec3>
densePositions(const GeoDetail& detail,
               std::vector<GeoOffset>* offsets = nullptr)
{
    std::vector<Vec3> out;
    out.reserve(static_cast<std::size_t>(detail.pointCount()));
    detail.pointMap().forEachLive([&](GeoIndex, GeoOffset offset) {
        out.push_back(detail.pointPosition(offset));
        if (offsets) {
            offsets->push_back(offset);
        }
    });

    return out;
}

void
weigh(const GeoPointDeformParams& params,
      const Vec3& x,
      const std::vector<Vec3>& rest,
      const std::vector<GeoIndex>& captured,
      std::vector<double>& weights)
{
    const std::size_t n = captured.size();
    weights.assign(n, 0.);
    std::vector<double> distances(n);
    double farthest = 0.;
    bool coincident = false;
    for (std::size_t i = 0; i < n; ++i) {
        const Vec3& r = rest[(std::size_t)captured[i]];
        const double dx = x[0] - r[0], dy = x[1] - r[1], dz = x[2] - r[2];
        distances[i] = std::sqrt(dx * dx + dy * dy + dz * dz);
        farthest = std::max(farthest, distances[i]);
        coincident = coincident || distances[i] == 0.;
    }
    if (coincident) {
        for (std::size_t i = 0; i < n; ++i) {
            weights[i] = distances[i] == 0. ? 1. : 0.;
        }
    } else if (params.falloff == eGeoPointDeformFalloffElendt) {
        // Min Points can capture past the radius; widen the kernel so those keep some weight.
        const double reach = std::max(params.radius, farthest * (1. + 1e-6));
        for (std::size_t i = 0; i < n; ++i) {
            const double a2 = (distances[i] / reach) * (distances[i] / reach);
            weights[i] = std::max(0., 1. - (4. / 9.) * a2 * a2 * a2 + (17. / 9.) * a2 * a2 - (22. / 9.) * a2);
        }
    } else {
        for (std::size_t i = 0; i < n; ++i) {
            weights[i] = 1. / (distances[i] * distances[i]);
        }
    }
    double sum = 0.;
    for (double w : weights) {
        sum += w;
    }
    if (!(sum > 0.) || !std::isfinite(sum)) {
        for (double& w : weights) {
            w = 1. / (double)n;
        }

        return;
    }
    for (double& w : weights) {
        w /= sum;
    }
}

struct Trees {
    // One tree over every rest point, or one per piece value.
    std::shared_ptr<const GeoPointTree> all;
    std::map<std::string, std::shared_ptr<const GeoPointTree>> pieces;

    const GeoPointTree* find(const std::string* piece) const
    {
        if (!piece) {
            return all.get();
        }
        const auto it = pieces.find(*piece);

        return it == pieces.end() ? nullptr : it->second.get();
    }
};

void
query(const GeoPointTree& tree,
      const Vec3& x,
      double radius,
      int minPoints,
      int maxPoints,
      std::vector<GeoIndex>& out)
{
    tree.within(x, radius, maxPoints, out);
    if ((std::int64_t)out.size() < (std::int64_t)minPoints) {
        tree.within(x, kInfinity, minPoints, out);
    }
}

GeoCaptureConstPtr
capturePoints(const std::vector<Vec3>& positions,
              const GeoElementMask& mask,
              const GeoDetail& restDetail,
              const std::vector<Vec3>& rest,
              const std::vector<GeoOffset>& restOffsets,
              const PieceKeys& pieces,
              const GeoPointDeformParams& params)
{
    Trees trees;
    std::vector<const std::string*> restPiece(rest.size(), nullptr);
    if (pieces.used) {
        std::map<std::string, std::vector<GeoIndex>> members;
        for (std::size_t n = 0; n < rest.size(); ++n) {
            const std::string& key = pieces.rest[(std::size_t)restOffsets[n]];
            members[key].push_back((GeoIndex)n);
        }
        for (const auto& [key, indices] : members) {
            std::vector<std::array<double, 3>> at;
            at.reserve(indices.size());
            for (GeoIndex n : indices) {
                at.push_back(rest[(std::size_t)n]);
            }
            trees.pieces.emplace(key, std::make_shared<GeoPointTree>(std::span<const std::array<double, 3>>(at), std::span<const GeoIndex>(indices)));
        }
        for (std::size_t n = 0; n < rest.size(); ++n) {
            restPiece[n] = &trees.pieces.find(pieces.rest[(std::size_t)restOffsets[n]])->first;
        }
    } else {
        trees.all = restDetail.pointTree();
    }

    std::vector<std::vector<GeoIndex>> capturedOf(mask.size());
    std::vector<std::vector<double>> weightsOf(mask.size());
    geoParallelFor(mask.size(), [&](std::size_t offset) {
        if (!mask[offset]) {
            return;
        }
        const GeoPointTree* tree = trees.find(pieces.used ? &pieces.geometry[offset] : nullptr);
        if (!tree || tree->size() == 0) {
            return;
        }
        query(*tree, positions[offset], params.radius, params.minPoints, params.maxPoints, capturedOf[offset]);
        if (!capturedOf[offset].empty()) {
            weigh(params, positions[offset], rest, capturedOf[offset], weightsOf[offset]);
        }
    });

    auto capture = std::make_shared<GeoCapture>();
    capture->starts.assign(mask.size() + 1, 0);
    std::vector<char> used(rest.size(), 0);
    std::size_t total = 0;
    for (std::size_t offset = 0; offset < mask.size(); ++offset) {
        capture->starts[offset] = total;
        total += capturedOf[offset].size();
    }
    capture->starts[mask.size()] = total;
    capture->restPoints.reserve(total);
    capture->weights.reserve(total);
    for (std::size_t offset = 0; offset < mask.size(); ++offset) {
        for (std::size_t i = 0; i < capturedOf[offset].size(); ++i) {
            capture->restPoints.push_back(capturedOf[offset][i]);
            capture->weights.push_back(weightsOf[offset][i]);
            used[(std::size_t)capturedOf[offset][i]] = 1;
        }
    }

    // The query finds the rest point itself too, so it asks for one more than the frame uses.
    const int frameMax = std::max(params.maxPoints, kFrameNeighbours) + 1;
    const int frameMin = std::max(params.minPoints, kFrameNeighbours) + 1;
    std::vector<std::vector<GeoIndex>> neighboursOf(rest.size());
    geoParallelFor(rest.size(), [&](std::size_t n) {
        if (!used[n]) {
            return;
        }
        const GeoPointTree* tree = trees.find(restPiece[n]);
        if (!tree) {
            return;
        }
        std::vector<GeoIndex>& out = neighboursOf[n];
        query(*tree, rest[n], params.radius, frameMin, frameMax, out);
        out.erase(std::remove(out.begin(), out.end(), (GeoIndex)n), out.end());
    });
    capture->frameStarts.assign(rest.size() + 1, 0);
    std::size_t frameTotal = 0;
    for (std::size_t n = 0; n < rest.size(); ++n) {
        capture->frameStarts[n] = frameTotal;
        frameTotal += neighboursOf[n].size();
    }
    capture->frameStarts[rest.size()] = frameTotal;
    capture->frameNeighbours.reserve(frameTotal);
    for (const std::vector<GeoIndex>& list : neighboursOf) {
        capture->frameNeighbours.insert(capture->frameNeighbours.end(), list.begin(), list.end());
    }

    return capture;
}

U64
paramsKey(const GeoPointDeformParams& params,
          const GeoDetail& geometry)
{
    U64 h = GeoCaptureCache::combineDouble(0x506f696e74446566ULL, params.radius);
    h = GeoCaptureCache::combine(h, (U64)(std::int64_t)params.minPoints);
    h = GeoCaptureCache::combine(h, (U64)(std::int64_t)params.maxPoints);
    h = GeoCaptureCache::combine(h, (U64)params.falloff);
    h = GeoCaptureCache::combine(h, (U64)params.pieceAttribute.size());
    for (char c : params.pieceAttribute) {
        h = GeoCaptureCache::combine(h, (U64)(unsigned char)c);
    }
    if (!params.pieceAttribute.empty()) {
        if (const GeoAttribute* piece = geometry.findAttribute(eGeoAttribClassPoint, params.pieceAttribute)) {
            h = GeoCaptureCache::combine(h, piece->contentHash());
        }
    }

    return h;
}

bool
vectorAttribute(const GeoDetail& detail,
                const char* name,
                int tupleSize,
                GeoAttributeDesc* desc)
{
    const GeoAttribute* attribute = detail.findAttribute(eGeoAttribClassPoint, name);
    if (!attribute || attribute->desc().isArray || attribute->tupleSize() != tupleSize) {
        return false;
    }
    if (attribute->desc().storage != eGeoStorageFloat32 && attribute->desc().storage != eGeoStorageFloat64) {
        return false;
    }
    *desc = attribute->desc();

    return true;
}
} // anonymous namespace

bool
geoPointDeform(GeoDetailBuilder& builder,
               const GeoDetail& rest,
               const GeoDetail& deformed,
               const GeoPointDeformParams& params,
               GeoCaptureCache* cache,
               std::string* errorMessage)
{
    auto fail = [errorMessage](const std::string& message) {
        if (errorMessage) {
            *errorMessage = message;
        }

        return false;
    };
    try {
        if (rest.pointCount() != deformed.pointCount()) {
            return fail("GeoPointDeform's Rest Points have " + std::to_string(rest.pointCount()) + " points but its Deformed Points have "
                        + std::to_string(deformed.pointCount()) + "; they must have the same points.");
        }
        if (!(params.radius > 0.) || !std::isfinite(params.radius)) {
            return fail("GeoPointDeform needs a positive Radius.");
        }
        if (params.maxPoints < 1) {
            return fail("GeoPointDeform needs Max Points of at least 1.");
        }
        std::string error;
        const GeoDetail& geometry = builder.detail();
        GeoElementMask mask;
        if (!geoSelectElements(geometry, eGeoAttribClassPoint, params.group, &mask, &error)) {
            return fail(error);
        }
        PieceKeys pieces;
        if (!params.pieceAttribute.empty()) {
            pieces.used = true;
            if (!readPieceKeys(geometry, params.pieceAttribute, "Geometry", &pieces.geometry, &error)
                || !readPieceKeys(rest, params.pieceAttribute, "Rest Points", &pieces.rest, &error)) {
                return fail(error);
            }
        }
        std::vector<double> maskValues;
        int maskStride = 0;
        if (params.enableMask && !params.maskAttribute.empty()) {
            const GeoAttribute* attribute = geometry.findAttribute(eGeoAttribClassPoint, params.maskAttribute);
            if (!attribute) {
                return fail("GeoPointDeform's mask attribute '" + params.maskAttribute + "' is not a point attribute of the Geometry.");
            }
            if (!GeoAttribOps::requireNumeric(*attribute, &error)) {
                return fail(error);
            }
            GeoAttribOps::readAll(*attribute, maskValues);
            maskStride = attribute->tupleSize();
        }

        const std::vector<Vec3> positions = geoPointPositions(geometry);
        std::vector<GeoOffset> restOffsets;
        const std::vector<Vec3> restPositions = densePositions(rest, &restOffsets);
        const std::vector<Vec3> deformedPositions = densePositions(deformed);

        auto compute = [&](std::string*) {
            return capturePoints(positions, mask, rest, restPositions, restOffsets, pieces, params);
        };
        GeoCaptureConstPtr capture;
        if (cache) {
            const GeoCaptureKey key { GeoCaptureCache::geometryKey(geometry, mask), rest.contentHash(), paramsKey(params, geometry) };
            capture = cache->findOrCapture(key, compute, &error);
        } else {
            capture = compute(&error);
        }
        if (!capture) {
            return fail(error);
        }

        std::vector<char> used(restPositions.size(), 0);
        for (GeoIndex n : capture->restPoints) {
            used[(std::size_t)n] = 1;
        }
        std::vector<LocalTransform> transforms(restPositions.size());
        geoParallelFor(restPositions.size(), [&](std::size_t n) {
            if (!used[n]) {
                return;
            }
            const std::size_t begin = capture->frameStarts[n];
            const std::size_t end = capture->frameStarts[n + 1];
            transforms[n] = localTransform(n, std::span<const GeoIndex>(capture->frameNeighbours.data() + begin, end - begin), restPositions,
                                           deformedPositions, params.rigidProjection);
        });

        auto maskAt = [&](std::size_t offset) {
            if (!params.enableMask) {
                return 1.;
            }
            double m = params.mask;
            if (maskStride > 0 && offset * (std::size_t)maskStride < maskValues.size()) {
                m *= maskValues[offset * (std::size_t)maskStride];
            }

            return m;
        };

        std::vector<Vec3> moved(mask.size());
        geoParallelFor(mask.size(), [&](std::size_t offset) {
            const std::size_t begin = capture->starts[offset];
            const std::size_t end = capture->starts[offset + 1];
            const Vec3& x = positions[offset];
            moved[offset] = x;
            if (!mask[offset] || begin == end) {
                return;
            }
            Vec3 sum = { 0., 0., 0. };
            for (std::size_t e = begin; e < end; ++e) {
                const std::size_t j = (std::size_t)capture->restPoints[e];
                const Vec3& r = restPositions[j];
                const Vec3& d = deformedPositions[j];
                const Vec3 local = apply3(transforms[j].position, { x[0] - r[0], x[1] - r[1], x[2] - r[2] });
                const double w = capture->weights[e];
                for (std::size_t c = 0; c < 3; ++c) {
                    sum[c] += w * (d[c] + local[c]);
                }
            }
            const double m = maskAt(offset);
            for (std::size_t c = 0; c < 3; ++c) {
                moved[offset][c] = x[c] + m * (sum[c] - x[c]);
            }
        });

        GeoAttributeDesc normalDesc;
        if (params.deformNormals && vectorAttribute(geometry, "N", 3, &normalDesc)) {
            GeoAttribute* normals = GeoAttribOps::writableNumericAttribute(builder, eGeoAttribClassPoint, normalDesc, &error);
            if (!normals) {
                return fail(error);
            }
            GeoAttribOps::editSelected(*normals, mask, [&](std::size_t offset, double* tuple) {
                const std::size_t begin = capture->starts[offset];
                const std::size_t end = capture->starts[offset + 1];
                if (begin == end) {
                    return;
                }
                const Vec3 n = { tuple[0], tuple[1], tuple[2] };
                const double length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                Vec3 sum = { 0., 0., 0. };
                for (std::size_t e = begin; e < end; ++e) {
                    const Vec3 t = apply3(transforms[(std::size_t)capture->restPoints[e]].normal, n);
                    for (std::size_t c = 0; c < 3; ++c) {
                        sum[c] += capture->weights[e] * t[c];
                    }
                }
                const double m = maskAt(offset);
                Vec3 out;
                for (std::size_t c = 0; c < 3; ++c) {
                    out[c] = n[c] + m * (sum[c] - n[c]);
                }
                const double outLength = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
                if (outLength > 0. && std::isfinite(outLength)) {
                    for (std::size_t c = 0; c < 3; ++c) {
                        tuple[c] = out[c] * (length / outLength);
                    }
                }
            });
        }

        GeoAttributeDesc orientDesc;
        if (params.deformOrient && vectorAttribute(geometry, "orient", 4, &orientDesc)) {
            GeoAttribute* orient = GeoAttribOps::writableNumericAttribute(builder, eGeoAttribClassPoint, orientDesc, &error);
            if (!orient) {
                return fail(error);
            }
            GeoAttribOps::editSelected(*orient, mask, [&](std::size_t offset, double* tuple) {
                const std::size_t begin = capture->starts[offset];
                const std::size_t end = capture->starts[offset + 1];
                if (begin == end) {
                    return;
                }
                const Quat& first = transforms[(std::size_t)capture->restPoints[begin]].rotation;
                Quat blend = { 0., 0., 0., 0. };
                for (std::size_t e = begin; e < end; ++e) {
                    const Quat& q = transforms[(std::size_t)capture->restPoints[e]].rotation;
                    const double sign = (q[0] * first[0] + q[1] * first[1] + q[2] * first[2] + q[3] * first[3]) < 0. ? -1. : 1.;
                    for (std::size_t c = 0; c < 4; ++c) {
                        blend[c] += sign * capture->weights[e] * q[c];
                    }
                }
                if (!normalizeQuat(blend)) {
                    return;
                }
                const Quat original = { tuple[3], tuple[0], tuple[1], tuple[2] };
                Quat rotated = quaternionMultiply(blend, original);
                const double m = maskAt(offset);
                const double sign = (rotated[0] * original[0] + rotated[1] * original[1] + rotated[2] * original[2] + rotated[3] * original[3]) < 0.
                    ? -1.
                    : 1.;
                Quat out;
                for (std::size_t c = 0; c < 4; ++c) {
                    out[c] = original[c] + m * (sign * rotated[c] - original[c]);
                }
                if (!normalizeQuat(out)) {
                    return;
                }
                tuple[0] = out[1];
                tuple[1] = out[2];
                tuple[2] = out[3];
                tuple[3] = out[0];
            });
        }

        for (std::size_t offset = 0; offset < mask.size(); ++offset) {
            if (mask[offset] && capture->starts[offset] != capture->starts[offset + 1]) {
                builder.setPointPosition((GeoOffset)offset, moved[offset][0], moved[offset][1], moved[offset][2]);
            }
        }
    } catch (const std::exception& e) {
        return fail(e.what());
    }

    return true;
} // geoPointDeform

GeoPointDeform::GeoPointDeform(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoPointDeform::~GeoPointDeform()
{
}

const NodeSpec*
GeoPointDeform::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoPointDeform::initializeKnobs()
{
    using namespace GeoAttribOps;

    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoOpsAddStringKnob(this, page, tr("Group"), kGeoPointDeformParamGroup,
                                 tr("The points to capture and deform: a group pattern read over the points (group names, globs, point "
                                    "numbers, @attr comparisons, ! and ^). Empty is every point."),
                                 std::string());
    _radius = geoOpsAddDoubleKnob(this, page, tr("Radius"), kGeoPointDeformParamRadius,
                                  tr("How far from each point to look for rest points to capture it."), 1, 1., 0., 10.);
    _minPoints = geoOpsAddIntKnob(this, page, tr("Min Points"), kGeoPointDeformParamMinPoints,
                                  tr("A point captured by fewer rest points than this within the Radius takes this many nearest rest points "
                                     "instead, however far. This can tear the result but leaves no point behind."),
                                  1, 0, std::numeric_limits<int>::max(), 16);
    _maxPoints = geoOpsAddIntKnob(this, page, tr("Max Points"), kGeoPointDeformParamMaxPoints,
                                  tr("The most rest points that capture each point; when more are within the Radius, the nearest are kept. "
                                     "Fewer is faster but less smooth."),
                                  8, 1, std::numeric_limits<int>::max(), 64);
    std::vector<ChoiceOption> falloffs;
    falloffs.push_back(ChoiceOption("inverseDistance", tr("Inverse Distance").toStdString(),
                                    tr("Rest points weigh one over their squared distance.").toStdString()));
    falloffs.push_back(ChoiceOption("elendt", tr("Elendt").toStdString(),
                                    tr("Rest points weigh a smooth metaball falloff that reaches zero at the Radius.").toStdString()));
    _falloff = geoOpsAddChoiceKnob(this, page, tr("Falloff"), kGeoPointDeformParamFalloff,
                                   tr("How a captured rest point's weight falls off with its distance."), falloffs,
                                   (int)eGeoPointDeformFalloffInverseDistance);
    _pieceAttribute = geoOpsAddStringKnob(this, page, tr("Piece Attribute"), kGeoPointDeformParamPieceAttribute,
                                          tr("A string or integer point attribute on both the Geometry and the Rest Points. Points are captured "
                                             "only by rest points with the same value, so separate pieces deform independently. Empty "
                                             "captures across everything."),
                                          std::string());
    _rigidProjection = geoOpsAddBoolKnob(this, page, tr("Rigid Projection"), kGeoPointDeformParamRigidProjection,
                                         tr("Each rest point carries its captured points with a rotation only. Off, with the linear transform "
                                            "that best fits its neighbours' motion, including stretch and shear."),
                                         true);
    _enableMask = geoOpsAddBoolKnob(this, page, tr("Enable Mask"), kGeoPointDeformParamEnableMask,
                                    tr("Scale the deformation by the Mask."), false);
    _mask = geoOpsAddDoubleKnob(this, page, tr("Mask"), kGeoPointDeformParamMask,
                                tr("How much of the deformation to apply: 0 leaves the points where they are, 1 deforms them fully."), 1, 1., 0.,
                                1.);
    _maskAttribute = geoOpsAddStringKnob(this, page, tr("Mask Attribute"), kGeoPointDeformParamMaskAttribute,
                                         tr("A numeric point attribute whose first component scales the Mask per point. Empty uses the Mask "
                                            "alone."),
                                         std::string());
    _deformNormals = geoOpsAddBoolKnob(this, page, tr("Deform Normals"), kGeoPointDeformParamDeformNormals,
                                       tr("Transform the N point attribute with the deformation, keeping its length."), true);
    _deformOrient = geoOpsAddBoolKnob(this, page, tr("Deform Orient"), kGeoPointDeformParamDeformOrient,
                                      tr("Rotate the orient point attribute (a quaternion x y z w) by the rotation of the deformation."), true);

    updateEnabled();
}

void
GeoPointDeform::updateEnabled()
{
    const KnobBoolPtr enable = _enableMask.lock();
    const bool on = enable && enable->getValue();
    if (const KnobDoublePtr mask = _mask.lock()) {
        mask->setAllDimensionsEnabled(on);
    }
    if (const KnobStringPtr attribute = _maskAttribute.lock()) {
        attribute->setAllDimensionsEnabled(on);
    }
}

void
GeoPointDeform::onKnobsLoaded()
{
    updateEnabled();
}

bool
GeoPointDeform::knobChanged(KnobI* k,
                            ValueChangedReasonEnum /*reason*/,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    const KnobBoolPtr enable = _enableMask.lock();
    if (enable && k == enable.get()) {
        updateEnabled();

        return true;
    }

    return false;
}

GeoPointDeformParams
GeoPointDeform::readParams(double time,
                           ViewSpec view) const
{
    using GeoAttribOps::valueAt;
    GeoPointDeformParams p;
    p.group = valueAt<KnobString, std::string>(_group, p.group, time, view);
    p.radius = valueAt<KnobDouble, double>(_radius, p.radius, time, view);
    p.minPoints = valueAt<KnobInt, int>(_minPoints, p.minPoints, time, view);
    p.maxPoints = valueAt<KnobInt, int>(_maxPoints, p.maxPoints, time, view);
    const int falloff = valueAt<KnobChoice, int>(_falloff, (int)p.falloff, time, view);
    if (falloff >= (int)eGeoPointDeformFalloffInverseDistance && falloff <= (int)eGeoPointDeformFalloffElendt) {
        p.falloff = (GeoPointDeformFalloffEnum)falloff;
    }
    p.pieceAttribute = valueAt<KnobString, std::string>(_pieceAttribute, p.pieceAttribute, time, view);
    p.rigidProjection = valueAt<KnobBool, bool>(_rigidProjection, p.rigidProjection, time, view);
    p.enableMask = valueAt<KnobBool, bool>(_enableMask, p.enableMask, time, view);
    p.mask = valueAt<KnobDouble, double>(_mask, p.mask, time, view);
    p.maskAttribute = valueAt<KnobString, std::string>(_maskAttribute, p.maskAttribute, time, view);
    p.deformNormals = valueAt<KnobBool, bool>(_deformNormals, p.deformNormals, time, view);
    p.deformOrient = valueAt<KnobBool, bool>(_deformOrient, p.deformOrient, time, view);

    return p;
}

StatusEnum
GeoPointDeform::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    const GeoDetailConstPtr rest = args.getInputDetail(1);
    const GeoDetailConstPtr deformed = args.getInputDetail(2);
    if (!args.getInputDetail(0) || !rest || !deformed) {
        if (errorMessage) {
            *errorMessage = tr("GeoPointDeform needs geometry on its Geometry, Rest Points and Deformed Points inputs.").toStdString();
        }

        return eStatusFailed;
    }
    const GeoPointDeformParams params = readParams(args.time, args.view);
    GeoCaptureCache* cache = &_captureCache;

    return renderGeometryFromInput(args, 0, [&rest, &deformed, &params, cache](GeoDetailBuilder& detail, std::string* error) { return geoPointDeform(detail, *rest, *deformed, params, cache, error) ? eStatusOK : eStatusFailed; }, outputDetail, errorMessage);
}

NATRON_NAMESPACE_EXIT
