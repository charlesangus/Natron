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
#include <stdexcept>
#include <string>
#include <utility>

#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/Geo/Sparse/SparseTileVDB.h"

#ifdef NATRON_HAVE_GPU
#include <span>
#include <type_traits>

#include "Engine/Gpu/GpuRecord.h"
#endif

NATRON_NAMESPACE_ENTER

namespace {

const char* const kTemperatureField = "temperature";

// Shared by the CPU passes and pyro_forces.slang so both use the same constants.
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
    // The unit Wind Direction and the Wind Speed, zero without a wind.
    std::array<double, 3> direction = { 0., 0., 0. };
    double speed = 0.;
    // With equal rates the cross-wind and along-wind velocity ease alike, so each face eases toward
    // its own wind component.
    bool equalRates = true;
    // Along a world axis v.d is the face's own velocity times d_a, so no face reads its neighbours.
    bool alongAxis = true;
    int control = -1;
    bool bound = false;
    PyroBoundTerms boundTerms;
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
windTerms(const SparseTileField& field,
          const PyroWindSettings& s)
{
    WindTerms t;
    t.wind = pyroWindVelocity(s);
    t.useWind = (t.wind[0] != 0.f) || (t.wind[1] != 0.f) || (t.wind[2] != 0.f);
    if (t.useWind) {
        const std::array<double, 3>& d = s.windDirection;
        const double l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        t.direction = { d[0] / l, d[1] / l, d[2] / l };
        t.speed = s.windSpeed;
    }
    t.equalRates = s.turnSpeed == s.joinSpeed;
    const int axes = (t.direction[0] != 0. ? 1 : 0) + (t.direction[1] != 0. ? 1 : 0) + (t.direction[2] != 0. ? 1 : 0);
    t.alongAxis = axes <= 1;
    t.control = (s.control.use && !s.control.field.empty()) ? field.scalarFieldIndex(s.control.field) : -1;
    t.bound = s.bound.use;
    if (t.bound) {
        t.boundTerms = pyroBoundTerms(field, s.bound);
    }

    return t;
}

double
scalarGradientAt(const SparseTileField& volumes,
                 int scalar,
                 int axis,
                 const SparseTileVec3d& world)
{
    const double h = volumes.voxelSize();
    SparseTileVec3d above = world;
    SparseTileVec3d below = world;
    above[static_cast<std::size_t>(axis)] += h;
    below[static_cast<std::size_t>(axis)] -= h;

    return (static_cast<double>(volumes.sampleScalar(scalar, above)) - static_cast<double>(volumes.sampleScalar(scalar, below))) / (2. * h);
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

// @p temperature and @p density are field indices, -1 to leave their term out.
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

struct ForceVolume {
    int vector = -1;
    // A scalar volume pushing along its gradient.
    int gradient = -1;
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
            v.gradient = volumes.scalarFieldIndex(name);
        }
        if ((v.vector < 0) && (v.gradient < 0)) {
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
    if (volume.gradient >= 0) {
        return scalarGradientAt(volumes, volume.gradient, axis, world);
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
    const int stencil = pyroStencilIndex(field, settings.stencil);
    for (int a = 0; a < 3; ++a) {
        const double g = t.gravityDirection[static_cast<std::size_t>(a)];
        float* data = field.velocityData(a);
        forEachFace(field, [&](int i, int j, int k, std::size_t at) {
            const SparseTileVec3d p = faceIndex(a, i, j, k, scale);
            if ((stencil >= 0) && !pyroStencilOpen(field.sampleScalarIndex(stencil, p))) {
                return;
            }
            double v = data[at];
            v += buoyancyDelta(field, t, settings, temperature, density, p, v, g, dt);
            data[at] = static_cast<float>(v);
        });
    }
}

void
pyroValidateWind(const PyroWindSettings& settings)
{
    if (!std::isfinite(settings.turnSpeed) || (settings.turnSpeed < 0.)) {
        throw std::invalid_argument("pyro wind: Turn Speed must be finite and at least 0");
    }
    if (!std::isfinite(settings.joinSpeed) || (settings.joinSpeed < 0.)) {
        throw std::invalid_argument("pyro wind: Join Speed must be finite and at least 0");
    }
    pyroValidateRemap(settings.control.remap, "wind control");
    pyroValidateBound(settings.bound, "wind bound");
}

SparseTileVec3f
pyroWindBackground(const SparseTileField& field,
                   const PyroWindSettings& settings)
{
    const int stencil = pyroStencilIndex(field, settings.stencil);
    if ((stencil >= 0) && !pyroStencilOpen(field.scalarBackground(stencil))) {
        return field.velocityBackground();
    }
    const WindTerms t = windTerms(field, settings);
    if (!t.useWind || (t.control < 0)) {
        return t.wind;
    }
    const float weight = PyroRemap(settings.control.remap)(field.scalarBackground(t.control));

    return { t.wind[0] * weight, t.wind[1] * weight, t.wind[2] * weight };
}

void
pyroApplyWind(SparseTileField& field,
              double dt,
              const PyroWindSettings& settings)
{
    pyroValidateWind(settings);
    const WindTerms t = windTerms(field, settings);
    field.setVelocityBackground(pyroWindBackground(field, settings));
    if (!t.useWind) {
        return;
    }
    const double step = std::max(dt, 0.);
    const double scale = field.velocityVoxelScale();
    const PyroRemap control(settings.control.remap);
    const std::vector<float>& boundRamp = settings.bound.remap.ramp;
    const auto weightAt = [&](const SparseTileVec3d& p) {
        double w = 1.;
        if (t.control >= 0) {
            w = control(field.sampleScalarIndex(t.control, p));
        }
        if (t.bound) {
            w *= pyroBoundWeightAtIndex(t.boundTerms, boundRamp, static_cast<float>(p[static_cast<std::size_t>(t.boundTerms.axis)]));
        }

        return w;
    };
    const int stencil = pyroStencilIndex(field, settings.stencil);
    const bool fromSnapshot = !t.equalRates && !t.alongAxis;
    const bool uniform = (t.control < 0) && !t.bound;
    const double uniformEase = 1. - std::exp(-(settings.turnSpeed * step));
    const double uniformTurn = std::exp(-(settings.turnSpeed * step));
    const double uniformJoin = std::exp(-(settings.joinSpeed * step));
    std::array<std::vector<float>, 3> eased;
    for (int a = 0; a < 3; ++a) {
        const std::size_t c = static_cast<std::size_t>(a);
        const double wind = t.wind[c];
        const double along = t.direction[c];
        float* data = field.velocityData(a);
        float* out = data;
        if (fromSnapshot) {
            eased[c].resize(field.velocityTileCount() * kSparseTileVoxels);
            out = eased[c].data();
        }
        forEachFace(field, [&](int i, int j, int k, std::size_t at) {
            if ((stencil >= 0) && !pyroStencilOpen(field.sampleScalar(stencil, field.velocityFaceToWorld(a, i, j, k)))) {
                out[at] = data[at];

                return;
            }
            const double w = uniform ? 1. : weightAt(faceIndex(a, i, j, k, scale));
            double v = data[at];
            if (t.equalRates) {
                v += (wind - v) * (uniform ? uniformEase : (1. - std::exp(-(w * settings.turnSpeed * step))));
            } else {
                const double turn = uniform ? uniformTurn : std::exp(-(w * settings.turnSpeed * step));
                const double join = uniform ? uniformJoin : std::exp(-(w * settings.joinSpeed * step));
                double dot = v * along;
                if (fromSnapshot) {
                    const SparseTileVec3f u = field.sampleVelocity(field.velocityFaceToWorld(a, i, j, k));
                    dot = u[0] * t.direction[0] + u[1] * t.direction[1] + u[2] * t.direction[2];
                }
                v = v * turn + along * (dot * (join - turn) + t.speed * (1. - join));
            }
            out[at] = static_cast<float>(v);
        });
    }
    if (fromSnapshot) {
        for (int a = 0; a < 3; ++a) {
            const std::vector<float>& out = eased[static_cast<std::size_t>(a)];
            std::copy(out.begin(), out.end(), field.velocityData(a));
        }
    }
} // pyroApplyWind

void
pyroValidateFieldForce(const PyroFieldForceSettings& settings)
{
    if (settings.treatAsWind && (!std::isfinite(settings.joinSpeed) || (settings.joinSpeed < 0.))) {
        throw std::invalid_argument("pyro field force: Join Speed must be finite and at least 0");
    }
}

void
pyroApplyFieldForce(SparseTileField& field,
                    double dt,
                    const PyroFieldForceSettings& settings,
                    const SparseTileField& volumes)
{
    pyroValidateFieldForce(settings);
    const std::vector<ForceVolume> list = resolveForceVolumes(volumes, settings.volumes, nullptr);
    if (list.empty() || (!settings.treatAsWind && (settings.scale == 0.))) {
        return;
    }
    const bool scaled = settings.mode == PyroFieldForceMode::eScaled;
    const int density = scaled ? field.scalarFieldIndex(settings.densityField) : -1;
    if (scaled && (density < 0)) {
        return;
    }
    const int stencil = pyroStencilIndex(field, settings.stencil);
    const auto closed = [&](const SparseTileVec3d& world) {
        return (stencil >= 0) && !pyroStencilOpen(field.sampleScalar(stencil, world));
    };
    if (settings.treatAsWind) {
        const double step = std::max(dt, 0.);
        for (int a = 0; a < 3; ++a) {
            float* data = field.velocityData(a);
            forEachFace(field, [&](int i, int j, int k, std::size_t at) {
                const SparseTileVec3d world = field.velocityFaceToWorld(a, i, j, k);
                if (closed(world)) {
                    return;
                }
                double rate = settings.joinSpeed;
                if (density >= 0) {
                    rate *= std::max(static_cast<double>(field.sampleScalar(density, world)), 0.);
                }
                const double w = 1. - std::exp(-(rate * step));
                if (w == 0.) {
                    return;
                }
                // Float steps in the order of the GPU passes: one easing pass, then one per volume.
                float v = static_cast<float>(data[at] * (1. - w));
                for (const ForceVolume& f : list) {
                    v = static_cast<float>(v + w * settings.scale * forceComponentAt(volumes, f, a, world));
                }
                data[at] = v;
            });
        }

        return;
    }
    for (int a = 0; a < 3; ++a) {
        float* data = field.velocityData(a);
        forEachFace(field, [&](int i, int j, int k, std::size_t at) {
            const SparseTileVec3d world = field.velocityFaceToWorld(a, i, j, k);
            if (closed(world)) {
                return;
            }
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

std::string
pyroFieldForceVolumesNote(const PyroFieldForceSettings& settings,
                          const PyroSideInputTiles* volumes)
{
    if (!volumes) {
        return "No force volumes are connected, so the step does nothing. Connect VDB volumes to Force Volumes, such as a "
               "vector volume a VolumeKernel writes with v@push = set(0, 1, 0).";
    }
    const SparseTileField& field = volumes->field();
    std::vector<std::string> vectors;
    for (int f = 0; f < field.vectorFieldCount(); ++f) {
        vectors.push_back(field.vectorFieldName(f));
    }
    std::vector<std::string> scalars;
    for (int f = 0; f < field.scalarFieldCount(); ++f) {
        scalars.push_back(field.scalarFieldName(f));
    }
    if (vectors.empty() && scalars.empty()) {
        return "Force Volumes holds no Float or Vec3f VDB volume, so the step does nothing. Meshes and points do not push: turn them "
               "into volumes first, with VolumeRasterizeAttributes for instance.";
    }
    std::vector<std::string> missing;
    const std::vector<ForceVolume> list = resolveForceVolumes(field, settings.volumes, &missing);
    std::vector<std::string> held = vectors;
    held.insert(held.end(), scalars.begin(), scalars.end());
    if (!missing.empty()) {
        std::string out = "Not among the force volumes: " + joinNames(missing) + ". Force Volumes holds " + joinNames(held) + ".";
        if (list.empty()) {
            out += " The step does nothing.";
        }

        return out;
    }
    if (list.empty()) {
        return "Force Volumes holds no vector volume, only the scalar volumes " + joinNames(scalars) + ", so the step does nothing: an empty Volumes takes vector volumes only. Name a scalar volume in Volumes to "
                                                                                                       "push along its gradient.";
    }

    return std::string();
}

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
    pyroAppendNote(out, pyroStencilNote(field, _settings.stencil));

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
PyroWindStep::velocityBackground(const SparseTileField& field) const
{
    return pyroWindBackground(field, _settings);
}

std::string
PyroWindStep::note(const SparseTileField& field) const
{
    const PyroControlSettings& control = _settings.control;
    std::string out;
    if (control.use && !control.field.empty() && (field.scalarFieldIndex(control.field) < 0) && (pyroWindVelocity(_settings) != SparseTileVec3f { 0.f, 0.f, 0.f })) {
        out = "The wind has no control field named " + control.field + ", so it blows at full strength.";
    }
    pyroAppendNote(out, pyroStencilNote(field, _settings.stencil));

    return out;
}

bool
PyroWindStep::writesVelocity() const
{
    return true;
}

bool
PyroWindStep::setsVelocityBackground() const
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

void
PyroWindStep::prepareGpu(SparseTileField& field,
                         const PyroSubstep& /*sub*/) const
{
    field.setVelocityBackground(velocityBackground(field));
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
    std::string out = pyroFieldForceVolumesNote(_settings, _volumes.get());
    if (_volumes && (_settings.mode == PyroFieldForceMode::eScaled) && (field.scalarFieldIndex(_settings.densityField) < 0) && !resolveForceVolumes(_volumes->field(), _settings.volumes, nullptr).empty()) {
        pyroAppendNote(out, "There is no " + _settings.densityField + " field to scale the forces by, so they do nothing.");
    }
    pyroAppendNote(out, pyroStencilNote(field, _settings.stencil));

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

#ifdef NATRON_HAVE_GPU

namespace {

// Whether the step changes the velocity of @p field, given active tiles.
bool
fieldForceActs(const SparseTileField& field,
               const PyroFieldForceSettings& settings,
               const SparseTileField& volumes)
{
    const bool scalable = (settings.mode != PyroFieldForceMode::eScaled) || (field.scalarFieldIndex(settings.densityField) >= 0);

    return scalable && (settings.treatAsWind || (settings.scale != 0.)) && !resolveForceVolumes(volumes, settings.volumes, nullptr).empty();
}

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
    float dt = 0.f;
    float latticeScale = 1.f;
    float buoyancy = 0.f;
    float gravityComponent = 0.f;
    float gravity = 0.f;
    float densityLow = 0.f;
    float densityInvRange = 0.f;
    float terminalVelocity = 0.f;
    std::uint32_t flags = 0;
    float stencilBackground = 0.f;
    float joinSpeed = 0.f;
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
    float volumeInvTwoVoxel = 0.f;
};

static_assert(std::is_trivially_copyable<PyroForcesParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroForcesParams) == 124, "must match pyro_forces.slang");

// pyro_forces.slang's flags.
enum ForcesFlag : std::uint32_t {
    kForcesWindPass = 1u << 0,
    kForcesTreatAsWind = 1u << 1,
    kForcesVolumeGradient = 1u << 2,
    kForcesStencil = 1u << 3,
};

// pyro_wind.slang's flags.
enum WindFlag : std::uint32_t {
    kWindControl = 1u << 0,
    kWindControlStep = 1u << 1,
    kWindBound = 1u << 2,
    kWindBoundStep = 1u << 3,
    kWindSnapshot = 1u << 4,
    kWindEqualRates = 1u << 5,
    kWindStencil = 1u << 6,
};

// pyro_wind.slang's PyroWindParams; 4-byte members only, so the mirror needs no padding.
struct PyroWindParams {
    std::uint32_t scalarTiles = 0;
    std::uint32_t velocityTiles = 0;
    std::uint32_t groupsX = 0;
    std::uint32_t axis = 0;
    std::uint32_t flags = 0;
    std::int32_t boundAxis = 0;
    std::uint32_t controlRamp = 0;
    std::uint32_t boundRamp = 0;
    float dt = 0.f;
    float latticeScale = 1.f;
    float turnSpeed = 0.f;
    float joinSpeed = 0.f;
    float windSpeed = 0.f;
    float directionX = 0.f;
    float directionY = 0.f;
    float directionZ = 0.f;
    float windComponent = 0.f;
    float controlLow = 0.f;
    float controlInvRange = 1.f;
    float controlBackground = 0.f;
    float boundOrigin = 0.f;
    float boundVoxelSize = 1.f;
    float boundLow = 0.f;
    float boundInvRange = 1.f;
    float backgroundX = 0.f;
    float backgroundY = 0.f;
    float backgroundZ = 0.f;
    float stencilBackground = 0.f;
};

static_assert(std::is_trivially_copyable<PyroWindParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroWindParams) == 112, "must match pyro_wind.slang");

gpu::GpuStatus
initializationFailure(const std::string& message)
{
    gpu::GpuStatus s;
    s.result = VK_ERROR_INITIALIZATION_FAILED;
    s.message = message;

    return s;
}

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
pyroApplyBuoyancyGpu(gpu::GpuRecordContext& ctx,
                     const SparseTileField& field,
                     SparseTileFieldGpu& device,
                     double dt,
                     const PyroBuoyancySettings& settings)
{
    const BuoyancyTerms t = buoyancyTerms(settings);
    const int temperature = (t.buoyancy != 0.) ? field.scalarFieldIndex(kTemperatureField) : -1;
    const int density = t.useDensity ? field.scalarFieldIndex(settings.densityField) : -1;
    if (((temperature < 0) && (density < 0)) || (device.velocityTileCount() == 0)) {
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
    p.dt = static_cast<float>(dt);
    p.latticeScale = static_cast<float>(field.velocityVoxelScale());
    p.buoyancy = static_cast<float>(t.buoyancy);
    p.gravity = static_cast<float>(t.gravity);
    p.densityLow = static_cast<float>(t.densityLow);
    p.densityInvRange = static_cast<float>(t.densityInvRange);
    p.terminalVelocity = static_cast<float>(settings.terminalVelocity);
    p.temperatureBackground = (temperature >= 0) ? field.scalarBackground(temperature) : 0.f;
    p.densityBackground = (density >= 0) ? field.scalarBackground(density) : 0.f;
    const int stencil = pyroStencilIndex(field, settings.stencil);
    if (stencil >= 0) {
        p.flags |= kForcesStencil;
        p.stencilBackground = field.scalarBackground(stencil);
    }
    const gpu::GpuBuffer* stencilData = (stencil >= 0) ? &device.scalarData(stencil) : empty;
    const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.velocityTiles) * static_cast<std::uint64_t>(kSparseTileVoxels), &p.groupsX);
    const gpu::GpuBuffer* temperatureData = (temperature >= 0) ? &device.scalarData(temperature) : empty;
    const gpu::GpuBuffer* densityData = (density >= 0) ? &device.scalarData(density) : empty;
    for (std::uint32_t a = 0; a < 3; ++a) {
        p.axis = a;
        p.gravityComponent = static_cast<float>(t.gravityDirection[a]);
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_buoyancy_apply,
                                            { &device.coords(), &device.neighbours(), &device.velocityCoords(), temperatureData, densityData, ramp,
                                              &device.velocityData(static_cast<int>(a)), empty, empty, empty, stencilData },
                                            p, threads);
            !s) {
            return s;
        }
    }
    ctx.computeBarrier();

    return {};
} // pyroApplyBuoyancyGpu

gpu::GpuStatus
pyroApplyWindGpu(gpu::GpuRecordContext& ctx,
                 const SparseTileField& field,
                 SparseTileFieldGpu& device,
                 double dt,
                 const PyroWindSettings& settings)
{
    try {
        pyroValidateWind(settings);
    } catch (const std::exception& e) {
        return initializationFailure(e.what());
    }
    const WindTerms t = windTerms(field, settings);
    if (!t.useWind || (device.velocityTileCount() == 0)) {
        return {};
    }
    gpu::GpuBuffer* empty = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(kMinBufferBytes, empty); !s) {
        return s;
    }
    const PyroRemap control(settings.control.remap);
    const bool snapshot = !t.equalRates && !t.alongAxis;

    PyroWindParams p;
    p.scalarTiles = device.tileCount();
    p.velocityTiles = device.velocityTileCount();
    p.dt = static_cast<float>(std::max(dt, 0.));
    p.latticeScale = static_cast<float>(field.velocityVoxelScale());
    p.turnSpeed = static_cast<float>(settings.turnSpeed);
    p.joinSpeed = static_cast<float>(settings.joinSpeed);
    p.windSpeed = static_cast<float>(t.speed);
    p.directionX = static_cast<float>(t.direction[0]);
    p.directionY = static_cast<float>(t.direction[1]);
    p.directionZ = static_cast<float>(t.direction[2]);
    p.controlLow = control.terms().low;
    p.controlInvRange = control.terms().invRange;
    p.controlBackground = (t.control >= 0) ? field.scalarBackground(t.control) : 0.f;
    p.boundAxis = t.boundTerms.axis;
    p.boundOrigin = t.boundTerms.origin;
    p.boundVoxelSize = t.boundTerms.voxelSize;
    p.boundLow = t.boundTerms.remap.low;
    p.boundInvRange = t.boundTerms.remap.invRange;
    const SparseTileVec3f background = field.velocityBackground();
    p.backgroundX = background[0];
    p.backgroundY = background[1];
    p.backgroundZ = background[2];
    std::uint32_t flags = 0;
    if (t.control >= 0) {
        flags |= kWindControl;
    }
    if (control.terms().step) {
        flags |= kWindControlStep;
    }
    if (t.bound) {
        flags |= kWindBound;
    }
    if (t.boundTerms.remap.step) {
        flags |= kWindBoundStep;
    }
    if (snapshot) {
        flags |= kWindSnapshot;
    }
    if (t.equalRates) {
        flags |= kWindEqualRates;
    }
    const int stencil = pyroStencilIndex(field, settings.stencil);
    if (stencil >= 0) {
        flags |= kWindStencil;
        p.stencilBackground = field.scalarBackground(stencil);
    }
    p.flags = flags;

    std::vector<float> ramps;
    if (t.control >= 0) {
        ramps = control.activeRamp();
        p.controlRamp = static_cast<std::uint32_t>(ramps.size()) << 16;
    }
    if (t.bound) {
        const std::vector<float>& boundRamp = settings.bound.remap.ramp;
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
    std::array<const gpu::GpuBuffer*, 3> copies = { empty, empty, empty };
    if (snapshot) {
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
    const gpu::GpuBuffer* controlData = (t.control >= 0) ? &device.scalarData(t.control) : empty;
    const gpu::GpuBuffer* stencilData = (stencil >= 0) ? &device.scalarData(stencil) : empty;
    const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.velocityTiles) * static_cast<std::uint64_t>(kSparseTileVoxels), &p.groupsX);
    for (std::uint32_t a = 0; a < 3; ++a) {
        p.axis = a;
        p.windComponent = t.wind[a];
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_wind_apply,
                                            { &device.coords(), &device.neighbours(), &device.velocityCoords(), &device.velocityNeighbours(), controlData,
                                              rampBuffer, &device.velocityData(static_cast<int>(a)), copies[0], copies[1], copies[2], stencilData },
                                            p, threads);
            !s) {
            return s;
        }
    }
    ctx.computeBarrier();

    return {};
} // pyroApplyWindGpu

gpu::GpuStatus
pyroApplyFieldForceGpu(gpu::GpuRuntime& runtime,
                       gpu::GpuRecordContext& ctx,
                       const SparseTileField& field,
                       SparseTileFieldGpu& device,
                       double dt,
                       const PyroFieldForceSettings& settings,
                       const PyroSideInputTiles& volumes)
{
    try {
        pyroValidateFieldForce(settings);
    } catch (const std::exception& e) {
        return initializationFailure(e.what());
    }
    const SparseTileField& host = volumes.field();
    if ((device.velocityTileCount() == 0) || !fieldForceActs(field, settings, host)) {
        return {};
    }
    const std::vector<ForceVolume> list = resolveForceVolumes(host, settings.volumes, nullptr);
    const int density = (settings.mode == PyroFieldForceMode::eScaled) ? field.scalarFieldIndex(settings.densityField) : -1;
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
    p.volumeInvTwoVoxel = static_cast<float>(1. / (2. * host.voxelSize()));
    std::uint32_t flags = settings.treatAsWind ? std::uint32_t(kForcesTreatAsWind) : 0u;
    const int stencil = pyroStencilIndex(field, settings.stencil);
    if (stencil >= 0) {
        flags |= kForcesStencil;
        p.stencilBackground = field.scalarBackground(stencil);
    }
    const gpu::GpuBuffer* stencilData = (stencil >= 0) ? &device.scalarData(stencil) : empty;
    p.joinSpeed = static_cast<float>(settings.joinSpeed);
    const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.velocityTiles) * static_cast<std::uint64_t>(kSparseTileVoxels), &p.groupsX);
    const gpu::GpuBuffer* densityData = (density >= 0) ? &device.scalarData(density) : empty;
    const gpu::GpuBuffer* volumeCoords = volumeDevice ? &volumeDevice->coords() : empty;
    const gpu::GpuBuffer* volumeNeighbours = volumeDevice ? &volumeDevice->neighbours() : empty;
    for (std::uint32_t a = 0; a < 3; ++a) {
        p.axis = a;
        if (settings.treatAsWind) {
            p.flags = flags | kForcesWindPass;
            if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_field_force_apply,
                                                { &device.coords(), &device.neighbours(), &device.velocityCoords(), empty, densityData, empty,
                                                  &device.velocityData(static_cast<int>(a)), empty, empty, empty, stencilData },
                                                p, threads);
                !s) {
                return s;
            }
            ctx.computeBarrier();
        }
        for (const ForceVolume& f : list) {
            const gpu::GpuBuffer* data = empty;
            p.flags = flags;
            if (f.vector >= 0) {
                p.volumeStride = 3u;
                p.volumeComponent = a;
                p.volumeBackground = host.vectorBackground(f.vector)[a];
                if (volumeDevice) {
                    data = &volumeDevice->vectorData(f.vector);
                }
            } else if (f.gradient >= 0) {
                p.flags = flags | kForcesVolumeGradient;
                p.volumeStride = 1u;
                p.volumeComponent = 0u;
                p.volumeBackground = host.scalarBackground(f.gradient);
                if (volumeDevice) {
                    data = &volumeDevice->scalarData(f.gradient);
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
                                                  &device.velocityData(static_cast<int>(a)), volumeCoords, volumeNeighbours, data, stencilData },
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
    if (field.velocityBackground() != velocityBackground(field)) {
        gpu::GpuStatus s;
        s.result = VK_ERROR_INITIALIZATION_FAILED;
        s.message = "pyro wind: the velocity background was not set to the wind before recording";

        return s;
    }

    return pyroApplyWindGpu(recorder.context(), field, device, sub.dt, _settings);
}

gpu::GpuStatus
PyroFieldForceStep::uploadSideInputs(gpu::GpuRuntime& runtime,
                                     const SparseTileField& field) const
{
    if (!_volumes || (field.velocityTileCount() == 0) || (_volumes->field().tileCount() == 0) || !fieldForceActs(field, _settings, _volumes->field())) {
        return {};
    }
    const SparseTileFieldGpu* uploaded = nullptr;

    return _volumes->device(runtime, &uploaded);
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
