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
#include <sstream>

#ifdef NATRON_HAVE_GPU
#include <span>
#include <type_traits>

#include "Engine/Geo/Sparse/SparseTileVDB.h"
#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

const char* const kTemperatureField = "temperature";

// The per-face constants pyroApplyForces() and pyro_forces.slang share.
struct ForceTerms {
    std::array<double, 3> gravityDirection = { 0., 0., 0. };
    double buoyancy = 0.;
    bool useDensity = false;
    double gravity = 0.;
    double densityLow = 0.;
    double densityInvRange = 0.;
    bool densityStep = false;
    bool useWind = false;
    SparseTileVec3f wind = { 0.f, 0.f, 0.f };
    double windWeight = 0.;
};

ForceTerms
forceTerms(const PyroForceSettings& s,
           double dt)
{
    ForceTerms t;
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
remapDensity(const ForceTerms& t,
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

std::vector<std::string>
splitNames(const std::string& text)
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
prepareList(const SparseTileField& like,
            const std::string& names,
            const std::vector<PyroSourceVolume>& volumes,
            std::vector<PyroPreparedSource>* out,
            std::vector<std::string>* missing,
            std::string* error)
{
    for (const std::string& name : splitNames(names)) {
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
pyroWindVelocity(const PyroForceSettings& settings)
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
    const ForceTerms t = forceTerms(settings, 0.);

    return (t.buoyancy != 0.) || t.useDensity || t.useWind;
}

void
pyroApplyForces(SparseTileField& field,
                double dt,
                const PyroForceSettings& settings)
{
    const ForceTerms t = forceTerms(settings, dt);
    if (t.useWind) {
        field.setVelocityBackground(t.wind);
    }
    const int temperature = (t.buoyancy != 0.) ? field.scalarFieldIndex(kTemperatureField) : -1;
    const int density = t.useDensity ? field.scalarFieldIndex(settings.densityField) : -1;
    if ((temperature < 0) && (density < 0) && !t.useWind) {
        return;
    }
    const double scale = field.velocityVoxelScale();
    for (int a = 0; a < 3; ++a) {
        const double g = t.gravityDirection[static_cast<std::size_t>(a)];
        const double wind = t.wind[static_cast<std::size_t>(a)];
        float* data = field.velocityData(a);
        forEachFace(field, [&](int i, int j, int k, std::size_t at) {
            const SparseTileVec3d p = faceIndex(a, i, j, k, scale);
            double v = data[at];
            double delta = 0.;
            if (temperature >= 0) {
                delta -= t.buoyancy * field.sampleScalarIndex(temperature, p) * g * dt;
            }
            if (density >= 0) {
                const double d = field.sampleScalarIndex(density, p);
                const double inc = t.gravity * rampAt(settings.densityRamp, remapDensity(t, d)) * g * dt;
                delta += terminalClamp(inc, v, g, settings.terminalVelocity);
            }
            v += delta;
            if (t.useWind) {
                v += (wind - v) * t.windWeight;
            }
            data[at] = static_cast<float>(v);
        });
    }
} // pyroApplyForces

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
};

static_assert(std::is_trivially_copyable<PyroForcesParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroForcesParams) == 84, "must match pyro_forces.slang");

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
pyroApplyForcesGpu(gpu::GpuRecordContext& ctx,
                   const SparseTileField& field,
                   SparseTileFieldGpu& device,
                   double dt,
                   const PyroForceSettings& settings)
{
    const ForceTerms t = forceTerms(settings, dt);
    const int temperature = (t.buoyancy != 0.) ? field.scalarFieldIndex(kTemperatureField) : -1;
    const int density = t.useDensity ? field.scalarFieldIndex(settings.densityField) : -1;
    if (((temperature < 0) && (density < 0) && !t.useWind) || (device.velocityTileCount() == 0)) {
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
    p.useWind = t.useWind ? 1u : 0u;
    p.dt = static_cast<float>(dt);
    p.latticeScale = static_cast<float>(field.velocityVoxelScale());
    p.buoyancy = static_cast<float>(t.buoyancy);
    p.gravity = static_cast<float>(t.gravity);
    p.densityLow = static_cast<float>(t.densityLow);
    p.densityInvRange = static_cast<float>(t.densityInvRange);
    p.terminalVelocity = static_cast<float>(settings.terminalVelocity);
    p.windWeight = static_cast<float>(t.windWeight);
    p.temperatureBackground = (temperature >= 0) ? field.scalarBackground(temperature) : 0.f;
    p.densityBackground = (density >= 0) ? field.scalarBackground(density) : 0.f;
    const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.velocityTiles) * static_cast<std::uint64_t>(kSparseTileVoxels), &p.groupsX);
    const gpu::GpuBuffer* temperatureData = (temperature >= 0) ? &device.scalarData(temperature) : empty;
    const gpu::GpuBuffer* densityData = (density >= 0) ? &device.scalarData(density) : empty;
    for (std::uint32_t a = 0; a < 3; ++a) {
        p.axis = a;
        p.gravityComponent = static_cast<float>(t.gravityDirection[a]);
        p.windComponent = t.wind[a];
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_forces_apply,
                                            { &device.coords(), &device.neighbours(), &device.velocityCoords(), temperatureData, densityData, ramp,
                                              &device.velocityData(static_cast<int>(a)) },
                                            p, threads);
            !s) {
            return s;
        }
    }
    ctx.computeBarrier();

    return {};
} // pyroApplyForcesGpu

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
