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

#include "PyroShape.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroStep.h"

#ifdef NATRON_HAVE_GPU
#include <span>

#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

// pyro_shape.slang's kShapeThreshold*.
constexpr std::uint32_t kThresholdLinear = 0;
constexpr std::uint32_t kThresholdStep = 1;
constexpr std::uint32_t kThresholdAbove = 2;

constexpr int kMaxBlockOctaves = 16;
constexpr std::uint32_t kOctaveSeedStride = 0x632BE5ABu;
constexpr float kMinGradient = 1e-6f;
constexpr float kMinAmplitudeSum = 1e-6f;

// pyro_shape.slang's PyroShapeForce: the per-force constants both paths evaluate.
struct PyroShapeForce {
    PyroNoiseSettings noise;
    std::uint32_t active = 0;
    float amount = 0.f;
    std::uint32_t useThreshold = 0;
    std::uint32_t thresholdMode = kThresholdLinear;
    float thresholdLow = 0.f;
    float thresholdInvSpan = 0.f;
    float thresholdBackground = 0.f;
    std::uint32_t useControl = 0;
    std::uint32_t controlStep = 0;
    float controlLow = 0.f;
    float controlInvRange = 0.f;
    // offset | (count << 16) into the packed ramps; count 0 is the linear remap.
    std::uint32_t controlRamp = 0;
    float controlBackground = 0.f;
};

// pyro_shape.slang's PyroShapeParams, read from a storage buffer: it is too large for push
// constants. 4-byte members only, so the std430 layout has no padding.
struct PyroShapeParams {
    float originX = 0.f;
    float originY = 0.f;
    float originZ = 0.f;
    float voxelSize = 1.f;
    float velocityVoxelSize = 1.f;
    // The velocity voxel in scalar voxels.
    float latticeScale = 1.f;
    float dt = 0.f;
    float time = 0.f;
    float backgroundX = 0.f;
    float backgroundY = 0.f;
    float backgroundZ = 0.f;
    PyroShapeForce disturbance;
    PyroShapeForce turbulence;
    PyroShapeForce shredding;
};

static_assert(std::is_trivially_copyable<PyroShapeParams>::value, "uploaded to the GPU");
static_assert(sizeof(PyroShapeForce) == 88, "must match pyro_shape.slang");
static_assert(sizeof(PyroShapeParams) == 308, "must match pyro_shape.slang");

class RampPack {
public:
    std::uint32_t add(const PyroRemap& remap)
    {
        const std::vector<float>& ramp = remap.activeRamp();
        if (ramp.empty()) {
            return 0u;
        }
        const std::uint32_t offset = static_cast<std::uint32_t>(_data.size());
        _data.insert(_data.end(), ramp.begin(), ramp.end());

        return offset | (static_cast<std::uint32_t>(ramp.size()) << 16);
    }

    const std::vector<float>& data() const { return _data; }

private:
    std::vector<float> _data;
};

struct ShapeTerms {
    PyroShapeParams params;
    std::vector<float> ramps;
    // Scalar field indices per force (disturbance, turbulence, shredding); -1 when unused or missing.
    std::array<int, 3> threshold = { -1, -1, -1 };
    std::array<int, 3> control = { -1, -1, -1 };
    bool any = false;
};

void
setThreshold(const SparseTileField& field,
             const std::string& name,
             const std::array<double, 2>& range,
             bool above,
             PyroShapeForce* f,
             int* index)
{
    *index = field.scalarFieldIndex(name);
    if (*index < 0) {
        return;
    }
    f->useThreshold = 1u;
    f->thresholdBackground = field.scalarBackground(*index);
    f->thresholdLow = static_cast<float>(range[0]);
    const double span = range[1] - range[0];
    if (above) {
        f->thresholdMode = kThresholdAbove;
    } else if (span != 0.) {
        f->thresholdMode = kThresholdLinear;
        f->thresholdInvSpan = static_cast<float>(1. / span);
    } else {
        f->thresholdMode = kThresholdStep;
    }
}

void
setControl(const SparseTileField& field,
           const PyroControlSettings& control,
           RampPack& ramps,
           PyroShapeForce* f,
           int* index)
{
    *index = control.use ? field.scalarFieldIndex(control.field) : -1;
    if (*index < 0) {
        return;
    }
    const PyroRemap remap(control.remap);
    f->useControl = 1u;
    f->controlBackground = field.scalarBackground(*index);
    f->controlStep = remap.terms().step ? 1u : 0u;
    f->controlLow = remap.terms().low;
    f->controlInvRange = remap.terms().invRange;
    f->controlRamp = ramps.add(remap);
}

void
setForce(const SparseTileField& field,
         double amount,
         const PyroNoiseSettings& noise,
         PyroShapeForce* f)
{
    f->noise = noise;
    f->noise.voxelSize = static_cast<float>(field.voxelSize());
    f->amount = static_cast<float>(amount);
    f->active = (f->amount != 0.f) ? 1u : 0u;
}

ShapeTerms
shapeTerms(const SparseTileField& field,
           double dt,
           double time,
           const PyroShapeSettings& s)
{
    ShapeTerms t;
    PyroShapeParams& p = t.params;
    p.originX = static_cast<float>(field.origin()[0]);
    p.originY = static_cast<float>(field.origin()[1]);
    p.originZ = static_cast<float>(field.origin()[2]);
    p.voxelSize = static_cast<float>(field.voxelSize());
    p.velocityVoxelSize = static_cast<float>(field.velocityVoxelSize());
    p.latticeScale = static_cast<float>(field.velocityVoxelScale());
    p.dt = static_cast<float>(dt);
    p.time = static_cast<float>(time);
    const SparseTileVec3f background = field.velocityBackground();
    p.backgroundX = background[0];
    p.backgroundY = background[1];
    p.backgroundZ = background[2];

    RampPack ramps;
    setForce(field, s.disturbance.amount, s.disturbance.noise, &p.disturbance);
    setForce(field, s.turbulence.amount, s.turbulence.noise, &p.turbulence);
    setForce(field, s.shredding.amount, s.shredding.noise, &p.shredding);
    if (p.disturbance.active != 0u) {
        setThreshold(field, s.disturbance.thresholdField, s.disturbance.thresholdRange, false, &p.disturbance, &t.threshold[0]);
        setControl(field, s.disturbance.control, ramps, &p.disturbance, &t.control[0]);
    }
    if (p.turbulence.active != 0u) {
        setThreshold(field, s.turbulence.thresholdField, s.turbulence.influenceRange, !s.turbulence.useAsRange, &p.turbulence, &t.threshold[1]);
        setControl(field, s.turbulence.control, ramps, &p.turbulence, &t.control[1]);
    }
    if (p.shredding.active != 0u) {
        setThreshold(field, s.shredding.thresholdField, s.shredding.thresholdRange, false, &p.shredding, &t.threshold[2]);
        if (t.threshold[2] < 0) {
            p.shredding.active = 0u;
        } else {
            setControl(field, s.shredding.control, ramps, &p.shredding, &t.control[2]);
        }
    }
    t.ramps = ramps.data();
    t.any = (p.disturbance.active != 0u) || (p.turbulence.active != 0u) || (p.shredding.active != 0u);

    return t;
}

// The CPU twin of pyro_shape.slang's shapeRemap, as pyro_fields.slang's fieldsRemap mirrors
// pyroRemapLinear and pyroRampAt.
float
controlWeight(const std::vector<float>& ramps,
              float value,
              float low,
              float invRange,
              bool step,
              std::uint32_t ramp)
{
    float t;
    if (step) {
        t = (value >= low) ? 1.f : 0.f;
    } else {
        t = std::clamp((value - low) * invRange, 0.f, 1.f);
    }
    const std::uint32_t n = ramp >> 16u;
    if (n == 0u) {
        return t;
    }
    const std::uint32_t offset = ramp & 0xffffu;
    if (n == 1u) {
        return ramps[offset];
    }
    const float x = std::clamp(t, 0.f, 1.f) * static_cast<float>(n - 1u);
    const std::uint32_t i0 = std::min(static_cast<std::uint32_t>(std::floor(x)), n - 2u);
    const float f = x - static_cast<float>(i0);

    return ramps[offset + i0] * (1.f - f) + ramps[offset + i0 + 1u] * f;
}

float
thresholdWeight(std::uint32_t mode,
                float value,
                float low,
                float invSpan)
{
    if (mode == kThresholdAbove) {
        return (value > low) ? 1.f : 0.f;
    }
    if (mode == kThresholdStep) {
        return (value >= low) ? 1.f : 0.f;
    }

    return std::clamp((value - low) * invSpan, 0.f, 1.f);
}

PyroNoiseVec3
blockLayers(const PyroNoiseSettings& s,
            float x,
            float y,
            float z,
            float time)
{
    PyroNoiseSettings layer = s;
    const int octaves = std::clamp(s.octaves, 1, kMaxBlockOctaves);
    PyroNoiseVec3 sum;
    float total = 0.f;
    float amplitude = 1.f;
    for (int o = 0; o < octaves; ++o) {
        if ((o > 0) && pyroNoiseBlockSizeClamped(layer)) {
            break;
        }
        layer.seed = s.seed + static_cast<std::uint32_t>(o) * kOctaveSeedStride;
        const PyroNoiseVec3 b = pyroNoiseBlock(layer, x, y, z, time);
        sum.x = sum.x + b.x * amplitude;
        sum.y = sum.y + b.y * amplitude;
        sum.z = sum.z + b.z * amplitude;
        total = total + amplitude;
        amplitude = amplitude * s.roughness;
        layer.blockSize = layer.blockSize / s.lacunarity;
    }
    if (total > kMinAmplitudeSum) {
        sum.x = sum.x / total;
        sum.y = sum.y / total;
        sum.z = sum.z / total;
    }

    return sum;
}

float
component(const PyroNoiseVec3& v,
          int axis)
{
    return (axis == 0) ? v.x : ((axis == 1) ? v.y : v.z);
}

// The threshold and control weight of disturbance (force 0) or turbulence (force 1) at scalar index
// position @p index.
float
forceWeight(const SparseTileField& field,
            const ShapeTerms& t,
            const PyroShapeForce& f,
            int force,
            const SparseTileVec3d& index)
{
    float w = 1.f;
    if (f.useThreshold != 0u) {
        w = thresholdWeight(f.thresholdMode, field.sampleScalarIndex(t.threshold[static_cast<std::size_t>(force)], index), f.thresholdLow, f.thresholdInvSpan);
    }
    if (f.useControl != 0u) {
        const float c = field.sampleScalarIndex(t.control[static_cast<std::size_t>(force)], index);
        w = w * controlWeight(t.ramps, c, f.controlLow, f.controlInvRange, f.controlStep != 0u, f.controlRamp);
    }

    return w;
}

PyroNoiseVec3
disturbanceNoise(const PyroShapeForce& f,
                 float x,
                 float y,
                 float z,
                 float time)
{
    return (f.noise.mode == kPyroNoiseBlockBased) ? blockLayers(f.noise, x, y, z, time) : pyroNoiseVector(f.noise, x, y, z, time);
}

// amount * f * (1 + m) * c of shredding at scalar index position @p index, world position
// (x, y, z): 0 where f or c is. f is 1 without a threshold field.
float
shreddingRate(const SparseTileField& field,
              const ShapeTerms& t,
              const SparseTileVec3d& index,
              float x,
              float y,
              float z,
              float time)
{
    const PyroShapeForce& f = t.params.shredding;
    float factor = 1.f;
    if (f.useThreshold != 0u) {
        factor = 1.f - 2.f * thresholdWeight(f.thresholdMode, field.sampleScalarIndex(t.threshold[2], index), f.thresholdLow, f.thresholdInvSpan);
        if (factor == 0.f) {
            return 0.f;
        }
    }
    float w = 1.f;
    if (f.useControl != 0u) {
        const float c = field.sampleScalarIndex(t.control[2], index);
        w = controlWeight(t.ramps, c, f.controlLow, f.controlInvRange, f.controlStep != 0u, f.controlRamp);
    }
    if (w == 0.f) {
        return 0.f;
    }
    const float m = (f.noise.mode == kPyroNoiseBlockBased) ? blockLayers(f.noise, x, y, z, time).x : pyroNoiseScalar(f.noise, x, y, z, time);

    return f.amount * factor * (1.f + m) * w;
}

// The unit gradient of scalar field @p threshold at scalar index position @p index, false where
// its length is at most kMinGradient.
bool
thresholdNormal(const SparseTileField& field,
                int threshold,
                const SparseTileVec3d& index,
                float n[3])
{
    float g[3];
    for (int a = 0; a < 3; ++a) {
        SparseTileVec3d hi = index;
        SparseTileVec3d lo = index;
        hi[static_cast<std::size_t>(a)] += 1.;
        lo[static_cast<std::size_t>(a)] -= 1.;
        g[a] = 0.5f * (field.sampleScalarIndex(threshold, hi) - field.sampleScalarIndex(threshold, lo));
    }
    const float len = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
    if (!(len > kMinGradient)) {
        return false;
    }
    const float inv = 1.f / len;
    n[0] = g[0] * inv;
    n[1] = g[1] * inv;
    n[2] = g[2] * inv;

    return true;
}

// Scalar index position of the @p axis face of velocity voxel (i, j, k), as pyro_shape.slang computes it.
SparseTileVec3d
faceIndex(int axis,
          int i,
          int j,
          int k,
          double scale)
{
    SparseTileVec3d p = { (i + 0.5) * scale - 0.5, (j + 0.5) * scale - 0.5, (k + 0.5) * scale - 0.5 };
    p[static_cast<std::size_t>(axis)] -= 0.5 * scale;

    return p;
}

class FaceShaper {
public:
    FaceShaper(const SparseTileField& field,
               const ShapeTerms& terms)
        : _field(field)
        , _t(terms)
        , _p(terms.params)
    {
    }

    // Every active force at once: the round-1 pass.
    float operator()(int axis,
                     int i,
                     int j,
                     int k,
                     float v) const
    {
        const Face f = face(axis, i, j, k);
        float accel = 0.f;
        float shred = 0.f;
        if (_p.disturbance.active != 0u) {
            accel = accel + disturbance(axis, f);
        }
        if (_p.turbulence.active != 0u) {
            accel = accel + turbulence(axis, f);
        }
        if (_p.shredding.active != 0u) {
            shred = shredding(axis, f);
        }

        return finish(v, accel, shred);
    }

    // @p force alone, as operator() computes it when that is the only active force.
    float pass(PyroShapeForceKind force,
               int axis,
               int i,
               int j,
               int k,
               float v) const
    {
        const Face f = face(axis, i, j, k);
        float accel = 0.f;
        float shred = 0.f;
        if ((force == PyroShapeForceKind::eDisturbance) && (_p.disturbance.active != 0u)) {
            accel = accel + disturbance(axis, f);
        } else if ((force == PyroShapeForceKind::eTurbulence) && (_p.turbulence.active != 0u)) {
            accel = accel + turbulence(axis, f);
        } else if ((force == PyroShapeForceKind::eShredding) && (_p.shredding.active != 0u)) {
            shred = shredding(axis, f);
        }

        return finish(v, accel, shred);
    }

private:
    struct Face {
        // Scalar index position.
        SparseTileVec3d index;
        float x;
        float y;
        float z;
    };

    Face face(int axis,
              int i,
              int j,
              int k) const
    {
        Face f;
        f.index = faceIndex(axis, i, j, k, _field.velocityVoxelScale());
        float q[3] = { static_cast<float>(i), static_cast<float>(j), static_cast<float>(k) };
        q[axis] = q[axis] - 0.5f;
        f.x = (_p.originX - 0.5f * _p.voxelSize) + (q[0] + 0.5f) * _p.velocityVoxelSize;
        f.y = (_p.originY - 0.5f * _p.voxelSize) + (q[1] + 0.5f) * _p.velocityVoxelSize;
        f.z = (_p.originZ - 0.5f * _p.voxelSize) + (q[2] + 0.5f) * _p.velocityVoxelSize;

        return f;
    }

    float finish(float v,
                 float accel,
                 float shred) const
    {
        float out = v;
        if (accel != 0.f) {
            out = out + accel * _p.dt;
        }
        if (shred != 0.f) {
            out = out + shred;
        }

        return out;
    }

    // amount * weight * n_axis, 0 where the weight is: adding it to an accumulated acceleration is
    // the same as skipping it there.
    float disturbance(int axis,
                      const Face& face) const
    {
        const PyroShapeForce& f = _p.disturbance;
        const float w = forceWeight(_field, _t, f, 0, face.index);
        if (w == 0.f) {
            return 0.f;
        }
        const PyroNoiseVec3 n = disturbanceNoise(f, face.x, face.y, face.z, _p.time);

        return f.amount * w * component(n, axis);
    }

    float turbulence(int axis,
                     const Face& face) const
    {
        const PyroShapeForce& f = _p.turbulence;
        const float w = forceWeight(_field, _t, f, 1, face.index);
        if (w == 0.f) {
            return 0.f;
        }
        const PyroNoiseVec3 c = pyroNoiseCurl(f.noise, face.x, face.y, face.z, _p.time);

        return f.amount * w * component(c, axis);
    }

    SparseTileVec3f velocityAt(float x,
                               float y,
                               float z) const
    {
        return _field.sampleVelocity({ static_cast<double>(x), static_cast<double>(y), static_cast<double>(z) });
    }

    // The change shredding makes to the axis face; the threshold field is present whenever
    // shredding is active.
    float shredding(int axis,
                    const Face& face) const
    {
        const float rate = shreddingRate(_field, _t, face.index, face.x, face.y, face.z, _p.time);
        if (rate == 0.f) {
            return 0.f;
        }
        const float k = std::clamp(rate * _p.dt, -1.f, 1.f);
        if (k == 0.f) {
            return 0.f;
        }
        float n[3];
        if (!thresholdNormal(_field, _t.threshold[2], face.index, n)) {
            return 0.f;
        }
        const SparseTileVec3f u = velocityAt(face.x, face.y, face.z);
        const float un = u[0] * n[0] + u[1] * n[1] + u[2] * n[2];

        return k * un * n[axis];
    }

    const SparseTileField& _field;
    const ShapeTerms& _t;
    const PyroShapeParams& _p;
};

template <typename Body>
void
forEachFace(const SparseTileField& field,
            const Body& body)
{
    const SparseTileTopology& topology = field.velocityTopology();
    field.forEachVelocityTile([&](std::int32_t slot) {
        const SparseTileCoord c = topology.coordOf(slot);
        for (int off = 0; off < kSparseTileVoxels; ++off) {
            const int i = c.x * kSparseTileDim + (off >> 6);
            const int j = c.y * kSparseTileDim + ((off >> 3) & 7);
            const int k = c.z * kSparseTileDim + (off & 7);
            const std::size_t at = static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(off);
            body(i, j, k, at);
        }
    });
}

// Sets each face of the velocity to @p face(axis, i, j, k, value). With @p fromCopy, every new value
// is computed from the velocity as it was before any is written, as shredding, which samples every
// component at the face, needs.
template <typename Face>
void
shapeVelocity(SparseTileField& field,
              bool fromCopy,
              const Face& face)
{
    if (!fromCopy) {
        for (int a = 0; a < 3; ++a) {
            float* data = field.velocityData(a);
            forEachFace(field, [&](int i, int j, int k, std::size_t at) {
                data[at] = face(a, i, j, k, data[at]);
            });
        }

        return;
    }
    const std::size_t faces = field.velocityTileCount() * kSparseTileVoxels;
    std::array<std::vector<float>, 3> shaped;
    for (int a = 0; a < 3; ++a) {
        std::vector<float>& out = shaped[static_cast<std::size_t>(a)];
        out.resize(faces);
        const float* data = field.velocityData(a);
        forEachFace(field, [&](int i, int j, int k, std::size_t at) {
            out[at] = face(a, i, j, k, data[at]);
        });
    }
    for (int a = 0; a < 3; ++a) {
        const std::vector<float>& out = shaped[static_cast<std::size_t>(a)];
        std::copy(out.begin(), out.end(), field.velocityData(a));
    }
}

// The mask @p force applies at scalar index position @p index; pyro_shape.slang's shapeGuideMask.
float
guideMask(const SparseTileField& field,
          const ShapeTerms& t,
          PyroShapeForceKind force,
          const SparseTileVec3d& index)
{
    const PyroShapeParams& p = t.params;
    switch (force) {
    case PyroShapeForceKind::eDisturbance:
        return (p.disturbance.active != 0u) ? forceWeight(field, t, p.disturbance, 0, index) : 0.f;
    case PyroShapeForceKind::eTurbulence:
        return (p.turbulence.active != 0u) ? forceWeight(field, t, p.turbulence, 1, index) : 0.f;
    case PyroShapeForceKind::eShredding: {
        const PyroShapeForce& f = p.shredding;
        if (f.active == 0u) {
            return 0.f;
        }
        const float factor = 1.f - 2.f * thresholdWeight(f.thresholdMode, field.sampleScalarIndex(t.threshold[2], index), f.thresholdLow, f.thresholdInvSpan);
        float w = 1.f;
        if (f.useControl != 0u) {
            const float c = field.sampleScalarIndex(t.control[2], index);
            w = controlWeight(t.ramps, c, f.controlLow, f.controlInvRange, f.controlStep != 0u, f.controlRamp);
        }
        float n[3];

        return thresholdNormal(field, t.threshold[2], index, n) ? factor * w : 0.f;
    }
    }

    return 0.f;
}

void
writeGuide(SparseTileField& field,
           const ShapeTerms& t,
           PyroShapeForceKind force,
           int guide)
{
    const SparseTileTopology& topology = field.topology();
    float* data = field.scalarData(guide);
    field.forEachTile([&](std::int32_t slot) {
        const SparseTileCoord c = topology.coordOf(slot);
        for (int off = 0; off < kSparseTileVoxels; ++off) {
            const SparseTileVec3d index = { static_cast<double>(c.x * kSparseTileDim + (off >> 6)),
                                            static_cast<double>(c.y * kSparseTileDim + ((off >> 3) & 7)),
                                            static_cast<double>(c.z * kSparseTileDim + (off & 7)) };
            data[static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(off)] = guideMask(field, t, force, index);
        }
    });
}

PyroShapeSettings
onlyDisturbance(const PyroDisturbanceSettings& s)
{
    PyroShapeSettings out;
    out.disturbance = s;
    out.turbulence.amount = 0.;
    out.shredding.amount = 0.;

    return out;
}

PyroShapeSettings
onlyTurbulence(const PyroTurbulenceSettings& s)
{
    PyroShapeSettings out;
    out.disturbance.amount = 0.;
    out.turbulence = s;
    out.shredding.amount = 0.;

    return out;
}

PyroShapeSettings
onlyShredding(const PyroShreddingSettings& s)
{
    PyroShapeSettings out;
    out.disturbance.amount = 0.;
    out.turbulence.amount = 0.;
    out.shredding = s;

    return out;
}

// The settings of @p force alone, the others' amounts at 0.
PyroShapeSettings
onlyForce(PyroShapeForceKind force,
          const PyroShapeSettings& s)
{
    switch (force) {
    case PyroShapeForceKind::eDisturbance:
        return onlyDisturbance(s.disturbance);
    case PyroShapeForceKind::eTurbulence:
        return onlyTurbulence(s.turbulence);
    case PyroShapeForceKind::eShredding:
        return onlyShredding(s.shredding);
    }

    return PyroShapeSettings();
}

const char*
forceLabel(PyroShapeForceKind force)
{
    switch (force) {
    case PyroShapeForceKind::eDisturbance:
        return "disturbance";
    case PyroShapeForceKind::eTurbulence:
        return "turbulence";
    case PyroShapeForceKind::eShredding:
        return "shredding";
    }

    return "shaping";
}

void
readFieldsOf(PyroShapeForceKind force,
             const PyroShapeSettings& s,
             std::string* threshold,
             const PyroControlSettings** control,
             const PyroNoiseSettings** noise,
             double* amount)
{
    switch (force) {
    case PyroShapeForceKind::eDisturbance:
        *threshold = s.disturbance.thresholdField;
        *control = &s.disturbance.control;
        *noise = &s.disturbance.noise;
        *amount = s.disturbance.amount;
        break;
    case PyroShapeForceKind::eTurbulence:
        *threshold = s.turbulence.thresholdField;
        *control = &s.turbulence.control;
        *noise = &s.turbulence.noise;
        *amount = s.turbulence.amount;
        break;
    case PyroShapeForceKind::eShredding:
        *threshold = s.shredding.thresholdField;
        *control = &s.shredding.control;
        *noise = &s.shredding.noise;
        *amount = s.shredding.amount;
        break;
    }
}

void
checkGuideField(PyroShapeForceKind force,
                const PyroShapeSettings& s,
                const std::string& guide)
{
    if (guide.empty()) {
        return;
    }
    std::string threshold;
    const PyroControlSettings* control = nullptr;
    const PyroNoiseSettings* noise = nullptr;
    double amount = 0.;
    readFieldsOf(force, s, &threshold, &control, &noise, &amount);
    if ((guide == threshold) || (control->use && (guide == control->field))) {
        throw std::invalid_argument(std::string("pyro ") + forceLabel(force) + ": the guide field " + guide + " is a field the pass reads");
    }
}

void
applyPass(SparseTileField& field,
          PyroShapeForceKind force,
          double dt,
          double time,
          const PyroShapeSettings& settings,
          const std::string& guideField)
{
    checkGuideField(force, settings, guideField);
    int guide = -1;
    if (!guideField.empty()) {
        guide = field.scalarFieldIndex(guideField);
        if (guide < 0) {
            guide = field.addScalarField(guideField, 0.f);
        }
    }
    const ShapeTerms t = shapeTerms(field, dt, time, settings);
    if (t.any && (field.velocityTileCount() > 0)) {
        const FaceShaper shape(field, t);
        shapeVelocity(field, force == PyroShapeForceKind::eShredding, [&](int axis, int i, int j, int k, float v) {
            return shape.pass(force, axis, i, j, k, v);
        });
    }
    if (guide >= 0) {
        writeGuide(field, t, force, guide);
    }
}

} // anonymous namespace

bool
pyroShapeActive(const PyroShapeSettings& settings)
{
    return (static_cast<float>(settings.disturbance.amount) != 0.f) || (static_cast<float>(settings.turbulence.amount) != 0.f) || (static_cast<float>(settings.shredding.amount) != 0.f);
}

bool
pyroShapeBlockSizeClamped(const PyroShapeSettings& settings,
                          double voxelSize)
{
    const auto clamped = [voxelSize](double amount, const PyroNoiseSettings& noise) {
        PyroNoiseSettings n = noise;
        n.voxelSize = static_cast<float>(voxelSize);

        return (static_cast<float>(amount) != 0.f) && (n.mode == kPyroNoiseBlockBased) && pyroNoiseBlockSizeClamped(n);
    };

    return clamped(settings.disturbance.amount, settings.disturbance.noise) || clamped(settings.shredding.amount, settings.shredding.noise);
}

void
pyroApplyShape(SparseTileField& field,
               double dt,
               double time,
               const PyroShapeSettings& settings)
{
    const ShapeTerms t = shapeTerms(field, dt, time, settings);
    if (!t.any || (field.velocityTileCount() == 0)) {
        return;
    }
    const FaceShaper shape(field, t);
    shapeVelocity(field, t.params.shredding.active != 0u, shape);
} // pyroApplyShape

void
pyroApplyDisturbance(SparseTileField& field,
                     double dt,
                     double time,
                     const PyroDisturbanceSettings& settings,
                     const std::string& guideField)
{
    applyPass(field, PyroShapeForceKind::eDisturbance, dt, time, onlyDisturbance(settings), guideField);
}

void
pyroApplyTurbulence(SparseTileField& field,
                    double dt,
                    double time,
                    const PyroTurbulenceSettings& settings,
                    const std::string& guideField)
{
    applyPass(field, PyroShapeForceKind::eTurbulence, dt, time, onlyTurbulence(settings), guideField);
}

void
pyroApplyShredding(SparseTileField& field,
                   double dt,
                   double time,
                   const PyroShreddingSettings& settings,
                   const std::string& guideField)
{
    applyPass(field, PyroShapeForceKind::eShredding, dt, time, onlyShredding(settings), guideField);
}

double
pyroShapeNoiseTime(const PyroSubstep& sub,
                   double secondsPerFrame)
{
    return ((double)(sub.frame - 1) + sub.fraction) * secondsPerFrame;
}

PyroShapeStep::PyroShapeStep(PyroShapeForceKind force,
                             const PyroShapeSettings& settings,
                             double secondsPerFrame,
                             std::string guideField)
    : _force(force)
    , _settings(onlyForce(force, settings))
    , _secondsPerFrame(secondsPerFrame)
    , _guideField(std::move(guideField))
{
    checkGuideField(_force, _settings, _guideField);
}

std::vector<PyroResidentField>
PyroShapeStep::residentFields() const
{
    std::vector<PyroResidentField> fields;
    if (!_guideField.empty()) {
        PyroResidentField guide;
        guide.name = _guideField;
        guide.type = PyroResidentField::Type::eScalar;
        fields.push_back(guide);
    }

    return fields;
}

bool
PyroShapeStep::writesVelocity() const
{
    return true;
}

bool
PyroShapeStep::gpuRuns(std::string* /*why*/) const
{
    return true;
}

void
PyroShapeStep::applyCpu(SparseTileField& field,
                        const PyroSubstep& sub) const
{
    applyPass(field, _force, sub.dt, pyroShapeNoiseTime(sub, _secondsPerFrame), _settings, _guideField);
}

std::vector<std::string>
PyroShapeStep::guideFields() const
{
    if (_guideField.empty()) {
        return std::vector<std::string>();
    }

    return { _guideField };
}

std::string
PyroShapeStep::note(const SparseTileField& field) const
{
    std::string threshold;
    const PyroControlSettings* control = nullptr;
    const PyroNoiseSettings* noise = nullptr;
    double amount = 0.;
    readFieldsOf(_force, _settings, &threshold, &control, &noise, &amount);
    if (static_cast<float>(amount) == 0.f) {
        return std::string();
    }
    const std::string label = forceLabel(_force);
    std::string note;
    const auto add = [&note](const std::string& sentence) {
        if (!note.empty()) {
            note += ' ';
        }
        note += sentence;
    };
    if (field.scalarFieldIndex(threshold) < 0) {
        if (_force == PyroShapeForceKind::eShredding) {
            add("Shredding: there is no field named " + threshold + " to shred along, so it does nothing.");
        } else {
            add("The " + label + " has no field named " + threshold + " to threshold by, so it acts everywhere.");
        }
    }
    if (control->use && (field.scalarFieldIndex(control->field) < 0)) {
        add("The " + label + " has no control field named " + control->field + ", so it is not masked.");
    }
    if (pyroShapeBlockSizeClamped(_settings, field.voxelSize())) {
        add("Block size below one voxel; using one voxel.");
    }

    return note;
}

PyroDisturbanceStep::PyroDisturbanceStep(const PyroDisturbanceSettings& settings,
                                         double secondsPerFrame,
                                         std::string guideField)
    : PyroShapeStep(PyroShapeForceKind::eDisturbance, onlyDisturbance(settings), secondsPerFrame, std::move(guideField))
{
}

PyroTurbulenceStep::PyroTurbulenceStep(const PyroTurbulenceSettings& settings,
                                       double secondsPerFrame,
                                       std::string guideField)
    : PyroShapeStep(PyroShapeForceKind::eTurbulence, onlyTurbulence(settings), secondsPerFrame, std::move(guideField))
{
}

PyroShreddingStep::PyroShreddingStep(const PyroShreddingSettings& settings,
                                     double secondsPerFrame,
                                     std::string guideField)
    : PyroShapeStep(PyroShapeForceKind::eShredding, onlyShredding(settings), secondsPerFrame, std::move(guideField))
{
}

struct PyroShapeProbe::Terms {
    ShapeTerms t;
};

PyroShapeProbe::PyroShapeProbe(const SparseTileField& field,
                               double time,
                               const PyroShapeSettings& settings)
    : _field(field)
    , _terms(new Terms { shapeTerms(field, 0., time, settings) })
{
}

PyroShapeProbe::~PyroShapeProbe() = default;

float
PyroShapeProbe::strength(PyroShapeForceKind force,
                         const SparseTileVec3d& world) const
{
    const ShapeTerms& t = _terms->t;
    const PyroShapeParams& p = t.params;
    const SparseTileVec3d index = _field.worldToIndex(world);
    const float x = static_cast<float>(world[0]);
    const float y = static_cast<float>(world[1]);
    const float z = static_cast<float>(world[2]);
    const auto length = [](const PyroNoiseVec3& v) {
        return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    };
    switch (force) {
    case PyroShapeForceKind::eDisturbance: {
        if (p.disturbance.active == 0u) {
            return 0.f;
        }
        const float w = forceWeight(_field, t, p.disturbance, 0, index);

        return (w == 0.f) ? 0.f : std::fabs(p.disturbance.amount * w) * length(disturbanceNoise(p.disturbance, x, y, z, p.time));
    }
    case PyroShapeForceKind::eTurbulence: {
        if (p.turbulence.active == 0u) {
            return 0.f;
        }
        const float w = forceWeight(_field, t, p.turbulence, 1, index);

        return (w == 0.f) ? 0.f : std::fabs(p.turbulence.amount * w) * length(pyroNoiseCurl(p.turbulence.noise, x, y, z, p.time));
    }
    case PyroShapeForceKind::eShredding: {
        if (p.shredding.active == 0u) {
            return 0.f;
        }
        const float rate = shreddingRate(_field, t, index, x, y, z, p.time);
        float n[3];
        if ((rate == 0.f) || ((p.shredding.useThreshold != 0u) && !thresholdNormal(_field, t.threshold[2], index, n))) {
            return 0.f;
        }

        return std::fabs(rate);
    }
    }

    return 0.f;
}

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;
// Vulkan refuses zero-sized buffers.
constexpr std::uint64_t kMinBufferBytes = 16;

// pyro_shape.slang's PyroShapePush.
struct PyroShapePush {
    std::uint32_t scalarTiles = 0;
    std::uint32_t velocityTiles = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t axis = 0;
};

static_assert(std::is_trivially_copyable<PyroShapePush>::value, "pushed to the GPU");
static_assert(sizeof(PyroShapePush) == 16, "must match pyro_shape.slang");

std::array<std::uint32_t, 3>
groupGrid(std::uint64_t cells,
          std::uint32_t* groupsX)
{
    const std::uint64_t groups = std::max<std::uint64_t>((cells + kThreads - 1) / kThreads, 1);
    const std::uint64_t x = std::min(groups, kMaxGroupsX);
    *groupsX = static_cast<std::uint32_t>(x);
    const std::uint64_t y = (groups + x - 1) / x;

    return { static_cast<std::uint32_t>(x) * kThreads, static_cast<std::uint32_t>(y), 1u };
}

// Records @p velocityKernel over the three velocity components when a force of @p t is active, then
// pyro_shape_guide into scalar field @p guide when it is not -1.
gpu::GpuStatus
recordShape(gpu::GpuRecordContext& ctx,
            SparseTileFieldGpu& device,
            const ShapeTerms& t,
            gpu::GpuKernelId velocityKernel,
            int guide)
{
    const bool shapes = t.any && (device.velocityTileCount() > 0);
    const bool guides = (guide >= 0) && (device.tileCount() > 0);
    if (!shapes && !guides) {
        return {};
    }

    gpu::GpuBuffer* empty = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(kMinBufferBytes, empty); !s) {
        return s;
    }
    gpu::GpuBuffer* params = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(std::max<std::uint64_t>(sizeof(PyroShapeParams), kMinBufferBytes), params); !s) {
        return s;
    }
    if (gpu::GpuStatus s = ctx.updateBuffer(*params, 0, std::as_bytes(std::span<const PyroShapeParams>(&t.params, 1))); !s) {
        return s;
    }
    gpu::GpuBuffer* ramps = empty;
    if (!t.ramps.empty()) {
        if (gpu::GpuStatus s = ctx.scratch(std::max<std::uint64_t>(t.ramps.size() * sizeof(float), kMinBufferBytes), ramps); !s) {
            return s;
        }
        if (gpu::GpuStatus s = ctx.updateBuffer(*ramps, 0, std::as_bytes(std::span<const float>(t.ramps))); !s) {
            return s;
        }
    }
    const auto scalar = [&](int index) -> const gpu::GpuBuffer* {
        return (index >= 0) ? &device.scalarData(index) : empty;
    };

    if (shapes) {
        // Shredding samples every component at the face, so it reads a copy of the velocity taken
        // before any component is written.
        std::array<const gpu::GpuBuffer*, 3> copies = { empty, empty, empty };
        if (t.params.shredding.active != 0u) {
            const std::uint64_t planeBytes = static_cast<std::uint64_t>(device.velocityTileCount()) * kSparseTileVoxels * sizeof(float);
            for (int a = 0; a < 3; ++a) {
                gpu::GpuBuffer* copy = nullptr;
                if (gpu::GpuStatus s = ctx.scratch(planeBytes, copy); !s) {
                    return s;
                }
                if (gpu::GpuStatus s = ctx.copyBuffer(device.velocityData(a), 0, *copy, 0, planeBytes); !s) {
                    return s;
                }
                copies[static_cast<std::size_t>(a)] = copy;
            }
        }
        PyroShapePush push;
        push.scalarTiles = device.tileCount();
        push.velocityTiles = device.velocityTileCount();
        const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(push.velocityTiles) * static_cast<std::uint64_t>(kSparseTileVoxels), &push.groupsX);
        for (std::uint32_t a = 0; a < 3; ++a) {
            push.axis = a;
            if (gpu::GpuStatus s = ctx.dispatch(velocityKernel,
                                                { &device.coords(), &device.neighbours(), &device.velocityCoords(), &device.velocityNeighbours(), params, ramps,
                                                  scalar(t.threshold[0]), scalar(t.control[0]), scalar(t.threshold[1]), scalar(t.control[1]),
                                                  scalar(t.threshold[2]), scalar(t.control[2]), copies[0], copies[1], copies[2],
                                                  &device.velocityData(static_cast<int>(a)), empty },
                                                push, threads);
                !s) {
                return s;
            }
        }
    }

    if (guides) {
        PyroShapePush push;
        push.scalarTiles = device.tileCount();
        push.velocityTiles = device.velocityTileCount();
        const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(push.scalarTiles) * static_cast<std::uint64_t>(kSparseTileVoxels), &push.groupsX);
        const gpu::GpuBuffer* velocity = (device.velocityTileCount() > 0) ? &device.velocityData(0) : empty;
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_shape_guide,
                                            { &device.coords(), &device.neighbours(), &device.velocityCoords(), &device.velocityNeighbours(), params, ramps,
                                              scalar(t.threshold[0]), scalar(t.control[0]), scalar(t.threshold[1]), scalar(t.control[1]),
                                              scalar(t.threshold[2]), scalar(t.control[2]), empty, empty, empty, velocity, &device.scalarData(guide) },
                                            push, threads);
            !s) {
            return s;
        }
    }
    ctx.computeBarrier();

    return {};
} // recordShape

gpu::GpuKernelId
passKernel(PyroShapeForceKind force)
{
    switch (force) {
    case PyroShapeForceKind::eDisturbance:
        return gpu::GpuKernelId::pyro_shape_disturb;
    case PyroShapeForceKind::eTurbulence:
        return gpu::GpuKernelId::pyro_shape_turbulence;
    case PyroShapeForceKind::eShredding:
        break;
    }

    return gpu::GpuKernelId::pyro_shape_shred;
}

} // anonymous namespace

gpu::GpuStatus
pyroApplyShapeGpu(gpu::GpuRecordContext& ctx,
                  const SparseTileField& field,
                  SparseTileFieldGpu& device,
                  double dt,
                  double time,
                  const PyroShapeSettings& settings)
{
    return recordShape(ctx, device, shapeTerms(field, dt, time, settings), gpu::GpuKernelId::pyro_shape_apply, -1);
}

gpu::GpuStatus
pyroApplyShapePassGpu(gpu::GpuRecordContext& ctx,
                      const SparseTileField& field,
                      SparseTileFieldGpu& device,
                      PyroShapeForceKind force,
                      double dt,
                      double time,
                      const PyroShapeSettings& settings,
                      const std::string& guideField)
{
    const PyroShapeSettings only = onlyForce(force, settings);
    int guide = -1;
    if (!guideField.empty()) {
        try {
            checkGuideField(force, only, guideField);
        } catch (const std::invalid_argument& e) {
            gpu::GpuStatus s;
            s.result = VK_ERROR_INITIALIZATION_FAILED;
            s.message = e.what();

            return s;
        }
        guide = field.scalarFieldIndex(guideField);
        if ((guide < 0) || (guide >= device.scalarFieldCount())) {
            gpu::GpuStatus s;
            s.result = VK_ERROR_INITIALIZATION_FAILED;
            s.message = std::string("pyro ") + forceLabel(force) + ": no guide field named " + guideField + " on the device";

            return s;
        }
    }

    return recordShape(ctx, device, shapeTerms(field, dt, time, only), passKernel(force), guide);
}

gpu::GpuStatus
PyroShapeStep::recordGpu(PyroMicrosolverGpu& recorder,
                         const SparseTileField& field,
                         SparseTileFieldGpu& device,
                         const PyroSubstep& sub) const
{
    return pyroApplyShapePassGpu(recorder.context(), field, device, _force, sub.dt, pyroShapeNoiseTime(sub, _secondsPerFrame), _settings, _guideField);
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
