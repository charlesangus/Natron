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

#include "PyroSharpen.h"

#include <algorithm>
#include <array>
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

// pyro_sharpen.slang's PyroSharpenParams, read from a storage buffer.
struct PyroSharpenParams {
    // amount * dt.
    float rate = 0.f;
    float threshold2 = 0.f;
    // The velocity voxel in scalar voxels.
    float latticeScale = 1.f;
    std::uint32_t useControl = 0;
    std::uint32_t controlStep = 0;
    float controlLow = 0.f;
    float controlInvRange = 1.f;
    // count << 16 into the ramp buffer; count 0 is the linear remap.
    std::uint32_t controlRamp = 0;
    float controlBackground = 0.f;
    std::uint32_t pad0 = 0;
    std::uint32_t pad1 = 0;
    std::uint32_t pad2 = 0;
};

static_assert(std::is_trivially_copyable<PyroSharpenParams>::value, "uploaded to the GPU");
static_assert(sizeof(PyroSharpenParams) == 48, "must match pyro_sharpen.slang");

enum class TargetKind {
    eScalar,
    eVector,
    eVelocity,
};

struct Target {
    TargetKind kind = TargetKind::eScalar;
    int index = -1;
};

void
checkFinite(double value,
            const char* what)
{
    if (!std::isfinite(value) || (value < 0.)) {
        throw std::invalid_argument(std::string("pyro sharpen: ") + what + " must be a finite number of at least 0");
    }
}

// The listed fields @p field holds, in list order and once each; @p missing gets the others.
std::vector<Target>
targetsOf(const SparseTileField& field,
          const PyroSharpenSettings& s,
          std::vector<std::string>* missing)
{
    std::vector<Target> targets;
    std::vector<std::string> seen;
    for (const std::string& name : s.fields) {
        if (name.empty() || (std::find(seen.begin(), seen.end(), name) != seen.end())) {
            continue;
        }
        seen.push_back(name);
        Target t;
        if (name == kPyroSharpenVelocityField) {
            t.kind = TargetKind::eVelocity;
        } else if ((t.index = field.scalarFieldIndex(name)) >= 0) {
            t.kind = TargetKind::eScalar;
        } else if ((t.index = field.vectorFieldIndex(name)) >= 0) {
            t.kind = TargetKind::eVector;
        } else {
            if (missing) {
                missing->push_back(name);
            }
            continue;
        }
        targets.push_back(t);
    }

    return targets;
}

struct SharpenTerms {
    PyroSharpenParams params;
    std::vector<float> ramp;
    int control = -1;
    float threshold = 0.f;
    float colorThreshold = 0.f;
};

SharpenTerms
sharpenTerms(const SparseTileField& field,
             double dt,
             const PyroSharpenSettings& s)
{
    pyroValidateSharpen(s);
    SharpenTerms t;
    PyroSharpenParams& p = t.params;
    p.rate = static_cast<float>(s.amount * dt);
    p.latticeScale = static_cast<float>(field.velocityVoxelScale());
    t.threshold = static_cast<float>(s.threshold);
    t.colorThreshold = static_cast<float>(s.colorThreshold);
    t.control = s.control.use ? field.scalarFieldIndex(s.control.field) : -1;
    if (t.control >= 0) {
        const PyroRemap remap(s.control.remap);
        p.useControl = 1u;
        p.controlStep = remap.terms().step ? 1u : 0u;
        p.controlLow = remap.terms().low;
        p.controlInvRange = remap.terms().invRange;
        p.controlBackground = field.scalarBackground(t.control);
        t.ramp = remap.activeRamp();
        p.controlRamp = static_cast<std::uint32_t>(t.ramp.size()) << 16;
    }

    return t;
}

bool
runs(const SharpenTerms& t,
     const PyroSharpenSettings& s)
{
    return (t.params.rate != 0.f) && (s.radius > 0.);
}

// The control value a voxel's weight comes from: the voxel's own on the scalar lattice
// (@p faceAxis -1), else the control sampled at the centre of face @p faceAxis of velocity voxel
// (i, j, k). The twin of pyro_sharpen_apply's.
float
controlAt(const SparseTileField& field,
          const SharpenTerms& t,
          const float* control,
          int faceAxis,
          std::size_t at,
          int i,
          int j,
          int k)
{
    if (faceAxis < 0) {
        return control[at];
    }
    const float s = t.params.latticeScale;
    float p[3] = { (static_cast<float>(i) + 0.5f) * s - 0.5f, (static_cast<float>(j) + 0.5f) * s - 0.5f, (static_cast<float>(k) + 0.5f) * s - 0.5f };
    p[faceAxis] = p[faceAxis] - 0.5f * s;
    const SparseTileVec3d index = { static_cast<double>(p[0]), static_cast<double>(p[1]), static_cast<double>(p[2]) };

    return field.sampleScalarIndex(t.control, index);
}

// Sharpens @p data, @p stride floats per voxel of the lattice of @p velocity, in place.
void
sharpenCpu(const SparseTileField& field,
           const SharpenTerms& t,
           const PyroRemap& remap,
           const SparseTileBlurSettings& blur,
           bool velocity,
           int faceAxis,
           float* data,
           int stride,
           const float* background,
           float threshold)
{
    const std::size_t tiles = velocity ? field.velocityTileCount() : field.tileCount();
    if (tiles == 0) {
        return;
    }
    const std::size_t width = static_cast<std::size_t>(stride);
    std::vector<float> blurred(data, data + tiles * kSparseTileVoxels * width);
    sparseTileBlur(field, velocity, blurred.data(), stride, background, blur);
    const float rate = t.params.rate;
    const float threshold2 = threshold * threshold;
    const float* control = (t.control >= 0) ? field.scalarData(t.control) : nullptr;
    const SparseTileTopology& topology = velocity ? field.velocityTopology() : field.topology();
    const auto body = [&](std::int32_t slot) {
        const SparseTileCoord c = topology.coordOf(slot);
        for (int off = 0; off < kSparseTileVoxels; ++off) {
            const std::size_t v = static_cast<std::size_t>(slot) * kSparseTileVoxels + static_cast<std::size_t>(off);
            const std::size_t at = v * width;
            const float d0 = data[at] - blurred[at];
            float d1 = 0.f;
            float d2 = 0.f;
            float length2 = d0 * d0;
            if (width == 3) {
                d1 = data[at + 1] - blurred[at + 1];
                d2 = data[at + 2] - blurred[at + 2];
                length2 = length2 + d1 * d1;
                length2 = length2 + d2 * d2;
            }
            if (!(length2 > threshold2)) {
                continue;
            }
            float k = rate;
            if (control) {
                const float value = controlAt(field, t, control, faceAxis, v, c.x * kSparseTileDim + (off >> 6),
                                              c.y * kSparseTileDim + ((off >> 3) & 7), c.z * kSparseTileDim + (off & 7));
                k = k * remap(value);
            }
            data[at] = data[at] + k * d0;
            if (width == 3) {
                data[at + 1] = data[at + 1] + k * d1;
                data[at + 2] = data[at + 2] + k * d2;
            }
        }
    };
    if (velocity) {
        field.forEachVelocityTile(body);
    } else {
        field.forEachTile(body);
    }
} // sharpenCpu

} // anonymous namespace

void
pyroValidateSharpen(const PyroSharpenSettings& settings)
{
    checkFinite(settings.amount, "Amount");
    checkFinite(settings.radius, "Radius");
    checkFinite(settings.threshold, "Threshold");
    checkFinite(settings.colorThreshold, "Color Threshold");
    pyroValidateRemap(settings.control.remap, "sharpen control");
}

SparseTileBlurSettings
pyroSharpenBlur(const SparseTileField& field,
                bool velocity,
                double radius)
{
    // A gaussian of standard deviation radius: SparseTileFilter's sigma is a third of its radius.
    const double h = velocity ? field.velocityVoxelSize() : field.voxelSize();
    const double voxels = 3. * radius / h;
    SparseTileBlurSettings blur;
    blur.kernel = SparseTileFilterKernel::eGaussian;
    blur.radius = { voxels, voxels, voxels };
    blur.iterations = 1;

    return blur;
}

std::string
pyroSharpenNote(const SparseTileField& field,
                const PyroSharpenSettings& settings)
{
    std::vector<std::string> missing;
    (void)targetsOf(field, settings, &missing);
    std::string note;
    if (!missing.empty()) {
        note = "Sharpen has no field named";
        for (std::size_t i = 0; i < missing.size(); ++i) {
            note += ((i == 0) ? " " : ", ") + missing[i];
        }
        note += ", so it leaves it out.";
    }
    if (settings.control.use && (field.scalarFieldIndex(settings.control.field) < 0)) {
        note += std::string(note.empty() ? "" : " ") + "Sharpen has no control field named " + settings.control.field + ", so it is not masked.";
    }

    return note;
}

void
pyroApplySharpen(SparseTileField& field,
                 double dt,
                 const PyroSharpenSettings& settings)
{
    const SharpenTerms t = sharpenTerms(field, dt, settings);
    if (!runs(t, settings)) {
        return;
    }
    const PyroRemap remap(settings.control.remap);
    const SparseTileBlurSettings scalarBlur = pyroSharpenBlur(field, false, settings.radius);
    const SparseTileBlurSettings velocityBlur = pyroSharpenBlur(field, true, settings.radius);
    for (const Target& target : targetsOf(field, settings, nullptr)) {
        if (target.kind == TargetKind::eScalar) {
            const float background = field.scalarBackground(target.index);
            sharpenCpu(field, t, remap, scalarBlur, false, -1, field.scalarData(target.index), 1, &background, t.threshold);
        } else if (target.kind == TargetKind::eVector) {
            const SparseTileVec3f background = field.vectorBackground(target.index);
            sharpenCpu(field, t, remap, scalarBlur, false, -1, field.vectorData(target.index), 3, background.data(), t.colorThreshold);
        } else {
            const SparseTileVec3f background = field.velocityBackground();
            for (int a = 0; a < 3; ++a) {
                sharpenCpu(field, t, remap, velocityBlur, true, a, field.velocityData(a), 1, &background[static_cast<std::size_t>(a)], t.threshold);
            }
        }
    }
}

PyroSharpenStep::PyroSharpenStep(PyroSharpenSettings settings)
    : _settings(std::move(settings))
{
    pyroValidateSharpen(_settings);
}

bool
PyroSharpenStep::writesVelocity() const
{
    return std::find(_settings.fields.begin(), _settings.fields.end(), std::string(kPyroSharpenVelocityField)) != _settings.fields.end();
}

bool
PyroSharpenStep::startsMotion() const
{
    return false;
}

bool
PyroSharpenStep::gpuRuns(std::string* /*why*/) const
{
    return true;
}

void
PyroSharpenStep::applyCpu(SparseTileField& field,
                          const PyroSubstep& sub) const
{
    pyroApplySharpen(field, sub.dt, _settings);
}

std::string
PyroSharpenStep::note(const SparseTileField& field) const
{
    return pyroSharpenNote(field, _settings);
}

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;
// Vulkan refuses zero-sized buffers.
constexpr std::uint64_t kMinBufferBytes = 16;
// The push axis of a field on the scalar lattice, whose control is read at the voxel itself.
constexpr std::uint32_t kCellAxis = 3;

// pyro_sharpen.slang's PyroSharpenPush.
struct PyroSharpenPush {
    std::uint32_t tiles = 0;
    std::uint32_t scalarTiles = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t stride = 1;
    std::uint32_t axis = kCellAxis;
    std::uint32_t pad0 = 0;
    std::uint32_t pad1 = 0;
    std::uint32_t pad2 = 0;
};

static_assert(std::is_trivially_copyable<PyroSharpenPush>::value, "pushed to the GPU");
static_assert(sizeof(PyroSharpenPush) == 32, "must match pyro_sharpen.slang");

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

gpu::GpuStatus
initializationFailure(const std::string& message)
{
    gpu::GpuStatus s;
    s.result = VK_ERROR_INITIALIZATION_FAILED;
    s.message = message;

    return s;
}

} // anonymous namespace

gpu::GpuStatus
pyroApplySharpenGpu(gpu::GpuRecordContext& ctx,
                    const SparseTileField& field,
                    SparseTileFieldGpu& device,
                    double dt,
                    const PyroSharpenSettings& settings)
{
    SharpenTerms t;
    try {
        t = sharpenTerms(field, dt, settings);
    } catch (const std::invalid_argument& e) {
        return initializationFailure(e.what());
    }
    if (!runs(t, settings)) {
        return {};
    }
    if ((t.control >= 0) && (t.control >= device.scalarFieldCount())) {
        return initializationFailure("pyro sharpen: no control field named " + settings.control.field + " on the device");
    }

    gpu::GpuBuffer* empty = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(kMinBufferBytes, empty); !s) {
        return s;
    }
    gpu::GpuBuffer* ramp = empty;
    if (!t.ramp.empty()) {
        if (gpu::GpuStatus s = ctx.scratch(std::max<std::uint64_t>(t.ramp.size() * sizeof(float), kMinBufferBytes), ramp); !s) {
            return s;
        }
        if (gpu::GpuStatus s = ctx.updateBuffer(*ramp, 0, std::as_bytes(std::span<const float>(t.ramp))); !s) {
            return s;
        }
    }
    const gpu::GpuBuffer* control = (t.control >= 0) ? &device.scalarData(t.control) : empty;
    const SparseTileBlurSettings scalarBlur = pyroSharpenBlur(field, false, settings.radius);
    const SparseTileBlurSettings velocityBlur = pyroSharpenBlur(field, true, settings.radius);

    // The threshold differs between scalar and vector fields, so each kind gets its own params.
    std::array<gpu::GpuBuffer*, 2> paramsByThreshold = { nullptr, nullptr };
    for (std::size_t i = 0; i < paramsByThreshold.size(); ++i) {
        if (gpu::GpuStatus s = ctx.scratch(std::max<std::uint64_t>(sizeof(PyroSharpenParams), kMinBufferBytes), paramsByThreshold[i]); !s) {
            return s;
        }
        PyroSharpenParams p = t.params;
        const float threshold = (i == 0) ? t.threshold : t.colorThreshold;
        p.threshold2 = threshold * threshold;
        if (gpu::GpuStatus s = ctx.updateBuffer(*paramsByThreshold[i], 0, std::as_bytes(std::span<const PyroSharpenParams>(&p, 1))); !s) {
            return s;
        }
    }

    const std::vector<Target> targets = targetsOf(field, settings, nullptr);
    std::uint64_t scratchBytes = 0;
    for (const Target& target : targets) {
        const std::uint64_t tiles = (target.kind == TargetKind::eVelocity) ? device.velocityTileCount() : device.tileCount();
        const std::uint64_t stride = (target.kind == TargetKind::eVector) ? 3 : 1;
        scratchBytes = std::max(scratchBytes, tiles * kSparseTileVoxels * stride * sizeof(float));
    }
    if (scratchBytes == 0) {
        return {};
    }
    // Every field reuses the same three buffers: the copy that starts a field is ordered after the
    // previous field's apply, the last work to read them.
    std::array<gpu::GpuBuffer*, 3> scratch = { nullptr, nullptr, nullptr };
    for (gpu::GpuBuffer*& buffer : scratch) {
        if (gpu::GpuStatus s = ctx.scratch(scratchBytes, buffer); !s) {
            return s;
        }
    }
    gpu::GpuBuffer* blurred = scratch[0];

    const auto sharpen = [&](const gpu::GpuBuffer& data, bool velocity, std::uint32_t axis, int stride, const float* background) -> gpu::GpuStatus {
        const std::uint32_t tiles = velocity ? device.velocityTileCount() : device.tileCount();
        if (tiles == 0) {
            return {};
        }
        const std::uint64_t bytes = static_cast<std::uint64_t>(tiles) * kSparseTileVoxels * static_cast<std::uint64_t>(stride) * sizeof(float);
        if (gpu::GpuStatus s = ctx.copyBuffer(data, 0, *blurred, 0, bytes); !s) {
            return s;
        }
        if (gpu::GpuStatus s = sparseTileBlurGpu(ctx, device, velocity, *blurred, stride, background, velocity ? velocityBlur : scalarBlur, *scratch[1], *scratch[2]);
            !s) {
            return s;
        }
        ctx.computeBarrier();
        PyroSharpenPush push;
        push.tiles = tiles;
        push.scalarTiles = device.tileCount();
        push.stride = static_cast<std::uint32_t>(stride);
        push.axis = axis;
        const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(tiles) * kSparseTileVoxels, &push.groupsX);
        const gpu::GpuBuffer* coords = velocity ? &device.velocityCoords() : &device.coords();
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_sharpen_apply,
                                            { coords, &device.coords(), &device.neighbours(), paramsByThreshold[(stride == 3) ? 1u : 0u], ramp, control,
                                              blurred, &data },
                                            push, threads);
            !s) {
            return s;
        }
        // A later field may read this one as its control.
        ctx.computeBarrier();

        return {};
    };

    for (const Target& target : targets) {
        if (target.kind == TargetKind::eScalar) {
            if (target.index >= device.scalarFieldCount()) {
                return initializationFailure("pyro sharpen: a listed scalar field is missing on the device");
            }
            const float background = field.scalarBackground(target.index);
            if (gpu::GpuStatus s = sharpen(device.scalarData(target.index), false, kCellAxis, 1, &background); !s) {
                return s;
            }
        } else if (target.kind == TargetKind::eVector) {
            if (target.index >= device.vectorFieldCount()) {
                return initializationFailure("pyro sharpen: a listed vector field is missing on the device");
            }
            const SparseTileVec3f background = field.vectorBackground(target.index);
            if (gpu::GpuStatus s = sharpen(device.vectorData(target.index), false, kCellAxis, 3, background.data()); !s) {
                return s;
            }
        } else {
            const SparseTileVec3f background = field.velocityBackground();
            for (std::uint32_t a = 0; a < 3; ++a) {
                if (gpu::GpuStatus s = sharpen(device.velocityData(static_cast<int>(a)), true, a, 1, &background[a]); !s) {
                    return s;
                }
            }
        }
    }

    return {};
} // pyroApplySharpenGpu

gpu::GpuStatus
PyroSharpenStep::recordGpu(PyroMicrosolverGpu& recorder,
                           const SparseTileField& field,
                           SparseTileFieldGpu& device,
                           const PyroSubstep& sub) const
{
    return pyroApplySharpenGpu(recorder.context(), field, device, sub.dt, _settings);
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
