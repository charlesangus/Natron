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

#include "PyroForces.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "Engine/Geo/Pyro/PyroStep.h"

#ifdef NATRON_HAVE_GPU
#include <span>
#include <type_traits>

#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

const char* const kTemperatureField = "temperature";

// The per-face constants of buoyancy and gravity that the CPU passes and pyro_forces.slang share.
struct BuoyancyTerms {
    std::array<double, 3> gravityDirection = { 0., 0., 0. };
    double buoyancy = 0.;
    bool useDensity = false;
    double gravity = 0.;
    double densityLow = 0.;
    double densityInvRange = 0.;
    bool densityStep = false;
};

struct WindTerms {
    bool useWind = false;
    SparseTileVec3f wind = { 0.f, 0.f, 0.f };
    double windWeight = 0.;
};

BuoyancyTerms
buoyancyTerms(const PyroBuoyancySettings& s)
{
    BuoyancyTerms t;
    const std::array<double, 3>& d = s.gravityDirection;
    const double l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (l > 0.) {
        t.gravityDirection = { d[0] / l, d[1] / l, d[2] / l };
    }
    if (s.ambientTemperature > 0.) {
        t.buoyancy = s.buoyancyScale * s.gravityAcceleration * (s.referenceTemperature - s.ambientTemperature) / s.ambientTemperature;
    }
    t.useDensity = s.densityInfluencesGravity && (s.gravityScale * s.gravityAcceleration != 0.);
    t.gravity = s.gravityScale * s.gravityAcceleration;
    t.densityLow = s.densityRange[0];
    const double span = s.densityRange[1] - s.densityRange[0];
    t.densityStep = !(span > 0.);
    t.densityInvRange = t.densityStep ? 0. : 1. / span;

    return t;
}

WindTerms
windTerms(const PyroWindSettings& s,
          double dt)
{
    WindTerms t;
    t.wind = pyroWindVelocity(s);
    t.useWind = (t.wind[0] != 0.f) || (t.wind[1] != 0.f) || (t.wind[2] != 0.f);
    t.windWeight = 1. - std::exp(-std::max(dt, 0.));

    return t;
}

double
rampAt(const std::vector<float>& ramp,
       double t)
{
    const std::size_t n = ramp.size();
    if (n == 0) {
        return 1.;
    }
    if (n == 1) {
        return ramp[0];
    }
    const double x = std::clamp(t, 0., 1.) * static_cast<double>(n - 1);
    const std::size_t i0 = std::min(static_cast<std::size_t>(std::floor(x)), n - 2);
    const double f = x - static_cast<double>(i0);

    return ramp[i0] * (1. - f) + ramp[i0 + 1] * f;
}

double
remapDensity(const BuoyancyTerms& t,
             double d)
{
    if (t.densityStep) {
        return (d >= t.densityLow) ? 1. : 0.;
    }

    return std::clamp((d - t.densityLow) * t.densityInvRange, 0., 1.);
}

// The gravity increment of a face, held so that the velocity along gravity does not pass the
// terminal velocity.
double
terminalClamp(double increment,
              double velocity,
              double gravityComponent,
              double terminal)
{
    if (!(terminal > 0.) || (gravityComponent == 0.)) {
        return increment;
    }
    const double limit = terminal * gravityComponent;
    if ((gravityComponent > 0.) && (increment > 0.)) {
        return (velocity >= limit) ? 0. : std::min(increment, limit - velocity);
    }
    if ((gravityComponent < 0.) && (increment < 0.)) {
        return (velocity <= limit) ? 0. : std::max(increment, limit - velocity);
    }

    return increment;
}

// The buoyancy and gravity increment of a face at scalar index position p whose velocity is v;
// temperature and density are field indices, -1 to leave their term out.
double
buoyancyDelta(const SparseTileField& field,
              const BuoyancyTerms& t,
              const PyroBuoyancySettings& settings,
              int temperature,
              int density,
              const SparseTileVec3d& p,
              double v,
              double g,
              double dt)
{
    double delta = 0.;
    if (temperature >= 0) {
        delta -= t.buoyancy * field.sampleScalarIndex(temperature, p) * g * dt;
    }
    if (density >= 0) {
        const double d = field.sampleScalarIndex(density, p);
        const double inc = t.gravity * rampAt(settings.densityRamp, remapDensity(t, d)) * g * dt;
        delta += terminalClamp(inc, v, g, settings.terminalVelocity);
    }

    return delta;
}

// Scalar index position of the @p axis face of velocity voxel (i, j, k), as pyro_forces.slang computes it.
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

// A force volume of a side input: its vector field, or else its three scalar components.
struct ForceVolume {
    int vector = -1;
    std::array<int, 3> scalars = { -1, -1, -1 };
};

std::vector<ForceVolume>
resolveForceVolumes(const SparseTileField& volumes,
                    const std::vector<std::string>& names,
                    std::vector<std::string>* missing)
{
    std::vector<ForceVolume> out;
    if (names.empty()) {
        for (int f = 0; f < volumes.vectorFieldCount(); ++f) {
            ForceVolume v;
            v.vector = f;
            out.push_back(v);
        }

        return out;
    }
    for (const std::string& name : names) {
        ForceVolume v;
        v.vector = volumes.vectorFieldIndex(name);
        if (v.vector < 0) {
            v.scalars = { volumes.scalarFieldIndex(name + ".x"), volumes.scalarFieldIndex(name + ".y"), volumes.scalarFieldIndex(name + ".z") };
            if ((v.scalars[0] < 0) || (v.scalars[1] < 0) || (v.scalars[2] < 0)) {
                if (missing) {
                    missing->push_back(name);
                }
                continue;
            }
        }
        out.push_back(v);
    }

    return out;
}

double
forceComponentAt(const SparseTileField& volumes,
                 const ForceVolume& volume,
                 int axis,
                 const SparseTileVec3d& world)
{
    if (volume.vector >= 0) {
        return volumes.sampleVector(volume.vector, world)[static_cast<std::size_t>(axis)];
    }

    return volumes.sampleScalar(volume.scalars[static_cast<std::size_t>(axis)], world);
}

std::string
joinNames(const std::vector<std::string>& names)
{
    std::string out;
    for (const std::string& name : names) {
        if (!out.empty()) {
            out += ", ";
        }
        out += name;
    }

    return out;
}

template <typename Body>
void
forEachFace(SparseTileField& field,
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

bool
prepareList(const SparseTileField& like,
            const std::string& names,
            const std::vector<PyroSourceVolume>& volumes,
            std::vector<PyroPreparedSource>* out,
            std::vector<std::string>* missing,
            std::string* error)
{
    for (const std::string& name : pyroSplitNames(names)) {
        PyroSourceEntry entry;
        entry.operation = PyroSourceOperation::eAdd;
        entry.rank = PyroSourceRank::eVector;
        entry.sourceVolume = name;
        entry.targetField = kSparseTileVelocityGridName;
        PyroPreparedSource prepared;
        if (!pyroPrepareSource(like, entry, volumes, &prepared, missing, error)) {
            return false;
        }
        if (prepared.ready && (prepared.values.tileCount() > 0)) {
            out->push_back(std::move(prepared));
        }
    }

    return true;
}

} // anonymous namespace

SparseTileVec3f
pyroWindVelocity(const PyroWindSettings& settings)
{
    const std::array<double, 3>& d = settings.windDirection;
    const double l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(l > 0.) || (settings.windSpeed == 0.)) {
        return { 0.f, 0.f, 0.f };
    }
    const double k = settings.windSpeed / l;

    return { static_cast<float>(d[0] * k), static_cast<float>(d[1] * k), static_cast<float>(d[2] * k) };
}

bool
pyroForcesActive(const PyroForceSettings& settings)
{
    const BuoyancyTerms b = buoyancyTerms(settings);

    return (b.buoyancy != 0.) || b.useDensity || windTerms(settings, 0.).useWind;
}

void
pyroApplyForces(SparseTileField& field,
                double dt,
                const PyroForceSettings& settings)
{
    const BuoyancyTerms t = buoyancyTerms(settings);
    const WindTerms w = windTerms(settings, dt);
    field.setVelocityBackground(w.wind);
    const int temperature = (t.buoyancy != 0.) ? field.scalarFieldIndex(kTemperatureField) : -1;
    const int density = t.useDensity ? field.scalarFieldIndex(settings.densityField) : -1;
    if ((temperature < 0) && (density < 0) && !w.useWind) {
        return;
    }
    const double scale = field.velocityVoxelScale();
    for (int a = 0; a < 3; ++a) {
        const double g = t.gravityDirection[static_cast<std::size_t>(a)];
        const double wind = w.wind[static_cast<std::size_t>(a)];
        float* data = field.velocityData(a);
        forEachFace(field, [&](int i, int j, int k, std::size_t at) {
            const SparseTileVec3d p = faceIndex(a, i, j, k, scale);
            double v = data[at];
            v += buoyancyDelta(field, t, settings, temperature, density, p, v, g, dt);
            if (w.useWind) {
                v += (wind - v) * w.windWeight;
            }
            data[at] = static_cast<float>(v);
        });
    }
} // pyroApplyForces

void
pyroApplyBuoyancy(SparseTileField& field,
                  double dt,
                  const PyroBuoyancySettings& settings)
{
    const BuoyancyTerms t = buoyancyTerms(settings);
    const int temperature = (t.buoyancy != 0.) ? field.scalarFieldIndex(kTemperatureField) : -1;
    const int density = t.useDensity ? field.scalarFieldIndex(settings.densityField) : -1;
    if ((temperature < 0) && (density < 0)) {
        return;
    }
    const double scale = field.velocityVoxelScale();
    for (int a = 0; a < 3; ++a) {
        const double g = t.gravityDirection[static_cast<std::size_t>(a)];
        float* data = field.velocityData(a);
        forEachFace(field, [&](int i, int j, int k, std::size_t at) {
            const SparseTileVec3d p = faceIndex(a, i, j, k, scale);
            double v = data[at];
            v += buoyancyDelta(field, t, settings, temperature, density, p, v, g, dt);
            data[at] = static_cast<float>(v);
        });
    }
}

void
pyroApplyWind(SparseTileField& field,
              double dt,
              const PyroWindSettings& settings)
{
    const WindTerms w = windTerms(settings, dt);
    field.setVelocityBackground(w.wind);
    if (!w.useWind) {
        return;
    }
    for (int a = 0; a < 3; ++a) {
        const double wind = w.wind[static_cast<std::size_t>(a)];
        float* data = field.velocityData(a);
        forEachFace(field, [&](int /*i*/, int /*j*/, int /*k*/, std::size_t at) {
            double v = data[at];
            v += (wind - v) * w.windWeight;
            data[at] = static_cast<float>(v);
        });
    }
}

void
pyroApplyFieldForce(SparseTileField& field,
                    double dt,
                    const PyroFieldForceSettings& settings,
                    const SparseTileField& volumes)
{
    const std::vector<ForceVolume> list = resolveForceVolumes(volumes, settings.volumes, nullptr);
    if (list.empty() || (settings.scale == 0.)) {
        return;
    }
    const bool scaled = settings.mode == PyroFieldForceMode::eScaled;
    const int density = scaled ? field.scalarFieldIndex(settings.densityField) : -1;
    if (scaled && (density < 0)) {
        return;
    }
    for (int a = 0; a < 3; ++a) {
        float* data = field.velocityData(a);
        forEachFace(field, [&](int i, int j, int k, std::size_t at) {
            const SparseTileVec3d world = field.velocityFaceToWorld(a, i, j, k);
            double sum = 0.;
            for (const ForceVolume& f : list) {
                sum += forceComponentAt(volumes, f, a, world);
            }
            double acceleration = settings.scale * sum;
            if ((density >= 0) && (acceleration != 0.)) {
                acceleration *= field.sampleScalar(density, world);
            }
            if (acceleration != 0.) {
                data[at] = static_cast<float>(data[at] + acceleration * dt);
            }
        });
    }
} // pyroApplyFieldForce

PyroBuoyancyStep::PyroBuoyancyStep(PyroBuoyancySettings settings)
    : _settings(std::move(settings))
{
}

std::string
PyroBuoyancyStep::note(const SparseTileField& field) const
{
    const BuoyancyTerms t = buoyancyTerms(_settings);
    std::string out;
    if ((t.buoyancy != 0.) && (field.scalarFieldIndex(kTemperatureField) < 0)) {
        out = std::string("There is no ") + kTemperatureField + " field: it is added at 0, so nothing rises until it is sourced.";
    }
    if (t.useDensity && (field.scalarFieldIndex(_settings.densityField) < 0)) {
        if (!out.empty()) {
            out += ' ';
        }
        out += "There is no " + _settings.densityField + " field, so the density does not pull anything down.";
    }

    return out;
}

std::vector<PyroResidentField>
PyroBuoyancyStep::residentFields() const
{
    if (buoyancyTerms(_settings).buoyancy == 0.) {
        return std::vector<PyroResidentField>();
    }
    PyroResidentField temperature;
    temperature.name = kTemperatureField;

    return { temperature };
}

bool
PyroBuoyancyStep::writesVelocity() const
{
    return true;
}

bool
PyroBuoyancyStep::gpuRuns(std::string* why) const
{
#ifdef NATRON_HAVE_GPU
    (void)why;

    return true;
#else
    return PyroMicrosolverStep::gpuRuns(why);
#endif
}

void
PyroBuoyancyStep::applyCpu(SparseTileField& field,
                           const PyroSubstep& sub) const
{
    pyroApplyBuoyancy(field, sub.dt, _settings);
}

PyroWindStep::PyroWindStep(PyroWindSettings settings)
    : _settings(std::move(settings))
{
}

SparseTileVec3f
PyroWindStep::velocityBackground() const
{
    return pyroWindVelocity(_settings);
}

bool
PyroWindStep::writesVelocity() const
{
    return true;
}

bool
PyroWindStep::gpuRuns(std::string* why) const
{
#ifdef NATRON_HAVE_GPU
    (void)why;

    return true;
#else
    return PyroMicrosolverStep::gpuRuns(why);
#endif
}

void
PyroWindStep::applyCpu(SparseTileField& field,
                       const PyroSubstep& sub) const
{
    pyroApplyWind(field, sub.dt, _settings);
}

PyroFieldForceStep::PyroFieldForceStep(PyroFieldForceSettings settings,
                                       PyroSideInputTilesConstPtr volumes)
    : _settings(std::move(settings))
    , _volumes(std::move(volumes))
{
}

std::string
PyroFieldForceStep::note(const SparseTileField& field) const
{
    if (!_volumes) {
        return "No force volumes are connected, so the step does nothing.";
    }
    std::vector<std::string> missing;
    const std::vector<ForceVolume> list = resolveForceVolumes(_volumes->field(), _settings.volumes, &missing);
    std::string out;
    if (!missing.empty()) {
        out = "Not among the force volumes: " + joinNames(missing) + ".";
    } else if (list.empty()) {
        out = "The force volumes hold no vector volume, so the step does nothing.";
    }
    if (!list.empty() && (_settings.mode == PyroFieldForceMode::eScaled) && (field.scalarFieldIndex(_settings.densityField) < 0)) {
        if (!out.empty()) {
            out += ' ';
        }
        out += "There is no " + _settings.densityField + " field to scale the forces by, so they do nothing.";
    }

    return out;
}

bool
PyroFieldForceStep::writesVelocity() const
{
    return true;
}

bool
PyroFieldForceStep::gpuRuns(std::string* why) const
{
#ifdef NATRON_HAVE_GPU
    (void)why;

    return true;
#else
    return PyroMicrosolverStep::gpuRuns(why);
#endif
}

void
PyroFieldForceStep::applyCpu(SparseTileField& field,
                             const PyroSubstep& sub) const
{
    if (_volumes) {
        pyroApplyFieldForce(field, sub.dt, _settings, _volumes->field());
    }
}

bool
pyroPrepareForceVolumes(const SparseTileField& like,
                        const std::string& scaled,
                        const std::string& absolute,
                        const std::vector<PyroSourceVolume>& volumes,
                        PyroForceVolumes* prepared,
                        std::vector<std::string>* missing,
                        std::string* error)
{
    prepared->scaled.clear();
    prepared->absolute.clear();

    return prepareList(like, scaled, volumes, &prepared->scaled, missing, error) && prepareList(like, absolute, volumes, &prepared->absolute, missing, error);
}

void
pyroApplyForceVolumes(SparseTileField& field,
                      double dt,
                      const PyroForceVolumes& forces,
                      const std::string& densityField)
{
    if (forces.scaled.empty() && forces.absolute.empty()) {
        return;
    }
    const int density = forces.scaled.empty() ? -1 : field.scalarFieldIndex(densityField);
    for (int a = 0; a < 3; ++a) {
        float* data = field.velocityData(a);
        forEachFace(field, [&](int i, int j, int k, std::size_t at) {
            const SparseTileVec3d world = field.velocityFaceToWorld(a, i, j, k);
            double acceleration = 0.;
            for (const PyroPreparedSource& f : forces.absolute) {
                acceleration += f.values.sampleScalar(a, world);
            }
            if (density >= 0) {
                double scaled = 0.;
                for (const PyroPreparedSource& f : forces.scaled) {
                    scaled += f.values.sampleScalar(a, world);
                }
                if (scaled != 0.) {
                    acceleration += scaled * field.sampleScalar(density, world);
                }
            }
            if (acceleration != 0.) {
                data[at] = static_cast<float>(data[at] + acceleration * dt);
            }
        });
    }
}

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;
// Vulkan refuses zero-sized buffers.
constexpr std::uint64_t kMinBufferBytes = 16;

// pyro_forces.slang's PyroForcesParams; scalars only, so the mirror needs no padding.
struct PyroForcesParams {
    std::uint32_t scalarTiles = 0;
    std::uint32_t velocityTiles = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t axis = 0;
    std::uint32_t useTemperature = 0;
    std::uint32_t useDensity = 0;
    std::uint32_t densityStep = 0;
    std::uint32_t rampCount = 0;
    std::uint32_t useWind = 0;
    float dt = 0.f;
    float latticeScale = 1.f;
    float buoyancy = 0.f;
    float gravityComponent = 0.f;
    float gravity = 0.f;
    float densityLow = 0.f;
    float densityInvRange = 0.f;
    float terminalVelocity = 0.f;
    float windComponent = 0.f;
    float windWeight = 0.f;
    float temperatureBackground = 0.f;
    float densityBackground = 0.f;
    std::uint32_t volumeTiles = 0;
    std::uint32_t volumeStride = 1;
    std::uint32_t volumeComponent = 0;
    float volumeBackground = 0.f;
    float volumeScale = 0.f;
    float volumeIndexScale = 1.f;
    float volumeOffsetX = 0.f;
    float volumeOffsetY = 0.f;
    float volumeOffsetZ = 0.f;
};

static_assert(std::is_trivially_copyable<PyroForcesParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroForcesParams) == 120, "must match pyro_forces.slang");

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

// Records pyro_forces_apply, or pyro_buoyancy_apply when @p wind is null.
gpu::GpuStatus
recordBuoyancy(gpu::GpuRecordContext& ctx,
               const SparseTileField& field,
               SparseTileFieldGpu& device,
               double dt,
               const PyroBuoyancySettings& settings,
               const WindTerms* wind)
{
    const BuoyancyTerms t = buoyancyTerms(settings);
    const bool useWind = wind && wind->useWind;
    const int temperature = (t.buoyancy != 0.) ? field.scalarFieldIndex(kTemperatureField) : -1;
    const int density = t.useDensity ? field.scalarFieldIndex(settings.densityField) : -1;
    if (((temperature < 0) && (density < 0) && !useWind) || (device.velocityTileCount() == 0)) {
        return {};
    }

    gpu::GpuBuffer* empty = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(kMinBufferBytes, empty); !s) {
        return s;
    }
    gpu::GpuBuffer* ramp = empty;
    const std::vector<float>& table = settings.densityRamp;
    if ((density >= 0) && !table.empty()) {
        const std::uint64_t bytes = std::max<std::uint64_t>(table.size() * sizeof(float), kMinBufferBytes);
        if (gpu::GpuStatus s = ctx.scratch(bytes, ramp); !s) {
            return s;
        }
        if (gpu::GpuStatus s = ctx.updateBuffer(*ramp, 0, std::as_bytes(std::span<const float>(table))); !s) {
            return s;
        }
    }

    PyroForcesParams p;
    p.scalarTiles = device.tileCount();
    p.velocityTiles = device.velocityTileCount();
    p.useTemperature = (temperature >= 0) ? 1u : 0u;
    p.useDensity = (density >= 0) ? 1u : 0u;
    p.densityStep = t.densityStep ? 1u : 0u;
    p.rampCount = (density >= 0) ? static_cast<std::uint32_t>(table.size()) : 0u;
    p.useWind = useWind ? 1u : 0u;
    p.dt = static_cast<float>(dt);
    p.latticeScale = static_cast<float>(field.velocityVoxelScale());
    p.buoyancy = static_cast<float>(t.buoyancy);
    p.gravity = static_cast<float>(t.gravity);
    p.densityLow = static_cast<float>(t.densityLow);
    p.densityInvRange = static_cast<float>(t.densityInvRange);
    p.terminalVelocity = static_cast<float>(settings.terminalVelocity);
    p.windWeight = useWind ? static_cast<float>(wind->windWeight) : 0.f;
    p.temperatureBackground = (temperature >= 0) ? field.scalarBackground(temperature) : 0.f;
    p.densityBackground = (density >= 0) ? field.scalarBackground(density) : 0.f;
    const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.velocityTiles) * static_cast<std::uint64_t>(kSparseTileVoxels), &p.groupsX);
    const gpu::GpuBuffer* temperatureData = (temperature >= 0) ? &device.scalarData(temperature) : empty;
    const gpu::GpuBuffer* densityData = (density >= 0) ? &device.scalarData(density) : empty;
    const gpu::GpuKernelId kernel = wind ? gpu::GpuKernelId::pyro_forces_apply : gpu::GpuKernelId::pyro_buoyancy_apply;
    for (std::uint32_t a = 0; a < 3; ++a) {
        p.axis = a;
        p.gravityComponent = static_cast<float>(t.gravityDirection[a]);
        p.windComponent = useWind ? wind->wind[a] : 0.f;
        if (gpu::GpuStatus s = ctx.dispatch(kernel,
                                            { &device.coords(), &device.neighbours(), &device.velocityCoords(), temperatureData, densityData, ramp,
                                              &device.velocityData(static_cast<int>(a)), empty, empty, empty },
                                            p, threads);
            !s) {
            return s;
        }
    }
    ctx.computeBarrier();

    return {};
} // recordBuoyancy

} // anonymous namespace

gpu::GpuStatus
pyroApplyForcesGpu(gpu::GpuRecordContext& ctx,
                   const SparseTileField& field,
                   SparseTileFieldGpu& device,
                   double dt,
                   const PyroForceSettings& settings)
{
    const WindTerms wind = windTerms(settings, dt);

    return recordBuoyancy(ctx, field, device, dt, settings, &wind);
}

gpu::GpuStatus
pyroApplyBuoyancyGpu(gpu::GpuRecordContext& ctx,
                     const SparseTileField& field,
                     SparseTileFieldGpu& device,
                     double dt,
                     const PyroBuoyancySettings& settings)
{
    return recordBuoyancy(ctx, field, device, dt, settings, nullptr);
}

gpu::GpuStatus
pyroApplyWindGpu(gpu::GpuRecordContext& ctx,
                 const SparseTileField& /*field*/,
                 SparseTileFieldGpu& device,
                 double dt,
                 const PyroWindSettings& settings)
{
    const WindTerms w = windTerms(settings, dt);
    if (!w.useWind || (device.velocityTileCount() == 0)) {
        return {};
    }
    gpu::GpuBuffer* empty = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(kMinBufferBytes, empty); !s) {
        return s;
    }
    PyroForcesParams p;
    p.scalarTiles = device.tileCount();
    p.velocityTiles = device.velocityTileCount();
    p.useWind = 1u;
    p.dt = static_cast<float>(dt);
    p.windWeight = static_cast<float>(w.windWeight);
    const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.velocityTiles) * static_cast<std::uint64_t>(kSparseTileVoxels), &p.groupsX);
    for (std::uint32_t a = 0; a < 3; ++a) {
        p.axis = a;
        p.windComponent = w.wind[a];
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_wind_apply,
                                            { empty, empty, &device.velocityCoords(), empty, empty, empty, &device.velocityData(static_cast<int>(a)), empty, empty,
                                              empty },
                                            p, threads);
            !s) {
            return s;
        }
    }
    ctx.computeBarrier();

    return {};
}

gpu::GpuStatus
pyroApplyFieldForceGpu(gpu::GpuRuntime& runtime,
                       gpu::GpuRecordContext& ctx,
                       const SparseTileField& field,
                       SparseTileFieldGpu& device,
                       double dt,
                       const PyroFieldForceSettings& settings,
                       const PyroSideInputTiles& volumes)
{
    const SparseTileField& host = volumes.field();
    const std::vector<ForceVolume> list = resolveForceVolumes(host, settings.volumes, nullptr);
    const bool scaled = settings.mode == PyroFieldForceMode::eScaled;
    const int density = scaled ? field.scalarFieldIndex(settings.densityField) : -1;
    if (list.empty() || (settings.scale == 0.) || (scaled && (density < 0)) || (device.velocityTileCount() == 0)) {
        return {};
    }
    gpu::GpuBuffer* empty = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(kMinBufferBytes, empty); !s) {
        return s;
    }
    // A volume with no tiles reads its background everywhere, which needs no upload.
    const SparseTileFieldGpu* volumeDevice = nullptr;
    if (host.tileCount() > 0) {
        if (gpu::GpuStatus s = volumes.device(runtime, &volumeDevice); !s) {
            return s;
        }
    }

    PyroForcesParams p;
    p.scalarTiles = device.tileCount();
    p.velocityTiles = device.velocityTileCount();
    p.useDensity = (density >= 0) ? 1u : 0u;
    p.dt = static_cast<float>(dt);
    p.latticeScale = static_cast<float>(field.velocityVoxelScale());
    p.densityBackground = (density >= 0) ? field.scalarBackground(density) : 0.f;
    p.volumeTiles = volumeDevice ? volumeDevice->tileCount() : 0u;
    p.volumeScale = static_cast<float>(settings.scale);
    p.volumeIndexScale = static_cast<float>(field.voxelSize() / host.voxelSize());
    p.volumeOffsetX = static_cast<float>((field.origin()[0] - host.origin()[0]) / host.voxelSize());
    p.volumeOffsetY = static_cast<float>((field.origin()[1] - host.origin()[1]) / host.voxelSize());
    p.volumeOffsetZ = static_cast<float>((field.origin()[2] - host.origin()[2]) / host.voxelSize());
    const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.velocityTiles) * static_cast<std::uint64_t>(kSparseTileVoxels), &p.groupsX);
    const gpu::GpuBuffer* densityData = (density >= 0) ? &device.scalarData(density) : empty;
    const gpu::GpuBuffer* volumeCoords = volumeDevice ? &volumeDevice->coords() : empty;
    const gpu::GpuBuffer* volumeNeighbours = volumeDevice ? &volumeDevice->neighbours() : empty;
    for (std::uint32_t a = 0; a < 3; ++a) {
        p.axis = a;
        for (const ForceVolume& f : list) {
            const gpu::GpuBuffer* data = empty;
            if (f.vector >= 0) {
                p.volumeStride = 3u;
                p.volumeComponent = a;
                p.volumeBackground = host.vectorBackground(f.vector)[a];
                if (volumeDevice) {
                    data = &volumeDevice->vectorData(f.vector);
                }
            } else {
                const int scalar = f.scalars[a];
                p.volumeStride = 1u;
                p.volumeComponent = 0u;
                p.volumeBackground = host.scalarBackground(scalar);
                if (volumeDevice) {
                    data = &volumeDevice->scalarData(scalar);
                }
            }
            if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_field_force_apply,
                                                { &device.coords(), &device.neighbours(), &device.velocityCoords(), empty, densityData, empty,
                                                  &device.velocityData(static_cast<int>(a)), volumeCoords, volumeNeighbours, data },
                                                p, threads);
                !s) {
                return s;
            }
            // The next volume adds to the same faces.
            ctx.computeBarrier();
        }
    }

    return {};
} // pyroApplyFieldForceGpu

gpu::GpuStatus
PyroBuoyancyStep::recordGpu(PyroMicrosolverGpu& recorder,
                            const SparseTileField& field,
                            SparseTileFieldGpu& device,
                            const PyroSubstep& sub) const
{
    return pyroApplyBuoyancyGpu(recorder.context(), field, device, sub.dt, _settings);
}

gpu::GpuStatus
PyroWindStep::recordGpu(PyroMicrosolverGpu& recorder,
                        const SparseTileField& field,
                        SparseTileFieldGpu& device,
                        const PyroSubstep& sub) const
{
    if (field.velocityBackground() != velocityBackground()) {
        gpu::GpuStatus s;
        s.result = VK_ERROR_INITIALIZATION_FAILED;
        s.message = "pyro wind: the velocity background was not set to the wind before recording";

        return s;
    }

    return pyroApplyWindGpu(recorder.context(), field, device, sub.dt, _settings);
}

gpu::GpuStatus
PyroFieldForceStep::recordGpu(PyroMicrosolverGpu& recorder,
                              const SparseTileField& field,
                              SparseTileFieldGpu& device,
                              const PyroSubstep& sub) const
{
    if (!_volumes) {
        return {};
    }

    return pyroApplyFieldForceGpu(recorder.runtime(), recorder.context(), field, device, sub.dt, _settings, *_volumes);
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
