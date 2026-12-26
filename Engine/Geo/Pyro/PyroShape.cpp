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
#include <memory>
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
constexpr float kMinSpeed = 1e-6f;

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
    std::uint32_t rotational = 0;
    float squash = 0.f;
    float stretch = 0.f;
    float clipGradient = 0.f;
    // Scalar voxels per unit of velocity the temperature is shifted back by: tempInfluenceRate * dt /
    // voxelSize.
    float shift = 0.f;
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
static_assert(sizeof(PyroShapeForce) == 112, "must match pyro_shape.slang");
static_assert(sizeof(PyroShapeParams) == 380, "must match pyro_shape.slang");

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
    // Off when shredding is inactive.
    PyroShredTemperatureShift shredShift = PyroShredTemperatureShift::eOff;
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

// The threshold is the temperature threshold and the inverse span 2 / thresholdWidth, with a width
// of 0 or less the step mode.
void
setShredding(const SparseTileField& field,
             const PyroShreddingSettings& s,
             double dt,
             PyroShapeForce* f,
             int* index)
{
    *index = field.scalarFieldIndex(s.temperatureField);
    if (*index < 0) {
        return;
    }
    f->useThreshold = 1u;
    f->thresholdBackground = field.scalarBackground(*index);
    f->thresholdLow = static_cast<float>(s.temperatureThreshold);
    if (s.thresholdWidth > 0.) {
        f->thresholdMode = kThresholdLinear;
        f->thresholdInvSpan = static_cast<float>(2. / s.thresholdWidth);
    } else {
        f->thresholdMode = kThresholdStep;
    }
    f->squash = static_cast<float>(s.squash);
    f->stretch = static_cast<float>(s.stretch);
    f->clipGradient = static_cast<float>(s.clipGradient);
    f->shift = static_cast<float>(s.tempInfluenceRate * dt / field.voxelSize());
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
    setForce(field, s.shredding.amount, PyroNoiseSettings(), &p.shredding);
    if (p.disturbance.active != 0u) {
        p.disturbance.rotational = s.disturbance.rotational ? 1u : 0u;
        setThreshold(field, s.disturbance.thresholdField, s.disturbance.thresholdRange, false, &p.disturbance, &t.threshold[0]);
        setControl(field, s.disturbance.control, ramps, &p.disturbance, &t.control[0]);
    }
    if (p.turbulence.active != 0u) {
        setThreshold(field, s.turbulence.thresholdField, s.turbulence.influenceRange, !s.turbulence.useAsRange, &p.turbulence, &t.threshold[1]);
        setControl(field, s.turbulence.control, ramps, &p.turbulence, &t.control[1]);
    }
    if (p.shredding.active != 0u) {
        setShredding(field, s.shredding, dt, &p.shredding, &t.threshold[2]);
        if (t.threshold[2] < 0) {
            p.shredding.active = 0u;
        } else {
            setControl(field, s.shredding.control, ramps, &p.shredding, &t.control[2]);
            t.shredShift = s.shredding.modifyTemperature;
            if (t.shredShift == PyroShredTemperatureShift::eOff) {
                p.shredding.shift = 0.f;
            }
        }
    }
    t.ramps = ramps.data();
    t.any = (p.disturbance.active != 0u) || (p.turbulence.active != 0u) || (p.shredding.active != 0u);

    return t;
}

// The CPU twin of pyro_shape.slang's shapeRemap, equal to pyroRemapLinear and pyroRampAt.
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

// f * c of shredding at scalar index position @p index: 0 where f or c is.
float
shreddingFactor(const SparseTileField& field,
                const ShapeTerms& t,
                const SparseTileVec3d& index)
{
    const PyroShapeForce& f = t.params.shredding;
    const float temperature = field.sampleScalarIndex(t.threshold[2], index);
    float s;
    if (f.thresholdMode == kThresholdStep) {
        s = (temperature > f.thresholdLow) ? 1.f : ((temperature < f.thresholdLow) ? -1.f : 0.f);
    } else {
        s = std::clamp((temperature - f.thresholdLow) * f.thresholdInvSpan, -1.f, 1.f);
    }
    const float factor = (s < 0.f) ? -s * f.stretch : -s * f.squash;
    float w = 1.f;
    if (f.useControl != 0u) {
        const float c = field.sampleScalarIndex(t.control[2], index);
        w = controlWeight(t.ramps, c, f.controlLow, f.controlInvRange, f.controlStep != 0u, f.controlRamp);
    }

    return factor * w;
}

// Where shredding takes the temperature gradient from: the temperature field itself, or the shifted
// copy of it.
struct ShredGradient {
    const SparseTileField* field = nullptr;
    int index = -1;
};

// The unit gradient of the shred gradient source at scalar index position @p index and its length
// in field units per world unit, false where that length is at most kMinGradient.
bool
gradientNormal(const ShredGradient& source,
               float voxelSize,
               const SparseTileVec3d& index,
               float n[3],
               float* length)
{
    float g[3];
    for (int a = 0; a < 3; ++a) {
        SparseTileVec3d hi = index;
        SparseTileVec3d lo = index;
        hi[static_cast<std::size_t>(a)] += 1.;
        lo[static_cast<std::size_t>(a)] -= 1.;
        g[a] = (0.5f * (source.field->sampleScalarIndex(source.index, hi) - source.field->sampleScalarIndex(source.index, lo))) / voxelSize;
    }
    const float len = std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
    if (!(len > kMinGradient)) {
        return false;
    }
    const float inv = 1.f / len;
    n[0] = g[0] * inv;
    n[1] = g[1] * inv;
    n[2] = g[2] * inv;
    *length = len;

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
               const ShapeTerms& terms,
               const ShredGradient& gradient)
        : _field(field)
        , _t(terms)
        , _p(terms.params)
        , _gradient(gradient)
    {
    }

    float operator()(PyroShapeForceKind force,
                     int axis,
                     int i,
                     int j,
                     int k,
                     float v) const
    {
        const Face f = face(axis, i, j, k);
        float accel = 0.f;
        float shred = 0.f;
        if ((force == PyroShapeForceKind::eDisturbance) && (_p.disturbance.active != 0u) && (_p.disturbance.rotational != 0u)) {
            return rotation(axis, f, v);
        } else if ((force == PyroShapeForceKind::eDisturbance) && (_p.disturbance.active != 0u)) {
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
        // Velocity index position, exact, so the face's own sample sits on its lattice node.
        SparseTileVec3d velocity;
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
        f.velocity = { static_cast<double>(i), static_cast<double>(j), static_cast<double>(k) };
        f.velocity[static_cast<std::size_t>(axis)] -= 0.5;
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

    // The face's component of the velocity turned toward the noise at the same speed, or @p v where
    // there is nothing to turn.
    float rotation(int axis,
                   const Face& face,
                   float v) const
    {
        const PyroShapeForce& f = _p.disturbance;
        const float w = forceWeight(_field, _t, f, 0, face.index);
        if (w == 0.f) {
            return v;
        }
        const SparseTileVec3f u = _field.sampleVelocityIndex(face.velocity);
        const float speed = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if (!(speed > kMinSpeed)) {
            return v;
        }
        const PyroNoiseVec3 n = disturbanceNoise(f, face.x, face.y, face.z, _p.time);
        const float a = f.amount * w * _p.dt;
        const float r[3] = { u[0] + a * n.x, u[1] + a * n.y, u[2] + a * n.z };
        const float len = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
        if (!(len > kMinSpeed)) {
            return v;
        }
        const float inv = 1.f / len;

        return speed * (r[axis] * inv);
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

    // The temperature field is present whenever shredding is active.
    float shredding(int axis,
                    const Face& face) const
    {
        const float factor = shreddingFactor(_field, _t, face.index);
        if (factor == 0.f) {
            return 0.f;
        }
        float n[3];
        float len = 0.f;
        if (!gradientNormal(_gradient, _p.voxelSize, face.index, n, &len)) {
            return 0.f;
        }
        const float k = std::clamp(_p.shredding.amount * factor * std::min(len, _p.shredding.clipGradient) * _p.dt, -1.f, 1.f);
        if (k == 0.f) {
            return 0.f;
        }
        const SparseTileVec3f u = _field.sampleVelocityIndex(face.velocity);
        const float un = u[0] * n[0] + u[1] * n[1] + u[2] * n[2];

        return k * un * n[axis];
    }

    const SparseTileField& _field;
    const ShapeTerms& _t;
    const PyroShapeParams& _p;
    ShredGradient _gradient;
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

// Rotation and shredding sample every component at the face, so they need @p fromCopy: every new
// value computed before any is written.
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

// pyro_shape_guide in pyro_shape.slang must match.
float
guideMask(const SparseTileField& field,
          const ShapeTerms& t,
          const ShredGradient& gradient,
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
        if (p.shredding.active == 0u) {
            return 0.f;
        }
        const float factor = shreddingFactor(field, t, index);
        float n[3];
        float len = 0.f;

        return gradientNormal(gradient, p.voxelSize, index, n, &len) ? factor : 0.f;
    }
    }

    return 0.f;
}

void
writeGuide(SparseTileField& field,
           const ShapeTerms& t,
           const ShredGradient& gradient,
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
            data[static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(off)] = guideMask(field, t, gradient, force, index);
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
             double* amount)
{
    switch (force) {
    case PyroShapeForceKind::eDisturbance:
        *threshold = s.disturbance.thresholdField;
        *control = &s.disturbance.control;
        *amount = s.disturbance.amount;
        break;
    case PyroShapeForceKind::eTurbulence:
        *threshold = s.turbulence.thresholdField;
        *control = &s.turbulence.control;
        *amount = s.turbulence.amount;
        break;
    case PyroShapeForceKind::eShredding:
        *threshold = s.shredding.temperatureField;
        *control = &s.shredding.control;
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
    double amount = 0.;
    readFieldsOf(force, s, &threshold, &control, &amount);
    if ((guide == threshold) || (control->use && (guide == control->field))) {
        throw std::invalid_argument(std::string("pyro ") + forceLabel(force) + ": the guide field " + guide + " is a field the pass reads");
    }
}

// The temperature shifted back along the velocity, on a scalar-only field of the same tiles: each
// voxel centre reads the temperature at its index position minus u * shift, u the velocity at the
// centre. pyro_shape_shift in pyro_shape.slang must match.
std::unique_ptr<SparseTileField>
shiftedTemperature(const SparseTileField& field,
                   const ShapeTerms& t)
{
    const PyroShapeParams& p = t.params;
    const int temperature = t.threshold[2];
    auto out = std::make_unique<SparseTileField>(field.voxelSize(), field.origin(), 1., SparseTileField::Lattices::eScalarOnly);
    out->setActiveTiles(field.topology().coords());
    (void)out->addScalarField("temperature", field.scalarBackground(temperature));
    float* data = out->scalarData(0);
    const SparseTileTopology& topology = field.topology();
    const float shift = p.shredding.shift;
    field.forEachTile([&](std::int32_t slot) {
        const SparseTileCoord c = topology.coordOf(slot);
        for (int off = 0; off < kSparseTileVoxels; ++off) {
            const float i = static_cast<float>(c.x * kSparseTileDim + (off >> 6));
            const float j = static_cast<float>(c.y * kSparseTileDim + ((off >> 3) & 7));
            const float k = static_cast<float>(c.z * kSparseTileDim + (off & 7));
            const SparseTileVec3f u = field.sampleVelocityIndex({ static_cast<double>((i + 0.5f) / p.latticeScale - 0.5f),
                                                                  static_cast<double>((j + 0.5f) / p.latticeScale - 0.5f),
                                                                  static_cast<double>((k + 0.5f) / p.latticeScale - 0.5f) });
            const SparseTileVec3d back = { static_cast<double>(i - u[0] * shift), static_cast<double>(j - u[1] * shift),
                                           static_cast<double>(k - u[2] * shift) };
            data[static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(off)] = field.sampleScalarIndex(temperature, back);
        }
    });

    return out;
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
    ShredGradient gradient;
    gradient.field = &field;
    gradient.index = t.threshold[2];
    std::unique_ptr<SparseTileField> shifted;
    if (t.shredShift != PyroShredTemperatureShift::eOff) {
        shifted = shiftedTemperature(field, t);
        gradient.field = shifted.get();
        gradient.index = 0;
    }
    if (t.any && (field.velocityTileCount() > 0)) {
        const FaceShaper shape(field, t, gradient);
        const bool fromCopy = (force == PyroShapeForceKind::eShredding) || (t.params.disturbance.rotational != 0u);
        shapeVelocity(field, fromCopy, [&](int axis, int i, int j, int k, float v) {
            return shape(force, axis, i, j, k, v);
        });
    }
    if (guide >= 0) {
        writeGuide(field, t, gradient, force, guide);
    }
    if (t.shredShift == PyroShredTemperatureShift::eShiftTemperature) {
        const float* from = shifted->scalarData(0);
        std::copy(from, from + field.tileCount() * kSparseTileVoxels, field.scalarData(t.threshold[2]));
    }
}

} // anonymous namespace

bool
pyroShapeBlockSizeClamped(const PyroShapeSettings& settings,
                          double voxelSize)
{
    const auto clamped = [voxelSize](double amount, const PyroNoiseSettings& noise) {
        PyroNoiseSettings n = noise;
        n.voxelSize = static_cast<float>(voxelSize);

        return (static_cast<float>(amount) != 0.f) && (n.mode == kPyroNoiseBlockBased) && pyroNoiseBlockSizeClamped(n);
    };

    return clamped(settings.disturbance.amount, settings.disturbance.noise);
}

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
    const PyroShreddingSettings& shred = _settings.shredding;
    if ((_force == PyroShapeForceKind::eShredding) && (static_cast<float>(shred.amount) != 0.f)
        && (shred.modifyTemperature == PyroShredTemperatureShift::eShiftTemperature)) {
        PyroResidentField temperature;
        temperature.name = shred.temperatureField;
        temperature.type = PyroResidentField::Type::eScalar;
        fields.push_back(temperature);
    }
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
PyroShapeStep::startsMotion() const
{
    return (_force != PyroShapeForceKind::eShredding) && !((_force == PyroShapeForceKind::eDisturbance) && _settings.disturbance.rotational);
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
    double amount = 0.;
    readFieldsOf(_force, _settings, &threshold, &control, &amount);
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
    const int thresholdIndex = field.scalarFieldIndex(threshold);
    if (thresholdIndex < 0) {
        if (_force == PyroShapeForceKind::eShredding) {
            add("Shredding: there is no temperature field named " + threshold + " to shred along, so it does nothing.");
        } else {
            add("The " + label + " has no field named " + threshold + " to threshold by, so it acts everywhere.");
        }
    } else if ((_force == PyroShapeForceKind::eShredding) && (_settings.shredding.modifyTemperature == PyroShredTemperatureShift::eShiftTemperature)
               && (field.tileCount() > 0)) {
        // Shift Temperature makes the temperature field resident, so a missing or misspelt one is
        // created at its background on the first step and is only recognisable by staying flat.
        const float* data = field.scalarData(thresholdIndex);
        const float background = field.scalarBackground(thresholdIndex);
        const std::size_t voxels = field.tileCount() * kSparseTileVoxels;
        const bool flat = std::all_of(data, data + voxels, [background](float v) { return v == background; });
        if (flat) {
            add("Shredding: the temperature field named " + threshold + " holds only its background value, so it does nothing.");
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

// A @p guide of -1 records no guide.
gpu::GpuStatus
recordShape(gpu::GpuRecordContext& ctx,
            SparseTileFieldGpu& device,
            const ShapeTerms& t,
            gpu::GpuKernelId velocityKernel,
            int guide)
{
    const bool shapes = t.any && (device.velocityTileCount() > 0);
    const bool guides = (guide >= 0) && (device.tileCount() > 0);
    const bool shifts = (t.shredShift == PyroShredTemperatureShift::eShiftTemperature) && (device.tileCount() > 0);
    if (!shapes && !guides && !shifts) {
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

    // The shifted temperature is taken from the velocity before the pass, so it is drawn first.
    const gpu::GpuBuffer* gradient = scalar(t.threshold[2]);
    gpu::GpuBuffer* shifted = nullptr;
    if ((t.shredShift != PyroShredTemperatureShift::eOff) && (device.tileCount() > 0)) {
        const std::uint64_t bytes = static_cast<std::uint64_t>(device.tileCount()) * kSparseTileVoxels * sizeof(float);
        if (gpu::GpuStatus s = ctx.scratch(bytes, shifted); !s) {
            return s;
        }
        std::array<const gpu::GpuBuffer*, 3> velocity = { empty, empty, empty };
        if (device.velocityTileCount() > 0) {
            velocity = { &device.velocityData(0), &device.velocityData(1), &device.velocityData(2) };
        }
        PyroShapePush push;
        push.scalarTiles = device.tileCount();
        push.velocityTiles = device.velocityTileCount();
        const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(push.scalarTiles) * static_cast<std::uint64_t>(kSparseTileVoxels), &push.groupsX);
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_shape_shift,
                                            { &device.coords(), &device.neighbours(), &device.velocityCoords(), &device.velocityNeighbours(), params, ramps,
                                              empty, empty, empty, empty, scalar(t.threshold[2]), empty, velocity[0], velocity[1], velocity[2],
                                              empty, shifted, empty },
                                            push, threads);
            !s) {
            return s;
        }
        ctx.computeBarrier();
        gradient = shifted;
    }

    if (shapes) {
        // Rotation and shredding sample every component at the face, so they read a copy of the
        // velocity taken before any component is written.
        std::array<const gpu::GpuBuffer*, 3> copies = { empty, empty, empty };
        if ((t.params.shredding.active != 0u) || (t.params.disturbance.rotational != 0u)) {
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
                                                  &device.velocityData(static_cast<int>(a)), empty, gradient },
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
                                              scalar(t.threshold[2]), scalar(t.control[2]), empty, empty, empty, velocity, &device.scalarData(guide), gradient },
                                            push, threads);
            !s) {
            return s;
        }
    }
    if ((t.shredShift == PyroShredTemperatureShift::eShiftTemperature) && (shifted != nullptr)) {
        const std::uint64_t bytes = static_cast<std::uint64_t>(device.tileCount()) * kSparseTileVoxels * sizeof(float);
        if (gpu::GpuStatus s = ctx.copyBuffer(*shifted, 0, device.scalarData(t.threshold[2]), 0, bytes); !s) {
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
