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

#include "PyroSource.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "Engine/Geo/GeoOpenVDB.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"

NATRON_NAMESPACE_ENTER

namespace {

typedef std::array<double, 3> Vec3;

const char* const kComponentNames[3] = { "x", "y", "z" };
constexpr const char* kWeightName = "weight";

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
hasVolume(const std::vector<PyroSourceVolume>& volumes,
          const std::string& name)
{
    return std::any_of(volumes.begin(), volumes.end(), [&name](const PyroSourceVolume& v) {
        return v.name == name;
    });
}

SparseTileField
latticeOf(const SparseTileField& like)
{
    return SparseTileField(like.voxelSize(), like.origin(), like.velocityVoxelScale());
}

// Adds @p from's tiles to @p to and @p from's component @p fromComponent (of @p fromStride
// interleaved) to @p to's field @p toField.
void
accumulate(SparseTileField& to,
           int toField,
           const SparseTileField& from,
           const float* fromData,
           int fromStride,
           int fromComponent)
{
    if (from.tileCount() == 0) {
        return;
    }
    to.addTiles(from.topology().coords());
    float* data = to.scalarData(toField);
    from.forEachTile([&](std::int32_t slot) {
        const std::int32_t target = to.topology().slotOf(from.topology().coordOf(slot));
        if (target < 0) {
            return;
        }
        const std::size_t src = static_cast<std::size_t>(slot) * kSparseTileVoxels;
        const std::size_t dst = static_cast<std::size_t>(target) * kSparseTileVoxels;
        for (std::size_t v = 0; v < static_cast<std::size_t>(kSparseTileVoxels); ++v) {
            data[dst + v] += fromData[(src + v) * static_cast<std::size_t>(fromStride) + static_cast<std::size_t>(fromComponent)];
        }
    });
}

bool
accumulateScalars(SparseTileField& values,
                  int field,
                  const std::vector<PyroSourceVolume>& volumes,
                  const std::string& name,
                  std::string* error)
{
    for (const PyroSourceVolume& volume : volumes) {
        if (volume.name != name) {
            continue;
        }
        if (!openvdb::gridConstPtrCast<openvdb::FloatGrid>(volume.grid)) {
            return fail(error, "pyro source: the volume " + name + " is not a scalar volume");
        }
        SparseTileField temp = latticeOf(values);
        const int index = temp.addScalarField("v", 0.f);
        if (!sparseTileImportScalar(temp, index, volume.grid, error)) {
            return false;
        }
        accumulate(values, field, temp, temp.scalarData(index), 1, 0);
    }

    return true;
}

bool
accumulateVectors(SparseTileField& values,
                  const std::array<int, 3>& fields,
                  const std::vector<PyroSourceVolume>& volumes,
                  const std::string& name,
                  std::string* error)
{
    for (const PyroSourceVolume& volume : volumes) {
        if (volume.name != name) {
            continue;
        }
        if (!openvdb::gridConstPtrCast<openvdb::Vec3fGrid>(volume.grid)) {
            return fail(error, "pyro source: the volume " + name + " is not a vector volume");
        }
        SparseTileField temp = latticeOf(values);
        const int index = temp.addVectorField("v", { 0.f, 0.f, 0.f });
        if (!sparseTileImportVector(temp, index, volume.grid, error)) {
            return false;
        }
        for (int c = 0; c < 3; ++c) {
            accumulate(values, fields[static_cast<std::size_t>(c)], temp, temp.vectorData(index), 3, c);
        }
    }

    return true;
}

// A topology reassigned to the tiles it already has still takes a new identity, which the side
// input cache keys its conversions on: a static side input would convert again every substep.
bool
hasEveryTile(const SparseTileField& field,
             const SparseTileTopology& tiles)
{
    for (const SparseTileCoord& c : tiles.coords()) {
        if (field.topology().slotOf(c) < 0) {
            return false;
        }
    }

    return true;
}

bool
activates(PyroSourceOperation op)
{
    switch (op) {
    case PyroSourceOperation::eCopy:
    case PyroSourceOperation::eAdd:
    case PyroSourceOperation::eMaximum:
    case PyroSourceOperation::eAverage:
    case PyroSourceOperation::ePull:
    case PyroSourceOperation::eBlend:
        return true;
    default:
        return false;
    }
}

double
pullWeight(double strength,
           double dt)
{
    return (strength > 0.) ? 1. - std::exp(-strength * dt * kPyroSourceCanonicalRate) : 0.;
}

double
length(const Vec3& v)
{
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

// The merge of one entry over one substep, the source already scaled.
struct Merge {
    PyroSourceEntry entry;
    double scale = 1.;
    double acceleration = 0.;
    double deceleration = 0.;
    double direction = 0.;

    Merge(const PyroSourceEntry& e,
          double dt)
        : entry(e)
        , scale(e.sourceScale * (e.useTimestep ? dt * kPyroSourceCanonicalRate : 1.))
        , acceleration(pullWeight(e.accelerationStrength, dt))
        , deceleration(pullWeight(e.decelerationStrength, dt))
        , direction(pullWeight(e.directionStrength, dt))
    {
    }

    // `faster` picks the Pull rate: the source exceeds the target.
    double component(double f,
                     double s,
                     double v,
                     double w,
                     bool faster) const
    {
        switch (entry.operation) {
        case PyroSourceOperation::eCopy:
            return s;
        case PyroSourceOperation::eAdd:
            return f + s;
        case PyroSourceOperation::eSubtract:
            return entry.avoidNegatives ? std::max(0., f - s) : f - s;
        case PyroSourceOperation::eMultiply:
            return f * s;
        case PyroSourceOperation::eDivide:
            return (s != 0.) ? f / s : f;
        case PyroSourceOperation::eMaximum:
            return std::max(f, s);
        case PyroSourceOperation::eMinimum:
            return std::min(f, s);
        case PyroSourceOperation::eAverage:
            return 0.5 * (f + s);
        case PyroSourceOperation::ePull:
            return f + (s - f) * (faster ? acceleration : deceleration);
        case PyroSourceOperation::eBlend:
            return ((v + w) > 0.) ? (s * v + f * w) / (v + w) : f;
        case PyroSourceOperation::eNone:
            return f;
        }

        return f;
    }

    double scalar(double f,
                  double s,
                  double v,
                  double w) const
    {
        return component(f, s, v, w, s > f);
    }

    // Vector components are compared by magnitude: a faster source accelerates the target.
    bool wholeVector() const
    {
        const PyroSourceOperation op = entry.operation;
        if ((op == PyroSourceOperation::eMaximum) || (op == PyroSourceOperation::eMinimum)) {
            return entry.useVectorLength;
        }

        return (op == PyroSourceOperation::ePull) && (entry.directionStrength > 0.);
    }

    double vectorComponent(double f,
                           double s,
                           double v,
                           double w) const
    {
        return component(f, s, v, w, std::abs(s) > std::abs(f));
    }

    Vec3 vector(const Vec3& f,
                const Vec3& s,
                double v,
                double w) const
    {
        if (!wholeVector()) {
            return { vectorComponent(f[0], s[0], v, w), vectorComponent(f[1], s[1], v, w), vectorComponent(f[2], s[2], v, w) };
        }
        const double lf = length(f);
        const double ls = length(s);
        if (entry.operation == PyroSourceOperation::eMaximum) {
            return (ls > lf) ? s : f;
        }
        if (entry.operation == PyroSourceOperation::eMinimum) {
            return (ls < lf) ? s : f;
        }
        const double pulled = lf + (ls - lf) * ((ls > lf) ? acceleration : deceleration);
        Vec3 dir;
        if (!(lf > 0.)) {
            if (!(ls > 0.)) {
                return { 0., 0., 0. };
            }
            dir = { s[0] / ls, s[1] / ls, s[2] / ls };
        } else if (!(ls > 0.)) {
            dir = { f[0] / lf, f[1] / lf, f[2] / lf };
        } else {
            for (int c = 0; c < 3; ++c) {
                const double df = f[static_cast<std::size_t>(c)] / lf;
                const double ds = s[static_cast<std::size_t>(c)] / ls;
                dir[static_cast<std::size_t>(c)] = df + (ds - df) * direction;
            }
            const double ld = length(dir);
            if (!(ld > 0.)) {
                // Opposite directions blended half way: keep the target's.
                dir = { f[0] / lf, f[1] / lf, f[2] / lf };
            } else {
                dir = { dir[0] / ld, dir[1] / ld, dir[2] / ld };
            }
        }

        return { dir[0] * pulled, dir[1] * pulled, dir[2] * pulled };
    }
};

bool
isVelocity(const std::string& name)
{
    return name == kSparseTileVelocityGridName;
}

bool
covers(const SparseTileField& values,
       const SparseTileVec3d& world)
{
    const SparseTileVec3d index = values.worldToIndex(world);
    SparseTileCoord c;
    std::int32_t* out[3] = { &c.x, &c.y, &c.z };
    for (std::size_t a = 0; a < 3; ++a) {
        const double voxel = std::floor(index[a] + 0.5);
        const double tile = std::floor(voxel / kSparseTileDim);
        if (!(std::abs(tile) < 1e9)) {
            return false;
        }
        *out[a] = static_cast<std::int32_t>(tile);
    }

    return values.isTileActive(c);
}

} // anonymous namespace

std::vector<std::string>
pyroSplitNames(const std::string& text)
{
    std::vector<std::string> names;
    std::istringstream in(text);
    std::string name;
    while (in >> name) {
        names.push_back(name);
    }

    return names;
}

bool
pyroSourceFrame(const PyroSourceRange& range,
                int frame,
                int* sourceFrame)
{
    if (!range.limit) {
        *sourceFrame = frame;

        return true;
    }
    if (range.type == PyroSourceRangeType::eStaticFrame) {
        *sourceFrame = range.frame;

        return true;
    }
    const long long cycle = std::max(1, range.cycleLength);
    long long into = ((long long)frame - (long long)range.first) % cycle;
    if (into < 0) {
        into += cycle;
    }
    const long long at = (long long)range.first + into;
    if (at > (long long)range.last) {
        return false;
    }
    *sourceFrame = (int)at;

    return true;
}

GeoVDBGridBaseConstPtr
pyroInstanceGrid(const GeoVDBGridBaseConstPtr& grid,
                 const std::array<double, 3>& position,
                 const std::array<double, 4>& orient,
                 const std::array<double, 3>& pivot)
{
    if (!grid) {
        return grid;
    }
    double x = orient[0], y = orient[1], z = orient[2], w = orient[3];
    const double l = std::sqrt(x * x + y * y + z * z + w * w);
    if (l > 0.) {
        x /= l;
        y /= l;
        z /= l;
        w /= l;
    } else {
        x = y = z = 0.;
        w = 1.;
    }
    // Acting on column vectors.
    const double r[3][3] = {
        { 1. - 2. * (y * y + z * z), 2. * (x * y - z * w), 2. * (x * z + y * w) },
        { 2. * (x * y + z * w), 1. - 2. * (x * x + z * z), 2. * (y * z - x * w) },
        { 2. * (x * z - y * w), 2. * (y * z + x * w), 1. - 2. * (x * x + y * y) },
    };
    // OpenVDB's matrices act on row vectors: the rotation goes in transposed.
    openvdb::math::Mat4d m = openvdb::math::Mat4d::identity();
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            m[row][col] = r[col][row];
        }
    }
    for (int a = 0; a < 3; ++a) {
        double rotatedPivot = 0.;
        for (int b = 0; b < 3; ++b) {
            rotatedPivot += r[a][b] * pivot[static_cast<std::size_t>(b)];
        }
        m[3][a] = position[static_cast<std::size_t>(a)] - rotatedPivot;
    }
    openvdb::math::Transform::Ptr xform = grid->transform().copy();
    xform->postMult(m);

    return grid->copyGridReplacingTransform(xform);
}

bool
pyroPrepareSource(const SparseTileField& like,
                  const PyroSourceEntry& entry,
                  const std::vector<PyroSourceVolume>& volumes,
                  PyroPreparedSource* prepared,
                  std::vector<std::string>* missing,
                  std::string* error)
{
    prepared->entry = entry;
    prepared->ready = false;
    prepared->values = latticeOf(like);
    if (!entry.activation || (entry.operation == PyroSourceOperation::eNone)) {
        return true;
    }
    const bool vector = entry.rank == PyroSourceRank::eVector;
    const bool blend = entry.operation == PyroSourceOperation::eBlend;
    const std::vector<std::string> names = pyroSplitNames(entry.sourceVolume);
    if (names.empty()) {
        return true;
    }
    if (!vector && (names.size() != 1)) {
        return fail(error, "pyro source: a scalar source takes one volume, not \"" + entry.sourceVolume + "\"");
    }
    if (vector && (names.size() != 1) && (names.size() != 3)) {
        return fail(error, "pyro source: a vector source takes one vector volume or three scalar volumes, not \"" + entry.sourceVolume + "\"");
    }
    const std::vector<std::string> weightNames = pyroSplitNames(entry.sourceWeight);
    if (blend && (weightNames.size() != 1)) {
        return fail(error, "pyro source: Blend into " + entry.targetField + " needs one Source Weight volume");
    }
    if (blend && pyroSplitNames(entry.targetWeight).size() != 1) {
        return fail(error, "pyro source: Blend into " + entry.targetField + " needs one Target Weight field");
    }

    std::vector<std::string> wanted = names;
    if (blend) {
        wanted.push_back(weightNames.front());
    }
    bool complete = true;
    for (const std::string& name : wanted) {
        if (!hasVolume(volumes, name)) {
            complete = false;
            if (missing && (std::find(missing->begin(), missing->end(), name) == missing->end())) {
                missing->push_back(name);
            }
        }
    }
    if (!complete) {
        return true;
    }

    SparseTileField& values = prepared->values;
    std::array<int, 3> fields = { -1, -1, -1 };
    for (int c = 0; c < (vector ? 3 : 1); ++c) {
        fields[static_cast<std::size_t>(c)] = values.addScalarField(kComponentNames[c], 0.f);
    }
    const int weight = blend ? values.addScalarField(kWeightName, 0.f) : -1;
    try {
        if (!vector) {
            if (!accumulateScalars(values, fields[0], volumes, names[0], error)) {
                return false;
            }
        } else if (names.size() == 1) {
            if (!accumulateVectors(values, fields, volumes, names[0], error)) {
                return false;
            }
        } else {
            for (std::size_t c = 0; c < 3; ++c) {
                if (!accumulateScalars(values, fields[c], volumes, names[c], error)) {
                    return false;
                }
            }
        }
        if (blend && !accumulateScalars(values, weight, volumes, weightNames.front(), error)) {
            return false;
        }
    } catch (const std::exception& e) {
        return fail(error, std::string("pyro source: ") + e.what());
    }
    prepared->ready = true;

    return true;
} // pyroPrepareSource

bool
pyroEnsureSourceTarget(SparseTileField& field,
                       const PyroSourceEntry& entry,
                       std::string* error)
{
    const bool vector = entry.rank == PyroSourceRank::eVector;
    const std::string& name = entry.targetField;
    if (name.empty()) {
        return fail(error, "pyro source: an entry has no Target Field");
    }
    if (isVelocity(name)) {
        if (!vector) {
            return fail(error, "pyro source: the velocity " + name + " can only be sourced with the vector rank");
        }
    } else if (vector) {
        if (field.scalarFieldIndex(name) >= 0) {
            return fail(error, "pyro source: " + name + " is a scalar field, not a vector one");
        }
        if (field.vectorFieldIndex(name) < 0) {
            (void)field.addVectorField(name, { 0.f, 0.f, 0.f });
        }
    } else {
        if (field.vectorFieldIndex(name) >= 0) {
            return fail(error, "pyro source: " + name + " is a vector field, not a scalar one");
        }
        if (field.scalarFieldIndex(name) < 0) {
            (void)field.addScalarField(name, 0.f);
        }
    }
    if (entry.operation == PyroSourceOperation::eBlend) {
        const std::vector<std::string> weights = pyroSplitNames(entry.targetWeight);
        if (weights.size() == 1) {
            if (field.vectorFieldIndex(weights[0]) >= 0) {
                return fail(error, "pyro source: the target weight " + weights[0] + " is a vector field, not a scalar one");
            }
            if (field.scalarFieldIndex(weights[0]) < 0) {
                (void)field.addScalarField(weights[0], 0.f);
            }
        }
    }

    return true;
} // pyroEnsureSourceTarget

bool
pyroApplySource(SparseTileField& field,
                const PyroPreparedSource& source,
                double dt,
                bool activate,
                std::string* error)
{
    const SparseTileField& values = source.values;
    const PyroSourceEntry& entry = source.entry;
    if (!source.ready || !entry.activation || (entry.operation == PyroSourceOperation::eNone) || (values.tileCount() == 0)) {
        return true;
    }
    if ((values.voxelSize() != field.voxelSize()) || (values.origin() != field.origin())) {
        return fail(error, "pyro source: the source is not on the field's lattice");
    }
    if (!pyroEnsureSourceTarget(field, entry, error)) {
        return false;
    }
    try {
        if (activate && activates(entry.operation) && !hasEveryTile(field, values.topology())) {
            field.addTiles(values.topology().coords());
        }
    } catch (const std::exception& e) {
        return fail(error, std::string("pyro source: ") + e.what());
    }

    const Merge merge(entry, dt);
    const bool vector = entry.rank == PyroSourceRank::eVector;
    const bool blend = entry.operation == PyroSourceOperation::eBlend;
    const float* in[3] = { nullptr, nullptr, nullptr };
    int inField[3] = { -1, -1, -1 };
    for (int c = 0; c < (vector ? 3 : 1); ++c) {
        inField[c] = values.scalarFieldIndex(kComponentNames[c]);
        in[c] = values.scalarData(inField[c]);
    }
    const int sourceWeightField = blend ? values.scalarFieldIndex(kWeightName) : -1;
    const float* sourceWeight = blend ? values.scalarData(sourceWeightField) : nullptr;
    const int targetWeightField = blend ? field.scalarFieldIndex(pyroSplitNames(entry.targetWeight).front()) : -1;
    float* targetWeight = blend ? field.scalarData(targetWeightField) : nullptr;
    const double scale = merge.scale;

    // The voxels of the scalar lattice the source covers, as (source slot, field slot) pairs.
    const auto forEachCoveredTile = [&](const std::function<void(std::size_t src, std::size_t dst)>& body) {
        values.forEachTile([&](std::int32_t slot) {
            const std::int32_t target = field.topology().slotOf(values.topology().coordOf(slot));
            if (target >= 0) {
                body(static_cast<std::size_t>(slot) * kSparseTileVoxels, static_cast<std::size_t>(target) * kSparseTileVoxels);
            }
        });
    };

    if (isVelocity(entry.targetField)) {
        const std::size_t count = field.velocityTileCount() * static_cast<std::size_t>(kSparseTileVoxels);
        std::array<std::vector<float>, 3> next;
        for (int a = 0; a < 3; ++a) {
            const float* data = field.velocityData(a);
            next[static_cast<std::size_t>(a)].assign(data, data + count);
        }
        const SparseTileTopology& topology = field.velocityTopology();
        // Every face reads the velocity before the merge and writes into `next`.
        field.forEachVelocityTile([&](std::int32_t slot) {
            const SparseTileCoord c = topology.coordOf(slot);
            for (int off = 0; off < kSparseTileVoxels; ++off) {
                const int i = c.x * kSparseTileDim + (off >> 6);
                const int j = c.y * kSparseTileDim + ((off >> 3) & 7);
                const int k = c.z * kSparseTileDim + (off & 7);
                const std::size_t at = static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(off);
                for (int a = 0; a < 3; ++a) {
                    const SparseTileVec3d world = field.velocityFaceToWorld(a, i, j, k);
                    if (!covers(values, world)) {
                        continue;
                    }
                    const double v = blend ? values.sampleScalar(sourceWeightField, world) : 0.;
                    const double w = blend ? field.sampleScalar(targetWeightField, world) : 0.;
                    double result;
                    if (merge.wholeVector()) {
                        const SparseTileVec3f fv = field.sampleVelocity(world);
                        const Vec3 f = { fv[0], fv[1], fv[2] };
                        const Vec3 s = { values.sampleScalar(inField[0], world) * scale, values.sampleScalar(inField[1], world) * scale,
                                         values.sampleScalar(inField[2], world) * scale };
                        result = merge.vector(f, s, v, w)[static_cast<std::size_t>(a)];
                    } else {
                        const double f = field.velocityData(a)[at];
                        const double s = values.sampleScalar(inField[a], world) * scale;
                        result = merge.vectorComponent(f, s, v, w);
                    }
                    next[static_cast<std::size_t>(a)][at] = static_cast<float>(result);
                }
            }
        });
        for (int a = 0; a < 3; ++a) {
            if (count > 0) {
                std::memcpy(field.velocityData(a), next[static_cast<std::size_t>(a)].data(), count * sizeof(float));
            }
        }
    } else if (vector) {
        float* out = field.vectorData(field.vectorFieldIndex(entry.targetField));
        forEachCoveredTile([&](std::size_t src, std::size_t dst) {
            for (std::size_t v = 0; v < static_cast<std::size_t>(kSparseTileVoxels); ++v) {
                float* f = out + (dst + v) * 3;
                const Vec3 fv = { f[0], f[1], f[2] };
                const Vec3 s = { in[0][src + v] * scale, in[1][src + v] * scale, in[2][src + v] * scale };
                const double sw = blend ? sourceWeight[src + v] : 0.;
                const double tw = blend ? targetWeight[dst + v] : 0.;
                const Vec3 r = merge.vector(fv, s, sw, tw);
                for (std::size_t c = 0; c < 3; ++c) {
                    f[c] = static_cast<float>(r[c]);
                }
            }
        });
    } else {
        float* out = field.scalarData(field.scalarFieldIndex(entry.targetField));
        forEachCoveredTile([&](std::size_t src, std::size_t dst) {
            for (std::size_t v = 0; v < static_cast<std::size_t>(kSparseTileVoxels); ++v) {
                const double sw = blend ? sourceWeight[src + v] : 0.;
                const double tw = blend ? targetWeight[dst + v] : 0.;
                out[dst + v] = static_cast<float>(merge.scalar(out[dst + v], in[0][src + v] * scale, sw, tw));
            }
        });
    }
    if (blend) {
        forEachCoveredTile([&](std::size_t src, std::size_t dst) {
            for (std::size_t v = 0; v < static_cast<std::size_t>(kSparseTileVoxels); ++v) {
                targetWeight[dst + v] += sourceWeight[src + v];
            }
        });
    }

    return true;
} // pyroApplySource

NATRON_NAMESPACE_EXIT
