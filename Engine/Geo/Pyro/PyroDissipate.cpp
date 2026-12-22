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
    bool clamp = false;
    float rate = 0.f;
    std::array<float, 3> target = { 0.f, 0.f, 0.f };
};

DissipateTerms
dissipateTerms(const SparseTileField& field,
               const PyroDissipateField& f,
               const PyroDissipateSettings& settings)
{
    DissipateTerms t;
    t.index = fieldIndex(field, f);
    t.stride = isScalar(f) ? 1u : 3u;
    t.dissipate = f.rate > 0.;
    t.clamp = settings.clampBelow && f.clamp && isScalar(f);
    t.rate = static_cast<float>(f.rate);
    t.target = { f.target[0], f.target[1], f.target[2] };
    if (t.dissipate && !f.control.empty()) {
        t.control = field.scalarFieldIndex(f.control);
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
pyroValidateDissipate(const PyroDissipateSettings& settings)
{
    for (const PyroDissipateField& f : settings.fields) {
        if (f.name.empty() || (f.name == kSparseTileVelocityGridName)) {
            throw std::invalid_argument("pyro dissipate: a listed field needs a name other than the velocity's");
        }
        if (!(std::isfinite(f.rate) && (f.rate >= 0.))) {
            throw std::invalid_argument("pyro dissipate: the rate of " + f.name + " must be finite and non-negative");
        }
        if (!std::isfinite(f.target[0]) || !std::isfinite(f.target[1]) || !std::isfinite(f.target[2])) {
            throw std::invalid_argument("pyro dissipate: the target of " + f.name + " must be finite");
        }
        pyroValidateRemap(f.controlRemap, "dissipation control");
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
        if ((f.rate > 0.) && !f.control.empty() && !hasScalarControl(field, settings, f.control)) {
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
    };
    std::vector<Pass> passes;
    passes.reserve(settings.fields.size());
    for (const PyroDissipateField& f : settings.fields) {
        const DissipateTerms t = dissipateTerms(field, f, settings);
        if (!t.dissipate && !t.clamp) {
            continue;
        }
        float* data = isScalar(f) ? field.scalarData(t.index) : field.vectorData(t.index);
        const float* control = (t.control >= 0) ? field.scalarData(t.control) : nullptr;
        passes.push_back(Pass { t, data, control, PyroRemap(f.controlRemap) });
    }
    if (passes.empty()) {
        return note;
    }
    const float dtf = static_cast<float>(dt);
    const float threshold = static_cast<float>(settings.clampThreshold);

    field.forEachTile([&](std::int32_t slot) {
        const std::size_t begin = static_cast<std::size_t>(slot) * kSparseTileVoxels;
        for (std::size_t i = begin; i < begin + kSparseTileVoxels; ++i) {
            for (const Pass& p : passes) {
                const DissipateTerms& t = p.terms;
                const std::size_t stride = t.stride;
                if (t.dissipate) {
                    const float weight = p.control ? p.remap(p.control[i]) : 1.f;
                    const float keep = std::pow(1.f - std::clamp(t.rate * weight, 0.f, 1.f), dtf);
                    for (std::size_t c = 0; c < stride; ++c) {
                        const float v = p.data[i * stride + c];
                        p.data[i * stride + c] = t.target[c] + (v - t.target[c]) * keep;
                    }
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
};

// pyro_dissipate.slang's PyroDissipateParams; 4-byte members only, so no padding. The ramp is
// packed as offset | (count << 16) into the ramp buffer; count 0 is the linear remap.
struct PyroDissipateParams {
    std::uint32_t count = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t stride = 1;
    std::uint32_t flags = 0;
    float dt = 0.f;
    float rate = 0.f;
    float targetX = 0.f;
    float targetY = 0.f;
    float targetZ = 0.f;
    float controlLow = 0.f;
    float controlInvRange = 0.f;
    std::uint32_t controlRamp = 0;
    float clampThreshold = 0.f;
};

static_assert(std::is_trivially_copyable<PyroDissipateParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroDissipateParams) == 52, "must match pyro_dissipate.slang");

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
        if ((t.index < 0) || (!t.dissipate && !t.clamp)) {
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
        p.rate = t.rate;
        p.targetX = t.target[0];
        p.targetY = t.target[1];
        p.targetZ = t.target[2];
        p.controlLow = remap.terms().low;
        p.controlInvRange = remap.terms().invRange;
        p.clampThreshold = static_cast<float>(settings.clampThreshold);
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
        p.flags = flags;
        gpu::GpuBuffer* rampBuffer = empty;
        const std::vector<float>& ramp = remap.activeRamp();
        if ((t.control >= 0) && !ramp.empty()) {
            const std::uint64_t bytes = std::max<std::uint64_t>(ramp.size() * sizeof(float), kMinBufferBytes);
            if (gpu::GpuStatus s = ctx.scratch(bytes, rampBuffer); !s) {
                return s;
            }
            if (gpu::GpuStatus s = ctx.updateBuffer(*rampBuffer, 0, std::as_bytes(std::span<const float>(ramp))); !s) {
                return s;
            }
            p.controlRamp = static_cast<std::uint32_t>(ramp.size()) << 16;
        }
        gpu::GpuBuffer& data = isScalar(f) ? device.scalarData(t.index) : device.vectorData(t.index);
        const gpu::GpuBuffer* control = (t.control >= 0) ? &device.scalarData(t.control) : empty;
        const std::array<std::uint32_t, 3> threads = groupGrid(p.count, &p.groupsX);
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_dissipate, { &data, control, rampBuffer }, p, threads); !s) {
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
