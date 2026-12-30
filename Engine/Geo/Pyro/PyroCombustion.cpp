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

#include "PyroCombustion.h"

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

#ifdef NATRON_HAVE_GPU
#include <span>
#include <type_traits>

#include "Engine/Gpu/GpuRecord.h"
#include "Engine/Gpu/GpuRuntime.h"
#endif

NATRON_NAMESPACE_ENTER

void
pyroValidateCombustionSettings(const PyroCombustionSettings& settings)
{
    if (settings.createFlame && !(std::isfinite(settings.flameLifespan) && (settings.flameLifespan > 0.))) {
        throw std::invalid_argument("pyro combustion: the flame lifespan must be positive");
    }
    if (!std::isfinite(settings.expansionRate)) {
        throw std::invalid_argument("pyro combustion: the expansion rate must be finite");
    }
    pyroValidateRemap(settings.expansionFlame, "expansion flame");
    pyroValidateRemap(settings.expansionControl.remap, "expansion control");
}

double
pyroFlameBurn(double dt,
              const PyroCombustionSettings& settings)
{
    if (!settings.createFlame) {
        return 0.;
    }

    return dt / settings.flameLifespan;
}

namespace {

// Shared by the CPU loop and pyro_combustion so both evaluate the same float expressions.
struct CombustionTerms {
    int density = -1;
    int temperature = -1;
    int flame = -1;
    int divergence = -1;
    // The scalar control field of each output, -1 when the output runs at full strength.
    int densityControl = -1;
    int temperatureControl = -1;
    int expansionControl = -1;
    bool emitDensity = false;
    bool emitTemperature = false;
    bool burn = false;
    bool expand = false;
    float dt = 0.f;
    float densityScale = 0.f;
    float temperatureScale = 0.f;
    float temperaturePull = 0.f;
    float burnAmount = 0.f;
    float expansionRate = 0.f;
};

CombustionTerms
combustionTerms(const SparseTileField& field,
                double dt,
                const PyroCombustionPassSettings& s)
{
    CombustionTerms t;
    t.density = field.scalarFieldIndex(kPyroDensityField);
    t.temperature = field.scalarFieldIndex(kPyroTemperatureField);
    t.flame = field.scalarFieldIndex(kPyroFlameField);
    t.divergence = field.scalarFieldIndex(kPyroDivergenceField);
    const bool step = dt > 0.;
    t.dt = static_cast<float>(dt);
    t.emitDensity = step && s.emitDensity && (t.density >= 0) && (t.flame >= 0);
    t.densityScale = static_cast<float>(s.densityScale);
    t.emitTemperature = step && s.emitTemperature && (t.temperature >= 0) && (t.flame >= 0);
    t.temperatureScale = static_cast<float>(s.temperatureScale);
    t.temperaturePull = static_cast<float>(1. - std::exp(-s.temperatureStrength * dt));
    t.burn = step && s.flame.createFlame && (t.flame >= 0);
    t.burnAmount = static_cast<float>(pyroFlameBurn(dt, s.flame));
    t.expand = s.flame.addExpansion && (t.divergence >= 0);
    t.expansionRate = static_cast<float>(s.flame.expansionRate);
    const auto control = [&field](bool runs, const PyroControlSettings& c) {
        return (runs && c.use && !c.field.empty()) ? field.scalarFieldIndex(c.field) : -1;
    };
    t.densityControl = control(t.emitDensity, s.densityControl);
    t.temperatureControl = control(t.emitTemperature, s.temperatureControl);
    t.expansionControl = control(t.expand && (t.flame >= 0), s.flame.expansionControl);

    return t;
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

} // anonymous namespace

void
pyroValidateCombustionPass(const PyroCombustionPassSettings& settings)
{
    pyroValidateCombustionSettings(settings.flame);
    if (!std::isfinite(settings.densityScale) || !std::isfinite(settings.temperatureScale)) {
        throw std::invalid_argument("pyro combustion: the emission scales must be finite");
    }
    if (!(std::isfinite(settings.temperatureStrength) && (settings.temperatureStrength >= 0.))) {
        throw std::invalid_argument("pyro combustion: the temperature strength must be finite and non-negative");
    }
    pyroValidateRemap(settings.densityFlame, "density flame");
    pyroValidateRemap(settings.temperatureFlame, "temperature flame");
    pyroValidateRemap(settings.densityControl.remap, "density control");
    pyroValidateRemap(settings.temperatureControl.remap, "temperature control");
}

std::vector<PyroResidentField>
pyroCombustionWrites(const PyroCombustionPassSettings& settings)
{
    std::vector<PyroResidentField> fields;
    const auto scalar = [&fields](bool wanted, const char* name) {
        if (wanted) {
            PyroResidentField f;
            f.name = name;
            fields.push_back(std::move(f));
        }
    };
    scalar(settings.emitDensity, kPyroDensityField);
    scalar(settings.emitTemperature, kPyroTemperatureField);
    scalar(settings.flame.createFlame, kPyroFlameField);
    scalar(settings.flame.addExpansion, kPyroDivergenceField);

    return fields;
}

std::string
pyroCombustionNote(const SparseTileField& field,
                   const PyroCombustionPassSettings& settings,
                   bool emits)
{
    std::string note;
    for (const PyroResidentField& f : pyroCombustionWrites(settings)) {
        if (field.scalarFieldIndex(f.name) < 0) {
            appendNote(note, "added " + f.name + " at 0");
        }
    }
    const bool readsFlame = settings.emitDensity || settings.emitTemperature || settings.flame.addExpansion;
    const bool hasFlame = settings.flame.createFlame || (field.scalarFieldIndex(kPyroFlameField) >= 0);
    if (readsFlame && !hasFlame) {
        appendNote(note, std::string("there is no ") + kPyroFlameField + " field, so nothing is emitted and the expansion is 0");
    }
    const std::vector<PyroResidentField> writes = pyroCombustionWrites(settings);
    // A control naming a field the pass adds reads it at 0, as the pass adds it before the loop.
    const auto hasControl = [&field, &writes](const std::string& name) {
        if (field.scalarFieldIndex(name) >= 0) {
            return true;
        }
        const bool added = std::any_of(writes.begin(), writes.end(), [&name](const PyroResidentField& f) { return f.name == name; });

        return !name.empty() && added && (field.vectorFieldIndex(name) < 0);
    };
    const auto controlNote = [&](bool runs, const PyroControlSettings& c, const char* output) {
        if (runs && hasFlame && c.use && !hasControl(c.field)) {
            const std::string missing = c.field.empty() ? std::string("there is no control field") : "there is no scalar " + c.field + " field";
            appendNote(note, missing + ", so the " + output + " is not scaled");
        }
    };
    controlNote(emits && settings.emitDensity, settings.densityControl, "density emission");
    controlNote(emits && settings.emitTemperature, settings.temperatureControl, "temperature emission");
    controlNote(settings.flame.addExpansion, settings.flame.expansionControl, "expansion");

    return note;
}

std::string
pyroApplyCombustion(SparseTileField& field,
                    double dt,
                    const PyroCombustionPassSettings& settings)
{
    const std::string note = pyroCombustionNote(field, settings, dt > 0.);
    for (const PyroResidentField& f : pyroCombustionWrites(settings)) {
        if (field.scalarFieldIndex(f.name) < 0) {
            (void)field.addScalarField(f.name, f.defaultValue[0]);
        }
    }
    if (field.tileCount() == 0) {
        return note;
    }
    const CombustionTerms t = combustionTerms(field, dt, settings);
    if (!(t.emitDensity || t.emitTemperature || t.burn || t.expand)) {
        return note;
    }
    float* density = (t.density >= 0) ? field.scalarData(t.density) : nullptr;
    float* temperature = (t.temperature >= 0) ? field.scalarData(t.temperature) : nullptr;
    float* flame = (t.flame >= 0) ? field.scalarData(t.flame) : nullptr;
    float* divergence = (t.divergence >= 0) ? field.scalarData(t.divergence) : nullptr;
    const float* densityControl = (t.densityControl >= 0) ? field.scalarData(t.densityControl) : nullptr;
    const float* temperatureControl = (t.temperatureControl >= 0) ? field.scalarData(t.temperatureControl) : nullptr;
    const float* expansionControl = (t.expansionControl >= 0) ? field.scalarData(t.expansionControl) : nullptr;
    const PyroRemap densityControlRemap(settings.densityControl.remap);
    const PyroRemap temperatureControlRemap(settings.temperatureControl.remap);
    const PyroRemap expansionControlRemap(settings.flame.expansionControl.remap);
    const PyroRemap densityFlame(settings.densityFlame);
    const PyroRemap temperatureFlame(settings.temperatureFlame);
    const PyroRemap expansionFlame(settings.flame.expansionFlame);
    const bool densityAdd = settings.densityOperation == PyroDensityEmission::eAdd;
    const bool temperatureAdd = settings.temperatureOperation == PyroTemperatureEmission::eAdd;

    field.forEachTile([&](std::int32_t slot) {
        const std::size_t begin = static_cast<std::size_t>(slot) * kSparseTileVoxels;
        for (std::size_t i = begin; i < begin + kSparseTileVoxels; ++i) {
            // A control may be a field this loop writes, so all three are read before any write.
            const float densityWeight = densityControl ? densityControlRemap(densityControl[i]) : 1.f;
            const float temperatureWeight = temperatureControl ? temperatureControlRemap(temperatureControl[i]) : 1.f;
            const float expansionWeight = expansionControl ? expansionControlRemap(expansionControl[i]) : 1.f;
            if (t.expand) {
                divergence[i] = flame ? t.expansionRate * expansionFlame(flame[i]) * expansionWeight : 0.f;
            }
            if (t.emitDensity) {
                const float e = densityFlame(flame[i]) * t.densityScale * densityWeight;
                density[i] = densityAdd ? density[i] + e * t.dt : std::max(density[i], e);
            }
            if (t.emitTemperature) {
                const float e = temperatureFlame(flame[i]) * t.temperatureScale * temperatureWeight;
                if (temperatureAdd) {
                    temperature[i] = temperature[i] + e * t.dt;
                } else if (e > temperature[i]) {
                    temperature[i] = temperature[i] + (e - temperature[i]) * t.temperaturePull;
                }
            }
            if (t.burn) {
                flame[i] = std::max(0.f, flame[i] - t.burnAmount);
            }
        }
    });

    return note;
} // pyroApplyCombustion

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;
// Vulkan refuses zero-sized buffers.
constexpr std::uint64_t kMinBufferBytes = 16;

// The flag bits of PyroCombustionParams; pyro_combustion.slang mirrors them.
enum CombustionFlag : std::uint32_t {
    kEmitDensity = 1u << 0,
    kDensityAdd = 1u << 1,
    kEmitTemperature = 1u << 2,
    kTemperatureAdd = 1u << 3,
    kBurn = 1u << 4,
    kExpand = 1u << 5,
    kHasFlame = 1u << 6,
    kDensityFlameStep = 1u << 7,
    kTemperatureFlameStep = 1u << 8,
    kExpansionFlameStep = 1u << 9,
    kDensityControl = 1u << 10,
    kTemperatureControl = 1u << 11,
    kExpansionControl = 1u << 12,
    kDensityControlStep = 1u << 13,
    kTemperatureControlStep = 1u << 14,
    kExpansionControlStep = 1u << 15,
};

// pyro_combustion.slang's PyroCombustionParams; 4-byte members only, so no padding. A ramp is
// packed as offset | (count << 16) into the ramp buffer; count 0 is the linear remap.
struct PyroCombustionParams {
    std::uint32_t tiles = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t flags = 0;
    float dt = 0.f;
    float densityFlameLow = 0.f;
    float densityFlameInvRange = 0.f;
    std::uint32_t densityFlameRamp = 0;
    float densityScale = 0.f;
    float temperatureFlameLow = 0.f;
    float temperatureFlameInvRange = 0.f;
    std::uint32_t temperatureFlameRamp = 0;
    float temperatureScale = 0.f;
    float temperaturePull = 0.f;
    float burn = 0.f;
    float expansionFlameLow = 0.f;
    float expansionFlameInvRange = 0.f;
    std::uint32_t expansionFlameRamp = 0;
    float expansionRate = 0.f;
    float densityControlLow = 0.f;
    float densityControlInvRange = 0.f;
    std::uint32_t densityControlRamp = 0;
    float temperatureControlLow = 0.f;
    float temperatureControlInvRange = 0.f;
    std::uint32_t temperatureControlRamp = 0;
    float expansionControlLow = 0.f;
    float expansionControlInvRange = 0.f;
    std::uint32_t expansionControlRamp = 0;
};

static_assert(std::is_trivially_copyable<PyroCombustionParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroCombustionParams) == 108, "must match pyro_combustion.slang");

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

std::uint32_t
packRamp(const PyroRemap& remap,
         std::vector<float>& data)
{
    const std::vector<float>& ramp = remap.activeRamp();
    if (ramp.empty()) {
        return 0u;
    }
    const std::uint32_t offset = static_cast<std::uint32_t>(data.size());
    data.insert(data.end(), ramp.begin(), ramp.end());

    return offset | (static_cast<std::uint32_t>(ramp.size()) << 16);
}

} // anonymous namespace

gpu::GpuStatus
pyroApplyCombustionGpu(gpu::GpuRecordContext& ctx,
                       const SparseTileField& field,
                       SparseTileFieldGpu& device,
                       double dt,
                       const PyroCombustionPassSettings& settings)
{
    if (device.tileCount() == 0) {
        return {};
    }
    const CombustionTerms t = combustionTerms(field, dt, settings);
    if (!(t.emitDensity || t.emitTemperature || t.burn || t.expand)) {
        return {};
    }
    const PyroRemap densityFlame(settings.densityFlame);
    const PyroRemap temperatureFlame(settings.temperatureFlame);
    const PyroRemap expansionFlame(settings.flame.expansionFlame);
    const PyroRemap densityControl(settings.densityControl.remap);
    const PyroRemap temperatureControl(settings.temperatureControl.remap);
    const PyroRemap expansionControl(settings.flame.expansionControl.remap);

    PyroCombustionParams p;
    p.tiles = device.tileCount();
    p.dt = t.dt;
    std::uint32_t flags = 0;
    const auto flag = [&flags](bool on, std::uint32_t bit) {
        if (on) {
            flags |= bit;
        }
    };
    flag(t.emitDensity, kEmitDensity);
    flag(settings.densityOperation == PyroDensityEmission::eAdd, kDensityAdd);
    flag(t.emitTemperature, kEmitTemperature);
    flag(settings.temperatureOperation == PyroTemperatureEmission::eAdd, kTemperatureAdd);
    flag(t.burn, kBurn);
    flag(t.expand, kExpand);
    flag(t.flame >= 0, kHasFlame);
    flag(densityFlame.terms().step, kDensityFlameStep);
    flag(temperatureFlame.terms().step, kTemperatureFlameStep);
    flag(expansionFlame.terms().step, kExpansionFlameStep);
    flag(t.densityControl >= 0, kDensityControl);
    flag(t.temperatureControl >= 0, kTemperatureControl);
    flag(t.expansionControl >= 0, kExpansionControl);
    flag(densityControl.terms().step, kDensityControlStep);
    flag(temperatureControl.terms().step, kTemperatureControlStep);
    flag(expansionControl.terms().step, kExpansionControlStep);
    p.flags = flags;
    std::vector<float> ramps;
    p.densityFlameLow = densityFlame.terms().low;
    p.densityFlameInvRange = densityFlame.terms().invRange;
    p.densityFlameRamp = packRamp(densityFlame, ramps);
    p.densityScale = t.densityScale;
    p.temperatureFlameLow = temperatureFlame.terms().low;
    p.temperatureFlameInvRange = temperatureFlame.terms().invRange;
    p.temperatureFlameRamp = packRamp(temperatureFlame, ramps);
    p.temperatureScale = t.temperatureScale;
    p.temperaturePull = t.temperaturePull;
    p.burn = t.burnAmount;
    p.expansionFlameLow = expansionFlame.terms().low;
    p.expansionFlameInvRange = expansionFlame.terms().invRange;
    p.expansionFlameRamp = packRamp(expansionFlame, ramps);
    p.expansionRate = t.expansionRate;
    const auto setControl = [&ramps](int index, const PyroRemap& remap, float& low, float& invRange, std::uint32_t& ramp) {
        if (index >= 0) {
            low = remap.terms().low;
            invRange = remap.terms().invRange;
            ramp = packRamp(remap, ramps);
        }
    };
    setControl(t.densityControl, densityControl, p.densityControlLow, p.densityControlInvRange, p.densityControlRamp);
    setControl(t.temperatureControl, temperatureControl, p.temperatureControlLow, p.temperatureControlInvRange, p.temperatureControlRamp);
    setControl(t.expansionControl, expansionControl, p.expansionControlLow, p.expansionControlInvRange, p.expansionControlRamp);

    gpu::GpuBuffer* empty = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(kMinBufferBytes, empty); !s) {
        return s;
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
    const auto scalar = [&](int index) -> const gpu::GpuBuffer* {
        return (index >= 0) ? &device.scalarData(index) : empty;
    };
    const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.tiles) * kSparseTileVoxels, &p.groupsX);
    if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_combustion,
                                        { scalar(t.density), scalar(t.temperature), scalar(t.flame), scalar(t.divergence), rampBuffer,
                                          scalar(t.densityControl), scalar(t.temperatureControl), scalar(t.expansionControl) },
                                        p, threads);
        !s) {
        return s;
    }
    ctx.computeBarrier();

    return {};
} // pyroApplyCombustionGpu

#endif // NATRON_HAVE_GPU

PyroCombustionStep::PyroCombustionStep(PyroCombustionPassSettings settings)
    : _settings(std::move(settings))
{
    pyroValidateCombustionPass(_settings);
}

std::string
PyroCombustionStep::note(const SparseTileField& field) const
{
    return pyroCombustionNote(field, _settings, true);
}

std::vector<PyroResidentField>
PyroCombustionStep::residentFields() const
{
    return pyroCombustionWrites(_settings);
}

bool
PyroCombustionStep::gpuRuns(std::string* /*why*/) const
{
    return true;
}

void
PyroCombustionStep::applyCpu(SparseTileField& field,
                             const PyroSubstep& sub) const
{
    (void)pyroApplyCombustion(field, sub.dt, _settings);
}

#ifdef NATRON_HAVE_GPU
gpu::GpuStatus
PyroCombustionStep::recordGpu(PyroMicrosolverGpu& recorder,
                              const SparseTileField& field,
                              SparseTileFieldGpu& device,
                              const PyroSubstep& sub) const
{
    return pyroApplyCombustionGpu(recorder.context(), field, device, sub.dt, _settings);
}
#endif

NATRON_NAMESPACE_EXIT
