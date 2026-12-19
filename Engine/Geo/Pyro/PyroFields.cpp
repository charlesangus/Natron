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

#include "PyroFields.h"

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

namespace {

constexpr std::size_t kVoxels = static_cast<std::size_t>(kSparseTileVoxels);

bool
finiteNonNegative(double v)
{
    return std::isfinite(v) && (v >= 0.);
}

// The flat index of local voxel (x, y, z) of the tile whose neighbour row is @p nb, x, y and z in
// [-1, 8]; -1 when the tile holding it is inactive.
std::int64_t
cellAt(const std::int32_t* nb,
       int x,
       int y,
       int z)
{
    const int tx = (x < 0) ? -1 : ((x >= kSparseTileDim) ? 1 : 0);
    const int ty = (y < 0) ? -1 : ((y >= kSparseTileDim) ? 1 : 0);
    const int tz = (z < 0) ? -1 : ((z >= kSparseTileDim) ? 1 : 0);
    const std::int32_t slot = nb[sparseTileNeighbourIndex(tx, ty, tz)];
    if (slot < 0) {
        return -1;
    }

    return static_cast<std::int64_t>(slot) * kSparseTileVoxels
        + sparseTileVoxelOffset(x & (kSparseTileDim - 1), y & (kSparseTileDim - 1), z & (kSparseTileDim - 1));
}

const std::int32_t*
neighbourRow(const SparseTileTopology& topology,
             std::int32_t slot)
{
    return topology.neighbours().data() + static_cast<std::size_t>(slot) * kSparseTileNeighbourCount;
}

int
controlIndex(const SparseTileField& field,
             const PyroControlSettings& control)
{
    return control.use ? field.scalarFieldIndex(control.field) : -1;
}

// Everything the voxel-wise update needs, shared by the CPU loop and pyro_fields_pointwise so
// both evaluate the same float expressions.
struct PointwiseTerms {
    int density = -1;
    int temperature = -1;
    int flame = -1;
    int color = -1;
    int alpha = -1;
    int densityControl = -1;
    int colorControl = -1;
    bool emitDensity = false;
    bool emitTemperature = false;
    bool burn = false;
    bool dissipateDensity = false;
    bool clampDensity = false;
    bool cool = false;
    bool dissipateColor = false;
    float dt = 0.f;
    float densityScale = 0.f;
    float temperatureScale = 0.f;
    float temperaturePull = 0.f;
    float burnAmount = 0.f;
    float densityRate = 0.f;
    float clampThreshold = 0.f;
    float coolKeep = 1.f;
    float colorRate = 0.f;
};

PointwiseTerms
pointwiseTerms(const SparseTileField& field,
               double dt,
               const PyroFieldSettings& s,
               const PyroCombustionSettings& c)
{
    PointwiseTerms t;
    t.density = field.scalarFieldIndex(kPyroDensityField);
    t.temperature = field.scalarFieldIndex(kPyroTemperatureField);
    t.flame = field.scalarFieldIndex(kPyroFlameField);
    t.dt = static_cast<float>(dt);
    t.emitDensity = s.density.emitFromFlame && (t.density >= 0) && (t.flame >= 0);
    t.densityScale = static_cast<float>(s.density.emissionScale);
    t.emitTemperature = s.temperature.emitFromFlame && (t.temperature >= 0) && (t.flame >= 0);
    t.temperatureScale = static_cast<float>(s.temperature.emissionScale);
    t.temperaturePull = static_cast<float>(1. - std::exp(-s.temperature.strength * dt));
    t.burn = c.createFlame && (t.flame >= 0);
    t.burnAmount = static_cast<float>(pyroFlameBurn(dt, c));
    t.dissipateDensity = s.density.dissipate && (s.density.dissipation > 0.) && (t.density >= 0);
    t.densityRate = static_cast<float>(s.density.dissipation);
    if (t.dissipateDensity) {
        t.densityControl = controlIndex(field, s.density.control);
    }
    t.clampDensity = s.density.clampBelow && (t.density >= 0);
    t.clampThreshold = static_cast<float>(s.density.clampThreshold);
    t.cool = (s.temperature.coolingRate > 0.) && (t.temperature >= 0);
    t.coolKeep = static_cast<float>(std::pow(1. - std::min(s.temperature.coolingRate, 1.), dt));
    if (s.color.create) {
        t.color = field.vectorFieldIndex(kPyroColorField);
        t.alpha = field.scalarFieldIndex(kPyroAlphaField);
    }
    t.dissipateColor = (t.color >= 0) && (t.alpha >= 0) && (s.color.dissipation > 0.);
    t.colorRate = static_cast<float>(s.color.dissipation);
    if (t.dissipateColor) {
        t.colorControl = controlIndex(field, s.color.control);
    }

    return t;
}

float
keepFactor(float rate,
           float weight,
           float dt)
{
    return std::pow(1.f - std::clamp(rate * weight, 0.f, 1.f), dt);
}

// Explicit diffusion of variance @p variance per axis in passes of weight beta <= 1/6, the
// stability limit of the six-neighbour stencil.
int
smoothPasses(double variance,
             double voxelSize,
             float* beta)
{
    *beta = 0.f;
    if (!(variance > 0.) || !(voxelSize > 0.)) {
        return 0;
    }
    const double h2 = voxelSize * voxelSize;
    const double passes = std::ceil(3. * variance / h2);
    const int n = static_cast<int>(std::max(1., passes));
    *beta = static_cast<float>(variance / (2. * n * h2));

    return n;
}

// One pass of out = v + beta * sum over the six neighbours of (neighbour - v), an inactive
// neighbour reading as v so nothing flows out of the active tiles.
void
smoothPass(const SparseTileField& field,
           const float* in,
           float* out,
           int stride,
           float beta)
{
    const SparseTileTopology& topology = field.topology();
    const std::size_t width = static_cast<std::size_t>(stride);
    field.forEachTile([&](std::int32_t slot) {
        const std::int32_t* nb = neighbourRow(topology, slot);
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const std::size_t self = static_cast<std::size_t>(slot) * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                    std::int64_t around[6];
                    for (int a = 0; a < 3; ++a) {
                        for (int side = 0; side < 2; ++side) {
                            int q[3] = { x, y, z };
                            q[a] += side ? 1 : -1;
                            around[a * 2 + side] = cellAt(nb, q[0], q[1], q[2]);
                        }
                    }
                    for (std::size_t c = 0; c < width; ++c) {
                        const float v = in[self * width + c];
                        float sum = 0.f;
                        for (std::int64_t n : around) {
                            const float w = (n < 0) ? v : in[static_cast<std::size_t>(n) * width + c];
                            sum += w - v;
                        }
                        out[self * width + c] = v + beta * sum;
                    }
                }
            }
        }
    });
}

// Leaves the result in @p data, using @p scratch as the other half of the ping-pong.
void
smooth(const SparseTileField& field,
       float* data,
       std::vector<float>& scratch,
       int stride,
       int passes,
       float beta)
{
    const std::size_t count = field.tileCount() * kVoxels * static_cast<std::size_t>(stride);
    scratch.resize(count);
    float* src = data;
    float* dst = scratch.data();
    for (int k = 0; k < passes; ++k) {
        smoothPass(field, src, dst, stride, beta);
        std::swap(src, dst);
    }
    if (src != data) {
        std::copy(src, src + count, data);
    }
}

// The voxels the temperature diffusion solves for: those whose +x, +y and +z neighbours are in
// active tiles, as PyroMultigrid::build() requires of every non-vacuum cell.
void
buildDiffusion(const SparseTileField& field,
               double coupling,
               PyroMultigrid& multigrid)
{
    const SparseTileTopology& topology = field.topology();
    const std::size_t cells = field.tileCount() * kVoxels;
    const std::uint8_t fluid = static_cast<std::uint8_t>(PyroCellType::eFluid);
    std::vector<std::uint8_t> types(cells, static_cast<std::uint8_t>(PyroCellType::eVacuum));
    field.forEachTile([&](std::int32_t slot) {
        const std::int32_t* nb = neighbourRow(topology, slot);
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    if ((cellAt(nb, x + 1, y, z) >= 0) && (cellAt(nb, x, y + 1, z) >= 0) && (cellAt(nb, x, y, z + 1) >= 0)) {
                        types[static_cast<std::size_t>(slot) * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z))] = fluid;
                    }
                }
            }
        }
    });
    // A face weighs 1 only between two solved voxels: no heat crosses the edge of the solved set.
    std::array<std::vector<float>, 3> weights;
    for (std::vector<float>& w : weights) {
        w.assign(cells, 0.f);
    }
    field.forEachTile([&](std::int32_t slot) {
        const std::int32_t* nb = neighbourRow(topology, slot);
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const std::size_t self = static_cast<std::size_t>(slot) * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                    if (types[self] != fluid) {
                        continue;
                    }
                    for (int a = 0; a < 3; ++a) {
                        int q[3] = { x, y, z };
                        --q[a];
                        const std::int64_t below = cellAt(nb, q[0], q[1], q[2]);
                        if ((below >= 0) && (types[static_cast<std::size_t>(below)] == fluid)) {
                            weights[static_cast<std::size_t>(a)][self] = 1.f;
                        }
                    }
                }
            }
        }
    });
    PyroMultigridSettings mg;
    mg.diagonalShift = 1.;
    mg.coupling = coupling;
    multigrid.build(topology, std::move(types), std::move(weights), mg);
}

double
diffusionCoupling(const SparseTileField& field,
                  double dt,
                  const PyroTemperatureSettings& settings)
{
    const double h = field.voxelSize();

    return dt * settings.diffusion / (h * h);
}

PyroSolveSettings
diffusionSolve(const PyroTemperatureSettings& settings)
{
    PyroSolveSettings solve;
    solve.method = PyroSolveMethod::eMultigridPCG;
    solve.tolerance = settings.tolerance;
    solve.maxIterations = settings.maxIterations;

    return solve;
}

} // anonymous namespace

void
pyroValidateFieldSettings(const PyroFieldSettings& settings)
{
    const PyroDensitySettings& d = settings.density;
    const PyroTemperatureSettings& t = settings.temperature;
    const PyroColorSettings& c = settings.color;
    if (!finiteNonNegative(d.dissipation) || !std::isfinite(d.clampThreshold) || !std::isfinite(d.emissionScale)) {
        throw std::invalid_argument("pyro fields: the density dissipation must be finite and non-negative, the threshold and emission scale finite");
    }
    if (!finiteNonNegative(t.diffusion) || !finiteNonNegative(t.coolingRate) || !finiteNonNegative(t.strength)
        || !std::isfinite(t.emissionScale) || !finiteNonNegative(t.tolerance)) {
        throw std::invalid_argument("pyro fields: the temperature diffusion, cooling rate and strength must be finite and non-negative, the emission scale finite");
    }
    if (!finiteNonNegative(c.dissipation) || !finiteNonNegative(c.blurRadius) || !finiteNonNegative(c.sharpening)
        || !finiteNonNegative(c.sharpenRadius) || !finiteNonNegative(c.sharpenThreshold) || !std::isfinite(c.defaultAlpha)
        || !std::isfinite(c.defaultColor[0]) || !std::isfinite(c.defaultColor[1]) || !std::isfinite(c.defaultColor[2])) {
        throw std::invalid_argument("pyro fields: the colour defaults must be finite, its rates, radii and threshold finite and non-negative");
    }
    pyroValidateRemap(d.control.remap, "density control");
    pyroValidateRemap(d.flame, "density flame");
    pyroValidateRemap(t.flame, "temperature flame");
    pyroValidateRemap(c.control.remap, "colour control");
}

bool
pyroFieldsMissing(const SparseTileField& field,
                  const PyroFieldSettings& settings,
                  const PyroCombustionSettings& combustion)
{
    return (combustion.createFlame && (field.scalarFieldIndex(kPyroFlameField) < 0))
        || (combustion.addExpansion && (field.scalarFieldIndex(kPyroDivergenceField) < 0))
        || (settings.color.create && ((field.vectorFieldIndex(kPyroColorField) < 0) || (field.scalarFieldIndex(kPyroAlphaField) < 0)))
        || (settings.calculateSpeed && (field.scalarFieldIndex(kPyroSpeedField) < 0));
}

bool
pyroAddFields(SparseTileField& field,
              const PyroFieldSettings& settings,
              const PyroCombustionSettings& combustion)
{
    bool added = false;
    const auto scalar = [&](bool wanted, const char* name, float background) {
        if (wanted && (field.scalarFieldIndex(name) < 0)) {
            field.addScalarField(name, background);
            added = true;
        }
    };
    scalar(combustion.createFlame, kPyroFlameField, 0.f);
    scalar(combustion.addExpansion, kPyroDivergenceField, 0.f);
    scalar(settings.color.create, kPyroAlphaField, settings.color.defaultAlpha);
    scalar(settings.calculateSpeed, kPyroSpeedField, 0.f);
    if (settings.color.create && (field.vectorFieldIndex(kPyroColorField) < 0)) {
        field.addVectorField(kPyroColorField, settings.color.defaultColor);
        added = true;
    }

    return added;
}

std::vector<std::string>
pyroFieldAdvectNames(const PyroFieldSettings& settings)
{
    if (!settings.color.create) {
        return {};
    }

    return { kPyroColorField, kPyroAlphaField };
}

void
pyroApplyFieldsPointwise(SparseTileField& field,
                         double dt,
                         const PyroFieldSettings& settings,
                         const PyroCombustionSettings& combustion)
{
    if ((field.tileCount() == 0) || !(dt > 0.)) {
        return;
    }
    const PointwiseTerms t = pointwiseTerms(field, dt, settings, combustion);
    float* density = (t.density >= 0) ? field.scalarData(t.density) : nullptr;
    float* temperature = (t.temperature >= 0) ? field.scalarData(t.temperature) : nullptr;
    float* flame = (t.flame >= 0) ? field.scalarData(t.flame) : nullptr;
    float* color = (t.color >= 0) ? field.vectorData(t.color) : nullptr;
    float* alpha = (t.alpha >= 0) ? field.scalarData(t.alpha) : nullptr;
    const float* densityControl = (t.densityControl >= 0) ? field.scalarData(t.densityControl) : nullptr;
    const float* colorControl = (t.colorControl >= 0) ? field.scalarData(t.colorControl) : nullptr;
    const PyroRemap densityFlame(settings.density.flame);
    const PyroRemap temperatureFlame(settings.temperature.flame);
    const PyroRemap densityRemap(settings.density.control.remap);
    const PyroRemap colorRemap(settings.color.control.remap);
    const SparseTileVec3f defaultColor = settings.color.defaultColor;
    const float defaultAlpha = settings.color.defaultAlpha;
    const bool densityAdd = settings.density.operation == PyroDensityEmission::eAdd;
    const bool temperatureAdd = settings.temperature.operation == PyroTemperatureEmission::eAdd;
    const bool colorToo = !settings.color.onlyDissipateAlpha;

    field.forEachTile([&](std::int32_t slot) {
        const std::size_t begin = static_cast<std::size_t>(slot) * kVoxels;
        for (std::size_t i = begin; i < begin + kVoxels; ++i) {
            const float densityWeight = densityControl ? densityRemap(densityControl[i]) : 1.f;
            const float colorWeight = colorControl ? colorRemap(colorControl[i]) : 1.f;
            if (t.emitDensity) {
                const float e = densityFlame(flame[i]) * t.densityScale;
                density[i] = densityAdd ? density[i] + e * t.dt : std::max(density[i], e);
            }
            if (t.emitTemperature) {
                const float e = temperatureFlame(flame[i]) * t.temperatureScale;
                if (temperatureAdd) {
                    temperature[i] = temperature[i] + e * t.dt;
                } else if (e > temperature[i]) {
                    temperature[i] = temperature[i] + (e - temperature[i]) * t.temperaturePull;
                }
            }
            if (t.burn) {
                flame[i] = std::max(0.f, flame[i] - t.burnAmount);
            }
            if (t.dissipateDensity) {
                density[i] = density[i] * keepFactor(t.densityRate, densityWeight, t.dt);
            }
            if (t.clampDensity && (density[i] < t.clampThreshold)) {
                density[i] = 0.f;
            }
            if (t.cool) {
                temperature[i] = temperature[i] * t.coolKeep;
            }
            if (t.dissipateColor) {
                const float keep = keepFactor(t.colorRate, colorWeight, t.dt);
                alpha[i] = defaultAlpha + (alpha[i] - defaultAlpha) * keep;
                if (colorToo) {
                    for (std::size_t c = 0; c < 3; ++c) {
                        color[i * 3 + c] = defaultColor[c] + (color[i * 3 + c] - defaultColor[c]) * keep;
                    }
                }
            }
        }
    });
} // pyroApplyFieldsPointwise

void
pyroFilterColor(SparseTileField& field,
                double dt,
                const PyroColorSettings& settings)
{
    const int color = settings.create ? field.vectorFieldIndex(kPyroColorField) : -1;
    if ((color < 0) || (field.tileCount() == 0) || !(dt > 0.)) {
        return;
    }
    float* data = field.vectorData(color);
    std::vector<float> scratch;
    float beta = 0.f;
    if (settings.blur) {
        const int passes = smoothPasses(settings.blurRadius * settings.blurRadius * dt, field.voxelSize(), &beta);
        smooth(field, data, scratch, 3, passes, beta);
    }
    if (settings.sharpening > 0.) {
        const int passes = smoothPasses(settings.sharpenRadius * settings.sharpenRadius, field.voxelSize(), &beta);
        if (passes == 0) {
            return;
        }
        const std::size_t count = field.tileCount() * kVoxels * 3;
        std::vector<float> blurred(data, data + count);
        smooth(field, blurred.data(), scratch, 3, passes, beta);
        const float amount = static_cast<float>(settings.sharpening * dt);
        const float threshold = static_cast<float>(settings.sharpenThreshold);
        field.forEachTile([&](std::int32_t slot) {
            const std::size_t begin = static_cast<std::size_t>(slot) * kVoxels;
            for (std::size_t i = begin; i < begin + kVoxels; ++i) {
                float dev[3];
                float length2 = 0.f;
                for (std::size_t c = 0; c < 3; ++c) {
                    dev[c] = data[i * 3 + c] - blurred[i * 3 + c];
                    length2 += dev[c] * dev[c];
                }
                if (std::sqrt(length2) > threshold) {
                    for (std::size_t c = 0; c < 3; ++c) {
                        data[i * 3 + c] = data[i * 3 + c] + amount * dev[c];
                    }
                }
            }
        });
    }
} // pyroFilterColor

bool
pyroDiffusesTemperature(const PyroTemperatureSettings& settings,
                        double dt)
{
    return (settings.diffusion > 0.) && (dt > 0.);
}

PyroSolveStats
pyroDiffuseTemperature(SparseTileField& field,
                       double dt,
                       const PyroTemperatureSettings& settings,
                       PyroMultigrid& multigrid)
{
    PyroSolveStats stats;
    stats.converged = true;
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    if ((temperature < 0) || (field.tileCount() == 0) || !pyroDiffusesTemperature(settings, dt)) {
        return stats;
    }
    buildDiffusion(field, diffusionCoupling(field, dt, settings), multigrid);
    const std::vector<std::uint8_t>& types = multigrid.level(0).cellTypes;
    const std::uint8_t fluid = static_cast<std::uint8_t>(PyroCellType::eFluid);
    float* data = field.scalarData(temperature);
    const std::size_t cells = field.tileCount() * kVoxels;
    std::vector<float> b(cells, 0.f);
    float peak = 0.f;
    for (std::size_t i = 0; i < cells; ++i) {
        if (types[i] == fluid) {
            b[i] = data[i];
            peak = std::max(peak, std::fabs(data[i]));
        }
    }
    if (!(peak > 0.f)) {
        return stats;
    }
    PyroSolveSettings solve = diffusionSolve(settings);
    solve.tolerance *= static_cast<double>(peak);
    std::vector<float> x;
    stats = multigrid.solve(b, x, solve);
    field.forEachTile([&](std::int32_t slot) {
        const std::size_t begin = static_cast<std::size_t>(slot) * kVoxels;
        for (std::size_t i = begin; i < begin + kVoxels; ++i) {
            if (types[i] == fluid) {
                data[i] = x[i];
            }
        }
    });

    return stats;
} // pyroDiffuseTemperature

void
pyroCalculateSpeed(SparseTileField& field)
{
    const int speed = field.scalarFieldIndex(kPyroSpeedField);
    if (speed < 0) {
        return;
    }
    float* out = field.scalarData(speed);
    const SparseTileTopology& topology = field.topology();
    field.forEachTile([&](std::int32_t slot) {
        const SparseTileCoord& tile = topology.coordOf(slot);
        for (int x = 0; x < kSparseTileDim; ++x) {
            for (int y = 0; y < kSparseTileDim; ++y) {
                for (int z = 0; z < kSparseTileDim; ++z) {
                    const SparseTileVec3d index = { static_cast<double>(tile.x * kSparseTileDim + x),
                                                    static_cast<double>(tile.y * kSparseTileDim + y),
                                                    static_cast<double>(tile.z * kSparseTileDim + z) };
                    const SparseTileVec3f v = field.sampleVelocity(field.indexToWorld(index));
                    const std::size_t at = static_cast<std::size_t>(slot) * kVoxels + static_cast<std::size_t>(sparseTileVoxelOffset(x, y, z));
                    out[at] = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                }
            }
        }
    });
}

PyroSolveStats
PyroFieldStepper::apply(SparseTileField& field,
                        double dt,
                        const PyroFieldSettings& settings,
                        const PyroCombustionSettings& combustion)
{
    pyroApplyFieldsPointwise(field, dt, settings, combustion);
    pyroFilterColor(field, dt, settings.color);

    return pyroDiffuseTemperature(field, dt, settings.temperature, _multigrid);
}

#ifdef NATRON_HAVE_GPU

namespace {

constexpr std::uint32_t kThreads = 256;
constexpr std::uint64_t kMaxGroupsX = 65535;
// Vulkan refuses zero-sized buffers.
constexpr std::uint64_t kMinBufferBytes = 16;

// The flag bits of PyroFieldsParams; pyro_fields.slang mirrors them.
enum PointwiseFlag : std::uint32_t {
    kEmitDensity = 1u << 0,
    kDensityAdd = 1u << 1,
    kEmitTemperature = 1u << 2,
    kTemperatureAdd = 1u << 3,
    kBurn = 1u << 4,
    kDissipateDensity = 1u << 5,
    kClampDensity = 1u << 6,
    kCool = 1u << 7,
    kDensityControl = 1u << 8,
    kDissipateColor = 1u << 9,
    kDissipateCd = 1u << 10,
    kColorControl = 1u << 11,
    kDensityFlameStep = 1u << 12,
    kTemperatureFlameStep = 1u << 13,
    kDensityControlStep = 1u << 14,
    kColorControlStep = 1u << 15,
};

// pyro_fields.slang's PyroFieldsParams, shared by its three entries; 4-byte members only, so no
// padding. A ramp is packed as offset | (count << 16) into the shared ramp buffer; count 0 is the
// linear remap. The filter members serve pyro_fields_smooth (beta) and pyro_fields_sharpen
// (amount and threshold).
struct PyroFieldsParams {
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
    float densityRate = 0.f;
    float clampThreshold = 0.f;
    float densityControlLow = 0.f;
    float densityControlInvRange = 0.f;
    std::uint32_t densityControlRamp = 0;
    float coolKeep = 1.f;
    float colorRate = 0.f;
    float defaultAlpha = 0.f;
    float defaultR = 0.f;
    float defaultG = 0.f;
    float defaultB = 0.f;
    float colorControlLow = 0.f;
    float colorControlInvRange = 0.f;
    std::uint32_t colorControlRamp = 0;
    std::uint32_t stride = 1;
    float filterWeight = 0.f;
    float filterThreshold = 0.f;
};

static_assert(std::is_trivially_copyable<PyroFieldsParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroFieldsParams) == 124, "must match pyro_fields.slang");

struct PyroFieldsSpeedParams {
    std::uint32_t tiles = 0;
    std::uint32_t velocityTiles = 0;
    std::uint32_t groupsX = 0;
    float latticeScale = 1.f;
    float backgroundX = 0.f;
    float backgroundY = 0.f;
    float backgroundZ = 0.f;
};

static_assert(std::is_trivially_copyable<PyroFieldsSpeedParams>::value, "pushed to the GPU");
static_assert(sizeof(PyroFieldsSpeedParams) == 28, "must match pyro_fields_speed.slang");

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

gpu::GpuStatus
recordSmooth(gpu::GpuRecordContext& ctx,
             SparseTileFieldGpu& device,
             const gpu::GpuBuffer& empty,
             const gpu::GpuBuffer& source,
             gpu::GpuBuffer& a,
             gpu::GpuBuffer& b,
             int passes,
             float beta,
             gpu::GpuBuffer** result)
{
    PyroFieldsParams p;
    p.tiles = device.tileCount();
    p.stride = 3u;
    p.filterWeight = beta;
    const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.tiles) * kVoxels, &p.groupsX);
    const gpu::GpuBuffer* src = &source;
    gpu::GpuBuffer* dst = &a;
    gpu::GpuBuffer* spare = &b;
    for (int k = 0; k < passes; ++k) {
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_fields_smooth,
                                            { &device.neighbours(), dst, &empty, &empty, &empty, &empty, src, &empty, &empty }, p, threads);
            !s) {
            return s;
        }
        ctx.computeBarrier();
        *result = dst;
        src = dst;
        std::swap(dst, spare);
    }

    return {};
}

} // anonymous namespace

gpu::GpuStatus
pyroApplyFieldsGpu(gpu::GpuRecordContext& ctx,
                   const SparseTileField& field,
                   SparseTileFieldGpu& device,
                   double dt,
                   const PyroFieldSettings& settings,
                   const PyroCombustionSettings& combustion)
{
    if ((device.tileCount() == 0) || !(dt > 0.)) {
        return {};
    }
    const PointwiseTerms t = pointwiseTerms(field, dt, settings, combustion);
    gpu::GpuBuffer* empty = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(kMinBufferBytes, empty); !s) {
        return s;
    }
    const PyroRemap densityFlame(settings.density.flame);
    const PyroRemap temperatureFlame(settings.temperature.flame);
    const PyroRemap densityRemap(settings.density.control.remap);
    const PyroRemap colorRemap(settings.color.control.remap);

    PyroFieldsParams p;
    p.tiles = device.tileCount();
    p.dt = t.dt;
    std::uint32_t flags = 0;
    const auto flag = [&flags](bool on, std::uint32_t bit) {
        if (on) {
            flags |= bit;
        }
    };
    flag(t.emitDensity, kEmitDensity);
    flag(settings.density.operation == PyroDensityEmission::eAdd, kDensityAdd);
    flag(t.emitTemperature, kEmitTemperature);
    flag(settings.temperature.operation == PyroTemperatureEmission::eAdd, kTemperatureAdd);
    flag(t.burn, kBurn);
    flag(t.dissipateDensity, kDissipateDensity);
    flag(t.clampDensity, kClampDensity);
    flag(t.cool, kCool);
    flag(t.densityControl >= 0, kDensityControl);
    flag(t.dissipateColor, kDissipateColor);
    flag(t.dissipateColor && !settings.color.onlyDissipateAlpha, kDissipateCd);
    flag(t.colorControl >= 0, kColorControl);
    flag(densityFlame.terms().step, kDensityFlameStep);
    flag(temperatureFlame.terms().step, kTemperatureFlameStep);
    flag(densityRemap.terms().step, kDensityControlStep);
    flag(colorRemap.terms().step, kColorControlStep);
    const std::uint32_t work = kEmitDensity | kEmitTemperature | kBurn | kDissipateDensity | kClampDensity | kCool | kDissipateColor;
    RampPack ramps;
    p.densityFlameLow = densityFlame.terms().low;
    p.densityFlameInvRange = densityFlame.terms().invRange;
    p.densityFlameRamp = ramps.add(densityFlame);
    p.densityScale = t.densityScale;
    p.temperatureFlameLow = temperatureFlame.terms().low;
    p.temperatureFlameInvRange = temperatureFlame.terms().invRange;
    p.temperatureFlameRamp = ramps.add(temperatureFlame);
    p.temperatureScale = t.temperatureScale;
    p.temperaturePull = t.temperaturePull;
    p.burn = t.burnAmount;
    p.densityRate = t.densityRate;
    p.clampThreshold = t.clampThreshold;
    p.densityControlLow = densityRemap.terms().low;
    p.densityControlInvRange = densityRemap.terms().invRange;
    p.densityControlRamp = ramps.add(densityRemap);
    p.coolKeep = t.coolKeep;
    p.colorRate = t.colorRate;
    p.defaultAlpha = settings.color.defaultAlpha;
    p.defaultR = settings.color.defaultColor[0];
    p.defaultG = settings.color.defaultColor[1];
    p.defaultB = settings.color.defaultColor[2];
    p.colorControlLow = colorRemap.terms().low;
    p.colorControlInvRange = colorRemap.terms().invRange;
    p.colorControlRamp = ramps.add(colorRemap);
    p.flags = flags;

    if (flags & work) {
        gpu::GpuBuffer* rampBuffer = empty;
        if (!ramps.data().empty()) {
            const std::uint64_t bytes = std::max<std::uint64_t>(ramps.data().size() * sizeof(float), kMinBufferBytes);
            if (gpu::GpuStatus s = ctx.scratch(bytes, rampBuffer); !s) {
                return s;
            }
            if (gpu::GpuStatus s = ctx.updateBuffer(*rampBuffer, 0, std::as_bytes(std::span<const float>(ramps.data()))); !s) {
                return s;
            }
        }
        const auto scalar = [&](int index) -> const gpu::GpuBuffer* {
            return (index >= 0) ? &device.scalarData(index) : empty;
        };
        const gpu::GpuBuffer* color = (t.color >= 0) ? &device.vectorData(t.color) : empty;
        const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.tiles) * kVoxels, &p.groupsX);
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_fields_pointwise,
                                            { &device.neighbours(), scalar(t.density), scalar(t.temperature), scalar(t.flame), color, scalar(t.alpha),
                                              scalar(t.densityControl), scalar(t.colorControl), rampBuffer },
                                            p, threads);
            !s) {
            return s;
        }
        ctx.computeBarrier();
    }

    const PyroColorSettings& c = settings.color;
    const int colorIndex = c.create ? field.vectorFieldIndex(kPyroColorField) : -1;
    if (colorIndex < 0) {
        return {};
    }
    gpu::GpuBuffer& data = device.vectorData(colorIndex);
    const std::uint64_t bytes = static_cast<std::uint64_t>(device.tileCount()) * kVoxels * 3 * sizeof(float);
    float beta = 0.f;
    const int blurPasses = c.blur ? smoothPasses(c.blurRadius * c.blurRadius * dt, field.voxelSize(), &beta) : 0;
    const float blurBeta = beta;
    const int sharpenPasses = (c.sharpening > 0.) ? smoothPasses(c.sharpenRadius * c.sharpenRadius, field.voxelSize(), &beta) : 0;
    const float sharpenBeta = beta;
    if ((blurPasses == 0) && (sharpenPasses == 0)) {
        return {};
    }
    gpu::GpuBuffer* a = nullptr;
    gpu::GpuBuffer* b = nullptr;
    if (gpu::GpuStatus s = ctx.scratch(bytes, a); !s) {
        return s;
    }
    if (gpu::GpuStatus s = ctx.scratch(bytes, b); !s) {
        return s;
    }
    if (blurPasses > 0) {
        gpu::GpuBuffer* result = nullptr;
        if (gpu::GpuStatus s = recordSmooth(ctx, device, *empty, data, *a, *b, blurPasses, blurBeta, &result); !s) {
            return s;
        }
        if (gpu::GpuStatus s = ctx.copyBuffer(*result, 0, data, 0, bytes); !s) {
            return s;
        }
    }
    if (sharpenPasses > 0) {
        gpu::GpuBuffer* blurred = nullptr;
        if (gpu::GpuStatus s = recordSmooth(ctx, device, *empty, data, *a, *b, sharpenPasses, sharpenBeta, &blurred); !s) {
            return s;
        }
        PyroFieldsParams q;
        q.tiles = device.tileCount();
        q.stride = 3u;
        q.filterWeight = static_cast<float>(c.sharpening * dt);
        q.filterThreshold = static_cast<float>(c.sharpenThreshold);
        const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(q.tiles) * kVoxels, &q.groupsX);
        if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_fields_sharpen,
                                            { &device.neighbours(), &data, empty, empty, empty, empty, blurred, empty, empty }, q, threads);
            !s) {
            return s;
        }
        ctx.computeBarrier();
    }

    return {};
} // pyroApplyFieldsGpu

gpu::GpuStatus
pyroCalculateSpeedGpu(gpu::GpuRecordContext& ctx,
                      const SparseTileField& field,
                      SparseTileFieldGpu& device)
{
    const int speed = field.scalarFieldIndex(kPyroSpeedField);
    if ((speed < 0) || (device.tileCount() == 0)) {
        return {};
    }
    PyroFieldsSpeedParams p;
    p.tiles = device.tileCount();
    p.velocityTiles = device.velocityTileCount();
    p.latticeScale = static_cast<float>(field.velocityVoxelScale());
    const SparseTileVec3f background = field.velocityBackground();
    p.backgroundX = background[0];
    p.backgroundY = background[1];
    p.backgroundZ = background[2];
    const std::array<std::uint32_t, 3> threads = groupGrid(static_cast<std::uint64_t>(p.tiles) * kVoxels, &p.groupsX);
    if (gpu::GpuStatus s = ctx.dispatch(gpu::GpuKernelId::pyro_fields_speed,
                                        { &device.coords(), &device.velocityCoords(), &device.velocityNeighbours(),
                                          &device.velocityData(0), &device.velocityData(1), &device.velocityData(2),
                                          &device.scalarData(speed) },
                                        p, threads);
        !s) {
        return s;
    }
    ctx.computeBarrier();

    return {};
}

gpu::GpuStatus
PyroFieldStepper::diffuseGpu(gpu::GpuRuntime& runtime,
                             const SparseTileField& field,
                             SparseTileFieldGpu& device,
                             double dt,
                             const PyroTemperatureSettings& settings,
                             PyroSolveStats& stats)
{
    stats = PyroSolveStats();
    stats.converged = true;
    const int temperature = field.scalarFieldIndex(kPyroTemperatureField);
    if ((temperature < 0) || (device.tileCount() == 0) || !pyroDiffusesTemperature(settings, dt)) {
        return {};
    }
    const double coupling = diffusionCoupling(field, dt, settings);
    if (!_prepared || (_preparedTopology != field.topology().identity())) {
        _prepared = false;
        buildDiffusion(field, coupling, _multigrid);
        if (gpu::GpuStatus s = _solver.prepare(runtime, _multigrid); !s) {
            return s;
        }
        _prepared = true;
        _preparedTopology = field.topology().identity();
    }
    const gpu::GpuBuffer& data = device.scalarData(temperature);

    return _solver.solveDevice(runtime, data, data, coupling, diffusionSolve(settings), true, stats);
}

void
PyroFieldStepper::releaseGpu()
{
    _solver.release();
    _prepared = false;
}

#endif // NATRON_HAVE_GPU

NATRON_NAMESPACE_EXIT
