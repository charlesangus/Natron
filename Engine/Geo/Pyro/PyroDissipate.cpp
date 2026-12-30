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

#include "PyroDissipate.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"

#ifdef NATRON_HAVE_GPU
#include <span>
#include <type_traits>

#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

bool
isScalar(const PyroDissipateField& f)
{
    return f.type == PyroResidentField::Type::eScalar;
}

int
fieldIndex(const SparseTileField& field,
           const PyroDissipateField& f)
{
    return isScalar(f) ? field.scalarFieldIndex(f.name) : field.vectorFieldIndex(f.name);
}

bool
existsAsOtherKind(const SparseTileField& field,
                  const PyroDissipateField& f)
{
    return isScalar(f) ? (field.vectorFieldIndex(f.name) >= 0) : (field.scalarFieldIndex(f.name) >= 0);
}

void
appendNote(std::string& note,
           const std::string& part)
{
    if (!note.empty()) {
        note += "; ";
    }
    note += part;
}

// Shared by the CPU loop and pyro_dissipate so both evaluate the same float expressions.
struct DissipateTerms {
    int index = -1;
    int control = -1;
    std::uint32_t stride = 1;
    bool dissipate = false;
    bool subtract = false;
    bool bound = false;
    bool tolerance = false;
    bool max = false;
    bool clamp = false;
    float amount = 0.f;
    float toleranceValue = 0.f;
    float maxValue = 0.f;
    std::array<float, 3> target = { 0.f, 0.f, 0.f };
    PyroBoundTerms boundTerms;

    bool active() const { return dissipate || tolerance || max || clamp; }
};

// The voxel arithmetic pyro_dissipate mirrors: the move toward the target, then the tolerance and
// the maximum. Clamp Below is applied by the caller, on the first component of a scalar only.
float
dissipateValue(const DissipateTerms& t,
               float v,
               float target,
               float weight,
               float dt)
{
    if (t.dissipate) {
        if (t.subtract) {
            const float step = std::max(t.amount * weight * dt, 0.f);
            v = (v > target) ? std::max(v - step, target) : std::min(v + step, target);
        } else {
            const float keep = std::pow(1.f - std::clamp(t.amount * weight, 0.f, 1.f), dt);
            v = target + (v - target) * keep;
        }
    }
    if (t.tolerance && (std::abs(v - target) <= t.toleranceValue)) {
        v = target;
    }
    if (t.max) {
        v = std::min(v, t.maxValue);
    }

    return v;
}

DissipateTerms
dissipateTerms(const SparseTileField& field,
               const PyroDissipateField& f,
               const PyroDissipateSettings& settings)
{
    DissipateTerms t;
    t.index = fieldIndex(field, f);
    t.stride = isScalar(f) ? 1u : 3u;
    t.dissipate = f.amount > 0.;
    t.subtract = f.mode == PyroDissipateField::Mode::eSubtract;
    t.bound = t.dissipate && f.bound.use;
    t.tolerance = f.useTolerance;
    t.max = f.useMax;
    t.clamp = settings.clampBelow && f.clamp && isScalar(f);
    // A float infinity times a weight of 0 would turn the voxels the row leaves alone into NaN.
    t.amount = static_cast<float>(std::min(f.amount, static_cast<double>(std::numeric_limits<float>::max())));
    t.toleranceValue = static_cast<float>(f.tolerance);
    t.maxValue = static_cast<float>(f.max);
    t.target = { f.target[0], f.target[1], f.target[2] };
    if (t.dissipate && !f.control.empty()) {
        t.control = field.scalarFieldIndex(f.control);
    }
    if (t.bound) {
        t.boundTerms = pyroBoundTerms(field, f.bound);
    }

    return t;
}

// Whether @p name is a scalar field once the pass has added the fields it writes, which it does
// before dissipating any, so an entry may be controlled by a field listed after it.
bool
hasScalarControl(const SparseTileField& field,
                 const PyroDissipateSettings& settings,
                 const std::string& name)
{
    if (field.scalarFieldIndex(name) >= 0) {
        return true;
    }

    return std::any_of(settings.fields.begin(), settings.fields.end(), [&](const PyroDissipateField& f) {
        return isScalar(f) && (f.name == name) && !existsAsOtherKind(field, f);
    });
}

} // anonymous namespace

void
pyroResolveDissipateMode(PyroDissipateField& f,
                         PyroDissipateMode mode,
                         double value)
{
    // Finite, so validation passes it, yet any positive weight saturates the move.
    const double atOnce = std::numeric_limits<float>::max();
    switch (mode) {
    case PyroDissipateMode::eDissipationRate:
        f.mode = PyroDissipateField::Mode::eRate;
        f.amount = value;
        break;
    case PyroDissipateMode::eSubtractionRate:
        f.mode = PyroDissipateField::Mode::eSubtract;
        f.amount = value;
        break;
    case PyroDissipateMode::eLifespan:
        f.mode = PyroDissipateField::Mode::eSubtract;
        f.amount = (value == 0.) ? atOnce : 1. / value;
        break;
    case PyroDissipateMode::eHalfLife:
        f.mode = PyroDissipateField::Mode::eRate;
        f.amount = (value == 0.) ? atOnce : 1. - std::exp2(-1. / value);
        break;
    }
}

void
pyroValidateDissipate(const PyroDissipateSettings& settings)
{
    for (const PyroDissipateField& f : settings.fields) {
        if (f.name.empty() || (f.name == kSparseTileVelocityGridName)) {
            throw std::invalid_argument("pyro dissipate: a listed field needs a name other than the velocity's");
        }
        if (!(std::isfinite(f.amount) && (f.amount >= 0.))) {
            throw std::invalid_argument("pyro dissipate: the amount of " + f.name + " must be finite and non-negative");
        }
        if (!(std::isfinite(f.tolerance) && (f.tolerance >= 0.))) {
            throw std::invalid_argument("pyro dissipate: the goal tolerance of " + f.name + " must be finite and non-negative");
        }
        if (!std::isfinite(f.max)) {
            throw std::invalid_argument("pyro dissipate: the maximum limit of " + f.name + " must be finite");
        }
        if (!std::isfinite(f.target[0]) || !std::isfinite(f.target[1]) || !std::isfinite(f.target[2])) {
            throw std::invalid_argument("pyro dissipate: the target of " + f.name + " must be finite");
        }
        pyroValidateRemap(f.controlRemap, "dissipation control");
        pyroValidateBound(f.bound, "dissipation bound");
    }
    if (!std::isfinite(settings.clampThreshold)) {
        throw std::invalid_argument("pyro dissipate: the Clamp Below threshold must be finite");
    }
}

std::vector<PyroResidentField>
pyroDissipateWrites(const PyroDissipateSettings& settings)
{
    std::vector<PyroResidentField> fields;
    for (const PyroDissipateField& f : settings.fields) {
        PyroResidentField r;
        r.name = f.name;
        r.type = f.type;
        r.defaultValue = f.target;
        fields.push_back(std::move(r));
    }

    return fields;
}

std::string
pyroDissipateNote(const SparseTileField& field,
                  const PyroDissipateSettings& settings)
{
    std::string note;
    std::vector<std::string> added;
    for (const PyroDissipateField& f : settings.fields) {
        if ((fieldIndex(field, f) < 0) && !existsAsOtherKind(field, f)
            && (std::find(added.begin(), added.end(), f.name) == added.end())) {
            added.push_back(f.name);
            appendNote(note, "added " + f.name + " at its target");
        }
        if ((f.amount > 0.) && !f.control.empty() && !hasScalarControl(field, settings, f.control)) {
            appendNote(note, "there is no scalar " + f.control + " field, so " + f.name + " dissipates at full strength");
        }
    }

    return note;
}

std::string
pyroApplyDissipate(SparseTileField& field,
                   double dt,
                   const PyroDissipateSettings& settings)
{
    const std::string note = pyroDissipateNote(field, settings);
    for (const PyroDissipateField& f : settings.fields) {
        if (existsAsOtherKind(field, f)) {
            throw std::invalid_argument("pyro dissipate: " + f.name + " is listed as the other kind of field it is");
        }
        if (fieldIndex(field, f) >= 0) {
            continue;
        }
        if (isScalar(f)) {
            (void)field.addScalarField(f.name, f.target[0]);
        } else {
            (void)field.addVectorField(f.name, f.target);
        }
    }
    if ((field.tileCount() == 0) || !(dt > 0.) || settings.fields.empty()) {
        return note;
    }
    struct Pass {
        DissipateTerms terms;
        float* data = nullptr;
        const float* control = nullptr;
        PyroRemap remap;
        const std::vector<float>* boundRamp = nullptr;
    };
    std::vector<Pass> passes;
    passes.reserve(settings.fields.size());
    for (const PyroDissipateField& f : settings.fields) {
        const DissipateTerms t = dissipateTerms(field, f, settings);
        if (!t.active()) {
            continue;
        }
        float* data = isScalar(f) ? field.scalarData(t.index) : field.vectorData(t.index);
        const float* control = (t.control >= 0) ? field.scalarData(t.control) : nullptr;
        passes.push_back(Pass { t, data, control, PyroRemap(f.controlRemap), &f.bound.remap.ramp });
    }
    if (passes.empty()) {
        return note;
    }
    const float dtf = static_cast<float>(dt);
    const float threshold = static_cast<float>(settings.clampThreshold);

    const std::vector<SparseTileCoord>& coords = field.topology().coords();

    field.forEachTile([&](std::int32_t slot) {
        const std::size_t begin = static_cast<std::size_t>(slot) * kSparseTileVoxels;
        const SparseTileCoord& tile = coords[static_cast<std::size_t>(slot)];
        for (std::size_t i = begin; i < begin + kSparseTileVoxels; ++i) {
            for (const Pass& p : passes) {
                const DissipateTerms& t = p.terms;
                const std::size_t stride = t.stride;
                float weight = p.control ? p.remap(p.control[i]) : 1.f;
                if (t.bound) {
                    weight *= pyroBoundWeight(t.boundTerms, *p.boundRamp, pyroVoxelIndexAlongAxis(tile, i - begin, t.boundTerms.axis));
                }
                for (std::size_t c = 0; c < stride; ++c) {
                    float& v = p.data[i * stride + c];
                    v = dissipateValue(t, v, t.target[c], weight, dtf);
                }
                if (t.clamp && (p.data[i] < threshold)) {
                    p.data[i] = 0.f;
                }
            }
        }
    });

    return note;
} // pyroApplyDissipate

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;
// Vulkan refuses zero-sized buffers.
constexpr std::uint64_t kMinBufferBytes = 16;

// The flag bits of PyroDissipateParams; pyro_dissipate.slang mirrors them.
enum DissipateFlag : std::uint32_t {
    kDissipate = 1u << 0,
    kControl = 1u << 1,
    kControlStep = 1u << 2,
    kClamp = 1u << 3,
    kSubtract = 1u << 4,
    kTolerance = 1u << 5,
    kMax = 1u << 6,
    kBound = 1u << 7,
    kBoundStep = 1u << 8,
};

// pyro_dissipate.slang's PyroDissipateParams; 4-byte members only, so no padding. Each ramp is
// packed as offset | (count << 16) into the one ramp buffer; count 0 is the linear remap.
struct PyroDissipateParams {
    std::uint32_t count = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t stride = 1;
    std::uint32_t flags = 0;
    float dt = 0.f;
    float amount = 0.f;
    float targetX = 0.f;
    float targetY = 0.f;
    float targetZ = 0.f;
    float controlLow = 0.f;
    float controlInvRange = 0.f;
    std::uint32_t controlRamp = 0;
    float clampThreshold = 0.f;
    float tolerance = 0.f;
    float maxValue = 0.f;
    std::int32_t boundAxis = 0;
    float boundOrigin = 0.f;
    float boundVoxelSize = 0.f;
    float boundLow = 0.f;
    float boundInvRange = 0.f;
    std::uint32_t boundRamp = 0;
};

static_assert(std::is_trivially_copyable<PyroDissipateParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroDissipateParams) == 84, "must match pyro_dissipate.slang");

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

} // anonymous namespace

gpu::GpuStatus
pyroApplyDissipateGpu(gpu::GpuRecordContext& ctx,
                      const SparseTileField& field,
                      SparseTileFieldGpu& device,
                      double dt,
                      const PyroDissipateSettings& settings)
{
    if ((device.tileCount() == 0) || !(dt > 0.) || settings.fields.empty()) {
        return {};
    }
    gpu::GpuBuffer* empty = nullptr;
    for (const PyroDissipateField& f : settings.fields) {
        const DissipateTerms t = dissipateTerms(field, f, settings);
        if ((t.index < 0) || !t.active()) {
            continue;
        }
        if (!empty) {
            if (gpu::GpuStatus s = ctx.scratch(kMinBufferBytes, empty); !s) {
                return s;
            }
        }
        const PyroRemap remap(f.controlRemap);
        PyroDissipateParams p;
        p.stride = t.stride;
        p.count = device.tileCount() * static_cast<std::uint32_t>(kSparseTileVoxels) * t.stride;
        p.dt = static_cast<float>(dt);
        p.amount = t.amount;
        p.targetX = t.target[0];
        p.targetY = t.target[1];
        p.targetZ = t.target[2];
        p.controlLow = remap.terms().low;
        p.controlInvRange = remap.terms().invRange;
        p.clampThreshold = static_cast<float>(settings.clampThreshold);
        p.tolerance = t.toleranceValue;
        p.maxValue = t.maxValue;
        p.boundAxis = t.boundTerms.axis;
        p.boundOrigin = t.boundTerms.origin;
        p.boundVoxelSize = t.boundTerms.voxelSize;
        p.boundLow = t.boundTerms.remap.low;
        p.boundInvRange = t.boundTerms.remap.invRange;
        std::uint32_t flags = 0;
        if (t.dissipate) {
            flags |= kDissipate;
        }
        if (t.control >= 0) {
            flags |= kControl;
        }
        if (remap.terms().step) {
            flags |= kControlStep;
        }
        if (t.clamp) {
            flags |= kClamp;
        }
        if (t.subtract) {
            flags |= kSubtract;
        }
        if (t.tolerance) {
            flags |= kTolerance;
        }
        if (t.max) {
            flags |= kMax;
        }
        if (t.bound) {
            flags |= kBound;
        }
        if (t.boundTerms.remap.step) {
            flags |= kBoundStep;
        }
        p.flags = flags;
        std::vector<float> ramps;
        const std::vector<float>& controlRamp = remap.activeRamp();
        if (t.control >= 0) {
            ramps = controlRamp;
            p.controlRamp = static_cast<std::uint32_t>(controlRamp.size()) << 16;
        }
        if (t.bound) {
            const std::vector<float>& boundRamp = f.bound.remap.ramp;
            p.boundRamp = static_cast<std::uint32_t>(ramps.size()) | (static_cast<std::uint32_t>(boundRamp.size()) << 16);
            ramps.insert(ramps.end(), boundRamp.begin(), boundRamp.end());
        }
        gpu::GpuBuffer* rampBuffer = empty;
        if (!ramps.empty()) {
            const std::uint64_t bytes = std::max<std::uint64_t>(ramps.size() * sizeof(float), kMinBufferBytes);
            if (gpu::GpuStatus s = ctx.scratch(bytes, rampBuffer); !s) {
                return s;
            }
            if (gpu::GpuStatus s = ctx.updateBuffer(*rampBuffer, 0, std::as_bytes(std::span<const float>(ramps))); !s) {
                return s;
            }
        }
        gpu::GpuBuffer& data = isScalar(f) ? device.scalarData(t.index) : device.vectorData(t.index);
        const gpu::GpuBuffer* control = (t.control >= 0) ? &device.scalarData(t.control) : empty;
        const gpu::GpuBuffer* coords = t.bound ? &device.coords() : empty;
        const std::array<std::uint32_t, 3> threads = groupGrid(p.count, &p.groupsX);
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_dissipate, { &data, control, rampBuffer, coords }, p, threads); !s) {
            return s;
        }
        ctx.computeBarrier();
    }

    return {};
} // pyroApplyDissipateGpu

#endif // NATRON_HAVE_GPU

PyroDissipateStep::PyroDissipateStep(PyroDissipateSettings settings)
    : _settings(std::move(settings))
{
    pyroValidateDissipate(_settings);
}

std::string
PyroDissipateStep::note(const SparseTileField& field) const
{
    return pyroDissipateNote(field, _settings);
}

std::vector<PyroResidentField>
PyroDissipateStep::residentFields() const
{
    return pyroDissipateWrites(_settings);
}

bool
PyroDissipateStep::gpuRuns(std::string* /*why*/) const
{
    return true;
}

void
PyroDissipateStep::applyCpu(SparseTileField& field,
                            const PyroSubstep& sub) const
{
    (void)pyroApplyDissipate(field, sub.dt, _settings);
}

#ifdef NATRON_HAVE_GPU
gpu::GpuStatus
PyroDissipateStep::recordGpu(PyroMicrosolverGpu& recorder,
                             const SparseTileField& field,
                             SparseTileFieldGpu& device,
                             const PyroSubstep& sub) const
{
    return pyroApplyDissipateGpu(recorder.context(), field, device, sub.dt, _settings);
}
#endif

NATRON_NAMESPACE_EXIT
